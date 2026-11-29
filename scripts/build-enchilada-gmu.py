#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the board GPU and display objects (SDM845 GCC votes, GPUCC, DISPCC, the panel power sequence, the DSI link, the DSI command transport, GMU SMMU, GMU, the board spans, the window binder, the window adapters, the order, the board entry) into one archive.

The thirteen board sources are plain C and call the pinned kits/AdrenoFirmware HFI transport. Those kit
objects are deliberately NOT compiled here: component:Adreno650 (scripts/build-adreno650.py) already
compiles AdrenoFirmware.c, AdrenoHfi.c, AdrenoHfiStartup.c and AdrenoHfiVotes.c into
build/adreno740/libAdreno740.a, and both archives are force-loaded into the kernel, so a second copy
here would define every one of those symbols twice. This archive is board code only.
Compilation reuses the XNU build record of an existing kernel C file so the flags, include paths and
target triple are exactly the kernel's; only the source and the output object are substituted.
"""
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/enchilada-gmu'
OUT.mkdir(parents=True, exist_ok=True)
RECORD = ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'

SOURCES = [
    (ROOT / 'package/Sdm845Gcc.c', OUT / 'Sdm845Gcc.o'),
    (ROOT / 'package/Sdm845Gpucc.c', OUT / 'Sdm845Gpucc.o'),
    (ROOT / 'package/Sdm845Dispcc.c', OUT / 'Sdm845Dispcc.o'),
    (ROOT / 'package/Sdm845PanelPower.c', OUT / 'Sdm845PanelPower.o'),
    (ROOT / 'package/Sdm845DsiLink.c', OUT / 'Sdm845DsiLink.o'),
    (ROOT / 'package/Sdm845DsiPanel.c', OUT / 'Sdm845DsiPanel.o'),
    (ROOT / 'package/Sdm845Gmu.c', OUT / 'Sdm845Gmu.o'),
    (ROOT / 'package/Sdm845GmuSmmu.c', OUT / 'Sdm845GmuSmmu.o'),
    (ROOT / 'package/Sdm845GmuBoardConfig.c', OUT / 'Sdm845GmuBoardConfig.o'),
    (ROOT / 'package/Sdm845GmuPlatform.c', OUT / 'Sdm845GmuPlatform.o'),
    (ROOT / 'package/Sdm845GpuWindows.c', OUT / 'Sdm845GpuWindows.o'),
    (ROOT / 'package/Sdm845GpuBringUp.c', OUT / 'Sdm845GpuBringUp.o'),
    (ROOT / 'package/Sdm845GpuProbe.c', OUT / 'Sdm845GpuProbe.o'),
]

EXTRA = ['-I', str(ROOT / 'package'), '-I', str(ROOT / 'kits/AdrenoFirmware'),
         '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unknown-warning-option']


def run(command, **kwargs):
    return subprocess.check_output([str(v) for v in command], timeout=180, **kwargs)


def main():
    if not RECORD.exists():
        raise SystemExit(f'missing XNU build record: {RECORD}')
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
    run(['llvm-ar', 'rcs', str(archive)] + [str(obj) for _, obj in SOURCES])
    print(f'{archive} ({archive.stat().st_size} bytes)')


if __name__ == '__main__':
    main()
