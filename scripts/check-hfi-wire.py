#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the HFI transport to its target and to its two copies of the wire header.

`kits/AdrenoFirmware/AdrenoHfi.c` is the real transport: it refuses to compile for anything but
little-endian AArch64, and it carries the only executable statement of the GMU's HFI wire facts -- a
six-word table header, two queues of 1024 words, an initialise-stopped descriptor of
(1, iova+(q+1)*4096, 0xa00|id, 1024, 0) and the message header packing.  On this Windows host the kit is
never compiled at all: every host test links `package/test_sdm845gmu_hfi.c` instead, so a change that
broke the real transport would be invisible until the Linux CI ran.  This check closes that gap twice:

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
KIT_TEST = KIT / "test_hfi.c"
DOUBLE = ROOT / "package" / "test_sdm845gmu_hfi.c"
GMU = ROOT / "package" / "Sdm845Gmu.c"
BOARD = ROOT / "package" / "Sdm845GmuBoardConfig.h"
OUT_DIR = ROOT / "build" / "host"

KIT_SOURCES = ["AdrenoHfi.c", "AdrenoFirmware.c", "AdrenoHfiStartup.c", "AdrenoHfiVotes.c"]
HOST_TARGET = "x86_64-pc-windows-msvc"
KERNEL_TARGET = "aarch64-unknown-none-elf"
GUARD_ERROR = "GMU HFI transport requires little-endian AArch64"

# The wire facts, as measured from a6xx_hfi_init (a6xx_hfi.c:734-767) and the firmware's own header layout.
# The table always carries TWO queues -- the command queue at +0x1000 with id 0, the GMU response queue at
# +0x2000 with id `gmu->legacy ? 4 : 1`. An a630 is legacy, so its response queue is 0xa04, not 0xa01.
TABLE_WORDS = 6
QUEUE_HEADER_WORDS = 12
QUEUE_COUNT = 2
TABLE_BYTES = TABLE_WORDS * 4 + QUEUE_COUNT * QUEUE_HEADER_WORDS * 4
QUEUE_STRIDE_WORDS = 4096 // 4
QUEUE_WORDS = 1024
QUEUE_TYPE_BASE = 0xA00
RESPONSE_ID_LEGACY = 4
RESPONSE_ID_MODERN = 1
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


DEFINE = re.compile(r"^\s*#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)\s+(.+?)\s*$", re.M)


def source_defines(text):
    """The object-like #defines of one source, so a table word is resolved the way the compiler sees it.

    Substituting this checker's own constants instead would make the two agree by construction: raising
    the source's QUEUE_COUNT would still be checked against the checker's QUEUE_COUNT of 2.
    """
    return {name: body for name, body in DEFINE.findall(text)}


def eval_word(expression, defines, depth=0):
    """Resolve a table word: a literal, a name, or an arithmetic expression over the source's defines."""
    if depth > 8:
        return None
    cleaned = expression.strip()
    cleaned = re.sub(r"(\d)[uUlL]+\b", r"\1", cleaned)
    try:
        return int(cleaned, 0)
    except ValueError:
        pass
    def substitute(match):
        name = match.group(0)
        if name in defines:
            return "(" + substitute_all(defines[name]) + ")"
        return name

    def substitute_all(body):
        return re.sub(r"[A-Za-z_][A-Za-z0-9_]*", substitute, body)

    expanded = substitute_all(cleaned)
    # The bodies carry C integer suffixes (`24u`, `4096u`): legal in C, not in eval.
    expanded = re.sub(r"(\d)[uUlL]+\b", r"\1", expanded)
    try:
        return int(eval(expanded, {"__builtins__": {}}, {}))
    except Exception:
        return None


def seed_values(text, label):
    """The six words of the table header, in the order a6xx_hfi_init writes them."""
    defines = source_defines(text)
    words = {}
    for index in range(1, 6):
        found = re.search(r"shared\[" + str(index) + r"\]\s*=\s*([^;]+);", text)
        if not found:
            fail(f"{label}: table word {index} is not written as expected")
            return None
        value = eval_word(found.group(1), defines)
        if value is None:
            fail(f"{label}: table word {index} is not a number this check can resolve ({found.group(1).strip()})")
            return None
        words[index] = value
    expected = {
        1: TABLE_BYTES,
        2: TABLE_WORDS,
        3: QUEUE_HEADER_WORDS,
        4: QUEUE_COUNT,
        5: QUEUE_COUNT,
    }
    if words != expected:
        fail(f"{label}: the table header is {words}, a6xx_hfi_init's is {expected}")
        return None
    return words


def family_rule(text, label):
    """The response queue's id is the one word the two GMU families disagree on: `gmu->legacy ? 4 : 1`."""
    legacy = re.search(r"RESPONSE_ID_LEGACY\s+" + str(RESPONSE_ID_LEGACY) + r"u", text)
    modern = re.search(r"RESPONSE_ID_MODERN\s+" + str(RESPONSE_ID_MODERN) + r"u", text)
    inline = re.search(r"legacy\s*\?\s*" + str(RESPONSE_ID_LEGACY) + r"u\s*:\s*" + str(RESPONSE_ID_MODERN) + r"u", text)
    if not (legacy and modern) and not inline:
        fail(f"{label}: the response queue id is not the family's (`gmu->legacy ? 4 : 1`)")
    if not re.search(r"(?:TYPE_BASE|10u?\s*<<\s*8)", text):
        fail(f"{label}: the queue type does not carry a6xx_hfi_init's `10 << 8` base")


