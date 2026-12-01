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
    if "peer.writes[8]==0x0808 && peer.regs[0x0808]==1" not in test:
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


def check_preamble(module, header, service, test, problems):
    """hw_init()'s register preamble before the ring: the a630 subset, and nothing an a630 lacks."""
    pre = body(module, "NativeAdrenoCpInit::preamble")
    if pre is None:
        problems.append(f"{MODULE}: no NativeAdrenoCpInit::preamble body")
        return
    if "IOReturn preamble(const NativeAdrenoRingIo *,uint32_t gmem_bytes);" not in header:
        problems.append(f"{HEADER}: the class does not declare the hw_init preamble")
    # Every offset the preamble uses is from a6xx.xml.h; a wrong one is a write to an unrelated block.
    offsets = {
        "RbRbbmSecvidTsbCntl": 0x0F803,
        "RbRbbmSecvidTsbTrustedBase": 0x0F800,
        "RbRbbmSecvidTsbTrustedSize": 0x0F802,
        "CpAddrModeCntl": 0x0842,
        "VscAddrModeCntl": 0x0C01,
        "GrasAddrModeCntl": 0x8601,
        "RbAddrModeCntl": 0x8E05,
        "PcAddrModeCntl": 0x9E01,
        "HlsqAddrModeCntl": 0xBE05,
        "VfdAddrModeCntl": 0xA601,
        "VpcAddrModeCntl": 0x9601,
        "UcheAddrModeCntl": 0x0E00,
        "SpAddrModeCntl": 0xAE01,
        "Tpl1AddrModeCntl": 0xB601,
        "RbRbbmSecvidTsbAddrModeCntl": 0x0F810,
        "UcheWriteRangeMax": 0x0E05,
        "UcheTrapBase": 0x0E09,
        "UcheWriteThruBase": 0x0E07,
        "UcheGmemRangeMin": 0x0E0B,
        "UcheGmemRangeMax": 0x0E0D,
        "UcheFilterCntl": 0x0E18,
        "UcheCacheWays": 0x0E17,
        "UcheClientPf": 0x0E19,
        "CpRoqThresholds1": 0x08C1,
        "CpRoqThresholds2": 0x08C2,
        "CpMemPoolSize": 0x08C3,
        "PcDbgEcoCntl": 0x9E00,
        "CpAhbCntl": 0x098D,
        "RbRbbmPerfctrCntl": 0x0500,
        "RbRbbmPerfctrGpuBusyMasked": 0x050B,
        "RbRbbmInterfaceHangIntCntl": 0x001F,
        "RbRbbmVbifClientQosCntl": 0x0010,
        "VbifGateOffWrreqEn": 0x302A,
    }
    for name, value in offsets.items():
        if not re.search(rf"\b{name}\s*=\s*0x0*{value:04x}\b", module, re.I):
            problems.append(f"{MODULE}: the enum does not define {name} = "
                            f"{'0x%05x' % value if value > 0xFFF else '0x%04x' % value} (a6xx.xml.h)")
    # The trusted range and the TSB are zeroed, because this port has no secure memory to carve out.
    for needle in ("RbRbbmSecvidTsbCntl,0u", "RbRbbmSecvidTsbTrustedBase,0u",
                   "RbRbbmSecvidTsbTrustedSize,0u"):
        if needle not in pre:
            problems.append(f"{MODULE}: the preamble does not zero {needle.split(',')[0]}")
    # Twelve blocks take 64-bit addressing; the table is the only place they are named.
    if "addr_mode[]={" not in pre.replace(" ", ""):
        problems.append(f"{MODULE}: the preamble does not walk an address-mode table")
    for name in ("CpAddrModeCntl", "VscAddrModeCntl", "GrasAddrModeCntl", "RbAddrModeCntl",
                 "PcAddrModeCntl", "HlsqAddrModeCntl", "VfdAddrModeCntl", "VpcAddrModeCntl",
                 "UcheAddrModeCntl", "SpAddrModeCntl", "Tpl1AddrModeCntl",
                 "RbRbbmSecvidTsbAddrModeCntl"):
        if pre.count(name) != 1:
            problems.append(f"{MODULE}: {name} appears {pre.count(name)} times in the preamble, not once")
    # The a630 arm of each family choice, and the GBIF halt it must not write.
    for needle, why in (
        ("RbRbbmVbifClientQosCntl,0x3u", "the a630 takes the VBIF QOS arm, not the GBIF one"),
        ("VbifGateOffWrreqEn,0x00000009u", "an a630 gates off write requests through VBIF"),
        ("RbRbbmPerfctrGpuBusyMasked,0xffffffffu", "every block counts toward the GPU-busy counter"),
        ("UcheFilterCntl,0x804u", "UCHE's filter control is the a6xx default"),
        ("UcheCacheWays,0x4u", "UCHE's cache ways are the a6xx default"),
        ("CpRoqThresholds2,0x010000c0u", "the a630 arm of the ROQ choice (a6xx_gpu.c:1294)"),
        ("CpRoqThresholds1,0x8040362cu", "the ROQ thresholds shared by a630..a650"),
        ("CpMemPoolSize,128u", "the mem pool is 128 entries on everything but an a610"),
        ("PcDbgEcoCntl,0x00180000u", "the a630 arm of the PC_DBG_ECO_CNTL choice (a6xx_gpu.c:1322)"),
        ("CpAhbCntl,0x1u", "the AHB default slave response must be ERROR"),
        ("RbRbbmPerfctrCntl,0x1u", "the performance counters must be on"),
        ("RbRbbmInterfaceHangIntCntl,(1u<<30)|0x1fffffu", "hang detection must be enabled"),
        ("UcheClientPf,1u", "UCHE's client prefetch is the a6xx default"),
    ):
        if needle not in pre:
            problems.append(f"{MODULE}: the preamble does not write {needle.split(',')[0]} "
                            f"({why})")
    if "0x3c45" in pre or "RbbmGbifHalt" in pre:
        problems.append(f"{MODULE}: the preamble writes the GBIF halt, and a6xx_has_gbif() answers "
                        f"false for an a630 (a6xx_gpu.h)")
    # The GMEM window follows the size it is given, and the argument is refused when zero.
    if not re.search(r"gmem_end\s*=\s*UINT64_C\(0x00100000\)\s*\+\s*gmem_bytes\s*-\s*1u", pre):
        problems.append(f"{MODULE}: the preamble does not place the GMEM window at 0x100000 and "
                        f"end it at gmem_bytes (a6xx_gpu.c:1278-1281)")
    if "UcheGmemRangeMax,uint32_t(gmem_end" not in pre:
        problems.append(f"{MODULE}: the GMEM window top is not the computed end")
    if "!gmem_bytes" not in pre:
        problems.append(f"{MODULE}: the preamble accepts a zero GMEM size")
    # The service runs it once, before the start, and the chip's GMEM size is stated there.
    pre_call = service.rfind("cp.preamble(&cp_io,")
    run_call = service.find("cp.run(&cp_io,&ring_,&cfg,&start_fence)")
    if pre_call < 0:
        problems.append(f"{SERVICE}: the service never runs the hw_init preamble")
    elif run_call < 0 or not (pre_call < run_call):
        problems.append(f"{SERVICE}: the preamble does not run before the CP start")
    if service.count("cp.preamble(&cp_io,") != 1:
        problems.append(f"{SERVICE}: the preamble runs {service.count('cp.preamble(&cp_io,')} "
                        f"times, not once before the start")
    if "cp.preamble(&cp_io,0x00100000u)" not in service:
        problems.append(f"{SERVICE}: the preamble is not given an a630's 1 MiB of GMEM "
                        f"(adreno_device.c's a630_info)")
    # And the host test pins the whole write list, both arms of the GMEM window and the refusals.
    for needle, why in (
        ("init.preamble(&io,0x00100000u)==kIOReturnSuccess", "the preamble case"),
        ("CHECK(peer.writes[0]==0x0f803 && peer.regs[0x0f803]==0)", "the TSB control write"),
        ("peer.writes[5+i]==addr_mode[i]", "the address-mode table walk"),
        ("for(uint32_t reg:peer.writes)CHECK(reg!=0x3c45 && reg!=0x0016);",
         "the GBIF halt omission"),
        ("peer.regs[0x0e0d]==0x001fffffu", "the 1 MiB GMEM window top"),
        ("peer.regs[0x9e00]==0x00180000u", "the a630 PC_DBG_ECO_CNTL value"),
        ("init.preamble(&io,0x00200000u)==kIOReturnSuccess && peer.regs[0x0e0d]==0x002fffffu",
         "the window following gmem"),
        ("init.preamble(&no_write,0x100000)==kIOReturnBadArgument", "the missing-write32 refusal"),
        ("init.preamble(&io,0)==kIOReturnBadArgument", "the zero-gmem refusal"),
    ):
        if needle not in test:
            problems.append(f"{TEST}: the {why} is not pinned")


