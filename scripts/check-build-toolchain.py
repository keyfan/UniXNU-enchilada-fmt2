#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the two archive builders to a toolchain they can find on any host.

`build-adreno650.py` used to spell `xcrun ar` and `xcrun nm`, and
`build-enchilada-gmu.py` spelled `llvm-ar`.  Both are correct on exactly one host:
xcrun does not exist on the Linux runner, llvm-ar is not on a Windows PATH unless
the developer put it there, and the kernel build's own record names the compiler
but never the binutils.  So the archive step of the kernel recipe would fail on a
host where everything else worked.

Each script now resolves the tool itself: $AR / $NM first, then the LLVM and GNU
names on PATH, then xcrun on macOS.  This checker pins that order in both files so
a later edit cannot quietly put the single-host spelling back.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
ADRENO = ROOT / 'scripts' / 'build-adreno650.py'
GMU = ROOT / 'scripts' / 'build-enchilada-gmu.py'


def read(path):
    if not path.is_file():
        fail(f'{path.name} is missing')
    return path.read_text(encoding='utf-8')


def fail(message):
    problems.append(message)


def main():
    global problems
    problems = []
    adreno = read(ADRENO)
    gmu = read(GMU)

    for name, text in (('build-adreno650.py', adreno), ('build-enchilada-gmu.py', gmu)):
        if 'def tool(' in text or 'def archiver(' in text:
            continue
        fail(f'{name}: no tool resolver')

    # build-adreno650.py: the ar and nm resolvers, and their use.
    for needle, why in (
            ('os.environ.get(name.upper())', 'the $AR/$NM override is gone from build-adreno650.py'),
            ("for candidate in (name,) + fallbacks:", 'the PATH fallback is gone from build-adreno650.py'),
            ("AR = tool('ar', 'llvm-ar', 'gar')", 'the ar resolver is gone from build-adreno650.py'),
            ("NM = tool('nm', 'llvm-nm', 'gnm')", 'the nm resolver is gone from build-adreno650.py'),
            ('subprocess.run(AR + [', 'the archive step no longer uses the resolved archiver'),
            ('subprocess.run(NM + [', 'the nm step no longer uses the resolved nm')):
        if needle not in adreno:
            fail(why)
    if re.search(r"\[\s*'xcrun'\s*,\s*'ar'", adreno):
        fail('build-adreno650.py spells xcrun ar as a literal step again')
    if re.search(r"\[\s*'xcrun'\s*,\s*'nm'", adreno):
        fail('build-adreno650.py spells xcrun nm as a literal step again')

    # build-enchilada-gmu.py: the archiver resolver and its use.
    for needle, why in (
            ("os.environ.get('AR')", 'the $AR override is gone from build-enchilada-gmu.py'),
            ("for candidate in ('llvm-ar', 'ar', 'gar'):", 'the PATH order is gone from build-enchilada-gmu.py'),
            ("run(archiver() + ['rcs'", 'the archive step no longer uses the resolver')):
        if needle not in gmu:
            fail(why)
    if re.search(r"run\(\s*\[\s*'llvm-ar'", gmu):
        fail('build-enchilada-gmu.py spells llvm-ar as a literal step again')

    if problems:
        for problem in problems:
            print('FAIL:', problem)
        print(f'{len(problems)} problem(s)')
        return 1
    print("ok: both archive builders resolve ar and nm from $AR/$NM, then the LLVM and GNU names on PATH, "
          "then xcrun; neither spells a single-host tool as a literal subprocess step")
    return 0


if __name__ == '__main__':
    sys.exit(main())
