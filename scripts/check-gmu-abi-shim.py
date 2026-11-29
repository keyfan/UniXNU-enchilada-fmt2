#!/usr/bin/env python3
"""Check the ShengGmu shim against the driver that includes it.

drivers/Adreno650's GPU half is written against the SM8550 pipa kit's ShengGmu ABI. This board implements the a630
GMU in package/Sdm845Gmu.c, so four headers under drivers/Adreno650 translate the vocabulary:

    ShengGmu.h                 the types, the eleven statuses, the five-window I/O, both entry points
    ShengGmuCommandDb.h        the unconditional include NativeAdrenoService.cpp:29 needs
    ShengGmuSource.h           the firmware byte count and digest (inside __has_include)
    ShengGmuVotesSource.h      the chip id (inside __has_include)
    ShengGmuCommandDbSource.h  the command-DB window (inside __has_include)

The last three are the dangerous ones, and this script exists mostly for them: each sits behind
`#if __has_include(...)`, so a MISSING header is not a compile error. The driver still builds, still links, still
loads, and then boots nothing while logging nothing. That failure mode is invisible in a diff and invisible in a
build log, which is why every name the driver mentions has to be proven present here.

What this checks:

  1. Coverage: every `ShengGmu*` type, `ShengGmu<Status>` name and `SHENG_GMU_*` macro the five driver files use is
     defined by one of the shim headers (or is a driver-local include guard).
  2. The window enum: five entries in the SM8550's order, `SHENG_GMU_WINDOWS_MAPPED == 3`, and the adapter copying
     exactly the three windows the board has a slot for.
  3. The device record: its own struct, not a typedef of the board's three-window one, and both translations present.
  4. Honesty: `complete_hash_verified = 0`, `legacy = 1` on both sides of the config translation, and no stack-local
     I/O adapter (the first draft's dangling-pointer bug).
  5. The three generated constants carry this board's numbers: 32768 bytes, the a630 digest, the a630 chip id, and a
     command-DB window inside the board's removed@85fc0000 carve-out.
  6. The driver side of the join: NativeAdrenoService.cpp copies the bound I/O and services into the device before the
     cold start, which is the one line whose absence made every cold start refuse with Argument.

Usage: python scripts/check-gmu-abi-shim.py [--driver PATH]
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]

# The five-window order the driver's NativeAdrenoGmuPlatform.h indexes by name.
WINDOWS = ("ShengGmuCore", "ShengGmuRscc", "ShengGmuPdc", "ShengGmuGpu", "ShengGmuCxMisc", "ShengGmuWindows")
MAPPED = 3
# The eleven statuses, in the SM8550 kit's order.
STATUSES = ("Success", "Argument", "Firmware", "Busy", "IoError", "StateMismatch", "Timeout", "ClockError",
            "Poisoned", "Fault", "ProtocolError")
# The board's own numbers, which the generated headers must carry rather than the SM8550 kit's.
FIRMWARE_BYTES = 32768
SHA256_FIRST = 0xB0
SHA256_LAST = 0x1F
CHIP_ID = 0x06030001
REMOVED_REGION = (0x85FC0000, 0x4B40000)
COMMAND_DB_BASE = 0x861E0000
COMMAND_DB_BYTES = 0x20000

SHIM_HEADERS = ("ShengGmu.h", "ShengGmuCommandDb.h", "ShengGmuSource.h", "ShengGmuVotesSource.h",
                "ShengGmuCommandDbSource.h")
DRIVER_FILES = ("NativeAdrenoService.cpp", "NativeAdrenoGmuConfig.cpp", "NativeAdrenoGmuConfig.h",
                "NativeAdrenoGmuPlatform.cpp", "NativeAdrenoGmuPlatform.h")
# Include guards and include names, not symbols the shim has to define.
NOT_SYMBOLS = {"ShengGmu", "ShengGmuSource", "ShengGmuVotesSource", "ShengGmuCommandDb",
               "ShengGmuCommandDbSource", "ShengGmuH"}


def mask_comments(text: str) -> str:
    """Blank // and /* */ comments, keeping byte offsets."""
    out = list(text)
    index = 0
    length = len(text)
    while index < length:
        char = text[index]
        if char == '"':
            index += 1
            while index < length and text[index] != '"':
                if text[index] == "\\":
                    index += 1
                index += 1
            index += 1
        elif text.startswith("//", index):
            end = text.find("\n", index)
            end = length if end < 0 else end
            for at in range(index, end):
                out[at] = " "
            index = end
        elif text.startswith("/*", index):
            end = text.find("*/", index + 2)
            end = length if end < 0 else end + 2
            for at in range(index, end):
                if out[at] != "\n":
                    out[at] = " "
            index = end
        else:
            index += 1
    return "".join(out)


