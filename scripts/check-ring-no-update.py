#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the ring's read-pointer authority to the part it runs on.

Linux reads CP_RB_RPTR, and reads the memptrs shadow instead only when the part has hardware APRIV
or a WHERE_AM_I packet (a6xx_gpu.c:2167).  This chip is 0x06030001: its adreno_device.c entry carries
ADRENO_QUIRK_HAS_CACHED_COHERENT alone, and its SQE reports 0x016EE187, below the 0x190 where
WHERE_AM_I appears.  Mainline would therefore set CP_RB_CNTL's NO_UPDATE and poll the register.

This port reads the shadow anyway, because it was measured here: with NO_UPDATE set the shadow stayed
zero, the ring looked full after its first submission and every later submission returned
kIOReturnBusy (fix122: [gpu wptr] writes=6, CP_RB_RPTR stuck at 0x68, [swap queue] no-request=131) --
which is only possible if the CP writes the shadow on this silicon.

The defect this file now guards against is the reverse of that: the code used to justify the shadow
by an A650's ADRENO_QUIRK_HAS_HW_APRIV (chip id 0x06050002), i.e. by a table entry describing a
different part.  A justification that cites another chip cannot be checked against this one, and it
was silently contradicting the enum comment two hundred lines above it.

The rules:
  1. the header carries the override member and setter, names the measurement, and claims no APRIV;
  2. the cached control word never contains RingNoUpdate;
  3. program() ORs the override on top of the cached word, and nothing tests the cached word for zero;
  4. readRptr() takes the shadow on an A6xx core and says why in terms of the measurement;
  5. no file justifies any of it with ADRENO_QUIRK_HAS_HW_APRIV or the A650's chip id;
  6. the host test pins the default word without the bit and the override case with it;
  7. readRptr() invalidates the fence page before it reads the shadow, and both attach paths publish
     the zeroed page first, because an invalidate discards a dirty line instead of writing it back.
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

# The A650's identity, which this board is not. Naming it as a REASON is the defect; naming it to say
# this part does not have it is the point, so a line may mention the quirk only while denying it.
FOREIGN = ("0x06050002", "0x06050001", "a6xx_catalog.c:1061")
QUIRK = "ADRENO_QUIRK_HAS_HW_APRIV"
DENIALS = ("has no", "no " + QUIRK, "without", "not ")
MEASURED = "fix122"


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


def check_foreign(raw: str, name: str, problems: list[str]) -> None:
    for token in FOREIGN:
        if token in raw:
            problems.append(
                f"{name}: justifies the shadow with {token}, which describes an A650 and not this chip "
                "(the authority is the measurement, fix122, on chip 0x06030001)"
            )
    for number, line in enumerate(raw.splitlines(), 1):
        if QUIRK not in line:
            continue
        if not any(denial in line for denial in DENIALS):
            problems.append(
                f"{name}:{number}: names {QUIRK} without denying it, so the file reads as if this chip had it "
                "(its adreno_device.c entry has that quirk absent)"
            )


def opening_comment(text: str, at: int) -> str:
    """The comment block that opens the body at `at`, skipping whitespace forward from the brace."""
    i = at + 1 if text[at : at + 1] == "{" else at
    while i < len(text) and text[i].isspace():
        i += 1
    if not text.startswith("/*", i):
        return ""
    end = text.find("*/", i + 2)
    return "" if end < 0 else text[i : end + 2]


def check_shadow_acquire(rptr: str, problems: list[str]) -> None:
    """The shadow word is written by the CP, so the page must be invalidated before it is read."""
    call = re.search(r"cache_\.acquire\(\s*cache_\.cookie\s*,\s*fence_\s*,\s*([^)]*?)\s*\)", rptr)
    acquire = call.start() if call else -1
    shadow = rptr.find("fence_[0]")
    if not call:
        problems.append(
            "NativeAdrenoRing.cpp: readRptr() reads the CP-written shadow without invalidating the fence page, "
            "so a cached line keeps returning attach()'s zero and the read pointer never moves "
            "(the ring then reports kIOReturnNoResources once it wraps)"
        )
    elif shadow < 0:
        problems.append("NativeAdrenoRing.cpp: readRptr() does not read the shadow word")
    elif shadow < acquire:
        problems.append(
            "NativeAdrenoRing.cpp: readRptr() reads fence_[0] before the invalidate, so the read is a cache hit "
            "on whatever this CPU last wrote into the page"
        )
    if call and call.group(1) != "fence_bytes_":
        problems.append(
            "NativeAdrenoRing.cpp: readRptr()'s invalidate does not cover the whole fence page; "
            "acquireDeviceWrites() refuses anything that is not page-granular"
        )


