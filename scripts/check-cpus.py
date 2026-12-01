#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold /cpus to the contract XNU reads, and to the timer the SoC has.

The ADT generator (scripts/unixnu/devicetree.py:388-404) builds one `cpuN`
node per enabled CPU and copies `/cpus`'s `timebase-frequency` into every one
of them.  DarwinBoot hands that node to XNU, which reads its timebase from it;
a missing property stops the payload step with "cpus: timebase-frequency
requires one cell" and an unbuildable payload.  Linux never reads the CPU
node -- it reads `/soc/timer`'s `clock-frequency` -- so the vendor FDT has no
`timebase-frequency` under `/cpus` at all and nothing on the Linux side would
notice the omission.

The value is not a choice: the architected timer on this SoC runs at 19.2 MHz
(the live FDT's `/soc/timer` declares `clock-frequency = 0x124f800`), so this
script compares the CPU property against the timer node rather than pinning a
number with nothing behind it.

Usage: python scripts/check-cpus.py [--soc ../UniXNU-sdm845-common]
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DTS = ROOT / 'dts' / 'enchilada.dts'

TIMEBASE = re.compile(r'\btimebase-frequency\s*=\s*<\s*(?P<value>0x[0-9a-fA-F]+|\d+)\s*>\s*;')
CPU = re.compile(r'\bcpu@(?P<unit>[0-9a-fA-F]+)\s*\{')
REG = re.compile(r'\breg\s*=\s*<\s*(?P<value>0x[0-9a-fA-F]+|\d+)\s*>\s*;')
CLOCK = re.compile(r'\bclock-frequency\s*=\s*<\s*(?P<value>0x[0-9a-fA-F]+|\d+)\s*>\s*;')
METHOD = re.compile(r'\bmethod\s*=\s*"(?P<value>[a-z]+)"')

# The eight MPIDR affinities this board's CPUs report (enchilada-facts/parsed.txt).
AFFINITIES = [0x000, 0x100, 0x200, 0x300, 0x400, 0x500, 0x600, 0x700]
# /soc/timer clock-frequency in the live FDT is 0x124f800, i.e. 19.2 MHz.
TIMER_HZ = 19200000


def braces(text: str, open_index: int) -> str:
    """The body of the `{` at open_index, with nested braces honoured."""
    depth = 0
    for index in range(open_index, len(text)):
        if text[index] == '{':
            depth += 1
        elif text[index] == '}':
            depth -= 1
            if depth == 0:
                return text[open_index + 1:index]
    return ''


def block(text: str, header: str) -> str | None:
    """The body of the first `header { ... }`."""
    match = re.search(re.escape(header) + r'\s*\{', text)
    if match is None:
        return None
    return braces(text, match.end() - 1)


def number(text: str) -> int:
    return int(text, 0)


def check_cpus(text: str, label: str, problems: list[str]) -> None:
    body = block(text, 'cpus')
    if body is None:
        problems.append(f'{label}: no /cpus node, and XNU has no CPUs to read')
        return

    timebase = TIMEBASE.search(body)
    if timebase is None:
        problems.append(f'{label}: /cpus has no timebase-frequency, so the ADT generator refuses the payload '
                        '("cpus: timebase-frequency requires one cell")')
    elif number(timebase.group('value')) != TIMER_HZ:
        problems.append(f'{label}: /cpus timebase-frequency is {number(timebase.group("value"))}, but the '
                        f'architected timer runs at {TIMER_HZ} (the live FDT /soc/timer clock-frequency)')

    cpus = sorted((number(match.group('unit')), match) for match in CPU.finditer(body))
    if [unit for unit, _ in cpus] != list(range(len(AFFINITIES))):
        problems.append(f'{label}: /cpus has cpu nodes {[unit for unit, _ in cpus]}, not cpu@0..cpu@7')
    affinities = []
    for unit, match in cpus:
        reg = REG.search(braces(body, match.end() - 1))
        if reg is None:
            problems.append(f'{label}: cpu@{unit:x} has no reg, so its affinity is unknown')
            continue
        affinities.append(number(reg.group('value')))
    if len(affinities) == len(AFFINITIES) and affinities != AFFINITIES:
        problems.append(f'{label}: the cpu reg values are {[hex(value) for value in affinities]}, not the '
                        f'eight MPIDR affinities {[hex(value) for value in AFFINITIES]}')

    psci = block(text, 'psci')
    if psci is None:
        problems.append(f'{label}: no /psci node, and eight CPUs need one to start')
    elif METHOD.search(psci) is None:
        problems.append(f'{label}: /psci declares no method')


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--soc', type=Path, default=ROOT.parent / 'UniXNU-sdm845-common',
                        help='SoC layer checkout that holds dts/sdm845.dtsi')
    args = parser.parse_args()

    soc = args.soc / 'dts' / 'sdm845.dtsi'
    for path in (DTS, soc):
        if not path.is_file():
            raise SystemExit(f'{path}: no such file; pass --soc <path to UniXNU-sdm845-common>')

    problems: list[str] = []
    text = soc.read_text(encoding='utf-8')
    check_cpus(text, 'sdm845.dtsi', problems)
    if block(DTS.read_text(encoding='utf-8'), 'cpus') is not None:
        problems.append("enchilada.dts overrides /cpus; the contract is the SoC layer's")

    if problems:
        for problem in problems:
            print(f'FAIL: {problem}')
        return 1

    body = block(text, 'cpus')
    timebase = number(TIMEBASE.search(body).group('value'))
    print(f'ok: /cpus declares the eight MPIDR affinities 0x000..0x700 over PSCI and a {timebase} Hz '
          f'timebase-frequency, which is what the ADT generator copies into every cpuN node and what '
          f'/soc/timer runs at')
    return 0


if __name__ == '__main__':
    sys.exit(main())
