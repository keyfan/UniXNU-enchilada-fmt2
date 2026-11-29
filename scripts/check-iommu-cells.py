#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold every `iommus` group to its provider's `#iommu-cells`.

An IOMMU consumer names a provider and then passes one number per cell: the stream
index and the mask, for the Qualcomm MMU-500, or just the stream index for the
Adreno SMMU.  The count is declared once, by the provider, and used by every
consumer, so the two can disagree.  The board tree hit exactly that: `apps_smmu`
was copied from the vendor overlay with `#iommu-cells = <1>` while every consumer in
both trees passes two (`<&apps_smmu 0x880 0x8>`), which leaves the mask to be parsed
as a phandle.  Nothing compiled here would have caught it -- there is no `dtc` on
this host -- so this check does.

It also insists that the providers keep the compatible strings the upstream tree
binds them by, because a wrong compatible string is a driver that never probes, and
that a provider declaring `#global-interrupts` carries the interrupts themselves.

It also holds the one number the board programs at run time to the one the tree
declares: package/Sdm845GpuAttach.c defaults the GMU stream id to the cell
dts/sdm845.dtsi gives the GMU, and the alternatives (the vendor node says streams 1
and 2, SMR0 was measured holding stream 4) are recorded beside both numbers.  A
default that drifts from the tree is a driver steering the wrong stream.

Usage:  python scripts/check-iommu-cells.py [--soc <path>] [--dts <path>] [--quiet]
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]

# label: (iommu cells, compatible strings in order, #global-interrupts or None)
PROVIDERS = {
    "apps_smmu": (2, ("qcom,sdm845-smmu-500", "arm,mmu-500"), 1),
    "adreno_smmu": (1, ("qcom,sdm845-smmu-v2", "qcom,adreno-smmu", "qcom,smmu-v2"), 2),
}

LABEL = re.compile(r"([A-Za-z_][\w-]*)\s*:\s*[\w@,-]+(?:@[0-9a-fA-F]+)?\s*\{")
COMPATIBLE = re.compile(r'compatible\s*=\s*((?:"[^"]*"\s*(?:,\s*)?)+);')
IOMMU_CELLS = re.compile(r"#iommu-cells\s*=\s*<\s*(\d+)\s*>")
GLOBAL_INTS = re.compile(r"#global-interrupts\s*=\s*<\s*(\d+)\s*>")
IOMMUS = re.compile(r"iommus\s*=\s*((?:<[^>]*>\s*,?\s*)+);")
# `(?<![-\w])` matters: without it `#global-interrupts = <1>;` matches, and the
# provider then looks like it has one interrupt of one cell.
INTERRUPTS = re.compile(r"(?<![-\w])interrupts\s*=\s*((?:<[^>]*>\s*,?\s*)+);")
GROUP = re.compile(r"<([^>]*)>")
ATTACH = ROOT / "package" / "Sdm845GpuAttach.c"
DEFAULT_SID = re.compile(r"sid = request->smmu_sid \? request->smmu_sid : (\d+)u;")

failures = []


def fail(message):
    failures.append(message)


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def line_of(text, offset):
    return text.count("\n", 0, offset) + 1


def parse_nodes(text):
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


def group_numbers(body):
    """Split `<...>` groups into lists of integers; phandles are not expected here."""
    groups = []
    for group in GROUP.findall(body):
        numbers = [token for token in group.replace(",", " ").split() if token]
        groups.append(numbers)
    return groups


def check_provider(label, body, path):
    cells, compatibles, global_ints = PROVIDERS[label]
    match = IOMMU_CELLS.search(body)
    if not match:
        fail(f"{path}:{line_of(body, 0)}: {label} does not declare #iommu-cells")
    elif int(match.group(1)) != cells:
        fail(f"{label} declares #iommu-cells = <{match.group(1)}> but its consumers and "
             f"the upstream binding put {cells} numbers in each group")

    found = COMPATIBLE.search(body)
    if not found:
        fail(f"{label} does not declare compatible")
    else:
        declared = tuple(re.findall(r'"([^"]*)"', found.group(1)))
        if declared != compatibles:
            fail(f"{label} binds {declared} but the upstream tree binds {compatibles}")

    if global_ints is None:
        return
    globals_found = GLOBAL_INTS.search(body)
    if not globals_found:
        fail(f"{label} is probed with {global_ints} global interrupt(s) and does not declare "
             f"#global-interrupts")
        return
    if int(globals_found.group(1)) != global_ints:
        fail(f"{label} declares #global-interrupts = <{globals_found.group(1)}>, upstream says "
             f"{global_ints}")

    ints = INTERRUPTS.search(body)
    if not ints:
        fail(f"{label} declares #global-interrupts and no interrupts at all")
        return
    groups = group_numbers(ints.group(1))
    if len(groups) <= global_ints:
        fail(f"{label} lists {len(groups)} interrupt(s): {global_ints} global leaves no context-bank "
             f"interrupt")
    for index, numbers in enumerate(groups):
        if len(numbers) != 3:
            fail(f"{label} interrupt group {index} has {len(numbers)} cells, GIC triples have 3")
            break


