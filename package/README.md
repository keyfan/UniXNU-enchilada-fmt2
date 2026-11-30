# package/

Board-level GPU power and GMU cold-start code.

`Sdm845Gmu.c` / `Sdm845Gmu.h` are the SDM845 / Adreno 630 port: a line-for-line derivation of
`A650Gmu.c` / `A650Gmu.h` (kept verbatim as the reference) with the board constants changed — chip id
`0x06030001`, the a630 RSC sequencer microcode, and the SDM845 windows (GMU core `0x0506a000+0x30000`,
RSCC at `+0x23000`, PDC `0x0b280000+0x10000`, PDC sequence `0x0b480000+0x10000`). The API is the
load-and-start of the HFI queues, the cold start's startup messages, the frequency change in the two forms the chip has (DCVS
registers on this a630, HFI message 30 on a newer GMU), the GX power
request and the startup tables built from the command DB. The image is loaded the way an a630 loads
one: `Sdm845GmuConfig.legacy` (set by `Sdm845GmuBoardConfigInit`) selects the legacy branch
(`a6xx_gmu.c:1640`, `:704`), which copies all 32 KiB into `GMU_CM3_ITCM_START` — the file continues
into DTCM — and reads every word back, instead of planning `{addr, size, type, value}` blocks across
four regions the way the a650 family does. After the release the same legacy path runs upstream's boot
tail (`a6xx_gmu.c:818-829`): the rail request that clears `BOOT_SLUMBER_OPTION`, splits the highest
level's arc vote into `GX_VOTE_IDX` and `MX_VOTE_IDX` and waits for the 22/30 answer, then SPTPRAC's
`0x778000` and its `0x38 == 0x28` mask, whose timeout upstream logs and carries on from — the raw word
stays in `Sdm845GmuResult.sptprac_status`. `Sdm845GmuPowerGx` then asks `GMU_OOB_GPU_SET` on 16/24,
because the device the load filled in says this GMU is legacy. `SDM845-GMU-PORT.md` lists every difference,
what the caller must supply, and what is still missing before a device boot.

