#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the kernel patch series list against the layers a build actually needs.

`board.toml`'s `[kernel] patch_series` is an ordinary array: it REPLACES the
arch profile's list instead of extending it (docs/porting/soc-support.md: "tables
merge by key, while ordinary arrays replace earlier arrays").  A board that
forgets one entry silently builds without that layer -- the first kernel run of
this repository dropped the 56 arm64 patches and died in `genassym.c` on a
duplicate `reserved10`, then in `necp_client.c` on a header the arch series
rewrites.  Neither error mentions a patch.

So this check reads the list and the files it names:

  1. the four layer prefixes appear, in the order a build applies them:
     arch, soc, os, device;
  2. every reference resolves to a series file, and every entry in each series
     resolves to a patch file beside it;
  3. the arch series is not empty (this board pins an xnu-10063 profile, which is
     the revision that series was written for), and neither the OS nor the
     device series is empty;
  4. no patch file name is claimed by two layers: the arch series already
     carries the owner-boot patches, so a device series that repeats them
     would make the second `git apply` fail with "patch does not apply";
  5. the device directory holds no patch file the device series does not name:
     a patch nobody applies reads as coverage but changes nothing.

Exit status is 0 only when all five hold; each failure names the file a reader
needs to open.
"""

from __future__ import annotations

import re
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WORK = ROOT.parent
FRAMEWORK = WORK / "UniXNU-fmt2"
SOC = WORK / "UniXNU-sdm845-common"

LAYERS = ("arch", "soc", "os", "device")
MINIMUM = {"arch": 40, "os": 1, "device": 1}
PREFIX = re.compile(r"^(arch|soc|os|device):(.+)$")


def profile_roots() -> dict[str, Path]:
    roots: dict[str, Path] = {"soc": SOC, "device": ROOT}
    arch_profiles = sorted((FRAMEWORK / "profiles" / "arch").glob("*/profile.toml"))
    if arch_profiles:
        roots["arch"] = arch_profiles[0].parent
    os_profiles = sorted((FRAMEWORK / "profiles" / "os").glob("*/profile.toml"))
    if os_profiles:
        roots["os"] = os_profiles[0].parent
    return roots


def series_entries(series: Path) -> list[tuple[int, str]]:
    entries = []
    for number, line in enumerate(series.read_text(encoding="utf-8").splitlines(), 1):
        text = line.split("#", 1)[0].strip()
        if text:
            entries.append((number, text))
    return entries


def resolve_entry(series: Path, entry: str) -> Path:
    """Mirror scripts/unixnu/patches.py: prefixed entries resolve against the profile roots."""
    head, _, rest = entry.partition(":")
    if head == "component":
        return FRAMEWORK / "kits" / rest
    roots = profile_roots()
    if head in roots:
        return roots[head] / rest
    return series.parent / entry


def check(problems: list[str]) -> tuple[list[tuple[str, Path]], int]:
    board = tomllib.loads((ROOT / "board.toml").read_text(encoding="utf-8"))
    kernel = board.get("kernel") or {}
    references = kernel.get("patch_series")
    if not isinstance(references, list) or not references:
        problems.append("board.toml [kernel] patch_series is missing or empty; the build would apply no patches")
        return [], 0

    roots = profile_roots()
    resolved: list[tuple[str, Path]] = []
    for reference in references:
        match = PREFIX.match(str(reference))
        if not match:
            problems.append(f"board.toml [kernel] patch_series entry {reference!r} does not name a layer "
                            "(arch:, soc:, os: or device:)")
            continue
        layer, relative = match.groups()
        base = roots.get(layer)
        if base is None:
            problems.append(f"board.toml [kernel] patch_series entry {reference!r}: no {layer} profile is present "
                            "in this checkout")
            continue
        series = base / relative
        if not series.is_file():
            problems.append(f"board.toml [kernel] patch_series entry {reference!r} resolves to {series}, which "
                            "does not exist")
            continue
        resolved.append((layer, series))

    layers = [layer for layer, _ in resolved]
    for wanted in LAYERS:
        if wanted not in layers:
            problems.append(f"board.toml [kernel] patch_series is missing the {wanted} layer "
                            "(an ordinary array replaces the profile's own list, so it has to repeat every layer)")
    if layers != [layer for layer in LAYERS if layer in layers]:
        problems.append(f"board.toml [kernel] patch_series applies the layers out of order: {' -> '.join(layers)}; "
                        f"a build applies {' -> '.join(LAYERS)}")

    total = 0
    seen: dict[str, tuple[str, Path]] = {}
    for layer, series in resolved:
        entries = series_entries(series)
        total += len(entries)
        minimum = MINIMUM.get(layer, 0)
        if len(entries) < minimum:
            problems.append(f"{series}: {len(entries)} patch(es), but the {layer} layer needs at least {minimum}; "
                            "the layer would be present in name only")
        for number, entry in entries:
            target = resolve_entry(series, entry)
            if not target.is_file():
                problems.append(f"{series}:{number}: {entry} does not resolve to a patch in this checkout")
                continue
            first = seen.get(target.name)
            if first and first[1].resolve() != target.resolve():
                problems.append(f"{series}:{number}: {target.name} is already applied by the {first[0]} layer "
                                f"({first[1]}); two layers applying the same patch makes the second `git apply` fail")
            else:
                seen[target.name] = (layer, target)
    return resolved, total


def check_orphans(resolved: list[tuple[str, Path]], problems: list[str]) -> None:
    """A patch file nobody applies is worse than a missing one: it looks like coverage."""
    device = next((series for layer, series in resolved if layer == "device"), None)
    if device is None:
        return
    named = {basename for _, entry in series_entries(device) for basename in [Path(entry).name]}
    for path in sorted(device.parent.glob("*.patch")):
        if path.name not in named:
            problems.append(f"patches/xnu/{path.name} is not named by the device series; a patch nobody applies "
                            "reads as coverage but changes nothing")


def main() -> int:
    problems: list[str] = []
    resolved, total = check(problems)
    check_orphans(resolved, problems)
    if problems:
        for problem in problems:
            print(f"FAIL: {problem}")
        print(f"check-patch-series: {len(problems)} problem(s)")
        return 1
    counts = ", ".join(f"{layer} {len(series_entries(series))}" for layer, series in resolved)
    print(f"ok: board.toml applies the four kernel patch layers in order ({counts}), {total} patch(es) in all, "
          "every entry in every series names a file beside it, and the device directory holds no patch the "
          "series does not name")
    return 0


if __name__ == "__main__":
    sys.exit(main())
