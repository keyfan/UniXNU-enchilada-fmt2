#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the board archive recipe to the sources the package actually holds.

`scripts/build-enchilada-gmu.py` compiles the board's own C files into
`build/enchilada-gmu/libEnchiladaGmu.a`, and `board.toml` force-loads that archive into the
kernel.  Two silent failures are possible and neither is visible from a passing build:

  * a source in `package/` that the recipe does not list is simply never compiled, so a
    function the board calls is missing at link time (the driver archive had exactly this
    defect: nineteen of twenty-six objects, and only the Linux recipe's own audit caught
    it);
  * an object in the recipe whose source does not exist fails the archive step itself.

The generated images (`Sdm845GmuFirmware.c`, `Sdm845SqeFirmware.c`) are written into the
build directory by their generators, so they are not package sources and must not be listed
as such.

Exit status is 0 only when the two sets agree, every object name matches its source, and
the archive the recipe produces is the one `board.toml` force-loads.
"""

from __future__ import annotations

import pathlib
import re
import sys
import tomllib

ROOT = pathlib.Path(__file__).resolve().parents[1]
BUILD = ROOT / "scripts" / "build-enchilada-gmu.py"
BOARD = ROOT / "board.toml"
PACKAGE = ROOT / "package"

GENERATED = ("Sdm845GmuFirmware.c", "Sdm845SqeFirmware.c")
ARCHIVE = "build/enchilada-gmu/libEnchiladaGmu.a"

# pipa's Adreno 650 cold start, kept as the reference the SDM845 port was derived from. It
# names the SM8250 GMU block (0x3d6a000), not this board's (0x506a000), so it must never be
# compiled into this archive and must say so before its first declaration.
REFERENCE = ("A650Gmu.c", "A650Gmu.h")
BANNER = "REFERENCE ONLY"

WORDS = {
    "twenty": 20, "twenty-one": 21, "twenty-two": 22, "twenty-three": 23,
    "twenty-four": 24, "twenty-five": 25, "twenty-six": 26, "twenty-seven": 27,
    "twenty-eight": 28, "twenty-nine": 29, "thirty": 30,
}
COUNT = re.compile(r"The ([a-z-]+) board sources")

ENTRY = re.compile(r"\((?:PACKAGE|ROOT / 'package') / '([^']+\.c)',\s*OUT / '([^']+\.o)'\)")


def package_sources(problems: list[str]) -> set[str]:
    if not PACKAGE.is_dir():
        problems.append("package/: the board package directory does not exist")
        return set()
    names = {path.name for path in PACKAGE.glob("Sdm845*.c")} - set(GENERATED)
    if not names:
        problems.append("package/: no Sdm845*.c source is here, which cannot be true")
    return names


def recipe_sources(text: str, problems: list[str]) -> dict[str, str]:
    if "SOURCES = [" not in text:
        problems.append("scripts/build-enchilada-gmu.py: the source list is not named SOURCES")
        return {}
    block = text.split("SOURCES = [", 1)[1].split("]", 1)[0]
    entries = ENTRY.findall(block)
    if not entries:
        problems.append("scripts/build-enchilada-gmu.py: the source list is empty")
        return {}
    listed: dict[str, str] = {}
    for source, obj in entries:
        if source in listed:
            problems.append(f"scripts/build-enchilada-gmu.py: {source} is listed twice")
        listed[source] = obj
    return listed


def check_reference(listed: dict[str, str], problems: list[str]) -> None:
    """The Adreno 650 copy is documentation, not a module of this board."""
    for name in REFERENCE:
        if name in listed:
            problems.append(
                f"scripts/build-enchilada-gmu.py: {name} is compiled into this archive; the "
                "board's cold start is Sdm845Gmu.c and the reference copy is SM8250 code"
            )
    for name in REFERENCE:
        path = PACKAGE / name
        if not path.is_file():
            problems.append(f"package/{name}: the reference copy is gone; delete this rule with it")
            continue
        head = path.read_text(encoding="utf-8", errors="replace").splitlines()[:10]
        if not any(BANNER in line for line in head):
            problems.append(
                f"package/{name}: it does not carry {BANNER!r} in its first ten lines, so the "
                "next editor can mistake it for this board's own cold start"
            )
    for path in sorted(PACKAGE.glob("*.[ch]")):
        if path.name in REFERENCE:
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        if re.search(r'#\s*include\s+"A650Gmu\.h"', text):
            problems.append(
                f"package/{path.name}: it includes the reference header; the board's is "
                "Sdm845Gmu.h"
            )


def check_prose(text: str, written: set[str], problems: list[str]) -> None:
    """The recipe says in prose how many board sources it builds; the list is the truth."""
    match = COUNT.search(text)
    if match is None:
        problems.append("scripts/build-enchilada-gmu.py: it no longer says how many board sources it builds")
        return
    word = match.group(1)
    if word not in WORDS:
        problems.append(f"scripts/build-enchilada-gmu.py: it says {word!r} board sources, which this check cannot read")
    elif WORDS[word] != len(written):
        problems.append(
            f"scripts/build-enchilada-gmu.py: it says {word!r} board sources and package/ holds "
            f"{len(written)}"
        )


def check_objects(listed: dict[str, str], problems: list[str]) -> None:
    for source, obj in sorted(listed.items()):
        expected = source[:-2] + ".o"
        if obj != expected:
            problems.append(
                f"scripts/build-enchilada-gmu.py: {source} is compiled to {obj}, "
                f"which is not {expected}"
            )


def check_language(text: str, problems: list[str]) -> None:
    """The record is an Objective-C++ compile; the board sources are C and must stay C."""
    if "'-xc++'" not in text or "command.append('-xc')" not in text:
        problems.append(
            "scripts/build-enchilada-gmu.py: the XNU record's `-xc++` is not translated to "
            "`-xc`, so plain C sources are compiled as C++ and C constructs the kernel "
            "accepts are rejected"
        )
    if "startswith('-std=gnu++')" not in text or "'-std=gnu11'" not in text:
        problems.append(
            "scripts/build-enchilada-gmu.py: the C++ language standard is not replaced with "
            "a C one"
        )
    if "CXX_ONLY" not in text:
        problems.append(
            "scripts/build-enchilada-gmu.py: the C++-only flags are not named, so the C "
            "compile would still receive them"
        )


def check_archive(problems: list[str]) -> str:
    text = BUILD.read_text(encoding="utf-8")
    if "OUT = ROOT / 'build/enchilada-gmu'" not in text:
        problems.append("scripts/build-enchilada-gmu.py: the object directory is not build/enchilada-gmu")
    if "archive = OUT / 'libEnchiladaGmu.a'" not in text:
        problems.append("scripts/build-enchilada-gmu.py: the archive is not libEnchiladaGmu.a")
    if not BOARD.is_file():
        problems.append("board.toml: the board description is missing")
        return ARCHIVE
    data = tomllib.loads(BOARD.read_text(encoding="utf-8"))
    archives = data.get("kernel", {}).get("archives", [])
    if "build-enchilada-gmu.py" not in archives:
        problems.append(
            "board.toml: [kernel] archives does not name build-enchilada-gmu.py, so the "
            "objects this recipe builds never reach the kernel"
        )
    defconfig = ROOT / "configs" / "enchilada_defconfig"
    if not defconfig.is_file():
        problems.append("configs/enchilada_defconfig: the link configuration is missing")
        return ARCHIVE
    link = defconfig.read_text(encoding="utf-8")
    literal = "{tree}/" + ARCHIVE
    if literal not in link:
        problems.append(
            f"configs/enchilada_defconfig: CONFIG_XNU_EXTRA_LD_ARCHIVES does not force-load "
            f"{literal}, so the archive is built and never linked"
        )
    return ARCHIVE


def main(argv: list[str]) -> int:
    problems: list[str] = []
    text = BUILD.read_text(encoding="utf-8")
    listed = recipe_sources(text, problems)
    written = package_sources(problems)
    for missing in sorted(written - set(listed)):
        problems.append(
            f"scripts/build-enchilada-gmu.py: package/{missing} is not compiled; a board "
            "function it defines would be missing at link time"
        )
    for phantom in sorted(set(listed) - written):
        if phantom not in GENERATED:
            problems.append(
                f"scripts/build-enchilada-gmu.py: package/{phantom} is listed but does not exist"
            )
    check_objects(listed, problems)
    check_language(text, problems)
    check_reference(listed, problems)
    check_prose(text, written, problems)
    archive = check_archive(problems)

    for problem in problems:
        print(f"FAIL: {problem}")
    if problems:
        return 1
    print(f"ok: the board archive compiles all {len(listed)} Sdm845 sources in package/ "
          f"(none omitted, none phantom, every object named after its source) into {archive}, "
          f"which board.toml force-loads, and the Adreno 650 reference "
          f"({', '.join(REFERENCE)}) is marked {BANNER!r} and compiled nowhere")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
