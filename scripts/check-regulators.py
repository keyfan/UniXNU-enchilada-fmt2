#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the board's PMIC rails to the RPMh regulator binding and the live FDT.

The touch controller, the panel and the DSI link all draw power from PM8998
LDOs that are voted through the RPMh RSC.  Three separate things can be wrong
and none of them is visible to a device-tree compiler:

  * the container can sit on the wrong node, in which case the regulator driver
    never gets its mailbox client and the rails read back as -ENODEV;
  * a child can be named after the vendor tree's per-rail convention
    (/soc/rpmh-regulator-ldoa14 with qcom,resource-name = "ldoa14") instead of
    the RPMh binding's resource name, in which case the driver looks up a rail
    the PMIC does not have;
  * the voltage window can drift from the one the device's own FDT declares,
    in which case the rail is voted to a corner this board never validated.

The reference numbers below are the live FDT's, read from the vendor containers
/soc/rpmh-regulator-ldoNN/regulator-lNN of the recovery kernel's tree (dtbo
entry 9):

  ldo1   880000/880000       the DSI PHY's core rail (vdda-0p9)
  ldo14  1800000/1880000     the panel's vddio
  ldo26  1200000/1200000     the DSI controller's vdda-1p2
  ldo28  2856000/3008000     the touch controller's vdd_2v8

and the RSC they hang off is /soc/mailbox@179e0000, whose two windows are
0x179e0000+0x100 (mailbox) and 0x179e0d00+0x3000 (TCS).  That address is *not*
upstream's 0x179c0000: a vote sent 0x20000 low lands in no register this chip
decodes, which is why the base is pinned here next to the rails.

Usage: python scripts/check-regulators.py [--soc ../UniXNU-sdm845-common]
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

# Measured from the device: /soc/mailbox@179e0000.
RSC_BASE = 0x179E0000
RSC_DRV_WINDOW = 0x100
RSC_TCS = 0x179E0D00
RSC_TCS_WINDOW = 0x3000
UPSTREAM_BASE = 0x179C0000

CONTAINER_COMPATIBLE = 'qcom,pm8998-rpmh-regulators'
PMIC_ID = 'a'
INITIAL_MODE = '0x4'  # RPMH_REGULATOR_MODE_HPM, raw: no dt-bindings on the path

# child node name -> (label, min uV, max uV), straight from the live FDT.
RAILS = {
    'ldo1': ('vreg_l1a_0p875', 880000, 880000),
    'ldo14': ('vreg_l14a_1p88', 1800000, 1880000),
    'ldo26': ('vreg_l26a_1p2', 1200000, 1200000),
    'ldo28': ('vreg_l28a_3p0', 2856000, 3008000),
}

# The consumers this draft describes, and the rail the live FDT gives them.
# Keys are node labels where the node has one, otherwise the full node name.
CONSUMERS = {
    'touchscreen@20': ('vdd_2v8-supply', 'vreg_l28a_3p0'),
    'panel@0': ('vddio-supply', 'vreg_l14a_1p88'),
    'dsi0': ('vdda-supply', 'vreg_l26a_1p2'),
    'dsi0_phy': ('vdda-supply', 'vreg_l1a_0p875'),
}

# The vendor's per-rail container shape; the RPMh binding's shape is the
# per-PMIC one, so these properties must not survive the port.
VENDOR_MARKERS = ('qcom,resource-name', 'qcom,regulator-type',
                  'qcom,mode-threshold-currents', 'qcom,supported-modes')

NUMBERS = re.compile(r'0x[0-9a-fA-F]+|\d+')
PHANDLE = re.compile(r'&([A-Za-z_][\w-]*)')


def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', lambda m: '\n' * m.group(0).count('\n'), text, flags=re.S)
    text = re.sub(r'//[^\n]*', '', text)
    return text


def line_of(text, offset):
    return text.count('\n', 0, offset) + 1


