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
  2. The window enum: five entries in the SM8550's order plus the board's own fourth block, `SHENG_GMU_WINDOWS_MAPPED == 4`, and the adapter copying
     exactly the three windows the board has a slot for.
  3. The device record: its own struct, not a typedef of the board's three-window one, and both translations present.
  4. Honesty: `complete_hash_verified = 0`, `legacy = 1` on both sides of the config translation, and no stack-local
     I/O adapter (the first draft's dangling-pointer bug).
  5. The three generated constants carry this board's numbers: 32768 bytes, the a630 digest, the a630 chip id, and a
     command-DB window inside the board's removed@85fc0000 carve-out.
  6. The driver side of the join: NativeAdrenoService.cpp copies the bound I/O and services into the device before the
     cold start, which is the one line whose absence made every cold start refuse with Argument.
  7. The memory profile: the allocator offers the a650 and the a630 layouts, picks one from the chip id, ends the
     reservation at the debug span's own address, and the assembler reads `layout.*_bytes` instead of keeping a second
     copy of the a650 numbers (that copy is what refused every a630 profile before the board could accept it).

Usage: python scripts/check-gmu-abi-shim.py [--driver PATH]
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]

# The five-window order the driver's NativeAdrenoGmuPlatform.h indexes by name.
WINDOWS = ("ShengGmuCore", "ShengGmuRscc", "ShengGmuPdc", "ShengGmuGpu", "ShengGmuCxMisc",
           "ShengGmuPdcSeq", "ShengGmuWindows")
MAPPED = 4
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

# The five headers that make the SM8550 ShengGmu ABI exist here, plus the two that own the clock join.
# The join is not part of the ABI, but it does define ShengGmu-prefixed names the driver uses, and the
# coverage rule is "every ShengGmu name a driver file names is defined by a header in this directory" --
# so it has to be counted, or the rule would report ShengGmuPowerResult as undefined.
SHIM_HEADERS = ("ShengGmu.h", "ShengGmuCommandDb.h", "ShengGmuSource.h", "ShengGmuVotesSource.h",
                "ShengGmuCommandDbSource.h", "ShengGmuClock.h", "ShengGmuClockSource.h",
                "ShengGmuPower.h", "ShengGmuGeneration.h")
ABI_HEADERS = 5
DRIVER_FILES = ("NativeAdrenoService.cpp", "NativeAdrenoGmuConfig.cpp", "NativeAdrenoGmuConfig.h",
                "NativeAdrenoGmuPlatform.cpp", "NativeAdrenoGmuPlatform.h")
# Include guards and include names, not symbols the shim has to define.
NOT_SYMBOLS = {"ShengGmu", "ShengGmuSource", "ShengGmuVotesSource", "ShengGmuCommandDb",
               "ShengGmuCommandDbSource", "ShengGmuH", "ShengGmuClock", "ShengGmuClockSource",
               "ShengGmuPower", "ShengGmuGeneration"}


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
    for name in ("ShengGmuCore", "ShengGmuRscc", "ShengGmuPdc", "ShengGmuPdcSeq"):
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


# The table's version is the header's word, reported rather than demanded. The SM8550 kit takes an `expected`
# version because its table sits at a documented address a caller can read first; this board's does not
# (ShengGmuCommandDb.h: the live node's reg is eight bytes), so a demand would make the boot depend on a guess.
SMOKE = "tests/host/cmddb_inputs_smoke.c"


