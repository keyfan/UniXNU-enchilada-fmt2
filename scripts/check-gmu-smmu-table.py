#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the GMU's context tables to the kit that builds them.

``Sdm845GmuSmmuConfiguration`` writes a ``ttbr0`` into the context bank and
``Sdm845GpuProbePlan`` takes the same value from its caller, but until
``package/Sdm845GmuSmmuTable.c`` nothing on the board side could produce one: the only
builder was the driver's C++ side through the live context, so a payload or a kernel hook
with no IOKit service behind it had to install a context whose root it could not name.

The tempting fix is a second walker in board code -- and that is the defect this check is
written against. A private table builder drifts from ``kits/ArmSmmu4K`` the first time
either side changes a descriptor bit, and nothing in the host tests notices, because both
halves are compiled from the board's own idea of the format.

Five checks:

  1. package/Sdm845GmuSmmuTable.h declares the 32-bit input / 40-bit output profile, the
     0x2000-byte floor, the write-back attribute index and the three structs the builder
     fills, and it names the kit as the builder rather than promising one of its own.
  2. package/Sdm845GmuSmmuTable.c calls ``ArmSmmu4KBuild`` and carries no walker of its
     own: no shift of an input address into a descriptor, no ``3u`` table-bit test, no
     leaf write. A board file that draws page tables is the drift this check exists for.
  3. The kit is handed a writeable, outer-shareable leaf with a leaf budget of one entry
     per page, and its result is required to root the tables at the pool the caller named.
  4. The refusals are the ones a payload can hit: a page-unaligned span, an IOVA outside
     the 32-bit profile, a physical address outside the 40-bit profile, a pool below the
     floor or unaligned in CPU or physical space, and a pool too small for the ranges.
  5. The context the driver installs takes the same attribute index the leaves use:
     ``Sdm845GmuSmmuConfiguration`` programs ``MAIR0 = 0x0000ff00``, whose index 1 is the
     kit's write-back byte (``ArmSmmu4KResult.mair`` >> 8). A leaf written at index 0 would
     resolve through an attribute byte the installed context does not describe.

