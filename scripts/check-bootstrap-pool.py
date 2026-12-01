#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check that the 4 KiB bootstrap page-table pool covers the window XNU is handed.

`native-4k-bootstrap-capacity.patch` gives the native 4 KiB build a pool of
BOOTSTRAP_TABLE_SIZE bytes and teaches `start.s` to stop at its end instead of
walking into adjacent kernel globals.  Stopping is safe but silent: the MMU is
still off, nothing can print, and the CPU spins in `Lbootstrap_tables_exhausted`
until the watchdog resets the phone.  From the outside that is indistinguishable
from a kernel that never started.

What the pool has to cover is the *window*, not the DRAM: `payload.adt.
owned_memory_size` is written into /chosen as `darwinboot-memory-size`
(`scripts/unixnu/devicetree.py`), DarwinBoot reads that property into
`WindowSize` and stores `Args->MemorySize = WindowSize`, `start.s` loads the
same word as `BA_MEM_SIZE` and sizes both bootstrap mappings with it, and
`arm_vm_init()` takes `mem_size` from `args->memSize`.  `payload.dram_size`
describes the /memory node instead; it is only an upper bound, because a window
larger than the DRAM cannot be allocated.

Two roots (one for the identity mapping and one for the kernel's virtual base)
plus one L2 table per gigabyte each mapping straddles.  At 4 KiB with 2 MiB
blocks a table covers exactly 1 GiB, so:

    required = 2 + ceil_table(0x80000000, window) + ceil_table(0xfffffff007004000, window)

The physical base is 2 GiB-aligned, but the kernel's virtual base is not: it
sits 0x07004000 into a gigabyte, so the virtual mapping needs one more table
than the physical one and the last gigabyte is only partly used.  For this
board the window is 2 GiB and the mapping needs 7 of the 16 pages the patch
reserves.  The 5.96 GiB the memory node declares would need 15, and an 8 GiB
window -- the largest `owned_memory_size` may be -- would need 19, which is why
this check is pinned to the window rather than to the DRAM size.

Exit 0 when the pool covers the window with the numbers printed; exit 1 with
the shortfall named.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / "board.toml"
FRAMEWORK = Path(__file__).resolve().parents[2] / "UniXNU-fmt2"
PATCH = FRAMEWORK / "patches/xnu/native-4k-bootstrap-capacity.patch"

GIB = 1 << 30
TABLE_SPAN = 1 << 30          # one L2 table maps 512 x 2 MiB = 1 GiB
PHYS_BASE = 0x80000000        # what the ADT generator writes as dram-base
KERNEL_BASE = 0xFFFFFFF007004000  # __TEXT of the kernel this port links
ROOTS = 2                     # identity mapping and the kernel's virtual base
# DarwinBoot.c:20 WINDOW_SIZE = SIZE_256MB and :559 applies it when /chosen has
# no darwinboot-memory-size, which is what an absent owned_memory_size means.
DEFAULT_WINDOW = 0x10000000
WINDOW_STEP = 0x200000        # DarwinWindowSizeValid's 2 MiB alignment

POOL_DEFINE = re.compile(
    r"^\+#define\s+BOOTSTRAP_TABLE_SIZE\s+\(ARM_PGBYTES\s*\*\s*(\d+)\)\s*$",
    re.M,
)


def tables(base, size):
    """L2 tables the [base, base+size) mapping spans."""
    if size <= 0:
        return 0
    first = base // TABLE_SPAN
    last = (base + size - 1) // TABLE_SPAN
    return last - first + 1


def required(size):
    """Pages the two bootstrap mappings of a window of `size` bytes need."""
    return ROOTS + tables(PHYS_BASE, size) + tables(KERNEL_BASE, size)


def dram_size(path):
    text = path.read_text(encoding="utf-8")
    match = re.search(r'^\s*dram_size\s*=\s*"0x([0-9a-fA-F]+)"', text, re.M)
    if not match:
        raise SystemExit(f"{path}: no payload.dram_size")
    return int(match.group(1), 16)


def window_size(path):
    """The bytes DarwinBoot hands the kernel, and whether the board says so."""
    text = path.read_text(encoding="utf-8")
    match = re.search(r'^\s*owned_memory_size\s*=\s*"0x([0-9a-fA-F]+)"', text, re.M)
    if not match:
        return DEFAULT_WINDOW, False
    return int(match.group(1), 16), True


def pool_pages(path):
    text = path.read_text(encoding="utf-8")
    match = POOL_DEFINE.search(text)
    if not match:
        raise SystemExit(f"{path}: no added BOOTSTRAP_TABLE_SIZE define")
    return int(match.group(1))


def capacity(pages):
    """The largest window whose mapping still fits in `pages` pool pages."""
    best = 0
    size = DEFAULT_WINDOW
    while size <= 0x200000000:
        if required(size) > pages:
            break
        best = size
        size += WINDOW_STEP
    return best


def check_patch(path, problems):
    text = path.read_text(encoding="utf-8")
    if "cmp $4, $6" not in text or "b.hs Lbootstrap_tables_exhausted" not in text:
        problems.append(f"{path}: the cursor check is gone, so overflowing the pool corrupts memory instead of stopping")
    if "BOOTSTRAP_TABLE_BYTES >> 12" not in text:
        problems.append(f"{path}: the end-of-pool arithmetic no longer derives from BOOTSTRAP_TABLE_BYTES")


def main():
    problems = []
    dram = dram_size(BOARD)
    window, declared = window_size(BOARD)
    pages = pool_pages(PATCH)
    check_patch(PATCH, problems)

    if window > dram:
        problems.append(
            "the DarwinBoot window is 0x%x but the memory node only declares 0x%x; "
            "DarwinBoot cannot allocate a window larger than the DRAM" % (window, dram)
        )

    physical = tables(PHYS_BASE, window)
    virtual = tables(KERNEL_BASE, window)
    needed = required(window)
    if needed > pages:
        problems.append(
            "the pool has %d pages but the window 0x%x needs %d: 2 roots + %d physical + %d virtual; "
            "the CPU would spin in Lbootstrap_tables_exhausted with the MMU off"
            % (pages, window, needed, physical, virtual)
        )

    if problems:
        for problem in problems:
            print(f"FAIL {problem}")
        return 1

    covered = capacity(pages)
    source = "the board's owned_memory_size" if declared else "DarwinBoot's 256 MiB default, since the board names no owned_memory_size"
    print(
        "ok: the kernel is handed 0x%x (%s), the mapping needs %d of the patch's %d pages "
        "(2 roots, %d physical tables, %d virtual tables from 0x%x) with %d to spare, "
        "and the pool covers any window up to 0x%x while the memory node declares 0x%x"
        % (window, source, needed, pages, physical, virtual, KERNEL_BASE, pages - needed, covered, dram)
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
