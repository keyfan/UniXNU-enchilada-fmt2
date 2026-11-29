#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Structural sanity check for the device trees of this repository.

`dtc` is not available on every machine that edits these files, and the board
tree cannot be compiled off the Linux CI runner at all because its /include/
is resolved through dtc's -i search path.  This checker catches what a missing
compiler would otherwise let through: unbalanced braces, parentheses, cell
lists and byte strings, and property statements that are never terminated.

A property value may span lines -- `<0x0 0x01d84000 0x0 0x2500>` and the panel
command byte strings are both written that way -- so a statement is only
terminated by a `;` with no `<`, `(` or `[` left open.  Braces delimit nodes,
not statements, so a `;` inside a node body is what ends a property.

Usage:
    python scripts/check-dts-structure.py [file ...]

With no arguments it checks this repository's board tree and, when the SoC
repository is checked out beside it, the SoC tree as well.
"""

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SOC = ROOT.parent / "UniXNU-sdm845-common"

# Cell lists, byte strings and parenthesised expressions must close before a
# `;` can terminate the statement.  Braces are node delimiters and are tracked
# separately.
VALUE_OPENERS = {"<": ">", "(": ")", "[": "]"}
VALUE_CLOSERS = {close: open_ for open_, close in VALUE_OPENERS.items()}


def strip(text):
    """Remove comments and blank string literals, keeping the line structure."""
    text = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return re.sub(r'"(?:\\.|[^"\\])*"', '""', text)


def check(path):
    problems = []
    text = strip(path.read_text(encoding="utf-8"))
    value_depth = {token: 0 for token in VALUE_OPENERS}
    braces = 0
    line = 1
    statement = []
    statement_line = None

    for char in text:
        if char == "\n":
            line += 1
            continue
        if char.isspace():
            continue

        if char in VALUE_OPENERS:
            if statement_line is None:
                statement_line = line
            value_depth[char] += 1
            statement.append(char)
            continue

        if char in VALUE_CLOSERS:
            opener = VALUE_CLOSERS[char]
            if value_depth[opener] == 0:
                problems.append(f"{path}:{line}: unmatched {char!r}")
            else:
                value_depth[opener] -= 1
            statement.append(char)
            continue

        if char == "{":
            # A node body opens here; the pending text was the node name.
            braces += 1
            statement = []
            statement_line = None
            continue

        if char == "}":
            if braces == 0:
                problems.append(f"{path}:{line}: unmatched '}}'")
            else:
                braces -= 1
            if statement:
                snippet = "".join(statement).strip()[:60]
                problems.append(f"{path}:{statement_line}: statement is never terminated: {snippet}")
            statement = []
            statement_line = None
            continue

        if char == ";":
            if all(count == 0 for count in value_depth.values()):
                statement = []
                statement_line = None
            else:
                statement.append(char)
            continue

        if statement_line is None:
            statement_line = line
        statement.append(char)

    for token, count in value_depth.items():
        if count:
            problems.append(f"{path}: unbalanced {token!r}: {count} unclosed")
    if braces:
        problems.append(f"{path}: unbalanced '{{': {braces} unclosed")
    if statement:
        snippet = "".join(statement).strip()[:60]
        problems.append(f"{path}:{statement_line}: statement is never terminated: {snippet}")

    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("paths", nargs="*", help="device tree files (default: this repository's trees)")
    args = parser.parse_args()

    if args.paths:
        paths = [pathlib.Path(item) for item in args.paths]
    else:
        paths = [ROOT / "dts" / "enchilada.dts"]
        if SOC.is_dir():
            paths.append(SOC / "dts" / "sdm845.dtsi")

    missing = [str(path) for path in paths if not path.is_file()]
    if missing:
        for path in missing:
            print(f"missing: {path}", file=sys.stderr)
        return 1

    problems = []
    total = 0
    for path in paths:
        total += len(path.read_text(encoding="utf-8").splitlines())
        problems.extend(check(path))

    for problem in problems:
        print(problem, file=sys.stderr)
    if problems:
        return 1

    print(f"ok: {len(paths)} device trees, {total} lines, brackets and statements balanced")
    return 0


if __name__ == "__main__":
    sys.exit(main())