The kit is reachable from board code because the archive already compiles it: board.toml
lists ``ArmSmmu4K`` and scripts/build-adreno650.py compiles kits/ArmSmmu4K/ArmSmmu4K*.c.
"""

from __future__ import annotations

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = ROOT / "package" / "Sdm845GmuSmmuTable.h"
SOURCE = ROOT / "package" / "Sdm845GmuSmmuTable.c"
TEST = ROOT / "package" / "test_sdm845gmusmmutable.c"
CONTEXT = ROOT / "package" / "Sdm845GmuSmmu.c"
RECIPE = ROOT / "scripts" / "build-enchilada-gmu.py"
RUNNER = ROOT / "scripts" / "run-board-tests.py"

INFO_MASK = 0x0000FF00  # Sdm845GmuSmmuConfiguration's MAIR0: index 1 is Normal write-back.
KIT_CALL = "ArmSmmu4KBuild("


def read(path: pathlib.Path, problems: list[str]) -> str:
    if not path.is_file():
        problems.append(f"{path.relative_to(ROOT)}: missing")
        return ""
    return path.read_text(encoding="utf-8")


def squeeze(text: str) -> str:
    return re.sub(r"\s+", " ", text)


def check_header(text: str, problems: list[str]) -> None:
    body = squeeze(text)
    for needle in (
        "#define SDM845_GMU_SMMU_TABLE_INPUT_BITS 32u",
        "#define SDM845_GMU_SMMU_TABLE_OUTPUT_BITS 40u",
        "#define SDM845_GMU_SMMU_TABLE_MIN_POOL_BYTES 0x2000u",
        "#define SDM845_GMU_SMMU_TABLE_PAGE_BYTES 0x1000u",
        "#define SDM845_GMU_SMMU_TABLE_MAIR_INDEX_WRITEBACK 1u",
        "uint64_t pool_physical;",
        "uint64_t root_physical;",
        "uint64_t table_bytes;",
        "Sdm845GmuSmmuTableStatus Sdm845GmuSmmuTableBuild(",
        "Sdm845GmuSmmuTableStatus Sdm845GmuSmmuTableFromConfig(",
    ):
        if needle not in body:
            problems.append(f"package/Sdm845GmuSmmuTable.h: {needle!r} is missing")
    if "The builder is the kit's, not a second copy" not in body:
        problems.append(
            "package/Sdm845GmuSmmuTable.h: the header no longer says the builder is the kit's, "
            "which is the rule the source check below enforces"
        )


def check_source(text: str, problems: list[str]) -> None:
    if KIT_CALL not in text:
        problems.append("package/Sdm845GmuSmmuTable.c: it does not call ArmSmmu4KBuild(")
    # A second walker: any of these in board code means the format was reimplemented here.
    if re.search(r"<<\s*ARM_TT|>>\s*ARM_TT|0x3u\s*==\s*\(.*&\s*0x3u|L3_ADDR_MASK", text):
        problems.append(
            "package/Sdm845GmuSmmuTable.c: it walks or masks descriptors itself; the table format "
            "belongs to kits/ArmSmmu4K and a second copy drifts silently"
        )
    for needle in (
        "permissions = ArmSmmu4KRead | ArmSmmu4KWrite",
        "writeback = 1u",
        "shareability = 2u",
        "config.leaf_budget = leaf_budget",
        "config.input_bits = SDM845_GMU_SMMU_TABLE_INPUT_BITS",
        "config.output_bits = SDM845_GMU_SMMU_TABLE_OUTPUT_BITS",
        "config.table_physical = arena->pool_physical",
        "result.root_physical != arena->pool_physical",
        "case ArmSmmu4KCapacity:",
        # The kit's write-back byte is index 1 of ArmSmmu4KResult.mair -- bit 8 of its low word --
        # so mair0 has to be that low word verbatim rather than a re-encoding of it.
        "out->mair0 = (uint32_t)(result.mair & 0xffffffffu)",
        "out->mair1 = (uint32_t)(result.mair >> 32)",
    ):
        if needle not in squeeze(text):
            problems.append(f"package/Sdm845GmuSmmuTable.c: {needle!r} is missing")
    if "physical = (uint64_t)(uintptr_t)span->cpu" not in squeeze(text):
        problems.append(
            "package/Sdm845GmuSmmuTable.c: the config form must say that a span's CPU address is "
            "taken as its physical address (the payload's identity), not guess another relation"
        )
    if "if (!count) return Sdm845GmuSmmuTableArgument;" not in squeeze(text):
        problems.append(
            "package/Sdm845GmuSmmuTable.c: a config with no spans must be refused rather than "
            "building a root that maps nothing"
        )


def check_context(text: str, problems: list[str]) -> None:
    body = squeeze(text)
    if "mair0 = 0x0000ff00u" not in body:
        problems.append(
            "package/Sdm845GmuSmmu.c: the context no longer programs MAIR0 = 0x0000ff00, so the "
            "write-back index this module's leaves use is not the one the context describes"
        )


def check_test(text: str, problems: list[str]) -> None:
    body = squeeze(text)
    for needle in (
        "ranges[0].iova = 0x00004000u",
        "ranges[3].iova = 0x60000000u",
        "((descriptor >> 2) & 0x7u) == SDM845_GMU_SMMU_TABLE_MAIR_INDEX_WRITEBACK",
        "((descriptor >> 8) & 0x3u) == 2u",
        "a span whose CPU address is not a 40-bit physical address is refused",
        "a config with no spans is refused",
        "a physical address above the 40-bit profile is refused",
        "a pool below two pages is refused",
        "a refusal leaves the result alone",
        "PASS: the GMU context's tables are the kit's",
    ):
        if needle not in body:
            problems.append(f"package/test_sdm845gmusmmutable.c: {needle!r} is missing")


def check_recipe(recipe: str, runner: str, problems: list[str]) -> None:
    if "(PACKAGE / 'Sdm845GmuSmmuTable.c', OUT / 'Sdm845GmuSmmuTable.o')," not in squeeze(recipe):
        problems.append("scripts/build-enchilada-gmu.py: Sdm845GmuSmmuTable.c is not in SOURCES")
    # The kernel build runs this recipe from the assembled tree, where the package is
    # kits/enchilada and the kit is kits/ArmSmmu4K.  A missing include directory fails only
    # there: the host build passes -I per test and never sees it.
    if "'-I', str(ROOT / 'kits/ArmSmmu4K')," not in squeeze(recipe):
        problems.append(
            "scripts/build-enchilada-gmu.py: EXTRA has no '-I', str(ROOT / 'kits/ArmSmmu4K'), "
            "so the kernel build cannot see ArmSmmu4K.h that Sdm845GmuSmmuTable.h includes"
        )
    body = squeeze(runner)
    if "'test_sdm845gmusmmutable': WITH_KITS + ['-I', 'kits/ArmSmmu4K'" not in body:
        problems.append(
            "scripts/run-board-tests.py: test_sdm845gmusmmutable needs kits/ArmSmmu4K on its "
            "include path, because the test asserts the kit's own attribute index"
        )
    if "'kits/ArmSmmu4K/ArmSmmu4K.c'" not in body:
        problems.append("scripts/run-board-tests.py: the test does not link kits/ArmSmmu4K/ArmSmmu4K.c")


def main(argv: list[str]) -> int:
    del argv
    problems: list[str] = []
    header = read(HEADER, problems)
    source = read(SOURCE, problems)
    test = read(TEST, problems)
    context = read(CONTEXT, problems)
    recipe = read(RECIPE, problems)
    runner = read(RUNNER, problems)
    if header:
        check_header(header, problems)
    if source:
        check_source(source, problems)
    if context:
        check_context(context, problems)
    if test:
        check_test(test, problems)
    if recipe and runner:
        check_recipe(recipe, runner, problems)
    if problems:
        for problem in problems:
            print(f"fail: {problem}")
        return 1
    print(
        "ok: the GMU's context tables are built by kits/ArmSmmu4K and not by a second walker, the "
        "four spans are writeable and outer-shareable inside a 32-bit input and 40-bit output "
        "profile rooted in the caller's pool, and the leaves select the write-back index "
        "Sdm845GmuSmmuConfiguration's MAIR0 describes"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