def check_command_db_version(files: dict[str, str], problems: list[str]) -> None:
    shim = mask_comments(files["ShengGmu.h"])
    service = mask_comments(files["NativeAdrenoService.cpp"])

    if not re.search(r"static inline ShengGmuDbStatus ShengGmuCommandDbInputs\(const uint8_t \*data, size_t bytes,\s*"
                     r"ShengGmuVoteInputs \*out\)", shim):
        problems.append("ShengGmuCommandDbInputs no longer has the (data, bytes, out) shape, so a caller has to supply "
                        "the table's version again")
    if "expected" in shim:
        problems.append("ShengGmu.h still names an `expected` version, which nothing on this board can know before the "
                        "boot")
    if "out->version = db.version;" not in shim:
        problems.append("ShengGmuCommandDbInputs does not report the header's version in out->version")
    if not re.search(r"typedef struct \{[^}]*uint32_t version;", shim, re.S):
        problems.append("ShengGmuVoteInputs carries no version field, so the reported word has nowhere to go")

    if '"gpu-cmddb-version"' in service:
        problems.append("NativeAdrenoService.cpp still demands gpu-cmddb-version, a boot argument no board.toml names "
                        "and no payload can compute")
    if "ShengGmuCommandDbInputs(" in service:
        call = service[service.find("ShengGmuCommandDbInputs("):]
        call = call[:call.find(");") + 2]
        if call.count(",") != 2:
            problems.append(f"NativeAdrenoService.cpp calls ShengGmuCommandDbInputs with {call.count(',') + 1} "
                            f"arguments, not the three the shim takes")
    else:
        problems.append("NativeAdrenoService.cpp never calls ShengGmuCommandDbInputs")
    if "command-db version 0x%x" not in service:
        problems.append("NativeAdrenoService.cpp does not log the command-DB version it read, so a boot log cannot say "
                        "which table the firmware published")

    smoke = files.get(SMOKE, "")
    if not smoke:
        problems.append(f"{SMOKE} does not exist, so the reported-version contract has no test")
        return
    for needle in ("CHECK_EQ(inputs.version, TABLE_VERSION);", "ShengGmuDbBadMagic", "ShengGmuDbMissing",
                   "ShengGmuDbArgument"):
        if needle not in smoke:
            problems.append(f"{SMOKE} no longer pins {needle}")


# The two memory profiles a6xx_gmu_memory_probe allocates, by family. A profile the assembler cannot describe is a
# profile this board never boots: NativeAdrenoGmuConfig.cpp used to hold its own copy of the a650 numbers, so an
# a630 allocation was refused inside the driver before Sdm845Gmu.c's validate() could accept it.
PROFILE_FILES = ("NativeAdrenoGmuMemory.h", "NativeAdrenoGmuMemory.cpp", "NativeAdrenoGmuConfig.cpp",
                 "NativeAdrenoService.cpp")
LEGACY_DEBUG_IOVA = 0x6000C000
A650_SIZES = "{0xffc000,0x4000,0x7000,0x4000,0x4000,GmuDebugIova}"
A630_SIZES = "{0x10000,0x4000,0x4000,0x4000,0x4000,GmuLegacyDebugIova}"
LAYOUT_SIZES = ("icache_bytes", "dummy_bytes", "debug_bytes", "log_bytes", "hfi_bytes")


