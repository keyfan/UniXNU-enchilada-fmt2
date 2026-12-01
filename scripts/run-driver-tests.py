#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build and run the driver's host C++ tests in ``drivers/Adreno650/tests``.

These tests were written to run on a developer machine, but nothing in this
repository ever built them: the macOS side compiled them by hand, and the CI
workflow ran only ``scripts/run-board-tests.py``, which covers ``package/``.  A
test nobody builds is a claim nobody checks, and the first time this script was
run four of them did not compile and three more asserted things the driver had
never done.  Every one of those was a defect in the test, not in the driver.

The table is explicit rather than discovered, for the same reason
``run-board-tests.py``'s is: a test's link set is a statement about the
production code it exercises.  ``test_ring`` links the preemption record writer
on purpose; a discovered table would quietly drop it the day the test stopped
calling ``setPreempt``.

Three of the driver's translation units are AArch64-only and are never linked
here: ``NativeAdrenoPreempt.cpp`` compiles now that its one ``dsb`` is guarded,
``NativeAdrenoCpu.cpp`` reads AArch64 system registers, and the IOKit class
implementations (``NativeAdrenoService``, ``NativeAdrenoPublish``, ...) need the
real IOKit.  Tests that reach those classes through a memory descriptor are not
in the table; they belong to the macOS build.

Usage:
    python scripts/run-driver-tests.py             # build and run all of them
    python scripts/run-driver-tests.py --list      # print the table and exit
    python scripts/run-driver-tests.py test_ring   # one test
