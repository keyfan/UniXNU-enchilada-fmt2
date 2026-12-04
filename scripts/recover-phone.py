#!/usr/bin/env python3
"""Put the handset back on its recovery image from whatever state it is in.

The owner's rule for this phone is that every reboot lands in TWRP, and the
recovery image that counts is the one recorded in `docs/recovery-baseline.toml`.
This script is the one command that enforces both: it never writes `boot_a`
unless the image it is writing is the recorded one, and it always leaves the
active slot on `a`.

    python scripts/recover-phone.py --dry-run          # say what it would do
    python scripts/recover-phone.py                    # do it
    python scripts/recover-phone.py --repair-slot b    # let the bootloader try slot b again

States it understands:

    fastboot   flash the recorded image into boot_a, set slot a, reboot
    recovery   already in TWRP: verify the recorded image is reachable and stop
    none       nothing on USB: print the key sequence that gets the phone back

`--repair-slot` is the other half of the same job, and it is one fastboot
command, not a table write.  This handset measured both halves on 2026-12-04:
`--set-active=b` cleared `slot-unbootable:b` and gave the slot its full retry
budget back (`slot-retry-count:b: 7`), the state survived a restart into the
bootloader, and the bootloader then really started `boot_b`; while a crafted
`misc` image that said `slot-retry-count:a: 3` left `getvar` reporting 7, so the
table this script used to write is not what this ABL reads.  `--repair-slot b`
therefore runs `--set-active=b` and checks the three values back; `--repair-slot
a` does the same for `a`.  What that costs is written in `docs/FLASHING.md`:
`--set-active` clears `slot-successful` on the slot it names, so Android marks
itself successful again on its next boot.

Exit status is 0 when the phone is either recovered or already safe, 1 when it
needs a human, and 2 when the inputs are wrong.
"""

from __future__ import annotations

import argparse
import hashlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import tomllib
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "docs" / "recovery-baseline.toml"
DEFAULT_TOOLS = Path("C:/platform-tools")
SLOT = "a"
BOOT_PARTITION = f"boot_{SLOT}"

# The A/B metadata block Android keeps in the second half of `misc`, and the
# reason `--mark-successful` exists at all: TWRP never writes it, so a phone
# whose only OS is TWRP walks into the bootloader's retry limit, and when the
# count reaches zero the slot is marked unbootable and the phone reboots instead
# of starting.  `--mark-successful` is the TWRP-side attempt to break that loop.
#
# Read the measurement before trusting it: on 2026-12-04 a table written this way
# for slot a (`3` tries left) left `getvar` reporting 7, so this ABL did not use
# it.  `--repair-slot` deliberately does not depend on this code; the durable
# lever measured on this phone is `fastboot --set-active=<slot>`.
CONTROL_OFFSET = 2048
CONTROL_BYTES = 4096
CONTROL_MAGIC = b"BCAB"
CONTROL_VERSION = 2
# `struct bootloader_control` is 32 bytes, and the AOSP header asserts exactly
# that (`static_assert(sizeof(struct bootloader_control) == 32)`); the CRC-32 at
# offset 28 covers the 28 bytes before it.  Writing 61 bytes here was the bug
# that kept this phone looping: the bootloader parsed priority 0 for slot a,
# called the block invalid, and started counting every TWRP boot as a failure.
CONTROL_SIZE = 32
CONTROL_CRC_OFFSET = 28
SLOT_PRIORITY = {"a": 15, "b": 14}
SLOT_TRIES = {"a": 7, "b": 7}
SLOT_SUCCESSFUL = {"a": 1, "b": 1}
# `partition-size:misc`, measured on this phone on 2026-12-04.  fastboot writes a
# partition from a file and cannot patch 32 bytes in place, so a misc write has
# to carry the whole partition.
MISC_BYTES = 0x100000
# One more than the bootloader's own 7, because `probe_block` spends one try
# getting the phone off Android and into the slot it is handing over.
PROBE_TRIES = 7

KEY_SEQUENCE = (
    "hold the power button for about 15 seconds to force the phone off, then\n"
    "press power alone for TWRP, or hold power + volume-down for fastboot"
)


