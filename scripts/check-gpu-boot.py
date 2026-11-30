#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check the board's GPU entry against the facts it claims to own.

Sdm845GpuBoot exists so no caller has to know two board numbers: the firmware image's length
(32768 bytes, firmware/a630_gmu.bin) and the SMMU context the board measured for the GMU (SID 4,
CBNDX 0).  The checker pins those constants, the refusal on any other image length, the defaults
the plan initialiser fills, the forwarding into Sdm845GpuProbe, the recipe and the test table.
"""

from __future__ import annotations

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = ROOT / "package" / "Sdm845GpuBoot.h"
SOURCE = ROOT / "package" / "Sdm845GpuBoot.c"
TEST = ROOT / "package" / "test_sdm845gpuboot.c"
PROBE = ROOT / "package" / "Sdm845GpuProbe.h"
BUILD = ROOT / "scripts" / "build-enchilada-gmu.py"
TABLE = ROOT / "scripts" / "run-board-tests.py"
MIGRATION = ROOT / "MIGRATION.md"
FIRMWARE = ROOT / "firmware" / "a630_gmu.bin"

FIRMWARE_BYTES = 32768
SID = 4
CBNDX = 0
# The default budget is a READ COUNT at Sdm845Gmu's 100 us interval.  The cold start's own
# 10000 us wall clock caps the reachable count at 10000/100 + 1 = 101, and
# Sdm845GmuBoardConfigInit refuses anything above GATE_CEILING, so the default has to sit
# inside both bounds or a caller who leaves poll_budget zero is refused before a register moves.
POLL_BUDGET = 101
INTERVAL_US = 100
WALL_CLOCK_US = 10000
GATE_CEILING = 1024


def mask_comments(text: str) -> str:
    out = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "*":
            j = text.find("*/", i + 2)
            if j < 0:
                break
            out.append(" " * (j + 2 - i))
            i = j + 2
        elif c == "/" and i + 1 < n and text[i + 1] == "/":
            j = text.find("\n", i)
            if j < 0:
                j = n
            out.append(" " * (j - i))
            i = j
        else:
            out.append(c)
            i += 1
    return "".join(out)


def body(text: str, name: str) -> str:
    m = re.search(rf"\b{re.escape(name)}\s*\(", text)
    if not m:
        return ""
    brace = text.find("{", m.end())
    if brace < 0:
        return ""
    depth = 0
    for i in range(brace, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[brace + 1 : i]
    return ""


def check(problems: list[str]) -> None:
    header = mask_comments(HEADER.read_text(encoding="utf-8"))
    source = mask_comments(SOURCE.read_text(encoding="utf-8"))
    test = mask_comments(TEST.read_text(encoding="utf-8"))
    probe = PROBE.read_text(encoding="utf-8")
    build = BUILD.read_text(encoding="utf-8")
    table = TABLE.read_text(encoding="utf-8")
    migration = MIGRATION.read_text(encoding="utf-8")

    for macro, value in (
        ("SDM845_GPU_BOOT_FIRMWARE_BYTES", FIRMWARE_BYTES),
        ("SDM845_GPU_BOOT_SMMU_SID", SID),
        ("SDM845_GPU_BOOT_CBNDX", CBNDX),
        ("SDM845_GPU_BOOT_POLL_BUDGET", POLL_BUDGET),
    ):
        if not re.search(rf"#define\s+{macro}\s+{value}u\b", header):
            problems.append(f"package/Sdm845GpuBoot.h does not define {macro} as {value}u")

    if POLL_BUDGET < 1 or POLL_BUDGET > GATE_CEILING:
        problems.append(
            f"SDM845_GPU_BOOT_POLL_BUDGET is {POLL_BUDGET}, and Sdm845GmuBoardConfigInit "
            f"refuses a budget of 0 or one above {GATE_CEILING}"
        )
    reachable = WALL_CLOCK_US // INTERVAL_US + 1
    if POLL_BUDGET > reachable:
        problems.append(
            f"SDM845_GPU_BOOT_POLL_BUDGET is {POLL_BUDGET}, but {INTERVAL_US} us reads inside "
            f"the cold start's {WALL_CLOCK_US} us bound only reach {reachable}"
        )
    if POLL_BUDGET != reachable:
        problems.append(
            f"SDM845_GPU_BOOT_POLL_BUDGET is {POLL_BUDGET}, not the {reachable} reads the "
            f"cold start's own time bound reaches"
        )

    size = FIRMWARE.stat().st_size
    if size != FIRMWARE_BYTES:
        problems.append(f"firmware/a630_gmu.bin is {size} bytes, the entry says {FIRMWARE_BYTES}")

    init = body(source, "Sdm845GpuBootPlanInit")
    boot = body(source, "Sdm845GpuBoot")
    for needle in (
        "boot->firmware_bytes != SDM845_GPU_BOOT_FIRMWARE_BYTES",
        "probe->smmu_sid = SDM845_GPU_BOOT_SMMU_SID;",
        "probe->smmu_cbndx = SDM845_GPU_BOOT_CBNDX;",
        "probe->poll_budget = boot->poll_budget ? boot->poll_budget : SDM845_GPU_BOOT_POLL_BUDGET;",
    ):
        if needle not in init:
            problems.append(f"package/Sdm845GpuBoot.c: the plan initialiser lacks {needle}")
    if "memset(probe, 0, sizeof *probe);" not in init:
        problems.append("package/Sdm845GpuBoot.c: the plan initialiser does not zero *probe first")
    if "Sdm845GpuProbe(&probe, 0, result)" not in boot:
        problems.append("package/Sdm845GpuBoot.c: Sdm845GpuBoot does not forward into Sdm845GpuProbe")
    if "memset(result, 0, sizeof *result);" not in boot:
        problems.append("package/Sdm845GpuBoot.c: a refused boot leaves *result half-filled")

    if f"SID {SID}, CBNDX {CBNDX}" not in probe and f"SID {SID}" not in probe:
        problems.append("package/Sdm845GpuProbe.h no longer documents the measured SMMU context")

    if "(PACKAGE / 'Sdm845GpuBoot.c', OUT / 'Sdm845GpuBoot.o')" not in build:
        problems.append("scripts/build-enchilada-gmu.py does not compile Sdm845GpuBoot.c")
    if "'test_sdm845gpuboot':" not in table:
        problems.append("scripts/run-board-tests.py does not register test_sdm845gpuboot")

    if "Sdm845GpuBoot" not in migration:
        problems.append("MIGRATION.md does not name the board's GPU entry")
    if "32 KiB" not in migration and "32768" not in migration:
        problems.append("MIGRATION.md does not record the firmware image's length")

    if "Sdm845GmuBoardArenaInit(g_arena" not in test:
        problems.append(
            "package/test_sdm845gpuboot.c never hands the default budget to "
            "Sdm845GmuBoardArenaInit, so a default the gate refuses would still pass"
        )
    if "Sdm845GmuBoardConfigSuccess" not in test:
        problems.append("package/test_sdm845gpuboot.c does not require the gate to accept the budget")

    if "Sdm845GpuBootPlanInit(" not in test:
        problems.append("package/test_sdm845gpuhoot.c never calls the plan initialiser")


def main() -> int:
    problems: list[str] = []
    check(problems)
    if problems:
        for problem in problems:
            print(f"FAIL: {problem}")
        return 1
    print(
        "ok: the board's GPU entry pins the 32 KiB image (firmware/a630_gmu.bin is 32768 bytes), "
        "the measured SMMU context (SID 4, CBNDX 0) and a 101-read poll budget -- the count the "
        "cold start's own 10000 us bound reaches at its 100 us interval, and one the board config "
        "gate accepts, which the host test proves by handing it to Sdm845GmuBoardArenaInit -- and "
        "hands the probe a plan it cannot half-fill"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
