#!/usr/bin/env python3
"""The staged Metal accelerator for this board: build/adreno740-accelerator/libAdreno740Accelerator.late.a,
appended to build/adreno740/libAdreno740.a so CONFIG_XNU_NATIVE_ADRENO links it.

NativeAdrenoAccelerator.cpp derives from the original IOAcceleratorES, a class this kernel does not
carry. The original kext that defines it (com.apple.iokit.IOGPUFamily) is loaded at run time, long
after the kernel's static initializers run, so the class cannot register itself at boot. This script
does what the sheng board build does:

  1. compiles the accelerator against a qualified local copy of OriginalAcceleratorABI.h, which only
     forward-declares the base (OSDeclareAbstractStructors) and asserts both classes are 136 bytes,
  2. strips the class's static initializer out of __DATA,__mod_init_func and globalizes
     __GLOBAL__sub_I_NativeAdrenoAccelerator.cpp, so the publish entry can run it by hand after the
     kext load,
  3. binds the three IOAcceleratorES imports (constructor, destructor, metaclass) to the addresses
     audited in scripts/data/ioaccelerator-base-abi.json, because this kernel links no definition of
     them.

Steps 2 and 3 read and rewrite the Mach-O object with the small reader below instead of objcopy/nm:
the kernel object is Mach-O while the kernel job runs on Linux, and neither GNU objcopy nor GNU nm
reads that format. The compiler and archiver come from the XNU build record and PATH ($CC/$AR
override). The result is reported in build/adreno740-accelerator/build-report.json.
"""
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BASE = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'

# The class whose static initializer is staged out; named in the base ABI's own terms.
CLASS = 'NativeAdrenoAccelerator'
BASE_CLASS = 'IOAcceleratorES'
INSTANCE_BYTES = 136
SERVICE_ENTRIES = 168

MH_MAGIC_64 = 0xfeedfacf
LC_SEGMENT_64 = 0x19
LC_SYMTAB = 0x02
NLIST_64 = 16
N_EXT = 0x01


def tool(name, *fallbacks):
    """A binutil, without assuming which host is running this (see build-adreno650.py)."""
    override = os.environ.get(name.upper())
    if override:
        return [override]
    for candidate in (name,) + fallbacks:
        found = shutil.which(candidate)
        if found:
            return [found]
    if shutil.which('xcrun'):
        return ['xcrun', name]
    raise SystemExit(f'no {name} on PATH and no ${name.upper()} override')


AR = tool('ar', 'llvm-ar', 'gar')


class MachO:
    """The little of a 64-bit Mach-O object this recipe has to change: sections and the symbol table."""

    def __init__(self, data):
        self.data = bytearray(data)
        magic, = struct.unpack_from('<I', self.data, 0)
        if magic != MH_MAGIC_64:
            raise SystemExit('not a 64-bit little-endian Mach-O object (magic 0x%08x)' % magic)
        _, _, _, _, ncmds, sizeofcmds = struct.unpack_from('<IiIIII', self.data, 0)
        self.sections = {}     # (segment, section) -> (offset of the section's size field, file offset, size)
        self.symtab = None
        at = 32
        for _ in range(ncmds):
            command, size = struct.unpack_from('<II', self.data, at)
            if command == LC_SEGMENT_64:
                nsects, = struct.unpack_from('<I', self.data, at + 64)
                sect = at + 72
                for _ in range(nsects):
                    name, seg = struct.unpack_from('<16s16s', self.data, sect)
                    size_bytes, = struct.unpack_from('<Q', self.data, sect + 40)
                    offset, = struct.unpack_from('<I', self.data, sect + 48)
                    self.sections[(seg.rstrip(b'\0').decode(), name.rstrip(b'\0').decode())] = (sect + 40, offset, size_bytes)
                    sect += 80
            elif command == LC_SYMTAB:
                self.symtab = at
            at += size

    def _cstring(self, index, start, size):
        end = self.data.index(b'\0', start + index)
        return self.data[start + index:end].decode('utf-8', 'replace')

    def symbols(self):
        if self.symtab is None:
            raise SystemExit('no LC_SYMTAB in the object')
        symoff, nsyms, stroff, strsize = struct.unpack_from('<IIII', self.data, self.symtab + 8)
        for index in range(nsyms):
            at = symoff + index * NLIST_64
            strx, ntype, nsect, ndesc, nvalue = struct.unpack_from('<IBBhQ', self.data, at)
            yield at, strx, ntype, nsect, nvalue, self._cstring(strx, stroff, strsize)

    def undefined_base_imports(self):
        prefix = '__ZN%d%s' % (len(BASE_CLASS), BASE_CLASS)
        found = {}
        for at, strx, ntype, nsect, nvalue, name in self.symbols():
            if name.startswith(prefix) and (ntype & 0x0e) == 0 and nvalue == 0:
                found[name] = at
        return found

    def drop_section(self, segment, section):
        """Empty a section by its header: the linker reads the size, not the file's leftovers."""
        key = (segment, section)
        if key not in self.sections:
            raise SystemExit('no %s,%s section to drop' % key)
        field, offset, size_bytes = self.sections[key]
        struct.pack_into('<Q', self.data, field, 0)
        return size_bytes

    def globalize(self, name):
        for at, strx, ntype, nsect, nvalue, symbol in self.symbols():
            if symbol == name:
                if not ntype & N_EXT:
                    struct.pack_into('<B', self.data, at + 4, ntype | N_EXT)
                return True
        return False


