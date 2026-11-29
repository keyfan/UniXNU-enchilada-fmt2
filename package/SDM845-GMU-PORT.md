# SDM845 / Adreno 630 GMU cold start — port notes

`Sdm845Gmu.c` / `Sdm845Gmu.h` are a line-for-line derivation of `A650Gmu.c` / `A650Gmu.h`
(pipa, SM8250, Adreno 650), which in turn follows Linux v6.6 `a6xx_gmu.c` for the a6xx family.
Only board constants differ. This file records what was changed, what the caller must supply,
and what is still missing before the first device boot.

## What changed (all marked `[SDM845]` in the source)

| Item | A650 (pipa) | SDM845 (enchilada) | Source |
|---|---|---|---|
| `SDM845_GMU_CHIP_ID` | `0x06050002` | `0x06030001` | `a6xx_catalog.c` a630 `chip_ids` |
| RSC sequencer microcode | `0xeaaae5a0 0xe1a1ebab 0xa2e0a581 0xecac82e2 0x0020edad` | `0xa7a506a0 0xa1e6a6e7 0xa2e081e1 0xe9a982e2 0x0020e8a8` | `a6xx_gmu.c` `a6xx_rpmh_init` non-a650 branch |
| GMU core window | `0x3d6a000 + 0x30000` | `0x0506a000 + 0x30000` | `sdm845.dtsi` `gmu@506a000` |
| RSCC window | `0x3de0000 + 0x10000` | `0x0506a000 + 0x23000` (inside the GMU core window) | `a6xx_gmu.c:1771` fallback |
| PDC window | `0xb290000 + 0x10000` | `0x0b280000 + 0x10000` | `sdm845.dtsi` `reg-names = "gmu_pdc"` |
| PDC sequence window | — | `0x0b480000 + 0x10000` | `sdm845.dtsi` `gmu_pdc_seq` |
| GPU OPP table | SM8250 Adreno 650 | 257/342/414/520/596/675/710 MHz at RPMh levels 64/128/192/256/320/384/416 | `sdm845.dtsi` `gpu_opp_table` + `qcom-rpmpd.h` |
| GMU OPP | 200 MHz / level 48 | 200 MHz / MIN_SVS 48 (unchanged) | `sdm845.dtsi` `gmu_opp_table` |

The sequence itself — `a6xx_gmu_rpmh_init` (19 RSCC writes + PDC start/enable), `a6xx_rpmh_stop`,
the RSC wake-up (`GMU_RSCC_CONTROL_REQ = 1<<1` → ACK bit 1 → `RSCC_SEQ_BUSY_DRV0 == 0`),
firmware into ITCM/DTCM/icache, the twelve boot registers, `GMU_RPMH_CTRL |= 0x00000f11`,
the DTCM firmware-version gate, `SYSRESET` pulse, `HFI_CTRL_INIT` and the fault check — is unchanged.

## What the caller must supply

`Sdm845GmuLoadAndStartHfi` deliberately does no clock, power, SMMU or GX work. Before calling it:

1. **CX on** — `GPUCC_CX_GDSCR` (`0x0509106c`) bit 0 cleared, poll `0x05091540` bit 31.
2. **GPUCC clocks** — `package/Sdm845Gpucc.c` implements the ordered bring-up (CX GDSC, then
   `0x1098` wake/sleep fields written while disabled, then the branch enables, then a
   `gmu_clk_src` read-back). Unit-tested against a fake register file: `package/test_sdm845gpucc.c`.
   The full tree (PLL1/RCG) is still not programmed: The GMU register blocks may only be touched while
   `gpu_cc_cx_gmu_clk` and the GPUCC AHB clock are actually running, which means the full tree:
   PLL1 configure + enable → `hub_clk_src` 200 MHz → `gmu_clk_src` 220 MHz → CXO_AON/DEMET → the seven
   DT branches. Our format-1 probe only set `0x1098`/`0x109c` bit 0 and never configured `0x1120`.
   This is the first thing to bring over from `ShengGmu.c` / the SM8550 clock code.
3. **GCC GPU clocks** — `gcc_gpu_cfg_ahb_clk` (`0x71004`), `gcc_gpu_mnoc_gfx_clk` (`0x7100c`),
   `gcc_gpu_snoc_dvm_gfx_clk` (`0x71018`), `gcc_ddrss_gpu_axi_clk` (`0x44038`). R358 measured all four
   already enabled on this device; keep the votes anyway.
4. **Four memory regions** — `icache` (4 KiB at IOVA `0x4000`), `dummy` (4 KiB at `0x60000000`),
   `log`, and `hfi` (16 KiB, 4 KiB aligned). All must be mapped by the GMU's own SMMU context.
   The HFI table must be the kit's 168-byte / 3-queue form; `AdrenoHfiInitializeStopped` enforces it.
5. **Firmware image** — `a630_gmu.bin`, 32,768 B, sha256
   `b07f90299ff2ae33948fcfd6ed67f53fbd287b5bf85ff2d43db11d4d32c1621f`.

## Still missing before a device boot

- [ ] SDM845 OPP tables (GPU and GMU) in `Sdm845GmuBuildStartup`.
- [ ] The GPUCC clock tree (PLL1 / RCG) — the branch/GDSC half is in `Sdm845Gpucc.c`; PLL1 and the
      `gmu_clk_src` divider still need the measured encoding.
- [x] The GMU SMMU context programming (`Sdm845GmuSmmu.c`, host-tested); the LPAE page tables for the four
      regions still come from the caller. Format-1 findings that carry over: `S2CR0.TYPE` must be 0
      (translation), `CBAR` type 1 (S1 translate / S2 bypass), `CB_SCTLR.M` set, `TCR.EAE` optional;
      any configuration that lets the CM3 read the table through a *bypass* dies.
- [ ] A host test in the style of `kits/AdrenoFirmware/test_gmu.c` for `Sdm845Gmu.c`.
- [ ] Build the tree on Linux CI (`unixnu tree` cannot run on this Windows host — `os.symlink`).

## Why this file exists

The format-1 bring-up established, over 45 probe rounds, that the GMU firmware loads
(`CM3_FW_INIT_RESULT = 0xbabeface`) but `HFI_CTRL_STATUS` bit 0 never sets, and that *every*
configuration which lets the CM3 successfully read the HFI table kills the machine — while every
configuration where the read faults survives. The surviving configuration never reaches HFI because
the firmware cannot read its own queue table; the dying configuration reaches the next step and hits
an unpowered RSC/PDC/GX path. `A650Gmu.c` contains exactly the RSC wake-up and `GMU_RPMH_CTRL` votes
that were missing from the probe, which is why this port is the shortest path to a live HFI.