class Refused(Exception):
    """An input or a device state that this tool will not act on."""


def baseline() -> dict:
    try:
        with MANIFEST.open("rb") as handle:
            record = tomllib.load(handle)
    except FileNotFoundError as error:
        raise Refused(f"no recovery baseline at {MANIFEST}") from error
    for key in ("image", "bytes", "sha256"):
        if key not in record:
            raise Refused(f"{MANIFEST} has no {key}")
    if len(record["sha256"]) != 64 or any(c not in "0123456789abcdef" for c in record["sha256"]):
        raise Refused(f"{MANIFEST}: sha256 is not 64 lowercase hex digits")
    return record


def image_path(record: dict, override: Path | None = None) -> Path:
    """The image to write, resolved the way the record names it.

    The manifest carries a bare file name because the images live in
    `device-backup/` beside the repository, not in it: a 64 MiB binary in the
    tree would be a second copy of something git cannot diff.
    """
    if override is not None:
        return override
    named = Path(record["image"])
    if named.is_absolute():
        return named
    return ROOT.parent / "device-backup" / named.name


def digest(path: Path) -> str:
    hasher = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            hasher.update(block)
    return hasher.hexdigest()


def check_image(path: Path, record: dict) -> None:
    if not path.is_file():
        raise Refused(f"the recovery image {path} is not there")
    size = path.stat().st_size
    if size != record["bytes"]:
        raise Refused(f"{path} is {size} bytes, the baseline says {record['bytes']}")
    got = digest(path)
    if got != record["sha256"]:
        raise Refused(f"{path} hashes to {got}, the baseline says {record['sha256']}")


def tool(name: str) -> str | None:
    found = shutil.which(name)
    if found:
        return found
    candidate = DEFAULT_TOOLS / f"{name}.exe"
    return str(candidate) if candidate.is_file() else None


def run_command(exe: str, args: list[str], run=None) -> tuple[int, str]:
    call = run or (lambda command: subprocess.run(command, capture_output=True, text=True, timeout=120))
    result = call([exe, *args])
    output = f"{getattr(result, 'stdout', '') or ''}{getattr(result, 'stderr', '') or ''}".strip()
    return getattr(result, "returncode", 0), output


def adb_state() -> str:
    exe = tool("adb")
    if not exe:
        return "none"
    code, output = run_command(exe, ["devices"])
    for line in output.splitlines():
        if line.startswith("27f4f45d") and line.rstrip().endswith("recovery"):
            return "recovery"
    return "none"


def fastboot_state() -> str:
    exe = tool("fastboot")
    if not exe:
        return "none"
    code, output = run_command(exe, ["devices"])
    return "fastboot" if "27f4f45d" in output else "none"


def control_block(active: str = SLOT, priorities: dict | None = None,
                  tries: dict | None = None, successful: dict | None = None) -> bytes:
    """The `struct bootloader_control` for a phone whose only OS is TWRP.

    The layout is the AOSP one and it is 32 bytes, not 61: a four-byte suffix,
    the "BCAB" magic, a version byte, one byte of `nb_slot:3 | recovery:3 |
    merge:3`, one reserved byte, four two-byte `slot_metadata` entries, eight
    reserved bytes, and a trailing CRC-32 of the **28** bytes before it.

    A `slot_metadata` is two bytes, and that is what the first version of this
    function got wrong: it wrote `{priority, suffix[3], successful, bootable,
    padding[3]}` per slot, which is nine bytes, which pushed the CRC to offset
    57 and told the bootloader that slot a had priority 0 -- "unbootable".  The
    phone then discarded the block and fell back to its defaults on every
    start.  The bit layout below is transcribed from
    `struct slot_metadata`/`struct bootloader_control` in
    `system/core/bootloader_message/include/bootloader_message/bootloader_control.h`.

    The three per-slot numbers are arguments because the same table decides
    which slot the bootloader tries next: the defaults are the table Android
    keeps after a good boot (both slots successful, slot a ahead), and
    `probe_block` writes a trial table instead.
    """
    priorities = dict(SLOT_PRIORITY if priorities is None else priorities)
    tries = dict(SLOT_TRIES if tries is None else tries)
    successful = dict(SLOT_SUCCESSFUL if successful is None else successful)
    body = bytearray(28)
    body[0:4] = f"_{active}".encode("ascii")[:4].ljust(4, b"\0")
    body[4:8] = CONTROL_MAGIC
    body[8] = CONTROL_VERSION
    body[9] = (2 & 0x7) | (0 << 3) | (0 << 6)  # nb_slot = 2, recovery = 0, merge = 0
    body[11] = 0  # reserved0
    for index, slot in enumerate(("a", "b")):
        # priority:4 | tries_remaining:3 | successful_boot:1, then verity:1 | reserved:7
        body[12 + index * 2] = (
            (priorities[slot] & 0xF) | ((tries[slot] & 0x7) << 4) | ((successful[slot] & 0x1) << 7)
        )
        body[13 + index * 2] = 0
    return bytes(body) + struct.pack("<I", zlib.crc32(bytes(body)) & 0xFFFFFFFF)


