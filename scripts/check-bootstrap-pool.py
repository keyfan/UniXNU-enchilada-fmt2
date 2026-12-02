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

Two models decide whether a window fits, and both have to pass.

The assembly model.  Two roots (one for the identity mapping and one for the
kernel's virtual base) plus one L2 table per gigabyte each mapping straddles.
At 4 KiB with 2 MiB blocks a table covers exactly 1 GiB, so:

    required = 2 + ceil_table(0x80000000, window) + ceil_table(0xfffffff007004000, window)

The physical base is 2 GiB-aligned, but the kernel's virtual base is not: it
sits 0x07004000 into a gigabyte, so the virtual mapping needs one more table
than the physical one and the last gigabyte is only partly used.  For this
board the window is 2 GiB and the mapping needs 7 of the 16 pages the patch
reserves.  An 8 GiB window -- the largest `owned_memory_size` may be -- would
need 19, which is why this check is pinned to the window rather than to the DRAM
size.

The kernel's own model.  `arm_vm_init.c:1924-1934` (inside `#if DEVELOPMENT ||
DEBUG`) re-derives the same page count from the *worst possible slide* and
panics when it exceeds the pool:

    bytes_mapped = dynamic_memory_begin - gVirtBase
                 = (topOfKernelData - physBase) + physmap_slide + mem_size
                   + PTOV_TABLE_SIZE * ARM_TT_TWIG_SIZE
    l1_entries   = 1 + ceil(bytes_mapped / ARM_TT_L1_SIZE)
    pages_used   = 2 * (l1_entries + 1)   <=  BOOTSTRAP_TABLE_SIZE

`physmap_slide` is `early_random() & ARM64_PHYSMAP_SLIDE_MASK` -- up to a full
gigabyte (`arm_vm_init.c:1817`), and `PTOV_TABLE_SIZE * ARM_TT_TWIG_SIZE` is
8 * 2 MiB (`arm_vm_init.c:369`, `proc_reg.h:1392`).  This port builds with
`KERNEL_CONFIGS=DEVELOPMENT`, so the check compiles and the panic is reachable:
a 6 GiB window passes the assembly model and panics here.  `topOfKernelData -
physBase` is the loaded kernel's own span; the model below allows 64 MiB, four
times the image, so the bound can only move by pages already counted.

Exit 0 when both models fit the window with the numbers printed; exit 1 with
the shortfall named.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / "board.toml"
FRAMEWORK = Path(__file__).resolve().parents[2] / "UniXNU-fmt2"
PATCH = FRAMEWORK / "patches/xnu/native-4k-bootstrap-capacity.patch"
BUILD = FRAMEWORK / "scripts/build-xnu-4k-baseline.sh"

GIB = 1 << 30
TABLE_SPAN = 1 << 30          # one L2 table maps 512 x 2 MiB = 1 GiB
PHYS_BASE = 0x80000000        # what the ADT generator writes as dram-base
KERNEL_BASE = 0xFFFFFFF007004000  # __TEXT of the kernel this port links
ROOTS = 2                     # identity mapping and the kernel's virtual base
# DarwinBoot.c:20 WINDOW_SIZE = SIZE_256MB and :559 applies it when /chosen has
# no darwinboot-memory-size, which is what an absent owned_memory_size means.
DEFAULT_WINDOW = 0x10000000
WINDOW_STEP = 0x200000        # DarwinWindowSizeValid's 2 MiB alignment
WINDOW_CEILING = 0x200000000  # DarwinWindowSizeValid's 8 GiB ceiling

L1_SPAN = 1 << 30             # ARM_4K_TT_L1_SIZE: the area one L1 entry covers
PTOV_ENTRIES = 8              # PTOV_TABLE_SIZE
TWIG = 1 << 21                # ARM_TT_TWIG_SIZE = ARM_4K_TT_L2_SIZE = 2 MiB
SLIDE_RANGE = 1 << 30         # ARM64_PHYSMAP_SLIDE_RANGE
KERNEL_SPAN = 64 << 20        # a generous bound on topOfKernelData - physBase

BUILD_DEVELOPMENT = "KERNEL_CONFIGS=DEVELOPMENT"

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


def debug_pages(size):
    """Pages arm_vm_init.c:1930 demands for a window of `size` bytes, worst-case slide."""
    mapped = KERNEL_SPAN + SLIDE_RANGE + size + PTOV_ENTRIES * TWIG
    entries = 1 + (mapped + L1_SPAN - 1) // L1_SPAN
    return 2 * (entries + 1)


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
    """The largest window whose assembly mapping still fits in `pages` pool pages."""
    best = 0
    size = DEFAULT_WINDOW
    while size <= WINDOW_CEILING:
        if required(size) > pages:
            break
        best = size
        size += WINDOW_STEP
    return best


def debug_capacity(pages):
    """The largest window the kernel's own sanity check still accepts."""
    best = 0
    size = DEFAULT_WINDOW
    while size <= WINDOW_CEILING:
        if debug_pages(size) > pages:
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


def check_build(path, problems):
    """The kernel's own model only matters while the build compiles it."""
    text = path.read_text(encoding="utf-8")
    if BUILD_DEVELOPMENT not in text:
        problems.append(
            f"{path}: the kernel is no longer built with KERNEL_CONFIGS=DEVELOPMENT, so arm_vm_init's "
            "sanity check stops compiling; either put the config back or drop the debug model from this "
            "check deliberately, with the record saying why"
        )


def main():
    problems = []
    dram = dram_size(BOARD)
    window, declared = window_size(BOARD)
    pages = pool_pages(PATCH)
    check_patch(PATCH, problems)
    check_build(BUILD, problems)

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

    debug_needed = debug_pages(window)
    if debug_needed > pages:
        problems.append(
            "the pool has %d pages but arm_vm_init.c:1930 demands %d for the window 0x%x once the "
            "physmap slides a gigabyte (2 * (1 + ceil((64 MiB + 1 GiB + 0x%x + 16 MiB) / 1 GiB) + 1)); "
            "a DEVELOPMENT kernel panics there with 'BOOTSTRAP_TABLE_SIZE too small for memory config'"
            % (pages, debug_needed, window, window)
        )

    if problems:
        for problem in problems:
            print(f"FAIL {problem}")
        return 1

    covered = min(capacity(pages), debug_capacity(pages))
    source = "the board's owned_memory_size" if declared else "DarwinBoot's 256 MiB default, since the board names no owned_memory_size"
    print(
        "ok: the kernel is handed 0x%x (%s), the mapping needs %d of the patch's %d pages "
        "(2 roots, %d physical tables, %d virtual tables from 0x%x) with %d to spare, the DEVELOPMENT "
        "sanity check in arm_vm_init.c:1930 demands %d even with a full 1 GiB physmap slide, and the "
        "pool covers any window up to 0x%x while the memory node declares 0x%x"
        % (window, source, needed, pages, physical, virtual, KERNEL_BASE, pages - needed,
           debug_needed, covered, dram)
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
