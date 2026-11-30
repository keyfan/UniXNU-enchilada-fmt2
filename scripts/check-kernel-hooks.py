#!/usr/bin/env python3
"""SPDX-License-Identifier: BSD-2-Clause-Patent

check-kernel-hooks.py - the platform answers the components ask for by name.

The kernel link of 2026-11-30 reached `ld` for the first time and stopped on six
symbols that no archive defined.  Each one is a hook a shared component expects
its platform to provide; none belongs in the component, because every board
answers it differently.  This checker holds package/Sdm845KernelHooks.c to the
answers the components actually rely on:

  native_pmap_user_mappings   0        "no user mapping to report"
  native_gpu_dcvs            zeroed     no governor has written it
  boot_log_export_put         0        "not stored" (the instrument is off)
  native_gop_handoff_call     0xE00002C7 kIOReturnUnsupported (no presenter)
  native_gop_handoff_memory   NULL     no scanout memory
  arm64_platform_sleep_hook   NULL     ArmCpu installs its fallback

It also pins the C linkage fix that the same link exposed: Sdm845CmdDb.h is
included from C++ through ShengGmu.h, and without the extern "C" guard the link
asks for __Z17Sdm845CmdDbAttach... while the archive holds _Sdm845CmdDbAttach.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / "package"
HOOKS = PACKAGE / "Sdm845KernelHooks.c"
CMDD_B = PACKAGE / "Sdm845CmdDb.h"
RECIPE = ROOT / "scripts" / "build-enchilada-gmu.py"

UNSUPPORTED = 0xE00002C7

PROBLEMS: list[str] = []


def fail(message: str) -> None:
    PROBLEMS.append(message)


def body(text: str, name: str) -> str | None:
    """The text between the braces of the function definition `name`."""
    match = re.search(rf"\b{re.escape(name)}\s*\([^;{{]*\)\s*\{{", text)
    if not match:
        return None
    depth = 1
    index = match.end()
    while index < len(text) and depth:
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
        index += 1
    return text[match.end():index - 1] if depth == 0 else None


def check_definitions(text: str) -> None:
    names = (
        "arm64_platform_sleep_hook",
        "native_pmap_user_mappings",
        "native_gpu_dcvs",
        "boot_log_export_put",
        "native_gop_handoff_call",
        "native_gop_handoff_memory",
    )
    for name in names:
        if name not in text:
            fail(f"package/Sdm845KernelHooks.c does not define {name}")

    pmap = body(text, "native_pmap_user_mappings")
    if pmap is None or "return 0u;" not in pmap:
        fail("native_pmap_user_mappings does not answer 0 (\"no user mapping\")")

    export = body(text, "boot_log_export_put")
    if export is None or "return 0;" not in export:
        fail("boot_log_export_put does not answer 0 (\"not stored\")")

    handoff = body(text, "native_gop_handoff_call")
    if handoff is None or "SDM845_KERNEL_HOOKS_UNSUPPORTED" not in handoff:
        fail("native_gop_handoff_call does not answer kIOReturnUnsupported")

    memory = body(text, "native_gop_handoff_memory")
    if memory is None or "return NULL;" not in memory:
        fail("native_gop_handoff_memory does not answer NULL")

    if not re.search(r"void\s*\(\s*\*\s*arm64_platform_sleep_hook\s*\)\s*\([^)]*\)\s*=\s*NULL\s*;", text):
        fail("arm64_platform_sleep_hook is not a pointer defined with a NULL value")

    if not re.search(r"volatile\s+uint32_t\s+native_gpu_dcvs\s*\[\s*15\s*\]\s*;", text):
        fail("native_gpu_dcvs is not the 15-word volatile array")

    if re.search(r"kIOReturnSuccess|return\s+1\s*;", text):
        fail("package/Sdm845KernelHooks.c claims a success some caller would believe")

    if f"0x{UNSUPPORTED:08X}u" not in text:
        fail(f"the unsupported code is not pinned to 0x{UNSUPPORTED:08X}")


def check_cmd_db_header(text: str) -> None:
    if '#ifdef __cplusplus' not in text or 'extern "C" {' not in text:
        fail('package/Sdm845CmdDb.h has no extern "C" guard')
        return
    guard = text.index('extern "C" {')
    first = text.index("Sdm845CmdDbStatus Sdm845CmdDbAttach")
    if guard > first:
        fail('the extern "C" guard starts after the first declaration')
    if "Sdm845CmdDbStatusName(Sdm845CmdDbStatus status);" not in text:
        fail("package/Sdm845CmdDb.h lost its last declaration")
    closing = text.rfind("}")
    if text.find("#ifdef __cplusplus", guard) < 0:
        fail('the extern "C" guard has no closing #ifdef pair')


def check_recipe(text: str) -> None:
    if "(PACKAGE / 'Sdm845KernelHooks.c', OUT / 'Sdm845KernelHooks.o')" not in text:
        fail("scripts/build-enchilada-gmu.py does not compile package/Sdm845KernelHooks.c")


def main() -> int:
    for path in (HOOKS, CMDD_B, RECIPE):
        if not path.is_file():
            fail(f"{path.relative_to(ROOT)} does not exist")
    if PROBLEMS:
        for problem in PROBLEMS:
            print("FAIL:", problem)
        return 1

    hooks_text = HOOKS.read_text(encoding="utf-8")
    check_definitions(hooks_text)
    check_cmd_db_header(CMDD_B.read_text(encoding="utf-8"))
    check_recipe(RECIPE.read_text(encoding="utf-8"))

    if PROBLEMS:
        for problem in PROBLEMS:
            print("FAIL:", problem)
        return 1

    print("ok: the board answers the six platform hooks the components declare "
          "(pmap 0, DCVS zeroed, export 0, hand-off 0xe00002c7, hand-off memory NULL, "
          "sleep hook NULL), the C reader the C++ service includes has C linkage, "
          "and the archive compiles the file")
    return 0


if __name__ == "__main__":
    sys.exit(main())
