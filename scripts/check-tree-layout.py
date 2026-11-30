#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold every directory this board's scripts read to the tree that a build assembles.

`unixnu tree` does not copy the device repository: it links the module directories it
resolved (drivers, kits, patches, refer, package) and the framework's `.cache/firmware`,
then copies every `scripts/` directory over the tree's own.  A script that is copied into
the tree resolves `ROOT` to the TREE, so any other top-level directory it reads has to be
present there as well.

That gap cost a full kernel run: `scripts/gen-gmu-firmware.py` reads
`ROOT / 'firmware' / 'a630_gmu.bin'`, the tree carried no `firmware/`, and the archive
step died with

    FileNotFoundError: .../tree/firmware/a630_gmu.bin

after the toolchain, the defconfig, the fetch, the tree, the XNU bootstrap and every
patch had already passed -- a `FileNotFoundError` twenty minutes into a six-hour job.

So this check reads the two sides and refuses to let them drift:

  1. the framework's `scripts/unixnu/tree.py` still carries the board directories it
     does not own (the loop that links every remaining top-level device directory),
     and still lists the same directories as provided;
  2. every top-level directory the device's own scripts read through `ROOT` is one the
     assembled tree has: a module directory, one of the tree's own (`build`, `scripts`,
     `.cache`), or a board directory that exists in this repository and is therefore
     carried;
  3. nothing in that list is a directory the tree's rule deliberately skips, which is
     how the original defect would have read if the rule had existed then;
  4. no recipe takes its board sources from `ROOT / 'package'`: in the assembled tree
     `package/` is the BASE repository's package and the board's own sources live under
     `kits/<board.kit>/`, so a recipe that spells the device layout fails there with
     `missing source: .../tree/package/Sdm845Gcc.c` after every patch has applied.

Exit status is 0 only when all four hold; each failure names the script, the directory
and the reason a build would not find it.
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
DEFAULT_FRAMEWORK = ROOT.parent / "UniXNU-fmt2"

# Directories `unixnu tree` supplies by itself, whatever the device repository holds.
MODULES = ("drivers", "kits", "patches", "refer", "package")
TREE_OWNED = ("build", "scripts", ".cache")
# Directories no script should resolve through ROOT, because they are not part of a build.
NOT_DATA = (".git",)

READ = re.compile(r"ROOT\s*/\s*['\"]([^'\"]+)['\"]")
PROVIDED = re.compile(r"provided\s*=\s*\{(?P<body>[^}]*)\}", re.S)
CARRIES = re.compile(r"for\s+child\s+in\s+sorted\(ctx\.device\.iterdir\(\)\)")
# A recipe's source list, and the two ways it may name a board source directory.
SOURCES = re.compile(r"SOURCES\s*=\s*\[(?P<body>[^\]]*)\]", re.S)
BOARD_PACKAGE = re.compile(r"ROOT\s*/\s*['\"]package['\"/]")
RESOLVED = re.compile(r"^(BOARD|PACKAGE)\s*=", re.M)
# Validators run from the repository, never from a tree: CI invokes them at the checkout
# root and `unixnu tree` copies them only so a tree can be checked the same way.  Their
# ROOT-relative reads (board.toml, MIGRATION.md, the workflow file) are therefore not a
# statement about what a build needs.  The build's own recipes are.
VALIDATOR = re.compile(r"^(check-[\w-]+\.py|run-checks\.py)$")


def top(name: str) -> str:
    """The first path component: only top-level directories matter to the tree."""
    return name.split("/")[0]


def quoted(body: str) -> set[str]:
    return set(re.findall(r"['\"]([^'\"]+)['\"]", body))