def driver_symbols(text: str) -> set[str]:
    """Every ShengGmu* and SHENG_GMU_* name a driver file mentions, outside comments."""
    masked = mask_comments(text)
    found = set(re.findall(r"\bSHENG_GMU_[A-Z0-9_]+\b", masked))
    found |= set(re.findall(r"\bShengGmu[A-Za-z0-9_]*\b", masked))
    return {name for name in found if name not in NOT_SYMBOLS}


def defined_symbols(text: str) -> set[str]:
    """Everything a header defines: types, enum members, macros and function names."""
    masked = mask_comments(text)
    names: set[str] = set()
    names |= set(re.findall(r"#define\s+([A-Za-z_][A-Za-z0-9_]*)", masked))
    names |= set(re.findall(r"typedef\s+(?:struct|enum|union)?[^;{]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*;", masked))
    names |= set(re.findall(r"\}\s*([A-Za-z_][A-Za-z0-9_]*)\s*;", masked))
    names |= set(re.findall(r"\b([A-Za-z_][A-Za-z0-9_]*)\s*=\s*[A-Za-z_][A-Za-z0-9_]*\s*,\s*\n", masked))
    names |= set(re.findall(r"\b([A-Za-z_][A-Za-z0-9_]*)\s*,\s*$", masked, re.M))
    names |= set(re.findall(r"static\s+inline\s+[A-Za-z_][A-Za-z0-9_*\s]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*\(", masked))
    # Enum members, including a bare `enum {A, B, C};` with no tag.
    for block in re.findall(r"enum[^{;]*\{([^}]*)\}", masked):
        for part in block.split(","):
            member = part.strip()
            if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", member):
                names.add(member)
    return names


def function_body(text: str, name: str) -> str:
    """The masked body of one function, or an empty string when it is not there."""
    masked = mask_comments(text)
    at = masked.find(name + "(")
    if at < 0:
        return ""
    brace = masked.find("{", at)
    if brace < 0:
        return ""
    depth = 0
    for index in range(brace, len(masked)):
        if masked[index] == "{":
            depth += 1
        elif masked[index] == "}":
            depth -= 1
            if depth == 0:
                return masked[brace:index + 1]
    return ""


def check_coverage(driver_text: str, headers: dict[str, str], problems: list[str]) -> set[str]:
    """Every symbol the driver names must be defined by a shim header."""
    wanted: set[str] = set()
    for text in driver_text.split("\0"):
        wanted |= driver_symbols(text)
    defined: set[str] = set()
    for text in headers.values():
        defined |= defined_symbols(text)
    missing = sorted(name for name in wanted if name not in defined)
    for name in missing:
        problems.append(f"the driver names {name}, and no shim header defines it")
    return wanted


def check_windows(header: str, problems: list[str]) -> None:
    masked = mask_comments(header)
    match = re.search(r"enum\s*\{([^}]*)\}\s*;", masked)
    if not match:
        problems.append("ShengGmu.h declares no window enum")
        return
    members = [part.strip() for part in match.group(1).split(",") if part.strip()]
    if tuple(members) != WINDOWS:
        problems.append(f"ShengGmu.h's window enum is {members}, the driver indexes {list(WINDOWS)}")
    if f"#define SHENG_GMU_WINDOWS_MAPPED {MAPPED}u" not in masked:
        problems.append(f"ShengGmu.h does not define SHENG_GMU_WINDOWS_MAPPED as {MAPPED}u")
    body = function_body(header, "ShengGmuBoardIo")
    if not body:
        problems.append("ShengGmu.h has no ShengGmuBoardIo")
        return
    for name in ("ShengGmuCore", "ShengGmuRscc", "ShengGmuPdc"):
        if f"io->bytes[{name}]" not in body:
            problems.append(f"ShengGmuBoardIo does not copy {name}")
    for name in ("ShengGmuGpu", "ShengGmuCxMisc"):
        if f"io->bytes[{name}]" in body:
            problems.append(f"ShengGmuBoardIo copies {name}, which the board's enum has no slot for")


def check_device(header: str, problems: list[str]) -> None:
    masked = mask_comments(header)
    if "typedef Sdm845GmuDevice ShengGmuDevice;" in masked:
        problems.append("ShengGmuDevice is a typedef of the board's three-window device, which cannot hold the "
                        "driver's five-window I/O")
    if not re.search(r"\}\s*ShengGmuDevice\s*;", masked):
        problems.append("ShengGmu.h declares no ShengGmuDevice struct")
    for name in ("ShengGmuBoardDevice", "ShengGmuCopyDevice"):
        if not function_body(header, name):
            problems.append(f"ShengGmu.h has no {name}")


