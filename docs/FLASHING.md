# Flashing this port (format 2)

Every number in this file was read from the handset, not copied from a
reference board: OnePlus 6 (A6000, serial `27f4f45d`), bootloader unlocked
(`ro.boot.verifiedbootstate=orange`), current slot `_a`, measured 2026-12-01
from the recovery shell (`uid=0(root)`).

## Partitions this port writes

| name | block device | size | contents |
| --- | --- | --- | --- |
| `boot_a` | `/dev/block/sde11` | 64 MiB (131,072 x 512 B) | `boot.img`. This is the only way to start the port: the ABL refuses `fastboot boot` for every image (measured, below) |
| `boot_b` | `/dev/block/sde39` | 64 MiB (131,072 x 512 B) | write it only to probe, and write TWRP back afterwards; as of 2026-12-02 it holds the last probe build because slot b was the probe slot |
| `system_a` | `/dev/block/sda13` | 2.79 GiB (5,857,280 x 512 B) | **Android's system partition.** Untouched unless `--replace-android` is given; a replacing run writes `payload-gpu-off.img` (first boot) or `payload-gpu-on.img` (after the console) at offset 0, the 144 MiB `ENCHILADAESP` FAT32 volume, over it |
| `system_b` | `/dev/block/sda14` | 2.79 GiB (5,857,280 x 512 B) | the probe slot's payload volume, and the default target: a probe writes `payload-gpu-off.img` here instead of over Android |

## Android owns slot a

Measured 2026-12-03, after a factory reset: the phone boots Android 10
(`QKQ1.190716.003/2101210427:user/release-keys`) from slot `_a` with
`ro.boot.verifiedbootstate=orange`. The build is `user`, so `adb root` answers
`adbd cannot run as root in production builds` and a `dd` of
`/dev/block/by-name/boot_a` from an `adb shell` is refused. There is no way to
save the stock boot image from Android, and the only ways to write a partition
are fastboot and a recovery that boots.

So slot `a` holds an install this repository cannot back up, and the rule is
that nothing here writes it:

- `system_a` and `boot_a` belong to Android. `scripts/flash-first-boot.py`
  refuses a plan that would write them, and says why: `this plan writes system_a
  and boot_a, which hold the stock Android install; probe slot b instead, or
  pass --replace-android to give the install up`.
- A probe writes `system_b` and `boot_b`, switches to slot `b` and reboots. Slot
  `b` is not proven to start this port on this handset, so the way back is part
  of the run, not an afterthought.
- The way back writes nothing: `python scripts/flash-first-boot.py --android`
  sends `fastboot --set-active=a` and `fastboot reboot`, and the next boot lands
  in Android because Android was never moved.
- Giving Android up is one explicit flag, `--replace-android`, and it is the
  only way into slot `a`.

### What `--set-active` does to the slot table

Measured on 2026-12-03 with `fastboot getvar all` on the handset:

| step | `current-slot` | `slot-retry-count:b` | `slot-successful:a` |
| --- | --- | --- | --- |
| before | `a` | **0** | `yes` |
| `fastboot --set-active=b` | `b` | 7 | `yes` |
| `fastboot --set-active=a` | `a` | 7 | **`no`** |
| one Android boot later | `a` | 7 | `yes` |

Two consequences, and both are in the tool now. A probe has to send
`--set-active=b`, because slot b's retry budget was zero and the bootloader
would never have tried it. And the way back must **not** send
`--set-active=a` when the phone is already there: the switch clears the
successful flag it would otherwise keep. `android_floor()` reads `current-slot`
first and only switches when it has to; `restore()` does the same.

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
    --rollback ../device-backup/boot_a.twrp-7e37e6df.img --dry-run
python scripts/flash-first-boot.py --payload payload-gpu-off.img --boot boot.img \
    --rollback ../device-backup/boot_a.twrp-7e37e6df.img