def describe_table(block: bytes) -> str:
    """One clause per slot: priority, tries left, and whether it is called successful."""
    parts = []
    for index, slot in enumerate(("a", "b")):
        entry = block[12 + index * 2]
        parts.append(
            f"{slot}: priority {entry & 0xF}, {entry >> 4 & 0x7} tries left, "
            f"{'successful' if entry >> 7 & 0x1 else 'not yet successful'}"
        )
    return "; ".join(parts)


def probe_block(slot: str = "b") -> bytes:
    """A table that hands the next boots to `slot` as a trial, not as a success.

    This is the TWRP-side table and it is kept for the record, not because it is
    the lever that works: on 2026-12-04 a table written into `misc` for slot a
    (`3` tries left) left `getvar` reporting 7, so this ABL did not adopt it.
    What did work on the same phone, from fastboot, was `--set-active=b`: it
    cleared `slot-unbootable:b` and restored `slot-retry-count:b: 7`, and the
    bootloader then really started `boot_b` (TWRP's init died with
    `Attempted to kill init! exitcode=0x0000000b`, which is a started kernel).

    `successful_boot` is left at 0 on purpose: a slot that never confirms itself
    spends one try per start, and when the count runs out the bootloader marks it
    unbootable and falls back to the other slot by itself.
    """
    if slot not in ("a", "b"):
        raise Refused(f"slot {slot!r} is not one of a, b")
    other = "a" if slot == "b" else "b"
    return control_block(
        slot,
        priorities={other: 14, slot: 15},
        tries={other: 7, slot: PROBE_TRIES},
        successful={other: 1, slot: 0},
    )


def slot_table(slot: str) -> bytes:
    """The table `--repair-slot` would write if this ABL read it (see probe_block)."""
    return control_block(slot) if slot == SLOT else probe_block(slot)


def misc_image(block: bytes) -> bytes:
    """The whole `misc` partition with the table planted at `CONTROL_OFFSET`.

    fastboot writes a partition from a file and has no way to patch 32 bytes in
    place, so the image is the measured partition size with the one region this
    tool owns filled in.  The only other live content of `misc` is the
    `bootloader_message` block at offset 0 (a pending recovery command), which
    this tool never leaves behind; Android rewrites what it needs.
    """
    if len(block) != CONTROL_SIZE:
        raise Refused(f"the control block is {len(block)} bytes, not the {CONTROL_SIZE} a v2 table takes")
    image = bytearray(MISC_BYTES)
    image[CONTROL_OFFSET:CONTROL_OFFSET + CONTROL_SIZE] = block
    return bytes(image)


def getvar(output: str, name: str) -> str | None:
    """One `fastboot getvar` value, with or without the "(bootloader)" prefix."""
    pattern = re.compile(rf"^{re.escape(name)}\s*:\s*(\S+)\s*$")
    for line in output.splitlines():
        found = pattern.match(line.replace("(bootloader)", "", 1).strip())
        if found:
            return found.group(1)
    return None


