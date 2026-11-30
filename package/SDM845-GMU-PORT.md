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
   `gmu_clk_src`, then `0x1098` wake/sleep fields written while disabled, then the branch enables,
   then a clock-tree read-back). Unit-tested against a fake register file:
   `package/test_sdm845gpucc.c` (7 scenarios).
   `gmu_clk_src` (`0x1120`) is programmed to the 200 MHz row, CFG `0x00000602`: source 6
   (`GPLL0_OUT_MAIN_DIV`, 300 MHz) with divider field 2, because `clk-rcg2.c` stores `pre_div = 2*h-1`
   and computes `rate = parent*2/(pre_div+1)` → 300*2/3 = 200 MHz. That matches Linux
   `a6xx_gmu_resume()`, which calls `clk_set_rate(gmu->core_clk, 200000000)` before enabling the
   branches. The write goes through the upstream shared-RCG sequence: `CMD_ROOT_EN`, CFG, poll
   `CMD_UPDATE`, release `CMD_ROOT_EN`. The 220 MHz / `hub_clk_src` figures in the earlier draft of
   this file were ShengGmu (SM8550) constants and do not exist on SDM845.
   `Sdm845GpuccConfigurePll1` additionally brings FABIA `gpu_cc_pll1` up (`L=0x1a`, alpha `0xaab`
   = 499.2 MHz) for the 500 MHz row; the cold start does not need it, and `BringUp` does not touch
   the PLL. Only `gpu_cc_cx_gmu_clk`, `gpu_cc_cxo_clk` and the GPUCC AHB clock are enabled here; the
   CXO_AON/DEMET and seven DT branches are GX-side and stay unused until GX comes up.
3. **GCC GPU clocks** — `gcc_gpu_gpll0_clk_src` (`0x52004` bit 15), `gcc_gpu_gpll0_div_clk_src`
   (`0x52004` bit 16), `gcc_gpu_cfg_ahb_clk` (`0x71004` bit 0), `gcc_gpu_snoc_dvm_gfx_clk` (`0x71018`
   bit 0), `gcc_gpu_memnoc_gfx_clk` (`0x7100c` bit 0), `gcc_ddrss_gpu_axi_clk` (`0x44038` bit 0).
   `package/Sdm845Gcc.c` votes all six in parent-before-child order and honours each branch's halt kind
   (`BRANCH_HALT`, `BRANCH_VOTED`, `BRANCH_HALT_DELAY`, hardware-gated). The two GPLL0 gates matter most:
   `gmu_clk_src`'s 200 MHz row selects `GPLL0_OUT_MAIN_DIV`, which reaches GPUCC only through them, and
   Linux enables them implicitly as clock parents. R358 measured the four interconnect/AHB branches
   already enabled on this device; a cold board has none of the six.
4. **Four memory regions** — `icache` (4 KiB at IOVA `0x4000`), `dummy` (4 KiB at `0x60000000`),
   `log`, and `hfi` (16 KiB, 4 KiB aligned). All must be mapped by the GMU's own SMMU context.
   The HFI table must be the kit's 120-byte / 2-queue form with the a630's own response queue id
   (`0xa04`); `AdrenoHfiInitializeStopped` takes the family and enforces both.
5. **Firmware image** — `a630_gmu.bin`, 32,768 B, sha256
   `b07f90299ff2ae33948fcfd6ed67f53fbd287b5bf85ff2d43db11d4d32c1621f`.
6. **The I/O table** — a kernel caller has the three device-tree windows, not the callbacks the cold
   start wants. `package/Sdm845GmuPlatform.c` binds them (`Sdm845GmuPlatformBind`) and wraps the clock
   (`Sdm845GmuPlatformServices`); it bounds every access and counts reads, writes and barriers so a
   fault can be attributed. `package/test_sdm845gmuplatform.c` covers the refusals.
