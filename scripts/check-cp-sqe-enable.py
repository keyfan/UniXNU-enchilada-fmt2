#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check that the CP start enables the SQE before it asks it to fetch a packet.

An a630's ring is drained by the SQE.  `a6xx_hw_init()` programs
`CP_SQE_INSTR_BASE` (a6xx_gpu.c:1390), configures the ring (1393-1409) and then
- with the comment "Enable the SQE_to start the CP engine" - writes
`CP_SQE_CNTL = 1` (1417), only after which it runs `a6xx_cp_init()` (1419) to
submit `CP_ME_INIT` through that ring.  The value 3 in the same register is the
*halt* used by the hang path (1513), not a start.

`NativeAdrenoCpInit` wrote the instruction base and submitted the packet; it
never wrote `CP_SQE_CNTL`, so on the chip the submission would sit in the ring
with nothing fetching it: `ring->submit()` still returns a fence, the wait then
times out, and the only log line is a stopped CP - a hang with no stated cause.
This check pins the write, its value, its place in the sequence and the host
test that reads it back.

Pass ``--repo`` to check another checkout (the negative controls use it).
"""

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

MODULE = "drivers/Adreno650/NativeAdrenoCpInit.cpp"
HEADER = "drivers/Adreno650/NativeAdrenoCpInit.h"
TEST = "drivers/Adreno650/tests/test_cpinit.cpp"
SERVICE = "drivers/Adreno650/NativeAdrenoService.cpp"

SQE_BASE = 0x0830
SQE_CNTL = 0x0808
SQE_ENABLE = 1
TRUST_CNTL = 0x0F400


def mask_comments(text):
    """Blank C and C++ comments, keeping offsets and newlines."""
    out = list(text)
    i, n = 0, len(text)
    while i < n:
        if text.startswith("/*", i):
            end = text.find("*/", i + 2)
            end = n if end < 0 else end + 2
            for k in range(i, end):
                if out[k] != "\n":
                    out[k] = " "
            i = end
        elif text.startswith("//", i):
            end = text.find("\n", i)
            end = n if end < 0 else end
            for k in range(i, end):
                if out[k] != "\n":
                    out[k] = " "
            i = end
        else:
            i += 1
    return "".join(out)


def body(text, signature):
    """The brace-balanced body of the function whose definition contains `signature`."""
    masked = mask_comments(text)
    at = masked.find(signature)
    if at < 0:
        return None
    start = masked.find("{", at)
    if start < 0:
        return None
    depth = 0
    for index in range(start, len(masked)):
        if masked[index] == "{":
            depth += 1
        elif masked[index] == "}":
            depth -= 1
            if depth == 0:
                return text[start:index + 1]
    return None


def check_constants(module, problems):
    for name, value in (("CpSqeInstrBase", f"0x{SQE_BASE:04x}"),
                        ("CpSqeCntl", f"0x{SQE_CNTL:04x}"),
                        ("CpSqeEnable", f"{SQE_ENABLE}u")):
        if not re.search(rf"\b{name}\s*=\s*{re.escape(value)}\b", module):
            problems.append(f"{MODULE}: the enum does not define {name} = {value}")


def check_sequence(module, problems):
    run = body(module, "NativeAdrenoCpInit::run")
    if run is None:
        problems.append(f"{MODULE}: no NativeAdrenoCpInit::run body")
        return
    write = "if(a6xx && io->write32(io->cookie,CpSqeCntl,CpSqeEnable))return poison();"
    if write not in run:
        problems.append(f"{MODULE}: run() does not enable the SQE with CP_SQE_CNTL = 1 on an a6xx core")
    base = run.find("CpSqeInstrBase,(uint32_t)config->sqe_iova")
    cntl = run.find("CpSqeCntl,CpSqeEnable")
    submit = run.find("ring->submit(")
    if base < 0 or cntl < 0 or submit < 0 or not (base < cntl < submit):
        problems.append(f"{MODULE}: the SQE is not enabled after the instruction base is programmed "
                        f"and before the first packet is submitted")


def check_test(test, problems):
    if "peer.writes[9]==0x0808 && peer.regs[0x0808]==1" not in test:
        problems.append(f"{TEST}: the a6xx case does not read CP_SQE_CNTL back after the base write")
    if "for(uint32_t reg:peer.writes)CHECK(reg!=0x0808);" not in test:
        problems.append(f"{TEST}: the a7xx case does not pin that it leaves CP_SQE_CNTL alone")


def check_header(header, problems):
    if "CP_SQE_CNTL = 1" not in header:
        problems.append(f"{HEADER}: the class comment does not say the SQE is started")
    if "IOReturn trustNonSecure(const NativeAdrenoRingIo *);" not in header:
        problems.append(f"{HEADER}: the class does not declare the secure-mode write")


def check_secure_mode(module, service, test, problems):
    """a6xx_hw_init() leaves secure mode after the CP is up, and this port has no zap shader to do it with."""
    trust = body(module, "NativeAdrenoCpInit::trustNonSecure")
    if trust is None:
        problems.append(f"{MODULE}: no NativeAdrenoCpInit::trustNonSecure body")
        return
    if not re.search(rf"\bRbRbbmSecvidTrustCntl\s*=\s*0x0{TRUST_CNTL:04x}\b", module, re.I):
        problems.append(f"{MODULE}: the enum does not define the RBBM_SECVID_TRUST_CNTL offset "
                        f"0x{TRUST_CNTL:04x}")
    if not re.search(r"\bTrustNonSecure\s*=\s*0u\b", module):
        problems.append(f"{MODULE}: the enum does not define TrustNonSecure = 0u (a6xx_gpu.c:1447 "
                        f"writes zero, and any other value leaves the CP trusting host memory as secure)")
    if "io->write32(io->cookie,RbRbbmSecvidTrustCntl,TrustNonSecure)" not in trust:
        problems.append(f"{MODULE}: trustNonSecure() does not write RBBM_SECVID_TRUST_CNTL to the "
                        f"non-secure value")
    if "if(!io || !io->write32)return kIOReturnBadArgument;" not in trust:
        problems.append(f"{MODULE}: trustNonSecure() does not refuse a missing write32 before MMIO")
    # The service must reach it through the object it just started, and only once the CP is up.
    start = service.find("cp.run(&cp_io,&ring_,&cfg,&start_fence)")
    call = service.find("ring_status=cp.trustNonSecure(&cp_io);")
    attach = service.find("ring_status=irq_.attach(&cp_io);")
    if call < 0:
        problems.append(f"{SERVICE}: the service never takes the GPU out of secure mode")
    elif start < 0 or attach < 0 or not (start < call < attach):
        problems.append(f"{SERVICE}: the secure-mode write does not sit between the CP start and the "
                        f"interrupt attach")
    if service.count("cp.trustNonSecure(") != 1:
        problems.append(f"{SERVICE}: cp.trustNonSecure appears {service.count('cp.trustNonSecure(')} "
                        f"times, not once")
    # And the host test must pin the offset, the value and the refusal.
    if "peer.writes[0]==0x0f400 && peer.regs[0x0f400]==0" not in test:
        problems.append(f"{TEST}: the case does not pin the SECVID_TRUST_CNTL write")
    if "init.trustNonSecure(&no_write)==kIOReturnBadArgument" not in test:
        problems.append(f"{TEST}: the case does not pin the missing-write32 refusal")


def check_start_budget(header, service, problems):
    """The start gets Linux's budget, and it waits the way a6xx_cp_init() does."""
    if not re.search(r"\bNativeAdrenoCpStartTimeoutUs\s*=\s*1000000u\b", header):
        problems.append(f"{HEADER}: the start budget is not NativeAdrenoCpStartTimeoutUs = 1000000u "
                        f"(ADRENO_IDLE_TIMEOUT is one second, adreno_gpu.h:188)")
    if "NativeAdrenoCpStartTimeoutUs" not in service:
        problems.append(f"{SERVICE}: the CP start wait does not use the one-second budget")
    if re.search(r"ring_\.wait\(\s*start_fence\s*,\s*&clock\s*,\s*2000\s*,", service):
        problems.append(f"{SERVICE}: the CP start wait is still 2000 microseconds, which is shorter "
                        f"than a cold start's first packet")
    wait = service.find("ring_.wait(start_fence,&clock,")
    idle = service.find("ring_.idle(&clock,")
    trust = service.find("ring_status=cp.trustNonSecure(&cp_io);")
    if wait < 0:
        problems.append(f"{SERVICE}: the CP start is not waited on")
    elif idle < 0 or not (wait < idle):
        problems.append(f"{SERVICE}: the start is not followed by a6xx_idle's drain-and-idle "
                        f"(a6xx_gpu.c:1048-1049)")
    elif trust >= 0 and not (idle < trust):
        problems.append(f"{SERVICE}: the idle wait does not precede the secure-mode write")
    if service.count("ring_.idle(") != 1:
        problems.append(f"{SERVICE}: ring_.idle appears {service.count('ring_.idle(')} times in the "
                        f"start, not once")
    if "CP start never became visible" not in service:
        problems.append(f"{SERVICE}: a start that never became visible is not logged as such")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", default=str(ROOT))
    parser.add_argument("--soc", default=None, help="accepted and ignored")
    args = parser.parse_args()
    root = Path(args.repo).resolve()

    problems = []
    paths = {name: root / name for name in (MODULE, HEADER, TEST, SERVICE)}
    for name, path in paths.items():
        if not path.is_file():
            problems.append(f"{name}: missing")
    if problems:
        for problem in problems:
            print(f"FAIL: {problem}")
        return 1

    module = paths[MODULE].read_bytes().decode("utf-8")
    header = paths[HEADER].read_bytes().decode("utf-8")
    test = paths[TEST].read_bytes().decode("utf-8")
    service = paths[SERVICE].read_bytes().decode("utf-8")

    check_constants(module, problems)
    check_sequence(module, problems)
    check_test(test, problems)
    check_header(header, problems)
    check_secure_mode(module, service, test, problems)
    check_start_budget(header, service, problems)

    if problems:
        for problem in problems:
            print(f"FAIL: {problem}")
        print(f"check-cp-sqe-enable: {len(problems)} failure(s)")
        return 1
    print("ok: the a630's CP start programs CP_SQE_INSTR_BASE, enables the SQE with CP_SQE_CNTL = 1 "
          "the way a6xx_hw_init does (a6xx_gpu.c:1417) and only then submits CP_ME_INIT, leaves "
          "secure mode with RBBM_SECVID_TRUST_CNTL = 0 (0x0f400, the -ENODEV arm at a6xx_gpu.c:1447 "
          "that this port takes because it ships no zap shader) once the packet has completed and "
          "before the interrupt line is attached, waits with ADRENO_IDLE_TIMEOUT's one second rather "
          "than two milliseconds and then drains and idles the core the way a6xx_cp_init does "
          "(adreno_gpu.h:188, a6xx_gpu.c:1048-1049), while the a7xx sequence leaves both registers "
          "alone")
    return 0


if __name__ == "__main__":
    sys.exit(main())