def check_protect(module, header, service, test, problems):
    """a6xx_set_cp_protect(): the CP is confined to the register ranges the chip has."""
    protect = body(module, "NativeAdrenoCpInit::protect")
    if protect is None:
        problems.append(f"{MODULE}: no NativeAdrenoCpInit::protect body")
        return
    if "IOReturn protect(const NativeAdrenoRingIo *);" not in header:
        problems.append(f"{HEADER}: the class does not declare the CP protect write")
    for name, value in (("CpProtectCntl", "0x084f"), ("CpProtect0", "0x0850"),
                        ("CpProtectSlots", "32"), ("CpProtectWord", "0xbu")):
        if not re.search(rf"\b{name}\s*=\s*{re.escape(value)}\b", module):
            problems.append(f"{MODULE}: the enum does not define {name} = {value} (a6xx.xml.h)")
    # The control word: enable the ranges, fault on a violation, and let the last span run open.
    if "io->write32(io->cookie,CpProtectCntl,CpProtectWord)" not in protect:
        problems.append(f"{MODULE}: protect() does not write CP_PROTECT_CNTL before the ranges")
    if protect.find("CpProtectCntl,CpProtectWord") > protect.find("CpProtect0+slot"):
        problems.append(f"{MODULE}: the control word is written after the ranges it enables")
    # The loop stops one entry short and skips the entries that encode to nothing.
    if "for(uint32_t slot=0;slot+1u<CpProtectSlots;++slot)" not in protect:
        problems.append(f"{MODULE}: the range loop does not stop one entry short of the table "
                        f"(a6xx_gpu.c:938-941)")
    if "if(!ranges[slot])continue;" not in protect:
        problems.append(f"{MODULE}: the range loop writes the entries that encode to zero")
    if "CpProtect0+(CpProtectSlots-1u)" not in protect:
        problems.append(f"{MODULE}: the open-ended last range is not written into the last slot")
    # Every a630 range, in the order a6xx_gpu.c:738-771 lists them.
    expected = [
        0x13FC0000, 0x00140501, 0x0BD0050B, 0x8000050E, 0x80000510, 0x80000534,
        0x82080800, 0x802008A0, 0x809008AB, 0x02B808DE, 0x81340900, 0x89C8098D,
        0x80040E00, 0x80300E03, 0x830C3C00, 0x7FFC3CC4, 0x873C8630, 0x80008E00,
        0x80008E08, 0x807C8E50, 0x876C9624, 0x80049E70, 0x861C9E78, 0x873CA630,
        0x8000AE02, 0x8CBCAE50, 0x8000B604, 0x8004BE02, 0xDF7CBE20, 0xAFFCF000,
        0x7FFCFC00, 0x80011C00,
    ]
    start = protect.find("ranges[CpProtectSlots]={")
    if start < 0:
        problems.append(f"{MODULE}: protect() does not carry the a630 range table")
        return
    table = protect[start:protect.find("};", start)]
    found = [int(value, 16) for value in re.findall(r"0x([0-9a-fA-F]{8})u", table)]
    if found != expected:
        if len(found) != len(expected):
            problems.append(f"{MODULE}: the a630 table holds {len(found)} ranges, not {len(expected)}")
        else:
            for index, (got, want) in enumerate(zip(found, expected)):
                if got != want:
                    problems.append(f"{MODULE}: a630 range {index} encodes 0x{got:08x}, and "
                                    f"a6xx_gpu.c:738-771 lists 0x{want:08x}")
                    break
    # The last entry is the open-ended one: base 0x11c00 with no length.
    if ((expected[-1] & 0x7FFFFFFF) >> 18) & 0x3FFF or (expected[-1] & 0x3FFFF) != 0x11C00:
        problems.append(f"{MODULE}: the a630 table's last entry is not the infinite span")
    # The service runs it once, between the preamble and the start.
    protect_call = service.find("ring_status=cp.protect(&cp_io);")
    pre_call = service.rfind("cp.preamble(&cp_io,")
    run_call = service.find("cp.run(&cp_io,&ring_,&cfg,&start_fence)")
    if protect_call < 0:
        problems.append(f"{SERVICE}: the service never runs a6xx_set_cp_protect's ranges")
    elif pre_call < 0 or run_call < 0 or not (pre_call < protect_call < run_call):
        problems.append(f"{SERVICE}: the CP protect ranges do not sit between the hw_init preamble "
                        f"and the CP start")
    if service.count("cp.protect(") != 1:
        problems.append(f"{SERVICE}: cp.protect appears {service.count('cp.protect(')} times, not once")
    # And the host test pins the write list, the slot placement and the refusals.
    for needle, why in (
        ("init.protect(&io)==kIOReturnSuccess", "the protect case"),
        ("CHECK(peer.writes.size()==33)", "the one-word control and thirty-two ranges"),
        ("CHECK(peer.writes[0]==0x084f && peer.regs[0x084f]==0xbu)", "the CP_PROTECT_CNTL value"),
        ("CHECK(peer.writes[1+slot]==0x0850+slot && peer.regs[0x0850+slot]==ranges[slot])",
         "the range table walk"),
        ("CHECK((ranges[31]&0x3ffffu)==0x11c00u && (((ranges[31]&0x7fffffffu)>>18)&0x3fffu)==0)",
         "the open-ended last span"),
        ("init.protect(&no_write)==kIOReturnBadArgument && peer.writes.empty()",
         "the missing-write32 refusal"),
    ):
        if needle not in test:
            problems.append(f"{TEST}: the {why} is not pinned")


