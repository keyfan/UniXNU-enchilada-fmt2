#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check that the kernel in hand carries the entry probe the board asks for.

`scripts/check-probe-knobs.py` holds the *contract* between `board.toml` and the
framework's `payload.py`: the keys the board writes must be the keys the
framework reads.  It cannot see the artifact, because nothing in that path
produces one.  This file checks the artifact side, and it exists because the
artifact side has lied before.

The probe lives in the zero padding after the kernel entry.  The patcher
(`scripts/patch-xnu-entry-probe.py`, in the framework) writes a stage into one
cave: stage 1 and stage 2 are always written when any probe is asked for, stage
3 (wait, then PSCI reset, after the MMU is on) when `entry_probe_reset_delay` is
set, stage 4 (the same reset, after a named call) when `entry_probe_reset_after`
is set.  A cave that was never written stays zero, so the kernel itself is the
record of which question a flashed image was able to answer.

That matters because the expensive failure mode is an image that boots, shows a
menu, crashes, and *looks* like a result about the kernel while the probe was
never installed.  The 2026-12-01 kernel still on this host carries stages 1, 2
and 4 and an empty stage 3 cave -- that build was asked a stage-4 question.
Today's kernel carries stages 1, 2 and 3 and an empty stage-4 cave -- it was
asked the stage-3 question.  Reading the caves is how those two are told apart
without trusting a log line.

The probe sites are constants in the patcher, relative to the unshifted entry
`0xFFFFFFF00B9D0488`; this file rebases them the same way the patcher does
(`entry pc − that constant`), so a kernel built at another address is still
read correctly.

Usage:

  scripts/check-probe-installed.py --kernel path/to/kernel.macho
  scripts/check-probe-installed.py --kernel path/to/kernel.macho --board board.toml

