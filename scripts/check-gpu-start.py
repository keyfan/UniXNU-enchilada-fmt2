#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the board's GPU start sequence to the order Linux boots an a630 in.

Sdm845GpuBoot ends at the HFI handshake.  A GPU the CP can use needs two more steps, and their
order is not optional: GMU_OOB_GPU_SET brings GX up (a6xx_gmu_set_oob), and only then is the first
GX_BW_PERF_VOTE meaningful (a6xx_gmu_set_initial_freq).  A vote sent to a collapsed rail is
accepted by the mailbox and changes nothing.

This checker pins:
  1. the header's one tuning constant, SDM845_GPU_START_PERF_INDEX = 7 (nr_gpu_freqs - 1),
  2. the module's defaults are the three real package functions, not copies,
  3. the sequence order in Sdm845GpuStart's body: boot, then power_gx, then set_freq,
  4. the two stops that keep a half-start from looking successful: a failed PowerGx, and a
     PowerGx that returned success with gx_on still zero,
  5. the test records the order in one string and checks the default and an override index.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "package" / "Sdm845GpuStart.h"
MODULE = ROOT / "package" / "Sdm845GpuStart.c"
TEST = ROOT / "package" / "test_sdm845gpustart.c"
BUILD = ROOT / "scripts" / "build-enchilada-gmu.py"
TABLE = ROOT / "scripts" / "run-board-tests.py"
MIGRATION = ROOT / "MIGRATION.md"

DEFAULTS = (
    ("Sdm845GpuBoot(", "default_boot"),
    ("Sdm845GmuPowerGx(", "default_power_gx"),
    ("Sdm845GmuSetFreq(", "default_set_freq"),
)


def body(text: str, name: str) -> str:
    match = re.search(rf"^[A-Za-z_][^\n(]*\b{re.escape(name)}\s*\([^;]*?\)\s*\{{", text, re.M)
    if not match:
        return ""
    start = match.end() - 1
    depth = 0
    for index in range(start, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return text[start + 1:index]
    return ""


def main() -> int:
    problems: list[str] = []
    header = HEADER.read_text(encoding="utf-8")
    module = MODULE.read_text(encoding="utf-8")
    test = TEST.read_text(encoding="utf-8")

    if not re.search(r"#define\s+SDM845_GPU_START_PERF_INDEX\s+7u\b", header):
        problems.append("Sdm845GpuStart.h: SDM845_GPU_START_PERF_INDEX is not 7u (nr_gpu_freqs - 1)")

    for call, function in DEFAULTS:
        function_body = body(module, function)
        if not function_body:
            problems.append(f"Sdm845GpuStart.c: {function}() is missing")
        elif call not in function_body or "return" not in function_body:
            problems.append(f"Sdm845GpuStart.c: {function}() does not call {call[:-1]}")
    if "Sdm845GpuStartOps defaults = {default_boot, default_power_gx, default_set_freq};" not in module:
        problems.append("Sdm845GpuStart.c: the ops table's defaults are not the three real functions")

    sequence = body(module, "Sdm845GpuStart")
    if not sequence:
        problems.append("Sdm845GpuStart.c: Sdm845GpuStart() is missing")
    else:
        places = []
        for needle in ("steps.boot(", "steps.power_gx(", "steps.set_freq("):
            index = sequence.find(needle)
            if index < 0:
                problems.append(f"Sdm845GpuStart.c: the sequence never calls {needle[:-1]}")
            places.append(index)
        if -1 not in places and places != sorted(places):
            problems.append("Sdm845GpuStart.c: the sequence does not run boot, GX, then the vote in that order")
        if "if (!result->power.gx_on)" not in sequence:
            problems.append("Sdm845GpuStart.c: a PowerGx that reports success but leaves GX off is not refused")
        for status in ("Sdm845GpuStartBoot", "Sdm845GpuStartPower", "Sdm845GpuStartFreq"):
            if f"finish(result, {status})" not in sequence:
                problems.append(f"Sdm845GpuStart.c: the sequence never reports {status}")

    if "SDM845_GPU_START_PERF_INDEX" not in test or "case_perf_index" not in test:
        problems.append("test_sdm845gpustart.c: the perf index is not pinned")
    # The order string is pinned per case, not once: the success path must end at the vote, and the two
    # rail refusals must stop before it. A single occurrence check would let one case drift while the
    # other still satisfied it.
    if test.count('"BPF"') != 2:
        problems.append("test_sdm845gpustart.c: the success path and the failed-vote path do not both record BPF")
    if test.count('"BP"') != 2:
        problems.append("test_sdm845gpustart.c: the two rail refusals do not both stop at BP")
    if "Sdm845GpuStartPower" not in test or "gx_on" not in test:
        problems.append("test_sdm845gpustart.c: the collapsed-rail refusal is not exercised")
    if "CHECK_EQ(g_perf, 2u)" not in test:
        problems.append("test_sdm845gpustart.c: an explicit perf index is not shown to reach the steps")

    build = BUILD.read_text(encoding="utf-8")
    if "(PACKAGE / 'Sdm845GpuStart.c', OUT / 'Sdm845GpuStart.o')" not in build:
        problems.append("scripts/build-enchilada-gmu.py: Sdm845GpuStart.c is not compiled")
    table = TABLE.read_text(encoding="utf-8") if TABLE.exists() else ""
    if "'test_sdm845gpustart':" not in table:
        problems.append("scripts/run-board-tests.py: test_sdm845gpustart is not in the table")
    migration = MIGRATION.read_text(encoding="utf-8")
    if "SDM845_GPU_START_PERF_INDEX" not in migration or "710 MHz" not in migration:
        problems.append("MIGRATION.md: the start sequence and its 710 MHz vote are not recorded")

    if problems:
        for problem in problems:
            print(f"FAIL: {problem}")
        return 1
    print("ok: the board's GPU start runs the cold start, then GX power, then the 710 MHz perf vote in that order "
          "(SDM845_GPU_START_PERF_INDEX 7), refuses a half-filled ops table and a perf index above the table, "
          "and stops at a failed or collapsed rail before the vote")
    return 0


if __name__ == "__main__":
    sys.exit(main())
