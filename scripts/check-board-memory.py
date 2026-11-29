#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check the board memory map in dts/enchilada.dts.

The board file declares one DRAM node and the reserved-memory carve-outs that
the payload allocator must never hand out.  dtc is not available on every host
that edits this repository, and a broken carve-out does not fail until the
kernel boots, so the rules that matter are checked here directly:

  1. the memory node is the fold of the two banks the live FDT declares,
  2. every reserved region lies inside that window,
  3. no two reserved regions overlap,
  4. every region is 4 KiB aligned and non-empty,
  5. the GPU firmware window is where the format 1 port measured it.

Rule 1 exists because ``scripts/unixnu/devicetree.py:302-307`` accepts exactly
one DRAM range and compares ``payload.dram_size`` against it: a fold that is a
few MiB too large passes that check, agrees with ``board.toml``, and still hands
the kernel memory the phone does not have.  The banks below are the ones
``/memory`` carries in the live FDT dump (``work/tmp/live-fdt/
enchilada-live.dtb``, ``reg = <0x0 0x80000000 0x0 0xc0000000 0x1 0x40000000 0x0
0xbd4a0000>``), and they are contiguous at 0x140000000, so the fold loses
nothing but the second base.
"""
import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

# (base, size) of each bank, in the order the live FDT lists them.
DRAM_BANKS = (
    (0x0000000080000000, 0x00000000C0000000),
    (0x0000000140000000, 0x00000000BD4A0000),
)

MEMORY = re.compile(r"memory@[0-9a-fA-F]+\s*\{[^}]*\}", re.S)
REGISTER_GROUPS = re.compile(r"<\s*([^>]*?)\s*>")
REGION = re.compile(
    r"([A-Za-z0-9_]+):\s*[A-Za-z0-9,_@.-]+\s*\{\s*"
    r"reg\s*=\s*<\s*0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+"
    r"0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s*>",
)
GPU_REGION = (0x8C415000, 0x2000)
ALIGNMENT = 0x1000

# The reserved-memory nodes the live FDT carries a reg for, name -> (base, size),
# in address order.  Six more nodes in that dump allocate their extent at boot
# (adsp, qseecom_ta, secure_sp, secure_display, mem_dump, linux,cma) and have no
# reg, so there is nothing to pin for them.  The board's four SLPI-chain nodes
# were off by a MiB until round 34: cdsp claimed 0x900000 (1 MiB more than the
# dump) and mba/slpi/pil_spss were shifted up to keep the map from overlapping
# itself, which left the real slpi's first MiB unprotected and reserved a MiB of
# pil_spss instead.
RESERVED = (
    ("hyp_region", 0x085700000, 0x600000),
    ("xbl_region", 0x085e00000, 0x100000),
    ("removed_region", 0x085fc0000, 0x4B40000),
    ("qseecom_region", 0x08ab00000, 0x01400000),
    ("camera_region", 0x08bf00000, 0x00500000),
    ("ips_fw_region", 0x08c400000, 0x00010000),
    ("ipa_gsi_region", 0x08c410000, 0x00005000),
    ("gpu_region", 0x08c415000, 0x00002000),
    ("adsp_region", 0x08c500000, 0x01a00000),
    ("wlan_fw_region", 0x08df00000, 0x00100000),
    ("modem_region", 0x08e000000, 0x07800000),
    ("video_region", 0x095800000, 0x00500000),
    ("cdsp_region", 0x095d00000, 0x00800000),
    ("mba_region", 0x096500000, 0x00200000),
    ("slpi_region", 0x096700000, 0x01400000),
    ("pil_spss_region", 0x097b00000, 0x00100000),
    ("cont_splash_region", 0x09d400000, 0x02400000),
    ("bootloader_log_mem", 0x09fff7000, 0x00100000),
    ("param_mem", 0x0ac200000, 0x00100000),
    ("ramoops", 0x0ac300000, 0x00400000),
    ("mtp_mem", 0x0ac700000, 0x00b00000),
)


def fold(banks):
    """The single (base, size) that covers ``banks`` without a gap."""
    base = banks[0][0]
    end = banks[-1][0] + banks[-1][1]
    return base, end - base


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
    """Every (base, size) the memory node's reg declares."""
    match = MEMORY.search(text)
    if match is None:
        raise SystemExit("no memory@ node found")
    node = match.group(0)
    if 'device_type = "memory"' not in node:
        raise SystemExit("the memory@ node does not declare device_type = \"memory\"")
    reg = re.search(r"reg\s*=\s*(.*?);", node, re.S)
    if reg is None:
        raise SystemExit("the memory@ node has no reg")
    ranges = []
    for group in REGISTER_GROUPS.findall(reg.group(1)):
        cells = [int(cell, 16) for cell in group.split()]
        if len(cells) != 4:
            raise SystemExit(f"the memory@ node holds a {len(cells)}-cell range, not 4")
        ranges.append(((cells[0] << 32) | cells[1], (cells[2] << 32) | cells[3]))
    if not ranges:
        raise SystemExit("the memory@ node holds no range")
    return ranges


