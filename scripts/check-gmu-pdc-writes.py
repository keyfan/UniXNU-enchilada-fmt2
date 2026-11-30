#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the board's PDC write sequence to the one Linux v6.6 writes for an a630.

`a6xx_gmu_rpmh_init` (drivers/gpu/drm/msm/adreno/a6xx_gmu.c:510-627) has one
per-chip branch in the middle of it.  Only a650 and a660 have their PDC in the
AOP and skip the block; an a630 owns its own PDC, so Linux writes a five-word
sequencer microcode, twelve TCS1 words (the power-up handshake) and twelve TCS3
words (the power-down handshake) before setting `PDC_GPU_SEQ_START_ADDR` and
`PDC_GPU_ENABLE_PDC`.  The a630 branch of that code is also what picks the address
offset 0x30080 (a618/a640 use 0x30090, a619 0x300a0) and 0x3 for TCS3's second
command, so both are part of the a630 description rather than constants.

The board module carried only the last two writes for a while, under a comment
claiming the PDC belonged to the AOP -- true for the a650 kit it was ported from,
wrong for this chip.  Nothing on this host can boot the GPU, so this check is what
keeps the sequence honest: it resolves the module's `{Sdm845GmuPdc, ...}` entries
through the module's own register enum and compares the list to the vendored one,
in order.

Usage:  python scripts/check-gmu-pdc-writes.py [--module <path>] [--quiet]
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
MODULE = ROOT / "package" / "Sdm845Gmu.c"
TEST = ROOT / "package" / "test_sdm845gmu.c"

# a6xx_gmu.c:573-615 for an a630 (not a618/a619/a650/a660).  Offsets are
# a6xx.xml.h dwords:
#   PDC_GPU_SEQ_MEM_0 0x0000 .. +4
#   PDC_GPU_TCS1_CMD_ENABLE_BANK 0x1573, _WAIT_FOR_CMPL_BANK 0x1574, _CONTROL 0x1572,
#   PDC_GPU_TCS1_CMD0_MSGID 0x1575, _ADDR 0x1576, _DATA 0x1577 (then +4, +8)
#   PDC_GPU_TCS3_... 0x15d7, 0x15d8, 0x15d6, 0x15d9, 0x15da, 0x15db (then +4, +8)
UPSTREAM_A630 = [
    # a6xx_gmu_rpmh_init: the PDC sequencer microcode for power up and power down.
    (0x0000, 0xFEBEA1E1), (0x0001, 0xA5A4A3A2), (0x0002, 0x8382A6E0),
    (0x0003, 0xBCE3E284), (0x0004, 0x002081FC),
    # TCS1: the commands the PDC sequence sends to power the GPU up.
    (0x1573, 7), (0x1574, 0), (0x1572, 0),
    (0x1575, 0x10108), (0x1576, 0x30010), (0x1577, 1),
    (0x1579, 0x10108), (0x157A, 0x30000), (0x157B, 0),
    (0x157D, 0x10108), (0x157E, 0x30080), (0x157F, 0),
    # TCS3: the same three commands for the power-down sequence.
    (0x15D7, 7), (0x15D8, 0), (0x15D6, 0),
    (0x15D9, 0x10108), (0x15DA, 0x30010), (0x15DB, 2),
    (0x15DD, 0x10108), (0x15DE, 0x30000), (0x15DF, 3),
    (0x15E1, 0x10108), (0x15E2, 0x30080), (0x15E3, 3),
    # setup_pdc
    (0x1148, 0), (0x1140, 0x80000001),
]

ENTRY = re.compile(r"\{Sdm845GmuPdc,\s*([A-Z0-9_]+)(?:\s*\+\s*(\d+))?,\s*(0x[0-9a-fA-F]+|\d+)u?\}")
# The sequencer microcode is a block of its own: Linux writes it through `seqptr` and the TCS banks
# through `pdcptr`, so the five microcode words must name Sdm845GmuPdcSeq and the rest Sdm845GmuPdc.
SEQ_ENTRY = re.compile(r"\{Sdm845GmuPdcSeq,\s*([A-Z0-9_]+)(?:\s*\+\s*(\d+))?,\s*(0x[0-9a-fA-F]+|\d+)u?\}")
SEQ_WORDS = 5
# Not line-anchored: the module's enum packs several constants on one line.
CONSTANT = re.compile(r"([A-Z][A-Z0-9_]*)\s*=\s*(0x[0-9a-fA-F]+|\d+)\s*,")
RSC_ENTRY = re.compile(r"\{Sdm845GmuRscc,")

