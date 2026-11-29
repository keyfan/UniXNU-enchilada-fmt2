#!/usr/bin/env python3
"""Hold package/Sdm845Rsc.h to the RSC driver's own register table, and to the tree.

The transport in package/Sdm845Rsc.c is only as good as two things it cannot check about itself: the
offset of every TCS register, and the base of the window it addresses. Both are quoted from outside
this repository -- drivers/soc/qcom/rpmh-rsc.c (the version-2.7 register table) and the board's own
device tree -- so both can drift the day someone "tidies" a constant.

What this checker compares:

  1. every per-TCS register offset in the header against rpmh_rsc_reg_offset_ver_2_7[],
  2. the two strides (672 bytes per TCS, 20 bytes per command slot) and the AMC/MSGID bits,
  3. the header's window constants against the device tree's rsc node -- the DRV window, the TCS
     window, qcom,tcs-offset, qcom,drv-id, #mbox-cells, qcom,tcs-config and the interrupt,
  4. the derived addresses the host test pins, recomputed here from the header's own constants, so a
     constant change that keeps the test passing by editing the test in step still fails this check.

The tree is the device repository's sibling SoC repository, the same one every other checker reads.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOC = ROOT.parent / "UniXNU-sdm845-common"
HEADER = ROOT / "package" / "Sdm845Rsc.h"
MODULE = ROOT / "package" / "Sdm845Rsc.c"
TEST = ROOT / "package" / "test_sdm845rsc.c"
DTSI = SOC / "dts" / "sdm845.dtsi"

# drivers/soc/qcom/rpmh-rsc.c, rpmh_rsc_reg_offset_ver_2_7[]. SDM845 reports major version 2.
REGISTERS = {
    "RSC_DRV_IRQ_ENABLE": 0x00,
    "RSC_DRV_IRQ_STATUS": 0x04,
    "RSC_DRV_IRQ_CLEAR": 0x08,
    "RSC_DRV_CMD_WAIT_FOR_CMPL": 0x10,
    "RSC_DRV_CONTROL": 0x14,
    "RSC_DRV_STATUS": 0x18,
    "RSC_DRV_CMD_ENABLE": 0x1C,
    "RSC_DRV_CMD_MSGID": 0x30,
    "RSC_DRV_CMD_ADDR": 0x34,
    "RSC_DRV_CMD_DATA": 0x38,
    "RSC_DRV_CMD_STATUS": 0x3C,
    "RSC_DRV_CMD_RESP_DATA": 0x40,
}
HEADER_REGISTERS = {
    "RSC_DRV_IRQ_ENABLE": "SDM845_RSC_REG_IRQ_ENABLE",
    "RSC_DRV_IRQ_STATUS": "SDM845_RSC_REG_IRQ_STATUS",
    "RSC_DRV_IRQ_CLEAR": "SDM845_RSC_REG_IRQ_CLEAR",
    "RSC_DRV_CMD_WAIT_FOR_CMPL": "SDM845_RSC_REG_CMD_WAIT",
    "RSC_DRV_CONTROL": "SDM845_RSC_REG_CONTROL",
    "RSC_DRV_STATUS": "SDM845_RSC_REG_STATUS",
    "RSC_DRV_CMD_ENABLE": "SDM845_RSC_REG_CMD_ENABLE",
    "RSC_DRV_CMD_MSGID": "SDM845_RSC_REG_CMD_MSGID",
    "RSC_DRV_CMD_ADDR": "SDM845_RSC_REG_CMD_ADDR",
    "RSC_DRV_CMD_DATA": "SDM845_RSC_REG_CMD_DATA",
    "RSC_DRV_CMD_STATUS": "SDM845_RSC_REG_CMD_STATUS",
    "RSC_DRV_CMD_RESP_DATA": "SDM845_RSC_REG_CMD_RESP",
}

TCS_STRIDE = 672
CMD_STRIDE = 20
DRV_BASE = 0x179E0000
DRV_WINDOW = 0x100
TCS_OFFSET = 0xD00
TCS_WINDOW = 0x3000
TCS_BASE = DRV_BASE + TCS_OFFSET
TCS_COUNT = TCS_WINDOW // TCS_STRIDE
ACTIVE_COUNT = 2
ACTIVE_MASK = (1 << ACTIVE_COUNT) - 1
DRV_ID = 2
IRQ_SPI = 5
TCS_CONFIG = (2, 2, 0, 3, 1, 3, 3, 1)

DEFINE = re.compile(r"^#define\s+(SDM845_RSC_\w+)\s+(.+?)\s*$", re.M)
NODE = re.compile(r"\brsc:\s*rsc@([0-9a-fA-F]+)\s*\{")
REGISTER_GROUP = re.compile(r"<\s*([^>]*?)\s*>", re.S)


class Node:
    def __init__(self, label: str, name: str, body: str) -> None:
        self.label = label
        self.name = name
        self.body = body

    def prop(self, name: str) -> str | None:
        # No \b: the mailbox node's cells are spelled #mbox-cells, and '#' is not a word char, so a
        # word boundary before it never matches.
        match = re.search(rf"(?:^|[\s;]){re.escape(name)}\s*=\s*(.*?);", self.body, re.S)
        return match.group(1) if match else None

    def cells(self, name: str) -> list[int] | None:
        raw = self.prop(name)
        if raw is None:
            return None
        values: list[int] = []
        for group in REGISTER_GROUP.findall(raw):
            for cell in group.split():
                values.append(int(cell, 0) & 0xFFFFFFFF)
        return values

    def groups(self, name: str) -> list[list[int]] | None:
        raw = self.prop(name)
        if raw is None:
            return None
        groups: list[list[int]] = []
        for group in REGISTER_GROUP.findall(raw):
            groups.append([int(cell, 0) & 0xFFFFFFFF for cell in group.split()])
        return groups


def mask_comments(text: str) -> str:
    """Blank comments, keeping offsets, so a commented-out 'define is not parsed as code."""
    out = list(text)
    index = 0
    while index < len(text):
        if text.startswith("/*", index):
            end = text.find("*/", index + 2)
            end = len(text) if end < 0 else end + 2
            for offset in range(index, end):
                if out[offset] != "\n":
                    out[offset] = " "
            index = end
        elif text.startswith("//", index):
            end = text.find("\n", index)
            end = len(text) if end < 0 else end
            for offset in range(index, end):
                out[offset] = " "
            index = end
        else:
            index += 1
    return "".join(out)