def check_attach_publish(masked: str, problems: list[str]) -> None:
    """An invalidate discards a dirty line, so a zeroed page has to be published before the first read."""
    attach = body(masked, "IOReturn NativeAdrenoRing::attach(")
    if attach:
        zero = attach.find("fence_[i]=0")
        publish = attach.find("cache_.publish(cache_.cookie,fence_,fence_bytes_)")
        program = attach.find("program()")
        if zero >= 0 and publish < 0:
            problems.append(
                "NativeAdrenoRing.cpp: attach() zeroes the fence page and never publishes it, so readRptr()'s "
                "invalidate throws the zeros away and the CP inherits the page from the previous boot"
            )
        elif publish >= 0 and program >= 0 and publish > program:
            problems.append(
                "NativeAdrenoRing.cpp: attach() publishes the fence page after program(), which is the call that "
                "invalidates it"
            )
    secondary = body(masked, "IOReturn NativeAdrenoRing::attachSecondary(")
    if secondary:
        zero = secondary.find("fence_[i]=0")
        publish = secondary.find("cache_.publish(cache_.cookie,fence_,fence_bytes_)")
        if zero >= 0 and publish < 0:
            problems.append(
                "NativeAdrenoRing.cpp: attachSecondary() zeroes the fence page and never publishes it, so the "
                "secondary ring's first readRptr() discards its own zero"
            )
        if publish >= 0 and secondary.find("cache_.publish(cache_.cookie,ring_,ring_bytes_)") < 0:
            problems.append(
                "NativeAdrenoRing.cpp: attachSecondary() publishes the fence page but not the ring it also zeroed"
            )


def check_header(problems: list[str]) -> None:
    raw = read(HEADER)
    check_foreign(raw, "NativeAdrenoRing.h", problems)
    if "bool no_update_=false;" not in raw:
        problems.append("NativeAdrenoRing.h: the override member no_update_ is missing")
    if "void setNoUpdate(bool on)" not in raw:
        problems.append("NativeAdrenoRing.h: setNoUpdate() is missing")
    masked = mask_comments(raw)
    if "setNoUpdate(bool on)" not in masked:
        problems.append("NativeAdrenoRing.h: setNoUpdate() exists only in a comment")
    if MEASURED not in raw:
        problems.append("NativeAdrenoRing.h: the comment does not name the measurement that turned NO_UPDATE off")