def check_ubwc(module, header, service, test, problems):
    """a6xx_set_ubwc_config(): an a630 keeps the defaults, and they are not the a650's."""
    ubwc = body(module, "NativeAdrenoCpInit::ubwc")
    if ubwc is None:
        problems.append(f"{MODULE}: no NativeAdrenoCpInit::ubwc body")
        return
    if "IOReturn ubwc(const NativeAdrenoRingIo *);" not in header:
        problems.append(f"{HEADER}: the class does not declare the UBWC configuration write")
    for name, value in (("RbNcModeCntl", "0x8e08"), ("Tpl1NcModeCntl", "0xb604"),
                        ("SpNcModeCntl", "0xae02"), ("UcheModeCntl", "0x0e01"),
                        ("UbwcHbbLoA630", "2u"), ("UbwcHbbLoShift", "1u"),
                        ("UbwcUcheHbbLoShift", "21u")):
        if not re.search(rf"\b{name}\s*=\s*{re.escape(value)}\b", module):
            problems.append(f"{MODULE}: the enum does not define {name} = {value} (a6xx.xml.h, "
                            f"a6xx_gpu.c:1009-1020)")
    # hbb_lo reaches three blocks at bit 1 and UCHE at bit 21, and nothing else is set on an a630.
    if "const uint32_t nc_mode=UbwcHbbLoA630<<UbwcHbbLoShift;" not in ubwc:
        problems.append(f"{MODULE}: ubwc() does not build hbb_lo << 1 as the shared mode word")
    for reg in ("RbNcModeCntl", "Tpl1NcModeCntl", "SpNcModeCntl"):
        if f"io->write32(io->cookie,{reg},nc_mode)" not in ubwc:
            problems.append(f"{MODULE}: ubwc() does not write hbb_lo << 1 into {reg} (a6xx_gpu.c:1009-1018)")
    if "io->write32(io->cookie,UcheModeCntl,UbwcHbbLoA630<<UbwcUcheHbbLoShift)" not in ubwc:
        problems.append(f"{MODULE}: ubwc() does not write hbb_lo << 21 into UCHE_MODE_CNTL "
                        f"(a6xx_gpu.c:1020)")
    # The order is the function's: RB, TPL1, SP, then UCHE.
    order = [ubwc.find(f"io->write32(io->cookie,{reg},")
             for reg in ("RbNcModeCntl", "Tpl1NcModeCntl", "SpNcModeCntl", "UcheModeCntl")]
    if -1 in order or order != sorted(order):
        problems.append(f"{MODULE}: ubwc() does not write RB, TPL1, SP and UCHE in that order "
                        f"(a6xx_gpu.c:1009-1020)")
    # None of the other families' arms may appear: those values belong to a610/a640/a650/a660/a690/7c3.
    for literal in ("0x1eu", "0x3eu", "0x16u", "0x400000u"):
        if literal in ubwc:
            problems.append(f"{MODULE}: ubwc() carries the {literal} another family would write, and an "
                            f"a630 sets nothing but hbb_lo")
    # The service runs it once, after the protect ranges and before the start.
    ubwc_call = service.find("ring_status=cp.ubwc(&cp_io);")
    protect_call = service.find("ring_status=cp.protect(&cp_io);")
    run_call = service.find("cp.run(&cp_io,&ring_,&cfg,&start_fence)")
    if ubwc_call < 0:
        problems.append(f"{SERVICE}: the service never runs a6xx_set_ubwc_config")
    elif protect_call < 0 or run_call < 0 or not (protect_call < ubwc_call < run_call):
        problems.append(f"{SERVICE}: the UBWC configuration does not sit between the CP protect "
                        f"ranges and the CP start (a6xx_gpu.c:1333)")
    if service.count("cp.ubwc(") != 1:
        problems.append(f"{SERVICE}: cp.ubwc appears {service.count('cp.ubwc(')} times, not once")
    # And the host test pins the four writes and the refusal.
    for needle, why in (
        ("CHECK(init.ubwc(&io)==kIOReturnSuccess)", "UBWC case"),
        ("CHECK(peer.writes.size()==4)", "four UBWC writes"),
        ("CHECK(peer.writes[0]==0x8e08 && peer.regs[0x8e08]==0x4)", "RB_NC_MODE_CNTL value"),
        ("CHECK(peer.writes[3]==0x0e01 && peer.regs[0x0e01]==0x400000)",
         "UCHE_MODE_CNTL value, which carries hbb_lo at bit 21"),
        ("init.ubwc(&no_write)==kIOReturnBadArgument && peer.writes.empty()",
         "missing-write32 refusal"),
    ):
        if needle not in test:
            problems.append(f"{TEST}: the {why} is not pinned")