def parse_nodes(text):
    """Every node as {name, label, overlay, start, end}, start/end brace offsets."""
    nodes, stack, header_start = [], [], 0
    index = 0
    while index < len(text):
        char = text[index]
        if char == '{':
            header = text[header_start:index].strip()
            node = {'name': '', 'label': None, 'overlay': None,
                    'start': index + 1}
            if header.startswith('&'):
                node['overlay'] = header[1:]
            elif ':' in header:
                label, _, name = header.partition(':')
                node['label'] = label.strip()
                node['name'] = name.strip()
            else:
                node['name'] = header
            stack.append(node)
            header_start = index + 1
        elif char == '}':
            if not stack:
                raise SystemExit(f':{line_of(text, index)}: unbalanced closing brace')
            node = stack.pop()
            node['end'] = index
            nodes.append(node)
            header_start = index + 1
        elif char == ';':
            header_start = index + 1
        index += 1
    if stack:
        raise SystemExit(f':{line_of(text, len(text))}: {len(stack)} unterminated node(s)')
    return nodes


def own_body(text, node):
    """A node's own properties: everything before its first child node."""
    body = text[node['start']:node['end']]
    cut = body.find('{')
    return body if cut < 0 else body[:cut]


def find_node(nodes, key):
    """The node a CONSUMERS key names: by label, then overlay, then node name."""
    for field in ('label', 'overlay', 'name'):
        for node in nodes:
            if node[field] == key:
                return node
    return None


def scan(path):
    text = strip_comments(path.read_text(encoding='utf-8'))
    return text, parse_nodes(text)


def check_rsc_base(path, text, nodes, problems):
    """The RSC node must carry the address the device's own mailbox node has."""
    node = next((n for n in nodes if n['name'].startswith('rsc@')), None)
    if node is None:
        problems.append(f'{path}: no rsc@ node')
        return
    where = f'{path}:{line_of(text, node["start"])}'
    where = f'{where}: {node["name"]}'
    body = own_body(text, node)
    # Two windows, not one: the DRV block the registers live behind, then the TCS block the driver
    # reaches with qcom,tcs-offset. Both are quoted from /soc/mailbox@179e0000.
    found = re.search(r'reg\s*=\s*((?:<[^>]*>\s*,?\s*)+);', body, re.S)
    if found is None:
        problems.append(f'{where}: no reg property')
        return
    windows = []
    for group in re.findall(r'<([^>]*)>', found.group(1)):
        cells = [int(token, 0) for token in NUMBERS.findall(group)]
        if len(cells) != 4:
            problems.append(f'{where}: a reg group has {len(cells)} cells, the board uses 2+2')
            return
        windows.append(((cells[0] << 32) | cells[1], (cells[2] << 32) | cells[3]))
    expected = ((RSC_BASE, RSC_DRV_WINDOW), (RSC_TCS, RSC_TCS_WINDOW))
    if len(windows) != len(expected):
        problems.append(f'{where}: reg describes {len(windows)} window(s), '
                        f'the mailbox node has {len(expected)} (DRV then TCS)')
    else:
        for (base, size), (want_base, want_size), what in (
            (windows[0], expected[0], 'DRV'),
            (windows[1], expected[1], 'TCS'),
        ):
            if base != want_base or size != want_size:
                problems.append(f'{where}: the {what} window is {base:#x}+{size:#x}, the device '
                                f'declares {want_base:#x}+{want_size:#x}')
        drv_base, drv_size = windows[0]
        tcs_base, tcs_size = windows[1]
        if drv_base != RSC_BASE:
            problems.append(f'{where}: starts at {drv_base:#x}, but /soc/mailbox@179e0000 '
                            f'puts the RSC at {RSC_BASE:#x} (upstream writes {UPSTREAM_BASE:#x})')
        if tcs_base < drv_base + drv_size and drv_base < tcs_base + tcs_size:
            problems.append(f'{where}: the DRV and TCS windows overlap')
        offset = tcs_base - drv_base
        if offset != RSC_TCS - RSC_BASE:
            problems.append(f'{where}: the TCS window starts {offset:#x} past the DRV window, '
                            f'qcom,tcs-offset is {RSC_TCS - RSC_BASE:#x}')
    if node['name'] != f'rsc@{RSC_BASE:x}':
        problems.append(f'{where}: the node name says {node["name"]}, the measured base is {RSC_BASE:#x}')