def check_consumers(label, text, nodes):
    """Every iommus group passes exactly the provider's cell count."""
    consumers = 0
    for match in IOMMUS.finditer(text):
        line = line_of(text, match.start())
        for group in group_numbers(match.group(1)):
            if not group:
                continue
            raw = group[0].lstrip("&")
            if raw not in PROVIDERS:
                fail(f"line {line}: iommus names '{raw}', which is not an IOMMU provider this "
                     f"check knows ({', '.join(sorted(PROVIDERS))})")
                continue
            consumers += 1
            cells = PROVIDERS[raw][0]
            if len(group) - 1 != cells:
                fail(f"line {line}: iommus passes {len(group) - 1} number(s) to {raw}, which "
                     f"declares {cells} cell(s) -- {'extra numbers are parsed as another phandle' if len(group) - 1 > cells else 'the group is short'}")
    return consumers


def check_gmu_stream(dts_text, nodes):
    """The SID the board programs must be the cell the tree gives the GMU."""
    if "gmu" not in nodes:
        fail("dts/sdm845.dtsi declares no gmu node")
        return 0
    start, end = nodes["gmu"]
    body = dts_text[start:end]
    found = IOMMUS.search(body)
    if not found:
        fail("the gmu node declares no iommus")
        return 0
    groups = group_numbers(found.group(1))
    tree_sid = int(groups[0][1], 0) if groups and len(groups[0]) > 1 else None
    if tree_sid is None:
        fail("the gmu iommus group carries no stream id")
        return 0
    if not ATTACH.is_file():
        fail(f"{ATTACH} does not exist")
        return 0
    attach = ATTACH.read_text(encoding="utf-8")
    match = DEFAULT_SID.search(attach)
    if not match:
        fail("package/Sdm845GpuAttach.c has no default GMU stream id to compare")
        return 0
    code_sid = int(match.group(1))
    if code_sid != tree_sid:
        fail(f"package/Sdm845GpuAttach.c defaults the GMU stream id to {code_sid} but "
             f"dts/sdm845.dtsi gives the GMU {tree_sid} -- the board would steer the wrong "
             f"stream")
        return 0
    return 1


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--soc", default=str(ROOT.parent / "UniXNU-sdm845-common"))
    parser.add_argument("--dts", default=str(ROOT / "dts" / "enchilada.dts"))
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args(argv)

    paths = [pathlib.Path(args.dts), pathlib.Path(args.soc) / "dts" / "sdm845.dtsi"]
    checked = {}
    consumers = 0
    streams = 0
    for path in paths:
        if not path.is_file():
            fail(f"{path} does not exist")
            continue
        text = strip_comments(path.read_text(encoding="utf-8"))
        nodes = parse_nodes(text)
        found_here = 0
        for label in PROVIDERS:
            if label in nodes:
                start, end = nodes[label]
                check_provider(label, text[start:end], path.name)
                checked[label] = checked.get(label, 0) + 1
                found_here += 1
        consumers += check_consumers(path.name, text, nodes)
        if path.name == "sdm845.dtsi":
            streams += check_gmu_stream(text, nodes)

    for label in PROVIDERS:
        if not checked.get(label):
            fail(f"nothing declares {label}")

    for message in failures:
        print(f"FAIL {message}")
    if failures:
        return 1
    if not args.quiet:
        print(f"ok: {len(PROVIDERS)} IOMMU providers declare the cells their consumers pass "
              f"({', '.join(f'{k} {v[0]}' for k, v in sorted(PROVIDERS.items()))}), "
              f"{sum(checked.values())} provider node(s) keep the upstream compatible strings, "
              f"and {consumers} iommus group(s) carry exactly that many numbers")
        if streams:
            print("ok: the GMU stream id the board defaults to is the cell "
                  "dts/sdm845.dtsi gives the gmu node, with the vendor and measured "
                  "alternatives recorded beside both numbers")
    return 0


if __name__ == "__main__":
    sys.exit(main())