# The audited base ABI: a copy in scripts/data/ is the pinned seed, build/gpu-analysis/ wins when the
# board rebuilt it from the loaded IOGPUFamily (audit-target-accelerator-base.py).
plan_paths = [ROOT / 'build/gpu-analysis/ioaccelerator-base-abi.json',
              ROOT / 'scripts/data/ioaccelerator-base-abi.json']
plan_path = next((path for path in plan_paths if path.is_file()), None)
if plan_path is None:
    sys.exit('no ioaccelerator-base-abi.json in ' + ', '.join(str(p) for p in plan_paths))
plan = json.loads(plan_path.read_text())

if plan.get('instance_bytes') != INSTANCE_BYTES:
    sys.exit('base ABI instance_bytes is %r, expected %d' % (plan.get('instance_bytes'), INSTANCE_BYTES))
if plan.get('virtual_entries') != SERVICE_ENTRIES:
    sys.exit('base ABI virtual_entries is %r, expected %d' % (plan.get('virtual_entries'), SERVICE_ENTRIES))
if plan.get('operational_overrides'):
    sys.exit('base ABI reports operational overrides; the staged class would change behaviour')

source = ROOT / 'drivers/Adreno650' / (CLASS + '.cpp')
driver = Path(os.environ.get('ADRENO650_DRIVER', str(ROOT / 'drivers/Adreno650')))
source = driver / (CLASS + '.cpp')
header = driver / 'OriginalAcceleratorABI.h'
for path in (source, header):
    if not path.is_file():
        sys.exit('build input missing: ' + str(path))

cxx_record = ROOT / BASE / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
if not cxx_record.is_file():
    sys.exit(f'missing XNU build record: {cxx_record}; run the kernel recipe first')
recipe = json.loads(cxx_record.read_text().strip().rstrip(','))

out = ROOT / 'build/adreno740-accelerator'
target_archive = ROOT / 'build/adreno740/libAdreno740.a'
out.mkdir(parents=True, exist_ok=True)

# 1. compile the accelerator, with the local base-ABI header on the include path.
obj = out / (CLASS + '.o')
command, i = [], 0
while i < len(recipe['arguments']):
    value = recipe['arguments'][i]
    if value == recipe['file']:
        command.append(str(source))
    elif value == '-o':
        command += ['-o', str(obj)]
        i += 1
    elif value in ('-MF', '-MJ'):
        i += 1
    elif value == '-Xclang' and recipe['arguments'][i + 1].startswith('-W'):
        i += 1
    elif not value.startswith('-W') and value not in ('-MD', '-MP'):
        command.append(value)
    i += 1
command += ['-I', str(ROOT / '.cache/xnu-work/osfmk'), '-I', str(driver),
            '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-incompatible-sysroot',
            '-Wno-c99-designator', '-Wno-missing-designated-field-initializers',
            '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
            '-Wno-unnecessary-virtual-specifier', '-Wno-overloaded-virtual']
result = subprocess.run(command, cwd=recipe['directory'], capture_output=True, text=True)
if result.returncode:
    sys.exit(str(source) + ':\n' + result.stderr[-2500:])

