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

Nothing here assumes a host: the compiler, archiver, nm and objcopy come from the XNU build record
and PATH ($CC/$AR/$NM/$OBJCOPY override), so the Linux kernel job runs it too. The result is
reported in build/adreno740-accelerator/build-report.json.
"""
import hashlib
import json
import os
import re
import shutil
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
NM = tool('nm', 'llvm-nm', 'gnm')
OBJCOPY = tool('objcopy', 'llvm-objcopy', 'gobjcopy')

out = ROOT / 'build/adreno740-accelerator'
driver = Path(os.environ.get('ADRENO650_DRIVER', str(ROOT / 'drivers/Adreno650')))
target_archive = ROOT / 'build/adreno740/libAdreno740.a'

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

source = driver / (CLASS + '.cpp')
header = driver / 'OriginalAcceleratorABI.h'
for path in (source, header):
    if not path.is_file():
        sys.exit('build input missing: ' + str(path))

cxx_record = ROOT / BASE / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
if not cxx_record.is_file():
    sys.exit(f'missing XNU build record: {cxx_record}; run the kernel recipe first')
recipe = json.loads(cxx_record.read_text().strip().rstrip(','))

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
undefined = []
for line in subprocess.run(NM + ['-u', obj], capture_output=True, text=True, check=True).stdout.splitlines():
    for field in line.split():
        if field.startswith('__ZN%d%s' % (len(BASE_CLASS), BASE_CLASS)):
            undefined.append(field)
undefined = sorted(set(undefined))
if len(undefined) != 3:
    sys.exit('expected three %s imports, found %d: %s' % (BASE_CLASS, len(undefined), ', '.join(undefined)))

# Sort them the way the audit plan names them: constructor alias, destructor, metaclass.
constructors = [s for s in undefined if 'C2E' in s or 'C1E' in s]
destructors = [s for s in undefined if 'D2E' in s or 'D1E' in s]
metaclasses = [s for s in undefined if s.endswith('10gMetaClassE')]
if len(constructors) != 1 or len(destructors) != 1 or len(metaclasses) != 1:
    sys.exit('unrecognised base imports: ' + ', '.join(undefined))
bindings = [(constructors[0], plan['protected_compatible_constructor_aliases'][0]),
            (destructors[0], plan['nondeleting_destructor']),
            (metaclasses[0], plan['metaclass'])]

# 3. an assembly stub per import: a branch to the audited original address. The kernel is linked at a
# fixed slide, so these are in branch range (the prelink step resolves them; there is no veneer).
assembly = out / 'original-bindings.S'
lines = ['\t.section __TEXT,__text,regular,pure_instructions', '\t.p2align 2']
for symbol, address in bindings:
    lines += ['\t.globl %s' % symbol, '%s:' % symbol, '\tb %s' % address, '']
assembly.write_text('\n'.join(lines))

bindings_obj = out / 'original-bindings.o'
result = subprocess.run(command[:1] + ['-c', str(assembly), '-o', str(bindings_obj)],
                        cwd=recipe['directory'], capture_output=True, text=True)
if result.returncode:
    sys.exit('original-bindings.S:\n' + result.stderr[-2500:])

# 4. stage the class's static initializer out of __mod_init_func and globalize it.
late = out / (CLASS + '.late.o')
shutil.copyfile(obj, late)
subprocess.run(OBJCOPY + ['--remove-section=__DATA,__mod_init_func',
                          '--globalize-symbol=__GLOBAL__sub_I_%s.cpp' % CLASS,
                          str(late)], check=True)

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
