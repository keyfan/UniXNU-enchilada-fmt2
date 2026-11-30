#!/usr/bin/env python3
"""Check that the GPU context is built and that the CP is told which chip it is.

Two independent defects made the command processor unreachable on this board:

  * NativeAdrenoCpInitConfig.generation was a literal 0 at both construction sites. A zero is
    not "unset" -- NativeAdrenoCpInit reads it as "not a6xx", i.e. the a7xx sequence, so an
    a630 would be sent CP_THREAD_CONTROL plus a 7-word CP_ME_INIT and a power-up register list
    where a6xx_cp_init() sends one 8-word CP_ME_INIT and no list at all.
  * gpu_context_ready_ was declared, read once, and never set, so the ring/SQE/CP branch was
    dead code: every boot stopped at "the GPU context (iommus 0/1) is not built". The ring,
    the SQE and the power-up list are read by the CP through the GPU's own SMMU streams
    (iommus = <&adreno_smmu 0>), not the GMU's (iommus = <&adreno_smmu 5>), so they belong in
    a second address space that nobody built.

This check holds the join to both halves: the chip id reaching the packet builder, and the GPU
context's buffers supplying the four fixed addresses the ring and the CP use.
"""
import argparse
import io
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DRIVER = ROOT / "drivers" / "Adreno650"

CHIP_ID = 0x06030001
GENERATION_RULE = r"\(chip_id >> 24\) == 6u \? 6u : 7u"
GPU_STREAM_SID = 0
BUFFER_ORDER = (("sqe_iova", 0), ("ring_iova", 1), ("fence_iova", 2), ("pwrup_iova", 3))


def read(path, problems):
    try:
        return io.open(path, encoding="utf-8").read()
    except OSError as error:
        problems.append("%s: %s" % (path.name, error))
        return ""


def mask_comments(text):
    """Blank comments, keeping every offset so slices still line up."""
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                out.append(" ")
                i += 1
        elif c == "/" and i + 1 < n and text[i + 1] == "*":
            out.append("  ")
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                out.append("\n" if text[i] == "\n" else " ")
                i += 1
            out.append("  ")
            i += 2
        else:
            out.append(c)
            i += 1
    return "".join(out)


def body(text, signature):
    """The braced body of the first definition whose text starts with `signature`."""
    start = text.find(signature)
    if start < 0:
        return ""
    brace = text.find("{", start)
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


def check_generation(header, problems):
    if not re.search(GENERATION_RULE, header):
        problems.append("ShengGmuGeneration.h: the chip id is not decoded as major 6 -> 6, else 7")
    if "ShengGmuIsA6xx" not in header:
        problems.append("ShengGmuGeneration.h: no ShengGmuIsA6xx() for callers that only ask yes/no")
    if "NativeAdrenoCpInitConfig" not in header and "generation" not in header:
        problems.append("ShengGmuGeneration.h: does not say what a zero generation means")


def check_gpu_config(header, problems):
    if not re.search(r"uint32_t\s+chip_id\s*;", header):
        problems.append("NativeAdrenoGpu.h: NativeAdrenoGpuConfig has no chip_id")


def check_gpu(impl, problems):
    if "ShengGmuCoreGeneration(config->chip_id)" not in impl:
        problems.append("NativeAdrenoGpu.cpp: does not derive the generation from config->chip_id")
    setter = impl.find("ring_.setGeneration(generation)")
    attach = impl.find("ring_.attach(")
    if setter < 0:
        problems.append("NativeAdrenoGpu.cpp: never calls ring_.setGeneration(generation)")
    elif attach < 0 or setter > attach:
        problems.append("NativeAdrenoGpu.cpp: setGeneration() runs after attach(), where it is refused")
    if not re.search(r"generation\s*!=\s*6\s*&&\s*!config->pwrup_reglist_iova", impl):
        problems.append("NativeAdrenoGpu.cpp: requires a power-up list even on an a6xx")
    if not re.search(r"NativeAdrenoCpInitConfig\s+cp\s*\{[^}]*generation\s*\}", impl):
        problems.append("NativeAdrenoGpu.cpp: the CP config does not carry the generation")