def check_honesty(header: str, problems: list[str]) -> None:
    masked = mask_comments(header)
    if "ShengGmuIoAdapter" in masked:
        problems.append("ShengGmu.h still carries ShengGmuIoAdapter, the stack-local cookie that dangles once the "
                        "cold start returns")
    body = function_body(header, "ShengGmuCopyResult")
    if not body:
        problems.append("ShengGmu.h has no ShengGmuCopyResult")
    elif "complete_hash_verified = 0" not in body:
        problems.append("ShengGmuCopyResult does not report complete_hash_verified = 0; the a630 path copies the "
                        "image and hashes nothing")
    for name in ("ShengGmuDefaultConfig", "ShengGmuBoardConfig"):
        body = function_body(header, name)
        if not body:
            problems.append(f"ShengGmu.h has no {name}")
        # The assignment has to be the LAST thing before the return, not an earlier one: both translators seed
        # legacy = 1 on the zeroed struct and then copy a caller's fields over it, so an earlier assignment alone
        # would be overwritten by whatever the caller passed.
        elif not re.search(r"legacy = 1;\s*\n\s*return built;", body):
            problems.append(f"{name} does not set legacy = 1 on the struct it returns; an a630 is the legacy family")
    if "#define SHENG_GMU_ZERO(type) type{}" not in masked:
        problems.append("ShengGmu.h has no C++ form of SHENG_GMU_ZERO")
    if "#define SHENG_GMU_ZERO(type) (type){0}" not in masked:
        problems.append("ShengGmu.h has no C form of SHENG_GMU_ZERO")


def check_statuses(header: str, problems: list[str]) -> None:
    masked = mask_comments(header)
    for name in STATUSES:
        if not re.search(rf"#define\s+ShengGmu{name}\s+Sdm845Gmu{name}\b", masked):
            problems.append(f"ShengGmu.h does not map ShengGmu{name} onto Sdm845Gmu{name}")


def check_source(source: str, problems: list[str]) -> None:
    masked = mask_comments(source)
    match = re.search(r"#define\s+SHENG_GMU_FIRMWARE_BYTES\s+(\d+)u?", masked)
    if not match:
        problems.append("ShengGmuSource.h defines no SHENG_GMU_FIRMWARE_BYTES")
    elif int(match.group(1)) != FIRMWARE_BYTES:
        problems.append(f"ShengGmuSource.h says the firmware is {match.group(1)} bytes, "
                        f"firmware/a630_gmu.bin is {FIRMWARE_BYTES}")
    digest = re.findall(r"0x([0-9a-fA-F]{2})", masked)
    if len(digest) != 32:
        problems.append(f"ShengGmuSource.h carries {len(digest)} digest bytes, a SHA-256 is 32")
    else:
        first, last = int(digest[0], 16), int(digest[31], 16)
        if first != SHA256_FIRST or last != SHA256_LAST:
            problems.append(f"ShengGmuSource.h's digest starts {first:#04x} and ends {last:#04x}, "
                            f"a630_gmu.bin's start {SHA256_FIRST:#04x} and end {SHA256_LAST:#04x}")


def check_votes(source: str, problems: list[str]) -> None:
    masked = mask_comments(source)
    match = re.search(r"#define\s+SHENG_GMU_VOTES_CHIP_ID\s+(\S+)", masked)
    if not match:
        problems.append("ShengGmuVotesSource.h defines no SHENG_GMU_VOTES_CHIP_ID")
        return
    if match.group(1) != "SDM845_GMU_CHIP_ID":
        problems.append(f"ShengGmuVotesSource.h aliases SHENG_GMU_VOTES_CHIP_ID to {match.group(1)}, not the board's "
                        f"SDM845_GMU_CHIP_ID ({CHIP_ID:#010x})")
    if '#include "Sdm845Gmu.h"' not in source:
        problems.append("ShengGmuVotesSource.h does not include Sdm845Gmu.h, so the alias has nothing to name")


