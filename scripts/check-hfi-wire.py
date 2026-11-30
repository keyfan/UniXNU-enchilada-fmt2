#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the HFI transport to its target and to its two copies of the wire header.

`kits/AdrenoFirmware/AdrenoHfi.c` is the real transport: it refuses to compile for anything but
little-endian AArch64, and it carries the only executable statement of the GMU's HFI wire facts -- a
168-byte queue, three queues of 1024 words, an initialise-stopped header of (1, iova+(q+1)*4096,
0xa00|q, 1024, 0) and the message header packing.  On this Windows host the kit is never compiled at
all: every host test links `package/test_sdm845gmu_hfi.c` instead, so a change that broke the real
transport would be invisible until the Linux CI ran.  This check closes that gap twice:

1. It compiles all four kit objects for `--target=aarch64-unknown-none-elf`, which is the kernel's
   target, with the same warnings the kernel build uses, and requires the host target to still be
   refused by the transport's own `#error`.
2. It parses the wire facts out of the kit and out of the host double and requires them to agree,
   which is the only thing keeping a passing host test meaningful.

Both checks are cheap; neither has ever run before.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
KIT = ROOT / "kits" / "AdrenoFirmware"
HFI = KIT / "AdrenoHfi.c"
DOUBLE = ROOT / "package" / "test_sdm845gmu_hfi.c"
GMU = ROOT / "package" / "Sdm845Gmu.c"
BOARD = ROOT / "package" / "Sdm845GmuBoardConfig.h"
OUT_DIR = ROOT / "build" / "host"

KIT_SOURCES = ["AdrenoHfi.c", "AdrenoFirmware.c", "AdrenoHfiStartup.c", "AdrenoHfiVotes.c"]
HOST_TARGET = "x86_64-pc-windows-msvc"
KERNEL_TARGET = "aarch64-unknown-none-elf"
GUARD_ERROR = "Modern GMU HFI transport requires little-endian AArch64"

# The wire facts, as measured from the transport and the firmware's own header layout.
SEED = (168, 6, 12, 3, 3)
QUEUE_STRIDE_WORDS = 4096 // 4
QUEUE_WORDS = 1024
QUEUE_ID_BASE = 0xA00
EXTENT_BYTES = 16384
BOARD_HFI_BYTES = "0x4000"
BOARD_HFI_IOVA = "0x20000000"

failures = []


def fail(message):
    failures.append(message)
    print(f"FAIL {message}")


def read(path, label):
    if not path.is_file():
        fail(f"{label} is missing at {path}")
        return ""
    return path.read_text(encoding="utf-8")


def seed_values(text, label):
    found = re.search(
        r"shared\[1\]\s*=\s*(\d+);\s*shared\[2\]\s*=\s*(\d+);\s*shared\[3\]\s*=\s*(\d+);"
        r"\s*shared\[4\]\s*=\s*(\d+);\s*shared\[5\]\s*=\s*(\d+);",
        text,
    )
    if not found:
        fail(f"{label}: the six-word initialise-stopped header is not spelled as expected")
        return None
    return tuple(int(group) for group in found.groups())


def queue_writes(text, label, indices):
    checks = {
        "version word v[0] = 1": r"v\[0\]\s*=\s*1;",
        "queue iova v[1] = iova + (q + 1) * 4096": r"v\[1\]\s*=\s*(?:\(uint32_t\))?iova\s*\+\s*\(q\s*\+\s*1\)\s*\*\s*4096",
        "queue id v[2] = 0xa00 | q": r"v\[2\]\s*=\s*0x[aA]00[uU]?\s*\|\s*q;",
        "enable words v[6]..v[8] = 1": r"v\[6\]\s*=\s*1;\s*v\[7\]\s*=\s*1;\s*v\[8\]\s*=\s*1;",
    }
    if indices:
        # Only the real transport owns the consumer/producer indices; the host double keeps its
        # bookkeeping in a side structure and never reads the descriptor words.
        checks["read index v[10] / write index v[11]"] = r"\*read\s*=\s*v\[10\];\s*\*write\s*=\s*v\[11\];"
    for what, pattern in checks.items():
        if not re.search(pattern, text):
            fail(f"{label}: {what} is not where the other copy has it")
    if not re.search(r"v\[3\]\s*=\s*(?:WORDS|HFI_WORDS);", text):
        fail(f"{label}: the queue depth is not assigned from the 1024-word constant")


def report(label, path_):
    print(f"ok    {label} ({path_.relative_to(ROOT)})")


