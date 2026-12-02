#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build and run every host test in ``package/``.

The tests are plain C over fake register files: they need no XNU headers and no
AArch64 target, so they run on any developer machine and on the Linux runner.
This script exists because the workflow used to carry its own copy of the
compile lines, and the copy drifted: when ``Sdm845DisplayBringUp`` started
linking the corner-vote chain, the workflow still linked it alone and CI failed
with three undefined references while every local run passed.

The table is explicit rather than discovered because a test's link set is a
statement about the production code it exercises: ``test_sdm845displaybringup``
links the whole vote chain on purpose, and a test that silently stopped linking
one module would still compile if the fake happened to satisfy the symbol.

Usage:
    python scripts/run-board-tests.py            # build and run all of them
    python scripts/run-board-tests.py --list     # print the table and exit
    python scripts/run-board-tests.py test_sdm845rsc
"""
import argparse
import os
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
BUILD = ROOT / 'build' / 'host'
COMMON = ['-std=c11', '-Wall', '-Wextra', '-Werror', '-I', 'package']
WITH_KITS = COMMON + ['-I', 'kits/AdrenoFirmware']
# The GMU's context tables are built by kits/ArmSmmu4K, and the GPU entry points under test
# reach Sdm845GmuSmmuTableFromConfig, so every test that links one of them links both.
SMMU = ['-I', 'kits/ArmSmmu4K', 'package/Sdm845GmuSmmuTable.c', 'kits/ArmSmmu4K/ArmSmmu4K.c']
HFI = ['package/test_sdm845gmu_hfi.c', 'kits/AdrenoFirmware/AdrenoFirmware.c',
       'kits/AdrenoFirmware/AdrenoHfiStartup.c', 'kits/AdrenoFirmware/AdrenoHfiVotes.c']

TESTS = {
    'test_sdm845gcc': COMMON + ['package/Sdm845Gcc.c', 'package/test_sdm845gcc.c'],
    'test_sdm845gmuboardconfig': WITH_KITS + ['package/Sdm845GmuBoardConfig.c',
                                              'package/test_sdm845gmuboardconfig.c'],
    'test_sdm845gmufirmware': WITH_KITS + ['-I', 'build/enchilada-gmu', 'package/Sdm845GmuBoardConfig.c',
                                           'build/enchilada-gmu/Sdm845GmuFirmware.c',
                                           'package/test_sdm845gmufirmware.c'],
    'test_sdm845gpucc': COMMON + ['package/Sdm845Gpucc.c', 'package/test_sdm845gpucc.c'],
    'test_sdm845dispcc': COMMON + ['package/Sdm845Dispcc.c', 'package/test_sdm845dispcc.c'],
    'test_sdm845panelpower': COMMON + ['package/Sdm845PanelPower.c', 'package/test_sdm845panelpower.c'],
    'test_sdm845dsilink': COMMON + ['package/Sdm845DsiLink.c', 'package/test_sdm845dsilink.c'],
    'test_sdm845dsipanel': COMMON + ['package/Sdm845DsiPanel.c', 'package/test_sdm845dsipanel.c'],
    # The display composition test runs the four display stages in one call over one fake board.
    # The bring-up votes a corner before the first clock gate, so it links the whole vote chain
    # (table, voter, transport) rather than a stub: its corner case asserts the TCS command words.
    'test_sdm845displaybringup': COMMON + ['package/Sdm845DisplayBringUp.c',
                                           'package/Sdm845Dispcc.c', 'package/Sdm845DsiLink.c',
                                           'package/Sdm845PanelPower.c', 'package/Sdm845DsiPanel.c',
                                           'package/Sdm845Gcc.c', 'package/Sdm845CornerVote.c',
                                           'package/Sdm845CmdDb.c', 'package/Sdm845Rpmpd.c',
                                           'package/Sdm845Rsc.c',
                                           'package/test_sdm845displaybringup.c'],
    'test_sdm845rsc': COMMON + ['package/Sdm845Rsc.c', 'package/test_sdm845rsc.c'],
    # The voter is linked against the real transport, not a stub: its test asserts the
    # TCS command words one corner vote leaves behind.
    'test_sdm845rpmpd': COMMON + ['package/Sdm845Rsc.c', 'package/Sdm845Rpmpd.c',
                                  'package/test_sdm845rpmpd.c'],
    # The command DB reader builds its table in memory: the window base is a parameter,
    # so the test can put the 144-byte header anywhere.
    'test_sdm845cmddb': COMMON + ['package/Sdm845CmdDb.c', 'package/test_sdm845cmddb.c'],
    # The chain, end to end: the reader, the voter and the transport together against
    # one fake table and one fake TCS window.
    'test_sdm845cornervote': COMMON + ['package/Sdm845CornerVote.c', 'package/Sdm845CmdDb.c',
                                       'package/Sdm845Rpmpd.c', 'package/Sdm845Rsc.c',
                                       'package/test_sdm845cornervote.c'],
    # The UFS controller as a memory window: registers, a four-slot UTRL ring and the
    # command descriptors, all behind one fake.
    'test_sdm845ufs': COMMON + ['package/Sdm845Ufs.c', 'package/test_sdm845ufs.c'],
    # The GCC side of UFS: the PHY domain and the seven halt-reporting branches,
    # modelled as a register file whose clock-off bits only clear on a write.
    'test_sdm845ufspower': COMMON + ['package/Sdm845UfsPower.c', 'package/test_sdm845ufspower.c'],
    'test_sdm845gmusmmu': COMMON + ['package/Sdm845GmuSmmu.c', 'package/test_sdm845gmusmmu.c'],
    # The tables the context bank is installed with: built by the SMMU kit, walked back here
    # through the raw pool so every span's leaves have to reach the physical page the caller
    # named, at the attribute index the installed MAIR describes.
    'test_sdm845gmusmmutable': WITH_KITS + ['-I', 'kits/ArmSmmu4K',
                                         'package/Sdm845GmuSmmuTable.c',
                                         'package/Sdm845GmuBoardConfig.c',
                                         'package/Sdm845GmuSmmu.c',
                                         'kits/ArmSmmu4K/ArmSmmu4K.c',
                                         'package/test_sdm845gmusmmutable.c'],
    # One cold boot, both compositions: the GPU path and the display path share one GPLL0
    # register, so this is the only test that can see an order-dependent clobber.
    'test_sdm845bootpath': WITH_KITS + SMMU + ['-I', 'build/enchilada-gmu',
                                        'package/Sdm845DisplayBringUp.c', 'package/Sdm845Dispcc.c',
                                        'package/Sdm845DsiLink.c', 'package/Sdm845PanelPower.c',
                                        'package/Sdm845DsiPanel.c', 'package/Sdm845Gcc.c',
                                        'package/Sdm845CornerVote.c', 'package/Sdm845CmdDb.c',
                                        'package/Sdm845Rpmpd.c', 'package/Sdm845Rsc.c',
                                        'package/Sdm845Gpucc.c', 'package/Sdm845GmuSmmu.c',
                                        'package/Sdm845Gmu.c', 'package/Sdm845GmuBoardConfig.c',
                                        'package/Sdm845GmuPlatform.c', 'package/Sdm845GpuWindows.c',
                                        'package/Sdm845GpuBringUp.c', 'package/Sdm845GpuProbe.c',
                                        'build/enchilada-gmu/Sdm845GmuFirmware.c',
                                        'package/test_sdm845bootpath.c'] + HFI,
    'test_sdm845gmuplatform': WITH_KITS + ['package/Sdm845GmuPlatform.c',
                                           'package/test_sdm845gmuplatform.c'],
    # The loader test feeds the real image through the legacy bulk copy, so it needs the
    # generated source.
    'test_sdm845gmu': WITH_KITS + ['-I', 'build/enchilada-gmu', 'package/Sdm845Gmu.c',
                                   'build/enchilada-gmu/Sdm845GmuFirmware.c',
                                   'package/test_sdm845gmu.c'] + HFI,
    'test_sdm845gpubringup': WITH_KITS + ['package/Sdm845GpuBringUp.c', 'package/Sdm845Gcc.c',
                                          'package/Sdm845Gpucc.c', 'package/Sdm845GmuSmmu.c',
                                          'package/Sdm845Gmu.c',
                                          'package/test_sdm845gpubringup.c'] + HFI,
    'test_sdm845gpuprobe': WITH_KITS + SMMU + ['package/Sdm845GpuProbe.c', 'package/Sdm845GpuBringUp.c',
                                        'package/Sdm845GmuBoardConfig.c', 'package/Sdm845GmuSmmu.c',
                                        'package/Sdm845Gcc.c', 'package/Sdm845Gpucc.c',
                                        'package/Sdm845Gmu.c',
                                        'package/test_sdm845gpuprobe.c'] + HFI,
    'test_sdm845gpustart': WITH_KITS + SMMU + [
        'package/Sdm845GpuStart.c',
        'package/Sdm845GpuBoot.c',
        'package/Sdm845GpuProbe.c',
        'package/Sdm845GpuBringUp.c',
        'package/Sdm845GmuBoardConfig.c',
        'package/Sdm845GmuSmmu.c',
        'package/Sdm845Gcc.c',
        'package/Sdm845Gpucc.c',
        'package/Sdm845Gmu.c',
        'package/Sdm845Rsc.c',
        'package/Sdm845CmdDb.c',
        'package/Sdm845Rpmpd.c',
        'package/test_sdm845gpustart.c',
    ] + HFI,
    'test_sdm845gpuboot': WITH_KITS + SMMU + ['package/Sdm845GpuBoot.c', 'package/Sdm845GpuProbe.c',
                                       'package/Sdm845GpuBringUp.c', 'package/Sdm845GmuBoardConfig.c',
                                       'package/Sdm845GmuSmmu.c', 'package/Sdm845Gcc.c',
                                       'package/Sdm845Gpucc.c', 'package/Sdm845Gmu.c',
                                       'package/test_sdm845gpuboot.c'] + HFI,
    'test_sdm845gpuwindows': WITH_KITS + ['package/Sdm845GpuWindows.c', 'package/Sdm845GmuPlatform.c',
                                          'package/test_sdm845gpuwindows.c'],
    # The attach join drives the whole probe over one fake register file, so it needs every
    # stage and the generated firmware, plus the HFI double in place of the AArch64-only
    # transport.
    'test_sdm845gpuattach': WITH_KITS + SMMU + ['-I', 'build/enchilada-gmu', 'package/Sdm845GpuAttach.c',
                                         'package/Sdm845GpuProbe.c', 'package/Sdm845GpuBringUp.c',
                                         'package/Sdm845GmuBoardConfig.c', 'package/Sdm845GmuSmmu.c',
                                         'package/Sdm845Gcc.c', 'package/Sdm845Gpucc.c',
                                         'package/Sdm845Gmu.c',
                                         'build/enchilada-gmu/Sdm845GmuFirmware.c',
                                         'package/test_sdm845gpuattach.c'] + HFI,
    # The composition test runs the production steps end to end over one fake board: GCC,
    # GPUCC, the SMMU context bank and the GMU cold start with the real image, then the
    # first GPU_SET.
    'test_sdm845gpupath': WITH_KITS + SMMU + ['-I', 'build/enchilada-gmu', 'package/Sdm845Gcc.c',
                                       'package/Sdm845Gpucc.c', 'package/Sdm845GmuSmmu.c',
                                       'package/Sdm845Gmu.c', 'package/Sdm845GmuBoardConfig.c',
                                       'build/enchilada-gmu/Sdm845GmuFirmware.c',
                                       'package/Sdm845GmuPlatform.c', 'package/Sdm845GpuWindows.c',
                                       'package/Sdm845GpuBringUp.c', 'package/Sdm845GpuProbe.c',
                                       'package/test_sdm845gpupath.c'] + HFI,
    # The platform answers the components ask for by name: one module, one test, no
    # other object needed.
    'test_sdm845kernelhooks': COMMON + ['package/Sdm845KernelHooks.c',
                                        'package/test_sdm845kernelhooks.c'],
    # The payload test reads the four startup messages word by word, so it needs the encoder
    # itself and nothing that talks to a register.
    'test_sdm845hfipayload': WITH_KITS + ['package/Sdm845Gmu.c',
                                          'package/test_sdm845hfipayload.c'] + HFI,
    # Two joins that are header-only: the clock vote and the GX power-on.  They live
    # under tests/host because they are smoke tests over a fake register file rather
    # than unit tests of one module, and the checkers that describe them read them here.
    'clock_smoke': COMMON + ['-I', 'drivers/Adreno650', 'package/Sdm845Gcc.c', 'package/Sdm845Gpucc.c',
                             'tests/host/clock_smoke.c'],
    'power_smoke': WITH_KITS + ['-I', 'drivers/Adreno650', 'package/Sdm845Gmu.c', 'package/Sdm845CmdDb.c',
                                'package/test_sdm845gmu_hfi.c',
                                'kits/AdrenoFirmware/AdrenoFirmware.c',
                                'kits/AdrenoFirmware/AdrenoHfiStartup.c',
                                'kits/AdrenoFirmware/AdrenoHfiVotes.c',
                                'tests/host/power_smoke.c'],
    # The shim's command-DB inputs: the version is reported from the header, because nothing on this board can
    # read 0x861e0000 before the boot to learn the number a demand would want.
    'cmddb_inputs_smoke': WITH_KITS + ['-I', 'drivers/Adreno650', 'package/Sdm845CmdDb.c',
                                       'tests/host/cmddb_inputs_smoke.c'],
}


def run_generators():
    for script in ('scripts/gen-gmu-firmware.py', 'scripts/gen-sqe-firmware.py'):
        result = subprocess.run([sys.executable, script], cwd=ROOT, capture_output=True, text=True,
                                encoding='utf-8', errors='replace')
        if result.returncode != 0:
            print(f'GENERATOR FAIL {script}\n{result.stdout}{result.stderr}')
            return False
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('tests', nargs='*', help='test names (default: all)')
    parser.add_argument('--list', action='store_true', help='print the table and exit')
    parser.add_argument('--clang', default=os.environ.get('CC', 'clang'))
    args = parser.parse_args()

    names = args.tests or list(TESTS)
    if args.list:
        for name in names:
            print(name)
        return 0
    unknown = [name for name in names if name not in TESTS]
    if unknown:
        print('unknown test(s): ' + ', '.join(unknown))
        return 2
    if not run_generators():
        return 1

    BUILD.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    env['PYTHONIOENCODING'] = 'utf-8'
    failures = []
    for name in names:
        exe = BUILD / name
        build = subprocess.run([args.clang] + TESTS[name] + ['-o', str(exe)], cwd=ROOT,
                               capture_output=True, text=True, encoding='utf-8', errors='replace')
        if build.returncode != 0:
            failures.append((name, 'build', build.stderr.strip()[:800]))
            print(f'BUILD FAIL {name}')
            continue
        run = subprocess.run([str(exe)], cwd=ROOT, capture_output=True, text=True,
                             encoding='utf-8', errors='replace')
        line = (run.stdout.strip() or run.stderr.strip())
        print(f'{name}: exit={run.returncode} {line[:160]}')
        if run.returncode != 0:
            failures.append((name, 'run', line[:800]))
    for name, stage, detail in failures:
        print(f'FAIL {name} ({stage}): {detail}')
    print('failures', len(failures))
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