failures = []


def fail(message):
    failures.append(message)


def constants(text):
    """Every NAME = 0x... constant in the module, so `+ N` offsets can resolve.

    Comments are stripped first: the prose in this file spells values like
    `0x30080` and a comment that happens to look like an assignment would
    otherwise shadow the real enum.
    """
    code = re.sub(r"//[^\n]*", "", text)
    code = re.sub(r"/\*.*?\*/", "", code, flags=re.S)
    return {name: int(value, 0) for name, value in CONSTANT.findall(code)}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--module", default=str(MODULE))
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args(argv)

    text = pathlib.Path(args.module).read_text(encoding="utf-8")
    known = constants(text)

    # Both blocks, in the order the module writes them: the sequencer microcode through
    # `seqptr` and the TCS banks through `pdcptr` are two different register blocks, and
    # the file order is what says which write happens first.
    hits = [(match.start(), "pdc", match) for match in ENTRY.finditer(text)]
    hits += [(match.start(), "seq", match) for match in SEQ_ENTRY.finditer(text)]
    hits.sort(key=lambda hit: hit[0])

    resolved = []
    for index, (_, block, match) in enumerate(hits):
        name, delta, value = match.group(1), match.group(2), match.group(3)
        if name not in known:
            fail(f"entry {index}: {name} is not a constant in the module")
            continue
        dword = known[name] + (int(delta) if delta else 0)
        resolved.append((dword, int(value, 0), block))

    if len(resolved) != len(UPSTREAM_A630):
        fail(f"the module writes {len(resolved)} PDC words, Linux v6.6 writes "
             f"{len(UPSTREAM_A630)} for an a630")

    # The split is the point: the first SEQ_WORDS entries are the sequencer block and
    # every one after them is the PDC block. A module that sends all of them to one
    # window writes the microcode into the TCS registers, which is what this caught.
    for index, (dword, value, block) in enumerate(resolved):
        want = "seq" if index < SEQ_WORDS else "pdc"
        if block != want:
            fail(f"PDC write {index} (dword 0x{dword:04x}) names Sdm845Gmu"
                 f"{'PdcSeq' if block == 'seq' else 'Pdc'}, and "
                 f"{'the sequencer microcode' if want == 'seq' else 'the TCS banks'} "
                 f"belong in Sdm845Gmu{'PdcSeq' if want == 'seq' else 'Pdc'}")
            break

    for index, (got, want) in enumerate(zip(resolved, UPSTREAM_A630)):
        if got[:2] != want:
            fail(f"PDC write {index}: module sends dword 0x{got[0]:04x} = 0x{got[1]:08x}, upstream "
                 f"sends dword 0x{want[0]:04x} = 0x{want[1]:08x}")
            break   # one report names the first divergence; the rest are consequences

    # The RSC block has to be written before the PDC block: the sequencer reads its TCS
    # configuration from RSCC's hidden words, and upstream writes them in that order.
    first_rsc = RSC_ENTRY.search(text)
    first_pdc = ENTRY.search(text)
    if first_rsc and first_pdc and first_pdc.start() < first_rsc.start():
        fail("the PDC block is written before the RSC block, upstream writes the RSC first")

    # The host test has to pin the values, or the module could lose them silently.
    test_text = TEST.read_text(encoding="utf-8")
    for needle in ("0xfebea1e1u", "0x30080u", "PDC_GPU_TCS3_CMD0_DATA + 4] == 3u"):
        if needle not in test_text:
            fail(f"package/test_sdm845gmu.c no longer pins {needle}")

    for message in failures:
        print(f"FAIL {message}")
    if failures:
        return 1
    if not args.quiet:
        print(f"ok: the board writes the {len(UPSTREAM_A630)} PDC words Linux v6.6 writes for an "
              f"a630 -- the {SEQ_WORDS} sequencer microcode words through the PDC sequencer block and "
              f"the TCS1 and TCS3 handshakes with the a630 address offset 0x30080 through the PDC block, "
              f"each in the block Linux writes it to -- after the RSC block, and the host test pins the "
              f"values")
    return 0


if __name__ == "__main__":
    sys.exit(main())