Exit status is 0 when every armed stage has a written cave and every unwritten
stage is not armed, 1 otherwise.
"""

import argparse
import struct
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

#
# The patcher's probe sites, before rebasing.  They are duplicated here on
# purpose: if the patcher moves them, this file must fail rather than quietly
# agree with a stale number, so the pair is checked by
# `work/tmp/probe_installed_negatives.py`.
#
BASE_ENTRY = 0xFFFFFFF00B9D0488
CAVES = {
    1: 0xFFFFFFF00B9D0500,
    2: 0xFFFFFFF00B9D0560,
    3: 0xFFFFFFF00B9D05C0,
    4: 0xFFFFFFF00B9D0620,
}
WHAT = {
    1: "the entry bar",
    2: "the pre-MMU bar",
    3: "the reset after the MMU is on",
    4: "the reset after a named call",
}
# The first bytes of each stage's cave, as the patcher's linker emits them.  A
# stage whose rebased cave reads zero is looked up by these instead, because the
# patcher relocates the caves into a zero range of the kernel it is given.
# Stage 3 starts with `mov x0, #0x300000`; stage 4's first instructions are a
# branch to the named call, so its marker is the sequence after it -- `mov x9,
# x0` then the `movz/movk` pair that forms the record address 0xb0800000.
OPENING = {
    1: "011440f9a10200b4",
    2: "811640f9a10200b4",
    3: "0006a0d221e03bd5",
    4: "e90300aa",
}
# Stage 4's record setup sits between `mov x9, x0` and the movz/movk pair, and it
# differs per kernel (a kernel with `_physmap_base` loads it first, a kernel
# without forms the bare physical address).  `mov x9, x0` is the invariant.


def segments(data):
    """(vmaddr, fileoff, filesize) for every segment that has bytes in the file."""
    ncmds = struct.unpack_from("<I", data, 16)[0]
    offset = 32
    listed = []
    for _ in range(ncmds):
        cmd, size = struct.unpack_from("<II", data, offset)
        if cmd == 0x19:
            vmaddr, _, fileoff, filesize = struct.unpack_from("<QQQQ", data, offset + 24)
            if filesize:
                listed.append((vmaddr, fileoff, filesize))
        offset += size
    return listed


def unixthread_pc(data):
    offset = 32
    for _ in range(struct.unpack_from("<I", data, 16)[0]):
        cmd, size = struct.unpack_from("<II", data, offset)
        if cmd == 0x5:
            return struct.unpack_from("<Q", data, offset + 16 + 32 * 8)[0]
        offset += size
    raise SystemExit("check-probe-installed: no LC_UNIXTHREAD in the kernel")


def rebase(data):
    """The probe caves, shifted by the same delta the patcher applies."""
    delta = unixthread_pc(data) - BASE_ENTRY
    return {stage: (va + delta) & (2**64 - 1) for stage, va in CAVES.items()}, delta


def cave_bytes(listed, data, va):
    for vmaddr, fileoff, filesize in listed:
        if vmaddr <= va < vmaddr + filesize:
            start = fileoff + (va - vmaddr)
            return data[start:start + 16]
    return None


def expected_stages(spec):
    """Which stages board.toml asks the build for, and where the panic screen lands.

    The panic screen is not a stage of its own: the patcher puts it at the lowest
    cave no armed stage occupies, and it is `0xa1f` bytes long, so it runs from
    that cave into the next one.  On this kernel it starts at cave 3 and reaches
    into cave 4, which is why both read as written while only stages 1 and 2 are
    armed.  A panic-screen kernel is therefore told apart from a stage-3 kernel
    (cave 3 written, cave 4 empty) and from a stage-4 kernel (cave 3 empty,
    cave 4 written) by the *pair* being written.
    """
    armed = set()
    if not (spec.get("panic_screen") or spec.get("entry_probe_reset_delay") or spec.get("entry_probe_reset_after")):
        return armed, set()
    armed |= {1, 2}
    if spec.get("entry_probe_reset_after"):
        armed.add(4)
    elif spec.get("entry_probe_reset_delay"):
        armed.add(3)
    if not spec.get("panic_screen"):
        return armed, set()
    start = max(armed) + 1
    return armed, set(range(start, 5))


def inspect(kernel, board):
    problems = []
    data = kernel.read_bytes()
    if struct.unpack_from("<I", data, 0)[0] != 0xFEEDFACF:
        return ["check-probe-installed: %s is not a 64-bit Mach-O" % kernel.name]
    listed = segments(data)
    sites, delta = rebase(data)
    spec = tomllib.loads(board.read_text(encoding="utf-8"))["payload"]
    armed, screen = expected_stages(spec)
    written = set()
    # A cave counts as written when the rebased address holds code.  The patcher
    # moves the caves into whatever zero range the kernel has when the fixed
    # padding is not empty (every kernel built from source), and then the rebased
    # address is either zero or -- worse -- unrelated bytes the original kernel
    # had there.  So the fixed address is only believed when it starts with the
    # stage's own opening; otherwise the image is searched for that opening.
    for stage in sorted(CAVES):
        chunk = cave_bytes(listed, data, sites[stage])
        opening = bytes.fromhex(OPENING[stage])
        if chunk is not None and chunk.startswith(opening):
            written.add(stage)
        elif stage != 3 and opening in data:
            # Relocated: the patcher moved this stage into a zero range, so the
            # fixed address is not where it lives.  Stage 3 is excluded because
            # a stage-4 kernel's cave 5 opens with the same two instructions
            # (wait, then reset), and that is not evidence for stage 3.
            written.add(stage)
    for stage in sorted(armed - written):
        problems.append(
            "stage %d is armed in board.toml but its cave is still zero, so the image cannot answer the question it "
            "was built for: %s" % (stage, WHAT[stage])
        )
    for stage in sorted(screen - written):
        problems.append(
            "stage %d is where the panic screen starts but its cave is still zero, so panic() would draw nothing: "
            "%s" % (stage, WHAT[stage])
        )
    for stage in sorted(written - armed - screen):
        problems.append(
            "stage %d is written into the kernel at 0x%x but board.toml does not arm it, so the flashed image answers "
            "a question the tree does not describe" % (stage, sites[stage])
        )
    return problems, delta, armed, screen, written


def selftest(problems):
    """The expectation table, on specs that have been written in board.toml."""
    cases = [
        ({"entry_probe_reset_delay": 8}, ({1, 2, 3}, set())),
        ({"entry_probe_reset_after": "_pmap_bootstrap"}, ({1, 2, 4}, set())),
        ({"entry_probe_reset_delay": 8, "entry_probe_reset_after": "_arm_vm_init"}, ({1, 2, 4}, set())),
        ({"panic_screen": True}, ({1, 2}, {3, 4})),
        ({"panic_screen": True, "entry_probe_reset_delay": 8}, ({1, 2, 3}, {4})),
        ({}, (set(), set())),
        ({"panic_screen": False, "entry_probe_reset_delay": 0, "entry_probe_reset_after": None}, (set(), set())),
    ]
    for spec, want in cases:
        got = expected_stages(spec)
        if got != want:
            problems.append("stage selection for %r is %r, the patcher writes %r" % (spec, got, want))
    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--kernel", type=Path, help="the kernel the payload carries")
    parser.add_argument("--board", type=Path, default=ROOT / "board.toml", help="board.toml to read the knobs from")
    parser.add_argument("--selftest", action="store_true", help="check the stage table, then exit")
    args = parser.parse_args()

    if args.selftest:
        problems = selftest([])
        for problem in problems:
            print("FAIL:", problem)
        if problems:
            return 1
        print(
            "PASS: delay arms stage 3, a symbol arms stage 4, both arms stage 4 alone, the panic screen runs from the "
            "lowest free cave into the next one, and no knob arms nothing"
        )
        return 0

    if args.kernel is None:
        parser.error("--kernel is required unless --selftest is given")

    result = inspect(args.kernel, args.board)
    if isinstance(result, list):
        for problem in result:
            print("FAIL:", problem)
        return 1

    problems, delta, armed, screen, written = result
    for problem in problems:
        print("FAIL:", problem)
    if problems:
        return 1

    asked = "no probe" if not armed else ", ".join(str(stage) for stage in sorted(armed))
    if screen:
        asked += "; panic screen from cave %d into cave %d" % (min(screen), max(screen))
    print(
        "ok: %s carries exactly the probe board.toml asks for (stages written %s, armed %s, entry shifted by 0x%x), so a "
        "flash of this kernel can answer that question and no other"
        % (args.kernel.name, ",".join(str(s) for s in sorted(written)) or "none", asked, delta & (2**64 - 1))
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