def defines(text: str) -> dict[str, str]:
    found: dict[str, str] = {}
    for name, value in DEFINE.findall(mask_comments(text)):
        found[name] = value.strip()
    return found


def hex_value(text: str) -> int | None:
    """A single C integer literal: hexadecimal or plain decimal, optional u suffix."""
    match = re.fullmatch(r"\(?\s*(?:0x([0-9a-fA-F]+)|(\d+))u?\s*\)?", text.strip())
    if match is None:
        return None
    if match.group(1) is not None:
        return int(match.group(1), 16)
    return int(match.group(2), 10)


def bit_value(text: str) -> int | None:
    match = re.fullmatch(r"\(?\s*1u?\s*<<\s*(\d+)\s*\)?", text.strip())
    if match is None:
        return None
    return 1 << int(match.group(1))


def rsc_node(text: str) -> Node | None:
    masked = mask_comments(text)
    match = NODE.search(masked)
    if match is None:
        return None
    start = masked.find("{", match.start())
    depth = 0
    for offset in range(start, len(masked)):
        if masked[offset] == "{":
            depth += 1
        elif masked[offset] == "}":
            depth -= 1
            if depth == 0:
                return Node("rsc", f"rsc@{match.group(1)}", masked[start + 1 : offset])
    return None


def check_header(text: str, problems: list[str]) -> dict[str, int]:
    found = defines(text)
    values: dict[str, int] = {}

    for upstream, header in HEADER_REGISTERS.items():
        raw = found.get(header)
        if raw is None:
            problems.append(f"package/Sdm845Rsc.h does not define {header}")
            continue
        value = hex_value(raw) if hex_value(raw) is not None else bit_value(raw)
        if value is None:
            problems.append(f"package/Sdm845Rsc.h: {header} is not a hex value: {raw}")
            continue
        values[upstream] = value
        if value != REGISTERS[upstream]:
            problems.append(
                f"package/Sdm845Rsc.h: {header} is 0x{value:02x}, the driver's ver-2.7 table says "
                f"0x{REGISTERS[upstream]:02x}"
            )

    geometry = {
        "SDM845_RSC_DRV_BASE": DRV_BASE,
        "SDM845_RSC_DRV_WINDOW": DRV_WINDOW,
        "SDM845_RSC_TCS_OFFSET": TCS_OFFSET,
        "SDM845_RSC_TCS_WINDOW": TCS_WINDOW,
        "SDM845_RSC_TCS_STRIDE": TCS_STRIDE,
        "SDM845_RSC_CMD_STRIDE": CMD_STRIDE,
        "SDM845_RSC_TCS_COUNT": TCS_COUNT,
        "SDM845_RSC_ACTIVE_TCS_COUNT": ACTIVE_COUNT,
        "SDM845_RSC_ACTIVE_TCS_MASK": ACTIVE_MASK,
        "SDM845_RSC_DRV_ID": DRV_ID,
        "SDM845_RSC_IRQ_SPI": IRQ_SPI,
        "SDM845_RSC_MAX_COMMANDS": 16,
    }
    for name, wanted in geometry.items():
        raw = found.get(name)
        if raw is None:
            problems.append(f"package/Sdm845Rsc.h does not define {name}")
            continue
        value = hex_value(raw)
        if value is None:
            expression = re.fullmatch(r"\(\s*(SDM845_RSC_\w+)\s*/\s*(SDM845_RSC_\w+)\s*\)", raw)
            if expression is not None:
                left = hex_value(found.get(expression.group(1), ""))
                right = hex_value(found.get(expression.group(2), ""))
                value = None if left is None or right is None else left // right
            else:
                problems.append(f"package/Sdm845Rsc.h: {name} is not a plain number: {raw}")
                continue
        if value != wanted:
            problems.append(f"package/Sdm845Rsc.h: {name} is 0x{value:x}, expected 0x{wanted:x}")

    bits = {
        "SDM845_RSC_CONTROL_AMC_ENABLE": 1 << 16,
        "SDM845_RSC_CONTROL_AMC_TRIGGER": 1 << 24,
        "SDM845_RSC_MSGID_RESP_REQ": 1 << 8,
        "SDM845_RSC_MSGID_WRITE": 1 << 16,
    }
    for name, wanted in bits.items():
        raw = found.get(name)
        if raw is None:
            problems.append(f"package/Sdm845Rsc.h does not define {name}")
            continue
        value = bit_value(raw)
        if value is None:
            problems.append(f"package/Sdm845Rsc.h: {name} is not a shift: {raw}")
            continue
        if value != wanted:
            problems.append(f"package/Sdm845Rsc.h: {name} is 0x{value:x}, expected 0x{wanted:x}")

    raw = found.get("SDM845_RSC_MSGID_LEN")
    if raw is None or hex_value(raw) != 8:
        problems.append("package/Sdm845Rsc.h: SDM845_RSC_MSGID_LEN is not 8 (CMD_MSGID_LEN)")

    if "SDM845_RSC_RESOURCE_ADDR(" not in mask_comments(text):
        problems.append("package/Sdm845Rsc.h does not define SDM845_RSC_RESOURCE_ADDR")
    if found.get("SDM845_RSC_TCS_BASE") is None:
        problems.append("package/Sdm845Rsc.h does not define SDM845_RSC_TCS_BASE")

    return values


