# Flashing this port (format 2)

Every number in this file was read from the handset, not copied from a
reference board: OnePlus 6 (A6000, serial `27f4f45d`), bootloader unlocked
(`ro.boot.verifiedbootstate=orange`), current slot `_a`, measured 2026-12-01
from the recovery shell (`uid=0(root)`).

## Partitions this port writes

| name | block device | size | contents |
| --- | --- | --- | --- |
| `boot_a` | `/dev/block/sde11` | 64 MiB (131,072 x 512 B) | `boot.img`. This is the only way to start the port: the ABL refuses `fastboot boot` for every image (measured, below) |
| `boot_b` | `/dev/block/sde39` | 64 MiB (131,072 x 512 B) | untouched; it holds the same TWRP image `boot_a` was restored with |
| `system_a` | `/dev/block/sda13` | 2.79 GiB (5,857,280 x 512 B) | `payload-gpu-off.img` (first boot) or `payload-gpu-on.img` (after the console) at offset 0: the 144 MiB `ENCHILADAESP` FAT32 volume |
| `system_b` | `/dev/block/sda14` | 2.79 GiB (5,857,280 x 512 B) | untouched; it was the never-booted slot as of 2026-10-28 (`slot-successful:b:no`, `slot-retry-count:b:0`), and `system_a` is the one that already carries this volume |

## Why the boot image carries no ramdisk

`board.toml` `[payload] in_boot_image = false`, and the number behind it is the
initrd window the firmware maps, not the boot image size:

- the firmware's own DEBUG line is `ENCHILADAMEM: initrd 0x8454D000-0x856FEF79
mapped as reserved Success` -- 0x11b1f79 = **17.7 MiB**;
- the live FDT's `/chosen` reports the window Android's bootloader passes
  (`0x841c9000`-`0x856fe8cb` = 21.21 MiB, larger than boot_a's `ramdisk_size`
  18,376,167 because it is a reserved window, not the image it carries), which
  is a different reservation and not the one `fastboot boot` gets;
- measured on this handset: a 16 MiB zero-filled ramdisk reached the firmware
  menu; a 32 MiB one took the SoC into EDL; the 144 MiB payload volume returned
  to fastboot after `Booting OKAY`.

The ABL itself accepted a 203 MiB boot image, so the limit is not transfer size.
The payload is 144 MiB, eight times the mapped window, so it is flashed to a
partition and the boot image carries an empty ramdisk (`unixnu bootimg --ramdisk
none`, which is also what `in_boot_image = false` makes the release do).


`system_a` already holds the volume this port builds. Its boot sector reports
`total sectors = 294,912`, which is `144 MiB / 512`, and its root directory
carries the label field `ENCHILADAES` (what the 11-character field makes of
`ENCHILADAESP`) and one `EFI` directory. That is the same volume `unixnu build
payload` writes (`payload.py`: `sectors = size_mib * 2048`, then `mformat -C -F
-T <sectors> -v <label>`), so the flash target and the build target are the same
shape by measurement, not by assumption.

## The stock boot header

Read from the first 4096 bytes of `/dev/block/by-name/boot_a`:

| field | value |
| --- | --- |
| magic | `ANDROID!` |
| kernel_size | 13,436,699 |
| kernel_addr | `0x8000` |
| ramdisk_size | 18,376,167 |
| ramdisk_addr | `0x1000000` |
| tags_addr | `0x100` |
| page_size | 4096 |
| header_version | 1 |

These are exactly the values in `board.toml` `[bootimg]` (`pagesize = 4096`,
`kernel_offset = 0x8000`, `ramdisk_offset = 0x1000000`, `tags_offset = 0x100`)
and `[bootimg.image]` (`header_version = 1`, `base = 0x0`). The bootloader that
must load this port's image is the one that loaded that image.

## The ABL refuses `fastboot boot`

Measured on 2026-12-01, from the bootloader of this phone:

```
Sending 'boot.img' (1012 KB)                     OKAY [  0.031s]
Booting                                          FAILED (remote: 'Failed to load/authenticate boot image: Load Error')
```

The same line came back for every image tried: this port's `boot.img`
(header v1, no ramdisk), the format-1 `boot-noramdisk.img` (header v0), a
variant with a 1 MiB ramdisk, a hand-edited header v0, and a header-v0 image
with the trailing FDT stripped. The refusal therefore belongs to the
bootloader, not to the image bytes: `unlocked: yes` and `secure: yes` are both
true, and this ABL will not `boot` an image it cannot authenticate. What it
does accept is the same image written to `boot_a`:

```
fastboot flash boot_a boot.img
fastboot reboot
```

That boot reached the UniXNU firmware menu (title `enchilada first boot: XNU to
console`, `timeout = 3` seconds) and then entered
`QUALCOMM CrashDump Mode` when the countdown handed over to the payload. So the
firmware stage runs from `boot_a`, and `boot_a` is a write the rollback plan
must cover.

The same steps are a program, so the guards are checked rather than
remembered:

```
python scripts/flash-first-boot.py --payload payload-gpu-off.img --boot boot.img \
    --rollback ../device-backup/boot_a.stock.img --dry-run