def check_source(problems: list[str]) -> None:
    raw = read(SOURCE)
    check_foreign(raw, "NativeAdrenoRing.cpp", problems)
    masked = mask_comments(raw)
    attach = body(masked, "IOReturn NativeAdrenoRing::attach(")
    check_attach_publish(masked, problems)
    if not attach:
        problems.append("NativeAdrenoRing.cpp: attach() not found")
    elif "RingNoUpdate" in attach:
        problems.append("NativeAdrenoRing.cpp: attach() puts NO_UPDATE into the cached control word")
    program = body(masked, "IOReturn NativeAdrenoRing::program(")
    if not program:
        problems.append("NativeAdrenoRing.cpp: program() not found")
    else:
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
    rptr = body(masked, "IOReturn NativeAdrenoRing::readRptr(")
    if not rptr:
        problems.append("NativeAdrenoRing.cpp: readRptr() not found")
    else:
        check_shadow_acquire(rptr, problems)
        if not re.search(r"if\s*\(\s*from_page\s*\)", rptr):
            problems.append("NativeAdrenoRing.cpp: readRptr() does not branch on the page predicate")
        if not re.search(
            r"const\s+bool\s+from_page\s*=\s*fence_\s*&&\s*\(\s*generation_\s*==\s*6\s*\|\|\s*"
            r"secondary_\s*\|\|\s*preempt_\s*\)",
            rptr,
        ):
            problems.append(
                "NativeAdrenoRing.cpp: readRptr()'s from_page predicate no longer names all three cases "
                "(generation 6, secondary, preempt), so some ring reads the shadow without invalidating it"
            )
        if not re.search(r"io_\.read32\(\s*io_\.cookie\s*,\s*RingRptr", rptr):
            problems.append(
                "NativeAdrenoRing.cpp: readRptr() no longer falls back to the CP_RB_RPTR register, so a ring "
                "without a fence page has no read pointer at all"
            )
    # The claim is the comment at the top of readRptr()'s own body; it has to carry the measurement and the chip id.
    tail = opening_comment(raw, raw.find("{", raw.find("IOReturn NativeAdrenoRing::readRptr(")))
    if MEASURED not in tail:
        problems.append("NativeAdrenoRing.cpp: readRptr()'s comment does not name fix122, so the shadow read has no evidence")
    if "0x06030001" not in tail:
        problems.append("NativeAdrenoRing.cpp: readRptr()'s comment does not name this chip, so the reader cannot tell which part it is about")


def check_idle(masked: str, header: str, test: str, problems: list[str]) -> None:
    """a6xx_idle() is adreno_idle() plus _a6xx_check_idle()'s three conditions, not one bit of one register."""
    idle = body(masked, "IOReturn NativeAdrenoRing::idle(")
    if not idle:
        problems.append("NativeAdrenoRing.cpp: idle() not found")
        return
    if not re.search(r"const NativeAdrenoRingGmu \*", masked):
        problems.append(
            "NativeAdrenoRing.cpp: idle() takes no GMU window, so it cannot read the CX-busy status "
            "_a6xx_check_idle() asks for first (a6xx_gpu.c:24)"
        )
    if "GmuCxBusyStatusBytes" not in idle:
        problems.append(
            "NativeAdrenoRing.cpp: idle() never reads the GMU's CX-busy status, which _a6xx_check_idle() asks "
            "for first (a6xx_gpu.c:24); naming the register is not reading it"
        )
    # The names alone are not the test: a mutation that deletes the comparison leaves both enum members in the
    # body. What has to be present is the AND against the register's value.
    if not re.search(r"GmuCxBusyStatusBytes\s*=\s*0x930c\s*\*\s*4u", idle):
        problems.append(
            "NativeAdrenoRing.cpp: idle() does not address the CX-busy register as GMU dword 0x930c in bytes; "
            "gmu_read()/gmu_write() add 4 * offset to the window base, so the raw dword number reads a "
            "different register"
        )
    if not re.search(r"cxbusy\s*&\s*GmuGpuBusyIgnAhb", idle):
        problems.append(
            "NativeAdrenoRing.cpp: idle() reads the GMU's CX-busy status and never tests its busy bit, so a GMU "
            "that is still working counts as an idle core"
        )
    # The RBBM_STATUS test is an inverted mask. Testing a set bit (the old `!(status&GpuBusyIgnAhb)`) is the
    # defect: every bit but CP_AHB_BUSY_CX_MASTER has to be clear.
    if not re.search(r"status\s*&\s*~\s*CpAhbBusyCxMaster", idle):
        problems.append(
            "NativeAdrenoRing.cpp: idle() does not mask RBBM_STATUS with ~CP_AHB_BUSY_CX_MASTER, so it accepts a "
            "core that is busy in any other block (a6xx_gpu.c:28-30)"
        )
    if not re.search(r"interrupts\s*&\s*RbbmHangDetect", idle):
        problems.append(
            "NativeAdrenoRing.cpp: idle() does not test RBBM_INT_0_STATUS for a latched hang detect, which "
            "_a6xx_check_idle()'s third condition requires (a6xx_gpu.c:32-33)"
        )
    if not re.search(r"if\s*\(\s*gmu\s*\)", idle):
        problems.append(
            "NativeAdrenoRing.cpp: idle() reads the GMU window unconditionally; a null adapter is a GMU that was "
            "never initialized, which a6xx_gmu_isidle() calls idle"
        )
    if "IOReturn idle(const NativeAdrenoRingClock *,const NativeAdrenoRingGmu *,uint32_t timeout_us);" not in header:
        problems.append("NativeAdrenoRing.h: idle() does not declare the GMU window parameter")
    if "NativeAdrenoRingGmu" not in header:
        problems.append("NativeAdrenoRing.h: the NativeAdrenoRingGmu adapter is missing")
    if "0x930c" not in test:
        problems.append("test_ring.cpp: the GMU fake does not answer the CX-busy register (GMU dword 0x930c)")
    for needle, why in (
        ("gmu_cxbusy=0x00800000u;", "the GMU's busy bit no longer blocks idle"),
        ("peer.regs[0x0210]=0x00200000u;", "a non-bit-0 RBBM_STATUS busy bit is no longer pinned"),
        ("peer.regs[0x0210]=0x00000001u;", "CP_AHB_BUSY_CX_MASTER is no longer the allowed bit"),
        ("peer.regs[0x0201]=0x00800000u;", "the hang-detect latch is no longer pinned"),
        ("r.idle(&clock_,nullptr,5000)", "the null-GMU case is gone"),
    ):
        if needle not in test:
            problems.append(f"test_ring.cpp: {why}")


