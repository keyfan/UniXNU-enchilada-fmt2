#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold every `interrupts` property to its controller's `#interrupt-cells`.

An interrupt specifier is a list of numbers whose width is declared once, by the
controller, in `#interrupt-cells`.  Three controllers take three different widths:

    intc  3 cells   (type, number, flags)          GIC SPIs and PPIs
    mdss  1 cell    (number)                       the display subsystem's own
                                                   interrupt controller, which
                                                   its DSI children report to
    tlmm  2 cells   (gpio, flags)                  a GPIO bank used as an
                                                   interrupt parent, which is how
                                                   the touch controller is wired

The board tree got this wrong in the same file that declares the width.  `mdss`
says `#interrupt-cells = <1>` and its `dsi0` child passed `<4 0>` -- two numbers,
copied from the vendor overlay (whose own `mdss_mdp` declares one cell and whose
`qcom,mdss_dsi_ctrl0@ae94000` passes `<0x4 0x0>` all the same).  A kernel reading
that property takes 4 as the interrupt and then looks for a second specifier in
the number 0, which is not a line the display controller has ever reported.
Nothing compiled here would catch it: there is no `dtc` on this host.

Every number this machine actually reports is pinned below, measured from the
device's own FDT (`/sys/firmware/fdt`, kept at work/tmp/live-fdt/enchilada-live.dtb
and dumped with work/tmp/fdt_nodes.py):

    /soc/qcom,gmu                    interrupts = 0x0 0x130 0x0, 0x0 0x131 0x0
    /soc/qcom,kgsl-3d0@5000000       interrupts = 0x0 0x12c 0x0
    /soc/qcom,mdss_mdp@ae00000       interrupts = 0x0 0x53 0x0
    /soc/qcom,mdss_dsi_ctrl0@ae94000 interrupts = 0x4 0x0   (parent: mdss_mdp)
    /soc/qcom,ufshc                  interrupts = 0x0 0x109 0x0   (SPI index 265)
    /soc/mailbox@179e0000            interrupts = 0x0 0x5 0x0     (SPI index 5)
    /soc/mailbox@af20000             interrupts = 0x0 0x81 0x0    (SPI index 129)
    /soc/qcom,kgsl-iommu             ten lines, 0xe5/0xe7/0x16c..0x173
    apps SMMU                        sixty-five lines, the first 0x41
    /soc/.../synaptics-rmi-ts@20     interrupts = 0x7d 0x2008 (parent: tlmm)

Usage:  python scripts/check-interrupts.py [--soc <path>] [--dts <path>] [--quiet]
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]

# label: #interrupt-cells
CONTROLLERS = {
    "intc": 3,
    "mdss": 1,
    "tlmm": 2,
}

# The controllers must say what they are; a wrong compatible string is a driver
# that never probes, so the GIC's is held too.
CONTROLLER_COMPATIBLES = {
    "intc": ("arm,gic-v3",),
    "mdss": None,
    "tlmm": None,
}

# label: (interrupt parent, the numbers this machine reports)
MEASURED = {
    "gmu": ("intc", (304, 305)),
    "gpu": ("intc", (300,)),
    "mdss": ("intc", (83,)),
    # The FDT writes 0x109: that is 265, not 109. 109 is the apps SMMU's
    # fourteenth context bank, which the shape below passes through.
    "ufshc": ("intc", (265,)),
    "disp_rsc": ("intc", (129,)),
    # The cell carries the SPI's index, not the line's number: arm-gic.h defines
    # GIC_SPI as 0 and irq-gic.c adds 32, so 5 is hwirq 37.
    "rsc": ("intc", (5,)),
    "adreno_smmu": ("intc", (229, 231, 364, 365, 366, 367, 368, 369, 370, 371)),
    "dsi0": ("mdss", (4,)),
}

# The apps SMMU's list is long enough that only its shape is pinned: 65 lines,
# the first of them the global interrupt (the FDT says 0x0 0x41 0x0).
MEASURED_SHAPE = {
    "apps_smmu": ("intc", 65, 65),
}

# Nodes with no label of their own are found by their device-tree name.
MEASURED_BY_NAME = {
    "touchscreen@20": ("tlmm", (125,)),
}

LABEL = re.compile(r"([A-Za-z_][\w-]*)\s*:\s*[\w@,-]+(?:@[0-9a-fA-F]+)?\s*\{")
INTERRUPTS = re.compile(r"(?<![-\w])interrupts\s*=\s*((?:<[^>]*>\s*,?\s*)+);")
INTERRUPT_PARENT = re.compile(r"interrupt-parent\s*=\s*<&\s*([\w-]+)\s*>")
INT_CELLS = re.compile(r"#interrupt-cells\s*=\s*<\s*(\d+)\s*>")
INTERRUPT_CONTROLLER = re.compile(r"(?<![-\w])interrupt-controller\s*;")
INTERRUPT_NAMES = re.compile(r"interrupt-names\s*=\s*((?:\"[^\"]*\"\s*,?\s*)+);")
COMPATIBLE = re.compile(r'compatible\s*=\s*((?:"[^"]*"\s*(?:,\s*)?)+);')
GROUP = re.compile(r"<([^>]*)>")
DEFAULT_PARENT = "intc"

