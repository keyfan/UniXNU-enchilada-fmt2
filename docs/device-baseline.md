# What this phone has already run

Provenance: the observations below were made on this handset (OnePlus 6,
enchilada, SDM845, serial `27f4f45d`) and are recorded in the format 1
repository `keyfan/UniXNU-enchilada-bringup` — its `README.md` State table and
the `evidence/` files beside it, captured through the on-device SHLOG001
diagnostic window. They are quoted here so the format 2 repository does not
describe the platform as less proven than it is.

| Item | Device result | Source in the format 1 repository |
| --- | --- | --- |
| UEFI firmware and menu | Works on this phone (2026-10-28); the panel drew the UniXNU menu and took input | `README.md` State table |
| Kernel boot | **Boots on this phone (2026-11-03)**: 51,822,592-byte image, `__TEXT` at `0xfffffff007004000`, entry `0xfffffff0073ec488`, XNU reaches `_bsd_init`, starts launchd (pid 1) and runs the full 19-task boot chain through `tzinit` | `README.md` State table |
| Storage | **Verified on this phone (2026-11-03)**: `UFS requests=234185 verified4K=1084341 failures=0 integrity=0 published=2 skips=0` — 1,084,341 4 KiB blocks = **4,235 MiB** verified; Data RAM disk `writes=235843 errors=0 flushes=630` | `README.md` State table |
| Software display and userland | **SpringBoard and backboardd have run on this phone (2026-11-03)**: `DISPLAY stage=10 PM=4 calls=4 callbacks=1 guard=0 owned=1`; swaps/copies retire **22,380,544 B** per frame (2048x2732 logical); the 3.29 GB dyld shared cache is ready (53 sub-caches); the panel shows Apple's own boot screen | `README.md` State table |
| GPU acceleration | **Not enabled on the device.** `CONFIG_XNU_NATIVE_ADRENO=n`; there is no GPU driver and no HFI start on hardware. The furthest device evidence is a probe (round 96) in which the GPU CX domain came up once: the log line carries `up_fail=5`, and the rail was raised by the collapse-clear write rather than the planned tail | `evidence/stage5-gpu-cx-raised-device.md` |
| Touch, Wi-Fi, audio, power | Not yet on this phone; the touch probe is absent from the boot arguments (`enchilada-touch` reports ABSENT) | `README.md` State table |

## What this means for the format 2 port

The platform baseline is proven: the boot chain, the UFS read path and the
software display are device facts, not plans. The format 2 work replaces the
build and board layers (schema 2 `board.toml`, the SoC feed, the component
split and the `package/` modules) and must preserve those results; a change that
breaks the UFS path or the software display is a regression against a measured
baseline, not against a target.

GPU acceleration is the part with **no device precedent**: the format 1 driver
kept `CONFIG_XNU_NATIVE_ADRENO=n` and only probed the CX domain. Everything this
repository does with `drivers/Adreno650`, `package/Sdm845Gmu*.c` and the HFI
startup is therefore host-verified work that still has to meet the phone for the
first time. The honest status of the GPU chain is "built and host-tested, never
started on hardware", and this document exists so that sentence cannot be
confused with a claim that this phone has never run XNU — it has.


## Bootloader variables (2026-12-01)

Read with `fastboot getvar` on `27f4f45d`, in the bootloader:

| variable | value |
| --- | --- |
| `product` | `sdm845` |
| `current-slot` | `a` |
| `slot-successful:a` | `no` |
| `slot-successful:b` | `no` |
| `max-download-size` | `805306368` (768 MiB) |
| `is-userspace` | not found (ABL fastboot, not fastbootd) |

The 2026-10-28 read had `slot-successful:a: yes`; the format-1 builds wrote
`system_a`, and slot a has not been marked successful since. The flag does not
gate the plan, but it does mean the phone will not fall back to Android on its
own. The first boot writes `boot_a`: on 2026-12-01 this ABL refused
`fastboot boot` with `Failed to load/authenticate boot image: Load Error` for
this port's image, the format-1 image and three re-packed variants, while the
same image written to `boot_a` reached the UniXNU firmware menu.

## Boot partition baseline (2026-12-01)

Read from the phone in recovery with a root shell, serial `27f4f45d`, slot `_a`:

| partition | block device | sectors | sha256 |
| --- | --- | --- | --- |
| `boot_a` | `/dev/block/sde11` | 131,072 (64 MiB) | `7e37e6dff9391f7f15c7d42c4b000ebdf5319692ef9d4faead61475e8bbab50f` (`boot_a.twrp-7e37e6df.img`) |
| `boot_b` | `/dev/block/sde39` | 131,072 (64 MiB) | `81845a81da542db512de6d0c6736e4e7fd65d84486c633df9c9f4297d8b795b7` |
| `dtbo_a` | `/dev/block/sde18` | 16,384 (8 MiB) | `34c44c67b498af5bdafcb71c9ed5854f5b186d2cceb6ebbc23b064bb38007159` |

The stock `boot_a` header is `ANDROID!`, kernel 13,436,699 B at `0x8000`,
ramdisk 18,376,167 B at `0x1000000`, tags `0x100`, page size 4096, header
version 1 -- the values `[bootimg]` already carries. Both stock boot images are
saved outside the repository under `oneplus6-ios/work/device-backup/` and their
host-side hashes match the device-side ones. The flash plan and its rollback
commands are in `docs/FLASHING.md`.

`boot_a` no longer carries the OnePlus stock image: on 2026-12-02 the owner
re-flashed their own TWRP 3.7.0_11-0 build and asked that it be the recovery kept
from then on, so `7e37e6df...` replaced the stock `8b6b62d6...` in this table.
`docs/recovery-baseline.toml` is the one place that image, its size and its
hash are written, and the flash tool reads it instead of carrying a literal.