```

It refuses before writing anything unless there is exactly one fastboot
device, `current-slot` is `a`, `max-download-size` can hold 144 MiB in one
transfer, the payload is exactly the volume size, the boot image is `ANDROID!`
with 4096-byte pages, header version 1 and no ramdisk, and `--rollback` is the
stock `boot_a` measured off this handset (64 MiB, sha256 `7e37e6df...`) -- a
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
| `boot_a` | `oneplus6-ios/work/device-backup/boot_a.twrp-7e37e6df.img` | `7e37e6dff9391f7f15c7d42c4b000ebdf5319692ef9d4faead61475e8bbab50f` |
| `boot_b` | `oneplus6-ios/work/device-backup/boot_b.stock.img` | `81845a81da542db512de6d0c6736e4e7fd65d84486c633df9c9f4297d8b795b7` |
| `dtbo_a` (hashed, not written) | `oneplus6-ios/work/device-backup/dtbo_a.stock.img` | `34c44c67b498af5bdafcb71c9ed5854f5b186d2cceb6ebbc23b064bb38007159` |

Both saved boot files are 67,108,864 bytes, the whole partition: the trailing
bytes are zeros, not a cut image. `dtbo_a.stock.img` is 8,388,608 bytes, also
the whole partition. The device tree this port reads (`enchilada-live.dtb`,
556,638 bytes) is the entry the bootloader selected out of that table, not the
table itself.

Restore a slot from the host:

```sh
adb push oneplus6-ios/work/device-backup/boot_a.twrp-7e37e6df.img /sdcard/boot_a.twrp-7e37e6df.img
adb shell 'sha256sum /sdcard/boot_a.twrp-7e37e6df.img'      # must print 7e37e6df...
adb shell 'dd if=/sdcard/boot_a.twrp-7e37e6df.img of=/dev/block/by-name/boot_a bs=1048576'
adb shell 'sha256sum /dev/block/by-name/boot_a'     # 7e37e6df...
```

Or from the host, in one command, from whatever state the phone is in:

```sh
python scripts/recover-phone.py --dry-run    # print the commands
python scripts/recover-phone.py              # flash boot_a, set slot a, reboot
```

`scripts/recover-phone.py` reads `docs/recovery-baseline.toml` and refuses any
file whose size or digest is not the one written there, so it cannot put the
phone on an image the record does not name. In TWRP it stands down without
touching anything; when the phone is off the bus it prints the key sequence
(hold power about 15 seconds, then power alone for TWRP, or power +
volume-down for fastboot) and exits 1.

The same tool owns the other half of a probe, because the slot state is what
decides which slot the bootloader tries:

```sh
python scripts/recover-phone.py --repair-slot b   # hand the next boots to slot b
python scripts/recover-phone.py --repair-slot a   # back to slot a, the slot Android boots
```

`--repair-slot b` runs `fastboot --set-active=b` and then reads the state back.
`getvar` on 2026-12-04 read `slot-unbootable:b: yes` with `slot-retry-count:b: 0`
on this handset: a slot it calls unbootable is not tried at all, which is what
the four-second returns were reporting. Naming the slot is the write that clears
that mark — `--set-active=b` was accepted, and the same probe could then boot
(next section).

Writing the 32-byte `struct bootloader_control` at `misc+2048` by hand does not
do this. The slot `a` table was written into `misc` — the whole 1 MiB partition
from fastboot, 32 bytes with `dd` from TWRP — and read back with the values that
were already there, so the layout is worth knowing only because it is what
`getvar` prints, not because it is an operation. The tool issues the fastboot
command and fails if `current-slot` is not `b` or `slot-unbootable:b` is still
`yes`. A trial slot spends one try per start and falls back to slot a by itself
once they run out.

## A probe run carries its own payload, and slot b does start one here

Measured on serial 27f4f45d on 2026-12-02, in this order:

- `fastboot flash boot_b boot.img`, `fastboot --set-active=b`, `fastboot reboot`
  came back to fastboot in **4.3 s**, with no UniXNU menu and no CrashDump.
- The same after `fastboot flash system_a payload-gpu-off.img` -- and the same
  again after flashing the payload to `system_b`.
- The same from `boot_a` with the probe build: four seconds, fastboot again.

Those three readings were taken with `slot-retry-count:b` at **0**. A slot with
no retries left is not tried at all, so the bootloader went straight back to the
UI without loading anything: the four seconds were a verdict about the slot
table, not about the image. Measured on 2026-12-03, `fastboot --set-active=b`
resets the counter to 7, and the same probe -- `boot-v1.img` on `boot_b`,
`payload-stage5.img` on `system_b` -- **boots**: the phone leaves the USB bus,
reaches DXE, and dies in the same CrashDump (900E) the identical image produces
on slot `a`. The crash does not depend on the slot.

The first of those is explained by what a format-2 `boot.img` carries: the
kernel field holds the UniXNU firmware, and the kernel that runs is
`Payloads/kernel.macho` inside the payload volume of the slot the firmware
starts from. A probe that writes only `boot_b` therefore boots the firmware and
then the **old** kernel in `system_b` -- a probe of nothing.

So a probe has to write both halves of the slot it boots:

```sh
fastboot flash system_b payload-gpu-off.img
fastboot flash boot_b boot.img
fastboot --set-active=b
fastboot reboot
```

`scripts/flash-first-boot.py --probe` now carries exactly those four commands,
in that order. It writes neither `boot_a` nor `system_a`, so it needs no
`--rollback` at all; the way back is `--set-active=a` and a reboot.

One thing the host cannot tell you: a phone that crashed into `QUALCOMM
CrashDump Mode` is absent from the USB bus in exactly the same way as a phone
that is switched off, so "it left the bus and never came back" is not a result.
Watch the screen -- measured 2026-12-03, the probe with `boot-v1.img` on slot
`b` drew the UniXNU menu and then crashed at the hand-off, which no amount of
`fastboot devices` polling would have shown.

What it *does* cost is the copy of Android's own boot image that sits in
`boot_b`. Neither road to a copy works on this handset: `adbd` on a production
build cannot open partitions, and `fastboot fetch boot_b` answers `Device does
not support fetch command` on fastboot 37.0.0 (measured 2026-12-03). That image
**cannot be read back**, so it is gone for good once a probe is written over it;
the tool refuses a slot-b probe until `--overwrite-slot-b-boot` says so in as many
words. Slot `a` keeps Android and the plan never writes to it.

A slot that is not tried and a slot that is tried and fails look the same from
the host if you only count seconds. They are not the same: the first says
nothing about the image, the second says the image is what fails. The four
seconds of 2026-12-02 were the first kind, and `slot-retry-count:b` is the
reading that tells them apart -- check it before believing a fast return.

A probe has two honest shapes: on `boot_b`, which costs the Android boot image
that lives there, or on `boot_a`, which costs the recovery image until it is
written back -- and that one needs `--replace-android`. The tool carries both:

```sh
# probe slot b: Android keeps slot a, boot_b's Android image is given up
python scripts/flash-first-boot.py --payload payload-gpu-off.img --boot boot.img \
    --probe --overwrite-slot-b-boot