def queue_writes(text, label, indices):
    checks = {
        "queue iova v[1] = iova + (q + 1) * 4096": r"v\[1\]\s*=\s*(?:\(uint32_t\))?iova\s*\+\s*\(q\s*\+\s*1\)\s*\*\s*(?:4096|QUEUE_STRIDE)",
        "enable words v[6]..v[8] = 1": r"v\[6\]\s*=\s*1;\s*v\[7\]\s*=\s*1;\s*v\[8\]\s*=\s*1;",
        "the queue id is the family's, not the loop index": r"v\[2\]\s*=",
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
    type_word = re.search(r"v\[2\]\s*=\s*([^;]+);", text)
    if not type_word:
        fail(f"{label}: the queue's type word is not written as expected")
    elif "legacy" not in type_word.group(1):
        fail(f"{label}: the queue id is the loop index again, which gives a legacy GMU a response queue it never polls")
    if not re.search(r"q\s*<\s*(?:QUEUE_COUNT|2)", text):
        fail(f"{label}: the queue loop does not stop at the two queues a6xx_hfi_init publishes")


def queue_padding(text, test, label):
    """a6xx_hfi_queue_write/_read pad and four-align the index ONLY for a modern GMU.

    A legacy (a630) producer writes the packet and advances by its own length, so the transport that
    aligned every family would step four words past a reply whose length is not a multiple of four --
    and would quarantine the unaligned index its own firmware is entitled to leave behind.
    """
    # The send path's consumed length is the family's, not always the padded one.
    if not re.search(r"padded\s*=\s*h->legacy\s*\?\s*count\s*:\s*\(\(count\s*\+\s*3\)\s*&\s*~3u\)", text):
        fail(
            f"{label}: the write index is padded for every GMU, but a6xx_hfi_queue_write pads only "
            "when `!gmu->legacy`"
        )
    # The poison fill must be inside the modern branch.
    fill = re.search(
        r"if\s*\(\s*!\s*h->legacy\s*\)\s*for\s*\(\s*unsigned\s+i\s*=\s*count;\s*i\s*<\s*padded;", text
    )
    if not fill:
        fail(f"{label}: the 0xfafafafa tail fill is not gated on a modern GMU")
    if not re.search(r"consumed\s*=\s*h->legacy\s*\?\s*count\s*:\s*\(\(count\s*\+\s*3\)\s*&\s*~3u\)", text):
        fail(
            f"{label}: the read index consumes the padded length for every GMU, but "
            "a6xx_hfi_queue_read aligns only when `!gmu->legacy`"
        )
    # Both advances -- the skipped reply and the matched one -- move by the family's length.
    if text.count("(read+consumed)") != 2:
        fail(f"{label}: the read index still advances by the padded length")
    # An unaligned index is legal on a legacy ring, so the alignment guard has to be family-gated too.
    guard = re.search(r"\(\s*!\s*h->legacy\s*&&\s*\(\s*\(\s*\*read\s*&\s*3\s*\)", text)
    if not guard:
        fail(
            f"{label}: an unaligned index is refused for every GMU, but only a modern ring is required "
            "to hold four-word-aligned indices"
        )
    # The software producer in the kit's own test has to advance the way its family would.
    if not re.search(r"unsigned padded=h\.legacy\?\(words\+1\):\(\(words\+4\)&~3u\);", test):
        fail(f"{label}: the test's legacy write-index pin is not the family's")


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
    kit_test = read(KIT_TEST, "the kit's HFI test")
    double_text = read(DOUBLE, "the host HFI double")
    gmu_text = read(GMU, "the GMU module")
    board_text = read(BOARD, "the board configuration header")

    kit_seed = seed_values(kit_text, "kits/AdrenoFirmware/AdrenoHfi.c")
    double_seed = seed_values(double_text, "package/test_sdm845gmu_hfi.c")
    if double_seed is not None and kit_seed is not None and double_seed != kit_seed:
        fail(f"the host double seeds {double_seed} where the transport seeds {kit_seed}")
    if kit_seed is not None and kit_seed == double_seed:
        report(
            f"both copies carry the {TABLE_BYTES}-byte / {TABLE_WORDS}-word / {QUEUE_COUNT}-queue header",
            HFI,
        )

    family_rule(kit_text, "kits/AdrenoFirmware/AdrenoHfi.c")
    family_rule(double_text, "package/test_sdm845gmu_hfi.c")

    queue_writes(kit_text, "kits/AdrenoFirmware/AdrenoHfi.c", True)
    queue_writes(double_text, "package/test_sdm845gmu_hfi.c", False)
    queue_padding(kit_text, kit_test, "kits/AdrenoFirmware/AdrenoHfi.c")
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
        f"and both copies carry the {TABLE_BYTES}-byte / {TABLE_WORDS}-word / {QUEUE_COUNT}-queue header "
        f"whose response queue is 0x{QUEUE_TYPE_BASE | RESPONSE_ID_LEGACY:03x} on a legacy GMU and "
        f"0x{QUEUE_TYPE_BASE | RESPONSE_ID_MODERN:03x} on a modern one, and whose indices are padded and "
        "four-word-aligned only for the family that pads them"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())