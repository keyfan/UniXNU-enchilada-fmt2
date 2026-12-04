#!/usr/bin/env python3
"""Hold the flash plan to the partition table and boot header the phone has.

The first boot writes two partitions: `payload-gpu-off.img` into the start of
`system_a`, then `boot.img` into `boot_a`, because this ABL refuses
`fastboot boot` for every image measured on 2026-12-01 (including the format-1
image and three re-packed variants of this one), while the same image written
to `boot_a` reaches the UniXNU firmware menu.  Every number in the plan is a
property of the handset, not of a reference board: the size of each partition,
the geometry of the FAT32 volume `system_a` already carries, the header fields
of the stock `boot_a` image, the initrd window the firmware maps, and the
sha256 of each stock partition kept for a rollback.  Those numbers were read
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
    "boot_a": "",  # filled in below from docs/recovery-baseline.toml
    "boot_b": "81845a81da542db512de6d0c6736e4e7fd65d84486c633df9c9f4297d8b795b7",
    "dtbo_a": "34c44c67b498af5bdafcb71c9ed5854f5b186d2cceb6ebbc23b064bb38007159",
}

# The recovery image the phone falls back to, written in one place so the tool,
# the documents and the porting record cannot drift apart one edit at a time.
RECOVERY_PATH = ROOT / "docs" / "recovery-baseline.toml"


def recovery_baseline() -> dict:
    with RECOVERY_PATH.open("rb") as handle:
        return tomllib.load(handle)


RECOVERY = recovery_baseline()
STOCK["boot_a"] = RECOVERY["sha256"]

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
    # 144 MiB against an 17.7 MiB initrd window: the volume cannot ride the boot
    # image, and cmd_bootimg only knows that from this key.
    if payload.get("in_boot_image") is not False:
        problems.append(
            "board.toml [payload] does not say in_boot_image = false; the firmware maps only "
            "0x8454D000-0x856FEF79 (17.7 MiB) of initrd and the payload is 144 MiB")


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
    # The measured initrd window, and the three ramdisk sizes that bracket it.
    for needle in ("0x8454D000", "0x856FEF79", "17.7 MiB", "16 MiB", "32 MiB", "EDL"):
        need(text, needle, "docs/FLASHING.md", problems)
    need(text, "in_boot_image = false", "docs/FLASHING.md", problems)
    # The first boot writes the GPU-off volume: the image job builds two from
    # one kernel and the one carrying gpu-bringup=0 is the one that belongs to
    # the boot that has no console yet.
    payload_write = "fastboot flash system_a payload-gpu-off.img"
    payload_gpu_on = "payload-gpu-on.img"
    boot_write = "fastboot flash boot_a boot.img"
    need(text, payload_write, "docs/FLASHING.md", problems)
    need(text, payload_gpu_on, "docs/FLASHING.md", problems)
    need(text, boot_write, "docs/FLASHING.md", problems)
    first = text.split("## The first boot", 1)[-1]
    if payload_write in first and boot_write in first and first.index(boot_write) < first.index(payload_write):
        problems.append("docs/FLASHING.md writes boot_a before writing system_a; the payload has to be there first")
    if f"dd if=/sdcard/{RECOVERY['image']} of=/dev/block/by-name/boot_a" not in text:
        problems.append("docs/FLASHING.md has no rollback command that writes the saved boot_a image back")
    # The measured refusal is the reason the plan writes boot_a, so a document
    # that stopped recording it would be describing a plan nobody can run.
    for needle in ("Failed to load/authenticate boot image", "fastboot boot", "boot_a"):
        need(text, needle, "docs/FLASHING.md", problems)
    if re.search(r"Nothing is written to `boot_a`", text):
        problems.append("docs/FLASHING.md still claims the first boot writes no boot_a, which this ABL makes impossible")
    if f"fastboot flash boot_a ../device-backup/{RECOVERY['image']}" not in text:
        problems.append("docs/FLASHING.md does not show the rollback write that puts the saved boot_a back")
    # A probe must leave a way back that rewrites nothing, so the document has
    # to carry the boot_b route and the slot switch that returns from it.
    for needle in ("fastboot flash boot_b", "fastboot --set-active=b", "fastboot --set-active=a",
                   "flash-first-boot.py --probe"):
        need(text, needle, "docs/FLASHING.md", problems)
    # Android owns slot a and the handset cannot back it up (a user build refuses
    # adb root), so the runbook has to say who owns the slot and which flag is the
    # only way in.
    for needle in ("## Android owns slot a", "--replace-android", "flash-first-boot.py --android",
                   "adbd cannot run as root in production builds"):
        need(text, needle, "docs/FLASHING.md", problems)
    # The slot switch is not free: measured 2026-12-03, --set-active=a clears
    # slot a's successful flag and slot b's retry budget was zero, so the runbook
    # has to carry both numbers.
    for needle in ("slot-retry-count:b", "slot-successful:a", "clears the", "successful flag",
                   "--overwrite-slot-b-boot", "cannot be read back"):
        need(text, needle, "docs/FLASHING.md", problems)
    if "--probe" in first and "--replace-android" in first and \
            first.index("--probe") > first.index("--replace-android"):
        problems.append("docs/FLASHING.md offers --replace-android before --probe; probing slot b is the "
                        "default and giving Android up is the exception")
    # A format-2 boot.img carries the firmware, not XNU: the kernel runs from
    # Payloads/kernel.macho in the slot's payload volume.  A probe that writes
    # only the boot slot probes the previous build, which is what happened on
    # 2026-12-02, so the document has to carry both halves.  It also has to say
    # what the four seconds of 2026-12-02 actually were: slot-retry-count:b was 0,
    # so the bootloader never tried the slot.  Measured 2026-12-03 with the
    # counter reset to 7, the same probe boots and dies in the same CrashDump as
    # slot a, so the crash does not depend on the slot.
    for needle in ("fastboot flash system_b", "Payloads/kernel.macho", "four seconds",
                   "slot-retry-count:b` at **0**", "does not depend on the slot"):
        need(text, needle, "docs/FLASHING.md", problems)


def check_baseline(text, problems):
    for name, digest in STOCK.items():
        need(text, digest, "docs/device-baseline.md", problems)
        if name not in text:
            problems.append(f"docs/device-baseline.md does not name {name} beside its hash")
    for field in ("13,436,699", "18,376,167", "0x8000", "0x1000000"):
        need(text, field, "docs/device-baseline.md", problems)
    for field in ("sdm845", "current-slot", "slot-successful:a", "805306368"):
        need(text, field, "docs/device-baseline.md", problems)
    if "slot-successful:a" in text and "| `slot-successful:a` | `no` |" not in text:
        problems.append("docs/device-baseline.md does not record that slot a is marked unsuccessful")


def check_tool(problems):
    """The runbook's executable form must refuse what the prose refuses.

    docs/FLASHING.md is what a person reads; scripts/flash-first-boot.py is
    what runs.  The tool carries its own selftest against a fake fastboot, and
    this imports the file the way a caller would, so a syntax error or a guard
    that stopped refusing is a failure here rather than at the phone.
    """
    import types
    path = ROOT / "scripts" / "flash-first-boot.py"
    # Compile the source here instead of importing the file: a same-size edit
    # within the same second can leave a __pycache__ entry that the import
    # system still considers valid, and a checker that reads bytecode it did
    # not compile is a checker agreeing with itself.  This reads the text.
    module = types.ModuleType("flash_first_boot")
    module.__file__ = str(path)
    try:
        exec(compile(path.read_text(encoding="utf-8"), str(path), "exec"), module.__dict__)
    except Exception as error:  # noqa: BLE001 - any import failure is the finding
        problems.append(f"scripts/flash-first-boot.py does not compile: {error}")
        return
    for label, value, wanted in (
            ("the tool writes the payload volume's size", getattr(module, "PAYLOAD_BYTES", None), 144 * 1024 * 1024),
            ("the tool writes system_a", getattr(module, "FLASH_TARGET", None), "system_a"),
            ("the tool writes boot_a", getattr(module, "BOOT_TARGET", None), "boot_a"),
            ("the tool boots the slot the plan assumes", getattr(module, "BOOT_SLOT", None), "a"),
            ("a probe writes the other boot slot", getattr(module, "PROBE_TARGET", None), "boot_b"),
            ("a probe switches to the other slot", getattr(module, "PROBE_SLOT", None), "b"),
            ("a probe writes the payload volume of slot b",
             getattr(module, "payload_partition", lambda slot: None)('b'), "system_b"),
            ("a probe writes the payload volume of slot a",
             getattr(module, "payload_partition", lambda slot: None)('a'), "system_a"),
            ("a probe writes the boot image of slot b",
             getattr(module, "boot_partition", lambda slot: None)('b'), "boot_b"),
            ("a fast return is not read as a probe verdict",
             getattr(module, "PROBE_STAYED_SECONDS", None) is not None
             and getattr(module, "PROBE_STAYED_SECONDS") >= 15.0, True),
            ("the tool knows the boot partition's size", getattr(module, "BOOT_PARTITION_BYTES", None), 64 * 1024 * 1024),
            ("the tool holds the stock boot_a it restores", getattr(module, "STOCK_BOOT_A", None),
             STOCK["boot_a"]),
    ):
        if value != wanted:
            problems.append(f"{label}: {value!r}, not {wanted!r}")
    # A probe on slot a replaces the recovery image, so the tool has to carry the
    # one sequence that puts it back without the payload or a slot assumption.
    if not hasattr(module, "restore"):
        problems.append("scripts/flash-first-boot.py has no restore(): a probe on slot a would leave the phone "
                        "without the recovery image it replaced")
    # The guard that keeps Android is the only protection slot a has, so the tool
    # has to carry it and it has to default to refusing.
    import inspect
    if not hasattr(module, "android_floor"):
        problems.append("scripts/flash-first-boot.py has no android_floor(): the way back to Android would "
                        "rewrite a partition instead of switching to it")
    parameters = inspect.signature(module.first_boot).parameters
    if "replace_android" not in parameters:
        problems.append("scripts/flash-first-boot.py's first_boot() has no replace_android parameter: a plan "
                        "that overwrites Android cannot be refused")
    elif parameters["replace_android"].default is not False:
        problems.append("scripts/flash-first-boot.py's replace_android does not default to false: the "
                        "plan that overwrites Android would be the default")
    for name in ("settle", "watch_return", "RECOVERY_HINT"):
        if not hasattr(module, name):
            problems.append(f"scripts/flash-first-boot.py has no {name}(): a tool that refuses the moment the "
                            "phone is absent fails the one time it is needed, and a boot nobody watches has no "
                            "verdict at all")
    # fastboot reports a refusal in its text, not only in its exit status; the
    # first version of this tool trusted the status and called a refused boot a
    # success, so the pattern that reads the text is part of the plan.
    failed = getattr(module, "FAILED", None)
    if failed is None or not failed.search("Booting FAILED (remote: 'nope')"):
        problems.append("scripts/flash-first-boot.py does not read a FAILED line as a failure")
    # The selftest narrates the plans it checks; a gate prints verdicts, so its
    # runs are silenced the same way the tool's own --selftest silences them.
    import contextlib
    import io
    with contextlib.redirect_stdout(io.StringIO()):
        selftest = module.selftest()
    for problem in selftest:
        problems.append(f"scripts/flash-first-boot.py: {problem}")


def check_recovery_baseline(flash, baseline, migration, porting, problems):
    digest = RECOVERY.get("sha256", "")
    if not re.fullmatch(r"[0-9a-f]{64}", str(digest)):
        problems.append(f"docs/recovery-baseline.toml: sha256 {digest!r} is not a lowercase sha256")
    if RECOVERY.get("bytes") != 67108864:
        problems.append(f"docs/recovery-baseline.toml: bytes {RECOVERY.get('bytes')!r} is not the 64 MiB boot partition")
    image = str(RECOVERY.get("image", ""))
    if not image.endswith(".img"):
        problems.append(f"docs/recovery-baseline.toml: image {image!r} is not an image name")
    if digest and digest[:8] not in image:
        problems.append("docs/recovery-baseline.toml: the image name does not carry the hash it is held to, "
                        "so two recovery builds would share one name")
    if not re.fullmatch(r"\d{4}-\d{2}-\d{2}", str(RECOVERY.get("measured", ""))):
        problems.append("docs/recovery-baseline.toml: measured is not a date")
    if not str(RECOVERY.get("label", "")).startswith("TWRP "):
        problems.append("docs/recovery-baseline.toml: label does not name the TWRP build it describes")
    tool = read(ROOT / "scripts" / "flash-first-boot.py", "scripts/flash-first-boot.py", problems)
    if "recovery-baseline.toml" not in tool or "def recovery_baseline(" not in tool:
        problems.append("scripts/flash-first-boot.py does not read docs/recovery-baseline.toml")
    literal = re.search(r"STOCK_BOOT_A\s*=\s*['\"][0-9a-f]{64}", tool)
    if literal:
        problems.append("scripts/flash-first-boot.py carries its own copy of the recovery hash, which is the "
                        "drift docs/recovery-baseline.toml exists to remove")
    for name, text in (("docs/FLASHING.md", flash), ("docs/device-baseline.md", baseline)):
        if digest and digest not in text:
            problems.append(f"{name} does not quote the recovery sha256 {digest[:12]}")
        if image and image not in text:
            problems.append(f"{name} does not name the recovery image {image}")
    for name, text in (("MIGRATION.md", migration), ("porting.toml", porting)):
        if "docs/recovery-baseline.toml" not in text:
            problems.append(f"{name} does not name docs/recovery-baseline.toml as the place the recovery "
                            "image is written")
    # One command has to be enough to put the phone back, because every probe
    # here has ended with a hand on the power key.  The tool must read the same
    # manifest (no second copy of the hash) and its own selftest has to pass.
    recover = read(ROOT / "scripts" / "recover-phone.py", "scripts/recover-phone.py", problems)
    if "recovery-baseline.toml" not in recover or "def baseline(" not in recover:
        problems.append("scripts/recover-phone.py does not read docs/recovery-baseline.toml")
    if re.search(r"STOCK_BOOT_A\s*=\s*['\"][0-9a-f]{64}", recover):
        problems.append("scripts/recover-phone.py carries its own copy of the recovery hash")
    if "--set-active={SLOT}" not in recover:
        problems.append("scripts/recover-phone.py does not set the active slot back to a")
    # fastboot parses "--set-active a" as the command "--set-active" followed by
    # the command "a" and answers "unknown command a"; only the joined form
    # works.  Measured on the phone's fastboot on 2026-12-02.
    if re.search(r'"--set-active"\s*,\s*SLOT', recover):
        problems.append("scripts/recover-phone.py passes --set-active as two arguments, which this "
                        "phone's fastboot rejects as an unknown command")
    # TWRP never marks its slot successful, so every start counts as a failure
    # against slot-retry-count and the bootloader marks the slot unbootable once
    # the count runs out: that loop is what a phone with no Android on either
    # slot does.  Measured on the phone on 2026-12-02 (`slot-successful:a: no`,
    # `slot-retry-count:a: 7`, misc's first 8 KiB all zeros).  The tool must
    # therefore be able to write the AOSP `struct bootloader_control` itself.
    if "def control_block(" not in recover or "bootloader_control" not in recover:
        problems.append("scripts/recover-phone.py cannot write the A/B slot table, so a phone whose "
                        "slots TWRP never marked successful loops until the retry count runs out")
    if "CONTROL_MAGIC = b\"BCAB\"" not in recover:
        problems.append("scripts/recover-phone.py does not carry the BCAB magic of the slot table")
    if "--mark-successful" not in recover:
        problems.append("scripts/recover-phone.py has no way to mark a slot successful from TWRP")
    # Marking slot a successful is not enough to probe slot b: on 2026-12-04 this
    # phone read `slot-unbootable:b: yes` with `slot-retry-count:b: 0`.  A table
    # written into `misc` for slot a did not change what `getvar` reported
    # (`slot-retry-count:a: 3` went in, `7` came out), so the tool must use the
    # lever that was measured to work -- `--set-active` -- and must require the
    # bootloader's own read-back before calling the slot handed over.
    if "--repair-slot" not in recover or "def repair_slot(" not in recover:
        problems.append("scripts/recover-phone.py cannot hand a probe to slot b: --repair-slot is the "
                        "measured lever on this bootloader and it has to read the result back")
    if 'f"--set-active={slot}"' not in recover:
        problems.append("scripts/recover-phone.py's --repair-slot does not use fastboot --set-active, which "
                        "is the only slot lever this phone's bootloader was measured to honour")
    if "slot-unbootable" not in recover or "slot-retry-count" not in recover:
        problems.append("scripts/recover-phone.py's --repair-slot does not read slot-unbootable and "
                        "slot-retry-count back, so an ignored write would look like a success")
    if (ROOT / "scripts" / "recover-phone.py").is_file():
        import contextlib
        import importlib.util
        import io
        spec = importlib.util.spec_from_file_location("recover_phone", ROOT / "scripts" / "recover-phone.py")
        module = importlib.util.module_from_spec(spec)
        with contextlib.redirect_stdout(io.StringIO()):
            spec.loader.exec_module(module)
            code = module.selftest()
        if code != 0:
            problems.append("scripts/recover-phone.py: selftest failed")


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
    check_tool(problems)
    migration = read(ROOT / "MIGRATION.md", "MIGRATION.md", problems)
    porting = read(ROOT / "porting.toml", "porting.toml", problems)
    check_recovery_baseline(flash, baseline, migration, porting, problems)
    for problem in problems:
        print(f"FAIL: {problem}")
    if problems:
        return 1
    print("ok: the flash plan holds the phone's own numbers: boot_a is 131,072 sectors of 512 bytes, "
          "system_a carries the 144 MiB FAT32 volume (294,912 sectors, label field ENCHILADAES) the payload "
          "step writes, the stock boot header is ANDROID! / 4096-byte pages / header version 1 with kernel at "
          "0x8000 and ramdisk at 0x1000000, [bootimg] matches it field for field, the payload is kept out of "
          "the boot image because the firmware maps only 0x8454D000-0x856FEF79 (17.7 MiB) of initrd, the "
          "first boot writes system_a and then boot_a (this ABL refuses fastboot boot with 'Failed to "
          "load/authenticate boot image: Load Error' for every image measured on 2026-12-01), every partition "
          "this plan does write has its recovery copy saved and hashed, docs/recovery-baseline.toml is the one "
          "place that image, its size and its hash are written (the owner's TWRP 3.7.0_11-0 build, sha256 "
          "7e37e6df, 64 MiB), scripts/recover-phone.py is the one command that puts the phone back on it "
          "from fastboot (or stands down in TWRP, or prints the key sequence when the phone is off the bus), "
          "and it sets the active slot with the one argument this fastboot accepts (--set-active=a; the "
          "two-argument form answers 'unknown command a' and changes nothing), "
          "and scripts/flash-first-boot.py refuses "
          "what the prose refuses: a b-slot phone, a transfer limit below the payload, a boot image that is v0, "
          "carries a ramdisk or carries no kernel, a rollback image that is missing, the wrong size or not the "
          "image the manifest names, and a FAILED line even when fastboot exits 0; it waits for a phone that is being "
          "power-cycled by hand and reports where the phone went after the reboot; a probe writes system_b "
          "and boot_b because a format-2 boot image only carries the firmware and the kernel runs from the "
          "slot's payload volume, a probe on slot b boots when slot-retry-count:b is not zero (measured 2026-12-03: the same image reaches the same CrashDump on either slot, so the crash does not depend on the slot), --restore "
          "writes the recovery image back but needs --replace-android because boot_a holds Android now, "
          "and a return in under fifteen seconds is reported as too quick to "
          "be a probe verdict; slot-successful:a is a warning because this phone measured it at no; --repair-slot b "
          "hands the next boot to slot b with fastboot --set-active=b and refuses to report success unless the "
          "bootloader reads back current-slot b, slot-unbootable:b no and at least one try left, because on "
          "2026-12-04 a table written into misc for slot a (3 tries left) still read 7 afterwards while "
          "--set-active=b cleared slot-unbootable:b and restored slot-retry-count:b: 7 across a reboot")
    return 0


if __name__ == "__main__":
    sys.exit(main())
