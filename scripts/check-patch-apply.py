#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Dry-run every kernel patch against the XNU revision the OS profile pins.

The Linux runner applies `board.toml`'s four series with `git apply` and stops at
the first rejected hunk.  That costs a toolchain install and a full fetch/tree
before it says anything, and the error names a file, not a patch.  This tool
reproduces the same sequence locally: it reads the profile's `xnu_revision`,
fetches only the files the patches touch from raw.githubusercontent.com (through
HTTPS_PROXY when one is set), and applies the four series in order in a scratch
tree.  It needs the network and a `git` on PATH, so it is a developer tool, not a
step in `scripts/run-checks.py`.

Usage:
    python scripts/check-patch-apply.py            # fetch and apply
    python scripts/check-patch-apply.py --keep     # leave the scratch tree in place
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import tomllib
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WORK = ROOT.parent
FRAMEWORK = WORK / "UniXNU-fmt2"
SOC = WORK / "UniXNU-sdm845-common"
RAW = "https://raw.githubusercontent.com/apple-oss-distributions/xnu/{rev}/{path}"
PROXY = os.environ.get("HTTPS_PROXY") or os.environ.get("https_proxy") or ""
OPENER = urllib.request.build_opener(
    urllib.request.ProxyHandler({"https": PROXY} if PROXY else {})
)


def board() -> dict:
    return tomllib.loads((ROOT / "board.toml").read_text(encoding="utf-8"))


def roots() -> dict[str, Path]:
    profile = board()["board"]["os_profile"]
    return {
        "arch": FRAMEWORK / "profiles" / "arch" / "arm64",
        "os": FRAMEWORK / "profiles" / "os" / profile,
        "soc": SOC,
        "device": ROOT,
    }


def pinned_revision() -> str:
    profile = board()["board"]["os_profile"]
    data = tomllib.loads((FRAMEWORK / "profiles" / "os" / profile / "profile.toml").read_text(encoding="utf-8"))
    return data["os"]["xnu_revision"]


def patches() -> list[tuple[str, Path]]:
    table = roots()
    out: list[tuple[str, Path]] = []
    for entry in board()["kernel"]["patch_series"]:
        layer, sep, rel = entry.partition(":")
        if not sep:
            layer, rel = "device", entry
        series = table[layer] / rel
        for line in series.read_text(encoding="utf-8").splitlines():
            text = line.split("#", 1)[0].strip()
            if not text:
                continue
            ref = text.split()[0]
            if ref.startswith("component:"):
                target = FRAMEWORK / "kits" / ref[len("component:"):]
            elif ":" in ref and ref.split(":", 1)[0] in table:
                prefix, rest = ref.split(":", 1)
                target = table[prefix] / rest
            else:
                target = series.parent / ref
            out.append((layer, target))
    return out


def touched(text: str) -> list[str]:
    names: list[str] = []
    for match in re.finditer(r"^diff --git a/(\S+) b/(\S+)$", text, re.M):
        names.append(match.group(2))
    for match in re.finditer(r"^\+\+\+ b/(\S+)$", text, re.M):
        if match.group(1) not in names:
            names.append(match.group(1))
    return names


def created(text: str) -> set[str]:
    return set(re.findall(r"^--- /dev/null\n\+\+\+ b/(\S+)$", text, re.M))


def fetch(revision: str, path: str, dest: Path) -> None:
    cache = WORK / "tmp" / "xnu-cache" / revision / path
    if cache.exists():
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(cache.read_bytes())
        return
    url = RAW.format(rev=revision, path=path)
    last = None
    for attempt in range(4):
        try:
            with OPENER.open(url, timeout=180) as response:
                data = response.read()
            cache.parent.mkdir(parents=True, exist_ok=True)
            cache.write_bytes(data)
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)
            return
        except OSError as error:  # the proxy drops connections under load
            last = error
            time.sleep(2 + attempt * 3)
    raise OSError(f"cannot fetch {path}: {last}")


def main() -> int:
    git = shutil.which("git")
    if not git:
        print("check-patch-apply: no git on PATH")
        return 1
    revision = pinned_revision()
    entries = patches()
    print(f"{len(entries)} patch(es) against xnu {revision[:12]}")
    base = WORK / "tmp"
    base.mkdir(parents=True, exist_ok=True)
    scratch = Path(tempfile.mkdtemp(prefix="xnu-patch-apply-", dir=str(base)))
    try:
        subprocess.run([git, "init", "-q"], cwd=scratch, check=True)
        fetched: set[str] = set()
        for number, (layer, patch) in enumerate(entries, 1):
            if not patch.is_file():
                print(f"[{number}] {layer}: {patch.name}: patch file missing")
                return 1
            text = patch.read_text(encoding="utf-8", errors="replace")
            make = created(text)
            for name in touched(text):
                if name in fetched or name in make:
                    continue
                try:
                    fetch(revision, name, scratch / name)
                except Exception as error:  # noqa: BLE001
                    print(f"[{number}] {layer}: {patch.name}: cannot fetch {name}: {error}")
                    return 1
                fetched.add(name)
            staged = scratch / (patch.name + ".lf")
            staged.write_bytes(patch.read_bytes().replace(b"\r\n", b"\n"))
            result = subprocess.run([git, "apply", "--whitespace=nowarn", str(staged)],
                                    cwd=scratch, capture_output=True, text=True)
            staged.unlink()
            if result.returncode != 0:
                print(f"[{number}] {layer}: {patch.name}: FAILED")
                print((result.stderr or result.stdout).strip()[:2000])
                return 1
        print(f"ok: all {len(entries)} patch(es) apply in order to xnu {revision[:12]} ({len(fetched)} file(s) fetched)")
        return 0
    finally:
        if "--keep" in sys.argv:
            print(f"scratch tree kept at {scratch}")
        else:
            shutil.rmtree(scratch, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
