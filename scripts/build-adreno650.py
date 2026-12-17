#!/usr/bin/env python3
"""Adreno650 (drivers/Adreno650, the NativeAdreno fork's a6xx half with a GMU) for this board:
build/adreno740/libAdreno740.a, the archive CONFIG_XNU_NATIVE_ADRENO links
(CONFIG_XNU_NATIVE_ADRENO_ARCHIVE), built from the component's own objects plus the SMMU, PM4 and
HFI kits.

The A740 name of the archive is not a mistake: scripts/build-xnu-4k-baseline.sh hard-codes
build/adreno740/libAdreno740.a for CONFIG_XNU_NATIVE_ADRENO and does not read
CONFIG_XNU_NATIVE_ADRENO_ARCHIVE, so the A650 objects are archived under that name.

What is deliberately absent, because this board does not have it: the alioth board package
(pipa/A650Gmu.c), its probe (GpuProbe.cpp, alioth_pcie.c) and its firmware arrays (GpuFirmwareA650.c).
The staged Metal accelerator (NativeAdrenoAccelerator.cpp, scripts/data/ioaccelerator-base-abi.json)
is built by scripts/build-adreno650-accelerator.py and appended to this archive afterwards: it needs
an assembly stub for its three original-base imports, which this list cannot express.
This board's GMU entry point is package/Sdm845Gmu.c, which travels with
scripts/build-enchilada-gmu.py instead, so a caller links against Sdm845GmuColdStart rather than
A650GmuColdStart.

No firmware is embedded here: the GMU, SQE and zap images are inputs of the board bring-up, not of
this archive.
"""
import json, os, re, shutil, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def tool(name, *fallbacks):
    """The archiver or nm, without assuming which host is running this.

    The kernel build gives the compiler, but not the binutils: macOS keeps them behind
    xcrun, the Linux runner has llvm-ar/llvm-nm or the GNU pair, and a Windows checkout
    has the LLVM-MinGW ones on PATH.  An explicit $AR/$NM still wins.
    """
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

out = ROOT / 'build/adreno740'
driver = Path(os.environ.get('ADRENO650_DRIVER', str(ROOT / 'drivers/Adreno650')))
KITS = Path(os.environ.get('ADRENO650_KITS', str(ROOT / 'kits')))
# The board package is package/ in the device repository itself and kits/<board.kit>/ in the
# assembled tree, where tree/package belongs to the base repository. Find it by a file only this
# board carries, so no environment variable has to name it.
BOARD = next((path.parent for path in sorted((ROOT / 'kits').glob('*/Sdm845Gmu.c'))), ROOT / 'package')
PACKAGE = Path(os.environ.get('ADRENO650_PACKAGE', str(BOARD)))

# The three upstream kits are chosen components, so their directories exist in the assembled tree.
sources = sorted(KITS.joinpath('ArmSmmu4K').glob('ArmSmmu4K*.c')) + [KITS / 'AdrenoPM4' / 'AdrenoPM4.c']
sources += [KITS / 'AdrenoFirmware' / (name + '.c')
            for name in ('AdrenoFirmware', 'AdrenoHfi', 'AdrenoHfiStartup', 'AdrenoHfiVotes')]
# The GPU half of NativeAdreno. These three were excluded until drivers/Adreno650/ShengGmu.h existed: they are written
# against the SM8550 ShengGmu ABI, which this board did not provide, so including them was a compile error. The shim
# now supplies that ABI as inline calls into package/Sdm845Gmu.c, package/Sdm845CmdDb.c and the board's startup tables,
# so they compile here and the archive finally carries the driver's own GMU service, platform and config.
# The first six are the service's own helpers, not the GPU half: the service calls parseReg/parseIommus, the firmware
# validator, the SHA-256 and the clock helpers, and the two IOService subclasses publish the windows the service binds.
# They were missing from this list, which the archive's own symbol audit caught only once the kernel job first ran it on
# Linux ("NativeAdreno symbols used but not built here" for exactly their symbols).
sources += [driver / (name + '.cpp') for name in (
    'NativeAdrenoBoard', 'NativeAdrenoSha256', 'NativeAdrenoFirmware', 'NativeAdrenoKernelTime',
    'NativeAdrenoGpuContext', 'NativeAdrenoSmmuContext', 'NativeAdrenoSmmuMemory',
    'NativeAdrenoMemory', 'NativeAdrenoCpu', 'NativeAdrenoVm', 'NativeAdrenoRing',
    'NativeAdrenoSubmit', 'NativeAdrenoTimer', 'NativeAdrenoUserClient', 'NativeAdrenoPublish',
    'NativeAdrenoCpInit', 'NativeAdrenoIrq', 'NativeAdrenoGmuContext', 'NativeAdrenoGmuMemory',
    'NativeAdrenoPreempt', 'NativeAdrenoGmuPlatform', 'NativeAdrenoGmuConfig',
    'NativeAdrenoGmuFault',
    'NativeAdrenoGmuService', 'NativeAdrenoSmmuService', 'NativeAdrenoService',
    'NativeAdrenoMetalPublish')]
