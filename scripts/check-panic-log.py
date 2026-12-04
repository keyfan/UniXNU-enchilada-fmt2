#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check that the panic log the kernel is built to use has somewhere to live.

CONFIG_XNU_DT_PANIC_REGION makes pe_init.c's check_for_panic_log() look for a
root node "pram" and a /chosen "embedded-panic-log-size" instead of the Apple
PLATFORM_PANIC_LOG_PADDR this board has no address for.  When either half is
missing the lookup returns before ml_io_map_wcomb() and gPanicBase stays NULL,
so a panic between PE_init_platform and bsd_init writes nowhere: no console, no
pstore, and a CrashDump with no text in it.  That failure is silent, which is
why it needs a check rather than a comment.

The range must also be a carve-out the payload allocator never hands out --
here the ramoops node the live FDT declares -- or the kernel would be writing
its panic text into memory XNU itself may be using.
"""
import re
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FRAMEWORK = ROOT.parent / "UniXNU-fmt2"
BOARD = ROOT / "board.toml"
DTS = ROOT / "dts" / "enchilada.dts"
DEFCONFIG = ROOT / "configs" / "enchilada_defconfig"
GENERATOR = FRAMEWORK / "scripts" / "unixnu" / "devicetree.py"
RELAY = ROOT / "uefi" / "EnchiladaPanicRelayDxe" / "EnchiladaPanicRelayDxe.c"

DRAM_BASE = 0x80000000
DRAM_SIZE = 0x17D4A0000
PAGE = 0x1000
MIN_SIZE = 0x1000
MAX_SIZE = 0x100000

RAMOOPS = re.compile(r"ramoops@([0-9a-fA-F]+)\s*\{(?P<body>[^}]*)\}", re.S)
REG = re.compile(r"reg\s*=\s*<\s*([^>]*?)\s*>", re.S)


def read_text(path):
    return path.read_text(encoding="utf-8")


def board_range(problems):
    with BOARD.open("rb") as handle:
        board = tomllib.load(handle)
    adt = board.get("payload", {}).get("adt", {})
    if "panic_log" not in adt:
        problems.append("board.toml [payload.adt]: no panic_log key, so the generator emits neither "
                        "embedded-panic-log-size nor pram and XNU_DT_PANIC_REGION has nothing to read")
        return None
    value = adt["panic_log"]
    if not isinstance(value, str):
        problems.append(f"board.toml [payload.adt]: panic_log is {type(value).__name__}, expected a string")
        return None
    if value == "":
        return None
    base_text, _, size_text = value.partition(":")
    try:
        base, size = int(base_text, 0), int(size_text, 0)
    except ValueError:
        problems.append(f"board.toml [payload.adt]: panic_log {value!r} is not base:size")
        return None
    if base % PAGE:
        problems.append(f"board.toml [payload.adt]: panic_log base {base:#x} is not 4 KiB aligned")
    if size % PAGE:
        problems.append(f"board.toml [payload.adt]: panic_log size {size:#x} is not a whole number of pages")
    if not MIN_SIZE <= size <= MAX_SIZE:
        problems.append(f"board.toml [payload.adt]: panic_log size {size:#x} is outside 4 KiB..1 MiB")
    if base + size > DRAM_BASE + DRAM_SIZE:
        problems.append(f"board.toml [payload.adt]: panic_log ends at {base + size:#x}, past the DRAM fold")
    return base, size


def record_range(problems):
    """[payload.adt] panic_record: where the panic-screen hook leaves the message.

    A second range, because the first one cannot be used for this.  The hook runs
    inside arm_vm_init(), while only the bootstrap tables are installed, and those
    map two blocks: the kernel's own physical run as V=P and the kernel virtual
    range.  The pram range sits below the kernel image on this hand-off, so the
    hook cannot address it; panic_record is above it.  The relay driver has to
    read the same range, and nothing else keeps the two files in step.
    """
    with BOARD.open("rb") as handle:
        board = tomllib.load(handle)
    adt = board.get("payload", {}).get("adt", {})
    value = adt.get("panic_record", "")
    if not isinstance(value, str):
        problems.append(f"board.toml [payload.adt]: panic_record is {type(value).__name__}, expected a string")
        return None
    if value == "":
        return None
    base_text, _, size_text = value.partition(":")
    try:
        base, size = int(base_text, 0), int(size_text, 0)
    except ValueError:
        problems.append(f"board.toml [payload.adt]: panic_record {value!r} is not base:size")
        return None
    if base % PAGE:
        problems.append(f"board.toml [payload.adt]: panic_record base {base:#x} is not 4 KiB aligned")
    if size % PAGE:
        problems.append(f"board.toml [payload.adt]: panic_record size {size:#x} is not a whole number of pages")
    if not MIN_SIZE <= size <= MAX_SIZE:
        problems.append(f"board.toml [payload.adt]: panic_record size {size:#x} is outside 4 KiB..1 MiB")
    if base < DRAM_BASE or base + size > DRAM_BASE + DRAM_SIZE:
        problems.append(f"board.toml [payload.adt]: panic_record {base:#x}+{size:#x} is outside DRAM")
    if not RELAY.is_file():
        problems.append(f"the relay driver is missing at {RELAY}, so nothing reads the record back")
        return base, size
    text = read_text(RELAY)
    for key, wanted in (("PANIC_BASE", base), ("PANIC_SIZE", size)):
        found = re.search(rf"#define\s+{key}\s+(0x[0-9a-fA-F]+)ULL", text)
        if not found:
            problems.append(f"uefi/EnchiladaPanicRelayDxe: no {key} definition")
        elif int(found.group(1), 0) != wanted:
            problems.append(f"uefi/EnchiladaPanicRelayDxe: {key} is {int(found.group(1), 0):#x} but board.toml "
                            f"panic_record says {wanted:#x}")
    return base, size


def dts_range(problems, wanted):
    text = read_text(DTS)
    nodes = []
    for match in RAMOOPS.finditer(text):
        body = REG.search(match.group("body"))
        if not body:
            continue
        cells = [int(cell, 0) for cell in body.group(1).split()]
        if len(cells) != 4:
            problems.append(f"dts: ramoops@{match.group(1)} reg has {len(cells)} cells, the tree is 4")
            continue
        nodes.append((cells[1], cells[3], "no-map" in match.group("body")))
    if len(nodes) != 1:
        problems.append(f"dts: {len(nodes)} ramoops nodes, expected exactly one")
        return
    base, size, no_map = nodes[0]
    if not no_map:
        problems.append("dts: the ramoops node is not no-map, so the payload allocator may hand the "
                        "panic log to XNU as general memory")
    if wanted and (base, size) != wanted:
        inside = wanted[0] == base and size >= wanted[1]
        if not inside:
            problems.append(f"dts: ramoops is {base:#x}+{size:#x}, board.toml panic_log is "
                            f"{wanted[0]:#x}+{wanted[1]:#x}")
    if not wanted:
        problems.append(f"dts: ramoops is declared at {base:#x}+{size:#x} but board.toml panic_log is "
                        "empty or missing, so the carve-out is reserved for nothing")


def generator(problems, wanted):
    if not GENERATOR.exists():
        problems.append(f"the framework checkout is missing at {FRAMEWORK}; cannot check the generator")
        return
    text = read_text(GENERATOR)
    needles = [
        ("options.get('panic_log')", "the generator never reads payload.adt.panic_log"),
        ("('embedded-panic-log-size', struct.pack('<I', size))",
         "the generator never puts embedded-panic-log-size in /chosen"),
        ("node('pram'", "the generator never creates the pram root node"),
        ("struct.pack('<QQ', *panic_region)", "the pram reg is not two 64-bit cells"),
    ]
    for needle, message in needles:
        if needle not in text:
            problems.append(f"scripts/unixnu/devicetree.py: {message}")
    if "panic_region = (base, size)" not in text:
        problems.append("scripts/unixnu/devicetree.py: the range is not carried from board.toml to the pram node")
    if wanted is None:
        return
    chosen_at = text.find("embedded-panic-log-size")
    pram_at = text.find("node('pram'")
    if chosen_at != -1 and pram_at != -1 and pram_at < chosen_at:
        problems.append("scripts/unixnu/devicetree.py: the pram node is created before the length is read")


def defconfig(problems):
    text = read_text(DEFCONFIG)
    if "CONFIG_XNU_DT_PANIC_REGION=y" not in text:
        problems.append("configs/enchilada_defconfig: CONFIG_XNU_DT_PANIC_REGION is not y, so pe_init.c "
                        "still wants PLATFORM_PANIC_LOG_PADDR and the pram node is never read")


def main():
    problems = []
    wanted = board_range(problems)
    record_range(problems)
    dts_range(problems, wanted)
    generator(problems, wanted)
    defconfig(problems)
    if problems:
        for problem in problems:
            print(f"error: {problem}", file=sys.stderr)
        return 1
    if wanted:
        base, size = wanted
        print(f"ok: the panic log is {size:#x} bytes at {base:#x} ({size // 1024} KiB), the ramoops "
              "carve-out the live FDT declares, wired through embedded-panic-log-size and a two-cell "
              "pram node into a kernel built with CONFIG_XNU_DT_PANIC_REGION")
    else:
        print("ok: panic_log is off and neither half of the DT handoff is emitted")
    return 0


if __name__ == "__main__":
    sys.exit(main())
