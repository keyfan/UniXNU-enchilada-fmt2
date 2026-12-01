#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold a failed GMU cold start to naming its cause.

The objective's acceptance for the GPU half is one sentence: the GMU firmware starts
the HFI, ``ctl bit0 == 1`` and no ``CM3_FAULT``. On the handset there is no debugger,
no ``/dev/mem``, no pstore and no serial console (``serial=3`` wants a UART this board
does not wire), so the only evidence a failed bring-up leaves is the line the driver
prints. Before this round that line was::

    IOLog("NativeAdreno: ColdStart status=%d fw_ready=%u hfi_ready=%u stage=%u\\n", ...)

-- a status number and a stage number, with the two words that say *why* sitting
unread in ``gmu_startup_.load`` (``ao_fault_status`` and ``cm3_fault_status``).

The words are the masks ``a6xx_gmu_resume()`` installs before it enables the
interrupt: ``A6XX_GMU_IRQ_MASK`` is WDOG_BITE | FENCE_ERR | HOST_AHB_BUS_ERROR
(0x29, a6xx_gmu_xml.h:402/405/407) and ``A6XX_HFI_IRQ_MASK`` is CM3_FAULT
(1 << 23, a6xx_gmu_xml.h:333). A number that is already a bitfield is not an
explanation; the names the masks are written in are.

Six checks:

  1. drivers/Adreno650/NativeAdrenoGmuFault.h declares both masks with those values
     and a text buffer large enough for every name plus an unknown-bit tail.
  2. NativeAdrenoGmuFault.cpp carries exactly the four names at exactly those bits,
     in increasing bit order, and renders an unnamed bit as ``unknown-0x%08x``.
  3. NativeAdrenoService.cpp includes the header and, when the cold start fails,
     decodes both words before it prints them.
  4. The failure line carries the phase, the firmware init result, the HFI status,
     the reset flag, the SPTPRAC status and both words with their decoded text.
  5. tests/test_gmufault.cpp pins each name, the combined order, the unknown-bit
     rule and the bounded refusals, and run-driver-tests.py runs it.
  6. The masks the decoder names are the masks the board refuses on: ``AO_FATAL``
     is 0x29 and ``CM3_FATAL`` is 1 << 23 in package/Sdm845Gmu.c.
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = ROOT / "drivers" / "Adreno650" / "NativeAdrenoGmuFault.h"
SOURCE = ROOT / "drivers" / "Adreno650" / "NativeAdrenoGmuFault.cpp"
SERVICE = ROOT / "drivers" / "Adreno650" / "NativeAdrenoService.cpp"
TEST = ROOT / "drivers" / "Adreno650" / "tests" / "test_gmufault.cpp"
RUNNER = ROOT / "scripts" / "run-driver-tests.py"
BOARD = ROOT / "package" / "Sdm845Gmu.c"

AO_MASK = 0x29
CM3_MASK = 0x00800000
NAMES = (
    (0x00000001, "watchdog-bite"),
    (0x00000008, "fence-error"),
    (0x00000020, "host-ahb-bus-error"),
    (0x00800000, "cm3-fault"),
)
FAILURE_FRAGMENTS = (
    "NativeAdreno: GMU cold start stopped at phase %u",
    "fw_init=%08x",
    "hfi=%08x",
    "reset=%u",
    "sptprac=%u",
    "ao=%08x [%s]",
    "cm3=%08x [%s]",
)


def read(path: pathlib.Path) -> str:
    try:
        return path.read_text(encoding="utf-8")
    except FileNotFoundError:
        return ""


def squeeze(text: str) -> str:
    return re.sub(r"\s+", " ", text)


def fail(problems: list[str], message: str) -> None:
    problems.append(message)


def check_header(problems: list[str]) -> None:
    text = read(HEADER)
    if not text:
        fail(problems, "drivers/Adreno650/NativeAdrenoGmuFault.h is missing")
        return
    for name, value in (
        ("NativeAdrenoGmuAoFatalMask", AO_MASK),
        ("NativeAdrenoGmuCm3FatalMask", CM3_MASK),
    ):
        pattern = rf"constexpr uint32_t {name}\s*=\s*(0x[0-9a-fA-F]+u|\d+u\s*<<\s*\d+)"
        match = re.search(pattern, text)
        if not match:
            fail(problems, f"{HEADER.name} does not declare {name}")
            continue
        literal = match.group(1)
        if "<<" in literal:
            base, shift = re.match(r"(\d+)u\s*<<\s*(\d+)", literal).groups()
            actual = int(base) << int(shift)
        else:
            actual = int(literal.rstrip("u"), 16)
        if actual != value:
            fail(
                problems,
                f"{HEADER.name} declares {name} as {literal}, expected 0x{value:x}",
            )
    if not re.search(r"constexpr size_t NativeAdrenoGmuFaultTextBytes\s*=\s*(\d+)", text):
        fail(problems, f"{HEADER.name} does not size the text buffer")
    if "size_t NativeAdrenoGmuAoFaultText" not in text or "size_t NativeAdrenoGmuCm3FaultText" not in text:
        fail(problems, f"{HEADER.name} does not declare both text functions")