def check_join(service, problems):
    if '#include "NativeAdrenoGpuContext.h"' not in service:
        problems.append("NativeAdrenoService.cpp: does not include NativeAdrenoGpuContext.h")
    if '#include "ShengGmuGeneration.h"' not in service:
        problems.append("NativeAdrenoService.cpp: does not include ShengGmuGeneration.h")

    if not re.search(r"NativeAdrenoGpuContextBringupRoutes\(", service):
        problems.append("NativeAdrenoService.cpp: never builds the GPU context")
    if not re.search(r"gpu_sids\[1\]\s*=\s*\{\s*%du\s*\}" % GPU_STREAM_SID, service):
        problems.append(
            "NativeAdrenoService.cpp: the GPU context is not routed to the GPU's own stream "
            "(iommus 0); reusing gpu-sid would hand the CP the firmware's context"
        )
    if "NativeAdrenoGpuContextBuffers(buffers)" not in service:
        problems.append("NativeAdrenoService.cpp: never asks the GPU context for its buffers")

    for name, index in BUFFER_ORDER:
        if not re.search(r"%s\s*=\s*buffers\[%d\]\.iova\s*;" % (name, index), service):
            problems.append(
                "NativeAdrenoService.cpp: %s is not taken from buffers[%d] (sqe, ring, memptrs, pwrup)"
                % (name, index)
            )

    if not re.search(r"gpu_context_ready_\s*=\s*true\s*;", service):
        problems.append("NativeAdrenoService.cpp: never sets gpu_context_ready_, so the ring branch is dead")

    if "NativeAdrenoGpuContextVm()" not in service:
        problems.append(
            "NativeAdrenoService.cpp: the ring's mappings still use the GMU context's VM; the CP reads "
            "them through the GPU's streams"
        )
    for pattern in (r"vm_\.map\(&ring_mem_", r"vm_\.map\(&fence_mem_", r"vm_\.map\(&sqe_mem_",
                    r"vm_\.map\(&pwrup_mem_"):
        if re.search(pattern, service):
            problems.append("NativeAdrenoService.cpp: still maps a CP buffer into the GMU context (%s)" % pattern)
    if re.search(r"execbuf_->attach\(&vm_", service):
        problems.append("NativeAdrenoService.cpp: the submit still attaches to the GMU context's VM")

    setter = service.find("ring_.setGeneration(generation)")
    attach = service.find("ring_.attach(")
    if setter < 0:
        problems.append("NativeAdrenoService.cpp: never calls ring_.setGeneration(generation)")
    elif attach < 0 or setter > attach:
        problems.append("NativeAdrenoService.cpp: setGeneration() runs after attach()")

    if not re.search(r"NativeAdrenoCpInitConfig\s+cfg\s*\{[^}]*,\s*generation\s*\}", service):
        problems.append("NativeAdrenoService.cpp: the CP config does not carry the generation")

    for call in ("NativeAdrenoPwrupList::buildA740(", "pwrup_mem_.publishForDevice("):
        index = service.find(call)
        if index < 0:
            continue
        window = service[max(0, index - 200) : index]
        if "generation!=6" not in window:
            problems.append(
                "NativeAdrenoService.cpp: %s runs on an a6xx, which takes no power-up list" % call
            )

    generation = service.find("ShengGmuCoreGeneration(SHENG_GMU_VOTES_CHIP_ID)")
    if generation < 0:
        problems.append("NativeAdrenoService.cpp: never derives the generation from the chip id")


def check_votes(header, problems):
    """The chip id the generation comes from must be the one the votes were built for."""
    if not re.search(r"SHENG_GMU_VOTES_CHIP_ID\s+SDM845_GMU_CHIP_ID", header):
        problems.append("ShengGmuVotesSource.h: SHENG_GMU_VOTES_CHIP_ID is not the board's chip id")
    gmu = read(ROOT / "package" / "Sdm845Gmu.h", problems)
    if not re.search(r"SDM845_GMU_CHIP_ID\s+0x%08Xu" % CHIP_ID, gmu):
        problems.append("package/Sdm845Gmu.h: SDM845_GMU_CHIP_ID is not 0x%08x" % CHIP_ID)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--driver", default=str(DRIVER))
    parser.add_argument("--soc", default=str(ROOT.parent / "UniXNU-sdm845-common"))
    parser.parse_args()

    problems = []
    header = read(DRIVER / "ShengGmuGeneration.h", problems)
    gpu_header = read(DRIVER / "NativeAdrenoGpu.h", problems)
    gpu_impl = read(DRIVER / "NativeAdrenoGpu.cpp", problems)
    service = read(DRIVER / "NativeAdrenoService.cpp", problems)
    votes = read(DRIVER / "ShengGmuVotesSource.h", problems)

    check_generation(header, problems)
    check_gpu_config(gpu_header, problems)
    check_gpu(mask_comments(gpu_impl), problems)
    check_join(mask_comments(service), problems)
    check_votes(votes, problems)

    if problems:
        for problem in problems:
            print("FAIL: %s" % problem)
        return 1
    print(
        "ok: the chip id decides the CP sequence (major 6 -> the 8-word a6xx CP_ME_INIT with no "
        "power-up list, anything else the a7xx one), both construction sites carry it, and the "
        "GPU context is built on the GPU's own stream (iommus 0) with its buffers supplying the "
        "SQE, ring, memptrs and power-up addresses the CP reads"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