`Sdm845Gcc.c` / `Sdm845Gcc.h` vote the GCC half: `gcc_gpu_gpll0_clk_src` and
`gcc_gpu_gpll0_div_clk_src` (the 300 MHz GPLL0 divider `gmu_clk_src`'s 200 MHz row stands on) plus the
GMU's own `gcc_gpu_cfg_ahb_clk`, `gcc_gpu_snoc_dvm_gfx_clk`, `gcc_gpu_memnoc_gfx_clk` and
`gcc_ddrss_gpu_axi_clk`. Linux gets the two GPLL0 gates for free from the clock framework's parent
prepare; a bare-metal port has to vote them itself, and a cold board may have none of the six. The
halt rules are the real ones — `BRANCH_HALT`/`BRANCH_VOTED` poll `CBCR_CLK_OFF`/`NOC_FSM_STATUS`,
`BRANCH_HALT_DELAY` only delays, and a branch in hardware-gated mode is not polled at all.

`Sdm845Gpucc.c` / `Sdm845Gpucc.h` program the GPUCC half of that bring-up: the CX GDSC, `gmu_clk_src`
at the 200 MHz row through the upstream shared-RCG sequence, the CX GMU and CXO branch enables, the
hardware clock-tree read-back, and — only when asked — FABIA `gpu_cc_pll1` for the 500 MHz row.

`Sdm845GmuSmmu.c` / `Sdm845GmuSmmu.h` program the GMU's own SMMU context: the S2CR/CBAR words, the
LPAE tables the caller supplies, and the fault decode.

`Sdm845Dispcc.c` / `Sdm845Dispcc.h` are the display half of the same clock work: the two GCC display
GPLL0 gates (`0x52004` bits 18 and 19, `BRANCH_HALT_DELAY`), `gcc_disp_ahb_clk`/`gcc_disp_axi_clk`, and
the DISPCC branches from bus to function (`ahb`, `axi`, `mdp`, `mdp_lut`, `rot`, `vsync`), after
programming `disp_cc_mdss_mdp_clk_src` to the 200 MHz row (`CFG 0x00000405`, source GPLL0 main) or the
300 MHz row (`0x00000403`) through the shared-RCG sequence. The display rows that need `disp_cc_pll0`
(344/430 MHz) and the DSI link clocks are refused or left out: their parents are the DSI PHY PLLs, which
this module does not program — the DSI0 PLL and PHY are `Sdm845DsiLink.c`'s job, below. `0x52004` carries
the two GPU gates as well, so each vote re-reads the register instead of reusing the probe snapshot.

`Sdm845GmuBoardConfig.c` / `Sdm845GmuBoardConfig.h` turn the board's memory spans into a
`Sdm845GmuConfig`: they check the alignment, the fixed windows (the icache at IOVA `0x4000` and at
least 64 KiB, `dummy` at `0x60000000`, 16 KiB each for the log and the HFI table), the 32-bit IOVA
range, and that no two spans — or a span and the firmware image — overlap in CPU or IOVA space. The
cold-start module answers a bad config with one generic `Argument`; this layer names the field.
`Sdm845GmuBoardArenaInit` carves one aligned arena into the four spans, leaving the remainder to the
icache.

`Sdm845GmuPlatform.c` / `Sdm845GmuPlatform.h` are the window binder: the cold start takes an
`Sdm845GmuIo` table rather than raw pointers, so the same code runs against the host fake and
against MMIO, and this module turns the three pinned device-tree windows (core `0x0506a000`,
RSCC at `+0x23000`, PDC `0x0b280000`) into that table. It refuses a null base, a zero or short
window, a misaligned base and a byte count that is not a multiple of four, bounds every 32-bit
access inside its window, counts reads, writes and barriers, and wraps the caller's clock into
`Sdm845GmuServices`. The GPU and CX windows stay with the GPU driver.

`Sdm845GpuWindows.c` / `Sdm845GpuWindows.h` join the six address windows a kernel probe owns — GCC,
GPUCC, the Adreno SMMU and the three GMU windows — into the four callback tables the modules above
take, plus the `Sdm845GmuServices` clock wrapper. A window must be non-null, 4-byte aligned, a multiple
of four bytes and at least as long as the highest register the modules touch; every access is
bounds-checked inside its own window and counted per window, so a fault names the block. The callbacks
follow the modules' convention: zero is a completed access, non-zero is an I/O error.

`Sdm845GpuProbe.c` / `Sdm845GpuProbe.h` are the board entry that joins those pieces: a plan carries
the four register I/O adapters, one services pair, the arena, the firmware image, the poll budget,
the SMMU routing and the startup table; the probe carves the arena, fills the measured SMMU context
with `Sdm845GmuSmmuConfiguration` (SID 4, CBNdx 0, MAIR Normal non-cacheable), hands the cold start a
freshly zeroed device, and runs `Sdm845GpuBringUp` with the default ops unless the caller overrides
them. A board-config or SMMU refusal is reported before the first stage touches a register.

`Sdm845GpuAttach.c` / `Sdm845GpuAttach.h` are the join between a driver that has mapped windows and a
probe that wants prepared adapters. A driver has no business deciding where RSCC begins or which SID the
GMU carries, so it passes six windows (base and size each, as it mapped them from the device tree), the
two clock callbacks it already owns, the arena, the firmware pair, the root table and the startup tables;
the module derives RSCC as the core window from +0x23000 to its end, builds the four register adapters
over those windows with bounds checks, fills the probe plan, and runs the probe once. The six window
sizes are minimums, and `scripts/check-gpu-windows.py` holds them against `dts/sdm845.dtsi` because a
window that is smaller than a module's highest register would otherwise only be caught by hardware.

Two defaults are the caller's convenience and one refusal is not: a zero SID becomes the measured 4 and
a zero CbNDX becomes 0, but a zero root table is refused, because there is no measured root table and a
zero here would have every later stage translate through nothing.

`Sdm845PanelPower.c` / `Sdm845PanelPower.h` turn the panel on and off in the order the panel's own
device-tree data gives: the `vddio` rail (1,850,000 µV — this panel selects
`dsi_panel_pwr_supply_no_labibb_2`, which declares one supply, not the four-supply `lab`/`ibb` table),
then `vci` (TLMM 26), then `poc` (TLMM 25), then the `qcom,mdss-dsi-reset-sequence` pairs
`<1 5 0 2 1 12>` on TLMM 6, driving and reading each pin back. Power-off is the same order reversed,
with the reset pulse first. A pin that reads back a different level is a `StateMismatch` and not an I/O
error: another owner holds the mux, and the panel is not being driven by this sequence at all.

`Sdm845DsiLink.c` programs the DSI0 link clock, which is what turns a powered panel into a lit one. One
0x7c0-byte window holds three sub-blocks: the CMN block at +0x000 (the shared PHY control, the twelve
timing registers and the divider fields), five lane windows at +0x200 + 0x80*i, and the PLL at +0x600.
Note that CMN_CTRL_0 and the PLL's SYSTEM_MUXES are both at offset 0x24 of *their own* sub-block — the
same number, two different registers, which is why every offset in the header is relative to a base and
only the three helpers in the .c turn it into a window address.

The order is PHY first, then PLL, and that is the reverse of the driver's file order. `dsi_10nm_set_usecase`
writes CMN_CLK_CFG1 as a whole register with `data << 2` — for a standalone PHY (DSI0 is not bonded)
that is `0x0000`, which clears the global-clock bit on its way past. The byte clock has to be turned back
on afterwards by the PLL step. A caller that runs the two stages out of order gets a PLL that locks and
still produces no clock. `Sdm845DsiLinkEnable` runs them in the right order and then reads the global
clock bit, the PLL start bit and the clock-divider register back; each one that did not take is a
`StateMismatch`, not a warning — a framebuffer handed to a dead link shows nothing and the blame would
land on the panel.

The pixel clock is *not* programmed through DISPCC. `disp_cc_mdss_pclk0_clk_src` uses `clk_pixel_ops`,
whose rate table is `{{1,2},{1,3},{3,16}}`; a 1:1 ratio is absent, so the RCG cannot be fed from the
174.359 MHz DSI clock at all. The pixel clock comes from the PHY's own pixel divider in CMN_CLK_CFG0
instead (six here, because the bit clock is exactly six times the pixel clock), and
`disp_cc_mdss_pclk0_clk_src` is left untouched. `test_sdm845dsilink.c` pins that 6:1 ratio and the twelve
timing registers, because the panel's DTBO carries a pre-computed `qcom,mdss-dsi-panel-phy-timings` blob
that does *not* agree with the driver's derivation (the blob says clk_zero 9, the driver says 35 for this
bit rate). The driver recomputes from the bit rate and this module follows the driver; do not "fix" the
numbers to match the blob.