def check_tree(text: str, problems: list[str]) -> Node | None:
    node = rsc_node(text)
    if node is None:
        problems.append("dts/sdm845.dtsi declares no rsc: rsc@... node")
        return None

    if node.name != f"rsc@{DRV_BASE:x}":
        problems.append(
            f"dts/sdm845.dtsi: {node.name} is not at 0x{DRV_BASE:x}, where the board's mailbox is"
        )

    groups = node.groups("reg")
    if groups is None or len(groups) != 2:
        problems.append("dts/sdm845.dtsi: the rsc node's reg must carry the DRV and the TCS window")
    else:
        for index, (cells, base, size, what) in enumerate(
            [
                (groups[0], DRV_BASE, DRV_WINDOW, "DRV"),
                (groups[1], TCS_BASE, TCS_WINDOW, "TCS"),
            ]
        ):
            if len(cells) != 4:
                problems.append(f"dts/sdm845.dtsi: rsc reg[{index}] is not two <base size> cells")
                continue
            actual_base = (cells[0] << 32) | cells[1]
            actual_size = (cells[2] << 32) | cells[3]
            if actual_base != base or actual_size != size:
                problems.append(
                    f"dts/sdm845.dtsi: the {what} window is 0x{actual_base:x}+0x{actual_size:x}, "
                    f"expected 0x{base:x}+0x{size:x}"
                )

    offset = node.cells("qcom,tcs-offset")
    if offset != [TCS_OFFSET]:
        problems.append(f"dts/sdm845.dtsi: qcom,tcs-offset is {offset}, expected <0x{TCS_OFFSET:x}>")
    drv_id = node.cells("qcom,drv-id")
    if drv_id != [DRV_ID]:
        problems.append(f"dts/sdm845.dtsi: qcom,drv-id is {drv_id}, expected <{DRV_ID}>")
    mbox = node.cells("#mbox-cells")
    if mbox != [1]:
        problems.append(f"dts/sdm845.dtsi: #mbox-cells is {mbox}, expected <1>")
    config = node.cells("qcom,tcs-config")
    if config is None or tuple(config) != TCS_CONFIG:
        problems.append(
            f"dts/sdm845.dtsi: qcom,tcs-config is {config}, expected {list(TCS_CONFIG)}"
        )
    # arm-gic.h defines GIC_SPI as 0 and irq-gic.c adds 32 to param[1], so the cell carries the
    # SPI's index; the hardware line is index + 32. The vendor overlay writes index 5 with
    # IRQ_TYPE_NONE, which the driver warns about, so this tree writes 4 (level high).
    interrupts = node.cells("interrupts")
    if interrupts != [0, IRQ_SPI, 4]:
        problems.append(
            f"dts/sdm845.dtsi: the rsc interrupt is {interrupts}, expected"
            f" <0 0x{IRQ_SPI:x} 0x4> (SPI index {IRQ_SPI} = hwirq {IRQ_SPI + 32}, level high)"
        )

    if "qcom,rpmh-rsc" in node.body or "qcom,tcs-drv" in node.body:
        problems.append("dts/sdm845.dtsi: the rsc node claims a driver compatible it cannot bind")

    return node