def compile_object(clang, source, target, extra):
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    obj = OUT_DIR / f"hfi-wire-{target.split('-')[0]}-{Path(source).stem}.o"
    command = [
        str(clang),
        f"--target={target}",
        "-ffreestanding",
        "-std=c11",
        "-Wall",
        "-Wextra",
        "-Werror",
        *extra,
        "-c",
        str(KIT / source),
        "-o",
        str(obj),
    ]
    result = subprocess.run(command, capture_output=True, text=True)
    return result.returncode, result.stdout + result.stderr, obj


def default_clang():
    """A compiler for the two probes, without assuming where the developer keeps theirs.

    The Linux runner installs clang on PATH; a Windows checkout uses the bundled
    LLVM-MinGW.  An explicit --clang still wins.
    """
    for variable in ("CLANG", "CC"):
        candidate = os.environ.get(variable)
        if candidate and Path(candidate).is_file():
            return candidate
    for name in ("clang", "clang.exe"):
        found = shutil.which(name)
        if found:
            return found
    return str(ROOT.parents[1] / "tools" / "llvm-mingw" / "bin" / "clang.exe")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--clang",
        default=default_clang(),
        help="clang to cross-compile the kit with (default: $CLANG, $CC, clang on PATH, then the developer toolchain)",
    )
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args()

    kit_text = read(HFI, "the HFI transport")
    double_text = read(DOUBLE, "the host HFI double")
    gmu_text = read(GMU, "the GMU module")
    board_text = read(BOARD, "the board configuration header")

    kit_seed = seed_values(kit_text, "kits/AdrenoFirmware/AdrenoHfi.c")
    double_seed = seed_values(double_text, "package/test_sdm845gmu_hfi.c")
    if kit_seed is not None and kit_seed != SEED:
        fail(f"the transport seeds the header with {kit_seed}, the wire facts say {SEED}")
    if double_seed is not None and kit_seed is not None and double_seed != kit_seed:
        fail(f"the host double seeds {double_seed} where the transport seeds {kit_seed}")
    if kit_seed == SEED and double_seed == SEED:
        report("both copies carry the 168-byte / 6-word / 3-queue header", HFI)

    queue_writes(kit_text, "kits/AdrenoFirmware/AdrenoHfi.c", True)
    queue_writes(double_text, "package/test_sdm845gmu_hfi.c", False)
    if not re.search(r"bytes\s*!=\s*" + str(EXTENT_BYTES), kit_text):
        fail(f"the transport does not refuse a shared extent other than {EXTENT_BYTES} bytes")
    if not re.search(r"4096", kit_text):
        fail("the transport does not require 4 KiB alignment")
    if not re.search(r"\(iova\s*&\s*4095\)", kit_text):
        fail("the transport does not reject a misaligned iova")

    # The board has to hand the transport an extent the transport accepts.
    if not re.search(r"HFI_BYTES\s+" + BOARD_HFI_BYTES, board_text):
        fail(f"the board does not declare a {BOARD_HFI_BYTES}-byte HFI extent")
    if not re.search(r"HFI_IOVA\s+" + BOARD_HFI_IOVA, board_text):
        fail(f"the board does not give the HFI extent iova {BOARD_HFI_IOVA}")
    if not re.search(r"c->hfi\.bytes\s*!=\s*" + BOARD_HFI_BYTES, gmu_text):
        fail(f"Sdm845Gmu.c does not hold the HFI extent to {BOARD_HFI_BYTES} bytes")

    # The transport must keep refusing every non-AArch64 or big-endian target.
    if not re.search(r"#error " + re.escape(GUARD_ERROR), kit_text):
        fail("the transport lost its little-endian AArch64 guard")

    clang = Path(args.clang)
    if not clang.is_file():
        fail(f"no clang at {clang}")
    else:
        before = len(failures)
        for source in KIT_SOURCES:
            code, output, _ = compile_object(clang, source, KERNEL_TARGET, [])
            if code != 0:
                fail(f"{source} does not compile for {KERNEL_TARGET}:\n{output.strip()[:600]}")
        if len(failures) == before:
            report(f"all {len(KIT_SOURCES)} kit objects compile for {KERNEL_TARGET}", HFI)

        code, output, obj = compile_object(clang, "AdrenoHfi.c", HOST_TARGET, [])
        if code == 0:
            fail("the transport compiled for the host target, but it must refuse it")
        elif GUARD_ERROR not in output:
            fail(f"the host build fails without the guard message:\n{output.strip()[:400]}")
        else:
            report(f"the transport still refuses {HOST_TARGET}", HFI)

    if failures:
        print(f"{len(failures)} problem(s)")
        return 1
    print(
        "ok: the HFI transport compiles for little-endian AArch64, still refuses the host target, "
        f"and both copies carry the {SEED[0]}-byte queue, {SEED[4]} queues and the 0xa00|q queue ids"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())