#!/usr/bin/env python3
# Copyright (c) 2026 The UniXNU authors. SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the porting record to the tree it describes.

`porting.toml` is a claim about this repository: these files carry this work,
this command measures it, and this number is true.  Nothing in the repository
compiled those sentences until this script existed, so a rename left a dangling
path behind and a new checker could sit unrecorded.  This runs three kinds of
check:

  * shape     -- the keys every area must carry, allowed statuses, unique ids,
                 non-empty lists, no repeated finding;
  * references -- every path and every evidence reference resolves in this
                 checkout, and every automatic check in the
                 `scripts/run-checks.py` table appears in some area's evidence
                 (the other direction -- an evidence row citing a checker that
                 the table does not run -- is refused too);
  * counts    -- the numbers the prose quotes (`MIGRATION.md`'s check count,
                 `ARCHIVES.md`'s handwritten source count and object count) equal
                 what the code and the table actually hold.

The counts are the part that rots quietly: every round of this port has added a
checker or a board source, and each one had to remember to edit a sentence two
files away.  Here that memory is a rule.
"""

from __future__ import annotations

import re
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RECORD = ROOT / "porting.toml"
TABLE = ROOT / "scripts" / "run-checks.py"
BUILD = ROOT / "scripts" / "build-enchilada-gmu.py"
MIGRATION = ROOT / "MIGRATION.md"
ARCHIVES = ROOT / "ARCHIVES.md"
PACKAGE = ROOT / "package"

REQUIRED = ("id", "status", "components", "paths", "inputs", "configuration", "procedure",
            "findings", "completion", "limits", "next_action", "evidence")
LIST_KEYS = ("paths", "inputs", "procedure", "findings", "completion", "limits", "next_action",
             "evidence")
STATUSES = ("planned", "implemented", "host-verified", "device-verified", "not-applicable")
KINDS = ("source", "host", "device")
# A reference is treated as a path in this checkout when its first segment names
# something the repository has at the top level.  Anything else ("unixnu
# status", a URL) is prose or a command and is left alone.
PATH_PREFIXES = {"board.toml", "feeds.toml", "soc.toml", "porting.toml", "MIGRATION.md",
                 "ARCHIVES.md", "PUBLISHING.md", "package", "scripts", "dts", "patches",
                 "configs", "firmware", "drivers", "docs"}

WORDS = {
    "twenty": 20, "twenty-one": 21, "twenty-two": 22, "twenty-three": 23, "twenty-four": 24,
    "twenty-five": 25, "twenty-six": 26, "twenty-seven": 27, "twenty-eight": 28,
    "twenty-nine": 29, "thirty": 30, "thirty-one": 31, "thirty-two": 32, "thirty-three": 33,
    "thirty-four": 34, "thirty-five": 35, "thirty-six": 36, "thirty-seven": 37,
    "thirty-eight": 38, "thirty-nine": 39, "forty": 40, "forty-one": 41, "forty-two": 42,
    "forty-three": 43, "forty-four": 44, "forty-five": 45, "forty-six": 46, "forty-seven": 47,
    "forty-eight": 48, "forty-nine": 49, "fifty": 50, "fifty-one": 51, "fifty-two": 52,
    "fifty-three": 53, "fifty-four": 54, "fifty-five": 55, "fifty-six": 56,
    "fifty-seven": 57, "fifty-eight": 58, "fifty-nine": 59, "sixty": 60, "sixty-one": 61,
    "sixty-two": 62, "sixty-three": 63, "sixty-four": 64, "sixty-five": 65, "sixty-six": 66, "sixty-seven": 67, "sixty-eight": 68, "sixty-nine": 69, "seventy": 70, "seventy-one": 71, "seventy-two": 72, "seventy-three": 73, "seventy-four": 74, "seventy-five": 75, "seventy-six": 76, "seventy-seven": 77, "seventy-eight": 78, "seventy-nine": 79, "eighty": 80, "eighty-one": 81, "eighty-two": 82,
    "eighteen": 18, "nineteen": 19,
}


def mask_comments(text: str) -> str:
    """Replace comment bodies with spaces, keeping every offset."""
    out = list(text)
    index = 0
    length = len(text)
    while index < length:
        if text.startswith("/*", index):
            end = text.find("*/", index + 2)
            end = length if end < 0 else end + 2
            for pos in range(index, end):
                if out[pos] != "\n":
                    out[pos] = " "
            index = end
        elif text.startswith("#", index):
            end = text.find("\n", index)
            end = length if end < 0 else end
            for pos in range(index, end):
                out[pos] = " "
            index = end
        else:
            index += 1
    return "".join(out)


def table_checks() -> list[str]:
    """The script names the workflow's table runs, in order."""
    text = TABLE.read_text(encoding="utf-8")
    return re.findall(r'\("([a-z0-9-]+)",\s*"(check-[a-z0-9-]+\.py)"', text)


def compiled_sources() -> list[str]:
    """The board sources the archive recipe compiles.

    Read from the SOURCES list, not from the whole file: the recipe resolves its package directory
    at runtime (`PACKAGE`), so the literal `package/NAME.c` only survives in comments.
    """
    text = mask_comments(BUILD.read_text(encoding="utf-8"))
    block = text.split("SOURCES = [", 1)[-1].split("]", 1)[0] if "SOURCES = [" in text else text
    written = re.findall(r"\(PACKAGE / '([^']+\.c)'", block)
    if written:
        return written
    return re.findall(r"package/(Sdm845[\w]*\.c)", text)


def is_path_reference(reference: str) -> bool:
    if " " in reference or "://" in reference:
        return False
    first = reference.split("/")[0]
    return first in PATH_PREFIXES


def check_shape(data: dict, problems: list[str]) -> int:
    areas = data.get("area")
    if not isinstance(areas, list) or not areas:
        problems.append("porting.toml has no [[area]] tables")
        return 0
    if data.get("schema_version") != 1:
        problems.append(f"schema_version is {data.get('schema_version')!r}, not 1")
    device = data.get("device")
    if not isinstance(device, dict) or not device.get("name"):
        problems.append("the record does not name its device under [device]")
    seen: set[str] = set()
    for index, area in enumerate(areas):
        name = area.get("id")
        if not name:
            problems.append(f"area {index} has no id")
            continue
        if name in seen:
            problems.append(f"two areas are called {name}")
        seen.add(name)
        missing = [key for key in REQUIRED if key not in area]
        if missing:
            problems.append(f"{name}: missing key(s) {', '.join(missing)}")
        extra = [key for key in area if key not in REQUIRED]
        if extra:
            problems.append(f"{name}: unknown key(s) {', '.join(extra)}")
        if area.get("status") not in STATUSES:
            problems.append(f"{name}: status {area.get('status')!r} is not one of "
                            f"{', '.join(STATUSES)}")
        for key in LIST_KEYS:
            if key == "evidence":
                # Evidence rows are tables, not sentences; check_shape below
                # holds each of them to its own keys.
                continue
            value = area.get(key)
            if not isinstance(value, list) or not value:
                problems.append(f"{name}: {key} is empty")
                continue
            for position, entry in enumerate(value):
                if not isinstance(entry, str) or not entry.strip():
                    problems.append(f"{name}: {key}[{position}] is blank")
        findings = area.get("findings") or []
        if len(set(findings)) != len(findings):
            problems.append(f"{name}: a finding appears twice")
        for row in area.get("evidence") or []:
            if not isinstance(row, dict):
                problems.append(f"{name}: an evidence row is not a table")
                continue
            if row.get("kind") not in KINDS:
                problems.append(f"{name}: evidence kind {row.get('kind')!r} is not one of "
                                f"{', '.join(KINDS)}")
            if not row.get("reference"):
                problems.append(f"{name}: an evidence row has no reference")
            if "result" not in row:
                problems.append(f"{name}: evidence for {row.get('reference')} has no result")
            # The framework's porting-record gate (scripts/porting-record.py in
            # UniXNU-fmt2) accepts exactly three kinds and demands a command and a
            # 40-hex revision from the two that claim something ran.  Checking only
            # the vocabulary here would let a row through that the real gate refuses,
            # which is what a `command` row did the first time this area grew one.
            if row.get("kind") in ("host", "device"):
                if not row.get("command"):
                    problems.append(f"{name}: {row['kind']} evidence for {row.get('reference')} has no command")
                if not re.fullmatch(r"[0-9a-f]{40}", str(row.get("revision", ""))):
                    problems.append(f"{name}: {row['kind']} evidence for {row.get('reference')} has no 40-hex revision")
    return len(seen)


def check_references(data: dict, problems: list[str]) -> tuple[int, int]:
    paths = 0
    references = 0
    recorded: set[str] = set()
    for area in data["area"]:
        for entry in area.get("paths") or []:
            paths += 1
            if not (ROOT / entry).exists():
                problems.append(f"{area['id']}: {entry} is not in the tree")
        for row in area.get("evidence") or []:
            reference = row.get("reference", "")
            if not reference:
                continue
            references += 1
            if is_path_reference(reference):
                if not (ROOT / reference).exists():
                    problems.append(f"{area['id']}: evidence cites {reference}, which is not in "
                                    f"the tree")
                if reference.startswith("scripts/"):
                    recorded.add(reference.split("/")[-1])
    return paths, references, recorded


def check_table_coverage(recorded: set[str], problems: list[str]) -> int:
    checks = table_checks()
    names = [script for _, script in checks]
    for name in names:
        if name not in recorded:
            problems.append(f"no area records {name}, which the workflow runs")
    for name in sorted(recorded):
        if name.startswith("check-") and name not in names:
            problems.append(f"an area cites {name}, which scripts/run-checks.py does not run")
    return len(names)


def check_counts(names_in_table: int, problems: list[str]) -> tuple[int, int]:
    migration = MIGRATION.read_text(encoding="utf-8")
    match = re.search(r"Measured on this host: ([a-z-]+) checks", migration)
    if match is None:
        problems.append("MIGRATION.md no longer quotes a check count in words")
    else:
        claimed = WORDS.get(match.group(1))
        if claimed is None:
            problems.append(f"MIGRATION.md quotes {match.group(1)!r}, which this script cannot read")
        elif claimed != names_in_table:
            problems.append(f"MIGRATION.md says {match.group(1)} checks, the table runs "
                            f"{names_in_table}")

    sources = compiled_sources()
    unique = list(dict.fromkeys(sources))
    archives = ARCHIVES.read_text(encoding="utf-8")
    match = re.search(r"([a-z-]+) handwritten sources", archives)
    if match is None:
        problems.append("ARCHIVES.md no longer quotes a handwritten source count")
    else:
        claimed = WORDS.get(match.group(1))
        if claimed is None:
            problems.append(f"ARCHIVES.md quotes {match.group(1)!r}, which this script cannot read")
        elif claimed != len(unique):
            problems.append(f"ARCHIVES.md says {match.group(1)} handwritten sources, the board "
                            f"recipe compiles {len(unique)}")

    match = re.search(r"([a-z-]+) handwritten sources\s+plus the generated(.*?)\s*([a-z-]+)\s+objects",
                      archives, re.S)
    if match is None:
        problems.append("ARCHIVES.md no longer quotes an object count")
        generated = 0
    else:
        generated = len(re.findall(r"`([^`]+\.c)`", match.group(2)))
        if generated == 0:
            problems.append("ARCHIVES.md's object sentence names no generated source")
        claimed = WORDS.get(match.group(3))
        if claimed is None:
            problems.append(f"ARCHIVES.md quotes {match.group(3)!r} objects, which this script "
                            f"cannot read")
        elif claimed != len(unique) + generated:
            problems.append(f"ARCHIVES.md says {match.group(3)} objects, the written sources plus "
                            f"the {generated} generated image(s) make {len(unique) + generated}")
    return len(unique), len(unique) + generated


def check_tests(problems: list[str]) -> int:
    """Every compiled source has a host test of the same name."""
    tests = {path.name for path in PACKAGE.glob("test_sdm845*.c")}
    missing = []
    for source in compiled_sources():
        stem = source[:-2]
        wanted = f"test_{stem.lower()}.c"
        if wanted not in tests:
            missing.append(f"{source} (expected package/{wanted})")
    if missing:
        problems.append(f"board sources without their host test: {'; '.join(missing)}")
    return len(tests)


def check_null_headers(problems: list[str]) -> None:
    """A source that says NULL must include the header that defines it.

    Windows headers pull <stddef.h> in through <string.h> and friends; the Linux
    runner's clang does not, so a missing include is invisible here and fatal
    there.  This is not style: it failed CI on a commit where every local build
    passed.
    """
    for path in sorted(PACKAGE.glob("*.c")):
        text = path.read_text(encoding="utf-8")
        if not re.search(r"\bNULL\b", text):
            continue
        if re.search(r"#include\s*<(stddef|stdlib|string|stdio)\.h>", text):
            continue
        problems.append(f"{path.name}: uses NULL without including <stddef.h>, which the Linux runner does not pull in for it")


def main() -> int:
    problems: list[str] = []
    data = tomllib.loads(RECORD.read_text(encoding="utf-8"))
    areas = check_shape(data, problems)
    paths, references, recorded = check_references(data, problems)
    in_table = check_table_coverage(recorded, problems)
    sources, objects = check_counts(in_table, problems)
    tests = check_tests(problems)
    check_null_headers(problems)

    if problems:
        for problem in problems:
            print(f"FAIL: {problem}")
        return 1
    print(f"ok: porting.toml's {areas} areas describe {paths} paths and {references} evidence rows "
          f"that all resolve, cite every one of the {in_table} checks the workflow runs and nothing "
          f"it does not, and the prose counts agree with the tree ({in_table} checks, {sources} "
          f"handwritten board sources, {objects} objects, {tests} host tests)")
    return 0


if __name__ == "__main__":
    sys.exit(main())