failures = []


def fail(message):
    failures.append(message)


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def line_of(text, offset):
    return text.count("\n", 0, offset) + 1


def labelled_nodes(text):
    """Return label -> (start, end) for every labelled node body in the text."""
    nodes = {}
    for match in LABEL.finditer(text):
        depth, index = 1, match.end()
        while index < len(text) and depth:
            char = text[index]
            if char == "{":
                depth += 1
            elif char == "}":
                depth -= 1
            index += 1
        nodes[match.group(1)] = (match.start(), index)
    return nodes


def enclosing_body(text, offset):
    """Return (start, end) of the innermost `{...}` block containing `offset`."""
    depth, open_at = 0, None
    for index in range(offset, -1, -1):
        char = text[index]
        if char == "}":
            depth += 1
        elif char == "{":
            if depth == 0:
                open_at = index
                break
            depth -= 1
    if open_at is None:
        return None, None
    depth = 0
    for index in range(open_at, len(text)):
        char = text[index]
        if char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0:
                return open_at, index
    return open_at, None


def node_own_body(text, body_start, body_end):
    """The node's own properties: its body up to its first child node."""
    depth, first_child = 0, None
    for index in range(body_start + 1, body_end):
        char = text[index]
        if char == "{":
            if depth == 0 and first_child is None:
                first_child = index
            depth += 1
        elif char == "}":
            depth -= 1
        elif first_child is not None:
            break
    if first_child is None:
        return text[body_start + 1:body_end]
    header_start = text.rfind("\n", body_start, first_child) + 1
    return text[body_start + 1:header_start]


def node_name(text, body_start):
    """The label when the node has one (that is what the measured table names),
    otherwise its device-tree name, e.g. `touchscreen@20`."""
    header_start = text.rfind("\n", 0, body_start) + 1
    header = text[header_start:body_start].strip().lstrip("&").strip()
    if ":" in header:
        return header.split(":")[0].strip()
    return header.split()[-1].rstrip("{").strip() if header else ""


def resolve_parent(text, body_start, limit=16):
    """Walk outward from a node until a node declares `interrupt-parent`."""
    for _ in range(limit):
        start, end = enclosing_body(text, max(body_start - 1, 0))
        if start is None:
            break
        own = node_own_body(text, start, end)
        match = INTERRUPT_PARENT.search(own)
        if match:
            return match.group(1)
        body_start = start
    return DEFAULT_PARENT


def groups_of(body):
    """Return the `<...>` groups of a property as lists of integer strings."""
    return [[token for token in group.replace(",", " ").split() if token]
            for group in GROUP.findall(body)]


def numbers_of(groups, width):
    """The line number each specifier carries; the GIC keeps it in cell 1."""
    if width == 3:
        return [int(group[1], 0) for group in groups if len(group) == 3]
    if width == 1:
        return [int(group[0], 0) for group in groups if len(group) == 1]
    return [int(group[0], 0) for group in groups if len(group) == width]


def check_controller(label, body):
    width = CONTROLLERS[label]
    expected = CONTROLLER_COMPATIBLES.get(label)
    if not INTERRUPT_CONTROLLER.search(body):
        fail(f"{label}: the node is an interrupt parent in the trees and does not declare "
             f"`interrupt-controller`")
    cells = INT_CELLS.search(body)
    if not cells:
        fail(f"{label}: no #interrupt-cells, so no consumer's specifier has a width")
    elif int(cells.group(1)) != width:
        fail(f"{label}: #interrupt-cells = <{cells.group(1)}> but this check and the upstream "
             f"tree put {width} numbers in each specifier")
    if expected is not None:
        found = COMPATIBLE.search(body)
        if not found:
            fail(f"{label}: no compatible string")
        else:
            declared = tuple(re.findall(r'"([^"]*)"', found.group(1)))
            if declared[: len(expected)] != expected:
                fail(f"{label}: binds {declared}, upstream binds {expected}")


