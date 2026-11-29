#!/usr/bin/env python3
# Copyright (c) 2026 The UniXNU authors. SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the UFS controller, its PHY and its crypto engine to the binding.

The UFS block is the one storage path this port will need first and has measured
least.  Three nodes describe it, and all three have been the subject of a
correction:

* `ufshc@1d84000` -- the interrupt is `GIC_SPI 265`, not the decimal 109 the
  vendor overlay's hex `0x109` reads as (`109` is the apps SMMU's fourteenth
  context bank), and it takes `iommus = <&apps_smmu 0x100 0xf>`, a stream the
  tree had omitted while giving every other SMMU consumer its own;
* `ufsphy@1d87000` -- the QMP PHY's two gates are `GCC_UFS_MEM_CLKREF_CLK` 128
  and `GCC_UFS_PHY_PHY_AUX_CLK` 134, and its reset hangs off the controller
  (`<&ufshc 0>`), which is why `ufshc` declares one reset cell;
* `ufsice@1d90000` -- the inline crypto engine has its own window, and the
  vendor document gives it four clocks as `<&gcc 138 136 137 140>`, which are
  *vendor* indices: the vendor numbers the controller's core clock 177 where
  this binding calls it 130.  Copying a cell out of the vendor tree would bind a
  clock that does not exist, so the ICE node carries no clocks and says why.

This check also refuses a vendor-numbered cell if one appears in any of the
three nodes, and refuses a `qcom,lun` table: none of the device's 24 overlay
entries carries one, so the port cannot invent the storage layout.

Usage: ``python scripts/check-ufs.py`` (from the device repository root).
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOC_DTSI = ROOT.parent / "UniXNU-sdm845-common" / "dts" / "sdm845.dtsi"

# The binding's ids, quoted from include/dt-bindings/clock/qcom,gcc-sdm845.h.
GCC = {
    2: "GCC_AGGRE_UFS_PHY_AXI_CLK",
    14: "GCC_UFS_PHY_BCR",
    128: "GCC_UFS_MEM_CLKREF_CLK",
    129: "GCC_UFS_PHY_AHB_CLK",
    130: "GCC_UFS_PHY_AXI_CLK",
    132: "GCC_UFS_PHY_ICE_CORE_CLK",
    134: "GCC_UFS_PHY_PHY_AUX_CLK",
    136: "GCC_UFS_PHY_RX_SYMBOL_0_CLK",
    137: "GCC_UFS_PHY_RX_SYMBOL_1_CLK",
    138: "GCC_UFS_PHY_TX_SYMBOL_0_CLK",
    139: "GCC_UFS_PHY_UNIPRO_CORE_CLK",
}
GDSC = {3: "UFS_PHY_GDSC"}
RPMH = {0: "RPMH_CXO_CLK"}

WINDOWS = {
    "ufshc": (0x01D84000, 0x2500),
    "ufsphy": (0x01D87000, 0x0DA8),
    "ufsice": (0x01D90000, 0x8000),
}

# name -> (provider, id) as the binding spells them, in upstream's order.
UFSHC_CLOCKS = (
    ("core_clk", "gcc", 130),
    ("bus_aggr_clk", "gcc", 2),
    ("iface_clk", "gcc", 129),
    ("core_clk_unipro", "gcc", 139),
    ("ref_clk", "rpmhcc", 0),
    ("tx_lane0_sync_clk", "gcc", 138),
    ("rx_lane0_sync_clk", "gcc", 136),
    ("rx_lane1_sync_clk", "gcc", 137),
    ("ice_core_clk", "gcc", 132),
)
PHY_CLOCKS = (("ref", "gcc", 128), ("ref_aux", "gcc", 134))

# Cells that appear in the vendor overlay and belong to *its* numbering, not
# this binding's: paste one and the node binds a clock nobody implements.
VENDOR_IDS = {146, 144, 145, 177, 179, 181, 183}

SPI = 265
STREAM = 0x100
STREAM_MASK = 0xF
BCR = 14

GROUP = re.compile(r"<([^<>]*)>")


def mask_comments(text):
    """Blank // and /* */ comments, keeping offsets (strings are left alone)."""
    out = list(text)
    index, length = 0, len(text)
    in_string = False
    while index < length:
        char = text[index]
        if in_string:
            if char == "\\":
                index += 2
                continue
            if char == '"':
                in_string = False
            index += 1
            continue
        if char == '"':
            in_string = True
            index += 1
            continue
        if text.startswith("//", index):
            end = text.find("\n", index)
            if end == -1:
                end = length
            for position in range(index, end):
                out[position] = " "
            index = end
            continue
        if text.startswith("/*", index):
            end = text.find("*/", index + 2)
            end = length if end == -1 else end + 2
            for position in range(index, end):
                if out[position] != "\n":
                    out[position] = " "
            index = end
            continue
        index += 1
    return "".join(out)


