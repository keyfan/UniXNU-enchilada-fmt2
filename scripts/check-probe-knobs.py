#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check that the entry-probe knobs in board.toml actually reach the kernel.

There are four keys under `[payload]` that arm `scripts/patch-xnu-entry-probe.py`:
`panic_screen`, `entry_probe_reset_delay` (stage 3), `entry_probe_reset_after`
(stage 4) and the three modifiers `entry_probe_reset_in`,
`entry_probe_reset_occurrence` and `entry_probe_reset_before`.  They are read by
the *framework's* `scripts/unixnu/payload.py`, so nothing in this repository
notices when the framework's condition drifts away from the keys the board
writes.

It drifted once, and the failure mode is the expensive kind.  The probe used to
be armed only by `panic_screen` or `entry_probe_reset_delay`, and stage 4 was
selected only when *both* `entry_probe_reset_delay` and
`entry_probe_reset_after` were set.  So the documented way to run stage 4 --
uncomment `entry_probe_reset_after` and leave the delay at 0 -- took the
`--no-reset` branch and never passed `--reset-after`: the kernel went into the
payload unpatched, the phone booted to the same crash, and the run looked like a
result about the kernel rather than a result about the tool chain.

This check reads the framework source and holds it to the contract:

  * the arming condition must name `entry_probe_reset_after`,
  * `--reset-after` must be selected by `entry_probe_reset_after` alone,
  * `--reset-delay` must be the fallback branch (never sent together),
  * board.toml may not set the delay and the symbol at the same time,
  * board.toml may not set a key this file does not know.

Pass `--framework` to point at another checkout; the default is the sibling
`UniXNU-fmt2` the other cross-repository checks use.
"""

import argparse
import re
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_FRAMEWORK = Path(__file__).resolve().parents[2] / "UniXNU-fmt2"

ARMED = re.compile(
    r"if\s+spec\.get\('panic_screen'\)\s+or\s+spec\.get\('entry_probe_reset_delay'\)"
    r"\s+or\s+spec\.get\('entry_probe_reset_after'\)\s*:"
)
STAGE4 = re.compile(
    r"if\s+spec\.get\('entry_probe_reset_after'\)\s*:\s*\n"
    r"(?:[^\n]*\n)*?\s*probe\s*=\s*\['--reset-after'"
)
STAGE3 = re.compile(
    r"elif\s+spec\.get\('entry_probe_reset_delay'\)\s*:\s*\n"
    r"(?:[^\n]*\n)*?\s*probe\s*=\s*\['--reset-delay'"
)
BAD_GATE = re.compile(r"if\s+spec\.get\('entry_probe_reset_delay'\)\s+and\s+spec\.get\('entry_probe_reset_after'\)")
NO_RESET = re.compile(r"probe\s*=\s*\['--no-reset'\]")

KNOWN = {
    "panic_screen",
    "entry_probe_reset_delay",
    "entry_probe_reset_after",
    "entry_probe_reset_in",
    "entry_probe_reset_occurrence",
    "entry_probe_reset_before",
}


def check_framework(path, problems):
    if not path.is_file():
        problems.append(f"{path}: the framework checkout is missing, so the probe contract cannot be read")
        return 0
    text = path.read_text(encoding="utf-8")
    if not ARMED.search(text):
        problems.append(
            f"{path}: the probe is not armed by entry_probe_reset_after, so a board that sets only the symbol "
            f"gets an unpatched kernel and a silent no-op")
    if not STAGE4.search(text):
        problems.append(
            f"{path}: --reset-after is not selected by entry_probe_reset_after alone (or is gone), so stage 4 "
            f"cannot be requested from board.toml")
    if not STAGE3.search(text):
        problems.append(f"{path}: --reset-delay is no longer the fallback branch")
    if BAD_GATE.search(text):
        problems.append(
            f"{path}: the old gate is back -- stage 4 requires entry_probe_reset_delay as well, which makes the "
            f"documented one-key stage-4 setup a no-op")
    if not NO_RESET.search(text):
        problems.append(f"{path}: the no-probe branch (--no-reset) is gone")
    return 1


def check_board(path, problems):
    board = tomllib.loads(path.read_text(encoding="utf-8"))
    payload = board.get("payload")
    if payload is None:
        problems.append(f"{path}: no [payload] table")
        return 0
    unknown = sorted(key for key in payload if key.startswith("entry_probe") and key not in KNOWN)
    if unknown:
        problems.append(f"{path}: [payload] sets {', '.join(unknown)}, which payload.py does not read")
    delay = payload.get("entry_probe_reset_delay", 0)
    after = payload.get("entry_probe_reset_after")
    if not isinstance(delay, int) or isinstance(delay, bool) or not 0 <= delay <= 3600:
        problems.append(f"{path}: entry_probe_reset_delay is {delay!r}, not an integer in 0..3600")
    if after is not None and not (isinstance(after, str) and after.strip()):
        problems.append(f"{path}: entry_probe_reset_after is {after!r}, not a symbol name")
    if after and delay:
        problems.append(
            f"{path}: entry_probe_reset_delay={delay} and entry_probe_reset_after={after!r} are both set; they are "
            f"two modes of one instrument, so pick one")
    return 1


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--framework", type=Path, default=DEFAULT_FRAMEWORK,
                        help="UniXNU-fmt2 checkout (default: ../UniXNU-fmt2)")
    args = parser.parse_args()

    problems = []
    payload_py = args.framework / "scripts/unixnu/payload.py"
    read = check_framework(payload_py, problems)
    read += check_board(ROOT / "board.toml", problems)

    if problems:
        for problem in problems:
            print(f"FAIL {problem}")
        return 1

    print(
        "ok: %d entry-probe knob(s) reach the framework's payload.py -- the probe is armed by panic_screen, "
        "entry_probe_reset_delay or entry_probe_reset_after, stage 4 is selected by the symbol alone, the delay "
        "is the fallback, and board.toml sets neither at the same time" % len(KNOWN)
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