def check_consumer(text, path, name, body_start, body_end):
    own = node_own_body(text, body_start, body_end)
    match = INTERRUPTS.search(own)
    if not match:
        return None
    line = line_of(text, body_start + 1)
    own_parent = INTERRUPT_PARENT.search(own)
    parent = own_parent.group(1) if own_parent else resolve_parent(text, body_start)
    if parent not in CONTROLLERS:
        fail(f"{path}:{line}: {name or 'a node'} names interrupt parent '{parent}', which is "
             f"not an interrupt controller this check knows "
             f"({', '.join(sorted(CONTROLLERS))})")
        return None
    width = CONTROLLERS[parent]
    groups = groups_of(match.group(1))
    for index, group in enumerate(groups):
        if len(group) != width:
            fail(f"{path}:{line}: {name} specifier {index} passes {len(group)} number(s) to "
                 f"{parent}, which declares {width} cell(s) -- "
                 f"{'the extra cells are read as another interrupt' if len(group) > width else 'the specifier is short'}")
    numbers = numbers_of(groups, width)
    if width == 3:
        for group in groups:
            if len(group) != 3:
                continue
            kind, number, flags = int(group[0], 0), int(group[1], 0), int(group[2], 0)
            if kind not in (0, 1):
                fail(f"{path}:{line}: {name} specifier type {kind} is neither SPI (0) nor PPI (1)")
            elif kind == 0 and not 0 <= number <= 987:
                fail(f"{path}:{line}: {name} claims SPI index {number}, and the binding's SPI "
                     f"indices run 0..987 (gic_irq_domain_translate adds 32 for the hwirq)")
            elif kind == 1 and not 0 <= number <= 15:
                fail(f"{path}:{line}: {name} claims PPI {number}, and DT PPIs are 0..15 "
                     f"(the architected PPI numbers 16..31 minus 16)")
            if flags not in (0, 1, 4, 8):
                fail(f"{path}:{line}: {name} flags {flags} are not a GIC trigger type "
                     f"(0 none, 1 edge-rising, 4 level-high, 8 level-low)")

    names = INTERRUPT_NAMES.search(own)
    if names:
        declared = re.findall(r'"([^"]*)"', names.group(1))
        if len(declared) != len(groups):
            fail(f"{path}:{line}: {name} names {len(declared)} interrupt(s) "
                 f"({', '.join(declared)}) but takes {len(groups)} specifier(s)")

    want = None
    if name in MEASURED:
        want = MEASURED[name]
    elif name in MEASURED_BY_NAME:
        want = MEASURED_BY_NAME[name]
    if want is not None:
        want_parent, want_numbers = want
        if parent != want_parent:
            fail(f"{name}: interrupt parent is {parent}, the device's FDT reports {want_parent}")
        elif tuple(numbers) != want_numbers:
            fail(f"{name}: takes {', '.join(str(n) for n in numbers) or 'no numbers'}, the "
                 f"device's FDT reports {', '.join(str(n) for n in want_numbers)}")
        return (name, numbers)
    if name in MEASURED_SHAPE:
        want_parent, want_count, want_first = MEASURED_SHAPE[name]
        if parent != want_parent:
            fail(f"{name}: interrupt parent is {parent}, the device's FDT reports {want_parent}")
        elif len(groups) != want_count:
            fail(f"{name}: takes {len(groups)} interrupt(s), the device's FDT reports {want_count}")
        elif numbers and numbers[0] != want_first:
            fail(f"{name}: first interrupt is {numbers[0]}, the device's FDT reports {want_first}")
        return (name, numbers)
    return ("", numbers)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--soc", default=str(ROOT.parent / "UniXNU-sdm845-common"))
    parser.add_argument("--dts", default=str(ROOT / "dts" / "enchilada.dts"))
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args(argv)

    paths = [pathlib.Path(args.dts), pathlib.Path(args.soc) / "dts" / "sdm845.dtsi"]
    controllers = {}
    consumers = 0
    measured = 0
    seen_nodes = set()
    for path in paths:
        if not path.is_file():
            fail(f"{path} does not exist")
            continue
        text = strip_comments(path.read_text(encoding="utf-8"))
        labels = labelled_nodes(text)
        for label in CONTROLLERS:
            if label in labels:
                start, end = labels[label]
                check_controller(label, text[start:end])
                controllers[label] = controllers.get(label, 0) + 1
        for match in INTERRUPTS.finditer(text):
            start, end = enclosing_body(text, match.start())
            if start is None:
                fail(f"{path}:{line_of(text, match.start())}: an `interrupts` property outside "
                     f"any node")
                continue
            own = node_own_body(text, start, end)
            if not INTERRUPTS.search(own):
                continue  # a descendant's property, seen again from the ancestor's body
            name = node_name(text, start)
            seen_nodes.add(name)
            result = check_consumer(text, path.name, name, start, end)
            if result:
                consumers += 1
                if result[0]:
                    measured += 1

    for label in CONTROLLERS:
        if not controllers.get(label):
            fail(f"nothing declares {label}")
    for name in list(MEASURED) + list(MEASURED_SHAPE) + list(MEASURED_BY_NAME):
        if name not in seen_nodes:
            fail(f"nothing declares {name}, so the measured line cannot be held to it")

    for message in failures:
        print(f"FAIL {message}")
    if failures:
        return 1
    if not args.quiet:
        widths = ", ".join(f"{label} {width}" for label, width in sorted(CONTROLLERS.items()))
        print(f"ok: {consumers} interrupt consumers pass whole specifiers to their controllers "
              f"({widths} cells), {sum(controllers.values())} controllers declare the count, "
              f"and {measured} measured line(s) match the device's own FDT "
              f"(gmu 304/305, gpu 300, mdss 83, ufshc 265, disp_rsc 129, rsc 5 = hwirq 37, "
              f"adreno_smmu 10 lines, dsi0 -> mdss 4, touch 125 -> tlmm)")
    return 0


if __name__ == "__main__":
    sys.exit(main())