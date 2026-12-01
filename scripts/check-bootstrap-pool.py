#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check that the 4 KiB bootstrap page-table pool covers this board's DRAM.

`native-4k-bootstrap-capacity.patch` gives the native 4 KiB build a pool of
BOOTSTRAP_TABLE_SIZE bytes and teaches `start.s` to stop at its end instead of
walking into adjacent kernel globals.  Stopping is safe but silent: the MMU is
still off, nothing can print, and the CPU spins in `Lbootstrap_tables_exhausted`
until the watchdog resets the phone.  From the outside that is indistinguishable
from a kernel that never started.

So the pool's size is a hardware fact, not a constant: two roots (one for the
identity mapping and one for the kernel's virtual base) plus one L2 table per
gigabyte each mapping straddles.  At 4 KiB with 2 MiB blocks a table covers
exactly 1 GiB, so:

    required = 2 + ceil_table(0x80000000, dram) + ceil_table(0xfffffff007004000, dram)

The physical base is 2 GiB-aligned, but the kernel's virtual base is not: it
sits 0x07004000 into a gigabyte, so the virtual mapping needs one more table
than the physical one and the last gigabyte is only partly used.  For this
board (5.96 GiB) that is 2 + 6 + 7 = 15 of the 16 pages the patch reserves --
one spare.  The old, 133 MiB too generous dram_size would have asked for 19 and
never reached the MMU at all, which is why this check is pinned to the board
file rather than to a comment.

Exit 0 when the pool covers the mapping with the numbers printed; exit 1 with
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


def dram_size(path):
    text = path.read_text(encoding="utf-8")
    match = re.search(r'^\s*dram_size\s*=\s*"0x([0-9a-fA-F]+)"', text, re.M)
    if not match:
        raise SystemExit(f"{path}: no payload.dram_size")
    return int(match.group(1), 16)


def pool_pages(path):
    text = path.read_text(encoding="utf-8")
    match = POOL_DEFINE.search(text)
    if not match:
        raise SystemExit(f"{path}: no added BOOTSTRAP_TABLE_SIZE define")
    return int(match.group(1))


def check_patch(path, problems):
    text = path.read_text(encoding="utf-8")
    if "cmp $4, $6" not in text or "b.hs Lbootstrap_tables_exhausted" not in text:
        problems.append(f"{path}: the cursor check is gone, so overflowing the pool corrupts memory instead of stopping")
    if "BOOTSTRAP_TABLE_BYTES >> 12" not in text:
        problems.append(f"{path}: the end-of-pool arithmetic no longer derives from BOOTSTRAP_TABLE_BYTES")


def main():
    problems = []
    size = dram_size(BOARD)
    pages = pool_pages(PATCH)
    check_patch(PATCH, problems)

    physical = tables(PHYS_BASE, size)
    virtual = tables(KERNEL_BASE, size)
    required = ROOTS + physical + virtual

    if required > pages:
        problems.append(
            "the pool has %d pages but the mapping needs %d: 2 roots + %d physical + %d virtual; "
            "the CPU would spin in Lbootstrap_tables_exhausted with the MMU off"
            % (pages, required, physical, virtual)
        )

    if problems:
        for problem in problems:
            print(f"FAIL {problem}")
        return 1

    print(
        "ok: the 4 KiB bootstrap pool's %d pages cover the %d the mapping of 0x80000000+0x%x needs "
        "(2 roots, %d physical tables, %d virtual tables from 0x%x) with %d to spare"
        % (pages, required, size, physical, virtual, KERNEL_BASE, pages - required)
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
