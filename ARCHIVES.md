# Archive plan: format 1 → format 2

The format 1 `[kernel] archives` list has 25 entries. This is the mapping to
the format 2 build. "component:" means the resolver builds the catalog
component; "port" means the recipe moves into this repository's `scripts/`
and must be adapted to the format 2 tree layout; "drop" means the step is gone.

| # | Format 1 entry | Format 2 plan | Status |
|---|---|---|---|
| 1 | `build-corecrypto-14.py` | keep (arch archive) | in board.toml |
| 2 | `build-corecrypto-14.py --namespace` | keep (arch archive) | in board.toml |
| 3 | `build-arm-driver.py ArmDTPlatform` | `component:ArmDTPlatform` | in board.toml |
| 4 | `build-arm-driver.py ArmCpu` | `component:ArmCpu` | in board.toml |
| 5 | `build-arm-driver.py NativeAES` | `component:SoftwareAES` | needs `SoftwareAES` in `[components] include` |
| 6 | `build-native-aes-bindings.py` | fold into the SoftwareAES component or port | port |
| 7 | `build-mockfs-fixture.py` | drop: the switch is off | not built (`CONFIG_XNU_SOURCE_MOCKFS=n`) |
| 8 | `build-libpthread-kernel.py` | keep (OS archive) | port (verify path under format 2) |
| 9 | `build-enchilada-storage.py` | port: UFS LUN/PHY constants | port |
| 10 | `build-arm-driver.py NativeRamBlock` | `component:RamBlock` (built, not linked: `CONFIG_XNU_NATIVE_RAM_BLOCK=n`) | in board.toml |
| 11 | `build-native-virtio-bindings.py --component NativeRamBlock` | fold into `component:RamBlock` or port | port |
| 12 | `build-enchilada-verified-root.py` | `component:VerifiedRoot` or port | port |
| 13 | `build-arm-driver.py NativeUfs` | `component:ShengUfs` | needs `ShengUfs` in `[components] include` and a `feeds.toml` source |
| 14 | `build-enchilada-dwc3.py` | port: DWC3 gadget/PHY | port |
| 15 | `build-sheng-platform-power.py` | port: `kits/enchilada-pmgr` equivalent | port |
| 16 | `build-boot-progress.py` | port: U/G/C/S/L/B/W boot rows | port |
| 17 | `build-native-legacy-display.py` | `component:GopFramebuffer` | needs `component:GopFramebuffer` in archives |
| 18 | `build-enchilada-touch.py` | port: RMI4 node + probe | port |
| 19 | `build-enchilada-cpufreq.py` | port: CPUfreq tables | port |
| 20 | `build-enchilada-msm-dsi.py` | port: MDP/DSI driver | port |
| 21 | `build-enchilada-gauge.py` | port: bq27xxx probe | port |
| 22 | `build-enchilada-smmu.py` | `component:ArmSmmu4K` or port | port |
| 23 | `generate-zap-blob.py --firmware-dir .cache/firmware` | port: ZAP blob generator | port |
| 24 | `generate-gmu-blob.py --firmware-dir .cache/firmware` | `component:AdrenoFirmware` (a630_gmu.bin) | port; the format 1 CI passed the blob as `extra_firmware_b64` |
| 25 | `build-enchilada-adreno.py` | `component:Adreno650` via `scripts/build-adreno650.py` (driver objects and kits; the board GMU half is `build-enchilada-gmu.py`) | in board.toml |

## What has to happen before the list can be completed

1. `ShengUfs` and `SoftwareAES` have to be added to `[components] include`
   (and `ShengUfs` needs a `feeds.toml` source, as alioth does).
2. The 15 rows still marked "port" have to be copied from the format 1
   repository and rewritten against the format 2 tree layout — most of them
   reference `drivers/Native*` paths that do not exist here. Rows 6 and 11 are
   better folded into `SoftwareAES` and `RamBlock` than ported as scripts.
