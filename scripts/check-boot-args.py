#!/usr/bin/env python3
"""Hold the boot arguments the board passes to the arguments the code reads.

A boot argument is an interface with no compiler behind it: a name spelled
differently on either side does not fail the build, it makes the read return
zero.  On this board that has already happened once -- the GPU bring-up gate
read `gpu-bringup`, nothing in `board.toml` passed it, and the whole GPU path
was skipped in silence.  So this check names both ends and compares them:

  * every `PE_parse_boot_argn("name", ...)` literal in the production sources
    under drivers/Adreno650 and package/ (the host tests are not sources);
  * every name in `[payload] kernel_args`.

The rule is not "the two sets are equal": a driver switch may legitimately
have a compiled-in default and no business being passed at boot.  The rule is
that every read name is either declared or listed in OPTIONAL with the reason
it is not, every declared name is read by some source or belongs to the
framework's own command line, and the names the board must pass are named
here so removing one is a failure rather than a quiet zero.
"""
import pathlib
import re
import sys
import tomllib

ROOT = pathlib.Path(__file__).resolve().parents[1]
BOARD = ROOT / "board.toml"

SOURCES = ("drivers/Adreno650", "package")
SUFFIXES = (".c", ".h", ".cpp", ".mm")
PARSE = re.compile(r'PE_parse_boot_argn\s*\(\s*"([^"]+)"')

# The names the driver reads in production code, pinned.  A rename on either
# side is a change to this table, which is the point: the table is the record.
DRIVER = {
    "gpu-bringup": "the gate that starts the board GPU path at all",
    "gpu-asid": "the address space the GPU context programs",
    "gpu-sid": "optional override for the stream id the tree supplies",
    "gpu-slot": "optional override for the stream-match slot the table supplies",
    "gpu-bank": "optional override for the context bank the table supplies",
    "gpu-ttbr": "the page-table mode the publish path selects",
    "gpu-bo-contig": "maximum contiguous buffer size",
    "gpu-metal-opens": "limit on open Metal contexts",
    "gpu-metal": "publishes the staged Metal accelerator after the IOGPUFamily kext load",
    "gpu-timeline": "the timeline diagnostic switch",
    "diag": "the diagnostic bucket the timeline switch falls back to",
    "alioth-gpu-clients": "alioth tuning switch",
    "alioth-gpu-no-clients": "alioth tuning switch",
    "alioth-gpu-no-update": "alioth tuning switch",
    "alioth-gpu-norestart": "alioth tuning switch",
    "alioth-gpu-wfi": "alioth tuning switch",
    "alioth-pixel-check": "alioth tuning switch",
}

# Read by the driver, but deliberately not on this board's command line: each
# has a compiled-in default and turning it on is a debugging decision.
OPTIONAL = {
    "gpu-sid": "default: the GMU node's iommus entry",
    "gpu-slot": "default: the first free stream-match slot",
    "gpu-bank": "default: the lowest context bank no live entry names",
    "gpu-ttbr": "default: the mode the publish path computes",
    "gpu-bo-contig": "default: the allocator's own limit",
    "gpu-metal-opens": "default: 1000000 contexts",
    "gpu-metal": "default: off; the accelerator publish is a bring-up step, not a boot default",
    "gpu-timeline": "default: off unless diag=1",
    "diag": "default: 0",
    "alioth-gpu-clients": "default: off",
    "alioth-gpu-no-clients": "default: off",
    "alioth-gpu-no-update": "default: the measured history (0)",
    "alioth-gpu-norestart": "default: off",
    "alioth-gpu-wfi": "default: off",
    "alioth-pixel-check": "default: off",
}