def check_test(problems: list[str]) -> None:
    raw = read(TEST)
    check_foreign(raw, "test_ring.cpp", problems)
    masked = mask_comments(raw)
    if "(1u<<27)" not in masked and "(1u << 27)" not in masked:
        problems.append("test_ring.cpp: the override case no longer checks NO_UPDATE")
    if "setNoUpdate(true)" not in masked:
        problems.append("test_ring.cpp: the override case does not call setNoUpdate(true)")
    rows = re.findall(r"\{0x0802,([^}]*)\}", masked)
    if not rows:
        problems.append("test_ring.cpp: no CP_RB_CNTL expectation is pinned")
    elif any("1u<<27" in row or "1u << 27" in row for row in rows):
        problems.append("test_ring.cpp: a default CP_RB_CNTL expectation still carries NO_UPDATE")
    if not re.search(r"CHECK\(peer\.publish==2\);", masked):
        problems.append(
            "test_ring.cpp: the first submission case no longer pins two publishes, so nothing notices if "
            "attach() stops publishing the fence page before program() invalidates it"
        )
    if "leaves NO_UPDATE off" not in raw:
        problems.append("test_ring.cpp: the PASS line still says the ring takes NO_UPDATE, which its default word does not")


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
    check_idle(mask_comments(read(SOURCE)), read(HEADER), read(TEST), problems)
    for problem in problems:
        print(f"FAIL: {problem}", file=sys.stderr)
    if problems:
        print(f"check-ring-no-update: {len(problems)} problem(s)", file=sys.stderr)
        return 1
    print(
        "ok: the ring reads its read pointer from the shadow the CP writes on chip 0x06030001 (no hardware APRIV "
        "in Linux's table, no WHERE_AM_I in its SQE, so the evidence is fix122's measurement and not an A650's "
        "quirk), keeps NO_UPDATE off by default with the setNoUpdate() override and alioth-gpu-no-update OR-ed "
        "onto the cached CP_RB_CNTL, invalidates the fence page before reading the shadow and publishes the "
        "zeroed page from both attach paths first (an invalidate discards a dirty line), and the host test pins "
        "both words and the fence-page publish. Its idle() is a6xx_idle()'s whole second half, not one bit: "
        "_a6xx_check_idle()'s GMU CX-busy status (in the GMU window, hence the adapter), every RBBM_STATUS bit "
        "except CP_AHB_BUSY_CX_MASTER, and no latched RBBM_HANG_DETECT"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