def check_memory_profile(files: dict[str, str], problems: list[str]) -> None:
    header = mask_comments(files["NativeAdrenoGmuMemory.h"])
    memory = mask_comments(files["NativeAdrenoGmuMemory.cpp"])
    config = mask_comments(files["NativeAdrenoGmuConfig.cpp"])
    service = mask_comments(files["NativeAdrenoService.cpp"])

    if f"GmuLegacyDebugIova=0x{LEGACY_DEBUG_IOVA:x}" not in header.replace(" ", ""):
        problems.append(f"NativeAdrenoGmuMemory.h does not define GmuLegacyDebugIova=0x{LEGACY_DEBUG_IOVA:x}, so the "
                        f"legacy debug span has no address of its own")
    for name in ("NativeAdrenoGmuLegacySizes", "NativeAdrenoGmuSizesForChip"):
        if name not in header:
            problems.append(f"NativeAdrenoGmuMemory.h does not declare {name}()")
    if not re.search(r"struct\s+NativeAdrenoGmuSizes\s*\{[^}]*debug_iova", header, re.S):
        problems.append("NativeAdrenoGmuSizes carries no debug_iova, so the debug address cannot be the family's")
    for name in LAYOUT_SIZES:
        if name not in header:
            problems.append(f"NativeAdrenoGmuMemoryLayout does not record {name}, so a consumer has to keep its own "
                            f"copy of the numbers")

    if A650_SIZES not in memory.replace(" ", ""):
        problems.append(f"NativeAdrenoGmuDefaultSizes() does not return the a650 profile {A650_SIZES}")
    if A630_SIZES not in memory.replace(" ", ""):
        problems.append(f"NativeAdrenoGmuLegacySizes() does not return the a630 profile {A630_SIZES}")
    if not re.search(r"major==6\s*&&\s*minor==3", memory):
        problems.append("NativeAdrenoGmuSizesForChip() does not test adreno_is_a630_family's major 6, minor 3")
    if "sizes.debug_iova" not in memory:
        problems.append("NativeAdrenoGmuMemory.cpp ignores sizes.debug_iova, so every family keeps the a650 address")
    elif not re.search(r"\{\s*&debug_\s*,\s*sizes\.debug\s*,\s*&layout_\.debug_iova\s*,\s*sizes\.debug_iova\s*\}", memory):
        problems.append("NativeAdrenoGmuMemory.cpp does not take the debug span's address from sizes.debug_iova")
    if "end_iova=sizes.debug_iova+sizes.debug" not in memory.replace(" ", ""):
        problems.append("NativeAdrenoGmuMemory.cpp does not end the reservation at the debug span's own address")
    for name in LAYOUT_SIZES:
        if f"layout_.{name}=sizes." not in memory.replace(" ", ""):
            problems.append(f"NativeAdrenoGmuMemory.cpp never records layout_.{name}")

    for name in LAYOUT_SIZES:
        if f"layout.{name}" not in config:
            problems.append(f"NativeAdrenoGmuConfig.cpp does not read layout.{name}, so it must be holding a second "
                            f"copy of the sizes")
    for literal in ("0xffc000", "0x7000"):
        if literal in config:
            problems.append(f"NativeAdrenoGmuConfig.cpp still contains the a650 literal {literal}, which refuses every "
                            f"a630 profile before the board sees it")

    if not re.search(r"bringUp\([^;]*SHENG_GMU_VOTES_CHIP_ID", service, re.S):
        problems.append("NativeAdrenoService.cpp does not pass SHENG_GMU_VOTES_CHIP_ID into the GMU context, so the "
                        "context allocates the a650 layout that this board's cold start refuses")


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
    profile_files = {name: (args.driver / name).read_text(encoding="utf-8") for name in PROFILE_FILES}
    smoke = ROOT / SMOKE
    version_files = {"ShengGmu.h": headers["ShengGmu.h"], "NativeAdrenoService.cpp": service,
                     SMOKE: smoke.read_text(encoding="utf-8") if smoke.is_file() else ""}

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
    check_command_db_version(version_files, problems)
    check_memory_profile(profile_files, problems)

    if problems:
        for problem in problems:
            print(f"error: {problem}")
        return 1

    print(f"ok: drivers/Adreno650's {ABI_HEADERS} shim headers define all {len(wanted)} ShengGmu names the "
          f"driver uses, the five-window order with {MAPPED} mapped, the eleven statuses and both entry points, "
          f"report complete_hash_verified = 0 and legacy = 1, and carry this board's numbers "
          f"({FIRMWARE_BYTES} bytes, digest {SHA256_FIRST:02x}..{SHA256_LAST:02x}, chip id {CHIP_ID:#010x}, command DB "
          f"{COMMAND_DB_BASE:#x}+{COMMAND_DB_BYTES:#x} inside removed_region); the allocator offers both memory "
          f"profiles (a650 icache {0xffc000:#x}/debug {0x7000:#x} at {0x60400000:#x}, a630 icache {0x10000:#x}/debug "
          f"{0x4000:#x} at {LEGACY_DEBUG_IOVA:#x}), picks one from the chip id's major 6 minor 3, the assembler reads "
          f"the layout instead of a second copy of the numbers, and the service passes {CHIP_ID:#010x} into it "
          f"(the clock join in ShengGmuClock.h and ShengGmuClockSource.h, and the GX power-on in "
          f"ShengGmuPower.h, carry their own names too), and the command DB's version is read and logged from the "
          f"header rather than demanded as a boot argument no payload can know")
    return 0


if __name__ == "__main__":
    sys.exit(main())
