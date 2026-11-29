#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the two CX FAL interfaces to the family that owns them.

`a6xx_gmu_fw_start` writes REG_A6XX_GPU_GMU_CX_GMU_CX_FALNEXT_INTF and
REG_A6XX_GPU_GMU_CX_GMU_CX_FAL_INTF only when the GPU is an a650 family part
(Linux v6.6, drivers/gpu/drm/msm/adreno/a6xx_gmu.c:753-756, guarded by
`adreno_is_a650_family`).  They are that family's interface to the application
processor; an a630 has no definition for them, so writing dwords 0x50f0 and
0x50f1 on an a630 pokes reserved offsets for no reason.

The board's cold start was ported from the a650 kit and wrote both
unconditionally until this check existed -- the kind of difference a host test
cannot see, because the fake GMU window is a plain array that accepts any
offset.  This script holds three things:

1. the two constants and the guarded write in package/Sdm845Gmu.c, with the
   upstream citation next to them;
2. the legacy path's assertion that both registers read back zero, in
   package/test_sdm845gmu.c and in both composition tests;
3. the non-legacy path's assertion that the write still happens, so the guard
   cannot be over-applied into "never write them".
"""

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
MODULE = ROOT / "package" / "Sdm845Gmu.c"
UNIT_TEST = ROOT / "package" / "test_sdm845gmu.c"
COMPOSITIONS = [ROOT / "package" / "test_sdm845gpupath.c",
                ROOT / "package" / "test_sdm845bootpath.c"]

GUARDED = ("(!c->legacy && (core_write(d, GMU_CX_FALNEXT_INTF, 1, r) || "
           "core_write(d, GMU_CX_FAL_INTF, 1, r)))")
FAL_WRITE = re.compile(r"core_write\(d,\s*GMU_CX_FAL(NEXT)?_INTF")
CONSTANT = re.compile(r"(GMU_CX_FAL_INTF|GMU_CX_FALNEXT_INTF)\s*=\s*(0x[0-9a-fA-F]+)")
PIN = re.compile(r"GMU_CX_FAL(NEXT)?_INTF\]\s*==\s*{value}u")


def pins(text, value=0):
    """Which FAL registers a plain comparison pins to `value`.

    A pin is a whole CHECK/assert statement that compares a core register to
    the value and carries no `||` -- otherwise a tautology such as
    `== 0u || 1` would count as an assertion.
    """
    found = set()
    pattern = PIN.pattern.format(value=value)
    for line in text.splitlines():
        if ("CHECK(" not in line and "assert(" not in line) or "GMU_CX_FAL" not in line:
            continue
        if "||" in line:
            continue
        for match in re.finditer(pattern, line):
            found.add("NEXT" if match.group(1) else "PLAIN")
    return found

failures = []


def fail(message):
    failures.append(message)
    print("FAIL " + message)


def read(path):
    return path.read_text(encoding="utf-8")


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def check_constants(module):
    found = {}
    for name, value in CONSTANT.findall(module):
        found[name] = int(value, 16)
    for name, want in (("GMU_CX_FAL_INTF", 0x50F0), ("GMU_CX_FALNEXT_INTF", 0x50F1)):
        if name not in found:
            fail(f"{name} is not declared in package/Sdm845Gmu.c")
        elif found[name] != want:
            fail(f"{name} is 0x{found[name]:x}, a6xx_gmu.xml.h says 0x{want:x}")


def check_guard(module):
    body = strip_comments(module)
    if GUARDED not in body:
        fail("the FAL writes are not written under `if (!c->legacy ...)`: "
             "an a630 does not own 0x50f0/0x50f1")
        return
    # Every write to the pair must sit inside that one guarded expression: a
    # second, unguarded write elsewhere would still touch the a650 registers.
    for match in FAL_WRITE.finditer(body):
        window = body[max(0, match.start() - 120):match.start() + 120]
        if "!c->legacy" not in window:
            fail("package/Sdm845Gmu.c writes a CX FAL interface outside the "
                 "!c->legacy guard")
            return
    if "a6xx_gmu.c:753" not in module:
        fail("the guard carries no citation of a6xx_gmu.c:753-756, the place "
             "the a650-only condition comes from")
    if "GMU_GENERAL_7" not in body:
        fail("GMU_GENERAL_7 (register retention) is gone: the guard must only "
             "skip the two FAL writes, not the rest of phase 3")


def check_unit_test(test):
    zeros = pins(test, 0)
    if zeros != {"NEXT", "PLAIN"}:
        fail("package/test_sdm845gmu.c does not pin both legacy FAL registers at "
             "zero with a plain comparison")
    ones = pins(test, 1)
    if ones != {"NEXT", "PLAIN"}:
        fail("package/test_sdm845gmu.c does not pin the a650 write of both FAL "
             "registers, so the guard could pass by never writing them at all")


def check_compositions():
    for path in COMPOSITIONS:
        name = path.name
        if pins(read(path), 0) != {"NEXT", "PLAIN"}:
            fail(f"package/{name} drives a legacy cold start and does not pin "
                 "both FAL registers at zero with a plain comparison")


def main():
    module = read(MODULE)
    check_constants(module)
    check_guard(module)
    check_unit_test(read(UNIT_TEST))
    check_compositions()
    if failures:
        print(f"{len(failures)} problem(s) with the a630 boot's handling of the "
              "a650 FAL interfaces")
        return 1
    print("ok: the two CX FAL interfaces are 0x50f0 and 0x50f1, the module writes them only "
          "under `!c->legacy` with the a6xx_gmu.c citation beside it, the legacy path pins both "
          "at zero in three tests and the a650 path still pins the write")
    return 0


if __name__ == "__main__":
    sys.exit(main())