#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Resolve every phandle the board device tree makes against the SoC layer.

The device tree is split across two repositories: the board file owns `/` and
`/chosen`, the SoC layer owns the shared nodes.  Neither host has `dtc`, so a
reference to a label that the other file never defines would only fail on a
Linux build.  This check reads both files, collects every label definition and
every `&label` reference, and reports undefined and duplicate labels.

Usage: python scripts/check-dts-phandles.py [--soc ../UniXNU-sdm845-common]
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
LABEL = re.compile(r'(?m)^[ \t]*([A-Za-z_][\w-]*):[ \t]*(?:[A-Za-z0-9,_@.-]+)?[ \t]*\{')
REFERENCE = re.compile(r'&([A-Za-z_][\w-]*)')


def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', lambda m: '\n' * m.group(0).count('\n'), text, flags=re.S)
    text = re.sub(r'//[^\n]*', '', text)
    return re.sub(r'"(?:[^"\\]|\\.)*"', '""', text)


def line_of(text, offset):
    return text.count('\n', 0, offset) + 1


def scan(path):
    text = strip_comments(path.read_text(encoding='utf-8'))
    labels, duplicates = {}, []
    for match in LABEL.finditer(text):
        name = match.group(1)
        if name in labels:
            duplicates.append((name, line_of(text, match.start()), labels[name]))
        else:
            labels[name] = line_of(text, match.start())
    references = [(m.group(1), line_of(text, m.start())) for m in REFERENCE.finditer(text)]
    return labels, duplicates, references


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--soc', type=Path, default=ROOT.parent / 'UniXNU-sdm845-common',
                        help='SoC layer checkout that holds dts/sdm845.dtsi')
    parser.add_argument('--dts', type=Path, default=ROOT / 'dts/enchilada.dts',
                        help='board device tree to check (default dts/enchilada.dts)')
    args = parser.parse_args()
    paths = [args.dts, args.soc / 'dts/sdm845.dtsi']
    for path in paths:
        if not path.is_file():
            raise SystemExit(f'{path}: no such file; pass --soc <path to UniXNU-sdm845-common>')
    labels, problems, references = {}, [], 0
    scanned = []
    for path in paths:
        found, duplicates, refs = scan(path)
        for name, line, first in duplicates:
            problems.append(f'{path}:{line}: label {name} is already defined at line {first}')
        for name, line in found.items():
            labels.setdefault(name, (path, line))
        references += len(refs)
        scanned.append((path, refs))
    for path, refs in scanned:
        for name, line in refs:
            if name not in labels:
                problems.append(f'{path}:{line}: reference &{name} is not defined in either file')
    if problems:
        raise SystemExit('\n'.join(problems))
    print(f'ok: {len(labels)} labels and {references} references resolve across '
          + ', '.join(str(p) for p in paths))
    return 0


if __name__ == '__main__':
    sys.exit(main())