7. **The display clocks, when the panel is used** — `package/Sdm845Dispcc.c` votes the two GCC display
   GPLL0 gates (`0x52004` bits 18/19), `gcc_disp_ahb_clk`/`gcc_disp_axi_clk` and the six DISPCC
   branches, after programming `disp_cc_mdss_mdp_clk_src` to its 200 MHz row (CFG `0x00000405`, source
   GPLL0 main, divider field 5) or 300 MHz row (`0x00000403`, field 3). The 344/430 MHz rows and the DSI
   link clocks are refused: their parents are `disp_cc_pll0` and the DSI PHY PLLs, which this module does
   not program — the DSI0 link is item 9. `package/test_sdm845dispcc.c` covers the rows, the votes and
   the refusals.
8. **The panel power sequence, when the panel is used** — `package/Sdm845PanelPower.c` drives the
   `vddio` rail (1,850,000 µV: this panel selects `dsi_panel_pwr_supply_no_labibb_2`, one supply, not
   the four-supply `lab`/`ibb` table), then VCI on TLMM 26, then POC on TLMM 25, then the
   `qcom,mdss-dsi-reset-sequence` `<1 5 0 2 1 12>` on TLMM 6, reading every pin back. Power-off is the
   same order reversed with the reset pulse first. A pin that reads back the wrong level is reported as
   a `StateMismatch`, because that means another owner holds the mux rather than that the write failed.
   `package/test_sdm845panelpower.c` covers both directions and the refusals.
9. **The DSI0 link clock, when the panel is used** — `package/Sdm845DsiLink.c` programs the 10nm PHY and
   its PLL from the board's own mode numbers, with no dt-bindings and no clock framework: pixel clock
   174,359,040 Hz, byte clock 130,769,280 Hz, bit clock 1,046,154,240 Hz, VCO 2,092,308,480 Hz
   (`out_div` 2, `bit_div` 1), `dec` 54 / `frac` 127716, `pix_div` 6, `CMN_CLK_CFG0` `0x0061`,
   `PLL_OUTDIV_RATE` `0x01`, escape clock 18,681,325 Hz (`esc_div` 7). The twelve timing registers come
   out at `9/35/11/9/36/9/6/38` with `ta 3/0/4` — computed from the bit rate, which is why they disagree
   with the stale `qcom,mdss-dsi-panel-phy-timings` blob in the DTBO. Two things this module does that a
   naive port would not: it runs the PHY step before the PLL step, because `dsi_10nm_set_usecase` writes
   `CMN_CLK_CFG1` as a whole register and clears the global-clock bit, and it does **not** touch
   `disp_cc_mdss_pclk0_clk_src`, whose `clk_pixel_ops` ratio table has no 1:1 entry, so the pixel clock
   comes from the PHY divider instead. `package/test_sdm845dsilink.c` covers the plan arithmetic, both
   steps, the timeouts, the read-backs, the I/O faults and the disable round trip.
8. `package/Sdm845DsiPanel.c` transmits the panel's command blobs. The two facts that took measurement
   rather than reading: the controller window is 0x0ae94004, because the 6G block puts `6G_HW_VERSION` at
   offset 0 and `msm_dsi_host_init` advances the base by `DSI_6G_REG_SHIFT` before any access; and the
   blob header is seven bytes (type, last, virtual channel, acknowledge, settle time, 16-bit length),
   not six. The on list is 103 bytes over 11 commands (4 long `0x39` writes, 7 short), the off list 18
   bytes over 2 short writes, both consuming exactly. Sending is polled: CTRL gets ENABLE and
   CMD_MODE_EN, then DMA_BASE, DMA_LEN, TRIG_DMA, a barrier, then up to 2000 `STATUS0` samples 10 µs
   apart; the settle time is a CPU spin because a WFE poll never returned on this board in the format-1
   tree, and CTRL is restored on the timeout path too so a stuck transfer cannot hide behind the next
   prepare. `package/test_sdm845dsipanel.c` pins both blobs, the packed DMA bytes, the padding, the
   counter totals, a poll that never clears and the partial counters on injected I/O errors;
   `scripts/check-dsi-command-blobs.py` compares the test's arrays to `dts/enchilada.dts` so the two
   copies cannot drift.

## Still missing before a device boot

