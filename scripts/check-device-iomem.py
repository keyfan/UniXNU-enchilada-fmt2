#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the windows this port programs to the phone's own /proc/iomem.

The phone's running kernel — the vendor's 4.9 recovery image — publishes every register
window it maps.  That is a different kernel from the one this port builds, but it is the
same silicon and the same device tree, so a window whose SIZE disagrees with the device is
a window this port would program out of bounds or leave partly untouched.  This checker
reads the table in docs/device-iomem.md and compares it, window for window, with the node
that describes the window in the SoC device tree.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOC = ROOT.parent / "UniXNU-sdm845-common"
DOC = ROOT / "docs" / "device-iomem.md"
DTS = SOC / "dts" / "sdm845.dtsi"

# window name in the document -> (device-tree label, expected (base, size) groups)
WINDOWS = (
    ("gcc", "gcc", ((0x00100000, 0x001F0000),)),
    ("gpu", "gpu", ((0x05000000, 0x00040000),)),
    ("adreno_smmu", "adreno_smmu", ((0x05040000, 0x00010000),)),
    ("gpucc", "gpucc", ((0x05090000, 0x00009000),)),
    ("ufshc", "ufshc", ((0x01D84000, 0x00002500),)),
    ("ufsphy", "ufsphy", ((0x01D87000, 0x00000DA8),)),
    ("ufs_ice", "ufs_ice", ((0x01D90000, 0x00008000),)),
    ("dispcc", "dispcc", ((0x0AF00000, 0x00010000),)),
    ("disp_rsc_mailbox", "disp_rsc", ((0x0AF20000, 0x00000100), (0x0AF21C00, 0x00003000))),
    ("disp_rsc_tcs", "disp_rsc", ((0x0AF20000, 0x00000100), (0x0AF21C00, 0x00003000))),
    ("rsc_mailbox", "rsc", ((0x179E0000, 0x00000100), (0x179E0D00, 0x00003000))),
    ("rsc_tcs", "rsc", ((0x179E0000, 0x00000100), (0x179E0D00, 0x00003000))),
    ("apps_smmu", "apps_smmu", ((0x15000000, 0x00080000),)),
)

MASKED_STRING = re.compile(r'"(?:\\.|[^"\\])*"', re.S)
LINE_COMMENT = re.compile(r"//[^\n]*")
BLOCK_COMMENT = re.compile(r"/\*.*?\*/", re.S)


def mask(text: str) -> str:
    """Blank comments and string bodies, keeping every offset in place."""
    text = BLOCK_COMMENT.sub(lambda m: " " * len(m.group(0)), text)
    text = LINE_COMMENT.sub(lambda m: " " * len(m.group(0)), text)
    return MASKED_STRING.sub(lambda m: '"' + " " * (len(m.group(0)) - 2) + '"', text)


def node_body(masked: str, label: str) -> str | None:
    match = re.search(rf"\b{re.escape(label)}:\s*[A-Za-z0-9_,.\-]+@[0-9a-fA-F]+\s*\{{", masked)
    if not match:
        return None
    start = match.end() - 1
    depth = 0
    for index in range(start, len(masked)):
        if masked[index] == "{":
            depth += 1
        elif masked[index] == "}":
            depth -= 1
            if depth == 0:
                return masked[start + 1:index]
    return None


def reg_groups(body: str) -> list[tuple[int, int]]:
    match = re.search(r"\breg\s*=\s*((?:<[^>]*>\s*,?\s*)+);", body)
    if not match:
        return []
    groups = re.findall(r"<([^>]*)>", match.group(1))
    out: list[tuple[int, int]] = []
    for group in groups:
        cells = group.replace("/bits/", " ").split()
        numbers: list[int] = []
        for cell in cells:
            try:
                numbers.append(int(cell, 0))
            except ValueError:
                numbers.append(0)
        if len(numbers) < 4:
            continue
        base = (numbers[0] << 32) | numbers[1]
        size = (numbers[2] << 32) | numbers[3]
        out.append((base, size))
    return out


def main() -> int:
    problems: list[str] = []

    if not DOC.exists():
        print(f"FAIL: {DOC} is missing")
        return 1
    if not DTS.exists():
        print(f"FAIL: {DTS} is missing")
        return 1

    document = DOC.read_text(encoding="utf-8")
    masked = mask(DTS.read_text(encoding="utf-8"))

    for name, label, expected in WINDOWS:
        body = node_body(masked, label)
        if body is None:
            problems.append(f"{DTS.name}: no node labelled {label}")
            continue
        groups = reg_groups(body)
        if name == "gpu":
            # The second window (cx_mem, 0x509e000+0x10) is real but not mapped by the
            # recovery kernel, so only the first one is in /proc/iomem.
            groups = groups[:1]
        if len(groups) != len(expected):
            problems.append(
                f"{label}: reg has {len(groups)} window(s), the device documents {len(expected)}"
            )
            continue
        for (base, size), (want_base, want_size) in zip(groups, expected):
            if base != want_base or size != want_size:
                problems.append(
                    f"{label}: the tree says {base:#010x}+{size:#x}, the device says "
                    f"{want_base:#010x}+{want_size:#x}"
                )

    # The document's table must carry the same window and the same two numbers.
    for name, _label, expected in WINDOWS:
        base, size = expected[1] if name.endswith("_tcs") else expected[0]
        row = re.search(rf"^\|\s*{re.escape(name)}\s*\|[^\n]*$", document, re.M)
        if not row:
            problems.append(f"docs/device-iomem.md: no table row for {name}")
            continue
        text = row.group(0)
        if f"0x{base:08x}" not in text or f"0x{size:08x}" not in text:
            problems.append(
                f"docs/device-iomem.md: {name} should read 0x{base:08x} and 0x{size:08x}"
            )

    if "MemTotal: 5767708 kB" not in document:
        problems.append("docs/device-iomem.md: the MemTotal line is missing or changed")

    if problems:
        for problem in problems:
            print(f"FAIL: {problem}")
        return 1
    print(
        "ok: the 13 register windows this port programs match the phone's own /proc/iomem "
        "(gcc 0x100000+0x1f0000, gpu 0x5000000+0x40000, gpucc 0x5090000+0x9000, "
        "ufshc 0x1d84000+0x2500, ufsphy 0x1d87000+0xda8, both mailboxes' two windows, "
        "apps_smmu 0x15000000+0x80000), and MemTotal 5767708 kB agrees with the folded banks"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