3. `component:GopFramebuffer` is now unblocked on the board side: the board DTS
   describes the Samsung SOFEF00_M panel under `&dsi0` with the measured timings,
   the command blobs and the three DSI pins, the SoC dtsi carries `mdss`, `dsi0`,
   `dsi0_phy`, `dsi0_pll` and `dispcc`, `package/Sdm845Dispcc.c` votes the
   DISPCC and GCC display clocks, `package/Sdm845DsiLink.c` programs the DSI0
   10 nm PLL and PHY (174.359 MHz pixel clock, 2.0923 GHz VCO, twelve D-PHY
   timing registers, the PHY-before-PLL order), `package/Sdm845PanelPower.c`
   turns the panel on (the single `vddio` rail at 1.85 V, VCI 26, POC 25, reset
   6), and `package/Sdm845DsiPanel.c` sends the panel its 11-command on list and
   2-command off list out of command-mode DMA. The four board modules are
   host-tested, individually and again under the one display call
   (`package/Sdm845DisplayBringUp.c`), and `package/test_sdm845bootpath.c` runs that chain and the GPU
  cold start on one fake board to prove the two do not disturb each other's votes in GCC, and `package/test_sdm845hfipayload.c` reads the four HFI startup messages word by word —
   the frequencies in kHz, the packed rail votes, the bandwidth commit rows — so the payload a drift
   would silently corrupt is pinned as data rather than as a length; what a boot
  still needs is the framebuffer path — the MDP pipes
   and the DSI host driver around this transport — which is the port row 20
   (`build-enchilada-msm-dsi.py`) and not board code. The SoC layer now also
spells what that path runs at: `mdss` carries the DISPCC MDSS GDSC and the
RPMh CX corner, `dsi0` the CX corner plus its PHY link, and the MDP's four and
the DSI controllers' five operating points name the CX corners their rates need
(`scripts/check-display-opps.py`, "The display path's corners" in MIGRATION.md).
Those corners reach the RPMh block through two objects, `package/Sdm845Rsc.c`
(the apps RSC transport, "The RSC transport" in MIGRATION.md) and
`package/Sdm845Rpmpd.c` (the corner voter, "The power-domain vote" there): one
vote is one TCS command, the corner in the data word, written to the address the
caller read out of cmd-db for `"cx.lvl"`. A third object, `package/Sdm845CmdDb.c`
("The command DB" there), reads that table: the device's own `qcom,cmd-db` node
declares eight bytes of `reg` for a 144-byte header, so the reader takes the
window as a caller-supplied base and size, as the bootloader supplies it. The
three meet in `package/Sdm845CornerVote.c` ("The chain, joined" there), which
resolves the rail once per boot and turns a clock rate into a vote; the link is
tested end to end against a fabricated table and a fabricated TCS window.
It also has a caller now: `package/Sdm845DisplayBringUp.c` votes the corner its
clock tree needs before the first display clock gate, from the MDP's own rate
rather than a pasted corner number ("The first vote on this path" in
MIGRATION.md) - 200 MHz rounds up to the 344 MHz OPP row, whose corner is SVS_L1,
and `scripts/check-display-opps.py` holds that pair and the TCS command words
that follow from it. What the chain still lacks is a place to read cmd-db: the
bring-up takes the resolved `Sdm845CornerVote` from its caller, and no payload has
read the table on the device yet, so a boot today can build the chain but not
fill it.
`scripts/check-rpmpd-vote.py`,
`scripts/check-rsc-vote.py`, `scripts/check-cmddb.py` and
`scripts/check-corner-vote.py` fail
if the corners, the MDP rate table, the request shape, the layout or the join
drift.

The count that matters for the resolver is the `[kernel] archives` array in
`board.toml`; today it has 7 entries (4 components, 3 scripts). The
remaining 18 are tracked here rather than silently added, because an archive
entry that names a missing script fails the tree assembly rather than the
resolution step. Row 25 covers two of the eight: the `Adreno650` component and
the board GMU archive `build-enchilada-gmu.py`, which its plan cell names.

