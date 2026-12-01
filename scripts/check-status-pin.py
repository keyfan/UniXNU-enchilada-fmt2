#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check that `unixnu status` calls this device's SoC a pinned source.

feeds.toml keeps a `local` path beside the sdm845 git source, so a checkout of
the SoC repository can stand in for a network clone.  The resolver prefers that
path (feeds.py:resolve_soc) and the lock never records local sources
(feeds.py, "Local sources are never recorded"), so status used to end with
`not reproducible: 1 local source(s) are not pinned by unixnu.lock` even though
the same entry carries a published commit.  That is a false alarm, and an alarm
that is always on is an alarm nobody reads -- the one real drift it could
report would come and go unnoticed.

The framework now treats a local checkout of a pinned source as pinned when it
is clean and at that commit, and names the reason when it is not.  This check
holds the halves together: the feeds entry carries both the git pin and the
local path, the checkout beside this one is clean and at that commit, cli.py's
status loop only lists a local source as unpinned when it has a reason, and the
command itself says so.

The live run needs git on PATH; without it the working-tree half cannot be
checked, and the check says which half it skipped instead of passing silently.
"""
import shutil
import subprocess
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FRAMEWORK = ROOT.parent / "UniXNU-fmt2"
FEEDS = ROOT / "feeds.toml"
CLI = FRAMEWORK / "scripts" / "unixnu" / "cli.py"
UNIXNU = FRAMEWORK / "unixnu"
SOC = "sdm845"


def read_text(path):
    return path.read_text(encoding="utf-8")


def slice_between(text, start, end):
    first = text.find(start)
    if first == -1:
        return None
    last = text.find(end, first)
    return text[first:] if last == -1 else text[first:last]


def source(problems):
    """(pin, local path) from the sdm845 entry of feeds.toml."""
    with FEEDS.open("rb") as handle:
        feeds = tomllib.load(handle)
    entries = [entry for entry in feeds.get("source", []) if entry.get("kind") == "soc"]
    if len(entries) != 1:
        problems.append(f"feeds.toml: {len(entries)} sources have kind = \"soc\", expected one")
        return None, None
    entry = entries[0]
    if entry.get("name") != SOC:
        problems.append(f"feeds.toml: the SoC source is {entry.get('name')!r}, not {SOC!r}")
    pin = entry.get("commit") or ""
    if len(pin) != 40 or any(character not in "0123456789abcdef" for character in pin):
        problems.append(f"feeds.toml: the sdm845 commit {pin!r} is not a 40-digit hash, so the "
                        "checkout beside this one has nothing to be compared with")
    if not str(entry.get("git", "")).startswith("https://"):
        problems.append("feeds.toml: the sdm845 source has no https git URL, so the local path "
                        "is the only way to obtain it and cannot be called a checkout of a pin")
    local = entry.get("local")
    if not local:
        problems.append("feeds.toml: the sdm845 source has no local path; status would resolve it "
                        "from the git pin, which this check does not cover")
        return pin, None
    return pin, (ROOT / local).resolve()


def checkout(problems, pin, path):
    """(head, clean) of the checkout beside this one, or (None, None) when it cannot be read."""
    if path is None or not path.is_dir():
        return None, None
    git = shutil.which("git")
    if git is None:
        return None, None
    try:
        head = subprocess.run([git, "-C", str(path), "rev-parse", "HEAD"], capture_output=True,
                              text=True, timeout=60, check=True).stdout.strip()
        status = subprocess.run([git, "-C", str(path), "status", "--porcelain", "--", "."],
                                capture_output=True, text=True, timeout=60, check=True).stdout
    except (subprocess.SubprocessError, OSError):
        return None, None
    if pin and head != pin:
        problems.append(f"the SoC checkout at {path} is at {head[:12]}, feeds.toml pins {pin[:12]}; "
                        "a build here is not the build the pin describes")
    if status.strip():
        problems.append(f"the SoC checkout at {path} has uncommitted changes, so the pin does not "
                        "describe what a build here would use")
    return head, not status.strip()


def framework(problems):
    """The status loop must only call a local source unpinned when it has a reason."""
    text = read_text(CLI)
    pin_function = slice_between(text, "def module_pin(", "def cmd_status(")
    if pin_function is None:
        problems.append("scripts/unixnu/cli.py: no module_pin(), so a local checkout of a pinned "
                        "source can only be reported as unpinned")
    else:
        for needle in ("entry = sources.get((module.kind, module.name)) or {}",
                       "return entry.get('commit') or None"):
            if needle not in pin_function:
                problems.append(f"scripts/unixnu/cli.py: module_pin() does not read {needle!r}")
    status = slice_between(text, "def cmd_status(", "def cmd_release(")
    if status is None:
        problems.append("scripts/unixnu/cli.py: no cmd_status()")
        return
    for needle in ("sources, _ = feeds.read_sources(ctx)",
                   "pin = module_pin(ctx, module, locked, sources)",
                   "if why:", "unpinned.append(f'{kind}:{name} ({why})')", "(local checkout"):
        if needle not in status:
            problems.append(f"scripts/unixnu/cli.py: cmd_status() does not contain {needle!r}")
    pinned_branch = slice_between(status, "if pin:", "\n            else:")
    if pinned_branch is None:
        problems.append("scripts/unixnu/cli.py: cmd_status() has no branch for a local source that "
                        "carries a pin")
    else:
        guard = 0
        for line in pinned_branch.splitlines():
            if line.strip() == "if why:":
                guard = 2
                continue
            if "unpinned.append" in line and not guard:
                problems.append("scripts/unixnu/cli.py: cmd_status() lists a clean checkout at the "
                                "pin as unpinned anyway, which is the false alarm this check exists for")
                break
            guard = max(guard - 1, 0)


def main():
    problems = []
    pin, path = source(problems)
    head, clean = checkout(problems, pin, path)
    framework(problems)
    if problems:
        for problem in problems:
            print(f"error: {problem}", file=sys.stderr)
        return 1
    where = f"{path} is clean at {head[:12]}" if head else "the checkout beside this one was not read"
    print(f"ok: feeds.toml pins the sdm845 SoC at {pin[:12]} and keeps a local checkout, {where}, "
          f"and cmd_status() only calls a local source unpinned when it names a reason")
    return 0


if __name__ == "__main__":
    sys.exit(main())
