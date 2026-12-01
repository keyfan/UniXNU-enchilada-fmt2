#!/usr/bin/env python3
"""Separate the board's XNU delta from the patches that touch early boot.

The kernel stops somewhere after `PE_init_platform` returns and before the
next stage reports anything (measured with the entry probe: reset after the
call in `_arm_init` fires, reset after `_arm_vm_init` does not).  Before
bisecting builds it is worth knowing which side of the tree can even be
guilty.

Two facts are checkable here.  First, none of this repository's eight board
patches touches the early path -- `osfmk/arm/`, `pexpert/`, `osfmk/kern/startup.c`
-- so the board delta cannot explain the hang.  Second, the arch profile's
series does: nine of its fifty-seven patches land on those files, and three of
them land on the exact functions the probe has been walking through
(`native-4k-user-abi.patch` edits `osfmk/arm/arm_init.c`,
`native-dt-panic-region.patch` edits `pexpert/arm/pe_init.c`, and
`native-panic-reset.patch` edits `pexpert/arm/pe_init.c` and its header).  The
table below pins that set, so a new patch entering the early path is a decision
recorded here rather than a surprise during a boot bisect.
"""
import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
BOARD_SERIES = ROOT / "patches" / "xnu"
FRAMEWORK = pathlib.Path(__file__).resolve().parents[2] / "UniXNU-fmt2"

EARLY = ("osfmk/arm/", "pexpert/", "osfmk/kern/startup.c")

# The shared patches that touch the early path, and the files they touch.
# Every name has to be in the arch series and touch exactly these files.
SHARED = {
    "cxx-flag-dependencies.patch": ("pexpert/conf/Makefile.template",),
    "native-4k-bootstrap-capacity.patch": ("osfmk/arm/pmap/pmap.h",),
    "native-4k-user-abi.patch": ("osfmk/arm/arm_init.c", "osfmk/arm/commpage/commpage.c"),
    "native-arm-pan.patch": ("pexpert/pexpert/arm64/BCM2837.h",),
    "native-dt-panic-region.patch": ("pexpert/arm/pe_init.c",),
    "native-panic-reset.patch": ("pexpert/arm/pe_init.c", "pexpert/pexpert/pexpert.h"),
    "native-trust-cache-runtime.patch": ("osfmk/kern/startup.c",),
    "non-apple-iommu-bootstrap.patch": ("osfmk/arm/pmap/pmap.c",),
    "non-apple-pmap-field.patch": ("osfmk/arm/pmap/pmap.h",),
    "zzx-pmap-sync-64bit-pa.patch": ("osfmk/arm/pmap/pmap.c",),
}

TOUCHED = re.compile(r"^\+\+\+ (?:b/)?(\S+)", re.M)


def series_files(series):
    if not series.exists():
        return None
    names = []
    for line in series.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if line and not line.startswith("#"):
            names.append(line)
    return names


def touched(path):
    text = path.read_text(encoding="utf-8", errors="replace")
    return [match.group(1) for match in TOUCHED.finditer(text)]


def early(files):
    return tuple(sorted(name for name in files if name.startswith(EARLY)))


def check_board(problems):
    series = series_files(BOARD_SERIES / "series")
    if series is None:
        problems.append("patches/xnu/series is missing")
        return 0
    patches = sorted(BOARD_SERIES.glob("*.patch"))
    names = {path.name for path in patches}
    if names != set(series) - {"series"}:
        problems.append("patches/xnu/series and the .patch files disagree")
    for path in patches:
        files = touched(path)
        if not files:
            problems.append(f"{path.name} names no file")
            continue
        on_early = early(files)
        if on_early:
            problems.append(f"{path.name} touches the early path: {', '.join(on_early)}")
    return len(patches)


def check_shared(framework, problems):
    arch = framework / "profiles" / "arch" / "arm64" / "patches" / "xnu" / "series"
    names = series_files(arch)
    if names is None:
        problems.append(f"{arch} is missing; pass --framework")
        return 0
    base = arch.parent
    seen = {}
    for name in names:
        path = (base / name).resolve()
        if not path.exists():
            problems.append(f"{name} is in the series but not on disk")
            continue
        on_early = early(touched(path))
        if on_early:
            seen[path.name] = on_early
    for name, files in SHARED.items():
        if name not in seen:
            problems.append(f"{name} is pinned as an early-path patch but no longer touches one")
        elif tuple(sorted(files)) != seen[name]:
            problems.append(f"{name} touches {', '.join(seen[name])}, the table says {', '.join(files)}")
    for name, files in seen.items():
        if name not in SHARED:
            problems.append(f"{name} touches the early path and is not pinned")
    return len(seen)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--framework", type=pathlib.Path, default=FRAMEWORK)
    args = parser.parse_args()
    problems = []
    board = check_board(problems)
    shared = check_shared(args.framework, problems)
    for problem in problems:
        print(f"FAIL: {problem}")
    if problems:
        return 1
    print(f"ok: the board's {board} XNU patches touch no file on the early-boot path, and the "
          f"{shared} shared patches that do are pinned by name and file -- so a hang between "
          f"PE_init_platform and arm_vm_init is the arch profile's question, not this repository's")
    return 0


if __name__ == "__main__":
    sys.exit(main())