"""
import argparse
import os
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
BUILD = ROOT / 'build' / 'host'
DRIVER = 'drivers/Adreno650'
STUB = f'{DRIVER}/tests/hoststub'

# The host build is C++ over the same fake register files the package tests use.
COMMON = [
    '-std=c++17', '-Wall', '-Wextra', '-Werror',
    '-include', f'{STUB}/posix_shim.h',
    '-I', STUB, '-I', DRIVER, '-I', f'{DRIVER}/tests',
    '-I', 'kits/AdrenoPM4', '-I', 'kits/ArmSmmu4K', '-I', 'kits/AdrenoFirmware',
]
WITH_PACKAGE = COMMON + ['-I', 'package']

# Every test also links these: the weak kernel services, the timebase the spin
# header declares, and the preemption record writers (pure code, in a file whose
# only AArch64 instruction is guarded).
BASE_SOURCES = [
    f'{DRIVER}/tests/HostKernelHooks.cpp',
    f'{DRIVER}/tests/hoststub/host_stubs.cpp',
]

TESTS = {
    'test_board': COMMON + [f'{DRIVER}/NativeAdrenoBoard.cpp',
                            f'{DRIVER}/tests/test_board.cpp'],
    'test_cpinit': COMMON + [f'{DRIVER}/NativeAdrenoCpInit.cpp',
                             f'{DRIVER}/NativeAdrenoRing.cpp',
                             f'{DRIVER}/NativeAdrenoPreempt.cpp',
                             f'{DRIVER}/tests/test_cpinit.cpp'],
    # The platform joins the GMU windows and the SHA-256 service, and its test
    # includes NativeAdrenoGmuPlatform.h, which names a package header.
    'test_gmuplatform': WITH_PACKAGE + [f'{DRIVER}/NativeAdrenoGmuPlatform.cpp',
                                        f'{DRIVER}/NativeAdrenoSha256.cpp',
                                        f'{DRIVER}/tests/test_gmuplatform.cpp'],
    'test_gpu': COMMON + [f'{DRIVER}/NativeAdrenoGpu.cpp',
                          f'{DRIVER}/NativeAdrenoRing.cpp',
                          f'{DRIVER}/NativeAdrenoCpInit.cpp',
                          f'{DRIVER}/NativeAdrenoIrq.cpp',
                          f'{DRIVER}/NativeAdrenoTimer.cpp',
                          f'{DRIVER}/NativeAdrenoPreempt.cpp',
                          f'{DRIVER}/tests/test_gpu.cpp'],
    # The GMU's two fatal words as the names their masks are written in.
    'test_gmufault': COMMON + [f'{DRIVER}/NativeAdrenoGmuFault.cpp',
                               f'{DRIVER}/tests/test_gmufault.cpp'],
    'test_irq': COMMON + [f'{DRIVER}/NativeAdrenoIrq.cpp',
                          f'{DRIVER}/tests/test_irq.cpp'],
    'test_pwrup': COMMON + [f'{DRIVER}/NativeAdrenoPwrup.cpp',
                            f'{DRIVER}/tests/test_pwrup.cpp'],
    # setPreempt() writes a record through the same writers the CP reads back.
    'test_ring': COMMON + [f'{DRIVER}/NativeAdrenoRing.cpp',
                           f'{DRIVER}/NativeAdrenoPreempt.cpp',
                           f'{DRIVER}/tests/test_ring.cpp'],
    'test_sha256': COMMON + [f'{DRIVER}/NativeAdrenoFirmware.cpp',
                             f'{DRIVER}/NativeAdrenoSha256.cpp',
                             f'{DRIVER}/tests/test_sha256.cpp'],
    'test_timer': COMMON + [f'{DRIVER}/NativeAdrenoTimer.cpp',
                            f'{DRIVER}/tests/test_timer.cpp'],
    'test_vm_alias': COMMON + [f'{DRIVER}/tests/test_vm_alias.cpp'],
}


def compile_pm4(clang):
    """AdrenoPM4.c is C, and clang++ refuses a .c input with -Werror,-Wdeprecated."""
    obj = BUILD / 'AdrenoPM4.o'
    result = subprocess.run([clang, '-std=c11', '-Wall', '-Wextra', '-Werror',
                             '-I', 'kits/AdrenoPM4', 'kits/AdrenoPM4/AdrenoPM4.c',
                             '-c', '-o', str(obj)],
                            cwd=ROOT, capture_output=True, text=True)
    return obj if result.returncode == 0 else None, result.stderr


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('tests', nargs='*', help='test names (default: all)')
    parser.add_argument('--list', action='store_true', help='print the table and exit')
    parser.add_argument('--clang', default=os.environ.get('CXX', 'clang++'))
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

    BUILD.mkdir(parents=True, exist_ok=True)
    obj, error = compile_pm4(args.clang.replace('clang++', 'clang'))
    if obj is None:
        print(f'BUILD FAIL AdrenoPM4.c\n{error.strip()[:800]}')
        return 1

    env = dict(os.environ)
    env['PYTHONIOENCODING'] = 'utf-8'
    # The Windows toolchain is a DLL build: a test executable finds its runtime
    # only beside the compiler that linked it, so the compiler's directory leads
    # PATH for both the build and the run.  On Linux this is a harmless no-op.
    env['PATH'] = str(pathlib.Path(args.clang).resolve().parent) + os.pathsep + env.get('PATH', '')
    failures = []
    for name in names:
        exe = BUILD / name
        sources = [s for s in BASE_SOURCES if s.endswith('HostKernelHooks.cpp')]
        # test_gmuplatform has no preemption use; the stub file is harmless either way.
        sources += [s for s in BASE_SOURCES if not s.endswith('HostKernelHooks.cpp')]
        command = [args.clang] + TESTS[name] + sources + [str(obj), '-o', str(exe)]
        build = subprocess.run(command, cwd=ROOT, capture_output=True, text=True,
                               encoding='utf-8', errors='replace', env=env)
        if build.returncode != 0:
            failures.append((name, 'build', build.stderr.strip()[:800]))
            print(f'BUILD FAIL {name}')
            continue
        run = subprocess.run([str(exe)], cwd=ROOT, capture_output=True, text=True,
                             encoding='utf-8', errors='replace', env=env)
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
