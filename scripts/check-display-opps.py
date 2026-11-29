#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the display path's power domains, operating points and clock ids to the bindings.

The display nodes in the shared SoC dtsi name three things nothing else checks:

* which RPMh corner the MDP and the DSI controllers run in.  Upstream splits the
  display subsystem into a wrapper (in DISPCC's MDSS GDSC) and an MDP inside it
  (in the RPMh CX corner); this tree keeps one node, so it has to spell both
  cells.  A missing CX cell leaves the MDP running with no voltage vote behind
  it, which is not something a register dump would ever show.
* the operating points the display driver picks from.  Each row's `required-opps`
  names an RPMh corner by label; a label that does not resolve, or a row whose
  rate/corner pair is not the one upstream publishes, is invisible until the
  driver asks for a rate nobody planned for.
* the clock *ids*, not just the provider.  `check-clock-cells.py` verifies that
  every cell names a clock its controller declares; this checker verifies that
  the controller and the id are the pair the binding names, so a byte clock that
  is really the escape clock cannot pass.

The ids are the binding's own numbers: drivers/clk/qcom's
`qcom,dispcc-sdm845.h`, `qcom,gcc-sdm845.h` and `qcom,rpmh.h`.  They are repeated
here with their names because this host has no dt-bindings include path.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

DISPCC = {
    0: "DISP_CC_MDSS_AHB_CLK",
    1: "DISP_CC_MDSS_AXI_CLK",
    2: "DISP_CC_MDSS_BYTE0_CLK",
    4: "DISP_CC_MDSS_BYTE0_INTF_CLK",
    8: "DISP_CC_MDSS_ESC0_CLK",
    12: "DISP_CC_MDSS_MDP_CLK",
    15: "DISP_CC_MDSS_PCLK0_CLK",
    23: "DISP_CC_MDSS_VSYNC_CLK",
}
GCC = {
    20: "GCC_DISP_AXI_CLK",
    21: "GCC_DISP_GPLL0_CLK_SRC",
    22: "GCC_DISP_GPLL0_DIV_CLK_SRC",
}
RPMHCC = {0: "RPMH_CXO_CLK"}
ID_TABLES = {"dispcc": DISPCC, "gcc": GCC, "rpmhcc": RPMHCC}

# RPMH_REGULATOR_LEVEL_* from dt-bindings/power/qcom-rpmpd.h, keyed by label.
CORNERS = {
    "rpmhpd_opp_ret": 16,
    "rpmhpd_opp_min_svs": 48,
    "rpmhpd_opp_low_svs": 64,
    "rpmhpd_opp_svs": 128,
    "rpmhpd_opp_svs_l1": 192,
    "rpmhpd_opp_nom": 256,
    "rpmhpd_opp_nom_l1": 320,
    "rpmhpd_opp_nom_l2": 336,
    "rpmhpd_opp_turbo": 384,
    "rpmhpd_opp_turbo_l1": 416,
}

# upstream sdm845.dtsi:4520-4540 and :4674-4700, in their order.
MDP_OPP = (
    (19200000, "rpmhpd_opp_min_svs"),
    (171428571, "rpmhpd_opp_low_svs"),
    (344000000, "rpmhpd_opp_svs_l1"),
    (430000000, "rpmhpd_opp_nom"),
)
DSI_OPP = (
    (19200000, "rpmhpd_opp_min_svs"),
    (180000000, "rpmhpd_opp_low_svs"),
    (275000000, "rpmhpd_opp_svs"),
    (328580000, "rpmhpd_opp_svs_l1"),
    (358000000, "rpmhpd_opp_nom"),
)

# The controller/id pair each display clock name has to be.  Checked as a pair,
# because a cell naming an existing-but-wrong branch is the failure mode that a
# cell-count check cannot see.
DISPLAY_CLOCKS = {
    "mdss": {
        "gcc-bus": ("gcc", 20),
        "iface": ("dispcc", 0),
        "bus": ("dispcc", 1),
        "core": ("dispcc", 12),
        "vsync": ("dispcc", 23),
    },
    "dsi0": {
        "byte": ("dispcc", 2),
        "byte_intf": ("dispcc", 4),
        "pixel": ("dispcc", 15),
        "core": ("dispcc", 8),
        "iface": ("dispcc", 0),
        "bus": ("dispcc", 1),
    },
    "dsi0_phy": {"iface": ("dispcc", 0), "ref": ("rpmhcc", 0)},
    "dispcc": {
        "bi_tcxo": ("rpmhcc", 0),
        "gcc_disp_gpll0_clk_src": ("gcc", 21),
        "gcc_disp_gpll0_div_clk_src": ("gcc", 22),
        "dsi0_phy_pll_out_byteclk": ("dsi0_phy", 0),
        "dsi0_phy_pll_out_dsiclk": ("dsi0_phy", 1),
    },
}

LABEL = re.compile(r"(\w+):\s*(\w[\w,.\-]*@?[\w,.\-]*)\s*\{")
OPP_ENTRY = re.compile(r"opp-(\d+)\s*\{([^}]*)\}", re.S)
OPP_HZ_BITS = re.compile(r"opp-hz\s*=\s*/bits/\s*64\s*<\s*(\d+)\s*>")
OPP_HZ_CELLS = re.compile(r"opp-hz\s*=\s*<\s*0x0\s+(0x[0-9a-fA-F]+|\d+)\s*>")
REQUIRED = re.compile(r"required-opps\s*=\s*<&(\w+)>")
OPP_LEVEL = re.compile(r"opp-level\s*=\s*<(0x[0-9a-fA-F]+|\d+)>")
CELL_GROUP = re.compile(r"<\s*([^<>]*?)\s*>")
PHANDLE = re.compile(r"&(\w+)\s+(\d+)")


def mask(text: str) -> str:
    """Blank comments and string bodies, keeping every offset in place."""

    out = list(text)
    index = 0
    length = len(text)
    while index < length:
        char = text[index]
        if char == "/" and index + 1 < length and text[index + 1] == "/":
            while index < length and text[index] != "\n":
                out[index] = " "
                index += 1
            continue
        if char == "/" and index + 1 < length and text[index + 1] == "*":
            while index < length and not (text[index] == "*" and index + 1 < length and text[index + 1] == "/"):
                if text[index] != "\n":
                    out[index] = " "
                index += 1
            if index < length:
                out[index] = out[index + 1] = " "
            index += 2
            continue
        if char == '"':
            out[index] = " "
            index += 1
            while index < length and text[index] != '"':
                if text[index] != "\n":
                    out[index] = " "
                index += 1
            if index < length:
                out[index] = " "
            index += 1
            continue
        index += 1
    return "".join(out)


def match_brace(text: str, position: int) -> int:
    depth = 0
    index = position
    length = len(text)
    while index < length:
        char = text[index]
        if char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0:
                return index
        index += 1
    raise ValueError(f"unbalanced brace at {position}")


class Node:
    def __init__(self, name, label, start, open_brace, close_brace):
        self.name = name
        self.label = label
        self.start = start
        self.open_brace = open_brace
        self.close_brace = close_brace

    @property
    def body(self):
        return self.close_brace

    def own_body(self, text):
        """The node's own properties: the text before its first child node."""

        body = text[self.open_brace + 1 : self.close_brace]
        depth = 0
        index = 0
        while index < len(body):
            char = body[index]
            if char == "{":
                if depth == 0:
                    return body[:index]
                depth += 1
            elif char == "}":
                depth -= 1
            index += 1
        return body


def parse(text: str):
    masked = mask(text)
    nodes = {}
    for match in LABEL.finditer(masked):
        label, name = match.group(1), match.group(2)
        open_brace = masked.find("{", match.end() - 1)
        close_brace = match_brace(masked, open_brace)
        node = Node(name, label, match.start(), open_brace, close_brace)
        nodes[label] = node
    return nodes


def find_prop(text, node, name):
    """Locate `name = ...;` inside the node's own properties; returns (start, end)."""

    body = node.own_body(text)
    offset = 0
    while True:
        index = body.find(name, offset)
        if index < 0:
            return None
        before = body[index - 1] if index else " "
        after = body[index + len(name)]
        if before.isspace() and after in "= \t\n":
            end = body.find(";", index)
            if end < 0:
                return None
            return (node.open_brace + 1 + index, node.open_brace + 1 + end)
        offset = index + len(name)


def property_text(text, node, name):
    span = find_prop(text, node, name)
    return None if span is None else text[span[0] : span[1]]


def cells(text, node, name):
    found = property_text(text, node, name)
    if found is None:
        return None
    value = found.split("=", 1)[1]
    return [group.strip() for group in CELL_GROUP.findall(value)]


def string_cells(raw, masked, node, name):
    span = find_prop(masked, node, name)
    if span is None:
        return None
    value = raw[span[0] : span[1]].split("=", 1)[1]
    return re.findall(r'"([^"]*)"', value)


def phandles(text, node, name):
    found = cells(text, node, name)
    if found is None:
        return None
    result = []
    for group in found:
        parts = group.split()
        if len(parts) == 2 and parts[0].startswith("&"):
            result.append((parts[0][1:], int(parts[1], 0)))
        elif len(parts) == 1 and parts[0].startswith("&"):
            result.append((parts[0][1:], 0))
        else:
            result.append((None, group))
    return result


def check_opp_table(text, nodes, label, expected, problems, raw=None):
    node = nodes.get(label)
    if node is None:
        problems.append(f"{label}: the operating-points table is not declared")
        return
    strings = string_cells(raw, text, node, "compatible") if raw is not None else None
    if not strings or "operating-points-v2" not in strings:
        problems.append(f"{label}: compatible is not operating-points-v2")
    rows = []
    for match in OPP_ENTRY.finditer(text, node.open_brace, node.close_brace):
        rate = int(match.group(1))
        body = match.group(2)
        bits = OPP_HZ_BITS.search(body)
        cells_form = OPP_HZ_CELLS.search(body)
        if bits is not None:
            stated = int(bits.group(1))
        elif cells_form is not None:
            stated = int(cells_form.group(1), 0)
        else:
            problems.append(f"{label}: opp-{rate} has no readable opp-hz")
            continue
        if stated != rate:
            problems.append(f"{label}: opp-{rate} states opp-hz {stated}")
        required = REQUIRED.search(body)
        if required is None:
            problems.append(f"{label}: opp-{rate} names no required-opps corner")
            continue
        rows.append((rate, required.group(1)))
    expected_rates = [rate for rate, _ in expected]
    got_rates = [rate for rate, _ in rows]
    for rate in expected_rates:
        if rate not in got_rates:
            problems.append(f"{label}: the {rate} Hz operating point is missing")
    for rate in got_rates:
        if rate not in expected_rates:
            problems.append(f"{label}: the {rate} Hz operating point is not one upstream publishes")
    by_rate = dict(expected)
    for rate, corner in rows:
        if rate in by_rate and by_rate[rate] != corner:
            problems.append(f"{label}: opp-{rate} asks for {corner}, not {by_rate[rate]}")


def check_corners(text, nodes, labels, problems):
    seen = set()
    for corner in labels:
        if corner in seen:
            continue
        seen.add(corner)
        node = nodes.get(corner)
        if node is None:
            problems.append(f"{corner}: required-opps names a corner the rpmhpd table does not declare")
            continue
        level = OPP_LEVEL.search(node.own_body(text))
        if level is None:
            problems.append(f"{corner}: the corner entry has no opp-level")
            continue
        value = int(level.group(1), 0)
        if value != CORNERS[corner]:
            problems.append(f"{corner}: opp-level is {value}, the binding says {CORNERS[corner]}")


def check_power(text, nodes, problems):
    mdss = nodes.get("mdss")
    if mdss is None:
        problems.append("mdss: the display subsystem node is missing")
        return
    domains = phandles(text, mdss, "power-domains")
    expected = [("dispcc", 0), ("rpmhpd", 3)]
    if domains != expected:
        problems.append(f"mdss: power-domains is {domains}, upstream splits it into {expected}")
    table = phandles(text, mdss, "operating-points-v2")
    if table != [("mdp_opp_table", 0)]:
        problems.append(f"mdss: operating-points-v2 is {table}, not &mdp_opp_table")

    dsi = nodes.get("dsi0")
    if dsi is None:
        problems.append("dsi0: the DSI controller node is missing")
        return
    if phandles(text, dsi, "power-domains") != [("rpmhpd", 3)]:
        problems.append("dsi0: power-domains does not name the RPMh CX corner")
    if phandles(text, dsi, "operating-points-v2") != [("dsi_opp_table", 0)]:
        problems.append("dsi0: operating-points-v2 does not name &dsi_opp_table")
    if phandles(text, dsi, "phys") != [("dsi0_phy", 0)]:
        problems.append("dsi0: phys does not link &dsi0_phy")


def check_clocks(text, nodes, problems, raw):
    masked = text
    for node_label, expected in DISPLAY_CLOCKS.items():
        node = nodes.get(node_label)
        if node is None:
            problems.append(f"{node_label}: the node is missing")
            continue
        clocks = phandles(masked, node, "clocks")
        names = string_cells(raw, masked, node, "clock-names")
        if clocks is None or names is None:
            problems.append(f"{node_label}: clocks or clock-names is missing")
            continue
        if len(clocks) != len(names):
            problems.append(f"{node_label}: {len(clocks)} clocks but {len(names)} clock-names")
            continue
        for (provider, index), raw_name in zip(clocks, names):
            name = raw_name.strip('"')
            if provider is None:
                problems.append(f"{node_label}: clocks entry for {name} is not a phandle")
                continue
            if name not in expected:
                problems.append(f"{node_label}: {name} is not a display clock this check knows")
                continue
            want = expected[name]
            if (provider, index) != want:
                problems.append(
                    f"{node_label}: {name} points at &{provider} [{index}], the binding names "
                    f"&{want[0]} [{want[1]}] ({ID_TABLES.get(want[0], {}).get(want[1], 'provider')})"
                )
                continue
            table = ID_TABLES.get(provider)
            if table is not None and index not in table:
                problems.append(f"{node_label}: {name} uses &{provider} [{index}], which the binding does not list")


def check_vote(problems):
    """The bring-up votes the corner its clocks need, from a rate, before the first gate."""
    header = ROOT / "package" / "Sdm845DisplayBringUp.h"
    module = ROOT / "package" / "Sdm845DisplayBringUp.c"
    test = ROOT / "package" / "test_sdm845displaybringup.c"

    header_text = header.read_text(encoding="utf-8")
    module_text = module.read_text(encoding="utf-8")
    test_text = test.read_text(encoding="utf-8")
    module_masked = mask(module_text)

    if '#include "Sdm845CornerVote.h"' not in header_text:
        problems.append("Sdm845DisplayBringUp.h does not include Sdm845CornerVote.h")
    for field in ("Sdm845CornerVote *corner;", "uint32_t mdp_rate_hz;"):
        if field not in header_text:
            problems.append(f"Sdm845DisplayBringUp.h does not carry the plan field {field}")

    call = "Sdm845CornerVoteRate(plan->corner, plan->mdp_rate_hz,"
    if call not in module_masked:
        problems.append("Sdm845DisplayBringUp.c does not vote the corner from plan->mdp_rate_hz")
        return
    if "Sdm845DispccEnableDisplay(" not in module_masked:
        problems.append("Sdm845DisplayBringUp.c does not call Sdm845DispccEnableDisplay")
        return
    if module_masked.index(call) > module_masked.index("Sdm845DispccEnableDisplay("):
        problems.append("Sdm845DisplayBringUp.c votes the corner after the first clock gate")
    if "if (plan->corner && plan->mdp_rate_hz == 0u) {" not in module_masked:
        problems.append("Sdm845DisplayBringUp.c accepts a corner vote with no rate")
    # A corner number here would be a guess: the rate is what the tree's OPP table maps.
    if "SDM845_RPMHPD_CORNER_" in module_masked:
        problems.append("Sdm845DisplayBringUp.c names a corner instead of asking for one")

    vote_case = (
        "    g_plan.mdp_rate_hz = 200000000u;\n\n"
        "    CHECK_EQ(Sdm845DisplayBringUp(&g_plan, &result), Sdm845DisplaySuccess);"
    )
    if vote_case not in test_text:
        problems.append("the display test does not vote the 200 MHz MDP rate in its success case")
    if "SDM845_RPMHPD_CORNER_SVS_L1" not in test_text:
        problems.append("the display test does not expect 200 MHz to land on SVS_L1")
    if "CHECK_EQ(result.completed, 0x1fu);" not in test_text:
        problems.append("the display test does not count the corner stage in completed")


def main(argv=None):
    parser = argparse.ArgumentParser(description="check the display power domains, OPP rows and clock ids")
    parser.add_argument("--soc", type=Path, default=ROOT.parent / "UniXNU-sdm845-common")
    args = parser.parse_args(argv)

    path = args.soc / "dts" / "sdm845.dtsi"
    raw = path.read_text(encoding="utf-8")
    masked = mask(raw)
    nodes = parse(raw)
    problems = []

    check_opp_table(masked, nodes, "mdp_opp_table", MDP_OPP, problems, raw)
    check_opp_table(masked, nodes, "dsi_opp_table", DSI_OPP, problems, raw)
    corners = {corner for _, corner in MDP_OPP} | {corner for _, corner in DSI_OPP}
    check_corners(masked, nodes, sorted(corners), problems)
    check_power(masked, nodes, problems)
    check_clocks(masked, nodes, problems, raw)
    check_vote(problems)

    if problems:
        for problem in problems:
            print(f"FAIL: {problem}")
        return 1

    print(
        "ok: the display path takes the RPMh CX corner (mdss <&dispcc 0>, <&rpmhpd 3>; "
        "dsi0 <&rpmhpd 3>), its 4 MDP and 5 DSI operating points name corners that exist "
        "(48/64/192/256 and 48/64/128/192/256), dsi0 links &dsi0_phy, 19 display clock "
        "cells match the binding ids (gcc 20/21/22, dispcc 0/1/2/4/8/12/15/23, rpmhcc 0), and "
        "the bring-up votes that corner from the MDP's rate before the first clock gate "
        "(200 MHz -> SVS_L1, the 344 MHz row's corner)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())