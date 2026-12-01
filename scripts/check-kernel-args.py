#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
#
# The kernel command line is handed to the payload as one string, and DarwinBoot
# copies it into a 1024-byte buffer.  Two things can therefore kill a boot before
# the kernel ever runs, and neither of them reports itself:
#
#   * the string grows past the buffer, and the copy truncates it -- the last
#     arguments vanish, which is exactly the end of the list where the board's
#     own measured values sit;
#   * one of those measured values disagrees with the tree it was measured from,
#     and the kernel votes at an address nothing decodes.
#
# The second one has a history here: the RSC sits at 0x179e0000 on this board and
# at 0x179c0000 upstream, and the format-1 payload carried rpmhrsc/rpmhtcs as
# numbers that nothing compared with the device tree next to them.  This check
# reads both windows out of the SoC RSC node and requires the command line to
# spell them.
#
# It does not read the values the GPU driver parses (check-boot-args.py owns
# those); it owns the shape of the line as a whole.

import re
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SIBLING = ROOT.parent

BOARD = ROOT / "board.toml"
DTSI = SIBLING / "UniXNU-sdm845-common" / "dts" / "sdm845.dtsi"

# DarwinBoot copies the line into a 1024-byte buffer, and the copy has to stay a
# string: 1000 leaves room for a terminator and for the newline a caller might add.
BUDGET = 1000

# One argument, not one character: a value longer than this is a path or a typo,
# and either way it is not something this line has ever carried.
ENTRY_LIMIT = 128

NAME = re.compile(r"[a-z][a-z0-9_-]{0,31}$")

# Arguments the boot path cannot do without.  rd= names the root device (the
# profile roots from UFS, so it is not optional), and the two mailbox values are
# compared with the device tree rather than pinned here.
REQUIRED = ("rd", "rpmhrsc", "rpmhtcs")

RSC_NODE = re.compile(r"\brsc:\s*rsc@[0-9a-fA-F]+\s*\{(?P<body>[^}]*)\}", re.S)
RSC_REG = re.compile(r"reg\s*=\s*(?P<value>(?:<[^>]*>\s*,?\s*)+);")


def parse_entry(entry, problems):
    """(name, value or None) for one argument, or None when it is malformed."""
    if not entry:
        problems.append("the command line carries an empty argument")
        return None
    if entry.startswith("-"):
        if "=" in entry:
            problems.append(f"{entry!r}: a dash-prefixed argument is a flag and carries no value")
            return None
        return entry[1:], None
    name, sep, value = entry.partition("=")
    if not NAME.match(name):
        problems.append(f"{entry!r}: {name!r} is not a boot argument name (lower case, digits, dashes, underscores)")
        return None
    if sep and not value:
        problems.append(f"{entry!r}: the value is empty")
        return None
    return name, (value if sep else None)


def rsc_windows(path):
    """The two base addresses of the RSC node's reg property, or raise."""
    text = path.read_text(encoding="utf-8")
    match = RSC_NODE.search(text)
    if match is None:
        raise LookupError(f"{path}: no rsc node")
    reg = RSC_REG.search(match.group("body"))
    if reg is None:
        raise LookupError(f"{path}: the rsc node has no reg property")
    groups = [[int(cell, 0) for cell in group.split()]
              for group in re.findall(r"<([^>]*)>", reg.group("value"))]
    if len(groups) < 2 or any(len(group) < 4 for group in groups):
        raise LookupError(f"{path}: the rsc reg property is not two two-cell windows")
    base = [(group[0] << 32) | group[1] for group in groups]
    return base[0], base[1], path


def check(board, dtsi, problems):
    payload = board.get("payload", {})
    args = payload.get("kernel_args")
    if not isinstance(args, list) or not args:
        problems.append("board.toml has no [payload] kernel_args")
        return 0

    line = " ".join(str(arg) for arg in args)
    if len(line) > BUDGET:
        problems.append(f"the command line is {len(line)} bytes, past the {BUDGET}-byte budget "
                        "DarwinBoot's 1024-byte buffer leaves")
    for arg in args:
        if len(str(arg)) > ENTRY_LIMIT:
            problems.append(f"{str(arg)[:32]!r}... is {len(str(arg))} bytes, past the {ENTRY_LIMIT}-byte entry limit")

    seen = {}
    for arg in args:
        parsed = parse_entry(str(arg), problems)
        if parsed is None:
            continue
        name, value = parsed
        if name in seen:
            problems.append(f"{name!r} is on the command line twice")
        seen[name] = value

    for name in REQUIRED:
        if name not in seen:
            problems.append(f"{name!r} is missing: the boot path will not find what it names")

    try:
        low, high, path = rsc_windows(dtsi)
    except (OSError, LookupError) as error:
        problems.append(str(error))
        return len(args)

    for name, expected in (("rpmhrsc", low), ("rpmhtcs", high)):
        value = seen.get(name)
        if value is None:
            continue
        try:
            given = int(value, 0)
        except ValueError:
            problems.append(f"{name}={value!r} is not a number")
            continue
        if given != expected:
            problems.append(f"{name}={value} disagrees with {path.name}'s RSC window 0x{expected:x}")

    return len(args)


def main():
    try:
        board = tomllib.loads(BOARD.read_text(encoding="utf-8"))
    except (OSError, tomllib.TOMLDecodeError) as error:
        print(f"FAIL {BOARD}: {error}")
        return 1

    problems = []
    count = check(board, DTSI, problems)
    if problems:
        for problem in problems:
            print(f"FAIL {problem}")
        return 1

    args = board["payload"]["kernel_args"]
    line = " ".join(args)
    print(f"ok: the {count}-argument command line is {len(line)} bytes of DarwinBoot's 1024-byte buffer, "
          f"every entry is a name or a name=value with a lower-case name, no name appears twice, "
          f"rd/rpmhrsc/rpmhtcs are present, and the two mailbox values equal the RSC node's own "
          f"windows in sdm845.dtsi (0x179e0000 and 0x179e0d00)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