def check_derived_addresses(problems: list[str]) -> None:
    if not TEST.exists():
        problems.append("package/test_sdm845rsc.c is missing")
        return
    text = TEST.read_text(encoding="utf-8")
    wanted = {
        "tcs0 command enable": TCS_BASE + REGISTERS["RSC_DRV_CMD_ENABLE"],
        "tcs1 control": TCS_BASE + TCS_STRIDE + REGISTERS["RSC_DRV_CONTROL"],
        "tcs1 slot 2 address": TCS_BASE + TCS_STRIDE + REGISTERS["RSC_DRV_CMD_ADDR"] + 2 * CMD_STRIDE,
    }
    for what, address in wanted.items():
        literal = f"0x{address:08X}u"
        if literal not in text:
            problems.append(
                f"package/test_sdm845rsc.c does not pin {what} (0x{address:08x}); the header and "
                f"the test disagree"
            )
    last = TCS_BASE + (TCS_COUNT - 1) * TCS_STRIDE + REGISTERS["RSC_DRV_CMD_RESP_DATA"] + (
        16 - 1
    ) * CMD_STRIDE
    if last >= TCS_BASE + TCS_WINDOW:
        problems.append(
            f"the sixteenth command slot of TCS {TCS_COUNT - 1} lands at 0x{last:x}, outside the "
            f"0x{TCS_WINDOW:x}-byte window"
        )
    if TCS_BASE != DRV_BASE + TCS_OFFSET:
        problems.append("the TCS base is not the DRV base plus qcom,tcs-offset")
    if ACTIVE_MASK != (1 << ACTIVE_COUNT) - 1:
        problems.append("the active TCS mask does not cover the active TCS count")
    if (DRV_BASE % 0x1000) != 0 or (TCS_BASE % 4) != 0:
        problems.append("the windows are not aligned as a 32-bit register block must be")


def check_module(text: str, problems: list[str]) -> None:
    masked = mask_comments(text)
    if "Sdm845RscTcAddress" not in masked:
        problems.append("package/Sdm845Rsc.c never uses Sdm845RscTcAddress")
    stray = re.findall(r"0x179[eE][0-9a-fA-F]{3}", masked)
    if stray:
        problems.append(
            "package/Sdm845Rsc.c hard-codes an absolute address ("
            + ", ".join(sorted(set(stray)))
            + "); the window comes from the configuration"
        )
    if "SDM845_RSC_CONTROL_AMC_TRIGGER" not in masked:
        problems.append("package/Sdm845Rsc.c never sets the AMC trigger")
    # __tcs_buffer_write() fills a slot with MSGID, then ADDR, then DATA. The trigger register and the
    # status registers live in their own helpers, so only the per-slot trio can be ordered textually.
    order = [
        masked.find("SDM845_RSC_REG_CMD_MSGID"),
        masked.find("SDM845_RSC_REG_CMD_ADDR"),
        masked.find("SDM845_RSC_REG_CMD_DATA"),
    ]
    if any(offset < 0 for offset in order) or order != sorted(order):
        problems.append(
            "package/Sdm845Rsc.c no longer fills a command slot with MSGID, then ADDR, then DATA"
        )


def main() -> int:
    problems: list[str] = []

    header_text = HEADER.read_text(encoding="utf-8")
    check_header(header_text, problems)

    tree_text = DTSI.read_text(encoding="utf-8")
    check_tree(tree_text, problems)

    check_derived_addresses(problems)
    check_module(MODULE.read_text(encoding="utf-8"), problems)

    if problems:
        for problem in problems:
            print(f"FAIL {problem}")
        return 1
    print(
        f"ok: package/Sdm845Rsc.h's {len(REGISTERS)} TCS registers, the {TCS_STRIDE}/{CMD_STRIDE}"
        f" byte geometry and the 0x{DRV_BASE:x}+0x{TCS_OFFSET:x} windows match the driver's"
        f" ver-2.7 table and the tree's rsc node (qcom,drv-id = {DRV_ID},"
        f" tcs-offset 0x{TCS_OFFSET:x}, tcs-config <{' '.join(str(value) for value in TCS_CONFIG)}>,"
        f" SPI index {IRQ_SPI} = hwirq {IRQ_SPI + 32}), and the test pins the three derived"
        f" addresses"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())