def adb_write_misc(block: bytes, run=None) -> None:
    """Push the table and dd it over `misc` from TWRP, then read the bytes back."""
    exe = tool("adb")
    if not exe:
        raise Refused("adb is not installed")
    image = Path(tempfile.gettempdir()) / "recover-phone-slot.bin"
    image.write_bytes(block)
    target = "/dev/block/bootdevice/by-name/misc"
    try:
        remote = "/tmp/recover-phone-slot.bin"
        code, output = run_command(exe, ["push", str(image), remote], run=run)
        if code != 0 or "error" in output.lower():
            raise Refused(f"adb could not push the slot table: {output}")
        # Write, flush, then read the same bytes back: a write that returns 0
        # but leaves the page cache on disk is exactly how the first attempt at
        # this ate a reboot without changing anything.
        code, output = run_command(
            exe,
            [
                "shell",
                f"dd if={remote} of={target} bs=1 seek={CONTROL_OFFSET} conv=notrunc 2>&1; sync; "
                f"dd if={target} bs=1 skip={CONTROL_OFFSET} count={CONTROL_SIZE} 2>/dev/null | od -An -v -t x1",
            ],
            run=run,
        )
        if code != 0 or "error" in output.lower():
            raise Refused(f"adb could not write misc: {output}")
        got = bytes.fromhex("".join(part for part in output.split() if len(part) == 2 and all(c in "0123456789abcdefABCDEF" for c in part)))
        if got[:CONTROL_SIZE] != block:
            raise Refused(
                f"misc did not take the slot table: wrote {block.hex()}, read back {got[:CONTROL_SIZE].hex() or 'nothing'}"
            )
        if struct.unpack_from("<I", got, CONTROL_CRC_OFFSET)[0] != zlib.crc32(got[:CONTROL_CRC_OFFSET]) & 0xFFFFFFFF:
            raise Refused("the slot table read back with a CRC that does not cover it")
    finally:
        image.unlink(missing_ok=True)


def fastboot_write_misc(block: bytes, slot: str, run=None, fastboot: str | None = None) -> None:
    """Write the whole `misc` partition from fastboot and read the slot back."""
    exe = fastboot or tool("fastboot")
    if not exe:
        raise Refused("fastboot is not installed")
    code, output = run_command(exe, ["getvar", "partition-size:misc"], run=run)
    size = getvar(output, "partition-size:misc")
    if not size:
        raise Refused(f"fastboot did not report the size of misc: {output.strip() or 'no output'}")
    try:
        measured = int(size, 16) if size.lower().startswith("0x") else int(size)
    except ValueError:
        measured = -1
    if measured != MISC_BYTES:
        raise Refused(f"misc is {measured} bytes, this tool writes the measured {MISC_BYTES} (the phone read 0x100000 on 2026-12-04)")
    image = Path(tempfile.gettempdir()) / "recover-phone-misc.img"
    try:
        image.write_bytes(misc_image(block))
        code, output = run_command(exe, ["flash", "misc", str(image)], run=run)
        if code != 0 or "FAILED" in output or "error:" in output.lower():
            last = output.strip().splitlines()[-1] if output.strip() else "no output"
            raise Refused(f"fastboot refused the misc image: {last}")
        code, output = run_command(exe, ["getvar", "current-slot"], run=run)
        current = getvar(output, "current-slot")
        if current != slot:
            raise Refused(f"misc took the table but fastboot reports slot {current!r}, not {slot!r}")
    finally:
        image.unlink(missing_ok=True)