HWCG_A630 = [
    (0x00b0, 0x22222222, 'RBBM_CLOCK_CNTL_SP0'),
    (0x00b1, 0x22222222, 'RBBM_CLOCK_CNTL_SP1'),
    (0x00b2, 0x22222222, 'RBBM_CLOCK_CNTL_SP2'),
    (0x00b3, 0x22222222, 'RBBM_CLOCK_CNTL_SP3'),
    (0x00b4, 0x02022220, 'RBBM_CLOCK_CNTL2_SP0'),
    (0x00b5, 0x02022220, 'RBBM_CLOCK_CNTL2_SP1'),
    (0x00b6, 0x02022220, 'RBBM_CLOCK_CNTL2_SP2'),
    (0x00b7, 0x02022220, 'RBBM_CLOCK_CNTL2_SP3'),
    (0x00b8, 0x00000080, 'RBBM_CLOCK_DELAY_SP0'),
    (0x00b9, 0x00000080, 'RBBM_CLOCK_DELAY_SP1'),
    (0x00ba, 0x00000080, 'RBBM_CLOCK_DELAY_SP2'),
    (0x00bb, 0x00000080, 'RBBM_CLOCK_DELAY_SP3'),
    (0x00bc, 0x0000f3cf, 'RBBM_CLOCK_HYST_SP0'),
    (0x00bd, 0x0000f3cf, 'RBBM_CLOCK_HYST_SP1'),
    (0x00be, 0x0000f3cf, 'RBBM_CLOCK_HYST_SP2'),
    (0x00bf, 0x0000f3cf, 'RBBM_CLOCK_HYST_SP3'),
    (0x00c0, 0x02222222, 'RBBM_CLOCK_CNTL_TP0'),
    (0x00c1, 0x02222222, 'RBBM_CLOCK_CNTL_TP1'),
    (0x00c2, 0x02222222, 'RBBM_CLOCK_CNTL_TP2'),
    (0x00c3, 0x02222222, 'RBBM_CLOCK_CNTL_TP3'),
    (0x00c4, 0x22222222, 'RBBM_CLOCK_CNTL2_TP0'),
    (0x00c5, 0x22222222, 'RBBM_CLOCK_CNTL2_TP1'),
    (0x00c6, 0x22222222, 'RBBM_CLOCK_CNTL2_TP2'),
    (0x00c7, 0x22222222, 'RBBM_CLOCK_CNTL2_TP3'),
    (0x00c8, 0x22222222, 'RBBM_CLOCK_CNTL3_TP0'),
    (0x00c9, 0x22222222, 'RBBM_CLOCK_CNTL3_TP1'),
    (0x00ca, 0x22222222, 'RBBM_CLOCK_CNTL3_TP2'),
    (0x00cb, 0x22222222, 'RBBM_CLOCK_CNTL3_TP3'),
    (0x00cc, 0x00022222, 'RBBM_CLOCK_CNTL4_TP0'),
    (0x00cd, 0x00022222, 'RBBM_CLOCK_CNTL4_TP1'),
    (0x00ce, 0x00022222, 'RBBM_CLOCK_CNTL4_TP2'),
    (0x00cf, 0x00022222, 'RBBM_CLOCK_CNTL4_TP3'),
    (0x00e0, 0x77777777, 'RBBM_CLOCK_HYST_TP0'),
    (0x00e1, 0x77777777, 'RBBM_CLOCK_HYST_TP1'),
    (0x00e2, 0x77777777, 'RBBM_CLOCK_HYST_TP2'),
    (0x00e3, 0x77777777, 'RBBM_CLOCK_HYST_TP3'),
    (0x00e4, 0x77777777, 'RBBM_CLOCK_HYST2_TP0'),
    (0x00e5, 0x77777777, 'RBBM_CLOCK_HYST2_TP1'),
    (0x00e6, 0x77777777, 'RBBM_CLOCK_HYST2_TP2'),
    (0x00e7, 0x77777777, 'RBBM_CLOCK_HYST2_TP3'),
    (0x00e8, 0x77777777, 'RBBM_CLOCK_HYST3_TP0'),
    (0x00e9, 0x77777777, 'RBBM_CLOCK_HYST3_TP1'),
    (0x00ea, 0x77777777, 'RBBM_CLOCK_HYST3_TP2'),
    (0x00eb, 0x77777777, 'RBBM_CLOCK_HYST3_TP3'),
    (0x00ec, 0x00077777, 'RBBM_CLOCK_HYST4_TP0'),
    (0x00ed, 0x00077777, 'RBBM_CLOCK_HYST4_TP1'),
    (0x00ee, 0x00077777, 'RBBM_CLOCK_HYST4_TP2'),
    (0x00ef, 0x00077777, 'RBBM_CLOCK_HYST4_TP3'),
    (0x00d0, 0x11111111, 'RBBM_CLOCK_DELAY_TP0'),
    (0x00d1, 0x11111111, 'RBBM_CLOCK_DELAY_TP1'),
    (0x00d2, 0x11111111, 'RBBM_CLOCK_DELAY_TP2'),
    (0x00d3, 0x11111111, 'RBBM_CLOCK_DELAY_TP3'),
    (0x00d4, 0x11111111, 'RBBM_CLOCK_DELAY2_TP0'),
    (0x00d5, 0x11111111, 'RBBM_CLOCK_DELAY2_TP1'),
    (0x00d6, 0x11111111, 'RBBM_CLOCK_DELAY2_TP2'),
    (0x00d7, 0x11111111, 'RBBM_CLOCK_DELAY2_TP3'),
    (0x00d8, 0x11111111, 'RBBM_CLOCK_DELAY3_TP0'),
    (0x00d9, 0x11111111, 'RBBM_CLOCK_DELAY3_TP1'),
    (0x00da, 0x11111111, 'RBBM_CLOCK_DELAY3_TP2'),
    (0x00db, 0x11111111, 'RBBM_CLOCK_DELAY3_TP3'),
    (0x00dc, 0x00011111, 'RBBM_CLOCK_DELAY4_TP0'),
    (0x00dd, 0x00011111, 'RBBM_CLOCK_DELAY4_TP1'),
    (0x00de, 0x00011111, 'RBBM_CLOCK_DELAY4_TP2'),
    (0x00df, 0x00011111, 'RBBM_CLOCK_DELAY4_TP3'),
    (0x010b, 0x22222222, 'RBBM_CLOCK_CNTL_UCHE'),
    (0x010c, 0x22222222, 'RBBM_CLOCK_CNTL2_UCHE'),
    (0x010d, 0x22222222, 'RBBM_CLOCK_CNTL3_UCHE'),
    (0x010e, 0x00222222, 'RBBM_CLOCK_CNTL4_UCHE'),
    (0x0110, 0x00000004, 'RBBM_CLOCK_HYST_UCHE'),
    (0x010f, 0x00000002, 'RBBM_CLOCK_DELAY_UCHE'),
    (0x00f0, 0x22222222, 'RBBM_CLOCK_CNTL_RB0'),
    (0x00f1, 0x22222222, 'RBBM_CLOCK_CNTL_RB1'),
    (0x00f2, 0x22222222, 'RBBM_CLOCK_CNTL_RB2'),
    (0x00f3, 0x22222222, 'RBBM_CLOCK_CNTL_RB3'),
    (0x00f4, 0x00002222, 'RBBM_CLOCK_CNTL2_RB0'),
    (0x00f5, 0x00002222, 'RBBM_CLOCK_CNTL2_RB1'),
    (0x00f6, 0x00002222, 'RBBM_CLOCK_CNTL2_RB2'),
    (0x00f7, 0x00002222, 'RBBM_CLOCK_CNTL2_RB3'),
    (0x00f8, 0x00002220, 'RBBM_CLOCK_CNTL_CCU0'),
    (0x00f9, 0x00002220, 'RBBM_CLOCK_CNTL_CCU1'),
    (0x00fa, 0x00002220, 'RBBM_CLOCK_CNTL_CCU2'),
    (0x00fb, 0x00002220, 'RBBM_CLOCK_CNTL_CCU3'),
    (0x0100, 0x00040f00, 'RBBM_CLOCK_HYST_RB_CCU0'),
    (0x0101, 0x00040f00, 'RBBM_CLOCK_HYST_RB_CCU1'),
    (0x0102, 0x00040f00, 'RBBM_CLOCK_HYST_RB_CCU2'),
    (0x0103, 0x00040f00, 'RBBM_CLOCK_HYST_RB_CCU3'),
    (0x0104, 0x05022022, 'RBBM_CLOCK_CNTL_RAC'),
    (0x0105, 0x00005555, 'RBBM_CLOCK_CNTL2_RAC'),
    (0x0106, 0x00000011, 'RBBM_CLOCK_DELAY_RAC'),
    (0x0107, 0x00445044, 'RBBM_CLOCK_HYST_RAC'),
    (0x0108, 0x04222222, 'RBBM_CLOCK_CNTL_TSE_RAS_RBBM'),
    (0x0114, 0x00222222, 'RBBM_CLOCK_MODE_GPC'),
    (0x0111, 0x00002222, 'RBBM_CLOCK_MODE_VFD'),
    (0x010a, 0x00000000, 'RBBM_CLOCK_HYST_TSE_RAS_RBBM'),
    (0x0116, 0x04104004, 'RBBM_CLOCK_HYST_GPC'),
    (0x0113, 0x00000000, 'RBBM_CLOCK_HYST_VFD'),
    (0x011c, 0x00000000, 'RBBM_CLOCK_DELAY_HLSQ'),
    (0x0109, 0x00004000, 'RBBM_CLOCK_DELAY_TSE_RAS_RBBM'),
    (0x0115, 0x00000200, 'RBBM_CLOCK_DELAY_GPC'),
    (0x0112, 0x00002222, 'RBBM_CLOCK_DELAY_VFD'),
    (0x0117, 0x00000002, 'RBBM_CLOCK_DELAY_HLSQ_2'),
    (0x011b, 0x00002222, 'RBBM_CLOCK_MODE_HLSQ'),
    (0x0118, 0x00000222, 'RBBM_CLOCK_CNTL_GMU_GX'),
    (0x0119, 0x00000111, 'RBBM_CLOCK_DELAY_GMU_GX'),
    (0x011a, 0x00000555, 'RBBM_CLOCK_HYST_GMU_GX'),
]