def check_container(path, text, nodes, problems):
    """One per-PMIC container, attached to the RSC, in the binding's shape."""
    containers = [n for n in nodes
                  if CONTAINER_COMPATIBLE in own_body(text, n)]
    if len(containers) != 1:
        problems.append(f'{path}: {len(containers)} nodes declare {CONTAINER_COMPATIBLE}, '
                        f'expected exactly one')
        return None
    node = containers[0]
    where = f'{path}:{line_of(text, node["start"])}: {node["name"]}'
    body = own_body(text, node)
    if f'qcom,pmic-id = "{PMIC_ID}";' not in body:
        problems.append(f'{where}: no qcom,pmic-id = "{PMIC_ID}" (the driver names each rail '
                        f'from the PMIC id and the child name)')
    for marker in VENDOR_MARKERS:
        if marker in body:
            problems.append(f'{where}: carries {marker}, the vendor per-rail shape -- the RPMh '
                            f'binding takes none of these')

    # It has to be a child of &rsc, which is where its mailbox client comes from.
    overlay = re.search(r'&rsc\s*\{', text)
    if overlay is None:
        problems.append(f'{path}: no &rsc overlay for the container to sit under')
    elif not overlay.end() <= node['start']:
        problems.append(f'{where}: is not inside the &rsc overlay')
    else:
        depth = 0
        for offset in range(overlay.end() - 1, node['start'] - 1):
            if text[offset] == '{':
                depth += 1
            elif text[offset] == '}':
                depth -= 1
        if depth != 1:
            problems.append(f'{where}: sits at overlay depth {depth}, expected 1 (a direct child of &rsc)')
    return node


def check_rails(path, text, nodes, problems, container):
    """Each measured rail: name, label, window, and the absence of a name."""
    if container is None:
        return 0
    children = [n for n in nodes if container['start'] < n['start'] and n['end'] < container['end']]
    seen = {}
    extras = []
    for node in children:
        if node['name'] in RAILS:
            seen[node['name']] = node
        elif node['name'].startswith(('ldo', 'smps', 'lvs')):
            extras.append(node)
    missing = sorted(set(RAILS) - set(seen))
    if missing:
        problems.append(f'{path}: the container does not declare {", ".join(missing)}')
    for node in extras:
        problems.append(f'{path}:{line_of(text, node["start"])}: {node["name"]} is not a rail this '
                        f'board\'s nodes consume')

    ok = 0
    for name, node in sorted(seen.items()):
        label, low, high = RAILS[name]
        where = f'{path}:{line_of(text, node["start"])}: {name}'
        before = len(problems)
        body = own_body(text, node)
        if node['label'] != label:
            problems.append(f'{where}: is labelled {node["label"]}, expected {label}')
        if 'regulator-name' in body:
            problems.append(f'{where}: sets regulator-name; upstream lets the driver derive it '
                            f'from qcom,pmic-id and the child name')
        values = {}
        for match in re.finditer(r'regulator-(min|max)-microvolt\s*=\s*<([^>]*)>;', body):
            numbers = NUMBERS.findall(match.group(2))
            values[match.group(1)] = int(numbers[0], 0) if numbers else -1
        for edge, expected in (('min', low), ('max', high)):
            got = values.get(edge)
            if got is None:
                problems.append(f'{where}: no regulator-{edge}-microvolt')
            elif got != expected:
                problems.append(f'{where}: regulator-{edge}-microvolt is {got}, the live FDT '
                                f'declares {expected}')
        mode = re.search(r'regulator-initial-mode\s*=\s*<([^>]*)>;', body)
        if mode is None:
            problems.append(f'{where}: no regulator-initial-mode')
        elif mode.group(1).strip() != INITIAL_MODE:
            problems.append(f'{where}: regulator-initial-mode is <{mode.group(1).strip()}>, '
                            f'expected <{INITIAL_MODE}> (RPMH_REGULATOR_MODE_HPM)')
        if len(problems) == before:
            ok += 1
    return ok