# 2. the three original-base imports this object leaves undefined.
staged = MachO(obj.read_bytes())
undefined = staged.undefined_base_imports()
if len(undefined) != 3:
    sys.exit('expected three %s imports, found %d: %s' % (BASE_CLASS, len(undefined), ', '.join(sorted(undefined))))
undefined = sorted(undefined)

# Sort them the way the audit plan names them: constructor alias, destructor, metaclass.
constructors = [s for s in undefined if 'C2E' in s or 'C1E' in s]
destructors = [s for s in undefined if 'D2E' in s or 'D1E' in s]
metaclasses = [s for s in undefined if s.endswith('10gMetaClassE')]
if len(constructors) != 1 or len(destructors) != 1 or len(metaclasses) != 1:
    sys.exit('unrecognised base imports: ' + ', '.join(undefined))
bindings = [(constructors[0], plan['protected_compatible_constructor_aliases'][0]),
            (destructors[0], plan['nondeleting_destructor']),
            (metaclasses[0], plan['metaclass'])]

# 3. an assembly definition per import: the audited original address is an absolute symbol, so the
# link binds every call and the metaclass reference to it. (A word-sized `b` could not encode the
# 600 MiB hop from __TEXT_EXEC; ld64 adds the branch island itself when the branch is out of range.)
assembly = out / 'original-bindings.S'
assembly.write_text(''.join('\t.globl %s\n\t.set %s, %s\n' % (symbol, symbol, address)
                            for symbol, address in bindings))

# The record reaches the kernel target through its own flags; carry the ones that pick the
# architecture, the SDK and the deployment, because a bare clang would assemble for the host.
CARRIED = ('-arch', '-isysroot', '-miphoneos-version-min', '-mios-simulator-version-min', '-target', '--target')
target = []
index = 0
while index < len(command):
    value = command[index]
    if value in CARRIED and index + 1 < len(command):
        target += [value, command[index + 1]]
        index += 2
    elif value.startswith(('-target=', '--target=')):
        target.append(value)
        index += 1
    else:
        index += 1
if not target:
    target = ['-target', 'arm64-apple-ios17.0']

bindings_obj = out / 'original-bindings.o'
result = subprocess.run(command[:1] + target + ['-c', str(assembly), '-o', str(bindings_obj)],
                        cwd=recipe['directory'], capture_output=True, text=True)
if result.returncode:
    sys.exit('original-bindings.S:\n' + result.stderr[-2500:])

# 4. stage the class's static initializer out of __mod_init_func and globalize it.
late = out / (CLASS + '.late.o')
staged.drop_section('__DATA', '__mod_init_func')
initializer = '__GLOBAL__sub_I_%s.cpp' % CLASS
if not staged.globalize(initializer):
    sys.exit('no %s in the object to globalize' % initializer)
late.write_bytes(bytes(staged.data))

# 5. archive, then append into the linked archive when the Adreno650 recipe has already run.
archive = out / 'libAdreno740Accelerator.late.a'
archive.unlink(missing_ok=True)
subprocess.run(AR + ['rcs', archive, late, bindings_obj], check=True)
appended = target_archive.is_file()
if appended:
    subprocess.run(AR + ['rcs', target_archive, late, bindings_obj], check=True)

report = {
    'component': 'Adreno650',
    'staged_class': CLASS,
    'base_class': BASE_CLASS,
    'plan': str(plan_path.relative_to(ROOT)),
    'plan_sha256': hashlib.sha256(plan_path.read_bytes()).hexdigest(),
    'source_sha256': {str(path.relative_to(ROOT)): hashlib.sha256(path.read_bytes()).hexdigest()
                      for path in (source, header)},
    'archive_sha256': hashlib.sha256(archive.read_bytes()).hexdigest(),
    'appended_to': str(target_archive.relative_to(ROOT)) if appended else None,
    'bindings': [{'symbol': symbol, 'address': address} for symbol, address in bindings],
    'original_instructions_modified': False,
    'runtime_qualified': False,
}
(out / 'build-report.json').write_text(json.dumps(report, indent=2, sort_keys=True) + '\n')
print('PASS: staged %s builds against three audited %s imports' % (CLASS, BASE_CLASS))