def parse_regions(text):
    regions = []
    for name, hi, lo, shi, slo in REGION.findall(text):
        regions.append((name, (int(hi, 16) << 32) | int(lo, 16),
                        (int(shi, 16) << 32) | int(slo, 16)))
    return regions


def check_dram_size(path, folded_size):
    """board.toml's payload.dram_size must be the same fold.

    ``devicetree.py`` compares the two and refuses to build when they differ,
    but two files that carry the same wrong number pass that check, which is
    how 0x1fc8a0000 survived in both.
    """
    try:
        import tomllib
    except ModuleNotFoundError:  # Python < 3.11 on an old runner
        return [f"{path.name}: tomllib is missing, cannot compare payload.dram_size"]
    if not path.is_file():
        return [f"{path}: no such board manifest"]
    data = tomllib.loads(path.read_bytes().decode("utf-8"))
    declared = data.get("payload", {}).get("dram_size")
    if declared is None:
        return []
    value = int(str(declared), 0)
    if value != folded_size:
        return [f"{path.name}: payload.dram_size is {value:#x}, the memory node's fold is "
                f"{folded_size:#x}"]
    return []


def check_reserved_against_fdt(regions):
    """Every pinned region, with the dump's numbers, and nothing else."""
    problems = []
    found = {name: (base, size) for name, base, size in regions}
    pinned = {name: (base, size) for name, base, size in RESERVED}
    for name, base, size in RESERVED:
        if name not in found:
            problems.append(
                f"{name}: the live FDT reserves {base:#x}+{size:#x}, the board does not")
            continue
        got_base, got_size = found[name]
        if (got_base, got_size) != (base, size):
            problems.append(
                f"{name}: the board reserves {got_base:#x}+{got_size:#x}, the live FDT "
                f"{base:#x}+{size:#x}")
    for name in sorted(set(found) - set(pinned)):
        base, size = found[name]
        problems.append(f"{name}: {base:#x}+{size:#x} is not a region the live FDT declares")
    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--dts", default=str(ROOT / "dts" / "enchilada.dts"))
    args = parser.parse_args()

    path = pathlib.Path(args.dts)
    if not path.is_file():
        raise SystemExit(f"{path}: no such board device tree")
    text = strip_comments(path.read_text(encoding="utf-8"))

    problems = []
    for base, size in DRAM_BANKS:
        if base % ALIGNMENT or size % ALIGNMENT or not size:
            problems.append(f"the pinned bank {base:#x}+{size:#x} is not whole 4 KiB pages")
    for (base, size), (next_base, _) in zip(DRAM_BANKS, DRAM_BANKS[1:]):
        if base + size != next_base:
            problems.append(
                f"the pinned banks leave a gap: {base:#x}+{size:#x} ends at {base + size:#x}, "
                f"the next starts at {next_base:#x}")

    folded_base, folded_size = fold(DRAM_BANKS)
    problems.extend(check_dram_size(ROOT / "board.toml", folded_size))
    try:
        memory = parse_memory(text)
    except SystemExit as error:
        problems.append(str(error))
        memory = []

    if len(memory) != 1:
        if memory:
            problems.append(
                f"the memory node declares {len(memory)} ranges; devicetree.py:302 wants one, "
                f"so the two banks must be folded into {folded_base:#x}+{folded_size:#x}")
    else:
        base, size = memory[0]
        if (base, size) != (folded_base, folded_size):
            problems.append(
                f"the memory node is {base:#x}+{size:#x}, the live FDT's "
                f"{len(DRAM_BANKS)} banks fold to {folded_base:#x}+{folded_size:#x} "
                f"({folded_size / 2**30:.2f} GiB)")

    regions = parse_regions(text)
    if not regions:
        problems.append("no reserved-memory regions found")
    problems.extend(check_reserved_against_fdt(regions))

    for name, base, size in regions:
        if size == 0:
            problems.append(f"{name}: empty region")
        if base % ALIGNMENT:
            problems.append(f"{name}: base {base:#x} is not 4 KiB aligned")
        if size % ALIGNMENT:
            problems.append(f"{name}: size {size:#x} is not 4 KiB aligned")
        if base < folded_base or base + size > folded_base + folded_size:
            problems.append(
                f"{name}: {base:#x}+{size:#x} falls outside DRAM "
                f"{folded_base:#x}+{folded_size:#x}")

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
    banks = ", ".join(f"{base:#x}+{size:#x}" for base, size in DRAM_BANKS)
    print(f"ok: the memory node folds the live FDT's {len(DRAM_BANKS)} banks ({banks}) into "
          f"{folded_base:#x}+{folded_size:#x} ({folded_size / 2**30:.2f} GiB), "
          f"{len(regions)} reserved regions match the FDT with {total / 2**20:.1f} MiB reserved, "
          f"no overlap")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())