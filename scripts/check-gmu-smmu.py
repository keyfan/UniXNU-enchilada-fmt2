#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the GMU SMMU context code to the register file the probe measured.

`package/Sdm845GmuSmmu.c` is the one module whose wrong write is recorded as fatal: the
format-1 probe found SMR0 already valid for stream 4 and wrote down that changing the
stream in it stopped the phone.  The host test exercises the code against a fake register
file, but nothing compared the constants, the install order or the stream-match rule with
the header that documents them.  This check does:

1.  The eight GR0/GR1 register offsets and the six context-bank values in
    `package/Sdm845GmuSmmu.h` are the measured ones.
2.  `geometry()` decodes ID1 the way the header describes (NUMCB low byte, page shift from
    bit 31, NUMPAGENDXB bits 28..30, numpage = 1 << (shift + 1)).
3.  `Sdm845GmuSmmuInstall()` writes in the eleven-word order (CBA2R, CBAR, TCR2, TCR,
    TTBR0 low/high, TTBR1 low/high, MAIR0, MAIR1, SCTLR), then the stream-match entry,
    then the TLB invalidate and sync.
4.  The stream-match slot is *chosen*: the code scans eight slots, prefers a slot that
    already routes the same SID, otherwise takes the first invalid one, never overwrites a
    valid entry that routes a different stream, and refuses before the first write when
    neither exists.
5.  The board default and the device tree agree: `package/Sdm845GpuAttach.c` defaults the
    GMU stream to 5 and `dts/sdm845.dtsi` gives the gmu node `iommus = <&adreno_smmu 5>`,
    while the header keeps the measured SMR0 = 0x80000004 recorded next to both.