python scripts/flash-first-boot.py --payload payload-gpu-off.img --boot boot.img \
    --rollback ../device-backup/boot_a.stock.img
```

It refuses before writing anything unless there is exactly one fastboot
device, `current-slot` is `a`, `max-download-size` can hold 144 MiB in one
transfer, the payload is exactly the volume size, the boot image is `ANDROID!`
with 4096-byte pages, header version 1 and no ramdisk, and `--rollback` is the
stock `boot_a` measured off this handset (64 MiB, sha256 `8b6b62d6...`) -- a
plan that writes `boot_a` without the file that undoes the write is refused.
`--selftest` exercises every refusal against a fake fastboot;
`scripts/check-flash-plan.py` runs that selftest on every check pass.

Two of the guards exist because of what this phone did. `--settle SECONDS`
waits for a device instead of refusing at once: the runbook expects the phone
to be power-cycled by hand, and a tool that refuses the moment it looks finds
nothing every time. If nothing appears it refuses with the key combination
(hold Power + Volume Down for about ten seconds; if that does nothing, hold
Power alone for fifteen seconds, then Power + Volume Down again).
`--watch SECONDS` watches where the phone goes after the reboot, which is the
only verdict a host reaches without a cable: on 2026-12-01 `fastboot reboot
recovery` answered `Rebooting into recovery OKAY` and the phone then stopped
enumerating entirely until it was power-cycled by hand, so "the command
returned" says nothing. A phone that comes back to fastboot did not reach a
console; a phone that stays off the bus for the whole window is the shape of a
boot that did.

fastboot can print `FAILED` and still exit 0 -- the refusal above was reported
that way once, and the tool's first version called it a success. The tool now
treats a `FAILED` line as the verdict and the exit code as corroboration.

Read on the phone on 2026-12-01, in the bootloader: `product: sdm845`,
`current-slot: a`, `slot-successful:a: no`, `slot-successful:b: no`,
`max-download-size: 805306368` (768 MiB, enough for the 144 MiB payload in
one transfer). Slot a stopped being marked successful when the format-1
builds wrote `system_a`; the first boot does not read `boot_a`, so the tool
warns about the flag instead of refusing, and refuses a `current-slot` that
is not `a`.

## Rollback baseline

Both stock boot images were pulled off the phone and hashed on it and on this
host; the two hashes agree:

| partition | file (outside the repository) | sha256 |
| --- | --- | --- |
| `boot_a` | `oneplus6-ios/work/device-backup/boot_a.stock.img` | `8b6b62d619122a4a5ecf8cf18a068b017ec06a6cd2a89f0ea26167db6523beff` |
| `boot_b` | `oneplus6-ios/work/device-backup/boot_b.stock.img` | `81845a81da542db512de6d0c6736e4e7fd65d84486c633df9c9f4297d8b795b7` |
| `dtbo_a` (hashed, not written) | `oneplus6-ios/work/device-backup/dtbo_a.stock.img` | `34c44c67b498af5bdafcb71c9ed5854f5b186d2cceb6ebbc23b064bb38007159` |

Both saved boot files are 67,108,864 bytes, the whole partition: the trailing
bytes are zeros, not a cut image. `dtbo_a.stock.img` is 8,388,608 bytes, also
the whole partition. The device tree this port reads (`enchilada-live.dtb`,
556,638 bytes) is the entry the bootloader selected out of that table, not the
table itself.

Restore a slot from the host:

```sh
adb push oneplus6-ios/work/device-backup/boot_a.stock.img /sdcard/boot_a.stock.img
adb shell 'sha256sum /sdcard/boot_a.stock.img'      # must print 8b6b62d6...
adb shell 'dd if=/sdcard/boot_a.stock.img of=/dev/block/by-name/boot_a bs=1048576'
adb shell 'sha256sum /dev/block/by-name/boot_a'     # 8b6b62d6...
```

## A probe run must leave a way back to TWRP

A probe that replaces `boot_a` and then reboots leaves the phone with no
recovery on either slot until someone catches the key chord. The rule this
repository follows is narrower: **keep `boot_a` booting TWRP, and put the probe
image in `boot_b`.**

```sh
fastboot flash boot_b <probe boot image>
fastboot --set-active=b
fastboot reboot
```

`scripts/flash-first-boot.py --probe` carries exactly those three commands
after the payload write, and refuses to name `boot_a` at all. It still demands
`--rollback ../device-backup/boot_a.stock.img`, because that file is the proof
of what `boot_a` keeps: a probe that starts on a phone whose recovery is
already gone is a probe with no way back.

The probe image in `boot_b` never touches the recovery in `boot_a`, so a probe
that loops or crashes cannot cost the phone its way back. What the way back is,
measured on 2026-12-01, is **the key chord and not a fastboot command**:

1. Hold volume-down and power until fastboot appears.
2. `fastboot --set-active=a` is accepted (`OKAY`), and `current-slot` reads
   `a` afterwards -- but `fastboot reboot` from that state looped for ninety
   seconds without reaching TWRP.
3. `adb reboot bootloader` and `adb reboot recovery` loop the same way: the
   command reaches the phone, the phone resets, and it comes back without
   either fastboot or recovery on USB.
4. Entering TWRP with the key chord works, and so does **TWRP's own Reboot
   menu** -- Reboot to Bootloader and Reboot to Recovery both land where they
   say.

The pattern in 2 and 3 against 4 is the bootloader's path, not its target: an
`adb`/`fastboot` reboot asks the bootloader to pick a slot through the ordinary
chain, while TWRP's menu writes a boot-control command first, so the
bootloader takes the explicit target instead of consulting the chain. That is
also why the `misc` dump below is all zeros after the fact: the bootloader
consumes and clears the command it was given.

So the runbook does not promise that a fastboot switch restores the phone. It
promises that `boot_a` still holds the recovery image, and that a power cycle
plus the chord reaches it.

Three pieces of slot state are worth reading before a probe run, because they
explain failures that look like firmware bugs:

| variable | measured after the stage-4 probe loop |
| --- | --- |
| `current-slot` | `a` after `--set-active=a` |
| `slot-successful:a` | `no` (`b` is `no` as well; neither slot ever marked itself good) |
| `slot-retry-count:a` / `:b` | `7` / `0` |
| `slot-unbootable:b` | `yes` -- the bootloader gave up on the slot after the probe looped |

`slot-unbootable:b: yes` matters for the next run: a probe image written to
`boot_b` while the slot is marked unbootable is not booted. `fastboot
--set-active=b` clears that mark along with the retry counter, so the next
probe starts with the switch, not with the flash.

The 4 KiB `misc` partition was dumped from TWRP after the loop and is all
zeros, so this is not a stale boot-control block telling the bootloader to
re-enter recovery: the loop is the slot chain itself. That is consistent with
the slot table -- a bootloader that never saw a `slot-successful` mark has no
reason to honour an ordinary reboot, while the key chord reaches recovery
through the forced-entry path that does not consult it.

The saved stock images stay on `/sdcard` as the last line of defence, and they
can be written from TWRP's own shell with no fastboot at all:

```sh
adb shell 'dd if=/sdcard/boot_a.stock.img of=/dev/block/by-name/boot_a bs=1048576'
```

## The first boot

The first boot writes `boot_a`, because `fastboot boot` is refused here (see
above), so the saved stock image is part of the plan rather than advice.

1. `adb reboot bootloader`, then `fastboot getvar current-slot` (expect `a`) and
   `fastboot getvar slot-successful:a` / `:b`. If `a` is not the successful slot,
   stop: the payload step below assumes `system_a` is the slot this phone does
   not boot.
2. `fastboot flash system_a payload-gpu-off.img` -- the volume write. The image
   job builds two volumes from the same kernel: `payload-gpu-off.img` carries
   `gpu-bringup=0` and is the one that belongs to the first boot, because a
   collapsed GX rail or a wrong SMMU bank takes the phone off the bus without a
   console line; `payload-gpu-on.img` is the second boot, after the console has
   proved the kernel gets that far.
3. `fastboot flash boot_a boot.img` -- the firmware volume is in the kernel
   field and the ramdisk is empty by policy (see above).
4. `fastboot reboot`. The boot reaches the UniXNU menu and hands over after its
   three-second countdown. Capture the console from the serial output and the
   log ring.
5. If it does not reach a console, put the stock image back:
   `fastboot flash boot_a ../device-backup/boot_a.stock.img` (sha256
   `8b6b62d6...`), then `fastboot reboot`. TWRP comes back and `adb` works.
6. For the GPU attempt, flash `payload-gpu-on.img` to `system_a` and reboot
   again -- the same boot image, a different payload.


## What this file does not claim

The `boot.img` built by the image job was flashed to `boot_a` and reached the
firmware menu; it has not reached a console. The CrashDump after the countdown
is where the hand-off dies, and nothing here explains it yet. The serial
console the payload expects is `serial=3` on the SoC's debug UART; no USB
serial adapter was connected during the attempt, so the payload had no line to
print to and the next attempt needs one.

This file fixes the targets, the rollback and the parameters the checker holds
that build to.
