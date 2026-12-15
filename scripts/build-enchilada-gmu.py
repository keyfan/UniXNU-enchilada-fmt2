#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the board GPU and display objects (SDM845 GCC votes, GPUCC, DISPCC, the panel power sequence, the apps RSC transport, the first RPMh voter that uses it, the command DB reader that hands that voter its address, the caller that joins the three, the UFS host, the DSI link, the DSI command transport, the display order, the GMU firmware image, the SQE firmware image, GMU SMMU, GMU, the board spans, the window binder, the window adapters, the order, the board entry) into one archive.

The twenty-five board sources are plain C and call the pinned kits/AdrenoFirmware HFI transport. Those kit
objects are deliberately NOT compiled here: component:Adreno650 (scripts/build-adreno650.py) already
compiles AdrenoFirmware.c, AdrenoHfi.c, AdrenoHfiStartup.c and AdrenoHfiVotes.c into
build/adreno740/libAdreno740.a, and both archives are force-loaded into the kernel, so a second copy
here would define every one of those symbols twice. This archive is board code only.

Two sources are generated images rather than hand-written code:

  Sdm845GmuFirmware.c  from firmware/a630_gmu.bin by scripts/gen-gmu-firmware.py
  Sdm845SqeFirmware.c  from firmware/a630_sqe.fw  by scripts/gen-sqe-firmware.py

