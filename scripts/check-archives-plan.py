#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold `ARCHIVES.md` to the archive list it describes.

`ARCHIVES.md` is the migration's archive plan: one row per format 1 `[kernel] archives`
entry, each with the format 2 plan and a status. The status column is the only place that
says which rows are already in `board.toml`, and the prose beneath the table restates the
counts. Both drifted once: the table had seven "in board.toml" rows for eight archive
entries (one row covers both of its entries, and said so only in passing), and the
parenthetical said "2 arch, 3 components, 3 scripts" when the list holds four components
and four scripts.

So this checks the plan against the file it plans: the row numbering, every `component:` in
the archive list having an "in board.toml" row that names it, every script either named by a
row or listed in `TWO_IN_ONE`, and the three prose counts.
"""
import argparse
from pathlib import Path
import re
import sys
import tomllib

ROOT = Path(__file__).resolve().parents[1]
PLAN = ROOT / 'ARCHIVES.md'
BOARD = ROOT / 'board.toml'

ROW = re.compile(r'^\|\s*(\d+)\s*\|\s*(.+?)\s*\|\s*(.+?)\s*\|\s*(.+?)\s*\|$', re.M)
ENTRIES = re.compile(r'today it has (\d+) entries \(([^)]*)\)')
REMAINING = re.compile(r'The\s+remaining\s+(\d+)\s+are\s+tracked\s+here')
PORTS = re.compile(r'The (\d+) rows still marked "port"')

# One row can carry two archive entries; the row's prose names the second.
# Row 25 plans `component:Adreno650` and says the board GMU half is `build-enchilada-gmu.py`.
TWO_IN_ONE = {25: 'build-enchilada-gmu.py'}

# The three "keep (arch archive)" rows do not name their script, because the format 1 entry
# is the script itself and the plan cell is only the disposition. Their order is the format 1
# list's, and the archive list keeps it.
ARCH_ROWS = {1: 'build-corecrypto-14.py', 2: 'build-corecrypto-14.py --namespace',
             7: 'build-mockfs-fixture.py'}


def rows(text):
    found = []
    for number, original, plan, status in ROW.findall(text):
        found.append((int(number), original.strip(), plan.strip(), status.strip()))
    return found


def archives():
    board = tomllib.loads(BOARD.read_text(encoding='utf-8'))
    return [str(entry) for entry in board['kernel']['archives']]


def kind(entry):
    return 'component' if entry.startswith('component:') else 'script'


def name(entry):
    return entry.split(':', 1)[1] if entry.startswith('component:') else entry


def check_rows(table, problems):
    numbers = [number for number, _, _, _ in table]
    if numbers != list(range(1, len(numbers) + 1)):
        problems.append(f'ARCHIVES.md: the row numbers are {numbers}, not 1..{len(numbers)} in order')
    if len(table) != 25:
        problems.append(f'ARCHIVES.md: the table has {len(table)} rows and the format 1 list has 25')


def check_components(table, entries, problems):
    in_board = {number: plan for number, _, plan, status in table if status == 'in board.toml'}
    for entry in entries:
        if kind(entry) != 'component':
            continue
        spelled = f'`component:{name(entry)}`'
        owners = [number for number, plan in in_board.items() if spelled in plan]
        if not owners:
            problems.append(f'ARCHIVES.md: {entry} is in [kernel] archives and no "in board.toml" row names {spelled}')
        elif len(owners) > 1:
            problems.append(f'ARCHIVES.md: rows {owners} all claim {entry}')


def check_scripts(table, entries, problems):
    plans = {number: plan for number, _, plan, _ in table}
    for entry in entries:
        if kind(entry) != 'script':
            continue
        spelled = f'`{entry}`'
        owners = [number for number, plan in plans.items() if spelled in plan]
        if not owners and entry not in ARCH_ROWS.values():
            problems.append(f'ARCHIVES.md: {entry} is in [kernel] archives and no row names it')
    for number, entry in TWO_IN_ONE.items():
        row = plans.get(number)
        if row is None:
            problems.append(f'ARCHIVES.md: row {number} is gone; TWO_IN_ONE names it')
        elif f'`{entry}`' not in row:
            problems.append(f'ARCHIVES.md: row {number} no longer names {entry}, which its archive entry needs')
    for number, entry in ARCH_ROWS.items():
        row = plans.get(number)
        if row is None:
            problems.append(f'ARCHIVES.md: row {number} is gone; ARCH_ROWS names it')
        elif row != 'keep (arch archive)':
            problems.append(f'ARCHIVES.md: row {number} is {row!r} and the archive list keeps {entry} as an arch archive')


def check_prose(text, entries, table, problems):
    match = ENTRIES.search(text)
    if match is None:
        problems.append('ARCHIVES.md: the paragraph under the table no longer states the entry count')
        return
    count, breakdown = int(match.group(1)), match.group(2)
    if count != len(entries):
        problems.append(f'ARCHIVES.md: it says {count} entries and [kernel] archives holds {len(entries)}')
    components = sum(1 for entry in entries if kind(entry) == 'component')
    scripts = len(entries) - components
    want = f'{components} components, {scripts} scripts'
    if breakdown != want:
        problems.append(f'ARCHIVES.md: the breakdown is "{breakdown}", and the list is {want}')
    match = REMAINING.search(text)
    if match is None:
        problems.append('ARCHIVES.md: it no longer says how many rows are still tracked here')
    elif int(match.group(1)) != 25 - len(entries):
        problems.append(f'ARCHIVES.md: it says {match.group(1)} remain, and {25 - len(entries)} do')
    match = PORTS.search(text)
    if match is None:
        problems.append('ARCHIVES.md: it no longer says how many rows are still "port"')
    else:
        actual = sum(1 for _, _, _, status in table if status.startswith('port'))
        if int(match.group(1)) != actual:
            problems.append(f'ARCHIVES.md: it says {match.group(1)} rows are "port" and {actual} are')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    args = parser.parse_args()

    problems = []
    text = PLAN.read_text(encoding='utf-8')
    table = rows(text)
    entries = archives()
    check_rows(table, problems)
    check_components(table, entries, problems)
    check_scripts(table, entries, problems)
    check_prose(text, entries, table, problems)

    if problems:
        for problem in problems:
            print(f'FAIL: {problem}')
        return 1
    components = sum(1 for entry in entries if kind(entry) == 'component')
    print(f'ok: ARCHIVES.md maps the 25 format 1 entries one to a row, all {len(entries)} '
          f'[kernel] archives entries have an "in board.toml" row that names them '
          f'({components} components, {len(entries) - components} scripts), '
          f'{25 - len(entries)} rows are still tracked here and the port count agrees')
    return 0


if __name__ == '__main__':
    sys.exit(main())
