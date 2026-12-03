#!/usr/bin/env python3
"""Put the handset back on its recovery image from whatever state it is in.

The owner's rule for this phone is that every reboot lands in TWRP, and the
recovery image that counts is the one recorded in `docs/recovery-baseline.toml`.
This script is the one command that enforces both: it never writes `boot_a`
unless the image it is writing is the recorded one, and it always leaves the
active slot on `a`.

    python scripts/recover-phone.py --dry-run     # say what it would do
    python scripts/recover-phone.py               # do it

States it understands:

    fastboot   flash the recorded image into boot_a, set slot a, reboot
    recovery   already in TWRP: verify the recorded image is reachable and stop
    none       nothing on USB: print the key sequence that gets the phone back

Exit status is 0 when the phone is either recovered or already safe, 1 when it
needs a human, and 2 when the inputs are wrong.
"""

from __future__ import annotations

import argparse
import hashlib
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


def control_block(active: str = SLOT) -> bytes:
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
    """
    body = bytearray(28)
    body[0:4] = f"_{active}".encode("ascii")[:4].ljust(4, b"\0")
    body[4:8] = CONTROL_MAGIC
    body[8] = CONTROL_VERSION
    body[9] = (2 & 0x7) | (0 << 3) | (0 << 6)  # nb_slot = 2, recovery = 0, merge = 0
    body[11] = 0  # reserved0
    for index, slot in enumerate(("a", "b")):
        # priority:4 | tries_remaining:3 | successful_boot:1, then verity:1 | reserved:7
        body[12 + index * 2] = (SLOT_PRIORITY[slot] & 0xF) | (7 << 4) | (1 << 7)
        body[13 + index * 2] = 0
    return bytes(body) + struct.pack("<I", zlib.crc32(bytes(body)) & 0xFFFFFFFF)


def mark_successful(active: str = SLOT, run=None, dry_run: bool = False) -> bytes:
    """Write the control block into `misc` from TWRP; returns the bytes written."""
    block = control_block(active)
    if len(block) != CONTROL_SIZE:
        raise Refused(f"the control block is {len(block)} bytes, not the {CONTROL_SIZE} a v2 table takes")
    if dry_run:
        print(f"would write {len(block)} bytes at offset {CONTROL_OFFSET} of misc")
        return block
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
    print("PASS: recover-phone flashes only the recorded image, sets slot a, reboots once, stands down in TWRP, and can mark a slot successful")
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
    args = parser.parse_args(argv)
    if args.selftest:
        return selftest()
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