Pass ``--repo`` to check another checkout (the negative controls use it).
"""

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

HEADER = "package/Sdm845GmuSmmu.h"
MODULE = "package/Sdm845GmuSmmu.c"
TEST = "package/test_sdm845gmusmmu.c"
ATTACH = "package/Sdm845GpuAttach.c"
DTSI = "../UniXNU-sdm845-common/dts/sdm845.dtsi"
SERVICE = "drivers/Adreno650/NativeAdrenoService.cpp"
STREAMS = "kits/ArmSmmu4K/ArmSmmu4KStreams.h"

# The measured register file (Sdm845GmuSmmu.h's comment, format-1 probe).
OFFSETS = {
    "Sdm845SmmuGr0Smr0": "0x800",
    "Sdm845SmmuGr0S2cr0": "0xc00",
    "Sdm845SmmuGr0Sgfsr": "0x48",
    "Sdm845SmmuGr0Sgfar": "0x40",
    "Sdm845SmmuGr0Tlbivmid": "0x64",
    "Sdm845SmmuGr0Tlbiallnsnh": "0x68",
    "Sdm845SmmuGr0Tlbgsync": "0x70",
    "Sdm845SmmuGr0Tlbgstatus": "0x74",
}
VALUES = {
    "SDM845_SMMU_CBAR_S1_TRANS_S2_BYPASS": "0x0001f300u",
    "SDM845_SMMU_SCTLR_DEFAULT": "0x00001067u",
    "SDM845_SMMU_TCR_DEFAULT": "0x00803510u",
    "SDM845_SMMU_TCR2_DEFAULT": "0x00038011u",
    "SDM845_SMMU_S2CR_TRANS": "0x00000000u",
    "SDM845_SMMU_SMR_VALID": "0x80000000u",
}
MAIR0 = "0x0000ff00u"
SLOTS = 8

INSTALL_ORDER = (
    "gr1 + 0x800u + cbndx * 4u",        # CBA2R
    "gr1 + 0x000u + cbndx * 4u",        # CBAR
    "bank + 0x010u",                     # TCR2
    "bank + 0x030u",                     # TCR
    "bank + 0x020u",                     # TTBR0 low
    "bank + 0x024u",                     # TTBR0 high
    "bank + 0x028u",                     # TTBR1 low
    "bank + 0x02cu",                     # TTBR1 high
    "bank + 0x038u",                     # S1_MAIR0
    "bank + 0x03cu",                     # S1_MAIR1
    "bank + 0x000u",                     # SCTLR
)


def mask(text):
    """Blank comments and string literals, preserving offsets."""
    out = list(text)
    i, n = 0, len(text)
    while i < n:
        ch = text[i]
        if ch == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                out[i] = " "
                i += 1
        elif ch == "/" and i + 1 < n and text[i + 1] == "*":
            out[i] = out[i + 1] = " "
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] != "\n":
                    out[i] = " "
                i += 1
            if i + 1 < n:
                out[i] = out[i + 1] = " "
                i += 2
        elif ch == '"':
            out[i] = " "
            i += 1
            while i < n and text[i] != '"':
                if text[i] == "\\":
                    out[i] = " "
                    i += 1
                if i < n:
                    if text[i] != "\n":
                        out[i] = " "
                    i += 1
            if i < n:
                out[i] = " "
                i += 1
        else:
            i += 1
    return "".join(out)


def read(path):
    return path.read_text(encoding="utf-8")


def function_body(masked, name):
    """Return the body of `name(...) { ... }` from comment-masked text."""
    match = re.search(r"\b" + re.escape(name) + r"\s*\([^;{]*\)\s*\{", masked)
    if not match:
        return ""
    start = match.end() - 1
    depth = 0
    for i in range(start, len(masked)):
        if masked[i] == "{":
            depth += 1
        elif masked[i] == "}":
            depth -= 1
            if depth == 0:
                return masked[start : i + 1]
    return ""


def check_header(root, problems):
    header = read(root / HEADER)
    for name, value in OFFSETS.items():
        match = re.search(r"\b" + name + r"\s*=\s*(" + re.escape(value) + r")\b", header)
        if not match:
            problems.append(f"{HEADER}: {name} is not {value}")
    for name, value in VALUES.items():
        match = re.search(r"#define\s+" + name + r"\s+(" + re.escape(value) + r")\b", header)
        if not match:
            problems.append(f"{HEADER}: {name} is not {value}")
    if "SMR0 = 0x80000004" not in header:
        problems.append(f"{HEADER}: the measured SMR0 = 0x80000004 is not recorded")
    if "smr_index" not in header or "smr_scanned" not in header:
        problems.append(f"{HEADER}: the result does not carry the slot the install chose")


def check_geometry(root, problems):
    module = mask(read(root / MODULE))
    body = function_body(module, "geometry")
    if not body:
        problems.append(f"{MODULE}: geometry() is missing")
        return
    rules = (
        ("r->numcb = r->id1 & 0xffu;", "NUMCB is not the low byte of ID1"),
        ("r->pgshift = (r->id1 & (1u << 31)) ? 16u : 12u;", "the page shift is not bit 31"),
        ("uint32_t numpage_shift = (r->id1 >> 28) & 0x7u;", "NUMPAGENDXB is not bits 28..30"),
        ("r->numpage = 1u << (numpage_shift + 1u);", "numpage is not 1 << (shift + 1)"),
    )
    for needle, message in rules:
        if needle not in body:
            problems.append(f"{MODULE}: {message}")


def check_select_slot(root, problems):
    module = mask(read(root / MODULE))
    body = function_body(module, "Sdm845GmuSmmuSelectSlot")
    if not body:
        problems.append(f"{MODULE}: Sdm845GmuSmmuSelectSlot() is missing")
        return
    for needle, message in (
        ("for (index = 0; index < 8u; ++index)", "the selector does not scan the eight slots"),
        ("(smr & 0xffffu) == (sid & 0xffffu)", "the selector does not reuse the slot that routes the SID"),
        ("if (!(smr & SDM845_SMMU_SMR_VALID) && used == 0xffffffffu)",
         "the selector does not take the first invalid slot"),
        ("*slot = 0xffffffffu;", "the selector does not report a refusal as 0xffffffff"),
        ("return used != 0xffffffffu;", "the selector does not refuse a full table"),
    ):
        if needle not in body:
            problems.append(f"{MODULE}: {message}")
    # A selector that writes is not a selector: the install owns every write.
    if "wr(io," in body:
        problems.append(f"{MODULE}: the slot selector writes to the SMMU")


def check_select_bank(root, problems):
    module = mask(read(root / MODULE))
    body = function_body(module, "Sdm845GmuSmmuSelectBank")
    if not body:
        problems.append(f"{MODULE}: Sdm845GmuSmmuSelectBank() is missing")
        return
    for needle, message in (
        ("if (!(smr & SDM845_SMMU_SMR_VALID)) continue;",
         "the bank selector counts an invalid stream-match entry as an owner"),
        ("entry_bank = s2cr & 0xffu;", "the bank selector does not read the bank out of S2CR"),
        ("if ((smr & 0xffffu) == (sid & 0xffffu))", "the bank selector does not reuse the caller's own bank"),
        ("used[entry_bank] = 1u;", "the bank selector does not record the banks live entries name"),
        ("for (index = 0; index < probe.numcb && index < 8u; ++index)",
         "the bank selector does not look for the lowest free bank the ID1 reports"),
        ("*bank = SDM845_SMMU_BANK_ANY;", "the bank selector does not report a refusal as BANK_ANY"),
        ("return *bank != SDM845_SMMU_BANK_ANY;", "the bank selector does not refuse a full bank table"),
    ):
        if needle not in body:
            problems.append(f"{MODULE}: {message}")
    if "wr(io," in body:
        problems.append(f"{MODULE}: the bank selector writes to the SMMU")


def check_install(root, problems):
    module = mask(read(root / MODULE))
    body = function_body(module, "Sdm845GmuSmmuInstall")
    if not body:
        problems.append(f"{MODULE}: Sdm845GmuSmmuInstall() is missing")
        return
    positions = []
    for needle in INSTALL_ORDER:
        index = body.find(needle)
        if index < 0:
            problems.append(f"{MODULE}: the install does not write {needle}")
            return
        positions.append(index)
    if positions != sorted(positions):
        problems.append(f"{MODULE}: the context-bank writes are not in the eleven-word order")
    # The slot must be chosen before the first context-bank write and before the SMR write, and the
    # install must not carry a second copy of the rule.
    scan = body.find("Sdm845GmuSmmuSelectSlot(io, c->sid, &used, &scanned)")
    first_write = body.find("gr1 + 0x800u + cbndx * 4u")
    if scan < 0:
        problems.append(f"{MODULE}: the install does not ask the selector for its slot")
    elif first_write < 0 or scan > first_write:
        problems.append(f"{MODULE}: the stream-match slot is not chosen before the first write")
    if "for (slot = 0; slot < 8u; ++slot)" in body:
        problems.append(f"{MODULE}: the install carries its own copy of the slot rule")
    if "wr(io, Sdm845SmmuGr0Smr0 + used * 4u, SDM845_SMMU_SMR_VALID | (c->sid & 0xffffu))" not in body:
        problems.append(f"{MODULE}: the stream-match write is not aimed at the chosen slot")
    if "Sdm845SmmuGr0Smr0 + c->cbndx * 4u" in body:
        problems.append(f"{MODULE}: a stream-match write still uses the context bank as the slot")
    # Read back from the chosen slot, not slot 0.
    if "rd(io, Sdm845SmmuGr0Smr0 + r->smr_index * 4u, &r->smr_after)" not in body:
        problems.append(f"{MODULE}: the read-back does not use the chosen slot")
    # The bank is chosen the same way the slot is: SDM845_SMMU_BANK_ANY means the live table decides,
    # and every write below must use the bank that came back, never the caller's placeholder.
    if "if (cbndx == SDM845_SMMU_BANK_ANY)" not in body:
        problems.append(f"{MODULE}: the install does not honour SDM845_SMMU_BANK_ANY")
    if "Sdm845GmuSmmuSelectBank(io, c->sid, &cbndx, &bank_scanned)" not in body:
        problems.append(f"{MODULE}: the install does not ask the bank selector")
    if "r->cbndx = cbndx;" not in body:
        problems.append(f"{MODULE}: the install does not report the bank it programmed")
    if "gr1 + 0x800u + c->cbndx * 4u" in body or "gr1 + 0x000u + c->cbndx * 4u" in body:
        problems.append(f"{MODULE}: a context-bank write still uses the caller's index")


def check_defaults(root, problems):
    attach = mask(read(root / ATTACH))
    if "sid = request->smmu_sid ? request->smmu_sid : 5u;" not in attach:
        problems.append(f"{ATTACH}: the GMU stream default is not 5")
    dtsi = read(root / DTSI)
    if not re.search(r"gmu:\s+gmu@506a000\s*\{", dtsi):
        problems.append(f"{DTSI}: the gmu node is missing")
    else:
        start = dtsi.find("gmu: gmu@506a000")
        block = dtsi[start : dtsi.find("\n    };", start)]
        if "<&adreno_smmu 5>" not in block:
            problems.append(f"{DTSI}: the gmu node does not attach to stream 5")


def check_tests(root, problems):
    test = read(root / TEST)
    for needle, message in (
        ("Sdm845GmuSmmuInstall(&gio, &gc, &gr) == 1", "no successful install case"),
        ("gr.smr_index == 1u && gr.smr_scanned == 8u", "the occupied-slot case is not pinned"),
        ("gr.smr_index == 0u && gr.smr_scanned == 1u", "the reuse case is not pinned"),
        ("gr.smr_index == 0xffffffffu && gr.smr_scanned == 8u", "the full-table refusal is not pinned"),
        ("g.writes == before", "the full-table refusal does not prove no write happened"),
        ("0x80000004u", "the measured SMR0 value is not pinned"),
        ("Sdm845GmuSmmuSelectSlot(&gio, 5u, &slot, &scanned) == 1", "the selector is not exercised"),
        ("slot == 1u && scanned == 8u && g.writes == 0u", "the selector's occupied-slot case is not pinned"),
        ("slot == 0xffffffffu && scanned == 8u && g.writes == 0u", "the selector's refusal case is not pinned"),
        ("Sdm845GmuSmmuSelectBank(&gio, 5u, &bank, &scanned) == 1", "the bank selector is not exercised"),
        ("bank == 1u && scanned == 8u && g.writes == 0u", "the bank selector's occupied-bank case is not pinned"),
        ("bank == SDM845_SMMU_BANK_ANY && scanned == 8u && g.writes == 0u",
         "the bank selector's refusal case is not pinned"),
        ("hc.cbndx = SDM845_SMMU_BANK_ANY;", "the install is not exercised with BANK_ANY"),
        ("hr.cbndx == 1u && hr.bank_scanned == 8u && hr.smr_index == 1u",
         "the install does not report the bank it chose"),
        ("g.r[0x804 / 4] = 0x80000005u; g.r[0xc04 / 4] = 0x00000001u;",
         "no case shows the GPU's bank skipping the two live ones"),
        ("bank == 2u && scanned == 8u && g.writes == 0u",
         "the GPU bank case does not pin the third bank"),
    ):
        if needle not in test:
            problems.append(f"{TEST}: {message}")


def check_driver(root, problems):
    raw = read(root / SERVICE)
    service = mask(raw)
    if '#include "Sdm845GmuSmmu.h"' not in raw:
        problems.append(f"{SERVICE}: the driver does not include the board's SMMU header")
    if "Sdm845GmuSmmuSelectSlot(&pick_io,0u,&gpu_slot,&gpu_scanned)" not in service:
        problems.append(f"{SERVICE}: the GPU context does not ask for its own stream-match slot")
    if "const unsigned gpu_slots[1]={static_cast<unsigned>(gpu_slot)};" not in service:
        problems.append(f"{SERVICE}: the GPU context does not attach on the slot the selector chose")
    # The GMU's slot is the GMU's: handing it to the GPU context is the defect this rule exists for.
    if "const unsigned gpu_slots[1]={slot};" in service:
        problems.append(f"{SERVICE}: the GPU context still borrows the GMU's stream-match slot")
    # The GMU's own stream is in the node's iommus. Demanding it again as gpu-sid is the redundancy
    # this rule removes: the tree already answered, and a payload copy can only disagree with it.
    if "tree_sid_=sids[0];tree_sid_valid_=true;" not in service:
        problems.append(f"{SERVICE}: the iommus parse does not keep the node's stream")
    if 'if(!PE_parse_boot_argn("gpu-sid",&sid,sizeof(sid))) sid=tree_sid_valid_?tree_sid_:0u;' not in raw:
        problems.append(f"{SERVICE}: the stream does not fall back to the node's iommus")
    # The boot argument names appear once each: in the override lines. A second occurrence means the gate
    # (or anything else) demands a number the tree or the live table already answers.
    for name in ("gpu-sid", "gpu-slot"):
        if raw.count(f'"{name}"') != 1:
            problems.append(f"{SERVICE}: {name} appears {raw.count(chr(34) + name + chr(34))} times, "
                "not once as an optional override")
    start = raw.find("bool configured=")
    gate = raw[start : raw.find(";", start)] if start >= 0 else ""
    if 'PE_parse_boot_argn("gpu-asid"' not in gate:
        problems.append(f"{SERVICE}: the asid is no longer the payload argument")
    if "Sdm845GmuSmmuSelectBank(&pick_io,sid,&bank,&bank_scanned)" not in service:
        problems.append(f"{SERVICE}: the GMU context does not take its bank from the selector")
    if raw.count('"gpu-bank"') != 1:
        problems.append(f"{SERVICE}: gpu-bank appears {raw.count(chr(34) + 'gpu-bank' + chr(34))} times, "
            "not once as an optional override")

    if "Sdm845GmuSmmuSelectSlot(&pick_io,sid,&slot,&scanned)" not in service:
        problems.append(f"{SERVICE}: the GMU context does not take its slot from the selector")
    # The GPU context programs its own bank's TTBR0/TCR/SCTLR, so the GMU's bank must not be handed to it:
    # the second program would replace the firmware's page tables. It asks the same selector, after the
    # GMU's entry is already in the table, and attaches on the bank that came back.
    if "Sdm845GmuSmmuSelectBank(&pick_io,0u,&gpu_bank,&gpu_bank_scanned)" not in service:
        problems.append(f"{SERVICE}: the GPU context does not ask for its own context bank")
    if "smmu_base,smmu_bytes,gpu_bank_index,asid,gpu_slots,gpu_sids" not in service:
        problems.append(f"{SERVICE}: the GPU context does not attach on the bank the selector chose")
    if "smmu_base,smmu_bytes,bank,asid,gpu_slots,gpu_sids" in service:
        problems.append(f"{SERVICE}: the GPU context still programs the GMU's context bank")
    if "no free %s for the GPU stream" not in raw:
        problems.append(f"{SERVICE}: a full bank table does not stop the GPU context from attaching")
    # The kit's contract is why one slot cannot carry two streams; quote it so the rule has a reason.
    streams = read(root / STREAMS)
    if "implicit slot selection" not in streams:
        problems.append(f"{STREAMS}: the no-implicit-slot contract is not recorded")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", default=str(ROOT))
    args = parser.parse_args()
    root = Path(args.repo)
    problems = []
    check_header(root, problems)
    check_geometry(root, problems)
    check_install(root, problems)
    check_defaults(root, problems)
    check_select_slot(root, problems)
    check_select_bank(root, problems)
    check_driver(root, problems)
    check_tests(root, problems)
    if problems:
        for problem in problems:
            print(f"FAIL: {problem}")
        return 1
    print(
        "ok: the GMU SMMU code writes the eleven-word context in order, chooses the stream-match "
        "slot through one selector instead of assuming slot 0 (reusing a match, taking the first "
        "free entry, refusing a full table before any write), chooses the context bank from the same "
        "live table instead of defaulting to bank 0 the machine already routes stream 4 into, the "
        "driver asks those selectors for its own bank and stream instead of borrowing the GMU's (the GPU "
        "context programs the bank it gets, so sharing the GMU's would replace the firmware's page tables), "
        "takes the GMU's stream from the node's iommus so only the asid remains a boot argument, and "
        "the board default (stream 5) agrees with the tree while the measured SMR0 = 0x80000004 stays "
        "recorded"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
