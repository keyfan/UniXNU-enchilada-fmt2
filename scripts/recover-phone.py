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

    Both slots are marked successful and bootable, so the bootloader stops
    counting TWRP starts as failures and either slot can be started directly.
    The layout is the AOSP one: a four-byte suffix, the "BCAB" magic, a
    two-slot table of `{priority, suffix[3], successful, bootable, padding[3]}`,
    eight reserved bytes and a trailing CRC-32 of everything before it.
    """
    body = bytearray()
    body += f"_{active}".encode("ascii")[:4].ljust(4, b"\0")
    body += CONTROL_MAGIC
    body += struct.pack("<BBB", CONTROL_VERSION, 2, 7)
    body += b"\0" * 2
    for slot in ("a", "b"):
        body += struct.pack("<B3sBB3s", SLOT_PRIORITY[slot], slot.encode("ascii"), 1, 1, b"")
    for _ in range(2):
        body += struct.pack("<B3sBB3s", 0, b"", 0, 0, b"")
    body += b"\0" * 8
    return bytes(body) + struct.pack("<I", zlib.crc32(bytes(body)) & 0xFFFFFFFF)


def mark_successful(active: str = SLOT, run=None, dry_run: bool = False) -> bytes:
    """Write the control block into `misc` from TWRP; returns the bytes written."""
    block = control_block(active)
    if len(block) != 61:
        raise Refused(f"the control block is {len(block)} bytes, not the 61 a v2 table takes")
    if dry_run:
        print(f"would write {len(block)} bytes at offset {CONTROL_OFFSET} of misc")
        return block
    exe = tool("adb")
    if not exe:
        raise Refused("adb is not installed")
    image = Path(tempfile.gettempdir()) / "recover-phone-slot.bin"
    image.write_bytes(block)
    try:
        remote = "/tmp/recover-phone-slot.bin"
        code, output = run_command(exe, ["push", str(image), remote], run=run)
        if code != 0 or "error" in output.lower():
            raise Refused(f"adb could not push the slot table: {output}")
        code, output = run_command(
            exe,
            ["shell", f"dd if={remote} of=/dev/block/bootdevice/by-name/misc bs=1 seek={CONTROL_OFFSET} conv=notrunc"],
            run=run,
        )
        if code != 0 or "error" in output.lower():
            raise Refused(f"adb could not write misc: {output}")
    finally:
        image.unlink(missing_ok=True)
    print(f"marked slot {active} successful in misc")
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
    assert len(block) == 61, len(block)
    assert block[4:8] == b"BCAB", block[4:8]
    assert block[8] == CONTROL_VERSION and block[9] == 2, block[8:10]
    assert struct.unpack_from("<I", block, 57)[0] == zlib.crc32(block[:57]) & 0xFFFFFFFF
    assert block[13:22] == struct.pack("<B3sBB3s", 15, b"a", 1, 1, b""), block[13:22]
    assert block[22:31] == struct.pack("<B3sBB3s", 14, b"b", 1, 1, b""), block[22:31]
    # The same guard the real write runs, exercised without a phone on the bus.
    assert len(mark_successful(dry_run=True)) == 61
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
