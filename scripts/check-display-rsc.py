#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the display RSC mailbox to what the device's own FDT declares.

The display path has its own RPMh transport: /soc/mailbox@af20000 in the live
FDT is a qcom,tcs-drv node whose two windows are a 0x100-byte mailbox at
0x0af20000 and a 0x3000-byte TCS block at 0x0af21c00, labelled "display_rsc",
on GIC SPI 129, with #mbox-cells = <1>, qcom,drv-id = 0 and
qcom,tcs-config = <0 1 1 1 2 0 3 1>.

Nothing on this host can compile a device tree, so the node is checked by
reading it: the windows, the interrupt, the TCS configuration and the label are
pinned to the measurement, the windows must overlap no other node's windows, no
two nodes may claim the same SPI, and the vendor's driver-private QoS block
(qcom,sde-rsc, qcom,msm-bus, qcom,sde-dram-channels) must stay out of a shared
SoC layer that has no display driver to read it.

Usage: python scripts/check-display-rsc.py [--soc <path>]
"""

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

MEASURED_BASE = 0x0AF20000
MEASURED_MAILBOX = (0x0AF20000, 0x100)
MEASURED_TCS = (0x0AF21C00, 0x3000)
MEASURED_SPI = 129
MEASURED_DRV_ID = 0
MEASURED_TCS_CONFIG = (0, 1, 1, 1, 2, 0, 3, 1)
MEASURED_LABEL = "display_rsc"
MEASURED_COMPATIBLE = "qcom,tcs-drv"

VENDOR_ONLY = (
    "qcom,sde-rsc",
    "qcom,sde-rsc-version",
    "qcom,sde-dram-channels",
    "qcom,msm-bus,",
)

NODE = re.compile(
    r"(?:(?P<label>[A-Za-z_]\w*)\s*:\s*)?"
    r"(?P<name>[A-Za-z_][\w,\.\-]*@[0-9a-fA-F]+|[A-Za-z_][A-Za-z_0-9,\-\.]*(?=\s*\{))"
    r"\s*\{"
)
SPI_TYPE = 0  # GIC_SPI
SPI_MIN, SPI_MAX = 32, 1020


def mask(text):
    """Blank comments and string bodies, keeping every offset unchanged."""
    out = list(text)
    index = 0
    length = len(text)
    while index < length:
        char = text[index]
        if char == '"':
            cursor = index + 1
            while cursor < length:
                if text[cursor] == "\\":
                    cursor += 2
                    continue
                if text[cursor] == '"':
                    break
                cursor += 1
            for blank in range(index + 1, min(cursor, length)):
                out[blank] = " "
            index = cursor + 1
        elif text.startswith("//", index):
            cursor = text.find("\n", index)
            cursor = length if cursor < 0 else cursor
            for blank in range(index, cursor):
                out[blank] = " "
            index = cursor
        elif text.startswith("/*", index):
            cursor = text.find("*/", index)
            cursor = length if cursor < 0 else cursor + 2
            for blank in range(index, cursor):
                out[blank] = " "
            index = cursor
        else:
            index += 1
    return "".join(out)


def match_brace(masked, open_index):
    depth = 0
    for index in range(open_index, len(masked)):
        char = masked[index]
        if char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0:
                return index
    return -1


class Node:
    def __init__(self, path, label, name, start, brace, end, bodies):
        self.path = path
        self.label = label
        self.name = name
        self.start = start
        self.end = end
        self.body = bodies[0]
        self.props = bodies[1]

    def prop(self, name):
        match = re.search(
            rf"(?<![\w,#-]){re.escape(name)}\s*=\s*(?P<value>[^;]*);", self.props, re.S
        )
        return match.group("value") if match else None

    def cells(self, name):
        value = self.prop(name)
        if value is None:
            return None
        # int(cell, 0): a raw cell may be written 0x1c44 or 304, and 304 is
        # decimal in device-tree source, not hex.
        return [int(cell, 0) for group in re.findall(r"<([^<>]*)>", value)
                for cell in group.split()]

    def windows(self, name="reg"):
        value = self.prop(name)
        if value is None:
            return []
        windows = []
        for group in re.findall(r"<([^<>]*)>", value):
            cells = [int(cell, 0) for cell in group.split()]
            # A CPU's reg is an index, not an address; only 4-cell groups are
            # windows in a tree whose root has #address-cells = <2>.
            if len(cells) % 4:
                continue
            for offset in range(0, len(cells), 4):
                base = (cells[offset] << 32) | cells[offset + 1]
                size = (cells[offset + 2] << 32) | cells[offset + 3]
                windows.append((base, size))
        return windows


def parse(text, path):
    masked = mask(text)
    nodes = []
    for match in NODE.finditer(masked):
        brace = match.end() - 1
        end = match_brace(masked, brace)
        if end < 0:
            raise SystemExit(f"fail: {path.name}: unbalanced brace at {match.start()}")
        child = masked.find("{", brace + 1, end)
        props_end = child if child >= 0 else end
        body = text[brace + 1:end]
        props = text[brace + 1:props_end]
        nodes.append(Node(path, match.group("label"), match.group("name"),
                          match.start(), brace, end, (body, props)))
    return nodes


def ancestors(node, nodes):
    chain = [other for other in nodes
             if other.start < node.start and other.end > node.end and other is not node]
    return sorted(chain, key=lambda other: other.start)


def interrupt_parent(node, nodes):
    own = node.prop("interrupt-parent")
    if own:
        match = re.search(r"&([\w]+)", own)
        if match:
            return match.group(1)
    for outer in reversed(ancestors(node, nodes)):
        inherited = outer.prop("interrupt-parent")
        if inherited:
            match = re.search(r"&([\w]+)", inherited)
            if match:
                return match.group(1)
    return "intc"


def specifiers(node):
    value = node.prop("interrupts")
    if value is None:
        return []
    return [[int(cell, 0) for cell in group.split()]
            for group in re.findall(r"<([^<>]*)>", value)]


def overlaps(one, two):
    first_base, first_size = one
    second_base, second_size = two
    if first_size == 0 or second_size == 0:
        return False
    return first_base < second_base + second_size and second_base < first_base + first_size


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--soc", default=str(ROOT.parent / "UniXNU-sdm845-common"))
    parser.add_argument("--tree", default=str(ROOT))
    args = parser.parse_args()
    soc = Path(args.soc)
    tree = Path(args.tree)
    soc_file = soc / "dts" / "sdm845.dtsi"
    board_file = tree / "dts" / "enchilada.dts"
    problems = []

    soc_nodes = parse(soc_file.read_text(encoding="utf-8"), soc_file)
    board_nodes = parse(board_file.read_text(encoding="utf-8"), board_file)
    nodes = soc_nodes + board_nodes

    matches = [node for node in nodes if node.label == "disp_rsc"]
    if len(matches) != 1:
        problems.append(f"disp_rsc: {len(matches)} nodes carry the label, expected 1")
    if matches:
        node = matches[0]
        if node.name != "mailbox@af20000":
            problems.append(f"disp_rsc: node is named {node.name}, the measured node is mailbox@af20000")
        windows = node.windows()
        if windows != [MEASURED_MAILBOX, MEASURED_TCS]:
            problems.append(
                "disp_rsc: reg is "
                + ", ".join(f"{base:#x}+{size:#x}" for base, size in windows)
                + f", the FDT has {MEASURED_MAILBOX[0]:#x}+{MEASURED_MAILBOX[1]:#x}, "
                  f"{MEASURED_TCS[0]:#x}+{MEASURED_TCS[1]:#x}")
        label = node.prop("label")
        if label is None or f'"{MEASURED_LABEL}"' not in label:
            problems.append(f"disp_rsc: label is {label}, the FDT says \"{MEASURED_LABEL}\"")
        compatible = node.prop("compatible")
        if compatible is None or f'"{MEASURED_COMPATIBLE}"' not in compatible:
            problems.append(f"disp_rsc: compatible is {compatible}, the FDT says {MEASURED_COMPATIBLE}")
        widths = node.cells("#mbox-cells")
        if widths != [1]:
            problems.append(f"disp_rsc: #mbox-cells is {widths}, a TCS mailbox takes one cell")
        drv = node.cells("qcom,drv-id")
        if drv != [MEASURED_DRV_ID]:
            problems.append(f"disp_rsc: qcom,drv-id is {drv}, the FDT says {MEASURED_DRV_ID}")
        config = node.cells("qcom,tcs-config")
        if config != list(MEASURED_TCS_CONFIG):
            problems.append(f"disp_rsc: qcom,tcs-config is {config}, the FDT says {list(MEASURED_TCS_CONFIG)}")
        specs = specifiers(node)
        if len(specs) != 1 or specs[0] != [SPI_TYPE, MEASURED_SPI, 4]:
            problems.append(f"disp_rsc: interrupts is {specs}, the FDT says <0 {MEASURED_SPI} 4>")
        for window in windows:
            for other in nodes:
                if other is node:
                    continue
                for foreign in other.windows():
                    if overlaps(window, foreign):
                        problems.append(
                            f"disp_rsc: {window[0]:#x}+{window[1]:#x} overlaps "
                            f"{other.name} {foreign[0]:#x}+{foreign[1]:#x}")
        mailbox, tcs = windows[0], windows[1]
        if overlaps(mailbox, tcs):
            problems.append(
                f"disp_rsc: the mailbox window {mailbox[0]:#x}+{mailbox[1]:#x} and the TCS "
                f"block {tcs[0]:#x}+{tcs[1]:#x} overlap")

    # No two nodes may claim the same GIC SPI.
    claims = {}
    for node in nodes:
        if interrupt_parent(node, nodes) != "intc":
            continue
        for spec in specifiers(node):
            if len(spec) != 3 or spec[0] != SPI_TYPE:
                continue
            number = spec[1]
            if SPI_MIN <= number <= SPI_MAX:
                claims.setdefault(number, []).append(node.name)
    for number, owners in sorted(claims.items()):
        if len(set(owners)) > 1:
            problems.append(f"SPI {number} is claimed by " + " and ".join(sorted(set(owners))))

    # The vendor's driver-private QoS block stays out. Comments are blanked
    # first: a [PORT] note is allowed to name the properties it refuses.
    soc_text = soc_file.read_text(encoding="utf-8")
    board_text = board_file.read_text(encoding="utf-8")
    for marker in VENDOR_ONLY:
        for path, text in ((soc_file, mask(soc_text)), (board_file, mask(board_text))):
            if marker in text:
                problems.append(f"{path.name} describes the vendor-only {marker}")

    consumers = []
    for node in nodes:
        value = node.prop("mboxes")
        if value is None or "&disp_rsc" not in value:
            continue
        shown = node.label or node.name
        for group in re.findall(r"<([^<>]*)>", value):
            cells = [cell for cell in group.split()]
            holder = [index for index, cell in enumerate(cells) if cell == "&disp_rsc"]
            if len(holder) != 1:
                problems.append(f"{shown}: mboxes mixes &disp_rsc with itself")
                continue
            tail = len(cells) - holder[0] - 1
            expected = node_template_width(nodes, "disp_rsc")
            if tail != expected:
                problems.append(
                    f"{shown}: mboxes passes {tail} cell(s) to disp_rsc, which declares {expected}")
        consumers.append(shown)

    if problems:
        for problem in problems:
            print(f"fail: {problem}")
        return 1

    print(
        f"ok: the display RSC mailbox at {MEASURED_BASE:#x} "
        f"(TCS {MEASURED_TCS[0]:#x}+{MEASURED_TCS[1]:#x}, SPI {MEASURED_SPI}, "
        f"tcs-config <{' '.join(str(cell) for cell in MEASURED_TCS_CONFIG)}>) is described once, "
        f"its two windows overlap no other node, {len(consumers)} mbox consumer(s), "
        f"{len(claims)} SPI number(s) distinct in the two trees, no vendor QoS property described"
    )
    return 0


def node_template_width(nodes, label):
    for node in nodes:
        if node.label == label:
            cells = node.cells("#mbox-cells")
            return cells[0] if cells else 0
    return 0


if __name__ == "__main__":
    sys.exit(main())