def read(path: pathlib.Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")


def check_framework(tree_py: pathlib.Path, problems: list[str]) -> set[str]:
    """The rule itself: the carry loop and the set of directories it leaves alone."""
    if not tree_py.is_file():
        problems.append(f"{tree_py}: the framework has no tree assembler here")
        return set()
    text = read(tree_py)
    if not CARRIES.search(text):
        problems.append(
            "scripts/unixnu/tree.py: the board directories are not carried into the tree; "
            "a copied script that reads one of them fails with FileNotFoundError"
        )
    match = PROVIDED.search(text)
    if match is None:
        problems.append("scripts/unixnu/tree.py: the provided-directory set is not named, so "
                        "this check cannot tell which directories the tree leaves to modules")
        return set()
    provided = quoted(match.group("body"))
    if not provided:
        problems.append("scripts/unixnu/tree.py: the provided-directory set is empty")
    return provided


def read_directories(problems: list[str]) -> dict[str, list[str]]:
    """Every top-level directory the device's build recipes resolve through ROOT."""
    seen: dict[str, list[str]] = {}
    for script in sorted((ROOT / "scripts").glob("*.py")):
        if VALIDATOR.match(script.name):
            continue
        for name in READ.findall(read(script)):
            seen.setdefault(top(name), []).append(script.name)
    if not seen:
        problems.append("scripts/: no recipe reads a directory through ROOT, which cannot be true")
    return seen


def check_directories(seen: dict[str, list[str]], provided: set[str],
                      problems: list[str]) -> list[str]:
    carried = []
    for name, scripts in sorted(seen.items()):
        who = ", ".join(sorted(set(scripts)))
        if name in NOT_DATA:
            problems.append(f"{who} reads {name}/ through ROOT; that is repository metadata, "
                            "not build input")
            continue
        if name in MODULES:
            continue
        if name in TREE_OWNED:
            continue
        if name in provided:
            problems.append(
                f"{who} reads {name}/ through ROOT, and scripts/unixnu/tree.py leaves {name}/ "
                "out of the assembled tree: a copied script resolves ROOT to the tree, so the "
                "build fails with FileNotFoundError"
            )
            continue
        if not (ROOT / name).is_dir():
            problems.append(f"{who} reads {name}/ through ROOT, and {name}/ is not a directory "
                            "in this repository")
            continue
        carried.append(name)
    return carried


def check_sources(problems: list[str]) -> list[str]:
    """No recipe may take its board sources from `ROOT / 'package'`.

    In the assembled tree `package/` is the base repository's package, and the board's own
    sources are linked under `kits/<board.kit>/`; a recipe that spells the device layout
    fails there with `missing source: .../tree/package/Sdm845Gcc.c`.
    """
    resolved = []
    for script in sorted((ROOT / "scripts").glob("*.py")):
        if VALIDATOR.match(script.name):
            continue
        text = read(script)
        block = SOURCES.search(text)
        if block is None or "Sdm845" not in block.group("body"):
            continue
        body = block.group("body")
        if BOARD_PACKAGE.search(body):
            problems.append(
                f"{script.name}: takes its sources from ROOT / 'package', which is the base "
                "repository's package in the assembled tree; resolve the board package first "
                "(the tree links it at kits/<board.kit>/)"
            )
            continue
        names = set(RESOLVED.findall(text))
        if not names:
            problems.append(
                f"{script.name}: compiles board sources without resolving the board package; "
                "in the assembled tree they live under kits/<board.kit>/, not package/"
            )
            continue
        if not names & set(re.findall(r"\b(BOARD|PACKAGE)\b", body)):
            problems.append(
                f"{script.name}: resolves a board package but its source list does not use it"
            )
            continue
        resolved.append(script.name)
    return resolved


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--framework", type=pathlib.Path, default=DEFAULT_FRAMEWORK)
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args(argv)

    problems: list[str] = []
    tree_py = args.framework / "scripts" / "unixnu" / "tree.py"
    provided = check_framework(tree_py, problems)
    seen = read_directories(problems)
    carried = check_directories(seen, provided, problems)
    resolved = check_sources(problems)

    for problem in problems:
        print(f"FAIL: {problem}")
    if problems:
        return 1
    if not args.quiet:
        print(f"ok: the tree carries the {len(carried)} board director"
              f"{'y' if len(carried) == 1 else 'ies'} this board's scripts read through ROOT "
              f"({', '.join(carried)}), {len(seen) - len(carried)} directory reference(s) are "
              f"modules or the tree's own, scripts/unixnu/tree.py still links what it does "
              f"not own, and {len(resolved)} recipe(s) resolve the board package instead of "
              f"assuming package/ ({', '.join(resolved)})")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