- [x] SDM845 OPP tables (GPU and GMU) in `Sdm845GmuBuildStartup` (257…710 MHz, RPMh levels 64…416;
      the GMU row is 200 MHz / 48). The host test does not build the tables; the kit's `test_startup.c`
      is the authority for the wire format.
- [x] The GPUCC clock tree — `Sdm845Gpucc.c` programs `gmu_clk_src` to 200 MHz through the upstream
      shared-RCG sequence and can bring PLL1 up for the 500 MHz row; both paths are host-tested.
      Its parent assumption is no longer implicit: `Sdm845Gcc.c` votes `gcc_gpu_gpll0_clk_src` and
      `gcc_gpu_gpll0_div_clk_src` before the RCG write, so the 300 MHz `GPLL0_OUT_MAIN_DIV` parent is
      enabled by this port rather than by the boot chain.
- [x] GPU core clock switching — not an AP responsibility on SDM845. The `gpu@5000000` node
      declares no clocks at all (upstream `sdm845.dtsi`: "Look ma, no clocks! The GPU clocks and
      power are controlled entirely by the GMU"), and Linux only sets the GMU's `core_clk`
      (`gmu_clk_src`, 200 MHz) and `hub_clk`. A frequency change is the HFI perf-index vote in
      `Sdm845GmuSetFreq`; the GX clock and power are the firmware's DCVS. `gpu_cc_pll1`'s 500 MHz
      row is therefore unused at boot — `Sdm845GpuccProgramGmuClock` keeps it as an optional
      higher-GMU-clock path and the GPUCC host test covers it.
- [x] The GMU SMMU context programming (`Sdm845GmuSmmu.c`, host-tested); the LPAE page tables for the four
      regions still come from the caller. Format-1 findings that carry over: `S2CR0.TYPE` must be 0
      (translation), `CBAR` type 1 (S1 translate / S2 bypass), `CB_SCTLR.M` set, `TCR.EAE` optional;
      any configuration that lets the CM3 read the table through a *bypass* dies.
- [x] The `Sdm845Gmu.c` host tests — `package/test_sdm845gmu.c` drives `Sdm845GmuLoadAndStartHfi` through
      phases 1-8 against a fake GMU/RSCC/PDC register file: the held-in-reset/MSC-idle/stale-HFI checks,
      the a630 RSC microcode, the PDC start and enable, the firmware copy and its read-back, the twelve
      boot registers and the RPMh vote, both firmware-version gates, the HFI ready poll, and ten
      controls (three refusals, a CM3 fault on `HFI_CTRL_INIT`, a firmware timeout, a copy mismatch,
      an injected write failure, and the argument checks). Over the same file it then drives
      `Sdm845GmuColdStart`: the four startup messages `a6xx_hfi_start` sends (performance 58 words,
      bandwidth 159, core start 1, start 0) built from the caller's table, one empty poll and one ACK
      each, then the GMU2HOST interrupt clear and the CM3-fault-only mask. The same run covers a silent
      peer (timeout), a firmware error on the answer, a CM3 fault raised between two messages (health
      callback), the table and service-limit refusals, `Sdm845GmuSetFreq`'s id 30 vote with its index,
      firmware-error and timeout controls, and `Sdm845GmuPowerGx`'s out-of-band request with its ACK,
      its 100-poll timeout and a GX domain that never leaves its off state. The transport is a
      documented host double in `package/test_sdm845gmu_hfi.c` because `AdrenoHfi.c` is little-endian
      AArch64 only; the wire format of the startup tables stays with the kit's `test_hfi.c` and
      `test_startup.c`. Build and run:
      `clang -std=c11 -Wall -Wextra -Werror -I package -I kits/AdrenoFirmware package/test_sdm845gmu.c
      package/Sdm845Gmu.c package/test_sdm845gmu_hfi.c kits/AdrenoFirmware/AdrenoFirmware.c
      kits/AdrenoFirmware/AdrenoHfiStartup.c kits/AdrenoFirmware/AdrenoHfiVotes.c -o test_sdm845gmu`.
- [x] The caller-side memory policy — `package/Sdm845GmuBoardConfig.c` maps the board's four spans to
      `Sdm845GmuConfig` and names the field that is wrong (window IOVA, window size, alignment, IOVA
      range, CPU or IOVA aliasing, a firmware image that shares a span, the firmware sizes, the poll
      budget); `Sdm845GmuBoardArenaInit` carves one arena into the four spans. Host-tested, and it fills
      the config the cold start validates again on its own.
- [x] The board entry — `package/Sdm845GpuProbe.c` is the one call a probe makes: it carves the arena,
      fills the measured SMMU context (`Sdm845GmuSmmuConfiguration`: SID 4, CBNdx 0, MAIR Normal
      non-cacheable), gives the cold start a freshly zeroed device, and runs the four stages in order
      through `Sdm845GpuBringUp` (default ops unless the caller passes its own). A missing plan member,
      a board-config refusal or an SMMU refusal is returned before the first stage runs, and the result
      keeps the `Sdm845GmuConfig` (the four CPU/IOVA spans the driver maps) and the per-stage results.
      Host-tested by `package/test_sdm845gpuprobe.c`.
- [x] The caller-side I/O binder — `package/Sdm845GmuPlatform.c` turns the three pinned device-tree
      windows (GMU core, RSCC at `+0x23000`, PDC) into the `Sdm845GmuIo` callback table the cold start
      takes, refuses a null, short or misaligned window, bounds every access, counts reads, writes and
      barriers, and wraps the caller's clock into `Sdm845GmuServices`. Host-tested by
      `package/test_sdm845gmuplatform.c`; the GPU and CX windows stay with the driver.
- [x] The kernel-side window adapters — `package/Sdm845GpuWindows.c` joins the six windows a probe owns
      (GCC, GPUCC, the Adreno SMMU and the GMU's core/RSCC/PDC) into the four callback tables the modules
      take, plus the `Sdm845GmuServices` clock wrapper, so the board entry can be called with device-tree
      mappings only. Each window is checked for alignment, the multiple-of-four byte count and a pinned
      minimum (GCC `0x7101c`, GPUCC `0x1544`, SMMU `0x2000`), every access is bounds-checked inside its
      own window and counted per window. The callbacks keep the modules' convention: zero means the
      access happened, non-zero is an I/O error. Host-tested by `package/test_sdm845gpuwindows.c`.
- [x] The firmware image — `package/Sdm845GmuFirmware.c` is generated from `firmware/a630_gmu.bin` by
      `scripts/gen-gmu-firmware.py` before every archive build, so the cold start's `(const void *,
      uint32_t)` pair can be filled without a file system. The blob is committed once, its size and
      SHA-256 are pinned in the generator, and `scripts/check-gmu-firmware.py` parses the generated C back
      into bytes and re-hashes them. `firmware/README.md` records the extraction and why the SQE and ZAP
      images are deliberately not carried yet. Host-tested by `package/test_sdm845gmufirmware.c`.
- [x] The join a driver actually calls — `package/Sdm845GpuAttach.c` takes six mapped windows, the two
      clock callbacks, the arena, the firmware pair, the root table and the startup tables, derives RSCC
      from the core window's tail, builds the four register adapters and the startup config, and runs the
      probe once. A zero SID defaults to the measured 4 and a zero CbNDX to 0; a zero root table is
      refused, because no measured candidate exists and a zero would make every later stage translate
      through nothing. `scripts/check-gpu-windows.py` holds the header's six minima, the derived RSCC
      slice and the PDC's second `reg` entry against `dts/sdm845.dtsi`, so the numbers cannot drift from
      the tree a caller gets them from. Host-tested by `package/test_sdm845gpuattach.c`.
- [x] The legacy image path — the a630 is a legacy GMU (`a6xx_gmu.c:1640`, "HFI v1, has sptprac"), so its
      32 KiB image is not a `{addr, size, type, value}` block stream: word 0 is `0x00043f80` (Thumb code, an
      initial stack pointer) and a block walk of it asks for 36,767,434,797 bytes. `Sdm845GmuConfig.legacy`
      is set by `Sdm845GmuBoardConfigInit`; the loader then copies the file word by word into
      `GMU_CM3_ITCM_START` (it runs on into DTCM, which is why one file covers both memories), reads every
      word back, plans no blocks, and needs neither of the a650's icache and dummy windows.
      `scripts/check-gmu-firmware.py` holds the file's form and the loader's path together; the real image
      is driven through `package/test_sdm845gmu.c`.
- [x] The frequency change in the mechanism the chip has: `Sdm845GmuSetFreq` writes
      `GMU_DCVS_ACK_OPTION` (`0x23fc`) = 0, `GMU_DCVS_PERF_SETTING` (`0x23fd`) =
      `(3 << 28) | index`, `GMU_DCVS_BW_SETTING` (`0x23fe`) = `0xff`, runs
      `GMU_OOB_DCVS_SET` on 23/31, clears it through `HOST2GMU_INTR_SET` and leaves
      `GMU_DCVS_RETURN` (`0x23ff`) to the caller (`a6xx_gmu.c:107-161`'s legacy
      branch); HFI message 30 is a newer GMU's path only, because HFI v1 has no
      `GX_BW_PERF_VOTE` handler. `scripts/check-gmu-dcvs-writes.py` and
      `test_sdm845gmu.c`'s `expect_set_freq_legacy` hold both halves.
- [x] The bandwidth table an a630 is given (`a6xx_build_bw_table`, `a6xx_hfi.c:509-546`): one level,
      three DDR commands at `0x50000`/`0x5005c`/`0x5000c` waited on with `0x07`, three CNOC commands at
      `0x50034`/`0x5007c`/`0x5004c` waited on with `0x05`, rows `{0x40000000, 0, 0x40000000}` and
      `{0x60000001, 0x20000001, 0x60000001}`. The addresses are the firmware's BCM block, so
      `Sdm845GmuBuildStartup` carries them and `Sdm845GpuAttachTables` no longer asks the caller for
      them; the second level and its `Sdm845GmuDdrVote` flag are gone, and the frequency votes send
      `bw = 0`. `scripts/check-gmu-bw-table.py` holds all of it.
- [x] The startup sequence the chip has: HFI v1's five messages, chosen by `a6xx_hfi_start`'s
      `if (gmu->legacy)` (`a6xx_hfi.c:620-653`). INIT (0) carries
      `{seg_id = 0, dbg_buffer_addr, dbg_buffer_size, boot_state = ADRENO_HFI_COLD_BOOT}` from the config's
      debug span, where 1 is `GMU_COLD_BOOT` (`a6xx_gmu.h:31`) -- the value `a6xx_gmu_resume` sends on a cold
      boot and the one this path had been sending as 0,
      FW_VERSION (1) asks for `(1 << 28) | (1 << 19) | (1 << 17)`, the performance table (4) uses the v1
      layout -- two words per level with no `acd` word, over 16 GPU and 4 GMU rows, 42 words -- then the
      bandwidth table (3) and TEST (5) with no payload. CORE_FW_START (14) and START (10) are never sent to
      this chip, and the encode refuses them for a legacy config while refusing INIT/FW_VERSION/TEST for a
      modern one. `Sdm845GmuBoardConfigInit` hands the arena's unused 16 KiB page to the config as the debug
      span, and `Sdm845GmuColdStart` runs the protocol on a copy marked `legacy`.
      `scripts/check-gmu-hfi-v1.py` holds the ids, the debug buffer, the skipped pair and the per-family rule.
- [x] The legacy boot tail, run in phase 6 between the firmware's release and the HFI start, in upstream's
      order (`a6xx_gmu.c:818-829`): `a6xx_gmu_gfx_rail_on` clears `BOOT_SLUMBER_OPTION` (`0x23f8`), splits
      the highest level's arc vote into `GX_VOTE_IDX` (`0x23f9`, low byte) and `MX_VOTE_IDX` (`0x23fa`,
      next byte) and waits for the boot-slumber answer on 22/30; then `a6xx_sptprac_enable` writes
      `0x00778000` to `GMU_GX_SPTPRAC_POWER_CONTROL` (`0x81`) and waits for `(SPTPRAC_PWR_CLK_STATUS & 0x38) ==
      0x28`. That mask is `GMU_UP_POWER_STATE | SPTPRAC_GDSC_POWER_ON`; the two GX headswitch bits (`0xc0`)
      come down with the `GMU_OOB_GPU_SET` answer instead, which is why a warmed-up domain still reads
      `0xc0 | 0x28`. A SPTPRAC timeout is logged and carried on from, as upstream does, with the raw word
      left in `Sdm845GmuResult.sptprac_status`; the test runs that case with a fake that never reports ready.
      `Sdm845GmuPowerGx` now picks 16/24 on a legacy device and 30/31 on a newer one
      (`a6xx_gmu.c:259-293`, `:307`), and the device carries the legacy flag the load recorded.
- [x] The composition, in which every stage runs in one call — `package/test_sdm845gpupath.c` gives
      `Sdm845GpuProbe` the production steps over four fake windows and the real image: the six GCC votes,
      the GPUCC clock and branches, the SMMU context bank under the measured `ID1 0x20008005`, the bulk
      copy at `0x00043f80`, the CM3 posting `0xbabeface`, the legacy tail, `HFI_CTRL_STATUS` bit 0, the
      4/3/14/10 messages and no CM3/AO fault; then the first `PowerGx`, which is the only caller of the
      legacy 16/24 pair. `work/tmp/gpupath_negatives.py` breaks each stage in turn and requires the
      composition to fail on the expected check.
- [x] The display join, in one call
      `Sdm845DisplayBringUp` walks DISPCC, the PHY/PLL pair, the pins and the on list in the only
      workable order and reports the stage that stopped; `Sdm845DisplayShutDown` is its mirror and
      leaves the display clocks alone on purpose.  `package/test_sdm845displaybringup.c` pins the
      chain end to end against four fakes, checks the first-touch order, the six refusals and each
      stage's stop.
- [ ] Build the tree and the payload on Linux CI (the local Windows host has no dtc, no XNU build
      records and no Linux toolchain; `unixnu tree` itself now runs here through the junction fallback).

Host-test coverage, one line per module:

| Test | What it pins |
|---|---|
| `package/test_sdm845gcc.c` | Six GPU branch votes, the four halt kinds, the shared `0x52004` read-modify-write, a stuck branch, injected I/O errors, argument checks |
| `package/test_sdm845gpucc.c` | CX GDSC, the shared-RCG `gmu_clk_src` write and its read-back, FABIA PLL1, the 500 MHz row, a dropped CFG write |
| `package/test_sdm845dispcc.c` | The two display MDP rows through the shared-RCG sequence, the ten display branch votes, the shared `0x52004` register with the GPU bits, the halt rules, a stuck branch, the unsupported rows |
| `package/test_sdm845panelpower.c` | The `vddio` rail, VCI and POC enable pins and the `<1 5 0 2 1 12>` reset pulse in order, the reverse order on power-off, a rail/I-O/delay failure at each step, a pin held by another owner, a latch that does not follow the write, the argument refusals |
| `package/test_sdm845dsilink.c` | The panel mode's pixel/byte/bit/VCO rates, the dec/frac pair, the divider fields and the twelve D-PHY timing registers against the driver's formulas, the PHY-then-PLL order, the set-usecase global-clock trap, the REFGEN and lock timeouts, three read-backs that must fail loudly, injected I/O errors, the rate refusals, the disable round trip |
| `package/test_sdm845dsipanel.c` | Both blobs out of the board device tree and their 11 + 2 commands, the packed DMA header for a short and a long write, the `0xff` pad to a word, the 5-write/2-read transfer, the 55-write/22-read on list with its 10 ms settle time, the 200 ms off list, a poll that never clears with CTRL still restored, injected I/O errors with the partial counters, the argument/malformed/capacity refusals |
| `package/test_sdm845gmu.c` | Load-and-start phases 1-8, the 4/3/14/10 cold start, `SetFreq`, `PowerGx`, ten refusal/fault/timeout/mismatch controls |
| `package/test_sdm845gmusmmu.c` | SMMU geometry, the measured defaults, the install path, the refusals, the fault decode |
| `package/test_sdm845gmuboardconfig.c` | The four-window layout, the arena carve, the firmware and poll-budget checks, the alignment/IOVA/window/aliasing refusals |
| `package/test_sdm845gmufirmware.c` | The 32768-byte image, its SHA-256, the FNV-1a check over all of it, the first sixteen bytes and the zeroed tail, the four-byte alignment, the arena carve accepting it, and the 16-byte / 1-MiB / missing-pointer refusals |
| `package/test_sdm845gmuplatform.c` | The three pinned windows, the byte-size/alignment/bounds refusals, the read/write/barrier counters, the clock wrapper |
| `package/test_sdm845gpuwindows.c` | The six window adapters, the per-window counters, the pinned minimums, the bounds checks at the last word, the clock cookie and wait accounting |
| `package/test_sdm845gpubringup.c` | The GCC → GPUCC → SMMU → GMU order, the stop-at-first-failure rule, the completed mask, the stage names, argument and partial-table refusals |
| `package/test_sdm845gpuattach.c` | The six window refusals (missing, short, misaligned), the RSCC slice derived from the core window, the firmware/poll/SID/CbNDX defaults, the caller's limits, GCC running to completion over the fake window, GPUCC stopping the walk before it writes, the untouched late windows and the intact guards |
| `package/test_sdm845gpupath.c` | All four production stages in one call over one fake board: the six votes, `gmu_clk_src` on GPLL0/1.5, the context bank for SID 4 with the caller's root table, the real image in ITCM, `0xbabeface`, the legacy tail, `HFI_CTRL_STATUS` bit 0, the 4/3/14/10 order, no CM3/AO fault, then the first `PowerGx` taking the GX headswitch down through 16/24 |
| `package/test_sdm845bootpath.c` | One cold boot for both compositions on one board: the shared GPLL0 register ends at `0xD8000` in either order, all ten branch votes survive, neither RCG row is disturbed, and a display that fails at its clock stage still leaves the GPU able to come up |
| `package/test_sdm845hfipayload.c` | The four startup payloads word by word: the perf table's level counts, the eight GPU `vote`/`acd`/`freq` triples with kHz frequencies, the GMU pairs at word 50, the bandwidth table's counts, masks, CNOC/DDR addresses and commit rows, the zero core-start handle, the empty start message, and four refusals |
| `package/test_sdm845gpuprobe.c` | The plan joins, the SMMU defaults, the zeroed device, the plan/board/SMMU refusals that precede every stage, the stop-at-first-failure order, the default-ops fallback |

`package/Sdm845GpuBringUp.c` is the one entry point a board or driver caller uses instead of the
four calls: it runs `Sdm845GccEnableGpu`, `Sdm845GpuccBringUp`, `Sdm845GmuSmmuInstall` and
`Sdm845GmuColdStart` in that order, stops at the first failure, and reports the stage that failed.
The steps are function pointers (`Sdm845GpuBringUpOps`) with `Sdm845GpuBringUpDefaultOps` naming the
real functions, so the order test needs no register file.

## Why this file exists

The format-1 bring-up established, over 45 probe rounds, that the GMU firmware loads
(`CM3_FW_INIT_RESULT = 0xbabeface`) but `HFI_CTRL_STATUS` bit 0 never sets, and that *every*
configuration which lets the CM3 successfully read the HFI table kills the machine — while every
configuration where the read faults survives. The surviving configuration never reaches HFI because
the firmware cannot read its own queue table; the dying configuration reaches the next step and hits
an unpowered RSC/PDC/GX path. `A650Gmu.c` contains exactly the RSC wake-up and `GMU_RPMH_CTRL` votes
that were missing from the probe, which is why this port is the shortest path to a live HFI.