Which scripts a name resolves to is worth stating: the kernel build looks a
builder up by name in the assembled tree's `scripts` directory, and `unixnu
tree` copies this repository's own scripts there, so an entry is only real when
the same file reaches the tree. `scripts/check-manifests.py` fails on a name no
scripts directory of the three has, and on a name that is not in the tree once
the tree exists — the `board.toml` half of the same rule `check-archives-linked.py`
applies to the link.

`board.toml` only decides what gets BUILT. What reaches the kernel link comes
from `configs/enchilada_defconfig`, and the two are not interchangeable: the
baseline script appends `CONFIG_XNU_EXTRA_LD_ARCHIVES` verbatim and
`test -f`-guards every switch-selected archive. The migrated defconfig named
sixteen link inputs that nothing here produces — the seven format-1 probe
archives below, plus corecrypto, pthread, sheng-ufs, software-aes, the
verified-root bundle, the virtio bundle, legacy display, sheng-platform-power
and boot-progress. `scripts/check-archives-linked.py` now fails when a switch
or a `-force_load` asks for an input no recipe produces, when a path is asked
for twice, or when both force-loaded archives compile the same source.

That is the LINK-side rule against the repository. The file the kernel actually
reads is the assembled `<out>/<board>/<os>/enchilada/.config`, which
`unixnu defconfig` writes from the two profile fragments plus this defconfig; on
this working copy it was once 99 lines of the format-1 switch set while the
defconfig had moved on, and nothing said so. `scripts/check-selected-config.py`
now compares the two, requires the merged switches to name `Adreno650` exactly
when the component is selected, and refuses a `-force_load` token that lost its
`{tree}` anchor.

## Board GPU cold start

`package/Sdm845Gcc.c`, `package/Sdm845Gpucc.c`, `package/Sdm845Dispcc.c`,
`package/Sdm845DsiLink.c`, `package/Sdm845DsiPanel.c`,
`package/Sdm845PanelPower.c`, `package/Sdm845Rsc.c`,
`package/Sdm845Rpmpd.c`, `package/Sdm845CmdDb.c`,
`package/Sdm845CornerVote.c`, `package/Sdm845Ufs.c`, `package/Sdm845UfsPower.c`, `package/Sdm845Gmu.c`,
`package/Sdm845GmuSmmu.c`, `package/Sdm845GmuBoardConfig.c`,
`package/Sdm845GmuPlatform.c`, `package/Sdm845GpuWindows.c`,
`package/Sdm845GpuBringUp.c`, `package/Sdm845GpuProbe.c`,
`package/Sdm845GpuAttach.c`, `package/Sdm845DisplayBringUp.c` and
`package/Sdm845KernelHooks.c` are board code, not components: they need an archive
entry of their own, `build-enchilada-gmu.py`, which compiles exactly those
twenty-five handwritten sources plus the generated `Sdm845GmuFirmware.c` and
`Sdm845SqeFirmware.c` — twenty-seven objects in all — into
`build/enchilada-gmu/libEnchiladaGmu.a`. The firmware object is generated from
`firmware/a630_gmu.bin` at the start of every build, because the cold start copies
the image and a payload has no file system to read it from; the blob is committed
once and `scripts/check-gmu-firmware.py` re-hashes both it and the generated C. The
generated object also defines the driver's two weak names --
`native_adreno_firmware_image` as a link-time alias of the same 32 KiB object and
`native_adreno_firmware_image_size` as a `uint64_t` -- because
`NativeAdrenoService.cpp` looks for them by address and not by header;
`scripts/check-driver-symbols.py` holds the two sides together.

The SQE microcode rides the same object. `firmware/a630_sqe.fw` is the file as the
vendor partition stores it — 31,980 bytes, of which the first four are a header the
firmware loader strips (`adreno_fw_create_bo()` allocates `fw->size - 4` and copies
`&fw->data[4]`) — so `scripts/gen-sqe-firmware.py` commits the payload's own hash,
31,976 bytes of it, and `scripts/check-sqe-firmware.py` re-hashes both halves and the
generated C. The payload's first dword is microcode version `0x016EE187`; Linux
refuses anything below `0x190` for an a630 because that gate protects the
`WHERE_AM_I` opcode, and this port may use 1.87 because it never emits that opcode.
The generated object defines `native_adreno_sqe_firmware_image` and its `uint64_t`
size, and the service refuses to start the CP when neither is linked instead of
letting `CP_SQE_INSTR_BASE` point at zeros.

The host tests cover each module alone and, since this round, the composition too:
`package/test_sdm845gpupath.c` runs the production steps of all four stages in one
call against one fake board with the real image, so the order and the register
handoff between them are exercised without hardware. It is the closest thing to a
boot this repository can run on Windows.

The frequency change has the same shape as the setup above: `a6xx_gmu_set_freq`
splits by family, and this a630 takes the DCVS registers plus the
`GMU_OOB_DCVS_SET` handshake rather than HFI message 30, which its HFI v1 firmware
has no handler for (`scripts/check-gmu-dcvs-writes.py`).

The bandwidth table has that shape too. `a6xx_hfi_send_bw_table` picks a builder per
family, and an a630 gets the fallback one: a single level, three DDR and three CNOC
commands whose addresses are the firmware's own BCM block (`0x50000` and friends),
not iovas this kernel maps. `scripts/check-gmu-bw-table.py` holds the eleven numbers
and the level count.

The sequence around those tables is the chip's as well. `a6xx_hfi_start` branches on
`gmu->legacy`, and an a630 takes `a6xx_hfi_start_v1`: INIT, FW_VERSION, the v1
performance table (two words per level, no ACD word), the bandwidth table and TEST,
with no CORE_FW_START or START. `scripts/check-gmu-hfi-v1.py` holds the five ids, the
debug buffer INIT reports, the skipped pair and the per-family rule that selects them
together.

The RSC and PDC setup that precedes the image is not the 19-entry table it once
was. `a6xx_gmu_rpmh_init` only skips the PDC block for a650/a660, whose PDC lives in
the AOP; an a630 owns its own, so the board writes the five-word sequencer
microcode plus the TCS1 and TCS3 handshake words -- 31 PDC words in all, with the
a630 branch's `0x30080` address offset and `0x3` for TCS3's second command.
`scripts/check-gmu-pdc-writes.py` holds the module's table to that sequence, in
order, and `package/test_sdm845gmu.c` pins the values.

The image is loaded the way an a630 loads one: `a6xx_gmu.c:1640` marks the
family legacy, and the legacy branch copies the whole file into
`GMU_CM3_ITCM_START` word by word (the 32 KiB runs on into DTCM) instead of
walking block records. `Sdm845GmuConfig.legacy` is set by
`Sdm845GmuBoardConfigInit`, the archive's loader honours it, and a legacy image
needs neither of the a650's icache and dummy windows. The same loader runs the
legacy boot tail between the firmware's release and the HFI start: the rail
request (boot-slumber option cleared, the highest level's arc vote split into
the GX and MX indices, the 22/30 handshake), then SPTPRAC's `0x778000` with its
`0x38 == 0x28` mask, whose timeout is logged and carried on from rather than
treated as a boot failure. `Sdm845GmuPowerGx` takes its `GMU_OOB_GPU_SET` bits
from the device the load filled in, 16/24 on this chip.

`component:Adreno650` (entry 25, `scripts/build-adreno650.py`) is the other
half: the driver's own objects, the three kits (ArmSmmu4K, AdrenoPM4 and the
four `kits/AdrenoFirmware` files) and no alioth board package, probe, firmware
arrays or staged accelerator that this repository does not carry. The board
archive therefore compiles no kit source at all — an earlier revision did, and
since both archives are force-loaded that would have defined `AdrenoHfi*` twice. The kit's
`AdrenoHfi.c` only compiles for little-endian AArch64, so `scripts/check-hfi-wire.py` cross-builds
it for the kernel's target and holds the host double in `package/test_sdm845gmu_hfi.c` to the same
120-byte table header, the two queue descriptors and the family's response queue id.
The split is board code here, component code there, and
`check-archives-linked.py` enforces it.

The component archive also carries the driver's GPU half now — `NativeAdrenoService.cpp`,
`NativeAdrenoGmuConfig.cpp` and `NativeAdrenoGmuPlatform.cpp` — which `build-adreno650.py` used to
leave out because they were written against the SM8550 `ShengGmu` ABI. Five headers in
`drivers/Adreno650/` supply that ABI as inline calls into `package/Sdm845Gmu.c`, so the archive links
the driver's own cold-start service without a second GMU implementation. The three files still need
`IOKit/IOTypes.h` and the XNU checkout, so only the Linux CI builds them; what this host proves is
`work/tmp/shim_smoke.c` (C11 and C++17) against the board's real modules, plus
`scripts/check-gmu-abi-shim.py` holding the translation to its claims.

Compiling it was not enough: the driver also assembled the wrong numbers. `NativeAdrenoGmuDefaultSizes()`
returned the a650 layout — a 28 KiB debug span at `0x60400000`, an icache payload — and
`NativeAdrenoGmuConfig.cpp` kept its own copy of those five sizes, so an a630 allocation would have
been refused inside the driver before `Sdm845Gmu.c`'s `validate()` could accept it. The allocator now
offers both profiles (`NativeAdrenoGmuLegacySizes()`, picked from the chip id by
`NativeAdrenoGmuSizesForChip()`), carries the debug address in the sizes rather than in a constant, and
records what it reserved in the layout so the assembler reads it instead of a second copy of the
numbers. `NativeAdrenoService.cpp` passes the chip id into the GMU context for the same reason.

What remains for both is the XNU build record each script reads, which only
exists after a kernel build on Linux.

The last join is the clock tree. `package/Sdm845Gcc.c` and `package/Sdm845Gpucc.c` were both
host-tested and both uncalled, so the driver would have written the first GMU register into a gated
clock — which does not fault, it drops the write, and the cold start would have hung with no error.
`drivers/Adreno650/ShengGmuClock.h` joins them behind one header: GCC first, and the GPUCC half only
if the six branches came up. The driver maps the two windows itself (`ShengGmuClockSource.h`, both
measured from `dts/sdm845.dtsi`), because this board publishes no clock-controller service.
`scripts/check-gmu-clock-order.py` holds the order, the refusals, the bounds checks and the call site;
`tests/host/clock_smoke.c` runs seven cases in C11 and C++17 over a fake register file.

The clock was not the last uncalled pair. `package/Sdm845Gmu.c`'s `Sdm845GmuPowerGx` and
`Sdm845GmuSetFreq` were host-tested too, and the driver called neither, which left the GX domain
collapsed while it wrote the ring, the SQE and the CP start — all GX-domain registers. A cold start
leaves that domain off on purpose, because the legacy boot tail votes the boot slumber; upstream's
`hw_init()` is what takes the vote back. Those writes do not fault on this chip, they are dropped, so
the CP would have waited for a buffer that was never written and nothing would have logged a reason.
`drivers/Adreno650/ShengGmuPower.h` carries the level the probe leaves in `current_perf_index`
(`nr_gpu_freqs - 1`, index 7 of `{0, 257, 342, 414, 520, 596, 675, 710}` MHz) and translates both
entry points through `ShengGmuBoardDevice`/`ShengGmuCopyDevice`, because a refused vote can still
poison the queues or spend the one startup attempt. The service now gates the ring path on
`gx_on` rather than on `started` alone, so `ready_` cannot be set with the rail down.
`scripts/check-gmu-power-on.py` holds the level, the translation and the gate;
`tests/host/power_smoke.c` runs the refusals in C11 and C++17 and asserts that none of them touched a
register.

The CP start that follows has two more of the same kind. `NativeAdrenoCpInitConfig.generation` was a
literal 0 at both construction sites, and a zero there is not "unset" -- the class reads it as "not
an a6xx", i.e. the a7xx packet stream, which sends a thread control and a seven-word `CP_ME_INIT`
plus a power-up list where `a6xx_cp_init()` sends one eight-word `CP_ME_INIT` and nothing else.
`drivers/Adreno650/ShengGmuGeneration.h` answers the question once from the chip id, and both the
ring's prologue and the CP's config now carry it. And `gpu_context_ready_` was never set, so the
ring/SQE/CP branch was dead code: the ring, the SQE image and the power-up list are read by the CP
through the GPU's own SMMU streams (`iommus = <&adreno_smmu 0>`), not the GMU's (`5`), so they need
a second address space with its own four fixed addresses. `NativeAdrenoService.cpp` now builds it,
takes the addresses from `NativeAdrenoGpuContextBuffers()` in the header's order, and maps nothing
into the firmware's VM. `scripts/check-gpu-context-join.py` holds both halves; the seventeen
mutations under `work/tmp/gpu_context_negatives.py` all fail it.

The interrupt set had the same shape one layer lower. `NativeAdrenoIrq.h` documents two masks and says what the a7xx default does on an a6xx core -- it leaves CP_IB1 and CP_IB2 masked, so a hang reads as a fence that never came -- and both call sites took the default anyway. The a630 now gets `kEnableA6xx` (0x03d0e242: the two IB bits on, the five a7xx-only bits off) through the generation-aware overload, and `scripts/check-irq-mask-generation.py` pins every bit of both sets in both directions; twenty mutations under `work/tmp/irq_mask_negatives.py` all fail it.  And the set is not enabled: nothing in the driver installs an interrupt source, so `programMask(..., serviced)` writes the mask as zero and both call sites pass false -- a level line that nobody clears would stay high from the first submitted buffer onward.

The ring's own `CP_RB_CNTL` had a quieter version of the same problem. `program()` builds the word from a cached `control_` and ORs `RingNoUpdate` in for a diagnostic boot argument, but the expression tested `control_` for zero first -- and `attach()` always fills it, so the argument could not be reached and the bit could never be set. Keeping the bit off is right for a part with hardware APRIV (the CP must keep writing its read-pointer shadow; `fix122` measured the ring looking full after one submission when it was on), but the switch has to work to be a switch. `setNoUpdate(bool)` now forces it, `program()` ORs the override on top of the cached word, `drivers/Adreno650/tests/test_ring.cpp` pins both words (its default expectation had still carried the bit and would have failed the first time anyone ran the driver's own tests), and `scripts/check-ring-no-update.py` holds the member, the setter, the attach-time word, the boot argument and both test expectations; eight mutations under `work/tmp/ring_no_update_negatives.py` fail it.

The kernel job also taught the defconfig a rule it had been breaking since the migration: CONFIG_XNU_NATIVE_RAM_BLOCK=y cannot be satisfied here, because uild-xnu-4k-baseline.sh:222 requires the qualified original storage/AES prelink closure and this board has neither half of it. The switch is off, the guard is quoted in the defconfig, and scripts/check-kernel-closures.py mirrors seven of the script's closure guards with their own error strings, so the next unsupported promise fails locally instead of in a six-hour job.

The kernel job then found the next unsupported promise: CONFIG_XNU_SOURCE_MOCKFS=y requires the real CPU and pthread components, the pthread source recipe is off by design (SWEET supplies pthread inside XNU), and the mockfs fixture is a test file rather than a boot path, so the switch is off and the closure checker now mirrors nine guards instead of seven.

The patch list is part of the archive story as well: `board.toml` repeats the four
series (arch, soc, os, device) because an ordinary array replaces the profile's own
list, and `scripts/check-patch-series.py` reads every entry back.  The first kernel
compile that ran without the arch layer failed in `genassym.c` on a duplicate
`reserved10` and in `necp_client.c` on a header the layer rewrites.

The component archive itself was one more instance: `build-adreno650.py` listed nineteen
of the driver's twenty-six translation units, so `component-Adreno650` archived 32 objects
and then refused the archive because `NativeAdrenoBoard::parseReg`, `NativeAdrenoSha256::hash`,
`NativeAdrenoFirmware::validate`, `NativeAdrenoKernelTime::now_us`, the two IOService
`metaClass` symbols and the four firmware globals were still undefined.  The six helpers
are in the list now, the four globals are named as supplied by `build/enchilada-gmu/libEnchiladaGmu.a`,
and `scripts/check-adreno-archive.py` makes every remaining `drivers/Adreno650/*.cpp` an
explicit, reasoned exclusion rather than a silent omission.

The tree that a build assembles was the third: `unixnu tree` links the module directories
and copies `scripts/`, and the copied generators resolve `ROOT` to the tree, so
`archive-08-build-enchilada-gmu` died on `tree/firmware/a630_gmu.bin` — a directory the
tree never carried, in a repository where the file had been committed all along.  The
framework now links every remaining top-level board directory, and
`scripts/check-tree-layout.py` fails when a build recipe reads one the tree leaves out.