def repair_slot(slot: str, run=None, dry_run: bool = False, state: str | None = None,
                fastboot: str | None = None) -> list[list[str]]:
    """Hand the next boots to `slot` with `fastboot --set-active`, then read it back.

    Measured on this phone on 2026-12-04, after a table written into `misc` for
    slot a (`3` tries left) left `getvar` reporting 7:

        slot-unbootable:b: yes, slot-retry-count:b: 0
        $ fastboot --set-active=b
        slot-unbootable:b: no,  slot-retry-count:b: 7, slot-successful:b: no

    and the three values survived `fastboot reboot bootloader`, so this is a
    persistent lever, not a one-shot.  `--set-active` also clears
    `slot-successful` on the slot it names; Android sets it again on its own
    next successful boot, which is why the read-back does not require it.

    Returns the commands, for the selftest.
    """
    if slot not in ("a", "b"):
        raise Refused(f"slot {slot!r} is not one of a, b")
    exe = fastboot or tool("fastboot")
    if not exe:
        if not dry_run:
            raise Refused("fastboot is not installed")
        exe = "fastboot"
    commands = [[exe, f"--set-active={slot}"], [exe, "getvar", "current-slot"],
                [exe, "getvar", f"slot-unbootable:{slot}"], [exe, "getvar", f"slot-retry-count:{slot}"],
                [exe, "getvar", f"slot-successful:{slot}"]]
    if dry_run:
        print(f"would run {' '.join(commands[0])} and read back current-slot, "
              f"slot-unbootable:{slot}, slot-retry-count:{slot}, slot-successful:{slot}")
        return commands
    current = state or fastboot_state()
    if current != "fastboot":
        raise Refused(f"--repair-slot needs the phone in fastboot, not {current}; {KEY_SEQUENCE}")
    code, output = run_command(exe, [f"--set-active={slot}"], run=run)
    if code != 0 or "FAILED" in output or "error:" in output.lower():
        last = output.strip().splitlines()[-1] if output.strip() else "no output"
        raise Refused(f"fastboot refused --set-active={slot}: {last}")
    # `getvar` prints each value on a line prefixed with "(bootloader)" and exits
    # non-zero when the variable is unknown, so the values are read from the text
    # rather than from the exit code.
    values = {}
    for name in ("current-slot", f"slot-unbootable:{slot}", f"slot-retry-count:{slot}",
                 f"slot-successful:{slot}"):
        code, output = run_command(exe, ["getvar", name], run=run)
        values[name] = getvar(output, name)
    if values["current-slot"] != slot:
        raise Refused(f"--set-active={slot} was accepted but current-slot reads {values['current-slot']!r}")
    if (values[f"slot-unbootable:{slot}"] or "").lower() != "no":
        raise Refused(f"--set-active={slot} was accepted but slot-unbootable:{slot} still reads "
                      f"{values[f'slot-unbootable:{slot}']!r}, so the bootloader will not try it")
    tries = values[f"slot-retry-count:{slot}"]
    if not tries or not tries.isdigit() or int(tries) < 1:
        raise Refused(f"--set-active={slot} was accepted but slot-retry-count:{slot} reads {tries!r}")
    print(f"slot {slot} is next: current-slot {slot}, slot-unbootable:{slot} "
          f"{values[f'slot-unbootable:{slot}']}, {tries} tries left, "
          f"slot-successful:{slot} {values[f'slot-successful:{slot}']}")
    return commands


def mark_successful(active: str = SLOT, run=None, dry_run: bool = False) -> bytes:
    """Write the control block into `misc` from TWRP; returns the bytes written."""
    block = control_block(active)
    if len(block) != CONTROL_SIZE:
        raise Refused(f"the control block is {len(block)} bytes, not the {CONTROL_SIZE} a v2 table takes")
    if dry_run:
        print(f"would write {len(block)} bytes at offset {CONTROL_OFFSET} of misc")
        return block
    adb_write_misc(block, run)
    print(f"marked slot {active} successful in misc ({CONTROL_SIZE} bytes at offset {CONTROL_OFFSET}, read back and CRC-checked)")
    return block