class Node:
    def __init__(self, text, start, end):
        self.start, self.end = start, end
        self.text = text[start:end]

    def prop(self, name):
        match = re.search(rf"(?:^|[\s;]){re.escape(name)}\s*=", self.text)
        if not match:
            return None
        start = self.text.index("=", match.start()) + 1
        end = self.text.index(";", start)
        return self.text[start:end].strip()

    def groups(self, name):
        raw = self.prop(name)
        return [part.split() for part in GROUP.findall(raw)] if raw else []


def brace_span(text, start):
    depth = 0
    for index in range(start, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return index + 1
    return len(text)


def nodes_by_name(masked):
    """(label, name, Node) for every labelled node, spans from the masked text."""
    result = []
    for match in re.finditer(r"(\w+):\s*([\w,.\-]+@[0-9a-fA-F]+)\s*\{", masked):
        label, name = match.group(1), match.group(2)
        start = match.start()
        result.append((label, name, Node(masked, start, brace_span(masked, start))))
    return result


def cell_number(value):
    """The integer in a property like `lanes-per-direction = <2>;`."""
    if value is None:
        return None
    match = re.search(r"<\s*([0-9a-fA-Fx]+)[uUlL]*", value)
    return int(match.group(1), 0) if match else None


def check_window(failures, node, label, expected):
    groups = node.groups("reg")
    base, size = expected
    if len(groups) != 1:
        failures.append(f"{label}: reg has {len(groups)} group(s), this node has one window")
        return
    cells = [int(cell, 0) for cell in groups[0]]
    if len(cells) != 4:
        failures.append(f"{label}: reg group carries {len(cells)} cells, the bus wants 4")
        return
    got = (cells[0] << 32 | cells[1], cells[2] << 32 | cells[3])
    if got != (base, size):
        failures.append(f"{label}: window is 0x{got[0]:x}+0x{got[1]:x}, the device has "
                        f"0x{base:x}+0x{size:x}")
    unit = re.search(r"@([0-9a-fA-F]+)", node.text.split("{", 1)[0])
    if unit and int(unit.group(1), 16) != base:
        failures.append(f"{label}: the node name says 0x{unit.group(1)}, the window starts at 0x{base:x}")


def expected_clock(failures, node, label, table):
    names_raw = node.prop("clock-names")
    if names_raw is None:
        failures.append(f"{label}: has no clock-names")
        return
    names = re.findall(r'"([^"]+)"', names_raw)
    groups = node.groups("clocks")
    if len(groups) != len(names):
        failures.append(f"{label}: {len(groups)} clock entries but {len(names)} clock names")
        return
    if tuple(names) != tuple(name for name, _, _ in table):
        failures.append(f"{label}: clock names {names} are not the binding's "
                        f"{[name for name, _, _ in table]}")
        return
    for index, (name, provider, identifier) in enumerate(table):
        cells = groups[index]
        if len(cells) != 2:
            failures.append(f"{label}: clock {name} passes {len(cells)} cells, a clock specifier is 2")
            continue
        raw = cells[0].lstrip("&")
        got = int(cells[1], 0)
        if raw != provider or got != identifier:
            known = GCC.get(got) or GDSC.get(got) or RPMH.get(got) or "an id the binding does not define"
            failures.append(f"{label}: {name} points at &{raw} {got} ({known}), the binding names "
                            f"&{provider} {identifier} ({(GCC | RPMH).get(identifier, '')})")
        if got in VENDOR_IDS:
            failures.append(f"{label}: {name} carries {got}, which is the vendor overlay's own index")


def check_ufshc(failures, node):
    label = "ufshc"
    check_window(failures, node, label, WINDOWS["ufshc"])
    interrupts = node.groups("interrupts")
    if len(interrupts) != 1:
        failures.append(f"{label}: {len(interrupts)} interrupt groups, the controller has one line")
    else:
        cells = [int(cell, 0) for cell in interrupts[0]]
        if cells != [0, SPI, 4]:
            failures.append(f"{label}: interrupts is {cells}, the device's line is <0 {SPI} 4> "
                            "(the vendor overlay writes 0x109, which is 265, not decimal 109)")
    lanes = node.prop("lanes-per-direction")
    if cell_number(lanes) != 2:
        failures.append(f"{label}: lanes-per-direction is {lanes!r}, the device has 2")
    phys = node.groups("phys")
    if not phys or phys[0][0].lstrip("&") != "ufsphy":
        failures.append(f"{label}: phys is {phys}, the controller takes the QMP PHY (&ufsphy)")
    reset_cells = node.prop("#reset-cells")
    if cell_number(reset_cells) != 1:
        failures.append(f"{label}: #reset-cells is {reset_cells!r}, the PHY's reset hangs off this node")
    resets = node.groups("resets")
    if not resets or (resets[0][0].lstrip("&"), int(resets[0][1], 0)) != ("gcc", BCR):
        failures.append(f"{label}: resets is {resets}, GCC_UFS_PHY_BCR is &gcc {BCR}")
    power = node.groups("power-domains")
    if not power or (power[0][0].lstrip("&"), int(power[0][1], 0)) != ("gcc", 3):
        failures.append(f"{label}: power-domains is {power}, UFS_PHY_GDSC is &gcc 3")
    iommus = node.groups("iommus")
    if len(iommus) != 1:
        failures.append(f"{label}: iommus has {len(iommus)} group(s), the controller has one stream")
    else:
        cells = iommus[0]
        if len(cells) != 3:
            failures.append(f"{label}: the iommus group passes {len(cells) - 1} number(s), apps_smmu "
                            "declares 2 cells")
        elif (cells[0].lstrip("&"), int(cells[1], 0), int(cells[2], 0)) != ("apps_smmu", STREAM, STREAM_MASK):
            failures.append(f"{label}: iommus is {cells}, upstream gives the controller "
                            f"<&apps_smmu 0x{STREAM:x} 0x{STREAM_MASK:x}>")
    expected_clock(failures, node, label, UFSHC_CLOCKS)
    return 1


def check_ufsphy(failures, node):
    label = "ufsphy"
    check_window(failures, node, label, WINDOWS["ufsphy"])
    cells = node.prop("#phy-cells")
    if cell_number(cells) != 0:
        failures.append(f"{label}: #phy-cells is {cells!r}, this is a one-cell-less PHY (the board's "
                        "phys = <&ufsphy> passes no argument)")
    reg_names = node.prop("reg-names")
    if reg_names is None or "phy_mem" not in reg_names:
        failures.append(f"{label}: reg-names is {reg_names!r}, the device calls its window phy_mem")
    resets = node.groups("resets")
    if not resets or (resets[0][0].lstrip("&"), int(resets[0][1], 0)) != ("ufshc", 0):
        failures.append(f"{label}: resets is {resets}, the PHY's reset is the controller's <&ufshc 0>")
    expected_clock(failures, node, label, PHY_CLOCKS)
    return 1


def check_ufsice(failures, node):
    label = "ufsice"
    check_window(failures, node, label, WINDOWS["ufsice"])
    compatible = node.prop("compatible")
    if compatible is None or "qcom,ice" not in compatible:
        failures.append(f"{label}: compatible is {compatible!r}, the device declares qcom,ice")
    power = node.groups("power-domains")
    if not power or (power[0][0].lstrip("&"), int(power[0][1], 0)) != ("gcc", 3):
        failures.append(f"{label}: power-domains is {power}, the GDSC the vendor points vdd-hba at "
                        "is &gcc 3 (UFS_PHY_GDSC)")
    if node.prop("clocks") is not None:
        failures.append(f"{label}: carries clocks, and the vendor's four cells (138/136/137/140 upstream, "
                        "177/183/179/181 in its own numbering) are not translated -- see the node's comment")
    return 1


def main():
    if not SOC_DTSI.is_file():
        print(f"FAIL: {SOC_DTSI} does not exist")
        return 1
    raw = SOC_DTSI.read_text(encoding="utf-8")
    masked = mask_comments(raw)
    if re.search(r"qcom,lun", masked):
        print("FAIL: a qcom,lun table appears in the SoC device tree, and no overlay entry on the "
              "device carries one")
        return 1

    failures = []
    wanted = {"ufshc": check_ufshc, "ufsphy": check_ufsphy, "ufs_ice": check_ufsice}
    seen = {}
    for label, name, node in nodes_by_name(masked):
        if label in wanted:
            seen[label] = (name, node)
            wanted[label](failures, node)
    for label in wanted:
        if label not in seen:
            failures.append(f"dts/sdm845.dtsi declares no {label} node")

    for failure in failures:
        print(f"FAIL: {failure}")
    if failures:
        print(f"ufs: {len(seen)} node(s), {len(failures)} problem(s)")
        return 1
    print("ok: the UFS controller (0x1d84000+0x2500, SPI 265, stream 0x100/0xf, BCR 14, "
          "UFS_PHY_GDSC 3) names the binding's nine clocks, the QMP PHY (0x1d87000+0xda8) takes its "
          "two gates and the controller's own reset, and the ICE window (0x1d90000+0x8000) is "
          "described once with no vendor-numbered cell and no LUN table")
    return 0


if __name__ == "__main__":
    sys.exit(main())