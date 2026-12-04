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

`--repair-slot` is the other half of the same job, and it exists because of what
this handset measured on 2026-12-04: `slot-unbootable:b: yes` with
`slot-retry-count:b: 0`.  A slot the table calls unbootable is never tried even
after `--set-active=b` is accepted, so probing slot b means writing the table:
slot b priority 15, seven tries, not yet successful; slot a priority 14 and
successful.  `--repair-slot a` writes the table Android keeps after a good boot.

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

# The A/B metadata block Android keeps in the second half of `misc`.  TWRP
# never writes it, so a phone whose only OS is TWRP walks into the bootloader's
# retry limit: every start counts as a failure, and when the count reaches zero
# the slot is marked unbootable and the phone reboots instead of starting.
# Marking the slot successful here is what stops that loop.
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
# `partition-size:misc` on this phone, read with `fastboot getvar` on 2026-12-04.
# fastboot writes a partition from a whole file, so the image has to be this big.
MISC_BYTES = 0x100000
# A trial slot gets the bootloader's full retry budget: one try is spent per
# start, and when they run out the slot is marked unbootable and the other slot
# takes over by itself.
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

    `successful_boot` is left at 0 on purpose: the bootloader spends one try per
    start and, once the count runs out, marks the slot unbootable and falls back
    to the other slot by itself, so a probe that dies before an OS can confirm
    itself does not need a hand on the power key to get back to Android.

    Measured on this phone on 2026-12-04: `slot-unbootable:b: yes` with
    `slot-retry-count:b: 0`.  `--set-active=b` is accepted and b still does not
    start, because the table calls it unbootable; writing the table is the only
    lever that exists.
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
    """The table `--repair-slot` writes: a trial for b, Android's own for a."""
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


def write_slot_table(block: bytes, slot: str = SLOT, run=None, dry_run: bool = False,
                     state: str | None = None) -> bytes:
    """Write the A/B table into `misc` from wherever the phone answers; returns it."""
    if len(block) != CONTROL_SIZE:
        raise Refused(f"the control block is {len(block)} bytes, not the {CONTROL_SIZE} a v2 table takes")
    if dry_run:
        print(f"would write the slot table ({CONTROL_SIZE} bytes at offset {CONTROL_OFFSET} of misc, "
              f"or a {MISC_BYTES}-byte misc image over fastboot): {describe_table(block)}")
        return block
    current = state or ("recovery" if adb_state() == "recovery" else fastboot_state())
    if current == "recovery":
        adb_write_misc(block, run)
        print(f"wrote the slot table in misc from TWRP ({CONTROL_SIZE} bytes at offset {CONTROL_OFFSET}, "
              f"read back and CRC-checked): {describe_table(block)}")
    elif current == "fastboot":
        fastboot_write_misc(block, slot, run)
        print(f"wrote the slot table in misc from fastboot and read slot {slot} back: {describe_table(block)}")
    else:
        raise Refused(f"the phone is not on USB; {KEY_SEQUENCE}")
    return block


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
    # The probe table: slot b gets priority 15 and the full retry budget but is
    # not called successful, so a probe that never confirms itself is marked
    # unbootable after seven starts and the phone falls back to slot a alone.
    # This is the shape the bootloader needs after 2026-12-04 read
    # slot-unbootable:b yes / slot-retry-count:b 0: --set-active=b is accepted
    # and still does not start b, because only the table can say "bootable".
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
    assert len(write_slot_table(probe, dry_run=True)) == CONTROL_SIZE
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
    print("PASS: recover-phone flashes only the recorded image, sets slot a, reboots once, stands down in TWRP, "
          "can mark a slot successful, and can hand the next boot to slot b by writing the A/B table")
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
        help="write the A/B slot table so the bootloader tries this slot next: slot b gets priority 15, seven "
             "tries and is not called successful until an OS in it does; slot a gets the table Android keeps. "
             "Works from fastboot or TWRP",
    )
    args = parser.parse_args(argv)
    if args.selftest:
        return selftest()
    if args.repair_slot:
        try:
            write_slot_table(slot_table(args.repair_slot), args.repair_slot, dry_run=args.dry_run)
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