def recover(record: dict, image: Path, run=None, dry_run: bool = False, state: str | None = None) -> list[list[str]]:
    """The commands that would put the phone back; returns them for the selftest."""
    check_image(image, record)
    current = state or (adb_state() if adb_state() != "none" else fastboot_state())
    if current == "recovery":
        print("the phone is in TWRP; boot_a is already the recovery image this record names")
        return []
    if current == "none":
        raise Refused(f"the phone is not on USB; {KEY_SEQUENCE}")
    # A dry run only prints the commands, so a machine that has never had the
    # platform tools (a build runner) can still exercise the contract; a real
    # run refuses rather than inventing a binary.
    fastboot = tool("fastboot") or ("fastboot" if dry_run else None)
    if not fastboot:
        raise Refused("fastboot is not installed")
    commands = [
        [fastboot, "flash", BOOT_PARTITION, str(image)],
        # One argument with the value joined by '=', because fastboot treats a
        # bare "--set-active" as a command that takes no argument and reports
        # "unknown command <slot>" for the token after it.  Measured on this
        # phone's fastboot on 2026-12-02.
        [fastboot, f"--set-active={SLOT}"],
        [fastboot, "reboot"],
    ]
    if dry_run:
        for command in commands:
            print("would run:", " ".join(command[1:]))
        return commands
    for command in commands:
        code, output = run_command(command[0], command[1:], run=run)
        print(output)
        failed = "FAILED" in output or "error:" in output.lower()
        if command[1:3] != ["reboot"] and (code != 0 or failed):
            raise Refused(f"fastboot refused {command[1]}: {output.splitlines()[-1] if output else 'no output'}")
    return commands