# The framework's own command line, not the GPU driver's: the kernel, the
# arch timer, the serial console, the storage path and the legacy display.
FRAMEWORK = {
    "debug", "serial", "cpus", "sweetsmp", "keepsyms", "-noprogress",
    "nointr_consio", "rd", "ignition_level", "wdt_test", "ufsrw", "rootrw",
    "wdt", "sweetfb_hz", "sweetecon", "sweetfb_noconsole", "sweetlog",
    "sweettouch", "sweetts", "sweettouchdelay", "sweetkeys", "rpmhrsc",
    "rpmhtcs", "sweetfb_offy",
}

# Read outside the literal scan above.  PE_panic_reset_armed() in
# native-panic-reset.patch asks for "panic-reset" and defaults to armed when the
# argument is absent; check-panic-reset.py holds that end of the name.
# "native-gpu-bringup" is read by a board source, but through SDM845_GPU_KERNEL_ARG
# in package/Sdm845KernelHooks.c rather than a literal, so the scan cannot see it;
# check-kernel-hooks.py holds that end.
KERNEL = {
    "panic-reset": "the PSCI reset switch on the panic halt path",
    "native-gpu-bringup": "the board GPU window probe in package/Sdm845KernelHooks.c",
}

# The board must pass these: the code has no default that survives, so their
# absence is the silent-skip defect this check exists for.
REQUIRED = ("gpu-bringup", "gpu-asid")


def read_sources():
    names = set()
    for base in SOURCES:
        for path in (ROOT / base).rglob("*"):
            if not path.is_file() or path.suffix not in SUFFIXES:
                continue
            if "tests" in path.parts or path.name.startswith("test_"):
                continue
            names.update(PARSE.findall(path.read_text(encoding="utf-8", errors="replace")))
    return names


def declared_kernel_args(board):
    payload = board.get("payload", {})
    args = payload.get("kernel_args", [])
    if not isinstance(args, list) or not all(isinstance(entry, str) for entry in args):
        raise ValueError("[payload] kernel_args is not a list of strings")
    names = []
    for entry in args:
        if not entry or entry.startswith("-"):
            names.append(entry)
            continue
        names.append(entry.split("=", 1)[0])
    return names


def check(read, declared, problems):
    for name in sorted(read - set(DRIVER)):
        problems.append(f"the sources read {name!r}, which the driver table does not describe")
    for name in sorted(set(DRIVER) - read):
        problems.append(f"the driver table names {name!r}, which no production source reads")
    for name in sorted(read):
        if name not in declared and name not in OPTIONAL:
            problems.append(f"{name!r} is read with no default, but [payload] kernel_args does not pass it")
    for name in sorted(OPTIONAL):
        if name in declared:
            problems.append(f"{name!r} is listed as optional yet the command line passes it")
        if name not in read:
            problems.append(f"{name!r} is listed as optional yet nothing reads it")
    seen = set()
    for name in declared:
        if name in seen:
            problems.append(f"[payload] kernel_args passes {name!r} twice")
        seen.add(name)
        if name not in read and name not in FRAMEWORK and name not in KERNEL:
            problems.append(f"[payload] kernel_args passes {name!r}, which neither the driver nor the framework reads")
    for name in REQUIRED:
        if name not in declared:
            problems.append(f"[payload] kernel_args does not pass the required {name!r}")


def main():
    problems = []
    try:
        board = tomllib.loads(BOARD.read_text(encoding="utf-8"))
        declared = declared_kernel_args(board)
    except (OSError, ValueError, tomllib.TOMLDecodeError) as error:
        print(f"FAIL: {error}")
        return 1
    read = read_sources()
    check(read, declared, problems)
    for problem in problems:
        print(f"FAIL: {problem}")
    if problems:
        return 1
    optional = len(OPTIONAL)
    print(f"ok: the {len(read)} boot arguments the board's sources read are all accounted for: "
          f"{len(REQUIRED)} are required on [payload] kernel_args and passed, {optional} have compiled-in "
          f"defaults and are deliberately not passed, and every other entry on the "
          f"{len(declared)}-argument command line belongs to the framework rather than the GPU driver")
    return 0


if __name__ == "__main__":
    sys.exit(main())
