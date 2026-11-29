# Format 2 migration — status

Source: `keyfan/UniXNU-enchilada-bringup` (format 1: `board.toml` has no
`schema_version`, so it reads as schema 1). This directory is the draft
format 2 device repository. The format 1 repository keeps building the current
images until this path resolves and builds.

## Layout as scaffolded

| Path | Origin | Notes |
| --- | --- | --- |
| `board.toml` | `dragon120820/UniXNU-enchilada` (same handset, format 2) + edits | see "Board amendments" |
| `feeds.toml` | new | `sdm845` SoC pin (draft, local) |
| `dts/enchilada.dts` | `dragon120820/UniXNU-enchilada` | console-only reference DTS; must be replaced with this board's full description |
| `configs/enchilada_defconfig` | format 1 repo | unchanged |
| `patches/xnu/` + `series` | format 1 `patches/xnu-device` (10 patches) | shared arch/SoC/OS series now come from profiles |
| `drivers/Adreno650/` | `FFT-infra/Adreno650` @ `d9113c60` (107 files) | the Adreno740-lineage A6xx fork alioth uses; **not** the format 1 `drivers/NativeAdreno` probe tree |
| `kits/AdrenoFirmware/` | UniXNU `0251c95b`, pin `20ad3d7a` (15 files) | HFI protocol + startup sequences |
| `kits/AdrenoPM4/` | UniXNU `0251c95b`, pin `282606b5` (18 files) | PM4 helpers |
| `kits/ArmSmmu4K/` | UniXNU `0251c95b`, pin `83969cd8` (27 files) | SMMU 4 KiB tables |
| `package/` | `FFT-infra/UniXNU-alioth` `A650Gmu.c/.h`, `GpuPowerBoard.h` | reference GMU cold start, not yet adapted |
| `scripts/build-adreno650.py` | `FFT-infra/UniXNU-alioth` | the GPU archive recipe |
| `scripts/package.sh` | upstream template | byte-identical, never edited |
| `porting.toml` | format 1 repo | 991 KB; needs re-checking against the format 2 component set |

## Board amendments vs. the reference skeleton

- `[components] include` adds `Adreno650`, `AdrenoPM4`, `AdrenoFirmware`
  beside `ArmSmmu4K` — the same GPU set alioth uses for an A6xx/SM8250 board.
- `[kernel] archives` adds `component:Adreno650`.
- `[userdata]` replaced with **this unit's** measured window:
  `first_lba = 0x186f40`, `last_lba = 0xe217fa`, 4096-byte blocks →
  13,220,535 blocks = 54,132,453,376 B = 50.41 GiB. The reference skeleton's
  `0x1d06ffa` is the 128 GB SKU and would write 4.5× past this partition.
- `[payload]` keeps the format 1 slot pair (`ENCHILADAESP`, 144 MiB) instead
  of the skeleton's 20 MiB `system_b` route.
- `board.description` corrected to 6 GB RAM / 64 GB storage (A6000).

## Not done yet (blocking a build)

1. **SDM845 SoC layer.** Upstream has no `UniXNU-sdm845-common`. The draft in
   `../UniXNU-sdm845-common` is a skeleton: `soc.toml`, one config fragment,
   a partial `dts/sdm845.dtsi`, an empty patch series. It must absorb the
   format 1 `drivers/ArmCpu`, `drivers/ArmDTPlatform`, the full SDM845 MMIO
   map and the SoC-owned XNU patches before `unixnu defconfig` resolves.
2. **Board DTS.** Must be authored from the format 1 ADT facts
   (`enchilada-facts/`, `scripts/make-enchilada-adt.py`). The reference DTS
   does not describe this board's UFS LUNs, display, touch or GPU wiring.
3. **Archive plan.** The draft `[kernel] archives` has 7 entries; the
   format 1 plan has ~40 builders (storage bindings, boot progress, display,
   touch, CPU frequency, gauge, SMMU survey, …). Each must map to a catalog
   component or a private script.
4. **GPU cold start.** `package/A650Gmu.c` must be adapted: SDM845 clock tree
   (PLL1 → `gpu_cc_gmu_clk_src` 220 MHz → `hub_clk_src` 200 MHz → CXO_AON /
   DEMET → 7 DT branches), the 19-entry RSCC/PDC setup table, RSCC wake-up
   (`GMU_RSCC_CONTROL_REQ = 1<<1` → ACK bit1 → `RSCC_SEQ_BUSY_DRV0 == 0`),
   `GMU_RPMH_CTRL |= 0x00000f11`, PDC start+enable only, the 168-byte /
   3-queue HFI table, and the 4/3/14/10 startup messages.
5. **Host.** `unixnu` and the packaging path need macOS or glibc Linux.
   Windows can only run `scripts/porting-record.py check`; the build must be
   verified on the Linux CI runner.

## Measured: `unixnu status` on this draft

`python unixnu status -D work/UniXNU-enchilada-fmt2` (UniXNU `0251c95b`,
Python 3.11 on Windows) resolves `board.toml`, the profiles and the
`feeds.toml` SoC pin far enough to reach component selection, then stops at:

```
unixnu: unknown component: Adreno650
```

Cause: `scripts/unixnu/components.py:selected()` only reads the checkout's
`components.toml`, and upstream `0251c95b` has no `Adreno650` row (28 ids, GPU
rows are `Adreno740` / `AdrenoMetal` only). `docs/devices/alioth.md:454` records
the same fact for the reference board: "The base catalog carries its entry
because the tool has no device-local catalog" — alioth builds against an
FFT-infra fork of UniXNU whose `components.toml` carries the row, and passes
`--local-module driver:Adreno650` / `driver:Adreno740` at build time.

Two ways forward, both compatible with keeping the driver in
`drivers/Adreno650`:

1. **Fork catalog (chosen).** Our build already points at a pinned UniXNU
   checkout (`[package] unixnu`). Add the `Adreno650` row there — kind
   `driver`, path `drivers/Adreno650`, `build = [build-adreno650.py, Adreno650]`,
   `outputs = [build/adreno740/libAdreno740.a]`, `dependencies = [ArmSmmu4K,
   AdrenoPM4, AdrenoFirmware]`, `build_stage = kernel` — and record the row in
   `porting.toml` as a device-fork catalog entry.
2. **No catalog change.** Drop `Adreno650` from `[components] include` and
   select it through the `[kernel] archives` script slot plus a `feeds.toml`
   `[[source]]`, mirroring what alioth does with `--local-module`.

Option 1 keeps `status`/`release` honest; option 2 keeps the tree closer to
upstream. The draft keeps option 1 as the target.

## Why this order

The format 2 path replaces the hand-rolled probe blocks with the upstream
`Adreno650` + `AdrenoFirmware` + `ArmSmmu4K` pipeline, where the GMU cold start
is board code (`package/`) rather than a probe key. That is exactly where the
missing RSCC/PDC/RPMh steps live, so finishing the migration is what unblocks
the GPU stage — not another probe round.