# This board's GMU bring-up (package/Sdm845*.c) is NOT compiled here: it has its own archive entry,
# scripts/build-enchilada-gmu.py, and compiling it twice would put two definitions of every board
# symbol into the link. This archive is the component's own objects and kits.

missing = [str(source) for source in sources if not source.is_file()]
if missing:
    sys.exit('build inputs missing:\n  ' + '\n  '.join(missing))

BASE = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'
c_record = ROOT / BASE / 'bsd/DEVELOPMENT/bsd_init.o.json'
cxx_record = ROOT / BASE / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
for record in (c_record, cxx_record):
    if not record.is_file():
        sys.exit(f'missing XNU build record: {record}; run the kernel recipe first')
c_recipe = json.loads(c_record.read_text().strip().rstrip(','))
cxx_recipe = json.loads(cxx_record.read_text().strip().rstrip(','))
out.mkdir(parents=True, exist_ok=True)

objects = []
for source in sources:
    recipe = c_recipe if source.suffix == '.c' else cxx_recipe
    obj = out / (source.stem + ('.kit.o' if source.suffix == '.c' else '.o'))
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
    command += ['-I', str(ROOT / 'kits/AdrenoPM4'), '-I', str(ROOT / 'kits/ArmSmmu4K'),
                '-I', str(ROOT / 'kits/AdrenoFirmware'), '-I', str(KITS / 'AdrenoFirmware'),
                '-I', str(KITS / 'AdrenoPM4'), '-I', str(KITS / 'ArmSmmu4K'),
                '-I', str(ROOT / '.cache/xnu-work/osfmk'), '-I', str(driver), '-I', str(PACKAGE),
                '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-incompatible-sysroot',
                '-Wno-c99-designator', '-Wno-missing-designated-field-initializers',
                '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
                '-Wno-unnecessary-virtual-specifier']
    result = subprocess.run(command, cwd=recipe['directory'], capture_output=True, text=True)
    if result.returncode:
        sys.exit(str(source) + ':\n' + result.stderr[-2500:])
    objects.append(obj)

archive = out / 'libAdreno740.a'
archive.unlink(missing_ok=True)
subprocess.run(AR + ['rcs', archive, *objects], check=True)
print('PASS: %d NativeAdreno a650 objects archived' % len(objects))

# Every NativeAdreno or kit symbol the objects use must be defined by them; the rest is the kernel's.
# The four firmware globals are the one exception: scripts/gen-gmu-firmware.py and scripts/gen-sqe-firmware.py emit
# them into this board's own archive (build-enchilada-gmu.py), and the linker resolves them there. They must not be
# counted here, or the audit would demand a second copy of each image.
BOARD_SUPPLIED = ('_native_adreno_firmware_image', '_native_adreno_firmware_image_size',
                  '_native_adreno_sqe_firmware_image', '_native_adreno_sqe_firmware_image_size')
# The publish entry calls the staged accelerator through three weak names, and that class is compiled by
# scripts/build-adreno650-accelerator.py, which appends into this same archive after this audit: its undefined
# names belong to com.apple.iokit.IOGPUFamily, not to this component. They are expected here, and the recipe
# below refuses to skip.
STAGED_ACCELERATOR = ('__GLOBAL__sub_I_NativeAdrenoAccelerator.cpp',
                      '_native_adreno_accelerator_allocate', '_native_adreno_accelerator_instance_size')
nm = subprocess.run(NM + ['-gP', archive], capture_output=True, text=True, check=True).stdout.splitlines()
defined = {f.split()[0] for f in nm if len(f.split()) > 1 and f.split()[1] in 'TSDBC'}
undefined = {f.split()[0] for f in nm if len(f.split()) > 1 and f.split()[1] == 'U'}
pattern = r'NativeAdreno|native_adreno|ArmSmmu4K|AdrenoPM4|AdrenoHfi|AdrenoFirmware'
missing_symbols = sorted(s for s in undefined - defined
                         if re.search(pattern, s) and s not in BOARD_SUPPLIED
                         and s not in STAGED_ACCELERATOR)
if missing_symbols:
    sys.exit('NativeAdreno symbols used but not built here: ' + ', '.join(missing_symbols))
print('board-supplied: ' + ', '.join(BOARD_SUPPLIED))
required = ('_NativeAdrenoGpuContextBringup', '_NativeAdrenoGpuContextBuffers', '_NativeAdrenoGpuContextVm',
            '_native_adreno_publish', '_ArmSmmu4KAttachStreams', '_AdrenoPM4Type7',
            '_NativeAdrenoGmuContextBringupRoutes', '_NativeAdrenoGmuContextPayloads')
absent = [s for s in required if s not in defined]
if absent:
    sys.exit('Required definitions absent: ' + ', '.join(absent))
print('PASS: archive verified with %d objects' % len(objects))

# The staged accelerator needs an assembly stub for its three original-base imports, which the source list above cannot
# express, so it has its own recipe.  It appends into the archive this run just built, after the symbol audit: its
# undefined names belong to com.apple.iokit.IOGPUFamily, not to this component.
accelerator = ROOT / 'scripts' / 'build-adreno650-accelerator.py'
if accelerator.is_file():
    subprocess.run([sys.executable, str(accelerator)], check=True)
