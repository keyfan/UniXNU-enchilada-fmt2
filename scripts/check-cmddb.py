#!/usr/bin/env python3
"""Check the command DB reader against the driver and the board's own map.

Three things must agree:

  1. package/Sdm845CmdDb.h's geometry is drivers/soc/qcom/cmd-db.c's, down to
     the magic bytes and the 24/16/144-byte structures;
  2. the table's window is a parameter, not a constant: the module may hold no
     hex literal longer than three digits outside comments, and the header's
     comment must say where the base comes from;
  3. the address the live FDT's qcom,cmd-db node is named after lies inside
     the board's removed@85fc0000 carve-out, which is why the port treats the
     base as firmware data rather than a tree value.

Usage: python scripts/check-cmddb.py [--soc PATH]
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]

MAGIC = (0xDB, 0x30, 0x03, 0x0C)
# drivers/soc/qcom/cmd-db.c: NUM_PRIORITY = 2, MAX_SLV_ID = 8, SLAVE_ID_MASK =
# 0x7, SLAVE_ID_SHIFT = 16, and the three structure sizes the fields add up to.
GEOMETRY = {
    "SDM845_CMD_DB_ID_SIZE": 8,
    "SDM845_CMD_DB_ENTRY_SIZE": 24,
    "SDM845_CMD_DB_RSC_HEADER_SIZE": 16,
    "SDM845_CMD_DB_MAX_SLAVES": 8,
    "SDM845_CMD_DB_HEADER_SIZE": 144,
    "SDM845_CMD_DB_MIN_REGION": 160,
    "SDM845_CMD_DB_SLAVE_MASK": 0x7,
    "SDM845_CMD_DB_SLAVE_SHIFT": 16,
}
MAGIC_DEFINES = {
    "SDM845_CMD_DB_MAGIC_0": MAGIC[0],
    "SDM845_CMD_DB_MAGIC_1": MAGIC[1],
    "SDM845_CMD_DB_MAGIC_2": MAGIC[2],
    "SDM845_CMD_DB_MAGIC_3": MAGIC[3],
}
# The live FDT's /soc/qcom,cmd-db@861e0000 node name, and the board's
# removed_region window that contains it.
COMMAND_DB_ADDRESS = 0x861E0000
REMOVED_REGION = (0x85FC0000, 0x4B40000)


def mask_comments(text: str) -> str:
    """Blank // and /* */ comments, keeping byte offsets."""
    out = list(text)
    index = 0
    length = len(text)
    while index < length:
        char = text[index]
        if char == '"':
            index += 1
            while index < length and text[index] != '"':
                if text[index] == "\\":
                    index += 1
                index += 1
            index += 1
        elif text.startswith("//", index):
            end = text.find("\n", index)
            if end < 0:
                end = length
            for at in range(index, end):
                out[at] = " "
            index = end
        elif text.startswith("/*", index):
            end = text.find("*/", index + 2)
            end = length if end < 0 else end + 2
            for at in range(index, end):
                if out[at] != "\n":
                    out[at] = " "
            index = end
        else:
            index += 1
    return "".join(out)


def defines(text: str, problems: list[str]) -> dict[str, int]:
    found: dict[str, int] = {}
    pattern = re.compile(r"^#define\s+(SDM845_CMD_DB_\w+)\s+\(?(0x[0-9a-fA-F]+|\d+)[uU]?\)?$",
                         re.M)
    for name, value in pattern.findall(text):
        found[name] = int(value, 0)
    for name, want in {**GEOMETRY, **MAGIC_DEFINES}.items():
        if name not in found:
            problems.append(f"package/Sdm845CmdDb.h does not define {name}")
            continue
        if found[name] != want:
            problems.append(f"{name} is {found[name]:#x}, the driver's value is {want:#x}")
    return found


def check_module(module: str, problems: list[str]) -> None:
    masked = mask_comments(module)
    for literal in re.findall(r"0x[0-9a-fA-F]{4,}", masked):
        problems.append(
            f"package/Sdm845CmdDb.c holds the literal {literal} outside a comment: "
            "the region base is the caller's, so a long constant means the reader "
            "invented a window")
    for needle in ("db->size", "db->base"):
        if needle not in masked:
            problems.append(f"package/Sdm845CmdDb.c never uses {needle}")
    # The read path itself must be guarded: a range check somewhere else in the
    # file does not stop a lookup from walking off the window.
    if "if (!range_ok(db, offset, length)) {" not in masked:
        problems.append(
            "package/Sdm845CmdDb.c's read path is not guarded by "
            "`if (!range_ok(db, offset, length)) {`")
    if "range_ok(" not in masked:
        problems.append("package/Sdm845CmdDb.c does not bounds-check its reads")
    for call in ("Sdm845CmdDbAttach", "Sdm845CmdDbLookup", "Sdm845CmdDbReadAux"):
        if call not in masked:
            problems.append(f"package/Sdm845CmdDb.c does not define {call}")