def check_command_db(source: str, problems: list[str]) -> None:
    masked = mask_comments(source)
    base = re.search(r"#define\s+SHENG_GMU_COMMAND_DB_BASE\s+(\S+)", masked)
    size = re.search(r"#define\s+SHENG_GMU_COMMAND_DB_BYTES\s+(\S+)", masked)
    if not base or not size:
        problems.append("ShengGmuCommandDbSource.h defines no SHENG_GMU_COMMAND_DB_BASE/BYTES pair")
        return
    try:
        base_value = int(base.group(1).rstrip("uU"), 0)
        size_value = int(size.group(1).rstrip("uU"), 0)
    except ValueError:
        problems.append("ShengGmuCommandDbSource.h's window is not a pair of integer literals")
        return
    if base_value != COMMAND_DB_BASE:
        problems.append(f"ShengGmuCommandDbSource.h puts the table at {base_value:#x}, the live FDT's node is named "
                        f"{COMMAND_DB_BASE:#x}")
    if size_value != COMMAND_DB_BYTES:
        problems.append(f"ShengGmuCommandDbSource.h reads {size_value:#x} bytes, upstream's aop-cmd-db extent is "
                        f"{COMMAND_DB_BYTES:#x}")
    low, extent = REMOVED_REGION
    if not low <= base_value < low + extent:
        problems.append(f"ShengGmuCommandDbSource.h puts the table at {base_value:#x}, outside the board's "
                        f"removed_region {low:#x}+{extent:#x}")


def check_driver_join(service: str, problems: list[str]) -> None:
    masked = mask_comments(service)
    for name in ("gmu_device_.io=gmu_io_;", "gmu_device_.services=services;"):
        if name not in masked:
            problems.append(f"NativeAdrenoService.cpp never assigns {name.split('=')[0]}; the cold start would refuse "
                            f"with Argument before touching a register")
    # ShengGmuCommandDb.h is the only shim header the driver includes unconditionally, and it is the one that pulls
    # ShengGmu.h in, so losing it costs the driver every type the file defines.
    unconditional = '#include "ShengGmuCommandDb.h"'
    if unconditional not in masked:
        problems.append("NativeAdrenoService.cpp does not include ShengGmuCommandDb.h, which is what brings ShengGmu.h "
                        "into the driver at all")
    elif masked.find(unconditional) > masked.find('#if __has_include("ShengGmuSource.h")'):
        problems.append("NativeAdrenoService.cpp includes ShengGmuCommandDb.h after the __has_include guards")


def check_command_db_header(header: str, problems: list[str]) -> None:
    if '#include "ShengGmu.h"' not in header:
        problems.append("ShengGmuCommandDb.h does not include ShengGmu.h, so the driver's unconditional include brings "
                        "in nothing")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--driver", type=pathlib.Path, default=ROOT / "drivers" / "Adreno650")
    args = parser.parse_args()

    missing = [name for name in SHIM_HEADERS if not (args.driver / name).is_file()]
    if missing:
        for name in missing:
            print(f"error: drivers/Adreno650/{name} does not exist")
        return 1
    driver_files = [name for name in DRIVER_FILES if (args.driver / name).is_file()]
    if len(driver_files) != len(DRIVER_FILES):
        absent = sorted(set(DRIVER_FILES) - set(driver_files))
        for name in absent:
            print(f"error: drivers/Adreno650/{name} does not exist")
        return 1

    headers = {name: (args.driver / name).read_text(encoding="utf-8") for name in SHIM_HEADERS}
    driver_text = "\0".join((args.driver / name).read_text(encoding="utf-8") for name in DRIVER_FILES)
    service = (args.driver / "NativeAdrenoService.cpp").read_text(encoding="utf-8")

    problems: list[str] = []
    wanted = check_coverage(driver_text, headers, problems)
    check_windows(headers["ShengGmu.h"], problems)
    check_device(headers["ShengGmu.h"], problems)
    check_honesty(headers["ShengGmu.h"], problems)
    check_statuses(headers["ShengGmu.h"], problems)
    check_source(headers["ShengGmuSource.h"], problems)
    check_votes(headers["ShengGmuVotesSource.h"], problems)
    check_command_db(headers["ShengGmuCommandDbSource.h"], problems)
    check_command_db_header(headers["ShengGmuCommandDb.h"], problems)
    check_driver_join(service, problems)

    if problems:
        for problem in problems:
            print(f"error: {problem}")
        return 1

    print(f"ok: drivers/Adreno650's {len(SHIM_HEADERS)} shim headers define all {len(wanted)} ShengGmu names the "
          f"driver uses, the five-window order with {MAPPED} mapped, the eleven statuses and both entry points, "
          f"report complete_hash_verified = 0 and legacy = 1, and carry this board's numbers "
          f"({FIRMWARE_BYTES} bytes, digest {SHA256_FIRST:02x}..{SHA256_LAST:02x}, chip id {CHIP_ID:#010x}, command DB "
          f"{COMMAND_DB_BASE:#x}+{COMMAND_DB_BYTES:#x} inside removed_region)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
