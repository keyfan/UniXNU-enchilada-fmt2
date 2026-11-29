#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check the SoC OPP tables against the board startup table.

The SDM845 SoC layer declares the GPU and GMU operating points in
dts/sdm845.dtsi; the board cold start builds the HFI performance table from
the arrays in package/Sdm845Gmu.c.  The two live in different repositories, so
this check keeps them in step: every device-tree row must appear in the
startup arrays with the same RPMh level, and the startup arrays must not
invent a row the device tree does not offer.  The off row (0 Hz, level 0) is
exempt because Linux adds it at runtime and an OPP table cannot hold it.

Usage: python scripts/check-opp-tables.py [--soc ../UniXNU-sdm845-common]
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DTS = ROOT / 'dts/sdm845.dtsi'
STARTUP = ROOT / 'package/Sdm845Gmu.c'
OPP_ROW = re.compile(
    r'opp-(\d+)\s*\{\s*opp-hz\s*=\s*/bits/\s*64\s*<(\d+)>\s*;\s*'
    r'opp-level\s*=\s*<(0x[0-9a-fA-F]+|\d+)>\s*;\s*\}')
ARRAY = re.compile(r'static const uint(?:32|64)_t (\w+)\[(\d+)\] = \{([^}]*)\};')


def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)
    return re.sub(r'//[^\n]*', ' ', text)


def table(text, name):
    start = text.find(name + ' {')
    if start < 0:
        raise SystemExit(f'{DTS}: no {name} node')
    depth, index = 0, text.index('{', start)
    for at in range(index, len(text)):
        if text[at] == '{':
            depth += 1
        elif text[at] == '}':
            depth -= 1
            if depth == 0:
                return text[index + 1:at]
    raise SystemExit(f'{DTS}: unbalanced braces in {name}')


def opp_rows(text, name):
    rows = {}
    for label, hz, level in OPP_ROW.findall(table(text, name)):
        if int(hz) == 0:
            raise SystemExit(f'{DTS}: {name} has an off row, OPP tables must not')
        rows[int(hz)] = int(level, 0)
    if not rows:
        raise SystemExit(f'{DTS}: {name} has no rows this check understands')
    return rows


def arrays(text):
    found = {}
    for name, count, body in ARRAY.findall(text):
        values = [int(v, 0) for v in body.replace('\n', ' ').split(',') if v.strip()]
        if len(values) != int(count):
            raise SystemExit(f'{STARTUP}: {name} declares {count} entries but lists {len(values)}')
        found[name] = values
    return found


def compare(label, startup_hz, startup_level, opp, subset=False):
    if len(startup_hz) != len(startup_level):
        raise SystemExit(f'{STARTUP}: {label} hz and level arrays differ in length')
    if len(startup_hz) < 2 or startup_hz[0] != 0 or startup_level[0] != 0:
        raise SystemExit(f'{STARTUP}: {label} arrays must start with the off row (0 Hz, level 0)')
    if any(a >= b for a, b in zip(startup_hz, startup_hz[1:])):
        raise SystemExit(f'{STARTUP}: {label} rows are not strictly ascending')
    rows = dict(zip(startup_hz[1:], startup_level[1:]))
    problems = []
    for hz, level in sorted(rows.items()):
        if hz not in opp:
            problems.append(f'{label}: {hz} Hz is in the startup table but not in the device tree')
        elif opp[hz] != level:
            problems.append(f'{label}: {hz} Hz starts at level {level}, the device tree says {opp[hz]}')
    if not subset:
        for hz, level in sorted(opp.items()):
            if hz not in rows:
                problems.append(f'{label}: {hz} Hz (level {level}) has no startup row')
    if problems:
        raise SystemExit('\n'.join(problems))
    return len(rows), len(opp) - len(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--soc', type=Path, default=ROOT.parent / 'UniXNU-sdm845-common',
                        help='SoC layer checkout that holds dts/sdm845.dtsi')
    args = parser.parse_args()
    dts = args.soc / 'dts/sdm845.dtsi'
    if not dts.is_file():
        raise SystemExit(f'{dts}: no such file; pass --soc <path to UniXNU-sdm845-common>')
    text = strip_comments(dts.read_text(encoding='utf-8'))
    same = strip_comments(STARTUP.read_text(encoding='utf-8'))
    values = arrays(same)
    for name in ('gpu_hz', 'gpu_level', 'gmu_hz', 'gmu_level'):
        if name not in values:
            raise SystemExit(f'{STARTUP}: no {name} array')
    gpu, gpu_extra = compare('gpu', values['gpu_hz'], values['gpu_level'],
                             opp_rows(text, 'opp-table-gpu'))
    # The GMU cold start boots at 200 MHz (RPMh MIN_SVS); the SoC layer also
    # declares the 400 MHz row the upstream driver later asks for, so the
    # startup table only has to be a subset of what the device tree offers.
    gmu, gmu_extra = compare('gmu', values['gmu_hz'], values['gmu_level'],
                             opp_rows(text, 'opp-table-gmu'), subset=True)
    print(f'ok: {gpu} gpu rows and {gmu} gmu rows agree with package/Sdm845Gmu.c'
          + (f' ({gmu_extra} higher gmu row not used by the cold start)' if gmu_extra else ''))
    return 0


if __name__ == '__main__':
    sys.exit(main())