Both are data the driver copies (the GMU image into the GMU's firmware region, the SQE image into the
CP's instruction buffer), and the archive has to carry them because a payload has no file system to
read them from. Each generator checks its blob's size and SHA-256 first; the SQE one also strips the
four-byte file header and pins the microcode version word. Compilation reuses the XNU build record of
an existing kernel C file so the flags, include paths and target triple are exactly the kernel's; only
the source and the output object are substituted.
"""
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/enchilada-gmu'
# The board package is package/ in the device repository and kits/<board.kit>/ in the assembled
# tree, where tree/package belongs to the base repository (the base has no package/ here, so the
# tree's package link is the DEVICE package: feeds.py names the base one `main` and the device one
# `device`, and only the `main` kind is linked at the tree root). Resolve it by a file only this
# board carries, so the recipe works from either layout without an environment variable.
BOARD = next((path.parent for path in sorted((ROOT / 'kits').glob('*/Sdm845Gmu.c'))), ROOT / 'package')
PACKAGE = Path(os.environ.get('ENCHILADA_PACKAGE', str(BOARD)))


def archiver():
    """The archiver, without assuming the host that runs this script.

    $AR wins; otherwise llvm-ar or ar on PATH; on macOS the xcrun shim.  The kernel
    build's record supplies the compiler, but never the binutils.
    """
    override = os.environ.get('AR')
    if override:
        return [override]
    for candidate in ('llvm-ar', 'ar', 'gar'):
        found = shutil.which(candidate)
        if found:
            return [found]
    if shutil.which('xcrun'):
        return ['xcrun', 'ar']
    raise SystemExit('no archiver on PATH and no $AR override')

OUT.mkdir(parents=True, exist_ok=True)
RECORD = ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'


def load_firmware_generator():
    script = ROOT / 'scripts/gen-gmu-firmware.py'
    spec = importlib.util.spec_from_file_location('gen_gmu_firmware', script)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def load_sqe_generator():
    script = ROOT / 'scripts/gen-sqe-firmware.py'
    spec = importlib.util.spec_from_file_location('gen_sqe_firmware', script)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


SOURCES = [
    (PACKAGE / 'Sdm845Gcc.c', OUT / 'Sdm845Gcc.o'),
    (PACKAGE / 'Sdm845Gpucc.c', OUT / 'Sdm845Gpucc.o'),
    (PACKAGE / 'Sdm845Dispcc.c', OUT / 'Sdm845Dispcc.o'),
    (PACKAGE / 'Sdm845PanelPower.c', OUT / 'Sdm845PanelPower.o'),
    (PACKAGE / 'Sdm845Rsc.c', OUT / 'Sdm845Rsc.o'),
    (PACKAGE / 'Sdm845Rpmpd.c', OUT / 'Sdm845Rpmpd.o'),
    (PACKAGE / 'Sdm845CmdDb.c', OUT / 'Sdm845CmdDb.o'),
    (PACKAGE / 'Sdm845CornerVote.c', OUT / 'Sdm845CornerVote.o'),
    (PACKAGE / 'Sdm845Ufs.c', OUT / 'Sdm845Ufs.o'),
    (PACKAGE / 'Sdm845UfsPower.c', OUT / 'Sdm845UfsPower.o'),
    (PACKAGE / 'Sdm845DsiLink.c', OUT / 'Sdm845DsiLink.o'),
    (PACKAGE / 'Sdm845DsiPanel.c', OUT / 'Sdm845DsiPanel.o'),
    (PACKAGE / 'Sdm845DisplayBringUp.c', OUT / 'Sdm845DisplayBringUp.o'),
    (OUT / 'Sdm845GmuFirmware.c', OUT / 'Sdm845GmuFirmware.o'),
    (OUT / 'Sdm845SqeFirmware.c', OUT / 'Sdm845SqeFirmware.o'),
    (PACKAGE / 'Sdm845Gmu.c', OUT / 'Sdm845Gmu.o'),
    (PACKAGE / 'Sdm845GmuSmmu.c', OUT / 'Sdm845GmuSmmu.o'),
    (PACKAGE / 'Sdm845GmuSmmuTable.c', OUT / 'Sdm845GmuSmmuTable.o'),
    (PACKAGE / 'Sdm845GmuBoardConfig.c', OUT / 'Sdm845GmuBoardConfig.o'),
    (PACKAGE / 'Sdm845GmuPlatform.c', OUT / 'Sdm845GmuPlatform.o'),
    (PACKAGE / 'Sdm845GpuWindows.c', OUT / 'Sdm845GpuWindows.o'),
    (PACKAGE / 'Sdm845GpuBringUp.c', OUT / 'Sdm845GpuBringUp.o'),
    (PACKAGE / 'Sdm845GpuBoot.c', OUT / 'Sdm845GpuBoot.o'),
    (PACKAGE / 'Sdm845GpuStart.c', OUT / 'Sdm845GpuStart.o'),
    (PACKAGE / 'Sdm845GpuProbe.c', OUT / 'Sdm845GpuProbe.o'),
    (PACKAGE / 'Sdm845GpuAttach.c', OUT / 'Sdm845GpuAttach.o'),
    (PACKAGE / 'Sdm845KernelHooks.c', OUT / 'Sdm845KernelHooks.o'),
]

# Every kit header a board source includes has to name its directory here.  The kernel
# build runs this recipe from the assembled tree, where the package appears as
# kits/enchilada and each kit keeps its own name, so a missing entry is a "file not found"
# that only the kernel job can see (the host build gets -I per test from
# run-board-tests.py).  Sdm845GmuSmmuTable.h is the first board header that includes a kit
# other than AdrenoFirmware: kits/ArmSmmu4K/ArmSmmu4K.h.
# SDM845_GPU_KERNEL turns on the kernel entry in Sdm845KernelHooks.c -- the one
# place in this archive that calls into XNU (ml_io_map, kprintf,
# PE_parse_boot_argn).  It is defined here and only here: the host tests compile
# the same file through run-driver-tests.py without it, because they have no
# ml_io_map and adding one to test a hook would test the stub, not the board.
EXTRA = ['-I', str(PACKAGE), '-I', str(OUT), '-I', str(ROOT / 'kits/AdrenoFirmware'),
         '-I', str(ROOT / 'kits/ArmSmmu4K'), '-DSDM845_GPU_KERNEL=1',
         '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unknown-warning-option']

# The XNU record is the Objective-C++ compile of IOPlatformExpert.cpp: it names `-xc++`,
# `--driver-mode=g++` and the C++ language flags.  The board sources are plain C, and
# compiling them as C++ would reject C constructs the kernel itself accepts (a `{0}`
# initializer, a `void *` conversion) and mangle nothing useful.  These are the flags that
# only make sense for C++; the language switches to C11 in the loop below.
CXX_ONLY = ('--driver-mode=g++', '-fsized-deallocation', '-fc++-static-destructors=none',
            '-fno-rtti', '-fno-exceptions', '-fno-c++-static-destructors', '-fapple-kext')


def run(command, **kwargs):
    return subprocess.check_output([str(v) for v in command], timeout=180, **kwargs)


def main():
    if not RECORD.exists():
        raise SystemExit(f'missing XNU build record: {RECORD}')
    load_firmware_generator().generate(out_dir=OUT, quiet=True)
    load_sqe_generator().generate(out_dir=OUT, quiet=True)
    record = json.loads(RECORD.read_text().strip().rstrip(','))
    arguments = record['arguments']
    for source, obj in SOURCES:
        if not source.exists():
            raise SystemExit(f'missing source: {source}')
        command, i = [], 0
        while i < len(arguments):
            arg = arguments[i]
            if arg == record['file']:
                command.append(str(source))
            elif arg == '-xc++':
                command.append('-xc')
            elif arg.startswith('-std=gnu++'):
                command.append('-std=gnu11')
            elif arg in CXX_ONLY:
                pass
            elif arg == '-o':
                command += ['-o', str(obj)]
                i += 1
            elif arg == '-Xclang' and arguments[i + 1].startswith('-W'):
                i += 1
            elif arg.startswith('-W'):
                pass
            else:
                command.append(arg)
            i += 1
        run(command + EXTRA, cwd=record['directory'])
    archive = OUT / 'libEnchiladaGmu.a'
    if archive.exists():
        archive.unlink()
    run(archiver() + ['rcs', str(archive)] + [str(obj) for _, obj in SOURCES])
    print(f'{archive} ({archive.stat().st_size} bytes)')


if __name__ == '__main__':
    main()
