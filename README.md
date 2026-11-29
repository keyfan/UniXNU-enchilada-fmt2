# OnePlus 6 (enchilada) — UniXNU format 2 device repository (migration draft)

Migration of `keyfan/UniXNU-enchilada-bringup` (format 1) to the format 2
device model. **Draft: not yet resolved or built.**

| Path | Purpose |
| --- | --- |
| `board.toml` | Format 2 board record (schema_version = 2) |
| `feeds.toml` | `sdm845` SoC source (draft, local) |
| `dts/enchilada.dts` | Board DTS |
| `configs/enchilada_defconfig` | Kernel configuration |
| `patches/xnu/` | Board patch series |
| `drivers/Adreno650/` | Device-local A6xx GPU driver (fork of `drivers/NativeAdreno`) |
| `kits/AdrenoFirmware`, `kits/AdrenoPM4`, `kits/ArmSmmu4K` | Embedded GPU kits |
| `porting.toml` | Porting record |
| `scripts/package.sh` | Byte-identical copy of the upstream template |

See `MIGRATION.md` for what is done and what remains.
