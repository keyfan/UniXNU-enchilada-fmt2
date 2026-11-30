#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold every raw clock and power-domain cell in the device trees to its binding.

Neither host has `dtc` and there is no `dt-bindings` directory on the include
path, so the device trees spell clock parents and power domains as raw numbers
(`clock-names` is what carries the meaning back).  A wrong number is silent: the
node still parses, `dtc` would still accept it, and only a kernel that resolved
the cell would notice.

The tables below are the binding headers of Linux v6.6, copied by hand and
checked in so each number has a source:

  include/dt-bindings/clock/qcom,gcc-sdm845.h
  include/dt-bindings/clock/qcom,gpucc-sdm845.h
  include/dt-bindings/clock/qcom,dispcc-sdm845.h
  include/dt-bindings/clock/qcom,rpmh.h

The GDSC tables are the power-domain halves of the same headers (gcc's
UFS_CARD_GDSC 2 and UFS_PHY_GDSC 3, gpucc's GPU_CX_GDSC 0 and GPU_GX_GDSC 1,
dispcc's MDSS_GDSC 0), and the reset table is `qcom,gcc-sdm845.h`'s
GCC_UFS_PHY_BCR 14.  The DSI PHY is a clock provider of its own
(`#clock-cells = <1>`): cell 0 is the byte clock and cell 1 the pixel clock.
`xo_board` is a fixed clock with no cells at all, which is why a parent entry
can carry zero numbers while still being one entry in `clock-names`.

Usage: python scripts/check-clock-cells.py [--soc ../UniXNU-sdm845-common]
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

GCC = {
    2: 'GCC_AGGRE_UFS_PHY_AXI_CLK',
    18: 'GCC_DDRSS_GPU_AXI_CLK',
    19: 'GCC_DISP_AHB_CLK',
    20: 'GCC_DISP_AXI_CLK',
    21: 'GCC_DISP_GPLL0_CLK_SRC',
    22: 'GCC_DISP_GPLL0_DIV_CLK_SRC',
    30: 'GCC_GPU_CFG_AHB_CLK',
    31: 'GCC_GPU_GPLL0_CLK_SRC',
    32: 'GCC_GPU_GPLL0_DIV_CLK_SRC',
    33: 'GCC_GPU_MEMNOC_GFX_CLK',
    128: 'GCC_UFS_MEM_CLKREF_CLK',
    129: 'GCC_UFS_PHY_AHB_CLK',
    130: 'GCC_UFS_PHY_AXI_CLK',
    132: 'GCC_UFS_PHY_ICE_CORE_CLK',
    134: 'GCC_UFS_PHY_PHY_AUX_CLK',
    136: 'GCC_UFS_PHY_RX_SYMBOL_0_CLK',
    137: 'GCC_UFS_PHY_RX_SYMBOL_1_CLK',
    138: 'GCC_UFS_PHY_TX_SYMBOL_0_CLK',
    139: 'GCC_UFS_PHY_UNIPRO_CORE_CLK',
}
GCC_GDSC = {2: 'UFS_CARD_GDSC', 3: 'UFS_PHY_GDSC'}
GCC_RESET = {14: 'GCC_UFS_PHY_BCR'}

GPUCC = {
    0: 'GPU_CC_CX_GMU_CLK',
    1: 'GPU_CC_CXO_CLK',
    2: 'GPU_CC_GMU_CLK_SRC',
    3: 'GPU_CC_PLL1',
}
GPUCC_GDSC = {0: 'GPU_CX_GDSC', 1: 'GPU_GX_GDSC'}

DISPCC = {
    0: 'DISP_CC_MDSS_AHB_CLK',
    1: 'DISP_CC_MDSS_AXI_CLK',
    2: 'DISP_CC_MDSS_BYTE0_CLK',
    3: 'DISP_CC_MDSS_BYTE0_CLK_SRC',
    4: 'DISP_CC_MDSS_BYTE0_INTF_CLK',
    5: 'DISP_CC_MDSS_BYTE1_CLK',
    6: 'DISP_CC_MDSS_BYTE1_CLK_SRC',
    7: 'DISP_CC_MDSS_BYTE1_INTF_CLK',
    8: 'DISP_CC_MDSS_ESC0_CLK',
    9: 'DISP_CC_MDSS_ESC0_CLK_SRC',
    12: 'DISP_CC_MDSS_MDP_CLK',
    13: 'DISP_CC_MDSS_MDP_CLK_SRC',
    14: 'DISP_CC_MDSS_MDP_LUT_CLK',
    15: 'DISP_CC_MDSS_PCLK0_CLK',
    16: 'DISP_CC_MDSS_PCLK0_CLK_SRC',
    17: 'DISP_CC_MDSS_PCLK1_CLK',
    18: 'DISP_CC_MDSS_PCLK1_CLK_SRC',
    19: 'DISP_CC_MDSS_ROT_CLK',
    20: 'DISP_CC_MDSS_ROT_CLK_SRC',
    21: 'DISP_CC_MDSS_RSCC_AHB_CLK',
    22: 'DISP_CC_MDSS_RSCC_VSYNC_CLK',
    23: 'DISP_CC_MDSS_VSYNC_CLK',
    24: 'DISP_CC_MDSS_VSYNC_CLK_SRC',
    25: 'DISP_CC_PLL0',
    26: 'DISP_CC_MDSS_BYTE0_DIV_CLK_SRC',
}
DISPCC_GDSC = {0: 'MDSS_GDSC'}

RPMH = {0: 'RPMH_CXO_CLK', 1: 'RPMH_CXO_CLK_A', 12: 'RPMH_IPA_CLK', 15: 'RPMH_CE_CLK'}

# qcom-rpmpd.h's SDM845_* power domains, one cell each on the RPMh provider.
RPMHPD = {
    0: 'SDM845_EBI',
    1: 'SDM845_MX',
    2: 'SDM845_MX_AO',
    3: 'SDM845_CX',
    4: 'SDM845_CX_AO',
    5: 'SDM845_LMX',
    6: 'SDM845_LCX',
    7: 'SDM845_GFX',
    8: 'SDM845_MSS',
}

# The ten corners upstream's rpmhpd_opp_table declares, as
# RPMH_REGULATOR_LEVEL_* resolves them in qcom-rpmpd.h.
CORNERS = {
    16: 'RETENTION',
    48: 'MIN_SVS',
    64: 'LOW_SVS',
    128: 'SVS',
    192: 'SVS_L1',
    256: 'NOM',
    320: 'NOM_L1',
    336: 'NOM_L2',
    384: 'TURBO',
    416: 'TURBO_L1',
}

DSI_PHY = {0: 'byte clock', 1: 'pixel clock'}

# label -> (clock cells, clock table, power-domain table, reset table). A clock
# width of None means the provider exports no clocks at all, only domains.
PROVIDERS = {
    'gcc': (1, GCC, GCC_GDSC, GCC_RESET),
    'gpucc': (1, GPUCC, GPUCC_GDSC, {}),
    'dispcc': (1, DISPCC, DISPCC_GDSC, {}),
    'rpmhcc': (1, RPMH, {}, {}),
    'rpmhpd': (None, {}, RPMHPD, {}),
    'ufshc': (None, {}, {}, {0: 'the PHY reset line'}),
    'xo_board': (0, {}, {}, {}),
    'dsi0_phy': (1, DSI_PHY, {}, {}),
}

# label -> [(provider, id)], the power domain(s) that consumer owns.  Measured from Linux
# v6.6 arch/arm64/boot/dts/qcom/sdm845.dtsi, not from memory: gcc:1183 (rpmhpd SDM845_CX),
# ufs_mem_hc:2581 (UFS_PHY_GDSC -- the CONTROLLER holds it, the QMP PHY holds none),
# mdss:4460 (dispcc MDSS_GDSC) plus mdss_mdp:4505 (rpmhpd SDM845_CX, merged into this tree's
# single mdss node), mdss_dsi0:4382 (rpmhpd SDM845_CX), adreno_smmu:4860 (gpucc GPU_CX_GDSC)
# and gmu:4881-4882 (GPU_CX_GDSC and GPU_GX_GDSC).  ufs_ice is the vendor node, whose
# vdd-hba-supply points at ufs_phy_gdsc.  Two of these ids are valid on their controller
# (gcc's UFS_CARD_GDSC 2 and UFS_PHY_GDSC 3), so only the pairing can tell a swap from a
# correct tree -- which is why this table exists on top of the id checks above.
EXPECTED_DOMAINS = {
    'gcc': [('rpmhpd', 3)],
    'ufshc': [('gcc', 3)],
    'ufs_ice': [('gcc', 3)],
    'adreno_smmu': [('gpucc', 0)],
    'gmu': [('gpucc', 0), ('gpucc', 1)],
    'mdss': [('dispcc', 0), ('rpmhpd', 3)],
    'dsi0': [('rpmhpd', 3)],
}

LABEL = re.compile(r'(?m)^[ \t]*([A-Za-z_][\w-]*):[ \t]*[A-Za-z0-9,_@.-]*[ \t]*\{')
GROUP = r'(?:<[^>]*>\s*,?\s*)+'
CLOCKS = re.compile(r'\bclocks\s*=\s*(' + GROUP + r');')
POWER = re.compile(r'\bpower-domains\s*=\s*(' + GROUP + r');')
RESETS = re.compile(r'\bresets\s*=\s*(' + GROUP + r');')
CLOCK_NAMES = re.compile(r'\bclock-names\s*=\s*((?:"[^"]*"\s*,?\s*)+);')
POWER_NAMES = re.compile(r'\bpower-domain-names\s*=\s*((?:"[^"]*"\s*,?\s*)+);')
CELLS = re.compile(r'<([^>]*)>')
NAMES = re.compile(r'"([^"]*)"')
PHANDLE = re.compile(r'&([A-Za-z_][\w-]*)((?:\s+-?\d+)*)')


def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', lambda m: '\n' * m.group(0).count('\n'), text, flags=re.S)
    text = re.sub(r'//[^\n]*', '', text)
    return text


def line_of(text, offset):
    return text.count('\n', 0, offset) + 1


def parse_nodes(text):
    """Every node body as (label, start, end) with start/end the brace offsets."""
    nodes, stack, headers = [], [], {}
    header_start = 0
    index = 0
    while index < len(text):
        char = text[index]
        if char == '{':
            label = None
            found = LABEL.search(text[header_start:index + 1])
            if found:
                label = found.group(1)
            stack.append((label, index + 1))
            header_start = index + 1
        elif char == '}':
            if not stack:
                raise SystemExit(f':{line_of(text, index)}: unbalanced closing brace')
            label, start = stack.pop()
            nodes.append((label, start, index))
            header_start = index + 1
        elif char == ';':
            header_start = index + 1
        index += 1
    if stack:
        raise SystemExit(f':{line_of(text, len(text))}: {len(stack)} unterminated node(s)')
    return nodes


def owner(nodes, offset):
    """The smallest node whose body holds the offset."""
    inside = [n for n in nodes if n[1] <= offset < n[2]]
    if not inside:
        return None
    return min(inside, key=lambda n: n[2] - n[1])


def parse_phandles(value):
    """Split a `<&label ids>` list into [(label, [ids])]."""
    groups = []
    for cell in CELLS.findall(value):
        found = PHANDLE.match(cell.strip())
        if not found:
            raise ValueError(cell)
        groups.append((found.group(1), [int(part) for part in found.group(2).split()]))
    return groups


def scan(path):
    text = strip_comments(path.read_text(encoding='utf-8'))
    nodes = parse_nodes(text)
    declared = {}
    for label, start, end in nodes:
        if label:
            declared.setdefault(label, (start, end))
    return text, nodes, declared


def check_providers(files, problems):
    """A provider that consumers reach must declare the cell counts they use."""
    declared = {}
    for path, (text, _nodes, found) in files.items():
        for label, span in found.items():
            declared.setdefault(label, (path, text, span[0], span[1]))
    for label, (width, _table, domains, resets) in PROVIDERS.items():
        if label not in declared:
            continue
        path, text, start, end = declared[label]
        body = text[start:end]
        if width is None:
            if '#clock-cells' in body:
                problems.append(f'{path}:{line_of(text, start)}: '
                                f'{label} exports power domains, not clocks, but declares #clock-cells')
        elif f'#clock-cells = <{width}>;' not in body:
            problems.append(f'{path}:{line_of(text, start)}: {label} does not declare #clock-cells = <{width}>')
        if resets and '#reset-cells = <1>;' not in body:
            problems.append(f'{path}:{line_of(text, start)}: {label} has reset consumers but no #reset-cells = <1>')
        if domains and '#power-domain-cells = <1>;' not in body:
            problems.append(f'{path}:{line_of(text, start)}: '
                            f'{label} has power-domain consumers but no #power-domain-cells = <1>')


def check_file(path, text, nodes, problems, counts):
    def fail(offset, message):
        problems.append(f'{path}:{line_of(text, offset)}: {message}')

    for match in CLOCKS.finditer(text):
        node = owner(nodes, match.start())
        where = node[0] or 'the root node'
        try:
            groups = parse_phandles(match.group(1))
        except ValueError as error:
            fail(match.start(), f'{where}: clocks cell {error} is not a phandle group')
            continue
        entries = 0
        for label, ids in groups:
            if label not in PROVIDERS:
                fail(match.start(), f'{where}: &{label} is not a clock provider this check knows')
                continue
            width, table, _, _ = PROVIDERS[label]
            if width is None:
                fail(match.start(), f'{where}: &{label} exports power domains, not clocks')
                continue
            if len(ids) != width:
                fail(match.start(), f'{where}: &{label} takes {width} cells, the cell lists {len(ids)}')
                continue
            if width and ids[0] not in table:
                known = ', '.join(f'{table[number]} {number}' for number in sorted(table))
                fail(match.start(), f'{where}: &{label} {ids[0]} is not a clock of that controller ({known})')
                continue
            entries += 1
            counts['cells'] += width
        counts['consumers'] += 1
        counts['entries'] += entries

        names = CLOCK_NAMES.search(text, node[1] if node else 0)
        if names is None or (node and not (node[1] <= names.start() < node[2])):
            fail(match.start(), f'{where}: clocks without a clock-names property in the same node')
            continue
        listed = NAMES.findall(names.group(1))
        if len(listed) != entries:
            fail(match.start(), f'{where}: {entries} clock entries but {len(listed)} clock names ({", ".join(listed)})')
            continue
        if len(set(listed)) != len(listed):
            fail(match.start(), f'{where}: clock names repeat ({", ".join(listed)})')
        counts['names'] += len(listed)

    for match in POWER.finditer(text):
        node = owner(nodes, match.start())
        where = node[0] or 'the root node'
        try:
            groups = parse_phandles(match.group(1))
        except ValueError as error:
            fail(match.start(), f'{where}: power-domains cell {error} is not a phandle group')
            continue
        for label, ids in groups:
            if label not in PROVIDERS:
                fail(match.start(), f'{where}: &{label} is not a power-domain provider this check knows')
                continue
            table = PROVIDERS[label][2]
            if len(ids) != 1:
                fail(match.start(), f'{where}: &{label} takes one power-domain cell, the cell lists {len(ids)}')
                continue
            if not table:
                fail(match.start(), f'{where}: &{label} declares no power domains')
                continue
            if ids[0] not in table:
                known = ', '.join(f'{table[number]} {number}' for number in sorted(table))
                fail(match.start(), f'{where}: &{label} {ids[0]} is not a power domain of that controller ({known})')
                continue
            counts['domains'] += 1
        names = POWER_NAMES.search(text, node[1] if node else 0)
        if names is not None and node and node[1] <= names.start() < node[2]:
            listed = NAMES.findall(names.group(1))
            if len(listed) != len(groups):
                fail(match.start(), f'{where}: {len(groups)} power domains but {len(listed)} power-domain names')

    for match in RESETS.finditer(text):
        node = owner(nodes, match.start())
        where = node[0] or 'the root node'
        try:
            groups = parse_phandles(match.group(1))
        except ValueError as error:
            fail(match.start(), f'{where}: resets cell {error} is not a phandle group')
            continue
        for label, ids in groups:
            if label not in PROVIDERS:
                fail(match.start(), f'{where}: &{label} is not a reset provider this check knows')
                continue
            table = PROVIDERS[label][3]
            if not table:
                fail(match.start(), f'{where}: &{label} declares no resets')
                continue
            if len(ids) != 1 or ids[0] not in table:
                fail(match.start(), f'{where}: &{label} {ids} is not a reset of that controller')
                continue
            counts['resets'] += 1


OPP_LEVEL = re.compile(r'\bopp-level\s*=\s*<(\d+)>;')


def check_corners(path, text, nodes, problems):
    """The RPMh corner table must name each of the binding's levels once."""
    seen = {}
    for label, start, end in nodes:
        if not label or not label.startswith('rpmhpd_opp_'):
            continue
        body = text[start:end]
        if '{' in body:
            continue  # the opp-table node itself, not a corner entry
        found = OPP_LEVEL.search(body)
        if found is None:
            problems.append(f'{path}:{line_of(text, start)}: {label} declares no opp-level')
            continue
        value = int(found.group(1))
        if value not in CORNERS:
            known = ', '.join(f'{CORNERS[level]} {level}' for level in sorted(CORNERS))
            problems.append(f'{path}:{line_of(text, start)}: '
                            f'{label} opp-level {value} is not an RPMh corner ({known})')
            continue
        if value in seen:
            problems.append(f'{path}:{line_of(text, start)}: {label} repeats {seen[value]}\'s corner {value}')
            continue
        seen[value] = label
    missing = sorted(CORNERS[value] for value in set(CORNERS) - set(seen))
    if missing:
        problems.append(f'{path}: the corner table does not declare {", ".join(missing)}')


def check_domain_consumers(files, problems):
    """Every consumer that takes a power domain takes the one its node owns."""
    declared = {}
    for path, (text, _nodes, found) in files.items():
        for label, span in found.items():
            declared.setdefault(label, (path, text, span[0], span[1]))
    pinned = set()
    for label, expected in EXPECTED_DOMAINS.items():
        pinned.add(label)
        if label not in declared:
            problems.append(f'{label}: expected power-domain consumer is missing from both trees')
            continue
        path, text, start, end = declared[label]
        body = text[start:end]
        match = POWER.search(body)
        if match is None:
            problems.append(f'{path}:{line_of(text, start)}: {label} owns {expected} and declares no power-domains')
            continue
        try:
            groups = parse_phandles(match.group(1))
        except ValueError as error:
            problems.append(f'{path}:{line_of(text, start)}: {label}: power-domains cell {error} is not a phandle group')
            continue
        actual = [(provider, ids[0] if ids else None) for provider, ids in groups]
        if actual != expected:
            wanted = ', '.join(f'&{provider} {ident}' for provider, ident in expected)
            problems.append(f'{path}:{line_of(text, start)}: '
                            f'{label} takes {actual}, the binding gives it {wanted}')
    # A consumer nobody pinned is a consumer nobody checked: a new node that takes a domain has to
    # be added here with the binding line that gives it that domain.
    for path, (text, nodes, _found) in files.items():
        for match in POWER.finditer(text):
            node = owner(nodes, match.start())
            label = node[0] if node else None
            if label and label not in pinned:
                problems.append(f'{path}:{line_of(text, match.start())}: '
                                f'{label} takes a power domain and EXPECTED_DOMAINS does not pin it')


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
    problems = []
    counts = {'consumers': 0, 'entries': 0, 'cells': 0, 'names': 0, 'domains': 0, 'resets': 0}
    files = {}
    for path in paths:
        files[path] = scan(path)
    check_providers(files, problems)
    check_domain_consumers(files, problems)
    for path, (text, nodes, _declared) in files.items():
        check_file(path, text, nodes, problems, counts)
    soc = args.soc / 'dts/sdm845.dtsi'
    soc_text, soc_nodes, _soc_declared = files[soc]
    check_corners(soc, soc_text, soc_nodes, problems)
    if problems:
        raise SystemExit('\n'.join(problems))
    print(f'ok: {counts["consumers"]} clock consumers name {counts["names"]} cells '
          f'({counts["entries"]} parents, {counts["cells"]} ids checked against 4 controllers), '
          f'{counts["domains"]} power domains ({len(EXPECTED_DOMAINS)} consumers pinned to the domain '
          f'their node owns), {counts["resets"]} resets resolve in '
          + ', '.join(str(p.name) for p in paths))
    return 0


if __name__ == '__main__':
    sys.exit(main())