`Sdm845DsiPanel.c` is the command transport itself — the module that turns the panel's on and off byte
lists into DSI command-mode DMA packets. Two things it encodes are easy to get wrong:

- The controller window it addresses starts at 0x0ae94004, not 0x0ae94000. The 6G block puts
  `6G_HW_VERSION` at offset 0, and `msm_dsi_host_init` then advances `ctrl_base` by
  `DSI_6G_REG_SHIFT` (4) before any register access. A module built on the unshifted base reads the
  version register as CTRL, which on a live controller looks like "command mode is off" and leads to a
  second, wrong attempt to enable it.
- The blob header is seven bytes, not six: type, last, virtual channel, acknowledge, settle time,
  16-bit length. A six-byte header parses the same two blobs for a while and then runs off the end
  partway through the on list — that is how the width was settled, by byte accounting rather than by
  reading the vendor's source (`oneplus6-ios\work\tmp\r391_parse_oncmd2.py` in the working tree). The
  on list is 103 bytes over 11 commands (4 long `0x39` writes and 7 short writes), the off list 18
  bytes over 2 short writes, and both decode with no remainder.

Sending is a polled transfer: read CTRL, assert ENABLE and CMD_MODE_EN, write DMA_BASE, DMA_LEN and
TRIG_DMA, order the trigger with a barrier, then poll `STATUS0.CMD_DMA_BUSY` for up to 2000 samples
10 µs apart. The settle time between commands is a CPU spin, not a sleep: the format-1 tree records
that a WFE-based poll never returned on this board. CTRL is restored on the way out, including on a
timeout, because leaving CMD_MODE_EN asserted while a transfer is stuck makes the next command's
prepare a no-op and hides the stall. Every command carries `ack = 0`, so no bus turnaround is ever
performed and the panel is written only.

The counts are not decoration: 10 ms after sleep-out, 40 ms after display-off and 160 ms after sleep-in.
A panel fed the right pixels and no settle time stays black, which is indistinguishable from a dead
link.

`Sdm845DisplayBringUp.c` / `Sdm845DisplayBringUp.h` are the display side's one entry, the analogue of
`Sdm845GpuProbe` on the GPU side: they take the eight things a display bring-up needs (the DISPCC I/O
pair, the DSI PHY I/O, the mode, the panel's I/O and its configuration, the controller I/O, a DMA
buffer with an address, the on and off byte lists, and a scratch list for the parsed commands), walk
the four stages in the only order that works, and report which one failed.