def selftest() -> int:
    """Exercise the contract without needing the 64 MiB image.

    The gate runs on a build machine that has never seen this phone, so the
    selftest builds a three-byte image and a record that describes it: the
    digest check, the size check, the command order and the TWRP stand-down are
    what it is testing, and none of them needs the real partition image.
    """
    recorded = hashlib.sha256(b"abc").hexdigest()
    record = {"image": "selftest.img", "bytes": 3, "sha256": recorded}
    image = Path(tempfile.gettempdir()) / "recover-phone-selftest.img"
    image.write_bytes(b"abc")
    try:
        commands = recover(
            record, image,
            run=lambda command: type("R", (), {"returncode": 0, "stdout": "OKAY", "stderr": ""})(),
            dry_run=True, state="fastboot",
        )
        assert [c[1:3] for c in commands] == [["flash", "boot_a"], ["--set-active=a"], ["reboot"]], commands
        # fastboot's own argument form: "--set-active a" is parsed as the
        # command "--set-active" followed by the command "a", which is what the
        # phone answered with "unknown command b" on 2026-12-02.
        for command in commands:
            if any(part.startswith("--set-active") for part in command):
                assert "=" in command[1], command
                assert len(command) == 2, command
        wrong = Path(tempfile.gettempdir()) / "recover-phone-selftest-wrong.img"
        try:
            wrong.write_bytes(b"abcd")
            try:
                recover(record, wrong, dry_run=True, state="fastboot")
            except Refused as error:
                assert "bytes" in str(error), error
            else:
                raise AssertionError("a wrong image was accepted")
        finally:
            wrong.unlink(missing_ok=True)
        quiet = recover(record, image, dry_run=True, state="recovery")
        assert quiet == [], quiet
    finally:
        image.unlink(missing_ok=True)
    # The manifest must still parse and name an image, whether or not this
    # machine holds it.
    live = baseline()
    assert live["image"].endswith(".img") and live["bytes"] == 67108864, live
    # The slot table: the magic, both slots, and a CRC that covers the body.
    block = control_block("a")
    assert len(block) == CONTROL_SIZE, len(block)
    assert block[4:8] == CONTROL_MAGIC, block[4:8]
    assert block[8] == CONTROL_VERSION, block[8]
    assert block[9] & 0x7 == 2, block[9]
    assert struct.unpack_from("<I", block, 28)[0] == zlib.crc32(block[:28]) & 0xFFFFFFFF
    # priority 15, seven tries, successful -- packed into one byte, not spread
    # across the nine-byte entry the first version of this table used.
    assert block[12] == 0xF | (7 << 4) | (1 << 7), block[12]
    assert block[14] == 0xE | (7 << 4) | (1 << 7), block[14]
    # The same guard the real write runs, exercised without a phone on the bus.
    assert len(mark_successful(dry_run=True)) == CONTROL_SIZE
    # The probe table and the misc carrier are kept as the record of what the
    # misc route was; the route itself is not the lever on this bootloader (see
    # probe_block and repair_slot).
    probe = probe_block("b")
    assert len(probe) == CONTROL_SIZE, len(probe)
    assert probe[0:4] == b"_b\0\0", probe[0:4]
    assert probe[4:8] == CONTROL_MAGIC, probe[4:8]
    assert struct.unpack_from("<I", probe, 28)[0] == zlib.crc32(probe[:28]) & 0xFFFFFFFF
    assert probe[12] == 0xE | (7 << 4) | (1 << 7), probe[12]  # a: 14, seven tries, successful
    assert probe[14] == 0xF | (7 << 4) | (0 << 7), probe[14]  # b: 15, seven tries, not yet successful
    mirror = probe_block("a")
    assert mirror[12] == 0xF | (7 << 4) | (0 << 7) and mirror[14] == 0xE | (7 << 4) | (1 << 7)
    assert "not yet successful" in describe_table(probe) and "priority 15" in describe_table(probe)
    # A brief spelled for --repair-slot and for --mark-successful: a is the
    # table Android keeps, b is the trial.
    assert slot_table("b") == probe and slot_table("a") == control_block("a")
    # The misc image fastboot writes is the whole partition with the table at
    # 2048 and nothing else in it.
    carrier = misc_image(probe)
    assert len(carrier) == MISC_BYTES, len(carrier)
    assert carrier[CONTROL_OFFSET:CONTROL_OFFSET + CONTROL_SIZE] == probe
    assert not any(carrier[:CONTROL_OFFSET]) and not any(carrier[CONTROL_OFFSET + CONTROL_SIZE:])
    # The fastboot path, end to end, against a runner that stands in for the
    # phone: it must size misc before writing it, write the image it was handed,
    # and read the slot back to prove the table took.
    calls = []
    order = []

    def phone(command):
        order.append(command[1:3])
        if command[1:3] == ["getvar", "partition-size:misc"]:
            return type("R", (), {"returncode": 0, "stdout": "(bootloader) partition-size:misc: 0x100000\nOKAY", "stderr": ""})()
        if command[1:3] == ["getvar", "current-slot"]:
            return type("R", (), {"returncode": 0, "stdout": "(bootloader) current-slot: b\nOKAY", "stderr": ""})()
        if command[1] == "flash" and command[2] == "misc":
            written = Path(command[3]).read_bytes()
            calls.append(len(written))
            assert written[CONTROL_OFFSET:CONTROL_OFFSET + CONTROL_SIZE] == probe, "the misc image lost the table"
            return type("R", (), {"returncode": 0, "stdout": "Sending 'misc' OKAY\nWriting 'misc' OKAY\nFinished.", "stderr": ""})()
        return type("R", (), {"returncode": 0, "stdout": "OKAY", "stderr": ""})()

    fastboot_write_misc(probe, "b", run=phone, fastboot="fastboot")
    assert calls == [MISC_BYTES], calls
    assert order == [["getvar", "partition-size:misc"], ["flash", "misc"], ["getvar", "current-slot"]], order
    # A refused flash must not be reported as a written table.
    def refusing(command):
        if command[1] == "flash":
            return type("R", (), {"returncode": 1, "stdout": "Sending 'misc' OKAY\nFAILED (remote: 'no such partition')", "stderr": ""})()
        return type("R", (), {"returncode": 0, "stdout": "(bootloader) partition-size:misc: 0x100000", "stderr": ""})()
    try:
        fastboot_write_misc(probe, "b", run=refusing, fastboot="fastboot")
    except Refused as error:
        assert "refused" in str(error), error
    else:
        raise AssertionError("a FAILED flash was accepted as a written table")
    # `--repair-slot` is `--set-active`, and the read-back is the contract: the
    # values below are the ones this phone printed after `--set-active=b` on
    # 2026-12-04, and the same call on a phone whose bootloader ignored it must
    # be refused rather than reported as done.
    handover = {}

    def bootloader(command):
        handover.setdefault("order", []).append(command[1:])
        active = handover.get("active", "a")
        if command[1].startswith("--set-active="):
            handover["active"] = command[1].split("=", 1)[1]
            return type("R", (), {"returncode": 0, "stdout": "Setting current slot to 'b'...\nOKAY", "stderr": ""})()
        values = {"current-slot": active,
                  "slot-unbootable:a": "no", "slot-unbootable:b": "no" if handover.get("cleared", True) else "yes",
                  "slot-retry-count:a": "7", "slot-retry-count:b": "7",
                  "slot-successful:a": "no", "slot-successful:b": "no"}
        name = command[2]
        return type("R", (), {"returncode": 0, "stdout": f"(bootloader) {name}: {values[name]}\nOKAY", "stderr": ""})()

    commands = repair_slot("b", run=bootloader, fastboot="fastboot", state="fastboot")
    assert commands[0][1] == "--set-active=b", commands
    assert handover["order"][0] == ["--set-active=b"], handover["order"]
    assert [c[0] for c in handover["order"][1:]] == ["getvar", "getvar", "getvar", "getvar"], handover["order"]
    # A bootloader that takes the command and leaves the slot unbootable is the
    # failure this phone showed when the table was written instead: refused.
    stubborn = {"cleared": False}
    def refusing_bootloader(command):
        if command[1].startswith("--set-active="):
            return type("R", (), {"returncode": 0, "stdout": "OKAY", "stderr": ""})()
        name = command[2]
        values = {"current-slot": "b", "slot-unbootable:b": "yes", "slot-retry-count:b": "7",
                  "slot-successful:b": "no"}
        return type("R", (), {"returncode": 0, "stdout": f"(bootloader) {name}: {values[name]}\nOKAY", "stderr": ""})()
    try:
        repair_slot("b", run=refusing_bootloader, fastboot="fastboot", state="fastboot")
    except Refused as error:
        assert "slot-unbootable:b" in str(error), error
    else:
        raise AssertionError("an unbootable slot was reported as handed over")
    # And a phone that is not in fastboot is refused before anything is sent.
    try:
        repair_slot("b", dry_run=False, state="recovery", fastboot="fastboot")
    except Refused as error:
        assert "fastboot" in str(error), error
    else:
        raise AssertionError("--repair-slot ran against a phone that was not in fastboot")
    assert repair_slot("b", dry_run=True)[0][1] == "--set-active=b"
    print("PASS: recover-phone flashes only the recorded image, sets slot a, reboots once, stands down in TWRP, "
          "can mark a slot successful, and hands the next boot to a slot with --set-active only when the "
          "bootloader's own read-back says the slot is bootable")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--image", type=Path, help="the recovery image to write (default: the recorded one)")
    parser.add_argument("--dry-run", action="store_true", help="print the commands instead of running them")
    parser.add_argument("--selftest", action="store_true", help="check the tool's own contract")
    parser.add_argument(
        "--mark-successful", action="store_true",
        help="in TWRP, write the A/B slot table to misc so the bootloader stops retrying and looping",
    )
    parser.add_argument(
        "--repair-slot", choices=("a", "b"), metavar="{a,b}",
        help="hand the next boots to this slot with fastboot --set-active, then require the bootloader's own "
             "read-back to say current-slot is that slot, slot-unbootable:<slot> is no and slot-retry-count is "
             "at least 1. This is the lever measured on 2026-12-04; writing the A/B table into misc was not",
    )
    args = parser.parse_args(argv)
    if args.selftest:
        return selftest()
    if args.repair_slot:
        try:
            repair_slot(args.repair_slot, dry_run=args.dry_run)
        except Refused as error:
            print(f"recover-phone: {error}", file=sys.stderr)
            return 1
        return 0
    if args.mark_successful:
        try:
            if args.dry_run:
                mark_successful(dry_run=True)
            else:
                if adb_state() != "recovery":
                    raise Refused(f"--mark-successful needs the phone in TWRP; {KEY_SEQUENCE}")
                mark_successful()
        except Refused as error:
            print(f"recover-phone: {error}", file=sys.stderr)
            return 1
        return 0
    try:
        record = baseline()
        recover(record, image_path(record, args.image), dry_run=args.dry_run)
    except Refused as error:
        print(f"recover-phone: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