def check_consumers(path, text, nodes, problems, counts):
    """The four nodes this draft powers must point at the measured rail."""
    for key, (property_name, label) in sorted(CONSUMERS.items()):
        node = find_node(nodes, key)
        if node is None:
            problems.append(f'{path}: no node named {key} (the {property_name} consumer)')
            continue
        where = f'{path}:{line_of(text, node["start"])}: {key}'
        body = own_body(text, node)
        found = re.search(re.escape(property_name) + r'\s*=\s*<([^>]*)>;', body)
        if found is None:
            problems.append(f'{where}: no {property_name}')
            continue
        phandle = PHANDLE.search(found.group(1))
        if phandle is None:
            problems.append(f'{where}: {property_name} names no phandle')
            continue
        if phandle.group(1) != label:
            problems.append(f'{where}: {property_name} points at &{phandle.group(1)}, the live '
                            f'FDT gives this consumer &{label}')
            continue
        counts['supplies'] += 1


def check_stand_ins(path, text, nodes, problems):
    """A fixed regulator at a measured rail's voltage is a stand-in, not a rail."""
    measured = {(low, high) for _label, low, high in RAILS.values()}
    for node in nodes:
        body = own_body(text, node)
        if 'regulator-fixed' not in body:
            continue
        values = {}
        for match in re.finditer(r'regulator-(min|max)-microvolt\s*=\s*<([^>]*)>;', body):
            numbers = NUMBERS.findall(match.group(2))
            values[match.group(1)] = int(numbers[0], 0) if numbers else -1
        window = (values.get('min'), values.get('max'))
        if window in measured:
            problems.append(f'{path}:{line_of(text, node["start"])}: {node["name"] or "a node"} is a '
                            f'regulator-fixed at {window[0]}/{window[1]} uV, which is PM8998 rail '
                            f'territory -- point the consumer at the rail instead')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--soc', type=Path, default=ROOT.parent / 'UniXNU-sdm845-common',
                        help='SoC layer checkout that holds dts/sdm845.dtsi')
    parser.add_argument('--dts', type=Path, default=ROOT / 'dts/enchilada.dts',
                        help='board device tree to check (default dts/enchilada.dts)')
    args = parser.parse_args()
    soc = args.soc / 'dts/sdm845.dtsi'
    for path in (args.dts, soc):
        if not path.is_file():
            raise SystemExit(f'{path}: no such file; pass --soc <path to UniXNU-sdm845-common>')

    problems = []
    counts = {'supplies': 0}
    soc_text, soc_nodes = scan(soc)
    board_text, board_nodes = scan(args.dts)

    check_rsc_base(soc, soc_text, soc_nodes, problems)
    container = check_container(args.dts, board_text, board_nodes, problems)
    rails = check_rails(args.dts, board_text, board_nodes, problems, container)
    check_consumers(args.dts, board_text, board_nodes, problems, counts)
    check_stand_ins(args.dts, board_text, board_nodes, problems)

    if problems:
        raise SystemExit('\n'.join(problems))
    windows = []
    for name, (_label, low, high) in sorted(RAILS.items()):
        windows.append(f'{name} {low}' if low == high else f'{name} {low}-{high}')
    print(f'ok: {rails} PM8998 rails hang off the RSC at {RSC_BASE:#x} '
          f'(TCS {RSC_TCS:#x}) in the binding\'s shape ({", ".join(windows)}), '
          f'{counts["supplies"]} supplies point at them, no fixed stand-in left in {args.dts.name}')
    return 0


if __name__ == '__main__':
    sys.exit(main())