The order is not a preference. The PHY step has to run before the PLL step because
`dsi_10nm_set_usecase` writes `CMN_CLK_CFG1` as a whole register and clears the global-clock bit on
the way; the panel is only released from reset once its bit clock is running; and the on list is only
sent once the panel is out of reset. Powering down is the mirror image - the off list first, then the
pins, then the link - and the display clocks are deliberately left alone on the way down: turning the
pixel clock off under a lit panel and then bringing it back is a problem this module does not claim to
solve, so the shutdown says so instead of inventing an order.

`GpuPowerBoard.h` is the Sheng board's power/clock policy header and documents the two hard
constraints:

1. Reading a block whose clock or rail is off can hang the bus instead of failing.
2. The GMU blocks (core, RSCC, CX_MISC) are readable only when CX is on and both the GPUCC AHB clock
   and `gpu_cc_cx_gmu_clk` run.

`Sdm845GmuFirmware.c` is not a hand-written module: it is generated from `firmware/a630_gmu.bin` by
`scripts/gen-gmu-firmware.py` at the start of every archive build, and it is the image
`Sdm845GmuColdStart` copies and reads back. A kernel payload has no file system, so the archive has to
carry the bytes; carrying them twice — a committed array plus a hand-copied hash — is how the copies
drift, so the blob is committed once and everything else is derived and checked. The generator refuses a
blob whose size or SHA-256 differs from the pinned `b07f9029…`, and `scripts/check-gmu-firmware.py`
parses the generated C back into bytes and re-hashes it, which is what catches a generator bug rather
than a hand edit.