def check_hwcg(module, header, service, test, problems):
    """a6xx_set_hwcg(): the a630's 105 registers, between a SP-clock drop and raise, RBBM_CLOCK_CNTL last."""
    hwcg = body(module, "NativeAdrenoCpInit::hwcg")
    if hwcg is None:
        problems.append(MODULE + ": no NativeAdrenoCpInit::hwcg body")
        return
    if "IOReturn hwcg(const NativeAdrenoRingIo *,const NativeAdrenoCpInitGmu *);" not in header:
        problems.append(HEADER + ": hwcg is not declared with both windows")
    if "struct NativeAdrenoCpInitGmu {" not in header:
        problems.append(HEADER + ": the GMU window adapter is not declared")

    for name, value in (
        ("RbRbbmClockCntl = 0xae,", "the clock-control register"),
        ("GpuGmuGxSptpracClockControlBytes = 0x80 * 4u,", "the SP-clock register's byte offset"),
        ("ClockCntlOnA630 = 0x8aa8aa02,", "the a630's clock-control word"),
        ("SptpracClockMask = 1u,", "the SP-clock bit"),
        ("HwcgRows = 105,", "the a630 table's length"),
    ):
        if name not in module:
            problems.append(MODULE + ": the enum does not define " + name.split(" =")[0] + " (" + value + ")")

    match = re.search(r"hwcg_a630\[HwcgRows\]\s*=\s*\{(.*?)\n\};", module, re.S)
    if not match:
        problems.append(MODULE + ": the hwcg_a630 table is missing")
    else:
        found = re.findall(r"\{0x([0-9a-f]{4}),0x([0-9a-f]{8})u\}", match.group(1))
        if len(found) != len(HWCG_A630):
            problems.append(MODULE + ": the table has %d rows, an a630's has %d"
                            % (len(found), len(HWCG_A630)))
        else:
            for index, ((got_off, got_val), (want_off, want_val, name)) in enumerate(
                    zip(found, HWCG_A630)):
                if int(got_off, 16) != want_off or int(got_val, 16) != want_val:
                    problems.append(
                        MODULE + ": row %d is 0x%s,0x%s, a630_hwcg has 0x%04x,0x%08x (%s)"
                        % (index, got_off, got_val, want_off, want_val, name))
                    break

    order = [
        ("io->read32(io->cookie,RbRbbmClockCntl,&cntl)", "the clock-control read"),
        ("if(cntl==ClockCntlOnA630)return kIOReturnSuccess;", "the already-on early return"),
        ("sptprac&~SptpracClockMask", "the SP-clock drop"),
        ("for(uint32_t row=0;row<HwcgRows;++row)", "the table walk"),
        ("sptprac|SptpracClockMask", "the SP-clock raise"),
        ("io->write32(io->cookie,RbRbbmClockCntl,ClockCntlOnA630)", "the final clock-control write"),
    ]
    positions = []
    for needle, why in order:
        at = hwcg.find(needle)
        if at < 0:
            problems.append(MODULE + ": hwcg has no " + why + " (" + needle + ")")
        positions.append(at)
    if all(at >= 0 for at in positions) and positions != sorted(positions):
        problems.append(MODULE + ": hwcg runs its steps out of order "
                        "(read, early return, drop, walk, raise, final write)")
    if "row<105" in hwcg:
        problems.append(MODULE + ": hwcg walks the table by a literal instead of HwcgRows")
    if "!gmu->write32" not in hwcg:
        problems.append(MODULE + ": hwcg does not refuse a missing GMU window")

    if service.count("cp.hwcg(") != 1:
        problems.append(SERVICE + ": the clock-gating step runs %d times, not once"
                        % service.count("cp.hwcg("))
    else:
        at = service.find("cp.hwcg(")
        protect_at = service.find("cp.protect(")
        run_at = service.find("cp.run(")
        if not (0 <= at < protect_at < run_at):
            problems.append(SERVICE + ": hwcg does not run between the preamble and the CP ranges")
        window = service[max(0, at - 1800):at]
        if "ShengGmuCore" not in window:
            problems.append(SERVICE + ": the SP-clock window is not the GMU core window")

    for needle, why in (
        ("NativeAdrenoCpInitGmu gmu_io{&gmu,gmu_read32,gmu_write32};", "the GMU peer"),
        ("CHECK(init.hwcg(&io,&gmu_io)==kIOReturnSuccess)", "the success path"),
        ("CHECK(peer.writes.size()==106)", "the 105 rows plus the clock-control write"),
        ("CHECK(gmu.writes.size()==2)", "the drop and the raise"),
        ("CHECK(peer.writes[105]==0xae && peer.regs[0xae]==0x8aa8aa02u)", "the final word"),
        ("peer.regs[0xae]=0x8aa8aa02u;", "the already-on case"),
        ("CHECK(init.hwcg(&io,nullptr)==kIOReturnBadArgument)", "the missing-window refusal"),
    ):
        if needle not in test:
            problems.append(TEST + ": the " + why + " is not pinned")


