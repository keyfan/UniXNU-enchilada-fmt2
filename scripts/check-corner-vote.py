#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the command-DB-to-TCS chain together.

Three modules were written one round apart: `Sdm845CmdDb.c` walks the firmware
table that holds RPMh command addresses, `Sdm845Rpmpd.c` turns a corner into one
TCS command, and `Sdm845Rsc.c` writes it. Each has its own checker. This one
exists because a chain can be broken at its joints while every part passes:

  * the reader could be called with `LookupAddress()` and swallow the difference
    between "no such rail" and "the table is unreadable";
  * the voter could be initialised with a literal address instead of the one the
    table returned;
  * the test could assert a command word the module never produces.

So the rules below compare the caller (package/Sdm845CornerVote.c), the header's
vocabulary, and the test's pinned words against each other, and refuse an
invented address the way check-rpmpd-vote.py does.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

HEADER = ROOT / "package" / "Sdm845CornerVote.h"
MODULE = ROOT / "package" / "Sdm845CornerVote.c"
TEST = ROOT / "package" / "test_sdm845cornervote.c"
BUILD = ROOT / "scripts" / "build-enchilada-gmu.py"

CALLS = (
    "Sdm845CmdDbAttach",
    "Sdm845CmdDbLookup",
    "Sdm845RpmpdInit",
    "Sdm845RpmpdVoteForRate",
    "Sdm845RpmpdVoteCorner",
)

# The sentences the header must carry, because the three layers fail differently
# and a caller that cannot tell them apart logs the wrong thing.
VOCABULARY = ("`CommandDb`", "`NoRail` means", "`Transport` means")

# What the test pins, and why: the address the table hands over, the corner the
# MDP rate asks for, and the two message-id words (with and without the
# response request).
PINNED = (
    "#define RAIL_ADDRESS 0x00012C00u",
    "SDM845_RSC_REG_CMD_MSGID, 0u), 0x00010108u);",
    "SDM845_RSC_REG_CMD_MSGID, 0u), 0x00010008u);",
    "SDM845_RSC_REG_CMD_ADDR, 0u), RAIL_ADDRESS);",
    "SDM845_RSC_REG_CMD_DATA, 0u), SDM845_RPMHPD_CORNER_NOM);",
    "SDM845_RSC_REG_CMD_DATA, 0u),\n             SDM845_RPMHPD_CORNER_MIN_SVS);",
)


def mask_comments(text):
    """Blank comments and string bodies, keeping every offset."""
    out = list(text)
    index = 0
    length = len(text)
    while index < length:
        char = text[index]
        if char == '"':
            out[index] = "_"
            index += 1
            while index < length:
                if text[index] == "\\":
                    out[index] = "_"
                    if index + 1 < length:
                        out[index + 1] = "_"
                    index += 2
                    continue
                out[index] = "_"
                if text[index] == '"':
                    index += 1
                    break
                index += 1
            continue
        if text.startswith("//", index):
            while index < length and text[index] != "\n":
                out[index] = "_"
                index += 1
            continue
        if text.startswith("/*", index):
            while index < length and not text.startswith("*/", index):
                if text[index] != "\n":
                    out[index] = "_"
                index += 1
            for _ in range(2):
                if index < length:
                    out[index] = "_"
                    index += 1
            continue
        index += 1
    return "".join(out)


def read(path):
    return path.read_bytes().decode("utf-8")


def check_header(header, problems):
    comment = header
    for word in VOCABULARY:
        if word not in comment:
            problems.append(f"Sdm845CornerVote.h does not explain {word} to a caller")
    for name in ("Sdm845CmdDb", "Sdm845Rpmpd", "Sdm845Rsc", "cmd_db_read_addr"):
        if name not in comment:
            problems.append(f"Sdm845CornerVote.h does not name {name}")


def check_module(module, problems):
    masked = mask_comments(module)
    for call in CALLS:
        if call + "(" not in masked:
            problems.append(f"Sdm845CornerVote.c never calls {call}()")
    if "Sdm845CmdDbLookupAddress" in masked:
        problems.append("Sdm845CornerVote.c uses Sdm845CmdDbLookupAddress(), which "
                        "turns a zero address into IdNotFound: a rail the table "
                        "lists with a zero is a NoRail, not a broken table")
    if "SDM845_RPMHPD_CX_RESOURCE_ID" not in masked:
        problems.append("Sdm845CornerVote.c does not ask for "
                        "SDM845_RPMHPD_CX_RESOURCE_ID")
    if '"cx.lvl"' in module:
        problems.append("Sdm845CornerVote.c spells \"cx.lvl\" itself instead of "
                        "using SDM845_RPMHPD_CX_RESOURCE_ID")
    if "entry.address" not in masked:
        problems.append("Sdm845CornerVote.c does not take the address from the "
                        "lookup's entry")
    if not re.search(r"Sdm845RpmpdNoAddress", masked):
        problems.append("Sdm845CornerVote.c does not map the voter's NoAddress to "
                        "NoRail")
    else:
        case = masked.find("case Sdm845RpmpdNoAddress:")
        branch = masked[case:case + 400] if case >= 0 else ""
        first = re.search(r"return Sdm845CornerVote\w+;", branch)
        if first is None or first.group(0) != "return Sdm845CornerVoteNoRail;":
            problems.append("Sdm845CornerVote.c's NoAddress branch returns "
                            f"{first.group(0) if first else 'nothing'} instead of "
                            "return Sdm845CornerVoteNoRail;")
    for match in re.finditer(r"0x[0-9a-fA-F]{4,}u?", masked):
        problems.append(f"Sdm845CornerVote.c holds an address literal "
                        f"{match.group(0)}: the window and the rail address are "
                        f"both firmware values")
        break


def check_test(test, problems):
    for line in PINNED:
        if line not in test:
            problems.append(f"test_sdm845cornervote.c does not pin {line!r}")
    for needed in ("SDM845_CMD_DB_MAGIC_0", "Sdm845CornerVoteNoRail",
                   "Sdm845CornerVoteTransport", "Sdm845CmdDbBadMagic"):
        if needed not in test:
            problems.append(f"test_sdm845cornervote.c never exercises {needed}")


def sources_block(text: str) -> str:
    """The recipe's SOURCES list, which names every source the archive carries."""
    if 'SOURCES = [' not in text:
        return ''
    return text.split('SOURCES = [', 1)[1].split(']', 1)[0]


def check_wiring(build, problems):
    if "Sdm845CornerVote.c" not in sources_block(build):
        problems.append("scripts/build-enchilada-gmu.py does not compile "
                        "package/Sdm845CornerVote.c")


def main():
    problems = []
    header = read(HEADER)
    module = read(MODULE)
    test = read(TEST)
    build = read(BUILD)

    check_header(header, problems)
    check_module(module, problems)
    check_test(test, problems)
    check_wiring(build, problems)

    if problems:
        for problem in problems:
            print(f"error: {problem}")
        return 1

    print("ok: package/Sdm845CornerVote.c resolves the CX rail through "
          "Sdm845CmdDb (id \"cx.lvl\", no literal address), hands that address to "
          "Sdm845Rpmpd, and its test pins the command words end to end "
          "(MSGID 0x00010108 / ADDR 0x00012c00 / DATA 0x00000100, descent "
          "MSGID 0x00010008)")
    return 0


if __name__ == "__main__":
    sys.exit(main())