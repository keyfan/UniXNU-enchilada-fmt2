#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the device baseline to the numbers the phone actually produced.

The format 1 repository is the source of truth: it booted XNU on this handset on
2026-11-03, verified 4,235 MiB of UFS reads with zero failures and ran the
software display path up to SpringBoard. This repository quotes those facts in
docs/device-baseline.md and in MIGRATION.md; this checker fails when a number is
edited, a row is deleted, or any file starts claiming the device never booted.
"""

import re
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BASELINE = ROOT / "docs" / "device-baseline.md"
MIGRATION = ROOT / "MIGRATION.md"
RECORD = ROOT / "porting.toml"

FACTS = (
    ("boot date", r"2026-11-03"),
    ("nineteen-task chain", r"19-task boot chain"),
    ("entry point", r"0xfffffff0073ec488"),
    ("UFS counter", r"UFS requests=234185 verified4K=1084341 failures=0 integrity=0 published=2 skips=0"),
    ("UFS volume", r"4,235 MiB"),
    ("display counter", r"DISPLAY stage=10 PM=4 calls=4 callbacks=1 guard=0 owned=1"),
    ("frame size", r"22,380,544 B"),
    ("GPU driver off", r"CONFIG_XNU_NATIVE_ADRENO=n"),
    ("probe tail", r"up_fail=5"),
)

FORBIDDEN = (
    "the device has not booted",
    "the device has never booted",
    "no XNU boot",
    "has not booted XNU",
)


def read(path):
    return path.read_text(encoding="utf-8")


def flat(text):
    """Collapse whitespace so a fact that wraps across two lines still matches."""
    return re.sub(r"\s+", " ", text)


def check_baseline(problems):
    if not BASELINE.is_file():
        problems.append("docs/device-baseline.md is missing")
        return
    text = flat(read(BASELINE))
    for name, pattern in FACTS:
        if not re.search(pattern, text):
            problems.append(f"docs/device-baseline.md does not state the {name} ({pattern})")


def check_migration(problems):
    text = read(MIGRATION)
    if "## What the device has already run" not in text:
        problems.append("MIGRATION.md has no 'What the device has already run' section")
    flat_text = flat(text)
    for name, pattern in FACTS:
        if name in ("display counter", "frame size", "probe tail"):
            continue
        if not re.search(pattern, flat_text):
            problems.append(f"MIGRATION.md does not state the {name} ({pattern})")


def check_record(problems):
    data = tomllib.loads(read(RECORD))
    gpu = next((a for a in data["area"] if a["id"] == "gpu"), None)
    if gpu is None:
        problems.append("porting.toml has no gpu area")
        return
    joined = "\n".join(gpu.get("inputs", []))
    if "XNU boots on this phone (2026-11-03)" not in joined:
        problems.append("porting.toml's gpu inputs do not record that XNU boots on this phone")
    if "CONFIG_XNU_NATIVE_ADRENO=n" not in joined:
        problems.append("porting.toml's gpu inputs do not record that the GPU driver stayed off")


def check_no_contradiction(problems):
    for path in (BASELINE, MIGRATION, RECORD):
        text = read(path).lower()
        for phrase in FORBIDDEN:
            if phrase.lower() in text:
                problems.append(f"{path.name} still says '{phrase}'")


def main():
    problems = []
    check_baseline(problems)
    check_migration(problems)
    check_record(problems)
    check_no_contradiction(problems)
    if problems:
        for problem in problems:
            print(f"FAIL: {problem}")
        return 1
    print("ok: the device baseline records what this phone has run (XNU boot 2026-11-03, "
          "the 19-task chain, 4,235 MiB of UFS reads with zero failures, the software display "
          "at 22,380,544 B per frame) and what it has not (GPU driver off, one CX probe at "
          "up_fail=5), and no file claims the device never booted.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