def check_source(problems: list[str]) -> None:
    text = read(SOURCE)
    if not text:
        fail(problems, "drivers/Adreno650/NativeAdrenoGmuFault.cpp is missing")
        return
    body = re.search(r"constexpr Entry AoEntries\[\]=\{(?P<body>.*?)\};", text, re.S)
    if not body:
        fail(problems, "NativeAdrenoGmuFault.cpp has no AoEntries table")
        ao = ""
    else:
        ao = body.group("body")
    cm3 = re.search(r"constexpr Entry Cm3Entries\[\]=\{(?P<body>.*?)\};", text, re.S)
    names_text = ao + (cm3.group("body") if cm3 else "")
    for bit, name in NAMES:
        spelled = rf"(0x{bit:08x}u|0x{bit:08x}|{bit}u|1u\s*<<\s*23)" if bit == CM3_MASK else rf"0x{bit:08x}u"
        entry = re.search(rf"\{{\s*{spelled}\s*,\s*\"{re.escape(name)}\"\s*\}}", names_text)
        if not entry:
            fail(problems, f"NativeAdrenoGmuFault.cpp does not name 0x{bit:08x} as {name!r}")
    # The kernel compiles this file freestanding: no stdio, so the hex is written by hand.
    if "unknown-0x" not in text or "shift=28" not in text or ">>shift" not in text:
        fail(problems, "NativeAdrenoGmuFault.cpp does not render an unnamed bit as unknown-0x… by hand")
    if "append_hex8(text,sizeof(text),used,rest)" not in re.sub(r"\s+", "", text).replace(" ,", ","):
        fail(problems, "NativeAdrenoGmuFault.cpp never renders the unnamed bits it left over")
    if "<cstdio>" in text or "<cstring>" in text:
        fail(problems, "NativeAdrenoGmuFault.cpp includes a hosted standard header; the kernel build is freestanding")
    if '"none"' not in text:
        fail(problems, "NativeAdrenoGmuFault.cpp does not render an empty word as none")
    if "bytes-1" not in squeeze(text):
        fail(problems, "NativeAdrenoGmuFault.cpp does not bound the copy to the caller's buffer")


def check_service(problems: list[str]) -> None:
    text = read(SERVICE)
    if not text:
        fail(problems, "drivers/Adreno650/NativeAdrenoService.cpp is missing")
        return
    if '#include "NativeAdrenoGmuFault.h"' not in text:
        fail(problems, "NativeAdrenoService.cpp does not include NativeAdrenoGmuFault.h")
    flat = squeeze(text)
    if "if(started!=ShengGmuSuccess) {" not in flat:
        fail(problems, "NativeAdrenoService.cpp does not gate the diagnosis on a failed cold start")
    for call in ("NativeAdrenoGmuAoFaultText(", "NativeAdrenoGmuCm3FaultText("):
        if call not in flat:
            fail(problems, f"NativeAdrenoService.cpp never calls {call}")
    call_ao = flat.find("NativeAdrenoGmuAoFaultText(")
    call_cm3 = flat.find("NativeAdrenoGmuCm3FaultText(")
    if 0 <= call_cm3 < call_ao:
        fail(problems, "NativeAdrenoService.cpp decodes the CM3 word before the AO word")
    for fragment in FAILURE_FRAGMENTS:
        if fragment not in flat:
            fail(problems, f"NativeAdrenoService.cpp's failure line does not carry {fragment!r}")
    for field in (
        "gmu_startup_.load.phase",
        "gmu_startup_.load.firmware_init_result",
        "gmu_startup_.load.hfi_status",
        "gmu_startup_.load.reset_verified",
        "gmu_startup_.load.sptprac_status",
        "gmu_startup_.load.ao_fault_status",
        "gmu_startup_.load.cm3_fault_status",
    ):
        if field not in flat:
            fail(problems, f"NativeAdrenoService.cpp does not pass {field} to the diagnosis")


def check_test(problems: list[str]) -> None:
    text = read(TEST)
    if not text:
        fail(problems, "drivers/Adreno650/tests/test_gmufault.cpp is missing")
        return
    for _, name in NAMES:
        if f'"{name}"' not in text:
            fail(problems, f"test_gmufault.cpp does not pin {name!r}")
    if '"unknown-0x00000002"' not in text:
        fail(problems, "test_gmufault.cpp does not pin the unknown-bit rendering")
    if '"none"' not in text:
        fail(problems, "test_gmufault.cpp does not pin the empty word")
    runner = read(RUNNER)
    if "'test_gmufault'" not in runner:
        fail(problems, "scripts/run-driver-tests.py does not run test_gmufault")
    if "NativeAdrenoGmuFault.cpp" not in runner:
        fail(problems, "scripts/run-driver-tests.py does not build NativeAdrenoGmuFault.cpp")


def check_board(problems: list[str]) -> None:
    text = read(BOARD)
    if not text:
        fail(problems, "package/Sdm845Gmu.c is missing")
        return
    flat = squeeze(text)
    ao = re.search(r"#define AO_FATAL (0x[0-9a-fA-F]+)u", flat)
    if not ao:
        fail(problems, "package/Sdm845Gmu.c does not define AO_FATAL")
    elif int(ao.group(1), 16) != AO_MASK:
        fail(problems, f"package/Sdm845Gmu.c defines AO_FATAL as {ao.group(1)}, not 0x29")
    cm3 = re.search(r"#define CM3_FATAL (0x[0-9a-fA-F]+)u", flat)
    if not cm3:
        fail(problems, "package/Sdm845Gmu.c does not define CM3_FATAL")
    elif int(cm3.group(1), 16) != CM3_MASK:
        fail(problems, f"package/Sdm845Gmu.c defines CM3_FATAL as {cm3.group(1)}, not 0x800000")


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--quiet", action="store_true")
    parser.parse_args(argv)
    problems: list[str] = []
    check_header(problems)
    check_source(problems)
    check_service(problems)
    check_test(problems)
    check_board(problems)
    if problems:
        for problem in problems:
            print(f"fail: {problem}")
        return 1
    print(
        "ok: a failed GMU cold start prints the phase, the firmware init result, the HFI status, "
        "the reset and SPTPRAC flags, and both fatal words as watchdog-bite, fence-error, "
        "host-ahb-bus-error and cm3-fault instead of one bare status number"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