# or probe on the slot that does start this image; boot_a's recovery is replaced
python scripts/flash-first-boot.py --payload payload-gpu-off.img --boot boot.img \
    --rollback ../device-backup/boot_a.twrp-7e37e6df.img --probe --probe-slot a
# put the recovery image back and point the bootloader at it
python scripts/flash-first-boot.py --rollback ../device-backup/boot_a.twrp-7e37e6df.img --restore \
    --replace-android
```

`--restore` needs nothing but the saved image and `--replace-android`: it writes
`boot_a` and sets the active slot back to `a`, so the way back does not depend
on the payload, the probe build or the slot the phone happens to be on. Since
the 2026-12-03 factory reset `boot_a` holds the stock Android boot image, so
writing the recovery image there costs Android that partition and is asked for
the same way a probe on slot `a` is.

What the way back is, measured on 2026-12-01 and again on 2026-12-02, is **the
key chord and not a fastboot command**:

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
promises that `boot_a` holds the recovery image again after
`fastboot flash boot_a ../device-backup/boot_a.twrp-7e37e6df.img`, and that a power
cycle plus the chord reaches fastboot from which that write can be made.

Three pieces of slot state are worth reading before a probe run, because they
explain failures that look like firmware bugs:

| variable | measured on 2026-12-02 |
| --- | --- |
| `current-slot` | `a` |
| `slot-successful:a` | `no` (`b` is `no` as well; neither slot ever marked itself good) |
| `slot-retry-count:a` / `:b` | `7` / `5` |
| `slot-unbootable:b` | `no` -- the bootloader still lists the slot as bootable |

`slot-unbootable:b: no` beside a four-second return to fastboot is **not** the
reading I first published. On 2026-12-03 `slot-retry-count:b` was `0`, and a slot
with no retries to spend is never attempted at all -- which looks exactly like an
image that does not start. Once the counter was reset to `7`, the same kind of
image drew the menu. Read the counter before drawing a conclusion from the clock.

The saved stock images stay on `/sdcard` as the last line of defence, and they
can be written from TWRP's own shell with no fastboot at all:

```sh
adb shell 'dd if=/sdcard/boot_a.twrp-7e37e6df.img of=/dev/block/by-name/boot_a bs=1048576'
```

## The first boot

Android owns slot `a` (above), so the first boot of this port is a probe on slot
`b`: the recovery image and the Android install stay where they are, and the
only writes are the probe slot's two partitions.

0. Gate the kernel before anything is written, because a kernel with no kexts
   reaches the menu and dies at the hand-off:
   `python scripts/check-kernel-image.py --kernel path/to/kernel.macho
   --require-prelink`. It fails while the build runs `--skip-prelink`, and that
   failure is the honest state of this port -- see the table in `MIGRATION.md`,
   "The hand-off needs a prelinked kernel".
1. `adb reboot bootloader`, then `fastboot getvar current-slot` (expect `a`) and
   `fastboot getvar slot-successful:a`. `a` has to be the successful slot: that
   is what makes it worth keeping.
2. `python scripts/flash-first-boot.py --probe --payload payload-gpu-off.img
   --boot boot.img --rollback ../device-backup/boot_a.twrp-7e37e6df.img` --
   it writes `system_b` first, then `boot_b`, then `fastboot --set-active=b` and
   reboots. The payload goes first because it carries `gpu-bringup=0` and is the
   one that belongs to a boot with no console yet: a collapsed GX rail or a
   wrong SMMU bank takes the phone off the bus without a console line, and the
   console is what `payload-gpu-on.img` is for, on the second boot.
3. When the run is over, `python scripts/flash-first-boot.py --android` points
   the bootloader back at slot `a` and reboots into Android. It writes nothing.
4. Only when you are ready to give Android up does the same tool with
   `--replace-android` write into the slot the phone boots:
   `fastboot flash system_a payload-gpu-off.img` and
   `fastboot flash boot_a boot.img`, then `fastboot reboot`. That is the run
   that reaches the UniXNU menu and hands over after its three-second countdown.
5. If a slot-a run does not come back to a console, the fastest way to a working
   phone is the recovery image, not Android: `fastboot flash boot_a
   ../device-backup/boot_a.twrp-7e37e6df.img` (sha256 `7e37e6df...`), then
   `fastboot reboot`. TWRP comes back and `adb` works. The Android install is
   what `--android` returns to; once `--replace-android` has written over it,
   only the recovery route is left.


## What this file does not claim

The `boot.img` built by the image job was flashed to `boot_a` and reached the
firmware menu; it has not reached a console. The CrashDump after the countdown
is where the hand-off dies: the kernel in the payload carries no kexts (see
"The hand-off needs a prelinked kernel" in `MIGRATION.md`). Getting past it needs
an input this repository does not carry -- the iPadOS kernelcache -- not another
flash. The serial
console the payload expects is `serial=3` on the SoC's debug UART; no USB
serial adapter was connected during the attempt, so the payload had no line to
print to and the next attempt needs one.

This file fixes the targets, the rollback and the parameters the checker holds
that build to.