The generated file also answers to the names the driver looks for: `NativeAdrenoService.cpp` declares
`native_adreno_firmware_image` and `native_adreno_firmware_image_size` weak and checks their addresses
at run time, so the generator emits the image once more as a link-time alias of
`Sdm845GmuFirmwareImage` and the size as a `uint64_t` (the driver's own type). The SQE pair stays
undefined on purpose and `scripts/check-driver-symbols.py` classifies every weak `native_adreno_*`
global the driver declares as supplied or absent, so a rename fails a check instead of turning into
"no embedded GMU firmware in this image" on the device. The blob's provenance and the reason the SQE
and ZAP images are not here are in `firmware/README.md`.

Host tests (they build and run on any host, no device needed):

- `test_sdm845gmu.c`, with the documented transport double in `test_sdm845gmu_hfi.c`: the load-and-start
  phases 1-8, the a630 bulk copy of the real 32 KiB `Sdm845GmuFirmwareImage` (first word `0x00043f80`,
  `blocks == 0`, the file's own zero at the DTCM version word selecting `0xbabeface`), the legacy boot
  tail (the boot-slumber answer, SPTPRAC ready while the GX headswitch bits stay up, and a GMU that never
  reports SPTPRAC ready still reaching phase 8), then the cold
  start's 4/3/14/10 startup messages, the frequency change in both forms (DCVS words on this
  a630, the HFI vote on a newer GMU) and the GX power
  request, against a fake GMU/RSCC/PDC register file. The HFI peer stands in for the GMU firmware
  because `AdrenoHfi.c` is little-endian AArch64 only; the kit's `test_hfi.c` and `test_startup.c`
  remain the authority on the wire format.
  That double is only worth anything while it agrees with the transport, which is why
  `scripts/check-hfi-wire.py` cross-compiles the four kit objects for
  `--target=aarch64-unknown-none-elf`, requires the host target to keep failing on the transport's
  own `#error`, and compares the 120-byte / two-queue descriptor and the family's response queue id
  (`0xa04` legacy, `0xa01` modern) in both copies. Nothing else in this repository builds the real
  transport on this host.
- `test_sdm845gcc.c`: the six GPU branch votes against a fake GCC register file — cold and warm boards,
  hardware-gated and NOC-FSM halt reporting, the shared `0x52004` read-modify-write, a stuck branch,
  injected I/O errors and the argument checks.
- `test_sdm845gpucc.c`: the CX GDSC, the parked `gmu_clk_src` write, FABIA PLL1 and the 500 MHz row.
- `test_sdm845dispcc.c`: the two display clock rows through the shared-RCG sequence, the idempotent
  re-program, a swallowed CFG write, the ten branch votes on a cold and on a warm board, the shared
  `0x52004` register (the GPU bits must survive), hardware-gated and NOC-FSM halt reporting, a stuck
  branch, the unsupported rows and the argument/I/O refusals.
- `test_sdm845panelpower.c`: the rail, the two enable pins and the reset pulse in order, the reverse
  order on power-off, a rail failure, an I/O failure at each step, a pin held by another owner, a pin
  whose latch does not follow the write, and the argument refusals.
- `test_sdm845dsilink.c`: the panel mode's arithmetic against the driver's own formulas (pixel, byte,
  bit and VCO rates, the dec/frac pair, the divider fields, the twelve D-PHY timing registers), the two
  steps in the order the hardware needs them, the REFGEN and lock timeouts, three read-backs that must
  fail loudly, injected I/O errors at each stage, the rate refusals and the disable round trip.
- `test_sdm845dsipanel.c`: both blobs copied verbatim out of `dts/enchilada.dts` and parsed into their
  eleven and two commands, the packed DMA header for a short write and a long write, the `0xff` padding
  to a word, the 5-write/2-read transfer, the 55-write/22-read on list with its 10 ms settle time, the
  200 ms of the off list, a poll that never clears (2000 samples and CTRL still restored), injected I/O
  errors mid-transfer with the partial counters that prove where it stopped, and the argument,
  malformed and capacity refusals. `scripts/check-dsi-command-blobs.py` re-reads both blobs from the
  board device tree and compares them to the arrays here, so a retimed panel cannot leave a green test
  against stale bytes.
- `test_sdm845gmusmmu.c`: the geometry checks, the install path, the refusals and the fault decode.
- `test_sdm845gmufirmware.c`: the image the archive now carries — the 32768-byte size, the SHA-256 the
  generator printed, the 32-bit FNV-1a check over all 32 KiB, the first sixteen bytes and the zeroed
  tail, the four-byte alignment the cold start's word copies need, and then the image handed to the real
  arena carve, so the firmware and the four windows are proven not to overlap. The refusals are the
  cold start's own window: 16 bytes, 1 MiB, and a missing pointer. The driver's two names are checked as
  link-time facts: both names have to reach the same object (read through a volatile pointer, because a
  direct comparison of two declared arrays is folded to false), and the size has to be eight bytes wide
  and equal to the image length.
- `test_sdm845gmuboardconfig.c`: the four-window layout and its refusals — a wrong IOVA, a short
  window, an unaligned span, the firmware sizes, the poll budget, CPU and IOVA aliasing, a firmware
  image that shares a span, and the arena carve at its minimum size.
- `test_sdm845gmuplatform.c`: the window binder — the three pinned windows, the byte-size,
  alignment and bounds refusals, the read, write and barrier counters, and the clock wrapper
  around the caller's `now_us`/`wait_us`.
- `test_sdm845gpuwindows.c`: the window adapters — the six windows, the three callback tables, the
  per-window read/write counters, the minimum-size and alignment refusals, the bounds checks at the
  last word of each window, and the clock wrapper's cookie and wait accounting.
- `test_sdm845gpubringup.c`: the four-step order against stub ops — each stage runs only after the
  previous one succeeded, a failure stops the sequence, and the completed mask and stage name report
  the step that failed.
- `test_sdm845gpuprobe.c`: the board entry against the same stub ops — the arena carve, the SMMU
  defaults, the zeroed device, the plan refusals (missing I/O, arena, firmware, budget, routing), the
  board-config and SMMU refusals that must happen before any stage, the stop-at-first-failure order,
  and the default-ops fallback.
- `test_sdm845gpuattach.c`: the join against one fake register file — the six window refusals (missing,
  short, misaligned), the RSCC slice derived from the core window's tail, the firmware and poll-budget
  defaults, the SID and CbNDX defaults, the caller's own tables and limits, and the first two stages
  actually running through the real modules: GCC completes against the fake window and GPUCC stops the
  walk before it writes, with every later window still untouched and the guards on all six intact.
- `test_sdm845gpupath.c`: the composition — the production steps of all four stages run end to end
  against one fake board (GCC at 0x00100000, GPUCC at 0x05090000, the GMU SMMU at 0x05040000 with the
  measured ID1 `0x20008005`, and the GMU's three windows), with the real 32 KiB image: the six votes
  land, `gmu_clk_src` ends on GPLL0/1.5 with both branches on, the context bank routes SID 4 with the
  caller's root table, the image is in ITCM from `0x00043f80`, the CM3 posts `0xbabeface`, the legacy
  tail brings SPTPRAC up, the queues answer (`HFI_CTRL_STATUS` bit 0), the 4/3/14/10 messages go out,
  and no CM3 or AO fault is raised. The cold start deliberately leaves the GX domain off — upstream's
  `a6xx_gmu_fw_start` only votes the boot slumber — so the test then drives the first `PowerGx` and
  watches the headswitch bits come down through the legacy 16/24 pair.
- `test_sdm845displaybringup.c`: the display composition against four fakes and a first-touch order log
  - the whole chain runs in one call (`completed == 0xf`, the MDP row at 200 MHz, the pixel clock
  174,359,040 Hz, the panel at 19 ms with the rail at 1.85 V, two commands with a 10 ms settle, two
  DMA triggers), the order holds (clocks, then PHY, then pins, then controller), the shutdown walks
  back out in the mirror order with the 200 ms off settle, six refusals leave the write count at zero,
  and each of the four stages can stop the walk: a stuck GPLL0 gate, a PHY whose reference generator
  never reports, a rail that refuses, and a truncated on list.
- `test_sdm845bootpath.c`: one cold boot, both compositions. The GPU path and the display path each
  have their own composition test, and each of those gives its own copy of the board; a kernel does
  not. This test hands both compositions one GCC window, walks the two orders a caller can choose,
  and requires the shared GPLL0 register (0x52004: GPU bits 15/16, display bits 18/19) to end at
  0xD8000 either way, with every branch vote intact and neither controller's row disturbed. The
  third scenario holds the display's AXI gate down: the display stops at its clock stage and the GPU
  still comes up on the same board.
- `test_sdm845hfipayload.c`: what the startup messages say, word by word. The composition tests
  pin the ids and lengths, which proves the sequence is complete but not that it is right: every
  frequency, rail vote and bandwidth commit lives in those words. This test builds the config from
  the board's measured rail tables and checks the layout against upstream's `a6xx_hfi.h` structs —
  the perf table's `num_gpu_levels`/`num_gmu_levels` pair, each GPU level's `vote`/`acd`/`freq`
  triple with the acd word left `0xffffffff`, frequencies in kHz not Hz, the GMU levels at word 50,
  the bandwidth table's counts, masks, CNOC and DDR addresses with their commit rows at words
  11/17 and 31..33, the zero core-start handle and the empty start message. A second scenario sets
  the config the way the board sets it for this chip and pins the other sequence: INIT's
  `{seg_id, dbg_buffer_addr, dbg_buffer_size, boot_state}`, where the state word is
  `ADRENO_HFI_COLD_BOOT` (1) and the test re-encodes with `ADRENO_HFI_WARM_BOOT` to show the encoder
  carries the caller's choice, the `0x100a0000` version word, the
  v1 table's two-word rows over 42 words, TEST's empty payload, and the refusal of
  CORE_FW_START/START here and of INIT/FW_VERSION/TEST on the modern path. The addresses
  are the ones `a6xx_build_bw_table` writes for an a630 — the firmware's own BCM block, `0x50000` and
  friends — not iovas of ours: a caller that passed its own maps would make the firmware write memory
  where the BCMs are.

Build entries: `scripts/build-enchilada-gmu.py` archives these sixteen sources for the kernel link, and
`scripts/build-adreno650.py` builds the kernel driver archive. The order to call them in is
`Sdm845GccEnableGpu` → `Sdm845GpuccBringUp` → `Sdm845GmuSmmu` → `Sdm845GmuColdStart`: the GPLL0 gates
feed the RCG the GPUCC step programs, and the GMU is only touched once both are live. The display side
is independent of that order, and `Sdm845DisplayBringUp` is its one call: `Sdm845DispccEnableDisplay`,
then `Sdm845DsiLinkEnable`, then
`Sdm845PanelPowerOn`, then the on list — the panel needs a live link
clock before its reset pulse releases it, and it needs its rail up and its reset released before the
first DCS write. Powering down is the mirror image: the off list first, then `Sdm845PanelPowerOff`, then
`Sdm845DsiLinkDisable`.
`Sdm845GpuBringUp.c` / `Sdm845GpuBringUp.h` own exactly that order in one call
(`Sdm845GpuBringUp`), so a caller does not repeat it, and `Sdm845GpuProbe` wraps that call with the
board-config and SMMU-context assembly a probe needs.