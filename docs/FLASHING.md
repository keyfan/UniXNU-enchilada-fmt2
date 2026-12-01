# Flashing this port (format 2)

Every number in this file was read from the handset, not copied from a
reference board: OnePlus 6 (A6000, serial `27f4f45d`), bootloader unlocked
(`ro.boot.verifiedbootstate=orange`), current slot `_a`, measured 2026-12-01
from the recovery shell (`uid=0(root)`).

## Partitions this port writes

| name | block device | size | contents |
| --- | --- | --- | --- |
| `boot_a` | `/dev/block/sde11` | 64 MiB (131,072 x 512 B) | `boot.img`: the UEFI firmware volume in the kernel field, no ramdisk |
| `boot_b` | `/dev/block/sde39` | 64 MiB (131,072 x 512 B) | untouched - the second stock image |
| `system_a` | `/dev/block/sda13` | 2.79 GiB (5,857,280 x 512 B) | `payload.img` at offset 0: the 144 MiB `ENCHILADAESP` FAT32 volume |
| `system_b` | `/dev/block/sda14` | 2.79 GiB (5,857,280 x 512 B) | untouched |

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

## Rollback baseline

Both stock boot images were pulled off the phone and hashed on it and on this
host; the two hashes agree:

| partition | file (outside the repository) | sha256 |
| --- | --- | --- |
| `boot_a` | `oneplus6-ios/work/device-backup/boot_a.stock.img` | `8b6b62d619122a4a5ecf8cf18a068b017ec06a6cd2a89f0ea26167db6523beff` |
| `boot_b` | `oneplus6-ios/work/device-backup/boot_b.stock.img` | `81845a81da542db512de6d0c6736e4e7fd65d84486c633df9c9f4297d8b795b7` |
| `dtbo_a` (hashed, not written) | not saved | `34c44c67b498af5bdafcb71c9ed5854f5b186d2cceb6ebbc23b064bb38007159` |

Both saved files are 67,108,864 bytes, the whole partition: the trailing bytes
are zeros, not a cut image.

Restore a slot from the host:

```sh
adb push oneplus6-ios/work/device-backup/boot_a.stock.img /sdcard/boot_a.stock.img
adb shell 'sha256sum /sdcard/boot_a.stock.img'      # must print 8b6b62d6...
adb shell 'dd if=/sdcard/boot_a.stock.img of=/dev/block/by-name/boot_a bs=1048576'
adb shell 'sha256sum /dev/block/by-name/boot_a'     # 8b6b62d6...
```

## The flash order

1. `adb push payload.img /sdcard/payload.img`; `adb shell 'dd if=/sdcard/payload.img of=/dev/block/by-name/system_a bs=1048576'`.
2. `adb push boot.img /sdcard/boot.img`; `adb shell 'dd if=/sdcard/boot.img of=/dev/block/by-name/boot_a bs=1048576'`.
3. `adb reboot` and capture the console from the phone's serial output and log ring.

`boot_a` is written last so a phone that dies between the two steps still has
its stock kernel: it boots the old system with the new payload volume, which the
old firmware ignores.

## What this file does not claim

No `boot.img` built from this tree has been flashed yet, and none exists until
the image job runs in CI (`unixnu build payload`, then `unixnu bootimg`). This
file fixes the targets, the rollback and the parameters the checker holds that
build to.