def check_counters(module, header, service, test, problems):
    """hw_init()'s counter writes: CP0 always-count, and the GMU's CX busy counter enabled."""
    counters = body(module, "NativeAdrenoCpInit::counters")
    if counters is None:
        problems.append(MODULE + ": no NativeAdrenoCpInit::counters body")
        return
    if "IOReturn counters(const NativeAdrenoRingIo *,const NativeAdrenoCpInitGmu *);" not in header:
        problems.append(HEADER + ": counters is not declared with both windows")

    for name, value, why in (
        ("CpPerfctrCpSel0 = 0x08d0,", "the CP0 select register", "CP_PERFCTR_CP_SEL(0) is 0x08d0"),
        ("PerfCpAlwaysCount = 0u,", "the always-count selector", "PERF_CP_ALWAYS_COUNT is 0"),
        ("GpuGmuAoGpuCxBusyMaskBytes = 0x930e * 4u,", "the busy-mask byte offset",
         "GPU_GMU_AO_GPU_CX_BUSY_MASK is GMU dword 0x930e"),
        ("GpuGmuCxBusyMask = 0xff000000u,", "the busy mask", "hw_init writes 0xff000000"),
        ("GmuCxPowerCounterSelect0Bytes = 0x5041 * 4u,", "the select byte offset",
         "GMU_CX_GMU_POWER_COUNTER_SELECT_0 is GMU dword 0x5041"),
        ("GmuCxPowerCounterSelectMask = 0xffu,", "the select mask", "the rmw keeps the low byte"),
        ("GmuCxPowerCounterBusyBit = 1u << 5,", "the busy-tick bit", "BIT(5) selects busy ticks"),
        ("GmuCxPowerCounterEnableBytes = 0x5040 * 4u,", "the enable byte offset",
         "GMU_CX_GMU_POWER_COUNTER_ENABLE is GMU dword 0x5040"),
        ("GmuCxPowerCounterEnable = 1u,", "the enable value", "hw_init writes 1"),
    ):
        if name not in module:
            problems.append(MODULE + ": the enum does not define " + name.split(" =")[0]
                            + " (" + why + "; " + value + ")")

    order = [
        ("io->write32(io->cookie,CpPerfctrCpSel0,PerfCpAlwaysCount)",
         "the CP0 always-count select"),
        ("gmu->write32(gmu->cookie,GpuGmuAoGpuCxBusyMaskBytes,GpuGmuCxBusyMask)",
         "the busy mask"),
        ("gmu->read32(gmu->cookie,GmuCxPowerCounterSelect0Bytes,&select)",
         "the select read"),
        ("(select&~GmuCxPowerCounterSelectMask)|GmuCxPowerCounterBusyBit",
         "the masked select write"),
        ("gmu->write32(gmu->cookie,GmuCxPowerCounterEnableBytes,GmuCxPowerCounterEnable)",
         "the counter enable"),
    ]
    positions = []
    for needle, why in order:
        at = counters.find(needle)
        if at < 0:
            problems.append(MODULE + ": counters has no " + why + " (" + needle + ")")
        positions.append(at)
    if all(at >= 0 for at in positions) and positions != sorted(positions):
        problems.append(MODULE + ": counters runs its steps out of order "
                        "(CP0 select, busy mask, select read, masked select write, enable)")
    if "!gmu->read32" not in counters:
        problems.append(MODULE + ": counters does not refuse a missing GMU window")
    if "select&~GmuCxPowerCounterSelectMask" not in counters:
        problems.append(MODULE + ": the select register is written without the 0xff mask, "
                        "so the counter source bits are cleared instead of replaced")

    if service.count("cp.counters(") != 1:
        problems.append(SERVICE + ": the counter step runs %d times, not once"
                        % service.count("cp.counters("))
    else:
        at = service.find("cp.counters(")
        ubwc_at = service.find("cp.ubwc(")
        run_at = service.find("cp.run(")
        if not (0 <= ubwc_at < at < run_at):
            problems.append(SERVICE + ": counters does not run after the decode parameters "
                            "and before the command stream")
        window = service[max(0, at - 1800):at]
        if "ShengGmuCore" not in window:
            problems.append(SERVICE + ": the counter window is not the GMU core window")

    for needle, why in (
        ("CHECK(init.counters(&io,&gmu_io)==kIOReturnSuccess)", "the success path"),
        ("CHECK(peer.writes[0]==0x08d0 && peer.regs[0x08d0]==0)", "the CP0 select"),
        ("CHECK(gmu.writes.size()==3)", "the busy mask, the select and the enable"),
        ("CHECK(gmu.writes[0]==0x24c38 && gmu.regs[0x930e]==0xff000000u)",
         "the busy mask at 0x930e * 4"),
        ("CHECK(gmu.writes[1]==0x14104 && gmu.regs[0x5041]==0x0000ff20u)",
         "the masked select keeping the high byte"),
        ("CHECK(gmu.writes[2]==0x14100 && gmu.regs[0x5040]==1u)", "the enable"),
        ("CHECK(init.counters(&io,nullptr)==kIOReturnBadArgument)", "the missing-window refusal"),
    ):
        if needle not in test:
            problems.append(TEST + ": the " + why + " is not pinned")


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
    check_preamble(module, header, service, test, problems)
    check_protect(module, header, service, test, problems)
    check_ubwc(module, header, service, test, problems)
    check_hwcg(module, header, service, test, problems)
    check_counters(module, header, service, test, problems)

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
          "(adreno_gpu.h:188, a6xx_gpu.c:1048-1049), configures the chip the way hw_init() does "
          "before any of that (the trusted range zeroed, twelve blocks on 64-bit addressing, the a630 "
          "arm of every family choice and no GBIF halt, because a6xx_has_gbif() answers false for an "
          "a630), and confines the CP to the register ranges the chip has with the CP_PROTECT control "
          "word and thirty-two a630 entries a6xx_set_cp_protect writes (a6xx_gpu.c:900-945), "
          "while the a7xx sequence leaves both registers alone, and takes an a630's UBWC parameters "
          "rather than the a650 family's (hbb_lo = 2, so RB, TPL1 and SP receive 0x4 and UCHE receives "
          "0x400000; a6xx_gpu.c:947-1021), and gates the blocks' clocks the way an a630 does "
          "-- the chip's 105 registers written between a SP-clock drop and raise on "
          "the GMU core window, with RBBM_CLOCK_CNTL = 0x8aa8aa02 last and nothing "
          "written when the gates are already on (a6xx_gpu.c:698-735), and counts the "
          "cycles hw_init() counts -- CP0 selected for always-count and the GMU's CX "
          "power counter pointed at its busy mask and enabled through the GMU core "
          "window, with the select register masked rather than overwritten "
          "(a6xx_gpu.c:1330-1331, 1358-1363)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