def check_header_comment(header: str, problems: list[str]) -> None:
    if "qcom,cmd-db" not in header:
        problems.append("package/Sdm845CmdDb.h does not name the live FDT's qcom,cmd-db node")
    if "0x861e0000" not in header.lower():
        problems.append("package/Sdm845CmdDb.h does not quote the node address 0x861e0000")
    if "removed" not in header.lower():
        problems.append("package/Sdm845CmdDb.h does not say the table sits in a carve-out")
    if "bootloader" not in header.lower():
        problems.append("package/Sdm845CmdDb.h does not say the base is firmware data")
    for quoted in ("struct entry_header", "struct rsc_hdr", "struct cmd_db_header",
                   "CMD_DB_MAGIC", "MAX_SLV_ID"):
        if quoted not in header:
            problems.append(f"package/Sdm845CmdDb.h does not quote {quoted}")


def check_board(board: str, problems: list[str]) -> None:
    node = re.search(r"removed_region:\s*removed@([0-9a-fA-F]+)\s*\{(.*?)\};", board, re.S)
    if node is None:
        problems.append("dts/enchilada.dts declares no removed_region node")
        return
    base = int(node.group(1), 16)
    reg = re.search(r"reg\s*=\s*<([^>]*)>", node.group(2))
    cells = [int(cell, 0) for cell in reg.group(1).replace(",", " ").split()] if reg else []
    if len(cells) != 4:
        problems.append(f"removed_region's reg has {len(cells)} cells, expected 4")
        return
    region_base = (cells[0] << 32) | cells[1]
    region_size = (cells[2] << 32) | cells[3]
    if region_base != REMOVED_REGION[0] or region_size != REMOVED_REGION[1]:
        problems.append(
            f"removed_region is {region_base:#x}+{region_size:#x}, the live FDT's is "
            f"{REMOVED_REGION[0]:#x}+{REMOVED_REGION[1]:#x}")
    if base != region_base:
        problems.append(f"removed_region's unit address {base:#x} is not its reg base "
                        f"{region_base:#x}")
    if not region_base < COMMAND_DB_ADDRESS < region_base + region_size:
        problems.append(
            f"{COMMAND_DB_ADDRESS:#x} does not lie inside removed_region "
            f"{region_base:#x}+{region_size:#x}")
    lowered = board.lower()
    if "0x861e0000" not in lowered:
        problems.append("dts/enchilada.dts does not record 0x861e0000 next to removed_region")
    if "cmd-db" not in lowered:
        problems.append("dts/enchilada.dts does not mention the command DB")


def check_test(test: str, problems: list[str]) -> None:
    # The id must sit next to the address it carries in the table the test
    # builds: a lookup call alone would still mention the string after the
    # entry itself had been renamed.
    for needle in ('"cx.lvl", 0x00012C00u', '"ldoa14", 0x0002C100u',
                   '"ebi.lvl", 0x00013C00u'):
        if needle not in test:
            problems.append(
                f"package/test_sdm845cmddb.c does not build the entry {needle}")
    for needle in ('Sdm845CmdDbLookup(&db, "cx.lvl"', 'Sdm845CmdDbLookup(&db, "ldoa14"'):
        if needle not in test:
            problems.append(f"package/test_sdm845cmddb.c does not call {needle}")
    for needle in ("SDM845_CMD_DB_MAGIC", "AuxOutOfRange", "BadMagic", "BadSlave"):
        if needle not in test:
            problems.append(f"package/test_sdm845cmddb.c does not exercise {needle}")
    if "0x0102u" not in test:
        problems.append("package/test_sdm845cmddb.c does not pin a slave version")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--soc", type=pathlib.Path, default=ROOT.parent / "UniXNU-sdm845-common")
    args = parser.parse_args()

    header_path = ROOT / "package" / "Sdm845CmdDb.h"
    module_path = ROOT / "package" / "Sdm845CmdDb.c"
    test_path = ROOT / "package" / "test_sdm845cmddb.c"
    board_path = ROOT / "dts" / "enchilada.dts"
    for path in (header_path, module_path, test_path, board_path):
        if not path.is_file():
            print(f"error: {path} does not exist")
            return 1

    header = header_path.read_text(encoding="utf-8")
    module = module_path.read_text(encoding="utf-8")
    test = test_path.read_text(encoding="utf-8")
    board = board_path.read_text(encoding="utf-8")

    problems: list[str] = []
    found = defines(header, problems)
    check_header_comment(header, problems)
    check_module(module, problems)
    check_board(board, problems)
    check_test(test, problems)

    if problems:
        for problem in problems:
            print(f"error: {problem}")
        return 1

    print(
        f"ok: package/Sdm845CmdDb.h's magic {found['SDM845_CMD_DB_MAGIC_0']:02x} "
        f"{found['SDM845_CMD_DB_MAGIC_1']:02x} {found['SDM845_CMD_DB_MAGIC_2']:02x} "
        f"{found['SDM845_CMD_DB_MAGIC_3']:02x}, "
        f"{found['SDM845_CMD_DB_HEADER_SIZE']}-byte header, "
        f"{found['SDM845_CMD_DB_ENTRY_SIZE']}-byte entries and "
        f"{found['SDM845_CMD_DB_MAX_SLAVES']} slaves are drivers/soc/qcom/cmd-db.c's, "
        f"the table is a caller-supplied window (the live FDT's qcom,cmd-db@861e0000 "
        f"sits inside the board's removed@85fc0000 carve-out), and nothing in the "
        f"module hard-codes a base")
    return 0


if __name__ == "__main__":
    sys.exit(main())