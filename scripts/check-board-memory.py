#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check the board memory map in dts/enchilada.dts.

The board file declares one DRAM node and the reserved-memory carve-outs that
the payload allocator must never hand out.  dtc is not available on every host
that edits this repository, and a broken carve-out does not fail until the
kernel boots, so the three rules that matter are checked here directly:

  1. every reserved region lies inside the declared DRAM node,
  2. no two reserved regions overlap,
  3. every region is 4 KiB aligned and non-empty.

The GPU firmware window is additionally pinned to the address the format 1
port measured, because the GPU cold start reads the firmware from there.
"""
import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

MEMORY = re.compile(
    r"memory@[0-9a-fA-F]+\s*\{[^}]*?reg\s*=\s*<\s*"
    r"0x[0-9a-fA-F]+\s+0x[0-9a-fA-F]+\s+0x[0-9a-fA-F]+\s+0x[0-9a-fA-F]+"
    r"\s*>",
    re.S,
)
REGION = re.compile(
    r"([A-Za-z0-9_]+):\s*[A-Za-z0-9,_@.-]+\s*\{\s*"
    r"reg\s*=\s*<\s*0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+"
    r"0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s*>",
)
GPU_REGION = (0x8C415000, 0x2000)
ALIGNMENT = 0x1000


def strip_comments(text):
    """Remove C and C++ comments, keeping the surrounding layout."""
    out = []
    i = 0
    while i < len(text):
        if text.startswith("/*", i):
            end = text.find("*/", i + 2)
            if end < 0:
                raise SystemExit("unterminated /* comment")
            out.append("".join("\n" if c == "\n" else " " for c in text[i:end + 2]))
            i = end + 2
        elif text.startswith("//", i):
            end = text.find("\n", i)
            end = len(text) if end < 0 else end
            out.append(" " * (end - i))
            i = end
        else:
            out.append(text[i])
            i += 1
    return "".join(out)


def parse_memory(text):
    match = MEMORY.search(text)
    if match is None:
        raise SystemExit("no memory@ node with a two-cell reg found")
    body = re.search(r"reg\s*=\s*<([^>]*)>", match.group(0)).group(1)
    cells = [int(cell, 16) for cell in body.split()]
    base = (cells[0] << 32) | cells[1]
    size = (cells[2] << 32) | cells[3]
    return base, size


def parse_regions(text):
    regions = []
    for name, hi, lo, shi, slo in REGION.findall(text):
        regions.append((name, (int(hi, 16) << 32) | int(lo, 16),
                        (int(shi, 16) << 32) | int(slo, 16)))
    return regions


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--dts", default=str(ROOT / "dts" / "enchilada.dts"))
    args = parser.parse_args()

    path = pathlib.Path(args.dts)
    if not path.is_file():
        raise SystemExit(f"{path}: no such board device tree")
    text = strip_comments(path.read_text(encoding="utf-8"))

    memory_base, memory_size = parse_memory(text)
    regions = parse_regions(text)
    if not regions:
        raise SystemExit(f"{path}: no reserved-memory regions found")

    problems = []
    for name, base, size in regions:
        if size == 0:
            problems.append(f"{name}: empty region")
        if base % ALIGNMENT:
            problems.append(f"{name}: base {base:#x} is not 4 KiB aligned")
        if size % ALIGNMENT:
            problems.append(f"{name}: size {size:#x} is not 4 KiB aligned")
        if base < memory_base or base + size > memory_base + memory_size:
            problems.append(
                f"{name}: {base:#x}+{size:#x} falls outside DRAM "
                f"{memory_base:#x}+{memory_size:#x}")

    ordered = sorted(regions, key=lambda item: item[1])
    for (name, base, size), (next_name, next_base, _) in zip(ordered, ordered[1:]):
        if base + size > next_base:
            problems.append(
                f"{name} ({base:#x}+{size:#x}) overlaps {next_name} at {next_base:#x}")

    by_name = {name: (base, size) for name, base, size in regions}
    if "gpu_region" not in by_name:
        problems.append("gpu_region: the GMU firmware window is missing")
    elif by_name["gpu_region"] != GPU_REGION:
        base, size = by_name["gpu_region"]
        problems.append(
            f"gpu_region: {base:#x}+{size:#x}, the measured window is "
            f"{GPU_REGION[0]:#x}+{GPU_REGION[1]:#x}")

    if problems:
        for problem in problems:
            print(f"{path.name}: {problem}", file=sys.stderr)
        return 1

    total = sum(size for _, _, size in regions)
    print(f"ok: {len(regions)} reserved regions inside "
          f"{memory_base:#x}+{memory_size:#x} ({memory_size / 2**30:.2f} GiB), "
          f"{total / 2**20:.1f} MiB reserved, no overlap")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
