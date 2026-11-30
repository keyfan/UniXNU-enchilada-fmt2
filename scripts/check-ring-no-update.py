#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the ring's CP_RB_CNTL NO_UPDATE decision to what the driver documents.

An A650 has hardware APRIV, so the CP must keep writing its read-pointer shadow at CP_RB_RPTR_ADDR:
with NO_UPDATE (bit 27) set the shadow stays zero, the ring looks full after its first submission and
every later submission returns kIOReturnBusy (fix122's measurement).  The bit is therefore off by
default and only a diagnostic boot argument may turn it back on -- but that argument used to be dead,
because program() tested the cached control word for zero before OR-ing the override, and attach()
always fills it.

The rules:
  1. the header carries the override member and setter, and says why the default is off;
  2. the cached control word never contains RingNoUpdate;
  3. program() ORs the override on top of the cached word, and nothing tests the cached word for zero
     before deciding;
  4. the host test pins the default word without the bit and the override case with it.
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DRIVER = ROOT / "drivers" / "Adreno650"
HEADER = DRIVER / "NativeAdrenoRing.h"
SOURCE = DRIVER / "NativeAdrenoRing.cpp"
TEST = DRIVER / "tests" / "test_ring.cpp"


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def mask_comments(text: str) -> str:
    out = []
    i = 0
    n = len(text)
    while i < n:
        if text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append("".join(ch if ch == "\n" else " " for ch in text[i:j]))
            i = j
        elif text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
        else:
            out.append(text[i])
            i += 1
    return "".join(out)


def body(text: str, signature: str) -> str:
    at = text.find(signature)
    if at < 0:
        return ""
    brace = text.find("{", at)
    if brace < 0:
        return ""
    depth = 0
    for i in range(brace, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[brace : i + 1]
    return ""


def check_header(problems: list[str]) -> None:
    raw = read(HEADER)
    if "bool no_update_=false;" not in raw:
        problems.append("NativeAdrenoRing.h: the override member no_update_ is missing")
    if "void setNoUpdate(bool on)" not in raw:
        problems.append("NativeAdrenoRing.h: setNoUpdate() is missing")
    masked = mask_comments(raw)
    if "setNoUpdate(bool on)" not in masked:
        problems.append("NativeAdrenoRing.h: setNoUpdate() exists only in a comment")
    if "fix122" not in raw:
        problems.append("NativeAdrenoRing.h: the comment does not name the measurement that turned NO_UPDATE off")


def check_source(problems: list[str]) -> None:
    masked = mask_comments(read(SOURCE))
    attach = body(masked, "IOReturn NativeAdrenoRing::attach(")
    if not attach:
        problems.append("NativeAdrenoRing.cpp: attach() not found")
    elif "RingNoUpdate" in attach:
        problems.append("NativeAdrenoRing.cpp: attach() puts NO_UPDATE into the cached control word")
    program = body(masked, "IOReturn NativeAdrenoRing::program(")
    if not program:
        problems.append("NativeAdrenoRing.cpp: program() not found")
        return
    if "control_?control_" in program or "control_ ? control_" in program:
        problems.append("NativeAdrenoRing.cpp: program() still tests control_ for zero, which makes the override dead")
    if not re.search(r"control_\s*\|\s*\(\(", program):
        problems.append("NativeAdrenoRing.cpp: program() does not OR the override onto the cached control word")
    if "no_update_" not in program:
        problems.append("NativeAdrenoRing.cpp: program() ignores the setNoUpdate() override")
    if "alioth-gpu-no-update" not in program:
        problems.append("NativeAdrenoRing.cpp: program() no longer reads the diagnostic boot argument")
    if not re.search(r"RingNoUpdate\s*:\s*0\)", program):
        problems.append("NativeAdrenoRing.cpp: the NO_UPDATE term is not a conditional on the a6xx generation")


def check_test(problems: list[str]) -> None:
    masked = mask_comments(read(TEST))
    if "(1u<<27)" not in masked and "(1u << 27)" not in masked:
        problems.append("test_ring.cpp: the override case no longer checks NO_UPDATE")
    if "setNoUpdate(true)" not in masked:
        problems.append("test_ring.cpp: the override case does not call setNoUpdate(true)")
    # The default case pins CP_RB_CNTL without the bit: find the a6xx expected table and its 0x0802 row.
    rows = re.findall(r"\{0x0802,([^}]*)\}", masked)
    if not rows:
        problems.append("test_ring.cpp: no CP_RB_CNTL expectation is pinned")
    elif any("1u<<27" in row or "1u << 27" in row for row in rows):
        problems.append("test_ring.cpp: a default CP_RB_CNTL expectation still carries NO_UPDATE")


def main() -> int:
    global DRIVER, HEADER, SOURCE, TEST
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--driver", default=str(DRIVER))
    parser.add_argument("--soc", default="", help="accepted for the shared check runner; unused")
    args = parser.parse_args()
    DRIVER = Path(args.driver)
    HEADER = DRIVER / "NativeAdrenoRing.h"
    SOURCE = DRIVER / "NativeAdrenoRing.cpp"
    TEST = DRIVER / "tests" / "test_ring.cpp"
    for path in (HEADER, SOURCE, TEST):
        if not path.is_file():
            print(f"FAIL: {path} is missing", file=sys.stderr)
            return 1
    problems: list[str] = []
    check_header(problems)
    check_source(problems)
    check_test(problems)
    for problem in problems:
        print(f"FAIL: {problem}", file=sys.stderr)
    if problems:
        print(f"check-ring-no-update: {len(problems)} problem(s)", file=sys.stderr)
        return 1
    print(
        "ok: the ring keeps NO_UPDATE off for an A650 (hardware APRIV keeps the CP writing its RPTR shadow), "
        "the setNoUpdate() override and alioth-gpu-no-update are OR-ed onto the cached CP_RB_CNTL instead of "
        "being shadowed by it, and the host test pins both words"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
