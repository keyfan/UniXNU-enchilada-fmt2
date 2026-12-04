#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check that a panic can restart the phone instead of parking it.

XNU ends a panic in panic_spin_forever().  Everything that could reset the SoC
goes through PEHaltRestart(), which calls PE_halt_restart if a platform
installed one and answers -1 otherwise, and this port installs none: the phone
stayed in Qualcomm's CrashDump Mode until the watchdog bit or a held power
button freed it, which also meant no probe could run unattended.

native-panic-reset.patch adds a PSCI SYSTEM_RESET on that path.  The call only
works if all four pieces agree: the patch itself (with the reset placed after
the panic buffers are flushed, and gated by a boot argument that defaults to
armed), the arm64 series that applies it, the build script that turns the knob
into a per-object define for both objects it touches, and the defconfig that
turns the knob on.  Each is silent on its own -- a macro that reaches only one
of the two objects still links and still spins -- so this check reads all four.
"""
import re
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FRAMEWORK = ROOT.parent / "UniXNU-fmt2"
BOARD = ROOT / "board.toml"
DEFCONFIG = ROOT / "configs" / "enchilada_defconfig"

PATCH = FRAMEWORK / "patches" / "xnu" / "native-panic-reset.patch"
SERIES = FRAMEWORK / "profiles" / "arch" / "arm64" / "patches" / "xnu" / "series"
BUILD = FRAMEWORK / "scripts" / "build-xnu-4k-baseline.sh"

# The three halt types that ask for a restart.  kPEPanicSync asks for a flush and
# kPEHangCPU asks to hang, so neither may appear in the reset condition.
RESET_TYPES = (
    "kPEPanicRestartCPU",
    "kPEPanicRestartCPUNoCallouts",
    "kPERestartCPU",
)
RESET_CONDITION = (
    "if ((type == kPEPanicRestartCPU || type == kPEPanicRestartCPUNoCallouts ||\n"
    "\t    type == kPERestartCPU) && PE_panic_reset_armed()) {"
)
SMC = "__asm__ volatile (\"smc #0\""


def read(path, problems):
    try:
        return path.read_text(encoding="utf-8")
    except OSError:
        problems.append(f"{path}: missing")
        return None


def added_text(patch):
    """The lines the patch adds, with the diff's leading '+' removed.

    A unified diff is not source: every added line carries one marker character,
    and a check against the raw file text would pass on a patch whose lines were
    all context.  Reconstructing the added side is enough for the rules here.
    """
    lines = []
    for line in patch.splitlines():
        if line.startswith("+++") or line.startswith("---"):
            continue
        if line.startswith("+"):
            lines.append(line[1:])
    return "\n".join(lines)


def patch_text(problems):
    text = read(PATCH, problems)
    if text is None:
        return None
    added = added_text(text)
    header = (
        "--- a/pexpert/pexpert/pexpert.h\n",
        "--- a/pexpert/arm/pe_init.c\n",
        "--- a/iokit/Kernel/IOPlatformExpert.cpp\n",
    )
    for line in header:
        if line not in text:
            problems.append(f"native-panic-reset.patch: no hunk for {line[6:].strip()}")
    for line in text.splitlines():
        if line.startswith("--- ") and not line.startswith("--- a/"):
            problems.append(f"native-panic-reset.patch: {line!r} is not an a/ path, so git apply -p1 misses it")
        if line.startswith("+++ ") and not line.startswith("+++ b/"):
            problems.append(f"native-panic-reset.patch: {line!r} is not a b/ path, so git apply -p1 misses it")

    if "#define PSCI_SYSTEM_RESET 0x84000009u" not in added:
        problems.append("native-panic-reset.patch: PSCI_SYSTEM_RESET is not 0x84000009")
    if SMC not in added:
        problems.append("native-panic-reset.patch: the reset does not go through smc #0, and sdm845.dtsi "
                        "declares psci with method = \"smc\"")
    if 'PE_parse_boot_argn("panic-reset"' not in added:
        problems.append("native-panic-reset.patch: the reset is not gated by the panic-reset boot argument")
    if "PE_halt_restart" not in added:
        problems.append("native-panic-reset.patch: the comment no longer names the hook that is missing")

    # The reset has to sit after the panic buffers have been flushed: the label
    # the hook is attached to follows IOCPURunPlatformPanicActions (kPEPanicEnd)
    # and the kPEPanicSync arm in this function.
    anchor = " skip_to_haltRestart:\n+#if defined(XNU_PANIC_RESET) && XNU_PANIC_RESET"
    if anchor not in text:
        problems.append("native-panic-reset.patch: the reset is not attached to skip_to_haltRestart, so it "
                        "may run before the panic buffers are flushed")
    if RESET_CONDITION not in added:
        problems.append("native-panic-reset.patch: the reset condition is not exactly the three restart "
                        f"types ({', '.join(RESET_TYPES)})")
    for unwanted in ("kPEPanicSync", "kPEHangCPU"):
        condition_at = added.find("if ((type == kPEPanicRestartCPU")
        while condition_at != -1:
            end = added.find(") {", condition_at)
            if end != -1 and unwanted in added[condition_at:end]:
                problems.append(f"native-panic-reset.patch: {unwanted} is in the reset condition")
            condition_at = added.find("if ((type == kPEPanicRestartCPU", end)
    if "return 1;\n}" not in added:
        problems.append("native-panic-reset.patch: panic_reset_armed has no armed default, so an image "
                        "without the argument would keep the old spin")
    return text


def series(problems):
    text = read(SERIES, problems)
    if text is None:
        return None
    lines = [line.strip() for line in text.splitlines() if line.strip() and not line.strip().startswith("#")]
    ours = [index for index, line in enumerate(lines) if line.endswith("native-panic-reset.patch")]
    if not ours:
        problems.append("profiles/arch/arm64/patches/xnu/series: native-panic-reset.patch is not listed, so "
                        "the patch never reaches the tree")
        return None
    if len(ours) > 1:
        problems.append(f"profiles/arch/arm64/patches/xnu/series: native-panic-reset.patch is listed "
                        f"{len(ours)} times")
    before = [line for line in lines[:ours[0]] if line.endswith("native-dt-panic-region.patch")]
    if not before:
        problems.append("profiles/arch/arm64/patches/xnu/series: native-dt-panic-region.patch no longer "
                        "precedes native-panic-reset.patch; both edit pe_init.c and the order is the one "
                        "that applies")
    return ours[0] + 1, len(lines)


def build_script(problems):
    text = read(BUILD, problems)
    if text is None:
        return
    if "PANIC_RESET=${XNU_PANIC_RESET:-0}" not in text:
        problems.append("scripts/build-xnu-4k-baseline.sh: the script does not read XNU_PANIC_RESET")
    if "must be 0 or 1" not in text or "XNU_PANIC_RESET must be 0 or 1" not in text:
        problems.append("scripts/build-xnu-4k-baseline.sh: XNU_PANIC_RESET is not validated as 0 or 1")

    # A second per-object assignment would replace the first one wholesale: the
    # pe_init line has to carry both macros, and each object has to be named once.
    for token, macro in (
        ("pe_init.o_CFLAGS_ADD", "-DXNU_DT_PANIC_REGION=$DT_PANIC_REGION -DXNU_PANIC_RESET=$PANIC_RESET"),
        ("IOPlatformExpert.cpo_CFLAGS_ADD", "-DXNU_PANIC_RESET=$PANIC_RESET"),
    ):
        lines = [line for line in text.splitlines() if token in line and "EXTRA_MAKE_ARGS" in line]
        if not lines:
            problems.append(f"scripts/build-xnu-4k-baseline.sh: no {token} assignment, so the object is "
                            "built without XNU_PANIC_RESET")
            continue
        if len(lines) > 1:
            problems.append(f"scripts/build-xnu-4k-baseline.sh: {token} is assigned {len(lines)} times; the "
                            "last assignment replaces the others")
        if macro not in lines[-1]:
            problems.append(f"scripts/build-xnu-4k-baseline.sh: {token} does not pass {macro}")


def defconfig(problems):
    text = read(DEFCONFIG, problems)
    if text is None:
        return
    if "CONFIG_XNU_PANIC_RESET=y" not in text:
        problems.append("configs/enchilada_defconfig: CONFIG_XNU_PANIC_RESET is not y, so the patch is "
                        "applied but its code is compiled out")


def kernel_args(problems):
    if not BOARD.exists():
        problems.append("board.toml: missing")
        return None
    with BOARD.open("rb") as handle:
        board = tomllib.load(handle)
    args = board.get("payload", {}).get("kernel_args") or []
    values = [arg for arg in args if str(arg).startswith("panic-reset")]
    if not values:
        problems.append("board.toml [payload] kernel_args: panic-reset is not passed, so the command line "
                        "does not say which way the default was chosen")
        return None
    if len(values) > 1:
        problems.append("board.toml [payload] kernel_args: panic-reset is passed twice")
    name, _, value = str(values[-1]).partition("=")
    try:
        armed = int(value, 0)
    except ValueError:
        problems.append(f"board.toml [payload] kernel_args: {values[-1]!r} is not panic-reset=<number>")
        return None
    # panic-reset=0 is refused because it leaves a panic spinning forever and no
    # probe could run unattended -- except for the one instrument whose whole
    # point is to stay halted: the panic screen renders the message on the frame
    # buffer and then stops, so the SoC must NOT reset before the panel is
    # photographed.  That run is attended, and the delay/stage instruments are
    # off in it, so the exception is exactly `panic_screen = true`.
    if armed == 0 and not board.get("payload", {}).get("panic_screen"):
        problems.append("board.toml [payload] kernel_args: panic-reset=0 leaves a panic spinning in "
                        "panic_spin_forever, which is the behaviour this unit removes")
    return armed


def debug_argument(problems):
    """Refuse a debug= value whose DB_NMI bit skips the halt path.

    osfmk/kern/debug.c:415-428 sets panicDebugging when debug_boot_arg has
    DB_NMI (0x4), and :1556 then skips kdp_machine_reboot_type() entirely:
    the reset this checker pins would be compiled in and never called, and
    every panic would end in panic_spin_forever().  DB_KPRT (0x8) is the bit
    that actually buys console output.
    """
    if not BOARD.exists():
        return
    with BOARD.open("rb") as handle:
        board = tomllib.load(handle)
    args = [str(arg) for arg in board.get("payload", {}).get("kernel_args") or []]
    values = [arg for arg in args if arg.startswith("debug")]
    if not values:
        return
    if len(values) > 1:
        problems.append("board.toml [payload] kernel_args: debug= is passed twice")
    _, _, value = values[-1].partition("=")
    try:
        bits = int(value, 0)
    except ValueError:
        problems.append(f"board.toml [payload] kernel_args: {values[-1]!r} is not debug=<number>")
        return
    if bits & 0x4:
        problems.append(f"board.toml [payload] kernel_args: {values[-1]!r} sets DB_NMI (0x4), which "
                        "turns panicDebugging on and makes osfmk/kern/debug.c:1556 skip the reboot "
                        "path, so the reset this checker pins is never reached; use 0x8")


def main():
    problems = []
    patch_text(problems)
    position = series(problems)
    build_script(problems)
    defconfig(problems)
    armed = kernel_args(problems)
    debug_argument(problems)
    if problems:
        for problem in problems:
            print(f"error: {problem}", file=sys.stderr)
        return 1
    where = (
        f"is patch {position[0]} of {position[1]} in the arm64 series, behind native-dt-panic-region"
        if position
        else "is in the arm64 series"
    )
    screen = bool(tomllib.loads(BOARD.read_text(encoding="utf-8")).get("payload", {}).get("panic_screen"))
    armed_by = (
        "panic-reset=0 on purpose, because this build draws the panic screen and the panel must not be "
        "cleared before it is photographed"
        if screen and armed == 0
        else f"panic-reset={armed}"
    )
    print("ok: native-panic-reset.patch resets through PSCI SYSTEM_RESET on the three restart types at "
          f"skip_to_haltRestart, {where}, and reaches both pe_init.o and IOPlatformExpert.cpo through "
          f"XNU_PANIC_RESET=y, armed by {armed_by} with a debug= value that leaves DB_NMI clear "
          "so osfmk/kern/debug.c:1556 reaches the reboot")
    return 0


if __name__ == "__main__":
    sys.exit(main())
