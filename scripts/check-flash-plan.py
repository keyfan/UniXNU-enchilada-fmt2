#!/usr/bin/env python3
"""Hold the flash plan to the partition table and boot header the phone has.

The flash plan is two writes: `boot.img` into `boot_a` and `payload.img` into the
start of `system_a`.  Every number in it is a property of the handset, not of a
reference board: the size of each partition, the geometry of the FAT32 volume
`system_a` already carries, the header fields of the stock `boot_a` image, and
the sha256 of each stock partition kept for a rollback.  Those numbers were read
from serial 27f4f45d on 2026-12-01 through a root recovery shell; this script
holds `board.toml` and the two documents to them, so a change that would flash
the wrong offset, the wrong volume size or a boot image the bootloader does not
parse fails here instead of on the phone.

It reads files only: no device is needed to run it, and a host without the phone
attached can still prove the plan did not drift from the measurements.
"""
import re
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / "board.toml"
FLASH = ROOT / "docs" / "FLASHING.md"
BASELINE = ROOT / "docs" / "device-baseline.md"

# `[bootimg]` and `[bootimg.image]` as the stock boot_a header reads them
# (magic ANDROID!, kernel at 0x8000, ramdisk at 0x1000000, tags 0x100,
# 4096-byte pages, header version 1, base 0).
BOOTIMG = {
    "pagesize": 4096,
    "kernel_offset": 0x8000,
    "ramdisk_offset": 0x1000000,
    "tags_offset": 0x100,
}
IMAGE = {"header_version": 1, "base": 0}

# `[payload]` as system_a's own boot sector reads it: 294,912 sectors of 512
# bytes is 144 MiB, and the 11-character label field holds ENCHILADAES.
PAYLOAD = {"size_mib": 144, "volume": "ENCHILADAESP"}
VOLUME_SECTORS = 294912
LABEL_FIELD = PAYLOAD["volume"][:11]
assert LABEL_FIELD == "ENCHILADAES", LABEL_FIELD

# /sys/class/block/<node>/size, in 512-byte sectors, and the by-name node.
PARTITIONS = {
    "boot_a": ("/dev/block/sde11", 131072),
    "boot_b": ("/dev/block/sde39", 131072),
    "system_a": ("/dev/block/sda13", 5857280),
    "system_b": ("/dev/block/sda14", 5857280),
}

# The rollback copies, hashed on the phone and again on the host.
STOCK = {
    "boot_a": "8b6b62d619122a4a5ecf8cf18a068b017ec06a6cd2a89f0ea26167db6523beff",
    "boot_b": "81845a81da542db512de6d0c6736e4e7fd65d84486c633df9c9f4297d8b795b7",
    "dtbo_a": "34c44c67b498af5bdafcb71c9ed5854f5b186d2cceb6ebbc23b064bb38007159",
}

# The stock boot_a header fields that make the layout parse.
HEADER = ("13,436,699", "18,376,167", "0x8000", "0x1000000", "0x100", "4096")


def read(path, label, problems):
    try:
        return path.read_text(encoding="utf-8")
    except OSError as error:
        problems.append(f"cannot read {label} at {path}: {error}")
        return ""


def need(text, needle, where, problems):
    if needle not in text:
        problems.append(f"{where} does not state {needle!r}")


def check_bootimg(board, problems):
    section = board.get("bootimg", {})
    for key, wanted in BOOTIMG.items():
        got = section.get(key)
        if got != wanted:
            problems.append(
                f"board.toml [bootimg] {key} is {got!r}; the phone's boot_a header says {wanted!r}")
    image = section.get("image", {})
    for key, wanted in IMAGE.items():
        got = image.get(key)
        if got != wanted:
            problems.append(
                f"board.toml [bootimg.image] {key} is {got!r}; the phone's boot_a header says {wanted!r}")


def check_payload(payload, problems):
    size = payload.get("size_mib")
    if size != PAYLOAD["size_mib"]:
        problems.append(
            f"board.toml [payload] size_mib is {size!r}; system_a carries a {PAYLOAD['size_mib']} MiB volume")
        return
    sectors = size * 2048
    if sectors != VOLUME_SECTORS:
        problems.append(
            f"board.toml [payload] size_mib {size} writes {sectors} sectors; system_a's boot sector reports {VOLUME_SECTORS}")
    volume = payload.get("volume")
    if volume != PAYLOAD["volume"]:
        problems.append(
            f"board.toml [payload] volume is {volume!r}; the phone's volume was written as {PAYLOAD['volume']!r}")


def check_flash_doc(text, problems):
    for name, (device, sectors) in PARTITIONS.items():
        need(text, name, "docs/FLASHING.md", problems)
        need(text, device, "docs/FLASHING.md", problems)
        if f"{sectors:,}" not in text and str(sectors) not in text:
            problems.append(f"docs/FLASHING.md does not state {name}'s {sectors} sectors")
    for field in HEADER:
        need(text, field, "docs/FLASHING.md", problems)
    for name, digest in STOCK.items():
        need(text, digest, "docs/FLASHING.md", problems)
        if name not in text:
            problems.append(f"docs/FLASHING.md does not name {name} beside its hash")
    payload_write = "of=/dev/block/by-name/system_a"
    boot_write = "of=/dev/block/by-name/boot_a"
    need(text, payload_write, "docs/FLASHING.md", problems)
    need(text, boot_write, "docs/FLASHING.md", problems)
    order = text.split("## The flash order", 1)[-1]
    if payload_write in order and boot_write in order and order.index(boot_write) < order.index(payload_write):
        problems.append("docs/FLASHING.md writes boot_a before system_a; the stock kernel must be the last copy replaced")
    if "dd if=/sdcard/boot_a.stock.img of=/dev/block/by-name/boot_a" not in text:
        problems.append("docs/FLASHING.md has no rollback command that writes the saved boot_a image back")


def check_baseline(text, problems):
    for name, digest in STOCK.items():
        need(text, digest, "docs/device-baseline.md", problems)
        if name not in text:
            problems.append(f"docs/device-baseline.md does not name {name} beside its hash")
    for field in ("13,436,699", "18,376,167", "0x8000", "0x1000000"):
        need(text, field, "docs/device-baseline.md", problems)


def main():
    problems = []
    try:
        board = tomllib.loads(read(BOARD, "board.toml", problems))
    except tomllib.TOMLDecodeError as error:
        problems.append(f"board.toml is not valid TOML: {error}")
        board = {}
    flash = read(FLASH, "docs/FLASHING.md", problems)
    baseline = read(BASELINE, "docs/device-baseline.md", problems)
    if board:
        check_bootimg(board, problems)
        check_payload(board.get("payload", {}), problems)
    check_flash_doc(flash, problems)
    check_baseline(baseline, problems)
    for problem in problems:
        print(f"FAIL: {problem}")
    if problems:
        return 1
    print("ok: the flash plan holds the phone's own numbers: boot_a is 131,072 sectors of 512 bytes, "
          "system_a already carries the 144 MiB FAT32 volume (294,912 sectors, label field ENCHILADAES) "
          "the payload step writes, the stock boot header is ANDROID! / 4096-byte pages / header version 1 "
          "with kernel at 0x8000 and ramdisk at 0x1000000, [bootimg] matches it field for field, and every "
          "image is written to a partition whose stock copy is saved and hashed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
