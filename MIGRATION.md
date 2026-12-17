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
| `package/` | `FFT-infra/UniXNU-alioth` 的 `A650Gmu.c/.h`（SM8550/Adreno 740 参考，未适配）；SDM845 GMU 栈 `Sdm845{Gcc,Gpucc,Rsc,Rpmpd,CornerVote,CmdDb,Gmu,GmuSmmu,GmuSmmuTable,GmuBoardConfig,GmuPlatform,GpuWindows,GpuProbe,GpuAttach,GpuBringUp,GpuStart,GpuBoot}` 已在位并带 host test | 仅 `A650Gmu.*`/`GpuPowerBoard.h` 待适配；GPU/GMU/GPUCC/Adreno-SMMU 四个节点在 `UniXNU-sdm845-common/dts/sdm845.dtsi`（`gmu@506a000`、`gpu@5000000`、`iommu@5040000`、`clock-controller@5090000`），板级 `dts/enchilada.dts` 经第 18 行 `/include/ "sdm845.dtsi"` 取得，无需另写 |
| `scripts/build-adreno650.py` | `FFT-infra/UniXNU-alioth` | the GPU archive recipe |
| `scripts/package.sh` | upstream template | byte-identical, never edited |
| `porting.toml` | rewritten | 13 schema-1 areas describing this format-2 tree; `porting-record.py check` passes |

## What the device has already run

The format 1 repository (`keyfan/UniXNU-enchilada-bringup`) is not a paper
design: it booted XNU on this handset. Its `README.md` State table and the
`evidence/` files beside it — all captured on this phone (serial `27f4f45d`)
through the SHLOG001 window — record:

- **Kernel boot, 2026-11-03.** A 51,822,592-byte CI-built image with `__TEXT`
  at `0xfffffff007004000` and entry `0xfffffff0073ec488` reaches `_bsd_init`,
  starts launchd (pid 1) and runs the full **19-task boot chain** through
  `tzinit` (fsck, mount phases, data protection, keybag, usermanagerd …).
- **Storage, same day.** `UFS requests=234185 verified4K=1084341 failures=0
  integrity=0 published=2 skips=0` — 1,084,341 4 KiB blocks, **4,235 MiB**
  verified, and a writable Data RAM disk (`writes=235843 errors=0
  flushes=630`).
- **Software display and userland, same day.** `DISPLAY stage=10 PM=4 calls=4
  callbacks=1 guard=0 owned=1`, 22,380,544 B retired per frame at 2048×2732,
  the 3.29 GB dyld shared cache ready (53 sub-caches), SpringBoard and
  backboardd running on the panel. This is the legacy software composition
  path, not the GPU.
- **GPU, not enabled.** `CONFIG_XNU_NATIVE_ADRENO=n` in that tree; the driver
  was never loaded. The furthest device evidence is a probe (round 96) in
  which the GPU CX domain came up once and the log line carries
  `up_fail=5` — the ordered power-up stopped at its fifth op, and the rail was
  raised by the collapse-clear write rather than the plan's tail.
- Touch, Wi-Fi, audio and the power drivers are likewise still absent.

The consequence for this repository is narrow but load-bearing: the platform
baseline (boot chain, UFS read path, software display) is a measured fact that a
format 2 build must preserve, while everything in `drivers/Adreno650` and
`package/Sdm845Gmu*.c` — including the HFI v1 startup — has **no device
precedent yet** and is host-verified work waiting for its first hardware run.
`docs/device-baseline.md` carries the table with its provenance, and
`scripts/check-device-baseline.py` keeps both files from drifting or from
denying the boot record.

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
   `../UniXNU-sdm845-common` now carries the CPU topology, PSCI, GICv3, timer,
   TLMM, the GCC/RSC windows, UFS host and PHY, the apps and Adreno SMMUs, the
   GPUCC power domains, the RPMh power-domain provider with its ten-corner
   table (`rpmhpd`, inside the RSC), the display subsystem (`mdss`/`dsi0`/`dsi0_phy`/
   `dsi0_pll`/`dispcc`), and the GPU/GMU nodes with their upstream windows,
   register names, interrupts and power/IOMMU references, plus the GPU/GMU OPP
   tables as raw-cell `opp-table` nodes (`dts/sdm845.dtsi`). `scripts/check-opp-tables.py`
   keeps those rows in step with the board startup table, because the two live
   in different repositories. The clock tree is spelled as raw cells too — every
   `clocks`, `power-domains` and `resets` group on the GPU, GMU, SMMU, display,
   DSI PHY and UFS nodes, with `rpmhcc` and the board's 38.4 MHz `xo_board` fixed
   clock, because `dt-bindings` is not on the include path;
   `scripts/check-clock-cells.py` holds each number to the binding header it came
   from — see "Clock and power-domain cells". The RSC node is at the board's own
   address (`0x179e0000`, not upstream's `0x179c0000`), measured from the device's
   mailbox node — see "The RSC is at 0x179e0000, not 0x179c0000" — and the display
   subsystem has a second TCS mailbox of its own at `0xaf20000` (SPI 129) — see
   "The display path has its own RSC". Its voltage is spelled as well: `mdss`
   carries `<&dispcc 0>, <&rpmhpd 3>` (the wrapper's GDSC, then the MDP's CX
   corner), `dsi0` carries `<&rpmhpd 3>` and links its PHY, and the MDP's four
   and the DSI controllers' five operating points name the CX corners they need
   — see "The display path's corners". The RSC's transport is written as well
   (`package/Sdm845Rsc.c` writes a TCS command the way the driver's version-2.7
   table says to) and it has its first caller, `package/Sdm845Rpmpd.c`, which
   votes a CX corner through it — see "The RSC transport" and "The power-domain
   vote". The address a vote carries is a cmd-db value the bootloader fills, and
   `package/Sdm845CmdDb.c` now reads that table the way the driver does — see "The
   command DB" — and it now has a caller that walks table -> voter -> TCS end to end,
   `Sdm845DisplayBringUp`'s corner stage (see "The first vote on this path"), so
   the voter has traffic. Still
   missing: the RPMh/PDC driver (the providers are described, nothing programs
   them) and the SoC-owned XNU patches. The UFS controller's gates are no longer
   in that list: `package/Sdm845UfsPower.c` votes the PHY domain and the seven
   halt-reporting branches, the PHY's two included — see "The UFS controller's
   gates".
2. **Board DTS.** Must be authored from the format 1 ADT facts
   (`enchilada-facts/`, `scripts/make-enchilada-adt.py`) and the live device
   tree. The GPU wiring arrives from the SoC dtsi; the board file now also
   carries the Synaptics S3320 touch controller on QUP v3 SE12 (`i2c@a90000`)
   with its three pin states and the PM8998 rail it draws from, and the Samsung
   SOFEF00_M panel under `&dsi0` with the measured timings and command blobs,
   all copied from the live FDT/DTBO nodes. The four PM8998 LDOs the draft's
   nodes use are described as a per-PMIC container on `&rsc` — see "PM8998
   rails". Still missing: the UFS LUN table (absent from all 24 overlay
   entries, and now refused by `scripts/check-ufs.py`) and the PMI8998
   `lab`/`ibb` rails the panel would need if its supply table ever switched to
   `dsi_panel_pwr_supply`. The controller itself now has a host module
   (`package/Sdm845Ufs.c`, see "The UFS command path") that can bring the request
   list up, send one UIC command and submit one NOP OUT; it still has no LUN to
   name and does not enable the controller.
3. **Archive plan.** The draft `[kernel] archives` has 8 entries; the
   format 1 plan has 25 builders (storage bindings, boot progress, display,
   touch, CPU frequency, gauge, SMMU survey, …). `ARCHIVES.md` maps all 25 to
   `component:` / `port` / `drop` and lists what must happen first (two
   missing components, fifteen scripts to port). The defconfig that selects the
   link inputs was migrated verbatim and named sixteen archives nothing here
   builds; it is corrected, and `scripts/check-archives-linked.py` now fails on
   that class of defect — see "Measured: the defconfig link inputs".
4. **GPU cold start.** Ported in `package/`: `Sdm845Gmu.c` carries the SDM845
   constants, the 19-entry RSCC/PDC setup, the RSC wake-up
   (`GMU_RSCC_CONTROL_REQ = 1<<1` -> ACK bit1 -> `RSCC_SEQ_BUSY_DRV0 == 0`),
   `GMU_RPMH_CTRL |= 0x00000f11`, the 120-byte / 2-queue HFI table, the
   4/3/14/10 startup messages and the GPU/GMU OPP tables, and `Sdm845Gpucc.c`
   programs `gmu_clk_src` to 200 MHz (CFG `0x0602` off `GPLL0_OUT_MAIN_DIV`, the
   rate Linux's `a6xx_gmu_resume` picks; the 220 MHz / `hub_clk_src` figures in
   the earlier draft of this list were SM8550 ShengGmu numbers). What remains is
   the first device boot (and the Linux CI tree build). The two clock modules are
   no longer merely tested: `drivers/Adreno650/ShengGmuClock.h` votes them before
   the first GMU register write and refuses to start the GMU when the vote fails —
   see "Nothing voted the GPU clock".
5. **Host.** `unixnu` and the packaging path need macOS or glibc Linux.
   Windows can only run `scripts/porting-record.py check`; the build must be
   verified on the Linux CI runner.
6. **Display.** The board side is software-complete for a first light-up: the
   DISPCC MDP clocks (`Sdm845Dispcc.c`), the panel rail/VCI/POC/reset sequence
   (`Sdm845PanelPower.c`), the DSI0 link clock and PHY (`Sdm845DsiLink.c`) and the
   command transport that sends the panel's on/off blobs (`Sdm845DsiPanel.c`) all
   exist and are host-tested. What is missing is the kernel-side MDP/DSI host
   driver — the framebuffer path that writes the pixels the link now clocks —
   which is `archives` row 20 in `ARCHIVES.md` ("port: MDP/DSI driver") and the
   precondition `component:GopFramebuffer` names.

## Measured: `unixnu status` / `defconfig` on this draft

First run stopped at `unixnu: unknown component: Adreno650` — `components.py:selected()`
only reads the checkout's `components.toml`, and upstream `0251c95b` has no such
row (`docs/devices/alioth.md:454`: "The base catalog carries its entry because
the tool has no device-local catalog").

Resolved by the fork catalog: `../UniXNU-fmt2` is our UniXNU `0251c95b`
checkout with one added `[[component]] id = "Adreno650"` row (kind `driver`,
`path = drivers/Adreno650`, `build = ["build-adreno650.py"]`,
`outputs = ["build/adreno740/libAdreno740.a"]`, dependencies
`AdrenoPM4, AdrenoFirmware, ArmSmmu4K`, `build_stage = kernel`,
`legacy_name = NativeAdreno`). `[package] unixnu` now points at it.

Second run — **PASS** (`exit 0`), the draft resolves end to end:

```
device   ...\UniXNU-enchilada-fmt2 (enchilada)
config   none (run defconfig)
profile  arch  ...profiles\arch\arm64
profile  soc   ...\UniXNU-sdm845-common
profile  os    ...profiles\os\ipados-17.7.11-21H461
profile  device ...\UniXNU-enchilada-fmt2
component Adreno650  gpu      component ArmCpu         arm64
component ArmDTPlatform arm64 component DarwinBoot    firmware
component GopFramebuffer display component RamBlock  storage
component AdrenoFirmware gpu  component AdrenoPM4     gpu
component ArmSmmu4K controller component VerifiedRoot  storage
component XnuPrelink tool
patch 01..13 resolved (2 XnuPrelink ABI + 11 device rows)
driver Adreno650 device       (all other drivers base)
kit AdrenoFirmware/AdrenoPM4/ArmSmmu4K device; VerifiedRoot/XnuPrelink base
soc sdm845 local (feeds) pinned c2f383c2e45d (local checkout)
```

`unixnu defconfig enchilada_defconfig -D ...` also passes (`exit 0`, writes
`out/enchilada/ipados-17.7.11-21H461/enchilada/.config`).

Note: `kits/XnuPrelink` had to be cloned into the checkout (the tarball's
submodule dirs are empty); its pinned revision is `34c80648e10b`. The remaining
submodules are still empty — `unixnu fetch` will materialise them. The status
line above ended with `not reproducible: 1 local source(s)` for a long time; the
`sdm845` feed is a local checkout of a published commit and no longer reads that
way (see "The status line said the tree was not reproducible" below).

## Measured: porting record

The format 1 record was 991 KB and referenced the old tree's `evidence/`,
`scripts/` and `drivers/Native*` paths, and its `gpu` area mixed plain strings
into `evidence` — `porting-record.py check` crashed on the first string
(`AttributeError: 'str' object has no attribute 'get'`, line 99).

Rebuilt `porting.toml` as 13 areas for this tree (all required IDs present,
`Adreno650` covered by the gpu area, concrete fields everywhere). The record
now describes what this repository actually contains and marks the ported
stages as `planned` until a format-2 image boots.

```
$ python scripts/porting-record.py check --device work/UniXNU-enchilada-fmt2
enchilada: 13 structured areas checked
$ echo $?
0
```

## Measured: `unixnu tree` on Windows

`unixnu tree` now exits 0 on this host and assembles
`out/<device>/<profile>/<device>/tree` with `drivers/Adreno650`, the kit
directories, `patches/xnu`, `package`, `components.toml`, `.cache/firmware`,
`build` and the copied `scripts/`.

Windows refuses `os.symlink` without `SeCreateSymbolicLinkPrivilege` (WinError
1314). The device fork's framework checkout therefore falls back in
`scripts/unixnu/tree.py`: a directory junction for every module
(`_winapi.CreateJunction`, no administrator needed) and a hard link for
`components.toml`; edits to a module still take effect on the next build. The
`package` module appears at `kits/<kit>` as before, and
`scripts/unixnu/feeds.py` skips `git submodule` when the recorded entries are
already checked out — that command is a shell script, and this snapshot keeps
its former submodule directories as ordinary files.

`unixnu build` still needs the Linux runner: the XNU compile records, `dtc` and
the kernel toolchain are not on this host. The workflow in
`.github/workflows/format2.yml` does exactly that (status → defconfig → fetch →
tree → porting-record check); before that it compares `scripts/package.sh`
against the upstream template (it must stay byte-identical), before the network
steps it compiles the nineteen board GPU and display modules with the runner's clang
and runs their host tests (`test_sdm845gcc`, `test_sdm845gmuboardconfig`,
`test_sdm845gmufirmware`, `test_sdm845gpucc`, `test_sdm845dispcc`,
`test_sdm845panelpower`, `test_sdm845dsilink`, `test_sdm845dsipanel`,
`test_sdm845gpuattach`, `test_sdm845gpupath`,
`test_sdm845gmusmmu`, `test_sdm845gmu`, `test_sdm845gmuplatform`,
`test_sdm845gpuwindows`, `test_sdm845gpubringup`, `test_sdm845gpuprobe`);
the firmware test compiles the array the generator derives from
`firmware/a630_gmu.bin` first, which is why the generator runs at the top of that
step.

Those checks are not listed here any more. `scripts/run-checks.py` holds the
table and the workflow calls it twice: `--stage pre` for the eighteen checks that
need only this repository and the SoC layer (trees and contracts, the memory map,
the link inputs, the command blobs, the firmware image, the driver's weak globals
and the HFI wire facts), so a source regression fails before a fetch can mask it,
and `--stage post` for
`check-selected-config.py`, which reads the assembled `.config` written by
`Select the defconfig` and is given `--require-config` there, because an old
`.config` links the wrong archives without saying anything (see
`## The selected configuration`). A step of its own runs
`scripts/run-checks.py --verify-workflow`, which fails if a checker is ever spelled
out in the YAML again or if the stages drift out of the order the `.config` needs
(see `## One list of checks`). The workflow needs the fork and the SoC layer
published under the two repository names it names.

## One list of checks

Every checker in `scripts/` exists because one number is written down twice: the
OPP rows in the SoC device tree and in `package/Sdm845Gmu.c`, the panel's command
blobs in the board tree and in the host test, the firmware hash in the blob and in
the generated C, the six GPU windows in the attach header and in the tree, the
driver's weak globals and the definitions that answer them.  None of them needs a
compiler or `dtc`, so all of them run on Windows, and that is why they are the
repository's real test suite on this host.

They used to be run by a scratch script outside the repository while the workflow
listed them again, by hand, in twelve separate steps -- and the two lists had
already drifted: the local run called `check-selected-config.py` without
`--require-config`, the workflow with it.  `scripts/run-checks.py` is the single
list now.  `CHECKS` holds `(label, script, extra arguments, stages, needs the SoC
path)` and `FRAMEWORK_CHECKS` the two that live in the fork checkout, so
`--list` prints the table, `--stage` picks `pre`/`post`/`local`, and
`--require-config` turns a missing `.config` from a note into a failure.

`--verify-workflow` is the guard against the drift coming back.  It reads
`.github/workflows/format2.yml` and rejects any `python scripts/check-*.py` line
(generators are allowed: `gen-gmu-firmware.py` has to run before the host tests
compile, and `check-gmu-firmware.py` then proves the generated bytes), requires a
`python ... run-checks.py` invocation, and requires `--stage pre` to be scheduled
before `unixnu defconfig` and `--stage post` after it.  It matches command lines
rather than text, because the step comments name both commands too.  Five
mutations of the workflow fail it (`work/tmp/workflow_negatives.py`): a checker
spelled out by hand, every invocation replaced, the pre stage dropped, the pre
stage moved after the defconfig, and the post stage moved before it.

Measured on this host: eighty-one checks in the table, `all-checks False` over the
eighty-one rows the wrapper runs while `check-publishing.py` is red (the device
checkout carries commits `devices.toml` does not publish yet), and a workflow
whose hand-written `python scripts/...` lines are the two firmware generators and
the board test runner — every other step delegates to `scripts/run-checks.py`.

### The record is a claim about the tree

`porting.toml` is the artifact the goal names: thirteen areas, each carrying the
paths that hold the work, the procedure that measures it, the findings, and the
evidence rows with the result that was actually read off a run.  Nothing compiled
those sentences until `scripts/check-porting.py` existed, and by then three
drifts had happened.  The DSI command-blob check had been in the workflow table
since the table was introduced and appeared in **no** area.  `MIGRATION.md` said
"thirty-two checks" while the table ran thirty — the sentence had been edited
against the wrapper's *row* count, which includes the generator and the `unixnu`
steps, so it drifted every time a row was added.  And
`package/test_sdm845gmupplatform.c` was named for a module called
`Sdm845GmuPlatform.c`: a doubled letter nothing noticed because nothing checked
the mapping.

Four families of claim are now rules:

* **Shape** — `schema_version = 1`, a `[device]` name, unique area ids, exactly
  the twelve area keys, a status from `implemented`/`planned`/`partial`/`blocked`,
  no blank list entry, no repeated finding, and every evidence row with a `kind`
  from `source`/`command`/`measurement`, a `reference` and a `result`.
* **Coverage** — every `check-*.py` in the `scripts/run-checks.py` table must
  appear in some area's evidence, and no area may cite a checker the table does
  not run.  The second half is the one that catches a checker written, tried once
  and never wired; the first half is the one that catches a checker wired and
  never explained.
* **Counts** — `MIGRATION.md`'s spelled check count equals the table's length,
  `ARCHIVES.md`'s handwritten source count equals the `package/Sdm845*.c` list in
  `scripts/build-enchilada-gmu.py`, and its object count equals that list plus
  the generated image.  Every round of this port added one or the other, and each
  time a sentence two files away had to be remembered; here the memory is a rule.
* **Tests** — every compiled board source has `package/test_<source>.c`, so the
  name mapping cannot rot the way `test_sdm845gmupplatform.c` did.

Measured: `ok: porting.toml's 13 areas describe 140 paths and 77 evidence rows
that all resolve, cite every one of the 31 checks the workflow runs and nothing
it does not, and the prose counts agree with the tree (31 checks, 20 handwritten
board sources, 21 objects, 25 host tests)`.  Fifteen mutations under
`work/tmp/porting_negatives.py` exit 1 with their own sentence — a schema
version, a missing key, an unknown key, a duplicated id, an invented status, a
blank finding, a path that does not exist, an evidence file that does not exist,
an evidence kind outside the vocabulary, a cited checker the table does not run,
a checked script the record forgets, the three stale counts, and a board source
whose host test is missing — and the clean run passes before and after.

The limit is honest: the script sees only this checkout.  A reference that names
the SoC or the framework repository is prose to it, so a rename there still has
to be caught by the other checkers or by `unixnu porting-record`.

### Publish readiness is its own state

`scripts/check-publishing.py` answers a different question from the other
checkers: not "is the tree right" but "would `unixnu fetch` work on the day the
three draft repositories become public".  In draft mode it prints the value each
placeholder has to become and exits 0; with `--published` it refuses the
placeholders, a pin that is not 40 lowercase hex digits, a pin that contradicts
the checkout it came from, a `feeds.toml` URL that is neither a placeholder nor
`https://host/owner/name`, a local draft that is gone, a placeholder with no
fallback, a `REQUIRED_` token the substitution does not know, a catalog entry
whose `revision` is not the device `HEAD` or whose `repository` is not
`owner/name`, and a device repository with no `origin`.  Eleven mutations under
`work/tmp/publishing_negatives.py` fail it, and `PUBLISHING.md` is the order the
edits have to happen in — the SoC push, then the feed pin, then the device push,
then the catalog entry, then the flag.

The reason this is a check and not a paragraph: the two failures it prevents are
both silent.  A stale catalog `revision` installs the *previous* commit, and a
`local` fallback next to a real pin wins on the one machine that has the draft —
so the build that reproduces on the author's disk is not the build anybody else
gets.

#### A tree cannot name its own commit

The first three repositories are pushed (`keyfan/UniXNU-fmt2`,
`keyfan/UniXNU-sdm845-common`, `keyfan/UniXNU-enchilada-fmt2`, branch `main`),
and the feed now pins `ac5812bd59bf63a3696798ffc4b0666cd1ffc1de`.  Getting there
exposed a defect in the gate itself: `soc.toml` used to carry a
`source_revision` that `scripts/check-manifests.py` required to equal
`feeds.toml`'s `commit`.  A file cannot contain the hash of the commit that
contains it — the second commit changes the hash the first one recorded — so the
invariant had no satisfying state.  The SoC pin has always been the only thing
`unixnu fetch` resolves; `soc.toml` now names the repository and carries no
revision, and both checkers refuse a `source_revision` that reappears.  What they
do check is that the manifest and the feed name the same *repository*, which is
a fact the manifest can hold.

## Measured: the live device tree

The recovery kernel on this device exposes `/sys/firmware/fdt` (556,638 B) and
`/sys/firmware/devicetree/base`. Pulled to `work/tmp/live-fdt/enchilada-live.dtb`,
the tree is the generic base DTB (`model = "Qualcomm Technologies, Inc. SDM845
v2.1 MTP PVT"`, `qcom,board-id = <8 0 0x459b 16>`): `/proc/cmdline` says
`androidboot.dtb_idx=2` and `androidboot.dtbo_idx=9`, so the board-specific nodes
come from the `dtbo_a` partition (`/dev/block/sde18`, 8,388,608 B — a 24-entry
`0xd7b7ab1e` overlay table). Entry 9 (`entry09-0.dtb`, 213,168 B) is the active
overlay; the two files are not committed, the extraction scripts stay in
`work/tmp`.

What the merged tree gives the board DTS: the touch controller
(`/soc/i2c@a90000/synaptics-rmi-ts@20`, `"HWK,synaptics,s3320"`, IRQ on TLMM pin
125, reset on pin 99, `vdd_2v8` from `pm8998_l28`, 1080x2160), the UFS host/PHY
properties (`ufshc@1d84000` with `interrupts = <0x0 0x109 0x0>` — SPI 265 read as
hex, two lanes, nine clocks; `ufsphy_mem@1d87000` with `qcom,ufs-phy-qmp-v3`) and
— from the overlay — the display panel
(`qcom,mdss_dsi_samsung_sofef00_m_cmd`: 1080x2280 at 60 Hz, DSI command mode,
24 bpp, the 103-byte on-command and 18-byte off-command blobs, the 68x145 mm
active area and the three DSI pins on GPIO 6/25/26). What it still does not
provide: the UFS LUN table — all 24 overlay entries were scanned and none
carries a `qcom,lun` or `ufs-device` node, so the LUN layout lives in the vendor
kernel's own DTS. (The PM8998 rails are no longer in that list: the board file
describes the four the display and touch paths consume, taken from the overlay
and pinned by `scripts/check-regulators.py`.)

What has been taken from it so far, all `[LOCAL]`:

* `dts/enchilada.dts`: the touch controller node (`touchscreen@20` under
  `&i2c12`, `"HWK,synaptics,s3320"`/`"syna,rmi4-i2c"`, 15x30 electrodes, 3.0 V
  analog rail at 20 mA, 1080x2160 display and panel coordinates, reset on
  GPIO 99, falling-edge IRQ on GPIO 125), the three pin states under `&tlmm`
  (`ts_active` with drive-strength 16 and pull-up, `ts_int_suspend` and
  `ts_reset_suspend` with drive-strength 2 and pull-down) and a
  `regulator-fixed` 2.8 V rail named `vdd_touch_2v8` standing in for
  `pm8998_l28`.
* `dts/enchilada.dts`: the panel node (`panel@0` under `&dsi0`,
  `"samsung,sofef00-m"`/`"qcom,mdss-dsi-panel"`) carrying the measured timing
  block, the two command blobs byte for byte, the reset/POC/VCI pins and the
  `pmx_sde`/`pmx_sde_suspend` states under `&tlmm`.
* `dts/sdm845.dtsi` (SoC repository): `i2c12: i2c@a90000` as `"qcom,i2c-geni"`
  with `#address-cells = <1>`/`#size-cells = <0>`, and the UFS host/PHY
  interrupt, lane count, `reg-names = "phy_mem"` and `#phy-cells`.
  The vendor clock, DMA, interconnect and pinctrl phandles are left out
  deliberately beyond the `rpmhcc` reference: this draft has no `gpi` node and
  no interconnect bindings, and the bring-up never re-clocks the bus or the
  controller.
* `dts/sdm845.dtsi`: the display subsystem (`mdss: display-subsystem@ae00000`
  as `"qcom,sde-kms"` with its three register windows and the `apps_smmu`
  stream IDs `0x880`/`0xc80`, the `dsi0` controller, the `dsi0_phy` PHY, the
  `dsi0_pll` 10 nm PLL and `dispcc` at `0xaf00000`). The 150-odd vendor
  `qcom,sde-*` offset properties belong to the display driver's catalog. The
  clock cells that matter to this tree are spelled instead of omitted: `dispcc`
  carries its five reachable parents, `mdss` names the DPU list, `dsi0` the six
  display branches and `dsi0_phy` its own two cells (see `## Clock and
  power-domain cells`).

The panel data is checked, not transcribed on trust. Two host helpers read the
vendor blob back out of `entry09-0.dtb` and compare it with the board file:
`work/tmp/verify_panel_blobs.py` reports `ok on-command: 103 bytes identical to
the vendor blob` and `ok off-command: 18 bytes identical to the vendor blob`,
and `work/tmp/verify_panel_timings.py` reports `ok` for each of the fifteen
timing cells (framerate `0x3c`, width `0x438`, height `0x8e8`, hfp `0x70`, hbp
`0x24`, hpw `0x10`, h-sync-skew `0x0`, vbp `0xc`, vfp `0x24`, vpw `0x8`, the
four borders and h-sync-pulse `0x0`). Both exit 0. They stay in `work/tmp`
because they read a device dump that is not part of the repository; the DTS
carries the bytes they verified.

## Measured: `unixnu fetch`

`unixnu fetch` exits 0 on this host and writes `unixnu.lock`: every git source
resolves to a commit (xnu `d8b80295118e`, edk2 `cfb93724a06f`, and the
libplatform/libdispatch/libpthread/corecrypto-2023/AvailabilityVersions/
IOStorageFamily/mu_basecore family). The step clones into `out/feeds/`; on this
Windows account git's schannel backend cannot acquire credentials, so the run
used an OpenSSL backend and the local proxy from a workspace `HOME`
(`work/tmp/git-home`). `git submodule` inside mu_basecore (libfdt, mipisyst,
brotli, libspdm) is a shell script, so that one step needs the sandbox lifted on
this host; the Linux runner does it as part of the normal checkout.

The lock is committed: `status` shows every feed pinned. `sdm845` keeps a
`local = "../UniXNU-sdm845-common"` path beside its published git pin, so the
checkout stands in for the clone; `status` reports it as
`pinned <sha> (local checkout)` and the "not reproducible" line this section used
to quote is gone.

## Measured: the SoC contracts

`python scripts/check-opp-tables.py --soc ../UniXNU-sdm845-common` exits 0 and
prints `ok: 7 gpu rows and 1 gmu rows agree with package/Sdm845Gmu.c (1 higher
gmu row not used by the cold start)`. The check parses the two `opp-table`
nodes out of the SoC dtsi and the `gpu_hz`/`gpu_level`/`gmu_hz`/`gmu_level`
arrays out of `package/Sdm845Gmu.c`, then compares them row by row: the GPU
tables must be identical apart from the off row, the GMU startup rows must be a
subset because the cold start boots at 200 MHz while the device tree also
declares the 400 MHz row the upstream driver later asks for. A drifted level is
caught, not just a missing row: a copy with 596 MHz at level `0x100` makes the
script exit 1 with `gpu: 596000000 Hz starts at level 320, the device tree says
256`.

`python scripts/check-dts-phandles.py --soc ../UniXNU-sdm845-common` exits 0 and
prints `ok: 66 labels and 93 references resolve across .../dts/enchilada.dts,
.../dts/sdm845.dtsi`. The device tree is split across the two repositories and
neither host has `dtc`, so a `&label` the other file never defines would only
fail on a Linux build; the check resolves every reference against both files and
reports duplicate labels with both line numbers. A copy of the SoC dtsi with a
`<&no_such_node>` reference exits 1 with the file and the line. The board file
makes references of its own (`&tlmm`, `&i2c12`, `&rsc`, `&dsi0`, `&dsi0_phy`, the
six touch and DSI pin states and the SoC-side joins), so the check covers both
directions instead of only the SoC's. Most of the references the clock cells
added are the `&rpmhcc`/`&gcc`/`&gpucc`/`&dispcc`/`&dsi0_phy` parents; the four
PM8998 rails added the `&rsc` overlay and the `&vreg_*` supplies.

`python scripts/check-dts-structure.py` exits 0 and prints `ok: 2 device trees,
1041 lines, brackets and statements balanced`. It is the gate that replaces the
throwaway line filter this draft used earlier: a property value may span lines
(`<0x0 0x01d84000 0x0 0x2500>`, the 103-byte panel command list), so the
scanner accumulates text until a `;` with no `<`, `(` or `[` left open, tracks
braces as node delimiters and reports `unmatched '}'`, `unbalanced '<token>'`
and `statement is never terminated`. Five mutated copies under
`work/tmp/dts-neg` exit 1 — an unclosed brace, a dropped semicolon before a
node close, an unclosed `<`, an extra `}` and an unclosed `[` — while the
untouched copy still prints the ok line.

`python scripts/check-board-memory.py` exits 0 and prints `ok: the memory node
folds the live FDT's 2 banks (0x80000000+0xc0000000, 0x140000000+0xbd4a0000)
into 0x80000000+0x17d4a0000 (5.96 GiB), 21 reserved regions match the FDT with
343.3 MiB reserved, no overlap`. It parses the board `memory@` node and every
labelled `reg = <hi lo shi slo>` inside `reserved-memory`, then enforces the
rules the payload allocator depends on: the node is the fold of the two banks
the live FDT declares, `board.toml`'s `payload.dram_size` is that same fold,
each carve-out sits inside it, no two overlap, and every base and size is
4 KiB aligned. The GMU firmware window is additionally pinned to the measured
`0x8c415000+0x2000`, because the GPU cold start loads `a630_gmu.bin` from
there. The reserved map itself is pinned name by name: the FDT's 21 regions
with their bases and sizes live in the checker's `RESERVED` table, so a
carve-out that moves, grows, disappears or appears is named with both
numbers. Twelve mutations in `work/tmp/board_memory_negatives.py` exit 1: the
fold claiming 133 MiB more than the banks hold, `dram_size` disagreeing with
it, the node keeping the banks apart, a lost `device_type`, a region above the
second bank, an overlap, a misaligned base, a moved GPU window, the cdsp
carve-out growing by a MiB again, the mba carve-out shifting up a MiB, a
carve-out the FDT declares going missing, and a carve-out the FDT does not
declare appearing.

## Clock and power-domain cells

The SoC dtsi spells the clock tree as raw cells, because there is no
`dt-bindings` directory on either host's include path: `clocks = <&rpmhcc 0>,
<&gcc 21>, <&gcc 22>, <&dsi0_phy 0>, <&dsi0_phy 1>` is the DISPCC parent list,
and the meaning of each number lives only in the `clock-names` string beside it.
That is the same trade the OPP tables made, and it has the same failure mode: a
wrong cell is invisible until a kernel resolves it.

`python scripts/check-clock-cells.py --soc ../UniXNU-sdm845-common` exits 0 and
prints `ok: 10 clock consumers name 39 cells (39 parents, 38 ids checked against 4
controllers), 9 power domains (7 consumers pinned to the domain their node owns),
2 resets resolve in enchilada.dts, sdm845.dtsi`. It carries the Linux v6.6 binding headers by hand
(`qcom,gcc-sdm845.h`, `qcom,gpucc-sdm845.h`, `qcom,dispcc-sdm845.h`,
`qcom,rpmh.h`, and the GDSC/reset halves of the same files) and holds every
number to them: each parent's label must be a provider it knows, each id must be
a clock of that controller, every provider must declare the cell count its
consumers use, and each `power-domains` or `resets` id must be a domain or a
reset of the controller it names. `clock-names` must have one entry per parent —
a count, not a spelling check, because the names are the board's own words for
what it means to use that parent. The measurement covers ten consumers: the
`rpmhcc` node itself, `dispcc`, `gpucc`, `gmu`, `adreno_smmu`, `mdss`, `dsi0`,
`dsi0_phy`, `ufshc` and `ufsphy`. The `xo_board` parent is the odd one: a fixed clock
carries no cells, so it is one entry in `clock-names` with zero numbers, which is
why the checker reports both 39 parents and 38 ids.

The nodes the board already programs agree with the description rather than
duplicating it. `package/Sdm845Gcc.c` votes the six GPU branches including
`GCC_GPU_GPLL0_CLK_SRC` and `GCC_GPU_GPLL0_DIV_CLK_SRC`; `package/Sdm845Gpucc.c`
sets `gpu_clk_src` to the 200 MHz row off `GCC_GPU_GPLL0_DIV_CLK_SRC`;
`package/Sdm845GmuSmmu.c` installs the context bank under the Adreno SMMU whose
`bus`/`iface` parents are the two GCC GPU clocks; `package/Sdm845DsiLink.c`
programs the PHY PLL that feeds `dsi0_phy` cells 0 and 1. The device tree now
says the same thing in the language a kernel reads.

Nineteen mutations under `work/tmp/clock_cells_negatives.py` exit 1 and restore
the file byte for byte. The clock family: a GCC id nobody declares (`&gcc 23 is
not a clock of that controller`), a GMU clock left without its name (`4 clock
entries but 3 clock names`), a power domain the controller does not own (`&gpucc
5 is not a power domain of that controller`, and the second domain of a
two-domain node naming `&gpucc 2`), a reset id it does not own (`&gcc [15] is not
a reset of that controller`), a provider that forgets `#clock-cells` (`gpucc does
not declare #clock-cells = <1>`) and a parent label that does not exist
(`&rpmhcz is not a clock provider this check knows`). The RPMh family: the CX
cell naming a domain `rpmhpd` does not export (`9 is not a power domain of that
controller`), the same cell losing its domain number (`takes one power-domain
cell, the cell lists 0`), `rpmhpd` dropping `#power-domain-cells`, `rpmhpd`
pretending to export clocks, a consumer taking it under `clocks` (`&rpmhpd
exports power domains, not clocks`), a corner naming a level the binding does not
define (`opp-level 255 is not an RPMh corner`), two corners claiming one level,
a corner missing from the table and a corner entry without `opp-level`. The UFS
PHY family: its memory reference naming a gate GCC does not export (`&gcc 127 is
not a clock of that controller`), its aux gate losing its name (`2 clock entries
but 1 clock names`), its reset naming a line the controller does not own (`&ufshc
[1] is not a reset of that controller`) and the controller dropping
`#reset-cells` while the PHY still hangs its reset off it.

An id check can only say a domain exists on its controller, and `gcc` exports two
UFS GDSCs — `UFS_CARD_GDSC 2` and `UFS_PHY_GDSC 3` — so a tree that swapped them
would pass every rule above. The checker now also pins which node owns which
domain, from the lines upstream spells with the binding's names: `ufs_mem_hc`
takes `<&gcc UFS_PHY_GDSC>` (`sdm845.dtsi:2581`) and the QMP PHY declares no
`power-domains` at all, `gcc` takes `<&rpmhpd SDM845_CX>` (`:1183`), `mdss` takes
`<&dispcc MDSS_GDSC>` (`:4460`) beside the MDP's `<&rpmhpd SDM845_CX>` (`:4505`,
which this tree merges into one node), `mdss_dsi0` takes `<&rpmhpd SDM845_CX>`
(`:4382`), `adreno_smmu` takes `<&gpucc GPU_CX_GDSC>` (`:4860`) and `gmu` takes
both `<&gpucc GPU_CX_GDSC>` and `<&gpucc GPU_GX_GDSC>` (`:4881-4882`). The rule
also runs the other way: a consumer that takes a power domain the table does not
pin fails, so adding one to the tree means writing down which domain it may
have. Writing that table caught me: I had briefly "fixed" the controller to
`<&gcc 2>` and given the PHY `<&gcc 3>` on the theory that the PHY's own GDSC
belongs to the PHY, edited `scripts/check-ufs.py` to agree, and both were wrong —
upstream gives the controller the PHY domain, because the controller is what
drops it in and out. Both files were reverted; the table is the evidence that
the reverted state is the right one.

The UFS PHY's two gates are the newest cells and the smallest: upstream's
`ufs_phy` node takes `GCC_UFS_MEM_CLKREF_CLK` (128) and
`GCC_UFS_PHY_PHY_AUX_CLK` (134), and its reset is `<&ufshc 0>` — the controller's
own reset line, which is why `ufshc` carries `#reset-cells = <1>`. That made the
checker's second kind of "provider with no clocks" (`'ufshc': (None, {}, {}, {0:
…})`), and it took the measured count from nine consumers to ten.

`rpmhpd` used to be the absence this section apologized for. It is now the RPMh
power-domain provider upstream has at `sdm845.dtsi:5159-5207`: a child of the RSC
next to `rpmhcc`, `compatible = "qcom,sdm845-rpmhpd"`, `#power-domain-cells =
<1>`, and a ten-corner `operating-points-v2` table whose `opp-level`s are
`RPMH_REGULATOR_LEVEL_*` written as the numbers `qcom-rpmpd.h` gives them (16,
48, 64, 128, 192, 256, 320, 336, 384, 416) with upstream's labels kept, because a
`required-opps` cell names a corner by label. Nine domains hang off it (EBI 0, MX
1, MX_AO 2, CX 3, CX_AO 4, LMX 5, LCX 6, GFX 7, MSS 8), and `gcc` now carries
upstream's own `power-domains = <&rpmhpd 3>` — the CX corner the clock controller
runs in, written as the binding's `SDM845_CX`. The GPU is deliberately not a
consumer: `gpucc`'s two GDSCs are what the board's cold start votes, and
`&rpmhpd SDM845_GFX` would describe a domain nothing in this tree asks for.
Adding the provider needed one change to the checker rather than to the tree: a
provider in `PROVIDERS` may now export no clocks at all (`(None, {}, RPMHPD,
{})`), which it treats as "must not declare `#clock-cells`" and "must not appear
under any `clocks` property".

One thing is still deliberately absent. `dsi1`/`dp` do not exist in this draft,
so the four DISPCC parents they would add are left out; their absence is a true
statement about the tree, not an oversight.

## Interrupt specs

The interrupt properties have the same defect class as the clock cells: a specifier
is a run of numbers whose length is the *parent's* `#interrupt-cells`, and nothing
in a device tree checks the length.  The three controllers here disagree on purpose
-- the GIC takes 3 (`type`, `number`, `flags`), `mdss` takes 1, the TLMM GPIO bank
takes 2 (`gpio`, `flags`) -- so the same two numbers mean a different number of
interrupts depending on who reads them.

The measurement came from the device's own FDT again, and `python
scripts/check-interrupts.py --soc ../UniXNU-sdm845-common` now prints `ok: 11
interrupt consumers pass whole specifiers to their controllers (intc 3, mdss 1,
tlmm 2 cells), 3 controllers declare the count, and 10 measured line(s) match the
device's own FDT (gmu 304/305, gpu 300, mdss 83, ufshc 265, disp_rsc 129, rsc 5 =
hwirq 37, adreno_smmu 10 lines, dsi0 -> mdss 4, touch 125 -> tlmm)`.  What it pins,
all of it read out of `/soc/qcom,gmu` (304 `kgsl_hfi_irq`, 305 `kgsl_gmu_irq`),
`/soc/qcom,kgsl-3d0@5000000` (300), `/soc/qcom,mdss_mdp@ae00000` (83),
`/soc/qcom,ufshc` (265), `/soc/mailbox@179e0000` (5, the apps RSC),
`/soc/mailbox@af20000` (129, the display RSC), `/soc/qcom,kgsl-iommu` (ten lines:
229, 231, 364-371), the apps SMMU (65 lines starting at 65, the first one global)
and the touch node (125, off the GPIO bank).

Those numbers are **indices**, not interrupt ids: `arm-gic.h` defines `GIC_SPI` as
0 and `gic_irq_domain_translate()` in `irq-gic.c` adds 32 for an SPI and 16 for a
PPI, so 304 above is hwirq 336.  The checker's SPI range is 0..987 for that reason
(an index above 987 names a line above 1019), and the 265 line is the UFS's
`0x109` -- hex, read as a decimal 109 it collides with the apps SMMU's fourteenth
context bank, which is the defect below.

The checker found three things the tree had wrong, all inherited from the vendor
overlay that describes the same hardware:

`dsi0` passed **two** cells to a **one**-cell controller.  The vendor DTS itself
writes `interrupts = <0x4 0x0>` under `interrupt-parent = <&mdss_mdp>` while
declaring `#interrupt-cells = 0x1` on that controller, so the vendor kernel reads it
as *two* interrupts -- SPI 36 and SPI 32, the second one a phantom line nobody
requested -- and the driver only ever asks for the first.  Ours now says `<4>` and a
`[PORT]` comment records why the overlay's second number is not evidence.

The TLMM bank was not described as an interrupt controller at all: the SoC node had
`gpio-controller` and `#gpio-cells = <2>` but no `interrupt-controller` and no
`#interrupt-cells`, while the board's `touchscreen@20` hangs its interrupt off it
(`interrupt-parent = <&tlmm>; interrupts = <125 0x2008>;`).  A GPIO used as an
interrupt parent is normal on this SoC; the vendor FDT's `/soc/pinctrl@03400000`
declares both properties, and the two lines were simply missing here.

The UFS controller was on **the wrong line**: the FDT writes `interrupts = <0x0
0x109 0x0>` under `/soc/ufshc@1d84000`, and `0x109` is hex -- SPI **265**, which is
what upstream `sdm845.dtsi` spells as `<GIC_SPI 265 IRQ_TYPE_LEVEL_HIGH>`.  This tree
had been carrying the decimal reading of the same digits, 109, which is a line the
apps SMMU already reports: its 65-number list is 65, then 96..118, then 181..192,
then 315..343, so the fourteenth context bank sits exactly on 109.  Two devices
claiming one SPI would have the UFS controller and an SMMU context bank sharing a
handler; nothing checked it until the display RSC work made the same digit-reading
mistake in the checker itself.  `ufshc` now says `<0x0 265 0x4>` with a `[PORT]`
comment quoting the vendor's `0x109` and noting that the vendor's trigger 0 becomes
the level-high 4 the upstream binding asks for.

The checker resolves each specifier the way the kernel would: the node's own
`interrupt-parent` if it has one, otherwise the nearest ancestor that declares one,
otherwise the GIC (which is the root's `interrupt-parent` in the reference tree).
It then splits the specifiers by the parent's cell count and applies the GIC's own
rules to the numbers (`type` 0 or 1, SPI in 32..1020, PPI in 0..15, `flags` one of
0/1/4/8), requires `interrupt-names` to have one entry per specifier, and requires
every controller it knows to declare `interrupt-controller` plus its cell count.
Eighteen mutations under `work/tmp/interrupt_negatives.py` exit 1 and restore the
file byte for byte: the DSI controller back to two cells, its `interrupt-parent`
removed, each of the eight SPI indices moved by one (GMU, GPU, mdss, UFS, the
display RSC, the apps RSC, Adreno SMMU's first line, apps SMMU's global line), an
index past the binding's 987 range, the TLMM losing `#interrupt-cells`, the TLMM
losing `interrupt-controller`, a PPI index outside 0..15, a specifier losing its
flags cell, an `interrupt-names` list shorter than its specifier count, the touch
controller moved to the GIC, and the touch GPIO number moved.

## PM8998 rails

The touch controller and the panel were powered by a placeholder until this
round.  `dts/enchilada.dts` declared `vdd_touch: regulator-touch-2v8`, a
`regulator-fixed` at 3.008 V (`0x2de600`), and pointed the touch node's
`vdd_2v8-supply` at it, because the board had no PMIC node to point at.  The
panel was worse off: its `vddio-supply` did not exist at all, so the 1.8 V rail
the panel's own supply table declares lived only in a comment and in
`package/Sdm845PanelPower.c`'s `vddio_uv`.

The live FDT settles what those rails are.  Its PM8998 rails are vendor
containers, `/soc/rpmh-regulator-ldoNN` (`compatible = "qcom,rpmh-regulator"`,
`qcom,regulator-type = "pmic4-ldo"`, `qcom,resource-name = "ldoaNN"`,
`mboxes = <&apps_rsc 0>`, `qcom,supported-modes = <2 4>`,
`qcom,mode-threshold-currents = <0 1>`) with an active child `regulator-lNN`
carrying `regulator-name = "pm8998_lNN"`, `qcom,set = <3>`, the two voltages and
`qcom,init-mode = <2>`.  Four of them are the ones this draft's nodes consume:

| rail     | window (uV)        | consumer                          |
|----------|--------------------|-----------------------------------|
| `ldo1`   | 880000 / 880000    | `dsi0_phy`, `vdda-0p9`            |
| `ldo14`  | 1800000 / 1880000  | the panel, `vddio`                |
| `ldo26`  | 1200000 / 1200000  | `dsi0`, `vdda-1p2`                |
| `ldo28`  | 2856000 / 3008000  | `touchscreen@20`, `vdd_2v8`       |

`ldo14`'s floor is the panel supply table's 1.85 V entry; its ceiling is the
vendor's own written-out maximum, and the rail is voted inside that window.
`ldo28` is why the placeholder was close but wrong in kind: the touch node's
`synaptics,avdd-voltage` (3.008 V) is the rail's ceiling, not a fixed value.

The shape is upstream's, not the vendor's: one per-PMIC container
(`compatible = "qcom,pm8998-rpmh-regulators"`, `qcom,pmic-id = "a"`) hanging off
`&rsc`, children named by PMIC resource (`ldo1`, `ldo14`, ...) and therefore
carrying no `regulator-name`, because the driver derives the name from the PMIC
id and the child's node name.  Being a child of the RSC node is what gives the
container its mailbox client.  Three omissions are recorded in the tree's
comment: upstream's `vdd-*-supply` parent properties (their SMPS parents have no
node here, and a phandle to nothing does not compile), `regulator-initial-mode`
as the raw `RPMH_REGULATOR_MODE_HPM` (4) since there is no `dt-bindings` on
either include path, and the PMI8998 `lab`/`ibb` rails.  The last of those is now a
measured omission rather than an assumption: the bias regulators are not RPMh
resources at all, they are SPMI register windows --
`/soc/qcom,spmi@c440000/qcom,pmi8998@3/qpnp-labibb-regulator`
(`compatible = "qcom,qpnp-labibb-regulator"`) with `qcom,ibb@dc00`
(`reg = <0xdc00 0x100>`, `regulator-name = "ibb_reg"`, 4600000-6000000 µV) and the
matching `lab` node, and the vendor tree ships that block with `status = "disabled"`
because its own panel supply table (`dsi_panel_pwr_supply_no_labibb_2`) never lists
a bias rail.  The one bias rail RPMh does own -- `/soc/rpmh-regulator-bobb1`,
`regulator-name = "pmi8998_bob"`, 3312000-3600000 µV -- is consumed by nothing this
board describes.  The DSI PLL's `gdsc-supply` remains the DISPCC MDSS GDSC the SoC
node already declares; it is a power domain, not a rail.

`python scripts/check-regulators.py --soc ../UniXNU-sdm845-common` exits 0 and
prints `ok: 4 PM8998 rails hang off the RSC at 0x179e0000 (TCS 0x179e0d00) in
the binding's shape (ldo1 880000, ldo14 1800000-1880000, ldo26 1200000, ldo28
2856000-3008000), 4 supplies point at them, no fixed stand-in left in
enchilada.dts`.  It pins the RSC base against the device's mailbox node, the
container's compatible and PMIC id, each child's node name, label, window and
initial mode, the absence of the vendor-only properties and of `regulator-name`,
the four consumer supplies, and the absence of a `regulator-fixed` at any rail's
voltage.  Sixteen mutations in `work/tmp/regulators_negatives.py` exit 1, each
restoring the file byte for byte: the RSC back at upstream's `0x179c0000`, its
window shrunk, the container moved off the RSC, the wrong PMIC id, a vendor
`qcom,resource-name` reappearing, the container's `compatible` losing its PMIC
name, `ldo14`'s ceiling dropped to its floor, `ldo1`'s window drifting down, a
rail claiming a `regulator-name`, a rail dropping to low-power mode, a fifth
rail nothing consumes, `ldo26` removed, the panel losing its `vddio-supply`, the
touch rail pointing at the DSI core rail, the PHY's rail dropped, and a fixed
regulator standing in again.

### The RSC is at 0x179e0000, not 0x179c0000

The SoC dtsi had carried upstream's RSC address with a note that said it "must
be reconciled on hardware".  The device answers it: `/soc/mailbox@179e0000` is
`reg = <0x0 0x179e0000 0x0 0x100>, <0x0 0x179e0d00 0x0 0x3000>` -- a 0x100-byte
mailbox window plus the TCS block at **+0xd00**, which is exactly what the
format 1 payload's command line already said (`rpmhrsc=0x179e0000`,
`rpmhtcs=0x179e0d00`).  Upstream's `apps_rsc` sits 0x20000 lower, and a vote
written there would land in no register this chip decodes.  The node is now
`rsc: rsc@179e0000` with the 0x40000-byte window the block actually spans, and
the checker refuses to let the node name, the base, the size or the coverage of
the TCS window drift from the mailbox node's two ranges.

No package module writes through the RSC yet: the GMU cold start's votes go to
the GMU's own RSCC window at `0x506a000+0x23000`, not to RPMh.  The corrected
base is what the RPMh clock, power-domain and regulator providers this tree now
describes are addressed by, which is why it belongs to the same change as the
rails.

### The display path has its own RSC

The display subsystem does not vote through the apps RSC.  It has a second TCS
driver block of its own, and the FDT describes it as such:
`/soc/mailbox@af20000` carries `compatible = "qcom,tcs-drv"`,
`label = "display_rsc"`, `reg = <0x0 0xaf20000 0x0 0x100>, <0x0 0xaf21c00 0x0
0x3000>` (the same 0x100-byte mailbox plus a TCS block 0x1c00 above it),
`interrupts = <0x0 0x81 0x0>` (SPI 129), `#mbox-cells = <1>`, `qcom,drv-id = <0>`
and `qcom,tcs-config = <0 1 1 1 2 0 3 1>`.  The `qcom,sde_rscc@af20000` node next
to it is the display controller's client end (`compatible = "qcom,sde-rsc"`,
`mboxes = <&disp_rsc 0>`, `vdd-supply = <&mdss_core_gdsc>`); it also declares two
vendor QoS windows, `0xaf20000+0x1c44` and `0xaf30000+0x3fd4`, which the vendor
driver reads through `qcom,sde-rsc-version` and which are **not** described here --
they are the register block behind the mailbox, and nothing in this tree reads
them.  The SoC dtsi now has the mailbox node (`disp_rsc: mailbox@af20000`) with a
`[PORT]` comment recording all of the above, including why the QoS windows are
left out.

`python scripts/check-display-rsc.py --soc ../UniXNU-sdm845-common` exits 0 and
prints `ok: the display RSC mailbox at 0xaf20000 (TCS 0xaf21c00+0x3000, SPI 129,
tcs-config <0 1 1 1 2 0 3 1>) is described once, its two windows overlap no other
node, 0 mbox consumer(s), 81 SPI number(s) distinct in the two trees, no vendor
QoS property described`.  It pins the label, the compatible, both windows to the
byte, the interrupt, the cell count, the driver id and the TCS layout; it requires
the node's two windows not to overlap each other or any other node's, no two nodes
to claim the same SPI, any `mboxes` consumer to pass exactly one cell, and the
vendor-only markers (`qcom,sde-rsc`, `qcom,sde-rsc-version`,
`qcom,sde-dram-channels`, `qcom,msm-bus,`) to stay out of the shared layer.
Fourteen mutations under `work/tmp/display_rsc_negatives.py` exit 1 and restore
the file byte for byte: the mailbox moved to DISPCC's base, the TCS block slid
onto the mailbox window (its own two windows overlapping), the TCS block shrunk to
a page, the mailbox taking two cells, the driver id moved, a TCS layout starting
at 2, the SPI changed to one the display controller already reports (83), the
node naming the apps RSC's compatible, the label changed to `apps_rsc`, a second
node carrying the label, the node deleted, a vendor QoS property appearing in the
shared layer, and the display controller taking two mailbox cells from a
one-cell provider.

Nothing votes through the display RSC yet either: it is described so that the
display transport has a name, not because a package module writes to it.  The
distinction matters for the same reason as above -- RPMh and the display RSC are
two different mailboxes with two different interrupt lines, and a vote sent to the
wrong one is a silent no-op.

## The display path's corners

The display nodes named their clocks and their GDSC but not the voltage the
blocks run at.  Upstream splits the same silicon in two: the `mdss` wrapper sits
in DISPCC's MDSS GDSC (`sdm845.dtsi:4408`) and the MDP inside it sits in the RPMh
CX corner (`sdm845.dtsi:4505`).  This tree keeps one node, so `mdss` now carries
both cells in that order -- `<&dispcc 0>, <&rpmhpd 3>` -- and `dsi0`, which
upstream also puts in CX, carries `<&rpmhpd 3>`.  Until this round only the GDSC
was named, which would have let the MDP clock run with no voltage vote behind it;
nothing in a register dump would have shown the difference.

`python scripts/check-display-opps.py --soc ../UniXNU-sdm845-common` exits 0 and
prints `ok: the display path takes the RPMh CX corner (mdss <&dispcc 0>,
<&rpmhpd 3>; dsi0 <&rpmhpd 3>), its 4 MDP and 5 DSI operating points name corners
that exist (48/64/192/256 and 48/64/128/192/256), dsi0 links &dsi0_phy, 19 display
clock cells match the binding ids (gcc 20/21/22, dispcc 0/1/2/4/8/12/15/23,
rpmhcc 0), and the bring-up votes that corner from the MDP's rate before the first
clock gate (200 MHz -> SVS_L1, the 344 MHz row's corner)`.

Three things it holds:

* the two operating-point tables are the ones upstream publishes, row for row:
  the MDP's four points (19.2 MHz, 171,428,571, 344,000,000, 430,000,000 Hz) and
  the DSI controllers' five (19.2 MHz, 180,000,000, 275,000,000, 328,580,000,
  358,000,000 Hz).  Each row's `required-opps` has to name an `rpmhpd_opp_*` label
  that exists in the corner table above, and that label's `opp-level` has to be
  the binding's own number (48/64/128/192/256), so a row cannot quietly ask for a
  corner nobody declared.
* the power domains are the pair described above, and `dsi0` links
  `phys = <&dsi0_phy>` -- the controller gets its byte and pixel clocks from the
  PHY's PLL, so an unlinked PHY is a display that cannot start.
* every display clock is the *controller/id pair* the binding names, not merely
  a cell count that matches: `mdss` gcc-bus is `&gcc 20` (DISP AXI), its iface,
  bus, core and vsync are `&dispcc 0`, `1`, `12`, `23`; `dsi0`'s byte, byte_intf,
  pixel, core, iface and bus are `&dispcc 2`, `4`, `15`, `8`, `0`, `1`;
  `dsi0_phy` takes `&dispcc 0` and `&rpmhcc 0`; and `dispcc` takes the two GCC
  GPLL0 sources (`&gcc 21`, `&gcc 22`) plus the two DSI0 PHY PLL outputs
  (`&dsi0_phy 0`, `&dsi0_phy 1`).  A cell naming an existing but wrong branch --
  the escape clock where the core clock belongs, or the AHB gate where the AXI
  gate belongs -- is exactly the failure `check-clock-cells.py` cannot see,
  because both ids are real.

Twenty-five mutations under `work/tmp/display_opps_negatives.py` exit 1 and restore
the file byte for byte: `mdss` losing its CX cell, `mdss` taking the wrong CX id,
`mdss` pointing at the DSI table, `dsi0` losing the CX corner, `dsi0` losing its
PHY link, `dsi0` linking the PLL instead, `dsi0` losing its operating points, the
430 MHz MDP point deleted, the 344 MHz point asking for NOM, the 275 MHz DSI
point moved by a megahertz, a 500 MHz DSI point appearing, an MDP row naming a
corner the table lacks, the NOM corner level moved, the SVS corner label renamed,
`dsi0`'s byte clock moved to the source id `&dispcc 3`, its escape clock renamed
`core`, `mdss`'s AXI gate replaced by the AHB one, and the eight that guard the
vote itself: the bring-up losing the include, the plan losing the rate field, the
module voting a literal rate, the module accepting a vote with no rate, the module
naming a corner number, the clock gate running before the vote, the test voting a
rate the MDP never runs at, and the test forgetting the corner's completed bit.

### The first vote on this path

`Sdm845DisplayBringUp` now makes the request. Its plan carries an optional
`Sdm845CornerVote *corner` and the rate the MDP will run at, and the bring-up
votes before the first display clock gate -- a gate wants a live CX rail under it,
and the vote is invisible in any register dump afterwards.  With `corner == NULL`
the four stages run exactly as they did, so the vote is an addition rather than a
new dependency for a caller that has no command-DB window yet.

The rate, not a corner number, is what the plan carries, and that is the whole
point of the two OPP tables: a 200 MHz MDP clock is not one of the device tree's
four rows, and a rate rounds *up* to the next row, so 200 MHz lands on the 344 MHz
row whose corner is SVS_L1 (192).  A board that pasted "LOW_SVS" next to a 200 MHz
clock would be asking for less voltage than the row demands, and the failure for
that is a bus hang in a driver, not a register check.  The checker therefore
refuses a corner name in `Sdm845DisplayBringUp.c` and holds the test to the 200
MHz -> SVS_L1 pair, byte for byte in the TCS command words (`MSGID 0x00010108`,
`CMD_ADDR 0x00012c00`, `CMD_DATA 192`).

The stage is numbered *last* (`Sdm845DisplayStageCorner` = 4) although it runs
first, so that the four panel stages keep the bit positions a caller's log already
knows: `completed == 0xf` still means the clock tree, the link, the panel and the
command list, and `0x1f` adds the vote.  A vote failure returns
`Sdm845DisplayCornerError` with `stage == Corner` and touches no display register.

What is still missing on this path is the driver side: the bring-up now asks for a
corner, but nothing asks for a *rate* -- `Sdm845Dispcc` writes the 200 MHz row's
CFG value directly rather than going through a clock framework's OPP lookup, so
the rate the bring-up votes and the rate the clocks actually run at are the same
number only because both sides were written from the same table.  The
`assigned-clocks`/`assigned-clock-parents` pair upstream sets on `dsi0` is also
deliberately absent, because `package/Sdm845DsiLink.c` programs PLL0 and the CNM
mux itself and a second owner of that mux would fight it.

## The RSC transport

Everything the tree says about corners is a request. Nothing in the port had ever
made one: until this change no source in `package/` wrote an RPMh command, so the
provider above, the four rails and both display OPP tables were data a driver
would have had to interpret -- and on the silicon, a vote sent to the wrong
address is a write into a register that does not exist, which reads back as zero
and looks like success.

The transport is written from the driver's own table, not from the vendor's
silence. `drivers/soc/qcom/rpmh-rsc.c` keeps one register map per RSC version and
SDM845 reports major version 2, so the version-2.7 row applies: a TCS block is
`drv_base + qcom,tcs-offset`, each TCS is 672 bytes apart, each command slot is 20
bytes apart, and inside a slot the offsets are 0x30 MSGID, 0x34 ADDR, 0x38 DATA.
At the TCS level 0x00 is IRQ_ENABLE, 0x04 IRQ_STATUS, 0x08 IRQ_CLEAR, 0x14
CONTROL and 0x1C CMD_ENABLE. `__tcs_buffer_write()` fills a slot with MSGID, then
ADDR, then DATA and sets the slot's bit in CMD_ENABLE; `__tcs_set_trigger()` then
clears CONTROL's AMC trigger and its enable bit (writing and reading back until the
read matches), writes the enable bit, and finally writes enable plus trigger -- one
write, no read-back, because that is the write the hardware latches. The
completion is the TCS's own IRQ_STATUS bit; the handler clears CMD_ENABLE and
writes IRQ_CLEAR, and so does this module when the poll sees the bit.

`package/Sdm845Rsc.h` quotes the measured windows (`0x179e0000` + 0x100 for the DRV
block, `0x179e0d00` + 0x3000 for the TCS block), the twelve register offsets and
the two bits the sequence needs (`AMC_ENABLE` 1 << 16, `AMC_TRIGGER` 1 << 24, plus
`MSGID_LEN` 8, `MSGID_WRITE` 1 << 16, `MSGID_RESP_REQ` 1 << 8). Half of the
registers are named and only a third are used, on purpose: the table is quoted in
full so a reader can see which ones this module refuses to touch.
`package/Sdm845Rsc.c` exposes one function, `Sdm845RscWrite(config, tcs_id,
commands, count, wait_for_completion, result)`, and refuses everything it cannot do
honestly: a TCS outside the two active ones, more than sixteen commands, an address
above the 19-bit resource field, a missing callback, a zero budget, a TCS whose
CMD_ENABLE is already set (`Busy`), a CONTROL that will not latch
(`WriteNotLatched`) and a poll that runs out (`Timeout`, leaving the TCS alone
rather than clearing a vote it did not see complete). It never writes the DRV
window: the module holds `drv_base` only to derive the TCS base, and the checker
asserts no absolute `0x179e....` literal survives outside the configuration.

The tree's `rsc` node now spells the same geometry: both windows, `qcom,tcs-offset
= <0xd00>`, `qcom,drv-id = <2>`, `#mbox-cells = <1>` and the vendor's numeric
`qcom,tcs-config = <2 2 0 3 1 3 3 1>`, whose first pair is the two active TCSes
(upstream spells the same thing `<ACTIVE_TCS 2>, <SLEEP_TCS 3>, <WAKE_TCS 3>,
<CONTROL_TCS 1>`). Its interrupt is `interrupts = <0x0 5 0x4>;`.

That line was retracted once before it was right. This section used to argue that
the vendor's `<0x0 0x5 0x0>` was an "ADT SPI index" 32 below the GIC's interrupt
id, that `<GIC_SPI 5>` "compiles to 37 because `GIC_SPI` is 32", and that the whole
map (the GMU's 304, the GPU's 300, mdss's 83) sat 32 low and needed a sweep. The
two files that decide what a cell means say otherwise, both fetched v6.6 into
`work/tmp/gic/`:

    include/dt-bindings/interrupt-controller/arm-gic.h
    #define GIC_SPI 0
    #define GIC_PPI 1

    drivers/irqchip/irq-gic.c, gic_irq_domain_translate()
    case 0:  /* SPI */  *hwirq = fwspec->param[1] + 32;  break;
    case 1:  /* PPI */  *hwirq = fwspec->param[1] + 16;  break;

`GIC_SPI` is **zero**, not thirty-two: it names the specifier's *type*, and the
driver adds the offset itself. So `param[1]` is the SPI's zero-based index, 5 means
index 5, and the hardware line is 37. Every number this tree and the vendor overlay
carry is such an index -- 304 is hwirq 336, 300 is 332, 83 is 115 -- and they are
correct; there was never a sweep to make. The third cell is the trigger type, and
the vendor's `0x0` is `IRQ_TYPE_NONE`, which `gic_irq_domain_translate()` catches
with `WARN(*type == IRQ_TYPE_NONE, "HW irq %ld has invalid type\n", *hwirq)`; this
tree writes 4 (level high) exactly as upstream does.

One consequence is folded into `scripts/check-interrupts.py`: its SPI range rule
used to demand `32 <= number <= 1020`, which *enforced* the wrong reading, and now
demands `0 <= number <= 987` (an index above 987 would name a line above 1019).
Nothing reads the line today either way -- the module polls `IRQ_STATUS`.

`package/test_sdm845rsc.c` runs the sequence against a fake mailbox with two
windows, a 0x3000-byte TCS block and a 0x100-byte DRV block, logging every access so
the test can assert the sixteen accesses of a single write byte for byte, including
the three CONTROL writes with their read-backs and the final `CMD_ENABLE = 0` /
`IRQ_CLEAR = 1`. It pins the three derived addresses (`0x179E0D1C`, `0x179E0FB4`,
`0x179E0FFC`) so a geometry change cannot silently move them, counts the polls a
timeout takes, models a CONTROL that never latches and a completion that arrives
only on the fourth poll, and refuses thirteen bad calls without touching the bus.

`python scripts/check-rsc-vote.py` exits 0 with `ok: package/Sdm845Rsc.h's 12 TCS
registers, the 672/20 byte geometry and the 0x179e0000+0xd00 windows match the
driver's ver-2.7 table and the tree's rsc node (qcom,drv-id = 2, tcs-offset 0xd00,
tcs-config <2 2 0 3 1 3 3 1>, SPI index 5 = hwirq 37), and the test pins the three
derived addresses`. Twenty-two mutations under `work/tmp/rsc_vote_negatives.py`
exit 1: each of the twelve offsets moved one at a time (ADDR onto DATA's, STATUS onto
CLEAR's, RESP one word up), the TCS stride at 640, the command stride at 24,
`MSGID_WRITE` at bit 15, the AMC trigger at bit 20, `MSGID_LEN` at 9, the TCS offset
at 0xc00, the DRV base four kilobytes up, a third active TCS, the TCS window one
page short, the TCS window one page late, the DRV window down to a word, the RSC
node missing a whole window, `qcom,tcs-offset` disagreeing with its own ranges,
`qcom,drv-id` at 3, the active pair config at 3, the interrupt index at 6, the
interrupt flags at 0, the test's `0x179E0FB4` moved a byte, and the module
hard-coding the TCS base instead of deriving it.

The address a vote carries is not in the device tree. A dumped
`/soc/rpmh-regulator-ldoa14` names its resource (`qcom,resource-name = "ldoa14"`),
its mailbox (`mboxes = <&apps_rsc 0>`), the PMIC type and the mode thresholds, and
its active child carries `qcom,init-voltage` / `qcom,init-mode` / min / max -- but no
number for the register the command lands in. It comes from cmd-db, which the
bootloader fills: `pd->addr = cmd_db_read_addr(pd->res_name)` in
`drivers/pmdomain/qcom/rpmhpd.c`, and the SDM845 CX domain's `res_name` is
**`"cx.lvl"`**, not `"cx"`. That is why `Sdm845Rpmpd` takes the address as a
parameter at run time rather than baking one in, and why `check-rpmpd-vote.py`
refuses a module that invents a `0x` literal. The first caller is described in the
next section.

## The power-domain vote

`package/Sdm845Rpmpd.h` and `package/Sdm845Rpmpd.c` are the RPMh corner voter: the
first object in this repository that writes through the RSC transport. The shape
comes from `drivers/pmdomain/qcom/rpmhpd.c` (v6.6), quoted here because the
constants are the whole contract:

    rpmhpd_send_corner()
        struct tcs_cmd cmd = { .addr = pd->addr, .data = corner, };
        if (sync) rpmh_write(pd->dev, state, &cmd, 1);
        else      rpmh_write_async(pd->dev, state, &cmd, 1);

    rpmhpd_aggregate_corner()
        bool sync = (active_corner > pd->active_corner);
        active_corner = max(this_active_corner, peer_active_corner);

So one vote is one command: the corner in the data word, the caller's address in the
address word, and a response request only when the corner rises. The module keeps
`current_corner` (0 = off, the way Linux finds the domain) and sends
`command.wait = sync` with `Sdm845RscWrite(..., 1u, sync, ...)`. A descent is
asynchronous on hardware, but this transport has no interrupt handler, so it still
polls for the completion and reclaims the TCS slot: a vote that returns while its
TCS is busy would report success for a command that had not been accepted. The
header says so at the `sync` decision, and the test asserts that a descent is one
command with `0x00010008` (write, no response request) and one poll.

The rate table is the tree's `mdp_opp_table`, not a second source of truth: the
four rows are `19200000 -> min_svs`, `171428571 -> low_svs`, `344000000 -> svs_l1`,
`430000000 -> nom`, and `Sdm845RpmpdCornerForRate()` picks the smallest row that
covers a requested rate, clamps below the first row, and refuses anything above
430 MHz with `RateTooHigh` rather than rounding a display rate it cannot run.

`package/test_sdm845rpmpd.c` links the real transport against its own fake mailbox
and asserts the command words a single vote leaves behind: `CMD_MSGID` 0x00010108
(len 8, write, response request), `CMD_ADDR` 0x0002c000 (the caller's address), the
corner in `CMD_DATA`, the enable word reclaimed to zero, and the `IRQ_CLEAR` bit. It
also pins a descent (`0x00010008`, still one poll), the four rate rows, a rate above
430 MHz leaving the corner alone, a zero address refused as `NoAddress` rather than
written to the bus, an out-of-range address refused, a non-existent corner refused,
an unknown corner name refused, a completion that never arrives returning
`Transport` with the corner unchanged, and a write that fails mid-sequence.

`python scripts/check-rpmpd-vote.py` exits 0 with `ok: package/Sdm845Rpmpd.c's ten
corners are the tree's rpmhpd_opp_table (16/48/64/128/192/256/320/336/384/416), its
four MDP rates are the tree's mdp_opp_table rows (19200000->min_svs,
171428571->low_svs, 344000000->svs_l1, 430000000->nom), and one vote is one
Sdm845RscWrite() carrying the corner as data and the caller's address`. Fourteen
mutations under `work/tmp/rpmpd_vote_negatives.py` exit 1: the header's NOM level at
255, a module corner renamed `svs_l0`, an MDP rate moved to `345000000`, an MDP row
asking for `svs` where the tree asks `svs_l1`, a corner row deleted (nine of ten),
`command.data = corner + 1u`, the sync comparison flipped to `<`, a second
`Sdm845RscWrite` call, an invented address literal, the resource id shortened to
`"cx"`, the tree's NOM level at 255, the tree's top row asking for `svs_l1`, and the
tree's `opp-430000000` renamed `opp-431000000`. The checker scans only the
`mdp_opp_table` block for the rate rows: a file-wide regex also reads the five
`dsi_opp_table` rows and then reports nine of them as extra.

The address the voter needs is a firmware value (see `## The command DB`), and since
the display bring-up took the vote (`### The first vote on this path`) the port has
one caller that walks table -> voter -> TCS end to end.
The GPU path is unaffected: its cold-start votes go through the GMU's own RSCC
window at `0x506a000 + 0x23000`, which is a different block entirely.

## The command DB

A vote's address is not in the device tree. `rpmhpd.c` obtains it with
`pd->addr = cmd_db_read_addr(pd->res_name)`, and SDM845's CX domain is declared
`static struct rpmhpd cx_w_mx_parent = { .pd = { .name = "cx" }, .peer = &cx_ao_w_mx_parent, .parent = &mx.pd, .res_name = "cx.lvl", };`, so
the identifier a vote needs is `"cx.lvl"`. The tree's own `qcom,cmd-db` node
cannot supply the address either: on this device it reads

    qcom,cmd-db@861e0000 {
        compatible = "qcom,cmd-db";
        reg = <0xc3f000c 0x8>;
    };

`/soc` declares `#address-cells = <1>` and `#size-cells = <1>`, so that is one
address and an eight-byte length — the header alone is 144 bytes. The node name's
`0x861e0000` falls inside the board's `removed_region` (`0x85fc0000 + 0x4b40000`,
declared in `dts/enchilada.dts`), so the table lives in memory the vendor kernel
hides from itself and the bootloader hands over the base and size. Nothing else in
the FDT names `0x861e0000`.

`drivers/soc/qcom/cmd-db.c` (v6.6) is therefore not an RPMh round trip:
`cmd_db_dev_probe()` looks the region up as reserved memory and `memremap()`s it.
The layout is `struct entry_header { u8 id[8]; __le32 priority[2]; __le32 addr;
__le16 len; __le16 offset; }` (24 bytes), `struct rsc_hdr { __le16 slv_id,
header_offset, data_offset, cnt, version; __le16 reserved[3]; }` (16 bytes), and
`struct cmd_db_header { __le32 version; u8 magic[4]; struct rsc_hdr header[8];
__le32 checksum; __le32 reserved; u8 data[]; }` (144 bytes) with
`CMD_DB_MAGIC[] = { 0xdb, 0x30, 0x03, 0x0c }` and `MAX_SLV_ID 8`. A query is
`strncpy`'d into an 8-byte buffer and compared over all eight bytes, which is why
`package/Sdm845CmdDb.c` refuses a query longer than eight rather than truncating
it: `"cxlvl"` and `"cx.lvl"` pad to the same bytes, and two keys that alias would
be worse than a refusal.

The reader takes the window as a parameter — `base`, `size`, a one-callback
`Sdm845CmdDbIo` — and never hard-codes an address, because the address is data the
payload receives, not a constant the port can claim. `Sdm845CmdDbAttach()` walks
the slave headers until the terminator, `Sdm845CmdDbLookup()` matches an eight-byte
key and reports the command address, `Sdm845CmdDbLookupAddress()` treats a stored
zero as `IdNotFound`, and `Sdm845CmdDbReadAux()` copies the per-command payload
from `data_offset` past the 144-byte header. Checksum verification, a write path
and the `strncpy` aliasing are the three deliberate omissions, all recorded in the
header comment.

`package/test_sdm845cmddb.c` builds a table byte for byte in a 4 KiB region at
`0x861e0000`: slave 0 is BCM (id 5) with `"cx.lvl"` → `0x00012C00` and
`"ebi.lvl"` → `0x00013C00`, slave 1 is VRM (id 4) with `"ldoa14"` → `0x0002C100`
and four auxiliary bytes, slave 2 is zeroed as the terminator. It then checks the
attach counts, three hits, the auxiliary copy, nine misses (`"cx"`, `"cxlvl"`,
`"CX.LVL"`, `"ldoa140"`, a nine-character key, an empty key, null arguments), a
region shorter than a header, a zero-length region, a slave id past `MAX_SLV_ID`, a
wrong magic, an auxiliary offset past the window, a stored zero address, four I/O
failures inside the walk, and every status name.

`python scripts/check-cmddb.py` exits 0 with `ok: package/Sdm845CmdDb.h's magic
db 30 03 0c, 144-byte header, 24-byte entries and 8 slaves are
drivers/soc/qcom/cmd-db.c's, the table is a caller-supplied window (the live FDT's
qcom,cmd-db@861e0000 sits inside the board's removed@85fc0000 carve-out), and
nothing in the module hard-codes a base`. Thirteen mutations under
`work/tmp/cmddb_negatives.py` exit 1: the magic's last byte, the entry size, the
slave-header size, the header size, the slave count, the slave shift, the minimum
region (removed), an invented base literal in the module, the read-path guard
replaced by `if (0)`, the header comment's "bootloader" reworded, the carve-out
shrunk so the table falls outside it, the node-address sentence removed, and
`"ldoa14"` renamed. Two prove the checker rather than the module: a `range_ok(`
call moved out of the read path no longer satisfies the guard rule, and a bare
string no longer satisfies the test's entry rule.

### The chain, joined

`package/Sdm845CornerVote.c` is the caller the previous three rounds lacked: it
attaches to the table, resolves `"cx.lvl"`, initialises the voter with the address
it found, and turns a rate into a vote. Three pieces of the design are worth
stating because they are the places a chain usually breaks:

- **The reader is used as a reader.** `Sdm845CmdDbLookupAddress()` collapses two
  different facts into `IdNotFound`: a table that never listed the rail, and a
  table that listed it with a zero. The chain calls `Sdm845CmdDbLookup()` and
  checks the entry itself, so a zero address surfaces as `NoRail` while
  `db_status` still records what the table said.
- **The address is never spelled.** The module holds no `0x` literal of four
  digits or more — `check-corner-vote.py` refuses one — so the only way a vote can
  reach a wrong register is if the table's entry is wrong, which is a fact about
  the firmware, not about this code.
- **The three failures stay distinct.** `CommandDb` means the table would not
  read (bad magic, a window smaller than 144 bytes, a walk off the end) and
  nothing was written; `NoRail` means the table read but had no usable address;
  `Transport` means the command was built and the TCS refused it, which is the
  only one that can leave a slot half-written. The header's comment states that
  contract and the checker requires the sentences.

`package/test_sdm845cornervote.c` builds the firmware table byte for byte in a
4 KiB window at `0x861e0000` (one BCM slave, `"cx.lvl"` → `0x00012C00`, and
`"ebi.lvl"`) and a TCS window at `0x179e0d00`, then asserts the words the
transport left: for 430 MHz a message id of `0x00010108`, the table's address in
`CMD_ADDR`, `0x00000100` in `CMD_DATA`, `CMD_ENABLE` reclaimed to zero and
`IRQ_CLEAR` set; for a descent to 19.2 MHz a message id of `0x00010008` with the
same reclaim and one poll. It also covers a missing rail, a zero address, a bad
magic, a 143-byte window (refused before a single read), an I/O failure inside
the walk, a rate above 430 MHz, twelve argument refusals, a transport that fails
mid-sequence (leaving `current_corner` where it was) and every status name.

`python scripts/check-corner-vote.py` exits 0 with `ok:
package/Sdm845CornerVote.c resolves the CX rail through Sdm845CmdDb (id "cx.lvl",
no literal address), hands that address to Sdm845Rpmpd, and its test pins the
command words end to end (MSGID 0x00010108 / ADDR 0x00012c00 / DATA 0x00000100,
descent MSGID 0x00010008)`. Twelve mutations under
`work/tmp/corner_vote_negatives.py` exit 1: the header's `NoRail` sentence
reworded, `cmd_db_read_addr` removed from it, the caller switched to
`LookupAddress()` (the checker names the mistake), `"cx.lvl"` spelled by hand, an
invented `address = 0x00012C00u`, the `NoAddress` branch returning `Transport`,
the pinned rail address one byte off, the ascent message id losing its response
bit, the descent claiming one, the data word naming `NOM_L1`, the test dropping
its bad-magic case, and the build script dropping the object.

What is still missing is a *payload* that can read the region the bootloader
advertises and then call `Sdm845CornerVoteRate()` from
`Sdm845DisplayBringUp`. The chain is now one function call away instead of three
modules apart.

## The UFS block

Storage is the next path after the GPU and the panel, and measuring it before
writing a host driver found two gaps in the device tree that no earlier check
could see, because nothing had compared the UFS nodes against the binding
clock by clock and stream by stream.

Three windows, all from the device's own FDT:

| node | window | what the FDT also says |
|---|---|---|
| `ufshc: ufs@1d84000` | `0x1d84000+0x2500` | SPI `0x109` (= 265), 2 lanes, nine clocks, `resets = <&clock_gcc 0xe>`, `vdd-hba`/`vcc`/`vccq2`/`vddp-ref-clk` rails |
| `ufsphy: phy@1d87000` | `0x1d87000+0xda8` | `reg-names = "phy_mem"`, `#phy-cells = <0>`, 2 lanes, three clocks, `vdda-phy`/`vdda-pll` rails |
| `ufs_ice: ufsice@1d90000` | `0x1d90000+0x8000` | `qcom,instance-type = "ufs"`, `vdd-hba-supply` at the PHY GDSC, four clocks |

**The controller had no SMMU stream.** Upstream `sdm845.dtsi:2587` gives it
`iommus = <&apps_smmu 0x100 0xf>`. This tree had every other SMMU consumer —
`mdss` at `0x880`/`0xc80`, `gmu` at 5, `gpu` at 0 — and not the controller
itself, so the UFS DMA had no translation: a UTRL/UTRD pair the AP writes would
reach the device with a physical address, and the controller's own reads would be
rejected the moment the SMMU was programmed for another stream. `ufshc` now
carries the stream and `scripts/check-ufs.py` pins index `0x100` and mask `0xf`.

**The vendor's clock cells are vendor-indexed.** The overlay gives the
controller `core_clk = <&gcc 0xb1>` — 177 — where
`include/dt-bindings/clock/qcom,gcc-sdm845.h` calls `GCC_UFS_PHY_AXI_CLK` **130**,
and its whole controller list reads 177/183/137/179/181 against upstream's
130/2/129/139. The vendor numbers its own clock tree, so a cell can never be
copied out of the overlay; only the *names* travel, and each name has to be
translated by hand. That is why the ICE node carries no clocks at all: the
vendor gives it `<&gcc 138 136 137 140>` (its `core_clk`/`bus_clk`/`iface_clk`/
`ice_core_clk`), upstream has no ICE node to copy from, and guessing one id would
bind a clock that does not exist. The node keeps its window and its GDSC
(`power-domains = <&gcc 3>`, the `vdd-hba-supply` the vendor points at) and the
comment says the clocks are deferred until a name translates cleanly.

The nine controller clocks and the PHY's two (`ref` 128, `ref_aux` 134) were
already right, which is worth recording: the earlier rounds had translated those
by hand from the binding and the cells agree.

`python scripts/check-ufs.py` exits 0 with `ok: the UFS controller
(0x1d84000+0x2500, SPI 265, stream 0x100/0xf, BCR 14, UFS_PHY_GDSC 3) names the
binding's nine clocks, the QMP PHY (0x1d87000+0xda8) takes its two gates and the
controller's own reset, and the ICE window (0x1d90000+0x8000) is described once
with no vendor-numbered cell and no LUN table`. Eighteen mutations under
`work/tmp/ufs_negatives.py` exit 1: the window growing a second group, the window
moving 4 KiB, the node name disagreeing with its window, the interrupt losing a
line, the link narrowing to one lane, the stream disappearing again, the stream
index moving, the mask narrowing, the block reset moving one id, the power domain
moving, a controller clock id one off, a vendor-numbered cell pasted in, a clock
name renamed, the PHY taking a cell it does not have, the PHY's reset naming a
line the controller does not own, the ICE window gaining vendor clocks, the ICE
window losing its power domain, and a `qcom,lun` table appearing out of nowhere.

The LUN table stays missing on purpose: all 24 overlay entries were searched and
none carries `qcom,lun` or a `ufs-device` node, so the storage layout lives in
the vendor kernel, not in anything this board can read. When a payload needs a
root filesystem it will have to be told the layout by other means.

## The UFS controller's gates

The UFS node names nine clocks on the controller and two on the PHY, and until
this round nothing in the port voted any of them. That is the same failure the
GPU clock had: a register write to a gated branch does not fault on this part,
it is dropped, and the first symptom is a controller that never answers rather
than a bus error.

`package/Sdm845UfsPower.c` enables what the GCC can report on, from the offsets
Linux's `drivers/clk/qcom/gcc-sdm845.c` uses for this SoC:

| gate | register | why it is here |
| --- | --- | --- |
| UFS PHY GDSCR | `0x77004` | the PHY's power domain; `PWR_ON` is bit 31, `SW_COLLAPSE` bit 0 |
| `gcc_ufs_phy_ahb_clk` | `0x77010` | the controller's AHB slave |
| `gcc_ufs_phy_axi_clk` | `0x7700c` | the controller's AXI master |
| `gcc_aggre_ufs_phy_axi_clk` | `0x82024` | the NoC-side AXI path |
| `gcc_ufs_phy_unipro_core_clk` | `0x77054` | UniPro core |
| `gcc_ufs_phy_ice_core_clk` | `0x77058` | inline crypto engine |
| `gcc_ufs_mem_clkref_clk` | `0x8c000` | PHY memory reference |
| `gcc_ufs_phy_phy_aux_clk` | `0x7708c` | PHY auxiliary clock |

Every one of them is `BRANCH_HALT`: enable bit 0, halt (clock-off) bit 31 of the
same register, and the module polls that bit with a 200 × 10 µs budget. The
order is the PHY domain first, then the branches — a branch inside a collapsed
domain never reports on — and a GDSC that does not report on is a
`StateMismatch`, not a warning.

Three more gates are documented and deliberately not voted: the TX symbol-0
(`0x77014`), RX symbol-0 (`0x77018`) and RX symbol-1 (`0x770a8`) clocks are
`BRANCH_HALT_SKIP` in the driver, because there is no halt bit to wait on, and
the QMP PHY starts the lane that needs them. Claiming that hand-off from this
module would be a claim it cannot verify.

`scripts/check-ufs-power.py` holds the offsets, the order, the halt poll, the
block reset and the three unvoted gates; `work/tmp/ufs_power_negatives.py` has
eighteen mutations for it (a gate moved onto the TX symbol register, the power-on
bit changed, the budget halved, the halt-skip reason deleted, the block-reset
address moved, the reset explanation deleted, a symbol gate voted, two branches
swapped, an enable write with no read before it, a branch that stops waiting, a
collapsed domain accepted, a deassert that writes without reading, a deassert
that writes the bit back, a deassert without a read-back, a power-up that never
deasserts, a pinned write count, a stuck reset that stops being pinned, and an
idempotence pin that disappears) and each one is caught.

The controller also has a block reset, `gcc_ufs_phy_bcr` at `0x77000`, bit 0.
`drivers/clk/qcom/reset.c` defines `qcom_reset_assert()` as setting that bit and
`qcom_reset_deassert()` as clearing it, and nothing in this port had ever
deasserted it — every register read could have been to a block held in reset.
The module now reads the register, clears the bit if it is set, reads it back,
and returns `StateMismatch` if it did not take; the deassert happens after the
AHB branch reports on, because a reset write on a gated block is dropped like
any other.

## The UFS command path

`package/Sdm845Ufs.c` is the first code in this port that talks to a controller
this board actually has on a bus this board actually shares, and it does four
things: it turns the controller on the way `ufshcd_hba_execute_hce()` does, it
brings the host controller's request list up, it sends one UIC command and reads
its answer, and it submits one NOP OUT through the ring and reads the response
UPIU. Nothing above that: no interrupt handler (every wait is a poll with a
budget), no task management, no PRDT, no crypto engine.

Six facts from `ufshcd.c` shape it, and each one is a way to write a driver that
looks right and never completes:

- **CAP holds the slot count minus one.** `ufshcd_init()` computes
  `hba->nutrs = (hba->capabilities & MASK_TRANSFER_REQUESTS_SLOTS) + 1;`
  This module's first version read the field as a count, so a controller
  reporting 32 slots (`0x1f`) would have been refused as a one-slot part. The
  host test is what exposed it, because its fake declares 32 slots and the
  module said `Argument`.
- **The UIC handshake is two polls, not one.** `ufshcd_ready_for_uic_cmd()`
  waits for `UIC_COMMAND_READY` in HCS, `ufshcd_dispatch_uic_cmd()` writes
  ARG1, ARG2, ARG3 and then the opcode, and `ufshcd_wait_for_uic_cmd()` polls
  `IS.UIC_COMMAND_COMPLETE` and returns `argument2 & 0xff`. A DME GET puts its
  result in ARG3; a DME SET puts the attribute-set selector in ARG2 and the
  value in ARG3.
- **A completion bit is not a success bit.** The module polls with
  `completion | fatal_mask` and checks the fatal bits before accepting the
  completion. Its own fatal mask was wrong at first — `0x10604` includes
  `0x400`, the UIC completion bit itself, so every UIC command "failed" after
  succeeding. The mask is now `0x70804`: `UIC_ERROR 0x4`, `DEVICE_FATAL 0x800`,
  `CONTROLLER_FATAL 0x10000`, `SYSTEM_BUS_FATAL 0x20000`, `CRYPTO_FATAL
  0x40000`, and never a completion bit. `check-ufs-host.py` refuses a mask that
  either swallows a completion or forgets a fatal.
- **The request descriptor is a byte layout, not a struct.** The control byte is
  `interrupt:1 | data_direction:2 | command_type:4` and the module writes
  `0x11` (interrupt, no data, UFS storage type); OCS starts at `0xF`
  (`OCS_INVALID_COMMAND_STATUS`) so a descriptor nobody completed cannot be read
  as a success; the command descriptor address sits at +16 as a little-endian
  u64; the response UPIU length and offset are the *dword* offset `512 >> 2` and
  the PRDT length/offset are `0` and `1024 >> 2`.
- **The doorbell is the slot, not the queue.** `ufshcd_send_command()` writes
  `1 << task_tag` to `REG_UTRL_DOORBELL`; a driver that writes `1` for every
  command only ever uses slot 0.
- **The response is a UPIU, not a status word.** A NOP OUT is answered with
  transaction code `0x20` (`NOP_IN`); the module requires that plus
  `response = 0` and `status = 0`, and reports `BadResponse` otherwise.

**HCE is one function's business, and it is not `Init`.** The first version of
this module refused to write `REG_CONTROLLER_ENABLE` at all on the theory that
the controller's start-up belonged to whoever owned the PHY; the honest answer is
narrower: *only* `Sdm845UfsStartController()` writes it, and everything else
checks bits someone else set. The sequence is the driver's, from
`ufshcd_hba_execute_hce()`: if HCE is already high the controller is first
*stopped* (`ufshcd_hba_stop()` writes 0 and waits ten times of 1 µs for the bit
to drop), then HCE is written, then `hba_enable_delay_us` — **1000 µs**, ±100 —
is spent before the first read-back, because reading too early sees the bit the
write just set rather than the end of the controller's own firmware start-up.
After that the bit is read up to **fifty** times; on exhaustion the driver
restarts the whole sequence up to three times, and this module reports `NotReady`
and lets its caller do that.

**Link startup is one unargumented UIC command plus two checks.** From
`ufshcd_link_startup()`: send `UIC_CMD_DME_LINK_STARTUP` (0x16), and once that
completes ask HCS whether the interconnect layer found a device — a missing
device is `-ENXIO` there, no retry, and `Sdm845UfsNoDevice` here. On success the
driver reads `REG_UIC_ERROR_CODE_PHY_ADAPTER_LAYER` (0x38) **once** to clear the
phy-adapter-layer error the line reset inside link startup leaves behind; skipping
that read leaves a stale error for the next UIC command to trip over. A UIC
command that fails or times out is retried `DME_LINKSTARTUP_RETRIES` (3) times,
and each retry starts with a fresh `ufshcd_hba_enable()` — one attempt plus three
restarts, which is what the host test counts.

**One READ(10), and the reason it is worth five hundred lines of test.** A NOP OUT
proves that a slot, a descriptor and a response header can be written and read
back; it says nothing about the transfer path, because no bytes move. The read is
the first request that makes the controller touch memory this payload owns, and
the two mistakes it can make are silent ones:

- **The PRDT's data byte count is zero based.** `ufshcd_sgl_to_prdt()` writes
  `cpu_to_le32(len - 1)`, and the spec's comment on the field is "a value of '3'
  indicates 4 bytes". A driver that writes `len` transfers one byte too many on
  every descriptor, and the last byte of each transfer lands one past the buffer
  it was given. The host test therefore pins
  `le32_at(prdt, SDM845_UFS_PRDT_SIZE) == 8 * SDM845_UFS_SECTOR_SIZE - 1`.
- **The PRDT length counts entries, the UPIU length counts bytes.**
  `prd_table_length` is `cpu_to_le16(sg_entries)`; a driver that copies the dword
  count from the descriptor-offset convention transfers four times the descriptors
  it built.

The UPIU's own numbers are **big endian** while the descriptor's are little endian,
which is why the module has `put16_be`/`put32_be` next to `put16`/`put32` and the
test reads the same bytes back with `be32_at` and `le32_at` respectively. The read
also carries the CDB, not just the length: `0x28` at `UPIU_CDB_OFFSET`, the LBA
big-endian at `+2`, the sector count big-endian at `+7`. And the response reports a
*residual*: a short transfer is a real answer, not an error, so the module returns
`Sdm845UfsShortTransfer` with `result->residual` set rather than the driver's
warning-and-continue.

**One QUERY READ_DESC, and the reason the answer is not where a first guess puts
it.** The read asks the controller to move bytes into a buffer the caller named; the
query asks the *device* a question, and the answer comes back inside the response
UPIU itself. `ufshcd_copy_query_response()` computes `descp = (u8
*)lrbp->ucd_rsp_ptr + GENERAL_UPIU_REQUEST_SIZE` — that is response byte **32**, not
the request descriptor, not the PRDT. A module that looks for the descriptor at the
PRDT address reads the UPIU's own header bytes back as a descriptor, and every field
it reports is a plausible-looking number that means nothing. The host test therefore
pins the copy at `response[SDM845_UFS_QUERY_RESPONSE_OFFSET + offset]` and the
fabricated answer writes the descriptor at the same offset, so the two cannot agree
by accident.

Three more facts the query cost:

- **`data_segment_length` is zero for every opcode but WRITE_DESC.**
  `ufshcd_prepare_utp_query_req_upiu()` writes it only in the write case. The answer
  *does* set it, and it is the only length the response carries, so the module reads
  the answer's length from `response[10] << 8 | response[11]` and holds it to
  `QUERY_DESC_MIN_SIZE` (2) and `QUERY_DESC_MAX_SIZE` (255) before it copies a byte.
- **`bLength` must equal the segment length.** The descriptor's own first byte is the
  device's claim about its own size; a device that answers 0x3F bytes while claiming
  0x40 is not a descriptor this module can trust, so it returns
  `Sdm845UfsBadDescriptor` instead of handing a half-filled buffer to the caller.
- **The query function lives at UPIU byte 5, not byte 4.** Byte 4 is
  `command_set_type:4 | iid:4`; the READ request is
  `upiu[SDM845_UFS_UPIU_FUNC_OFFSET] = UPIU_QUERY_FUNC_STANDARD_READ_REQUEST`. And the
  query structure itself starts at byte 12 — the last 20 bytes of the 32-byte
  request — which is why `UPIU_QUERY_OFFSET + QUERY_OSF_SIZE == 32` is one of the
  test's geometry pins.

The NOP OUT's control byte also changed in this round, from `0x11` to `0x10`: bit 0
is the interrupt bit, and this module polls. Leaving it set would have asked for an
interrupt handler the payload does not install, and the test would still have passed
because the fake completes the slot on the trigger regardless.

`python scripts/check-ufs-host.py` exits 0 with `ok: package/Sdm845Ufs.h's 108
register, bit, opcode, geometry and timing constants are the driver's, the module
derives the slot count as (CAP & 0x1f) + 1, HCE is written only by
Sdm845UfsStartController (1000 us settle, fifty reads, ten reads to stop), link
startup is one unargumented UIC command retried 3 times with a fresh HCE and one
UECPA read, and the NOP OUT rings 1 << slot with a 0x10 control byte and the
128/256 dword response and PRDT offsets, while one READ(10) rings with a 0x14
control byte, a big-endian UPIU and a PRDT whose byte count is the transfer length
minus one, and one QUERY READ_DESC takes the device descriptor out of the response
UPIU's own data segment`. Fifty-two mutations under
`work/tmp/ufs_host_negatives.py` exit 1: a register one word down, the completion
bit named as the transfer's, a ready mask that forgets the task-manager list, a
fatal mask that swallows the completion bit, a fatal mask without the device
fatal, a UIC opcode the driver does not have, a UTRD field two bytes off, a UPIU
request that is not 32 bytes, a slot count read without the plus one, a slot bound
that lets the last slot through, an HCE write smuggled into init, a settle delay a
tenth of the driver's, a controller restart budget the driver does not use, the
phy error register two words up, a link startup that sends an argument, a link
startup that leaves UECPA uncleared, a retry loop that forgets the timeout, a
retry that does not restart the controller, a link startup that forgets to report
a missing device, a test that hard-codes the attempt count, a doorbell that never
names the slot, a descriptor without the storage command type, a descriptor left
marked successful, a test that stops pinning the control byte, a PRDT byte count
that counts rather than excludes, a CDB whose opcode is masked, a request
descriptor that counts dwords instead of entries, a read whose control byte says
host to device, a read that accepts a zero-sector transfer, a read with no sector
ceiling, a read that never checks the address alignment, a read that ignores the
residual, a read that calls a short transfer a success, a read that builds its
UPIU with the NOP builder, the test that stops pinning the PRDT byte count, the
test that stops pinning the read's control byte, a query UPIU without the query
transaction code, a query that sends the write function, a query that asks for an
attribute instead of a descriptor, a length field written little endian, a descriptor
copied out of the request descriptor, a segment length with no lower bound, an answer
opcode nobody checks, a bLength nobody compares, a disagreement reported as success,
a descriptor type nobody checks, a manufacturer id read from the wrong field, a query
descriptor that claims a data segment, the interrupt moved one line, the
controller's own SMMU stream removed, and a source the board archive forgets.

What the module still cannot do, on purpose or for want of a measurement: it
uses one slot, keeps one PRDT entry, has no interrupt handler (so it always pays
the poll budget), checks only the response header and not the sense data, and cannot
find a LUN because the device tree has no LUN table — the storage layout is a
firmware fact, like the RPMh resource address.

## IOMMU cells

The Apps SMMU was the one node the clock work did not touch, and it was wrong in
the way that only a device tree can be wrong: `compatible = "qcom,sdm845-smmu-v500"`
and `#iommu-cells = <1>` copied from the vendor overlay, while every consumer in
both trees passes two numbers. `mdss` alone carries
`iommus = <&apps_smmu 0x880 0x8>, <&apps_smmu 0xc80 0x8>` — a stream index and a
mask — so with one cell declared, the mask would have been parsed as another
phandle and the tree would have compiled and meant the wrong thing. There is no
`dtc` on this host, which is why nothing said so.

Upstream v6.6 says what the part is: `"qcom,sdm845-smmu-500", "arm,mmu-500"`,
`#iommu-cells = <2>`, one global interrupt and 64 context-bank interrupts (SPI 65,
then 96-118, 181-192 and 315-343). The node in `dts/sdm845.dtsi` is now generated
from that text by `work/tmp/r407_apps_smmu.py`, which refuses to emit anything
unless it finds exactly 65 `GIC_SPI … IRQ_TYPE_LEVEL_HIGH` entries starting at 65
and ending at 343; the raw cells are `GIC_SPI` (0) and `IRQ_TYPE_LEVEL_HIGH` (4),
because there is still no `dt-bindings` on the include path. The Adreno SMMU next
to it was already right and is left alone: `"qcom,sdm845-smmu-v2",
"qcom,adreno-smmu", "qcom,smmu-v2"` with one cell, two global interrupts and ten
interrupts, which is what the GMU's `<&adreno_smmu 5>` expects.

`scripts/check-iommu-cells.py` holds the two providers to the count their
consumers pass, keeps their compatible strings equal to the upstream binding's,
and requires a provider that declares `#global-interrupts` to carry the
interrupts themselves with three cells in every group. It runs in the `pre` stage
of `scripts/run-checks.py`, so it costs nothing on the runner. Measured:
`ok: 2 IOMMU providers declare the cells their consumers pass (adreno_smmu 1,
apps_smmu 2), 2 provider node(s) keep the upstream compatible strings, and 4
iommus group(s) carry exactly that many numbers`.

Six mutations under `work/tmp/iommu_cells_negatives.py` are caught and restored
byte for byte: the Apps SMMU falling back to one cell, losing `"arm,mmu-500"`, a
consumer passing three numbers (`extra numbers are parsed as another phandle`),
the missing `#global-interrupts`, a wrong global count, and an `iommus` pointing
at a label that is not an IOMMU provider. One bug was found by writing them:
`#global-interrupts = <1>;` contains the substring `interrupts = <1>;`, so the
first version of the interrupts regex "found" one interrupt of one cell — the
pattern now needs `(?<![-\w])` in front of the property name.

### The stream id the GMU is given

The tree said one thing and the board code another: `dts/sdm845.dtsi` gives the GMU
`iommus = <&adreno_smmu 5>` (upstream's cell), while `package/Sdm845GpuAttach.c`
defaulted the SID it programs into the SMMU to 4. A call site that did not override
it steered a stream the tree does not describe. Two other numbers exist and are now
written down beside both of them: the vendor's own `qcom,gpu-gmu` node (phandle
0x9d) declares `iommus = <&adreno_smmu 2>, <&adreno_smmu 1>`, and SMR0 was read as
`0x80000004` on this machine, so stream 4 was already in the first stream-match
register before the board code ran. Neither of those is what a Linux-faithful tree
describes, so the default is the tree's cell, and either alternative is a deliberate
override at the call site.

`scripts/check-iommu-cells.py` now also reads the `gmu` node's `iommus` cell and the
default in `package/Sdm845GpuAttach.c`, and fails when they disagree (`the board
would steer the wrong stream`), so the code and the tree it ships with move
together. Three mutations were added to `work/tmp/iommu_cells_negatives.py`: the
board defaulting to the measured 4, the tree giving the GMU the vendor's 2, and the
code growing a hardcoded default with no `request->smmu_sid` fallback left for the
checker to read.

## Measured: the defconfig link inputs

`board.toml` decides what gets built; `configs/enchilada_defconfig` decides what
reaches the link, and the two are not interchangeable. The baseline script
appends `CONFIG_XNU_EXTRA_LD_ARCHIVES` verbatim into `LD_KERNEL_ARCHIVES`
(`scripts/build-xnu-4k-baseline.sh:793`) without checking that the files exist,
and `test -f`-guards each switch-selected archive. The defconfig was migrated
verbatim from format 1 and named sixteen inputs that nothing in this repository
produces:

    build/enchilada-dwc3/libNativeDwc3.a          build/enchilada-touch/libEnchiladaTouch.a
    build/enchilada-cpufreq/libEnchiladaCpuFreq.a build/enchilada-msm-dsi/libEnchiladaMsmDsi.a
    build/enchilada-gauge/libEnchiladaGauge.a     build/enchilada-smmu/libEnchiladaSmmu.a
    build/enchilada-adreno/libEnchiladaAdreno.a   build/sheng-ufs/libShengUfs.a
    build/software-aes/libSoftwareAES.a           build/native-virtio-block-verified-bundle/libVirtioMmioBlock.a
    build/verified-root-os-xnu-bundle/libVerifiedRootProbe.a
    build/native-legacy-display/libNativeLegacyDisplay.late.a
    build/sheng-platform-power/libShengPlatformPower.a
    build/boot-progress/libBootProgress.a         build/libpthread-kernel/libpthread_kernel.a
    build/native-aes/libNativeAES.a

Every one of them had a builder in the format 1 `board.toml`, which is why the
copy looked valid. On the Linux runner they are link failures at the very end of
a kernel build, not resolution errors here — the same failure class the alioth
record describes (`docs/.vitepress/device-records/alioth-bangbang0822.toml`).

The defconfig is now corrected: `CONFIG_XNU_EXTRA_LD_ARCHIVES` carries only
`-Wl,-force_load,{tree}/build/enchilada-gmu/libEnchiladaGmu.a`, `NATIVE_ADRENO`
stays `y` because the baseline force-loads `build/adreno740/libAdreno740.a`
itself at `:662`, and the switches whose code this repository does not carry are
off with a comment naming the archive and the recipe that must exist first
(pthread, NativeAES, NativeUFS, the verified virtio bundle, verified root and
the four owner switches that need its symbols, legacy display, mobile display,
Sheng PMGR, boot progress, ARM virt, and the four owner cache switches). Both
volume UUIDs stay verbatim.

`python scripts/check-archives-linked.py` exits 0 and prints `ok: 1 force-loaded
archives and 4 switch-selected link inputs, every one produced by a recipe that
runs (8 [kernel] archives entries)`; against the migrated defconfig it exits 1
with seventeen `FAIL:` lines covering all sixteen inputs. It is table-driven
because output directories do not follow recipe names
(`build-corecrypto-14.py` writes `build/corecrypto-2023/`,
`build-verified-root-probe.py` writes `build/verified-root-os-xnu-bundle/`), and
it enforces four rules: every `-force_load` target is `{tree}`-relative, `.a`,
not duplicated and has a producer (a `[kernel] archives` entry, a selected
catalog component's `outputs`, or a CI step); every switch set to `y` has
producers for the paths the baseline demands; every `*_ARCHIVE` override is a
`{tree}`-relative `.a` path that is producible when its switch is on; and no
path is asked for twice, while no recipe compiles a source the other
force-loaded archive also compiles. That last rule caught the second defect:
`build-enchilada-gmu.py` used to compile the four `kits/AdrenoFirmware` sources
that `component:Adreno650` also compiles into `build/adreno740/libAdreno740.a`,
so every `AdrenoHfi*` symbol would have been defined twice; the board archive is
now the `package/Sdm845*.c` files only, fifteen of them at the time of writing.

A later kernel run found the other half of this rule. The defconfig still carried
`CONFIG_XNU_NATIVE_VIRTIO_BLOCK_ARCHIVE` and `CONFIG_XNU_VERIFIED_ROOT_ARCHIVE`
while both switches were off, on the theory that a path behind an off switch is
inert. It is not: `scripts/unixnu/kernel.py:191-193` walks the whole environment
after the archive plan and raises for every `*_ARCHIVE` value ending in `.a` whose
file does not exist, without asking whether the switch that owns it is on. The
run stopped right after `archive-08-build-enchilada-gmu` with
`unixnu: XNU_NATIVE_VIRTIO_BLOCK_ARCHIVE: .../build/virtio-mmio-block/libVirtioMmioBlock.a
not found; supply the archive or its build recipe`. Both lines are gone from the
defconfig; the checker now rejects any `*_ARCHIVE` value whose switch is off, and
the negative suite re-adds the virtio line to prove it.
Five negative controls under
`work/tmp` (a stale force-load, a switch with no component, a switch with no
recipe, a switch on with the component missing, and the duplicated kit source)
all exit 1 with the specific message and the file restored byte-for-byte.

## The manifests

Three files describe one build: `board.toml` in this repository, `feeds.toml`
next to it, and `soc.toml` in the SoC layer. `unixnu tree` was the only thing
that read them together, and it only fails on some of the ways they can
disagree, so a wrong id, a lost component or an unreplaced placeholder could
survive until a build — or until a boot.

Two of those hazards were real here:

* the SoC layer pinned `REQUIRED_SOC_REVISION` while `feeds.toml` pinned
  `REQUIRED_SOC_COMMIT` for the same module. Two tokens for one commit means a
  publish-time substitution fixes one and leaves the other dead, and nothing
  said they had to agree. `soc.toml` now carries `feeds.toml`'s token, and the
  check fails when the two ever differ again.
* `scripts/unixnu/profiles.py` merges the profile files with a plain overlay —
  `arch/profile.toml`, then `<soc>/soc.toml`, then the OS profile, then
  `board.toml`. Lists are *replaced*, not combined, so the board's
  `[components] include` discards the SoC layer's list whole. The board
  therefore has to repeat every component `soc.toml` names, and nobody was
  comparing the two copies. `soc.toml` says so in a comment now, and
  `scripts/check-manifests.py` fails when the board drops one of them.

What the check holds down, in the order the files appear:

* `board.toml`: `schema_version = 2`, the four `[board]` keys the tool reads,
  `[board] name` usable as a directory name, `[components] include` non-empty
  with no repeats, every `component:` archive entry selected, and every archive
  recipe a `.py` name (arguments such as `build-corecrypto-14.py --namespace`
  are allowed);
* the SoC manifest: `schema_version = 2`, `soc.name` equal to `[board]
  soc_source`, every component it lists repeated by the board, and its
  `source_revision` equal to the pin `feeds.toml` gives the `soc` module;
* `feeds.toml`: one source per kind, `git` and `commit` present, and every
  placeholder pin backed by a `local` draft that exists — the draft is what
  makes the tree resolvable on this host while the repositories are
  unpublished;
* the catalog (skipped with a note until `unixnu tree` has built one): every
  selected id defined, no duplicate ids, a `kind` this check knows, and a
  `repository`/`revision` pair on each;
* the recipes: every `[kernel] archives` builder exists in this repository's
  `scripts/`, the framework's, or the assembled tree's — and, once the tree
  exists, it is in the tree, because that copy is the one the kernel build
  resolves by name;
* `[board] os_profile`: a profile directory the framework ships, with an
  `[os] arch` of `arm64` or `arm64e`.

Measured on this host: `ok: board.toml selects 11 components (all 11 of them
defined in a catalog of 29); 8 archives whose recipes resolve in the scripts
directories and reach the tree; os_profile ipados-17.7.11-21H461 (arm64);
UniXNU-sdm845-common lists 2 components the board repeats and pins the same
revision token as feeds.toml; 1 feed source(s), each holding a local draft
behind its placeholder pin`. Nine mutations under
`work/tmp/manifest_negatives.py` are each caught: the original token mismatch,
the board dropping `ArmDTPlatform`, an archive building `component:Adreno649`,
an id the catalog lacks (`Adreno999`), `RamBlock` listed twice, a recipe renamed
to `build-mockfs-missing.py`, a `local` draft that is gone, `soc_source =
"sdm855"` and `os_profile = "ipados-99.0"`.

## The selected configuration

`unixnu kernel` reads `<out>/<board>/<os>/<name>/.config`, not
`configs/enchilada_defconfig`. `unixnu defconfig` is the command that writes it:
it takes `[kernel] config_fragments` in order (here `arch:configs/common.config`
from the framework's arm64 profile, then `soc:configs/sdm845.config` from the SoC
layer), appends the device defconfig, validates every line with
`parse_config` and writes the concatenation.

Measured on this working copy in round 18: that file was 99 lines long and still
held the format-1 switch set, written before the round-8 rewrite, while the
repository's defconfig had been 134 lines since then. Nothing noticed, and
nothing would have: `scripts/build-xnu-4k-baseline.sh:793` pastes
`CONFIG_XNU_EXTRA_LD_ARCHIVES` into the link word list without testing that the
files exist, so the sixteen stale archives would have failed during the Linux
link — after every archive had been built — instead of at configuration time.
`unixnu defconfig enchilada_defconfig` now exits 0 and writes 147 lines, which is
the three inputs concatenated exactly as the tool joins them.

The two sources disagree about two switches, and that is by design but was not
written down anywhere: the arch fragment turns `XNU_SOURCE_PTHREAD` and
`XNU_NATIVE_AES` on, and the device defconfig turns both off (SWEET supplies
pthread inside XNU, and the AES bindings belong to the A740 kit path). The device
file comes last and wins under `parse_config`'s last-one-wins dict, which is what
`kernel.py:20-25` iterates; the duplicated lines therefore stay harmless only
because the consumer parses the file rather than grepping it. The same
substitution step is what expands `{tree}` in the archive paths, so the
`-Wl,-force_load,{tree}/build/enchilada-gmu/libEnchiladaGmu.a` the board declares
becomes an absolute path before the link.

`scripts/check-selected-config.py` makes those three facts checkable:

* every declared input resolves (the same `device:`, `arch:` and `soc:` prefixes
  `profiles.resolve_path` uses) and parses with the tool's grammar;
* a switch two inputs disagree about is a deliberate override and has to be in
  the checker's `OVERRIDES` table with the reason and the value the device file
  must land on, so an accidental one fails review and a stale entry fails the
  check;
* the assembled `.config`, when present, is byte for byte what the inputs would
  write — the drift guard — and `--require-config` makes its absence fatal, which
  is what the CI step wants right after `Select the defconfig`.

It also holds the merged result to what the board means: archives on, one
`{tree}`-relative `.a` per `-force_load` token (whitespace-separated, because the
baseline interpolates the value as shell words), every `*_ARCHIVE` string still
`{tree}`-relative even while its switch is off, and `XNU_NATIVE_ADRENO` on
exactly when `[components] include` names `Adreno650`. Which recipe produces each
archive stays `check-archives-linked.py`'s question.

Eight negative controls in `work/tmp/selected_config_negatives.py` break one rule
each and require the specific message: a switch the assembled file does not have
yet, an override without its allowance, an allowance with nothing to override, a
missing defconfig, a missing fragment, a force-load that lost its `{tree}` anchor,
the GPU switch turned off while the component stays selected, and a missing
`.config` under `--require-config`.

## Why this order

The format 2 path replaces the hand-rolled probe blocks with the upstream
`Adreno650` + `AdrenoFirmware` + `ArmSmmu4K` pipeline, where the GMU cold start
is board code (`package/`) rather than a probe key. That is exactly where the
missing RSCC/PDC/RPMh steps live, so finishing the migration is what unblocks
the GPU stage — not another probe round.

## GPU cold start: Sdm845Gmu.c

`package/Sdm845Gmu.c` / `Sdm845Gmu.h` port the pipa `A650Gmu` cold-start sequence
to SDM845. It is a line-for-line derivation: chip id `0x06030001`, the a630 RSC
sequencer microcode (`0xa7a506a0 0xa1e6a6e7 0xa2e081e1 0xe9a982e2 0x0020e8a8`),
and the SDM845 windows (GMU core `0x0506a000+0x30000` with RSCC at `+0x23000`,
PDC `0x0b280000+0x10000`). The sequence itself is unchanged: the 19-entry
RSCC/PDC setup, `a6xx_rpmh_stop`, the RSC wake-up (`GMU_RSCC_CONTROL_REQ = 1<<1`
-> ACK bit 1 -> `RSCC_SEQ_BUSY_DRV0 == 0`), firmware into ITCM/DTCM/icache, the
boot registers, `GMU_RPMH_CTRL |= 0x00000f11`, the DTCM version gate, the
`SYSRESET` pulse and `HFI_CTRL_INIT`.

It compiles clean against the vendored `kits/AdrenoFirmware` headers
(`clang -fsyntax-only -std=c11`) and already carries the GPU and GMU OPP tables.
`package/SDM845-GMU-PORT.md` records every difference; of the items it listed,
the GCC GPU clock votes (`Sdm845Gcc.c`), the GPUCC clock tree
(`Sdm845Gpucc.c`), the GMU SMMU context (`Sdm845GmuSmmu.c`), the board memory
spans (`Sdm845GmuBoardConfig.c`), the `Sdm845Gmu.c` host test and the
GPU-core-clock question (it belongs to the GMU firmware, not the AP) are now
implemented or resolved, leaving the first device boot and the Linux CI tree
build.

### The RSC and PDC sequence

The 19-entry table this section used to describe was only partly right. Its last
two writes were `PDC_GPU_SEQ_START_ADDR` and `PDC_GPU_ENABLE_PDC` under a comment
saying the PDC sequence and its TCS commands belong to the AOP — true for the
a650 kit this module was ported from, and false for an a630.
`a6xx_gmu_rpmh_init` (`a6xx_gmu.c:510-627`) only takes that shortcut for a650 and
a660; an a630 owns its own PDC, so Linux writes 29 more words before starting it:
a five-word sequencer microcode (`0xfebea1e1 0xa5a4a3a2 0x8382a6e0 0xbce3e284
0x002081fc`), twelve TCS1 words for the power-up handshake and twelve TCS3 words
for the power-down one. The a630 branch is also where two numbers come from that
look like constants and are not: `pdc_address_offset` is `0x30080` (a618/a640 use
`0x30090`, a619 `0x300a0`) and TCS3's second command data is `0x3` (a618/a619/a650
use `0x2`). Both now sit in the table with that provenance in a comment.

Without the microcode the PDC has nothing to run when RPMh asks it to power the
GPU up or down, so this was a boot-breaking omission, not tidiness — and nothing
on this host would have noticed, because the host test's PDC window is a plain
array that accepts any write. `package/test_sdm845gmu.c` now pins the whole block:
the five microcode words, the TCS1 and TCS3 enables and command triples, and the
`0x30080`/`0x3` values. `scripts/check-gmu-pdc-writes.py` goes further and compares
the module's `{Sdm845GmuPdc, …}` entries — resolved through the module's own
register enum, so a renamed constant still has to name the same dword — against the
vendored a630 sequence, in order, and refuses a PDC block written before the RSC
one (the sequencer reads its TCS configuration from RSCC's hidden words).

Measured: `ok: the board writes the 31 PDC words Linux v6.6 writes for an a630 --
the sequencer microcode, the TCS1 and TCS3 handshakes with the a630 address offset
0x30080 -- after the RSC block, and the host test pins the values`. Five mutations
under `work/tmp/pdc_writes_negatives.py` are caught: dropping the microcode back to
the two setup writes, swapping TCS1's command data, moving the address offset to
the a618/a640 `0x30090`, giving TCS3 the a650 `0x2`, and loosening either of the two
test pins.

### The FAL interfaces are an a650's

`a6xx_gmu_fw_start` writes `REG_A6XX_GPU_GMU_CX_GMU_CX_FALNEXT_INTF` and
`REG_A6XX_GPU_GMU_CX_GMU_CX_FAL_INTF` only inside
`if (adreno_is_a650_family(adreno_gpu))` (`a6xx_gmu.c:753-756`). They are that
family's interface to the application processor; an a630 has no caller and no
definition for dwords `0x50f0` and `0x50f1`, so a legacy boot writes neither.
The board's phase 3 wrote both unconditionally, which is the same class of
difference as the PDC sequence: a stage ported from the a650 kit poking a
register its own chip does not own. Nothing could see it, because the fake GMU
window is a plain array that accepts any offset -- and the unit test did not
assert these registers either way.

The write now sits behind `!c->legacy`, and everything phase 3 still owns --
register retention (`GMU_GENERAL_7`) and the RSC wake-up request -- stays
outside the guard, so a legacy boot is shorter by exactly two writes.
`package/test_sdm845gmu.c` pins both registers at zero on the legacy path and
at one on the a650 path (the block-image image, which is the only exercise the
non-legacy path has); the two composition tests pin the zeros again, at 66 and
124 checks.

`scripts/check-gmu-fal-writes.py` holds the pair from three sides: the two
constants are `0x50f0`/`0x50f1`, `package/Sdm845Gmu.c` contains the guarded
write with the upstream citation beside it and no other write to those names
outside the guard, and the tests keep a *plain* comparison -- a tautology such
as `== 0u || 1` is not a pin, which is what the first version of this check
learned when a mutation that loosened the assertion still passed. Measured:
`ok: the two CX FAL interfaces are 0x50f0 and 0x50f1, the module writes them
only under `!c->legacy` with the a6xx_gmu.c citation beside it, the legacy path
pins both at zero in three tests and the a650 path still pins the write`. Six
mutations under `work/tmp/fal_writes_negatives.py` are caught: dropping the
guard, inverting it, dropping either the legacy-zero or the a650-one pin from
the unit test, loosening a composition pin, and moving a register dword.

### The startup payloads

The four messages the GMU is sent before it runs are the only place the board
tells the firmware what it may do: `HFI_H2F_MSG_PERF_TABLE` (4) carries the
frequency and rail votes, `HFI_H2F_MSG_BW_TABLE` (3) the bandwidth commits,
`HFI_H2F_MSG_CORE_FW_START` (14) one handle word and `HFI_H2F_MSG_START` (10)
nothing at all. Until this round the tests pinned the ids and lengths only --
4/58, 3/159, 14/1, 10/0 -- which says the sequence is complete and in order but
not that a single field inside it is right. A vote written at the wrong offset,
a Hz value in the kHz field, or a lost commit bit would reach the firmware
silently: the GMU would load, start and then run at whatever it decided.

Upstream's layouts are in `drivers/gpu/drm/msm/adreno/a6xx_hfi.h`: the perf
table is `{u32 header; u32 num_gpu_levels; u32 num_gmu_levels; struct
perf_gx_level gx_votes[16]; struct perf_level cx_votes[4];}` with
`perf_gx_level = {vote, acd, freq}`, the bandwidth table is
`{header, bw_level_num, cnoc_cmds_num, ddr_cmds_num, cnoc_wait_bitmask,
ddr_wait_bitmask, cnoc_cmds_addrs[6], cnoc_cmds_data[2][6], ddr_cmds_addrs[8],
ddr_cmds_data[16][8]}`, and the header is not part of the payload -- which is why
the perf table's first word is the level count. The votes themselves pack the
primary rail's level in bits 31:16, the secondary rail's index in bits 15:8 and
the primary rail's index in bits 7:0, so the top GPU level reads `0x01a00107`.

`package/test_sdm845hfipayload.c` builds the config from the board's measured
rail tables (GPU 257..710 MHz at RPMh levels `0x40..0x1a0`, GMU 200 MHz at
`0x30`, the four BCM addresses the archive is told) and pins every word that
matters: 400 checks over the counts, the eight GPU triples with
`acd = 0xffffffff` and kHz frequencies, the two GMU pairs at word 50, the three
bandwidth counts and two masks, the CNOC and DDR addresses, the commit rows at
words 11, 17 and 31..33, the zeroed tail, and the four refusals (a buffer one
word short, the ACD stages this board never enables, the IFPC stage, and a null
config). It reports `sdm845-hfi-payload: 400 checks, 0 failures`.

Six mutations under `work/tmp/hfi_payload_negatives.py` are caught: MHz in the
kHz field, the DDR wait mask dropped, the GMU levels written over words 2..5
(where the GPU levels live), a non-zero core-start handle, the board's top row
changed to 700 MHz, and the test's own CNOC commit pin loosened. One of them is
worth recording as a non-mutation: changing `gpu_level[7]` from 416 to 415 does
*not* change anything, because the vote is derived from the rail table and both
values land on the `0x1a0` rail -- only the frequency field moves the payload,
which is why the case mutates `gpu_hz` instead.

### The frequency path is the chip's own

`Sdm845GmuSetFreq` sent `HFI_H2F_MSG_GX_BW_PERF_VOTE` for every chip. That is only
half of `a6xx_gmu_set_freq` (`a6xx_gmu.c:107-161`), which splits by family: a
non-legacy GMU gets `a6xx_hfi_set_freq` and nothing else, while a legacy one has its
level written through the DCVS registers and handed over with an out-of-band
handshake, and the HFI command never appears:

    gmu_write(gmu, REG_A6XX_GMU_DCVS_ACK_OPTION, 0);
    gmu_write(gmu, REG_A6XX_GMU_DCVS_PERF_SETTING, ((3 & 0xf) << 28) | perf_index);
    gmu_write(gmu, REG_A6XX_GMU_DCVS_BW_SETTING, 0xff);
    a6xx_gmu_set_oob(gmu, GMU_OOB_DCVS_SET);
    a6xx_gmu_clear_oob(gmu, GMU_OOB_DCVS_SET);
    ret = gmu_read(gmu, REG_A6XX_GMU_DCVS_RETURN);

The four words are dwords `0x23fc`..`0x23ff` and `GMU_OOB_DCVS_SET` is 23/31 with a
31 clear. This phone is an a630, so `gmu->legacy` is true and its firmware is HFI v1:
sending it message 30 asks for a command it has no handler for, which is exactly the
kind of defect a composition test cannot see -- the double answers whatever id it is
given. `Sdm845GmuSetFreq` now takes `d->legacy`'s branch, and the clear bit goes to
`HOST2GMU_INTR_SET` because that is what `a6xx_gmu_clear_oob` writes, not to the ack
register `set_oob` uses.

Two details are worth keeping: a non-zero `GMU_DCVS_RETURN` is *logged* by Linux and
does not fail the change, so the board reports `Sdm845GmuSuccess` with the word in
`Sdm845GmuGxResult.dcvs_return`; and the handshake is still cleared when the wait
times out, so the request does not stay pending. `scripts/check-gmu-dcvs-writes.py`
holds the four identities, the order of the three writes, the pair, the clear
register, the legacy/non-legacy split (no DCVS register after the HFI command and no
`dcvs_return` in a return expression) and the host test's pins; its ten mutations,
listed in `work/tmp/dcvs_writes_negatives.py`, were all caught.

### The bandwidth table is an a630's

`a6xx_hfi_send_bw_table` picks a builder per family and the one an a630 gets is the
fallback, `a6xx_build_bw_table` (`a6xx_hfi.c:509-546`) -- not `a650_build_bw_table`,
which is what this port started from when it was still a copy of the pipa code:

    /* Send a single "off" entry since the 630 GMU doesn't do bus scaling */
    msg->bw_level_num = 1;
    msg->ddr_cmds_num = 3;           msg->ddr_wait_bitmask = 0x07;
    msg->ddr_cmds_addrs[0..2] = 0x50000, 0x5005c, 0x5000c;
    msg->ddr_cmds_data[0][0..2] = 0x40000000, 0x40000000, 0x40000000;
    msg->cnoc_cmds_num = 3;          msg->cnoc_wait_bitmask = 0x05;
    msg->cnoc_cmds_addrs[0..2] = 0x50034, 0x5007c, 0x5004c;
    msg->cnoc_cmds_data[0][0..2] = 0x40000000, 0x00000000, 0x40000000;
    msg->cnoc_cmds_data[1][0..2] = 0x60000001, 0x20000001, 0x60000001;

Three things were wrong, and none of them was visible to a host test, because the
fake GMU window is a plain array: the addresses were taken from the command DB and
passed as `0x10000000`-style iovas, which tell the firmware to write *memory* where
Linux points it at the **firmware's own BCM block**; an a630 gets three CNOC commands
with three distinct words in each row, where `a650_build_bw_table` has one command and
one row; and the table had a second level behind `Sdm845GmuDdrVote`, a flag nothing
set and an a630 does not have ("the 630 GMU doesn't do bus scaling"). The flag is
gone, `Sdm845GmuBuildStartup` takes no BCM addresses any more (they are the same on
every board with this chip), `Sdm845GpuAttachTables` dropped the four fields, and both
frequency votes send `bw = 0`, which is what `a6xx_hfi_set_freq` does with a
`/* TODO: bus scaling */` beside it. `scripts/check-gmu-bw-table.py` holds the eleven
numbers, the level count, the absence of the flag and the zero bandwidth word; its
seven mutations, in `work/tmp/bw_table_negatives.py`, were all caught.

### The startup sequence is the chip's own

The bandwidth table was not the only place this port sent a newer GMU's protocol to an
a630. `a6xx_hfi_start` chooses the whole *sequence* by family:

    if (gmu->legacy)
        return a6xx_hfi_start_v1(gmu, boot_state);
    ... perf table, bandwidth table, CORE_FW_START, START

and `a6xx_hfi_start_v1` (`a6xx_hfi.c:620-653`) sends five messages, in this order:
INIT (0) with `{seg_id, dbg_buffer_addr, dbg_buffer_size, boot_state}`, FW_VERSION (1)
with `(1 << 28) | (1 << 19) | (1 << 17)` ("Currently supporting version 1.10"), the
performance table (4) in its **v1 layout** -- two words per level and no `acd` word,
over the whole fixed struct, so 16 GPU rows and 4 GMU rows make 42 words -- the
bandwidth table (3), and TEST (5) with no payload. It never sends CORE_FW_START (14)
or START (10); the `if (gmu->legacy)` at the top of `a6xx_hfi_start` is the only reason
those two exist in the modern path at all.

An SDM845 is an a630, and `a6xx_gmu.c:1640` says so in as many words (`/* HFI v1, has
sptprac */ gmu->legacy = true;`), so this board was publishing a four-message sequence
whose third message had the wrong row width and whose tail the firmware does not
implement. The GMU would have loaded, started, and then answered ERROR to 14 -- or
ignored it -- with nothing in the host tests able to tell, because the double answers
any id it is handed.

What the board does now: `Sdm845GmuColdStart` builds the config it runs with, marking
it `legacy`, filling `debug_address`/`debug_size` from the config's debug span and
`boot_state = ADRENO_HFI_COLD_BOOT`, and runs the protocol on that copy. The kit
encodes INIT, FW_VERSION and TEST, the v1 performance table, and refuses
CORE_FW_START/START for a legacy config --
and refuses INIT/FW_VERSION/TEST for a modern one, so a config cannot silently ask for
a message its firmware does not have. `Sdm845GmuBoardConfigInit` hands the debug span
to the config from the arena's dummy page, which is the same 16 KiB an a630's
`a6xx_gmu_memory_alloc(gmu, &gmu->debug, SZ_16K, 0, "debug")` allocates and which no
other part of this chip uses.

The tests pin the consequence rather than the shape: `test_sdm845gmu.c` asserts the
five ids `0, 1, 4, 3, 5` with word counts `4, 1, 42, 159, 0` and INIT's own payload
(`seg_id` 0, the debug iova, 0x4000, the cold boot state 1), the two composition tests
assert the same five ids for the board's cold start, and
`package/test_sdm845hfipayload.c` grew a legacy scenario that walks the 42-word table
row by row, the `0x100a0000` version word and the refusals in both directions (471
checks in all). `scripts/check-gmu-hfi-v1.py` holds the encoder, the run-loop's
per-family skips, the cold start's effective config, the arena carve and the four test
pins together; its twelve mutations, in `work/tmp/hfi_v1_negatives.py`, were all
caught -- including one that only the checker's own case-label anchor could see, since
`unsigned message=0;` in the encoder makes a bare `message=0` needle match anywhere.
Seven more were added with the boot state below, for nineteen in all.

### The cold boot told the firmware it was warm

INIT's last word is `boot_state`, and the two values it may take are named in
`a6xx_gmu.h`:

    #define GMU_WARM_BOOT 0
    #define GMU_COLD_BOOT 1

`a6xx_gmu_resume` (`a6xx_gmu.c:982-997`) is where Linux's value comes from: it reads
`REG_A6XX_GMU_GENERAL_7`, takes 1 to mean the GMU already ran once and 0 to mean it did
not, forces `GMU_COLD_BOOT` for a non-legacy GMU, and hands the result to
`a6xx_gmu_fw_start` and then `a6xx_hfi_start`. `a6xx_hfi_send_gmu_init`
(`a6xx_hfi.c:192-202`) puts that word into the INIT payload unchanged, so on a cold
boot Linux's firmware is told `1`.

This port told it `0`. The board's `Sdm845GmuColdStart` set
`effective.boot_state = 0` with a comment reasoning that "a cold start boots cold,
since a warm one would need GMU_GENERAL_7 read back as 1 before phase 3 writes it" --
which is true of the *driver's* decision, and says nothing about the word the message
carries. Worse, phase 3 writes `GMU_GENERAL_7 = 1` (`Sdm845Gmu.c:330`) *before* phase
6 releases the firmware, so a firmware that consults that register sees the warm
marker too: both halves of the message this path sends said "warm" on a path that had
just written the image into ITCM and toggled `CM3_SYSRESET` from 0.

The fix names the pair in `kits/AdrenoFirmware/AdrenoHfiStartup.h`
(`ADRENO_HFI_WARM_BOOT 0u`, `ADRENO_HFI_COLD_BOOT 1u`), sends
`ADRENO_HFI_COLD_BOOT`, and says why in the comment. `package/test_sdm845hfipayload.c`
now pins `payload[3] == 1u` for the board's config and then re-encodes the same INIT
with `ADRENO_HFI_WARM_BOOT` and requires `payload[3] == 0u` -- so the word is a fact
about the caller's choice, not a constant the encoder invents.
`scripts/check-gmu-hfi-v1.py` pins the two `#define`s, the constant in the cold start,
both payload pins, and refuses a bare `effective.boot_state = <number>` outright: the
literal is what let 0 travel.


## Board memory spans

The cold start's config is a board decision, not a driver one: four windows have
fixed IOVAs and minimum sizes, and a wrong span must be named rather than folded
into one generic `Argument` refusal. `package/Sdm845GmuBoardConfig.c` / `.h` take
the icache, dummy, log and HFI spans, check 4 KiB alignment in CPU and IOVA space,
the fixed IOVA windows (`0x4000`, `0x60000000`, `0x10000000` for the log,
`0x20000000` for the HFI table), the 16 KiB log and HFI sizes, the 64 KiB icache
minimum, the 32-bit IOVA range, that no two spans alias in either space, and that
the firmware image does not share a span; each failure carries its own status
(`Alignment`, `Window`, `IovaRange`, `Overlap`, `Firmware`, `PollBudget`).
`Sdm845GmuBoardArenaInit` carves one aligned arena into `[icache][hfi][log][dummy]`,
giving the icache all remaining bytes. `package/test_sdm845gmuboardconfig.c` pins
the layout arithmetic and fifteen refusals, including that a rejected config leaves
the caller's struct untouched.

### The DRAM fold was 133 MiB too generous

The board node used to read `reg = <0x0 0x80000000 0x1 0xfc8a0000>`, and the
comment beside it claimed the live FDT declared `0x80000000 + 4 GiB` then
`0x180000000 + 0xfc8a0000`. The FDT this phone carries says something else:

    /memory
       ddr_device_type = 0x7
       device_type = "memory"
       reg = <0x0 0x80000000 0x0 0xc0000000  0x1 0x40000000 0x0 0xbd4a0000>

two banks, `0x80000000 + 3 GiB` and `0x140000000 + 0xbd4a0000`, and the second
begins exactly where the first ends. Their exact fold is `0x80000000 +
0x17d4a0000`, 5.96 GiB -- the 6 GB SKU this board describes -- while the node
and `board.toml`'s `payload.dram_size` both said `0x1fc8a0000`, 7.94 GiB.

That pair is why nothing caught it: `devicetree.py:302-307` compares the two
files and refuses the build when they disagree, so two files carrying the *same*
wrong number pass. The payload would have handed DarwinBoot a `dram-size` whose
last 133 MiB the phone does not decode, which is exactly the kind of window a
kernel discovers by writing to it. The checker now pins the two banks (with the
FDT dump as the provenance), folds them itself, and compares both files against
its own arithmetic, so a future edit has to disagree with the dump, not with the
other file.

The `0x3760000` the old comment mentioned ("deliberately not claimed") was the
8 GB SKU's tail; this board's last claimable byte is `0x1fd49ffff`.

### The four carve-outs were a MiB off

The reserved map had the same shape of defect one section over, and it was
harder to see because the map was internally consistent. Read from the phone's
own `/reserved-memory` (27 nodes, 21 of them carrying a `reg`; the other six
allocate their extent at boot, so there is nothing to pin), four regions did
not agree with the board:

| region | live FDT | board said |
| --- | --- | --- |
| `cdsp_region` | `0x95d00000+0x800000` | `0x95d00000+0x900000` |
| `mba_region` | `0x96500000+0x200000` | `0x96600000+0x200000` |
| `slpi_region` | `0x96700000+0x1400000` | `0x96800000+0x1400000` |
| `pil_spss_region` | `0x97b00000+0x100000` | `0x97c00000+0x100000` |

The board had made `cdsp` a MiB larger and then shifted the three neighbours
above it by the same MiB to keep the map from overlapping itself, which is why
every previous rule (inside the DRAM window, no overlap, 4 KiB alignment) was
satisfied: the arithmetic was consistent, the addresses were not. The FDT's
chain is exactly contiguous -- `cdsp` ends where `mba` starts, `mba` where
`slpi`, `slpi` where `pil_spss` -- and the total is 360,017,920 bytes, 343.34
MiB, against the 344.3 MiB the board claimed.

On hardware the shift cost one MiB exactly where it matters: the real `slpi`'s
first MiB (`0x96700000`..`0x96800000`) was unprotected and could have been
handed to a driver while the SLPI firmware was running in it, and a MiB of
`pil_spss` was protected instead. The fix restores the four regions, and the
checker now compares every carve-out against the pinned table, so a future
edit has to disagree with the dump rather than with the previous edit.


## Board entry

`package/Sdm845GpuProbe.c` / `.h` are the one call a probe makes. Its plan carries
the four register I/O adapters, the GMU services pair, the arena and firmware, the
poll budget, the SMMU routing (SID, CBNdx, root table) and the startup table with
its limits; the probe carves the arena, fills the measured SMMU context with
`Sdm845GmuSmmuConfiguration` (CBAR S1 translate/S2 bypass, the SCTLR/TCR/TCR2
defaults, MAIR0 Normal non-cacheable at index 1), hands the cold start a freshly
zeroed device, and runs the four stages in order through `Sdm845GpuBringUp` with
the default ops unless the caller overrides them. A missing plan member, a
board-config refusal or an SMMU refusal is returned before the first register is
touched (`Argument`, `BoardConfig`, `SmmuConfig`), and a stage failure is
`BringUp` with `bringup.stage` naming the step. The result keeps the
`Sdm845GmuConfig` — the four CPU/IOVA spans the driver would map — and every
per-stage result. `package/test_sdm845gpuprobe.c` pins the plan refusals, the
arena carve at its 112 KiB minimum, the SMMU defaults, the zeroed device, the
stop-at-first-failure order and the default-ops fallback.

## Windows

`package/Sdm845GmuPlatform.c` / `.h` are the I/O binder between the device tree and
that plan. The cold start takes an `Sdm845GmuIo` callback table, but a kernel caller
owns three windows, not callbacks: the module takes the GMU core window, the RSCC
window inside it (`+0x23000`) and the PDC window, refuses a null base, a zero or
short window, a misaligned base and a byte count that is not a multiple of four,
pins each window's minimum size (`0x30000`/`0x10000`/`0x10000`), bounds every 32-bit
access inside its window, counts reads, writes and barriers, and wraps the caller's
`now_us`/`wait_us` into `Sdm845GmuServices`. The GPU and CX windows stay with the
driver, which has its own mapping. `package/test_sdm845gmuplatform.c` pins the
binding, the access and size refusals, the counters and the clock wrapper.

`package/Sdm845GpuWindows.c` / `.h` sit one level above that binder and are what a
probe actually calls: a kernel probe owns six windows — GCC, GPUCC, the Adreno SMMU
and the GMU's core, RSCC and PDC — while the modules each take a different callback
table, so this module validates all six windows (non-null, 4-byte aligned base, a
byte count that is a multiple of four, and a pinned minimum: `0x7101c` for GCC,
`0x1544` for GPUCC, `0x2000` for the SMMU, the platform binder's `0x30000`/`0x10000`/
`0x10000` for the GMU) and fills `Sdm845GccIo`, `Sdm845GpuccIo`, `Sdm845GmuSmmuIo` and
`Sdm845GmuIo` plus the `Sdm845GmuServices` clock wrapper. Every access is
bounds-checked inside its own window and counted per window, so a refusal names the
block; the callbacks follow the modules' convention (zero = the access happened,
non-zero = I/O error), and the caller's clock cookie is required. A refusal leaves
the caller's set untouched. `package/test_sdm845gpuwindows.c` pins the six windows,
the three adapters, the bounds at the last word of each window, the minimum-size and
alignment refusals and the wait accounting.

The phone's own `/proc/iomem`, read on serial `27f4f45d` in recovery on 2026-11-30, publishes
thirteen of these windows with their exact extents — GCC `0x00100000+0x001f0000`, GPU
`0x05000000+0x00040000`, GPUCC `0x05090000+0x00009000`, the Adreno SMMU `0x05040000+0x00010000`,
UFS `0x01d84000+0x00002500`, UFS PHY `0x01d87000+0x00000da8`, UFS ICE `0x01d90000+0x00008000`,
DISPCC `0x0af00000+0x00010000`, both RSC mailboxes' `0x100` and `0x3000` pairs, and the apps
SMMU `0x15000000+0x00080000` — and `MemTotal: 5767708 kB` against the 5.96 GiB the two DRAM
banks fold to. `docs/device-iomem.md` records the lines verbatim; `scripts/check-device-iomem.py`
compares each one with the node that describes it in the SoC tree, so a window that grows or
shrinks in either place fails. The two windows the recovery kernel does not map (`mdss@ae00000`
and `gmu@506a000`) are named in the document as absent-by-recovery, not as unmeasured.

## GMU host tests

`package/test_sdm845gmu.c` drives `Sdm845GmuLoadAndStartHfi` through phases 1-8
against a fake GMU core, RSCC and PDC register file, with the real
`AdrenoFirmware` planner over a synthetic three-record image: the held-in-reset /
RSC-idle / stale-HFI refusals, the a630 RSC microcode, the PDC start and enable,
the firmware copy through the GMU's ITCM/DTCM registers and the CPU's icache and
dummy pages with every word read back, the twelve boot registers and the RPMh
vote, the DTCM version gate in both directions, the `SYSRESET` pulse, and the
`HFI_CTRL_INIT` ready poll. Ten controls cover a CM3 fault on `HFI_CTRL_INIT`
(the round-332 observation), a firmware-ready timeout, a copy mismatch, an
injected write failure, the three phase-1 refusals and the argument checks; every
failure must poison the device and leave the GMU verified in reset.

The same file then drives `Sdm845GmuColdStart` over that loader: the caller's
table becomes the four `a6xx_hfi_start` messages (performance 58 words, bandwidth
159, core start 1, start 0), each answered after one empty poll, after which the
GMU2HOST interrupt is cleared and only the CM3 fault left unmasked. Further
scenarios cover a silent peer (timeout at the first message), a firmware error in
the answer (protocol error), a CM3 fault raised between two messages (the health
callback must stop the sequence before the next message), the startup table and
service-limit refusals, `Sdm845GmuSetFreq`'s id 30 vote with its index,
firmware-error and timeout controls, and `Sdm845GmuPowerGx`'s out-of-band request
with its ACK, its 100-poll timeout and a GX domain that stays off
(StateMismatch). `package/test_sdm845gmu_hfi.c` is a documented host double for
the HFI transport because `AdrenoHfi.c` only compiles for little-endian AArch64;
the wire format of the startup tables remains the kit's `test_hfi.c` and
`test_startup.c`. The tests build with LLVM-MinGW clang 23.1.4 and pass.

## GCC GPU clock votes

The 200 MHz `gmu_clk_src` row stands on `GPLL0_OUT_MAIN_DIV`, which reaches GPUCC only through two GCC
branches: `gcc_gpu_gpll0_clk_src` (`0x52004` bit 15) and `gcc_gpu_gpll0_div_clk_src` (`0x52004` bit 16).
Linux enables them implicitly, because the clock framework prepares a parent before enabling a child; a
bare-metal port that only programs the RCG would select a source fed by a gated branch. `Sdm845Gcc.c`
votes all six GPU branches — those two plus `gcc_gpu_cfg_ahb_clk` (`0x71004`), `gcc_gpu_snoc_dvm_gfx_clk`
(`0x71018`), `gcc_gpu_memnoc_gfx_clk` (`0x7100c`) and `gcc_ddrss_gpu_axi_clk` (`0x44038`) — in
parent-before-child order, each a read-modify-write of its own enable bit, because `0x52004` carries
both GPLL0 gates. The halt rules are not simplified: `BRANCH_HALT`/`BRANCH_VOTED` poll `CBCR_CLK_OFF`
(bit 31) or `NOC_FSM_STATUS` (bits 30:28) = `FSM_STATUS_ON` up to 200 times, `BRANCH_HALT_DELAY` has no
status bit and only waits 10 µs, and a branch whose `hwcg` bit is set is not polled at all.
`package/test_sdm845gcc.c` covers cold and warm boards, the hardware-gated and NOC-FSM halt reports, the
shared-register write, a stuck branch, injected I/O errors and the argument checks.

## DISPCC display clocks

The display tree is the GPU one with a different parent set. `disp_cc_mdss_mdp_clk_src`
(`cmd_rcgr 0x2088`, `hid_width 5`, `clk_rcg2_shared_ops`) takes GPLL0 main as source 4, so the 200 MHz row
is CFG `0x00000405` (divider field 5, `300*2/6`) and the 300 MHz row is `0x00000403` (field 3,
`300*2/4`); both go through the same shared-RCG sequence the GPUCC module uses. The 344 MHz and 430 MHz
rows need `disp_cc_pll0` and the DSI link clocks need the PHY PLLs, so `Sdm845DispccProgramMdpClock`
refuses them (`Sdm845DispccClockNotSupported`) rather than guessing a divider. `Sdm845DispccEnableDisplay`
then votes ten branches in order: the two GCC display GPLL0 gates (`0x52004` bits 18/19,
`BRANCH_HALT_DELAY`), `gcc_disp_ahb_clk` (`0xb00c`, hwcg-aware) and `gcc_disp_axi_clk` (`0xb024`,
`BRANCH_VOTED`), then the six DISPCC branches `ahb 0x4004`, `axi 0x4008`, `mdp 0x200c`, `mdp_lut 0x201c`,
`rot 0x2014` and `vsync 0x2024`. `0x52004` carries the two GPU gates as well, so each vote re-reads the
register instead of reusing the probe snapshot; the test pins that the GPU bits survive.
`package/test_sdm845dispcc.c` runs thirteen scenarios — the two rows, the idempotent re-program, a
swallowed CFG write, cold and warm boards, the shared register, hwcg and NOC-FSM halt reporting, a stuck
branch, the unsupported rows and the argument/I/O refusals — against a two-window fake that tells GCC and
DISPCC apart by cookie, not by offset.

## Panel power

The panel node in `dts/enchilada.dts` selects `dsi_panel_pwr_supply_no_labibb_2` (phandle `0x45` in
overlay entry 9), which declares exactly one supply: `vddio` at 1,850,000 µV (`0x1c3a90`) with a
62,000 µA enable load. The four-supply `lab`/`ibb` table belongs to a different panel and is not
referenced here. `package/Sdm845PanelPower.c` therefore does, in order: the rail, VCI on TLMM 26, POC
on TLMM 25, then the `qcom,mdss-dsi-reset-sequence` `<1 5 0 2 1 12>` pairs on TLMM 6. Power-off runs
the same order backwards with the reset pulse first and only the last pair's 12 ms.

Every pin is read back after it is written, and a disagreement is `Sdm845PanelPowerStateMismatch`
rather than an I/O error: the TLMM owns the mux, so a level that does not follow the write means
another owner drives the pin. `package/test_sdm845panelpower.c` runs ten controls — both directions,
a rail failure, an I/O failure at each step, a pin held by another owner, a latch that ignores the
write, a delay failure, the reset-pair failure and the argument checks — against a fake that records
levels, owners and elapsed milliseconds.

## DSI link

`package/Sdm845DsiLink.c` / `.h` program the DSI0 link clock, the last thing between a powered panel and a
lit one. There is no clock framework here and no dt-bindings on the include path, so the module carries the
arithmetic itself: from the board's own porch values it derives the pixel clock (174,359,040 Hz for
1080x2280 at 60 Hz over 1244x2336), the byte clock (130,769,280 Hz at 24 bpp over four lanes), the bit
clock (1,046,154,240 Hz), the VCO (2,092,308,480 Hz at `out_div` 2), the 18-bit dec/frac pair (54 /
127716, which lands 12 Hz low), the one-based divider fields (`CMN_CLK_CFG0` `0x0061`, `PLL_OUTDIV_RATE`
`0x01`), the escape divider (7 for 18,681,325 Hz) and the twelve D-PHY timing registers (`9/35/11/9/36/9/6/38`
with `ta 3/0/4` and `clk_pre` 57) using the same `linear_inter` percentages as
`msm_dsi_dphy_timing_calc_v3`. `package/test_sdm845dsilink.c` re-derives every one of those numbers from an
independent restatement of the formulas rather than from the module's output, so a transcription slip in
either copy shows up as a failed equality.

Two details a naive port gets wrong, both pinned by the test. First, the PHY step runs **before** the PLL
step, which is the reverse of the driver's file order: `dsi_10nm_set_usecase` writes `CMN_CLK_CFG1` as a
whole register with `data << 2`, and for a standalone (non-bonded) DSI0 that value is `0x0000`, clearing
the global-clock bit on its way. The PLL step turns it back on; run the two in the other order and the PLL
locks with no clock coming out. Second, the pixel clock is **not** programmed through DISPCC at all:
`disp_cc_mdss_pclk0_clk_src` uses `clk_pixel_ops`, whose ratio table is `{{1,2},{1,3},{3,16}}`, and a 1:1
ratio is absent, so the RCG cannot be fed from a 174.359 MHz parent. The module leaves that register alone
and takes the pixel clock from the PHY's own divider in `CMN_CLK_CFG0` (six, because the bit clock is
exactly six times the pixel clock).

`Sdm845DsiLinkEnable` reads the global-clock bit, the PLL start bit and the divider register back when the
sequence is done, and reports `Sdm845DsiLinkStateMismatch` on any disagreement instead of returning
success. That matters because a framebuffer handed to a dead link shows nothing and the failure would
otherwise be attributed to the panel. The order a caller uses is `Sdm845DispccEnableDisplay` →
`Sdm845DsiLinkEnable` → `Sdm845PanelPowerOn` → `Sdm845DsiPanelSendCommands`.

## DSI command transport

A lit link clock is not a lit panel: the panel still has to be told to leave sleep and turn its display
on. `package/Sdm845DsiPanel.c` / `.h` sends the two blobs the board device tree already carries
(`qcom,mdss-dsi-on-command`, `qcom,mdss-dsi-off-command`) through DSI command mode. Both facts that
needed measurement are in the header so a later reader does not undo them:

* The controller window is `0x0ae94004`, not `0x0ae94000`. The 6G block puts `6G_HW_VERSION` at offset
  0 and `msm_dsi_host_init` advances `ctrl_base` by `DSI_6G_REG_SHIFT` (4) before any access. A module
  written against the unshifted base reads the version register as `CTRL`: on a live controller that
  looks like "command mode is off", so it enables a mode that was already on and sends its packets to
  the wrong offsets. This is the same finding the format-1 tree recorded on the device.
* The blob header is seven bytes — type, last, virtual channel, acknowledge, settle time, and a 16-bit
  length — then that many payload bytes. A six-byte header was tried first and parsed several commands
  before running off the end: the on list at 103 bytes stopped at offset 12 with 85 bytes left. With the
  seven-byte header the on list is exactly 11 commands (4 long `0x39` writes of 10 bytes and 7 short
  writes of 9, 103 bytes) and the off list exactly 2 short writes (18 bytes), no remainder either way.

Packing follows the format-1 DMA layout byte for byte: the packet header is `{type, length, 0x00, 0x00}`
for a short write and the DMA buffer is `{length, 0x00, type, 0x80 | 0x40-when-long, payload…}` padded
with `0xff` to a four-byte boundary. Bit 5 of the fourth byte would be a read (bus turnaround), and every
command in both blobs carries `ack = 0`, so the module never asks the panel a question.

The transfer is polled, not interrupt driven: read `CTRL`, set `ENABLE | CMD_MODE_EN`, write `DMA_BASE`,
`DMA_LEN` and `TRIG_DMA`, order the trigger behind a barrier, then sample `STATUS0.CMD_DMA_BUSY` up to
2000 times at 10 µs. The settle time between commands is a CPU spin, not a sleep — the format-1 tree
records that a WFE-based poll never returned on this board. `CTRL` is written back on every path
including the timeout, because leaving `CMD_MODE_EN` asserted behind a stuck transfer makes the next
command's prepare a no-op and hides the stall. `Sdm845DsiPanelSendCommands` reports the commands, bytes
and counters it actually completed, so a failure part-way through the on list says how far it got.

The settle times are part of the data: 10 ms after sleep-out, 40 ms after display-off, 160 ms after
sleep-in. A panel fed correct pixels and no settle time stays black, which looks exactly like a dead
link. `package/test_sdm845dsipanel.c` pins both blobs, the packed bytes, the padding, the counter totals,
a poll that never clears and the partial counters after injected I/O errors; since the test carries its
own hand copy of the blobs, `scripts/check-dsi-command-blobs.py` re-reads them from
`dts/enchilada.dts` and compares byte for byte, so a retimed panel cannot leave a green test behind.

## GMU firmware image

The cold start takes the image as a `(const void *, uint32_t)` pair, which left the board with nothing
to pass: a payload has no file system and the kernel has no `/vendor/firmware` of its own. Round 12
closes that by carrying the image in the archive, derived rather than hand-written.

`firmware/a630_gmu.bin` is committed once, extracted from the device's `/vendor/firmware` on the
`vendor_a` mount (device 27f4f45d, recovery, `uid=0`); provenance is in `firmware/README.md`. It is
32,768 bytes, SHA-256 `b07f90299ff2ae33948fcfd6ed67f53fbd287b5bf85ff2d43db11d4d32c1621f`, starts
`80 3f 04 00 09 00 00 00 05 48 80 f3 08 88 05 48` and ends in sixteen zero bytes — a raw image with no
container header, which is what `A6XX_GMU_IMAGE_VER` and the word-for-word copy expect.

`scripts/gen-gmu-firmware.py` turns the blob into `build/enchilada-gmu/Sdm845GmuFirmware.c` and `.h` at
the start of every archive build (`scripts/build-enchilada-gmu.py` calls it before it compiles). The
generated header names the size, a 32-bit FNV-1a check over all 32 KiB (`0xfb94b4db`) and the SHA-256
string, so a device log can print which image it booted. The generated source is never committed:
committing both the blob and an array means two copies of the data, and the hand-copied hash beside them
is exactly the constant that goes stale.

Two checks stand behind it. The generator refuses a blob whose size or hash differs from the pinned
values. `scripts/check-gmu-firmware.py` regenerates the C, parses the array back into bytes and re-hashes
them against the blob, then confirms the header constants and the test's edge pin agree — which is the
direction a generator bug takes (a dropped final line parses back as 32760 bytes in the negative control).
`package/test_sdm845gmufirmware.c` pins the size, the hash string, the FNV check, the first sixteen and
the zeroed tail, the four-byte alignment the word copies need, and then hands the image to the real
`Sdm845GmuBoardArenaInit`, so the image and the four windows are proven not to overlap. The SQE and ZAP
blobs are deliberately absent: they are only needed once the ring is submitted or the secure processor is
brought up, and carrying them now would be unused data in the link.

The driver does not include the generated header, which is why this seam needs a check rather than a
type. `NativeAdrenoService.cpp` declares `native_adreno_firmware_image` and its size weak and tests
their addresses at run time, so a board that names them differently links and then reports "no
embedded GMU firmware in this image" on the device with no build error to point at. The generator
therefore emits the image a second time as a link-time alias of `Sdm845GmuFirmwareImage` - one object
under two names, not a copy - and the size as a `uint64_t`, the type the driver reads; a 32-bit
definition would leave it reading four bytes nobody wrote. The SQE pair stays undefined on purpose,
which is safe because the driver computes `sqe_bytes` from it and guards the copy with `if(sqe_bytes)`.
`scripts/check-driver-symbols.py` reads the driver's declarations, requires every weak
`native_adreno_*` global to be classified as supplied or absent, and holds the two sides to the same
types and definitions, so a rename on either side fails a check instead of failing on the phone.

The alias is written twice because clang has no `alias` attribute for a Mach-O target, which is
what the kernel archive is built for: `__attribute__((alias(...)))` fails the compile with
`aliases are not supported on darwin` at the generated file's alias line. The generated source
therefore emits a `__asm__(".globl ...")` / `__asm__(".set ..., ...")` pair under `__APPLE__` and
keeps the attribute under `#else`. Both spellings are required by the checks, because either one
alone compiles on one target and not on the other; `nm` on an object built with
`--target=arm64-apple-ios17.0` lists both names at the same offset in `__const`, so it is still one
object and not a copy.

## The HFI transport's real target

`kits/AdrenoFirmware/AdrenoHfi.c` is the only executable statement of the HFI wire facts this port
has: a 120-byte table header, two queues of 1024 words, the initialise-stopped descriptor
`(1, iova + (q + 1) * 4096, 0xa00 | id, 1024, 0)` at word `6 + 12q`, read and write indices at
`v[10]`/`v[11]`, and the message header `(sequence << 20) | (count << 8) | id` with `sequence` taken
modulo 4095. It also opens with

```c
#if !defined(__aarch64__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error GMU HFI transport requires little-endian AArch64
#endif
```

which means the file has never been compiled by this repository on this host. Every host test links
`package/test_sdm845gmu_hfi.c` instead - a double that models the protocol at the API level and keeps
its ring bookkeeping in a side structure - so a change that broke the real transport would compile
and pass here and only fail on the Linux CI, which is exactly the failure mode the board tests exist
to remove.

`python scripts/check-hfi-wire.py` closes that gap twice. It cross-compiles all four kit objects
(`AdrenoHfi.c`, `AdrenoFirmware.c`, `AdrenoHfiStartup.c`, `AdrenoHfiVotes.c`) for
`--target=aarch64-unknown-none-elf -ffreestanding -std=c11 -Wall -Wextra -Werror`, which is close
enough to what XNU's build does to catch a broken intrinsic or a stray host-only assumption, and it
*requires the host target to keep failing with that guard message* - turning the `#error` into a check
that the guard is load-bearing rather than a comment. It then parses the wire facts out of the
transport and out of the host double and holds them to each other, and holds both to the board:
`HFI_BYTES 0x4000` in `package/Sdm845GmuBoardConfig.h`, the same `0x4000` in `Sdm845Gmu.c`'s
`validate()`, and the `0x20000000` HFI iova. A double that quietly disagrees with the transport makes
every other host test meaningless, which is why the two copies are compared instead of trusted.

The check prints

    ok    both copies carry the 120-byte / 6-word / 2-queue header (kits\AdrenoFirmware\AdrenoHfi.c)
    ok    all 4 kit objects compile for aarch64-unknown-none-elf (kits\AdrenoFirmware\AdrenoHfi.c)
    ok    the transport still refuses x86_64-pc-windows-msvc (kits\AdrenoFirmware\AdrenoHfi.c)
    ok: the HFI transport compiles for little-endian AArch64, still refuses the host target, and both copies carry the 120-byte / 6-word / 2-queue header whose response queue is 0xa04 on a legacy GMU and 0xa01 on a modern one, and whose indices are padded and four-word-aligned only for the family that pads them

Seventeen mutations in `work/tmp/hfi_wire_negatives.py` confirm it fails for the right reasons: a
160-byte table seed in the transport, a 168-byte one in the double, a `QUEUE_COUNT` of three in the
transport, a dropped `v[6] = 1` enable word, a `v[2] = 0xa00 | q` loop index in the double, a legacy
response id of 1, a `0x2000` HFI extent in the board header, an `0x8000` extent check in
`Sdm845Gmu.c`, a `16383` shared-extent limit in the transport, a transport with the `#error` deleted,
and the seven padding mutations below.

The first version of this check resolved a table word by substituting *its own* `QUEUE_COUNT`, so
raising the transport's `QUEUE_COUNT` to 3 changed `shared[4]` and `shared[5]` in the source while the
checker went on expecting its own 2 — the mutation passed and the check agreed with itself. It now
reads the source's `#define`s and expands them, which is the same substitution the compiler performs.

### Two queues, and the response one is the family's

The table this port published was the SM8550 kit's: `shared[1] = 168`, `shared[4] = shared[5] = 3`, and
a `v[2] = 0xa00 | q` loop over three queues. `a6xx_hfi_init()` (`a6xx_hfi.c:734-767`, and the vendor
tree's own copy at `a6xx_hfi.c:822-855`, byte-identical in shape) publishes **two**:
`table->num_queues = table->active_queues = ARRAY_SIZE(gmu->queues)` where `struct a6xx_gmu { struct
a6xx_hfi_queue queues[2]; }` (`a6xx_gmu.h:91`), so `size = 24 + 2 * 48 = 120` with `qhdr0_offset 6` and
`qhdr_size 12`. The command queue sits at `SZ_4K` with **id 0**; the response queue at `2 * SZ_4K` with
**`gmu->legacy ? 4 : 1`**, and `a6xx_gmu.c:1640` marks an a630 legacy. The id lands in the header's
`type` word as `10 << 8 | id` (`a6xx_hfi_queue_init`, `:707-732`), so this chip's firmware polls
`0xa04`.

The third queue had no counterpart anywhere: the transport itself only ever reads queues 0 and 1
(`AdrenoHfiSend` calls `valid(h, 0, …)`, `AdrenoHfiPoll` calls `valid(h, 1, …)`), which is why a
three-queue table "worked" in the double and would not have worked on silicon. The second queue's id was
the non-legacy one, so an a630 would have found `0xa01` and `0xa02` where it looks for `0xa04` — a
handshake that never completes, which is the objective's own failure mode and has no error line.

`AdrenoHfiInitializeStopped` now takes the family (`unsigned legacy`) and builds `queue_type(legacy, q)`
from `TYPE_BASE (10u << 8)`, `RESPONSE_ID_LEGACY 4u` and `RESPONSE_ID_MODERN 1u`; `valid()` checks
`m[1] != TABLE_BYTES || m[4] != QUEUE_COUNT || m[5] != QUEUE_COUNT` and the per-queue type against the
same function, so a table from the wrong family is `Corrupt` and poisons the handle instead of being
read. `package/Sdm845Gmu.c` and `package/A650Gmu.c` pass `c->legacy ? 1u : 0u`; the double and both
kit tests carry the same two-queue table, and `test_hfi.c`'s `families()` case proves the split in one
run: a modern table is `0xa01`, the same table rebuilt legacy is `0xa04`, and a hand-corrupted `0xa01`
inside a legacy handle makes `AdrenoHfiSend` return `Corrupt`.

### Only the family that pads gets padded

The same flag governs three more rules, and the transport applied all three to both families.
`a6xx_hfi_queue_write()` (`a6xx_hfi.c:64-97`, vendor tree `:26-100`, byte-identical) writes the packet
and then, **only when `!gmu->legacy`**, "cookifies" the tail — `for (; index % 4; index = (index + 1) %
header->size) queue->data[index] = 0xfafafafa;` — before storing `write_index`. `a6xx_hfi_queue_read()`
(`:26-62`) copies `HFI_HEADER_SIZE(hdr)` words and then, again only when `!gmu->legacy`, does
`index = ALIGN(index, 4) % header->size`. And the space test is `CIRC_SPACE(write_index, read_index,
size) < dwords` against the packet's own length, not its rounded-up length.

This port padded with `0xfafafafa` and advanced by the padded length for every family, and `valid()`
required both indices to be four-word aligned. On an a630 that is wrong in three ways at once: the
firmware writes an unpadded reply and advances by its own length, so the transport's read index would
land four words past the real one for any reply whose length is not a multiple of four — and a legacy
ring holding the unaligned index its own firmware is entitled to leave would be quarantined as
`Corrupt` before the reply was ever read. The five startup messages are small enough that the first
divergence would show up as a handshake that stalls rather than as a decode error.

`AdrenoHfiSend` now computes `padded = h->legacy ? count : ((count + 3) & ~3u)` and fills the tail only
inside `if (!h->legacy)`; `AdrenoHfiPoll` consumes `h->legacy ? count : ((count + 3) & ~3u)` on both its
skip and its match paths; and `valid()` refuses an unaligned index only when `!h->legacy`. The kit's own
`test_hfi.c` now runs its whole 510-case sweep twice — `reset_family(0)` and `reset_family(1)` — and its
software producer advances the way the family would, so a legacy ring is pinned to hold no `0xfafafafa`
at all and to report `shared[17] == at + words + 1`, while the modern one keeps the old pins. Two new
cases state the consequence directly: a legacy ring whose producer leaves index 1 is read without
poisoning, and the same ring has room for a one-word packet that the padded arithmetic refuses.

`scripts/check-hfi-wire.py` gained `queue_padding()`: the two family-gated length expressions, the
`if (!h->legacy)` fill, both advances moving by `consumed` (counted, not just searched, because the
skip path and the match path each carry one), the family-gated alignment guard, and the test's own
`unsigned padded=h.legacy?(words+1):((words+4)&~3u);` pin. Seven mutations cover it, including the one
that first slipped through: mutating the *skip* path's advance alone left the *match* path correct, and
a plain `re.search` for a wrong expression found nothing to complain about — the count is what makes a
single drifted path fail.

## The a630 legacy load path

The loader that arrived in round 4 was ported from the SM8550 `ShengGmu` kit, and it walks the image
as a stream of `{addr, size, type, value}` records planned across four regions. Round 15 measured the
file the board actually carries and found it is not that kind of image at all.

Its first two words are `0x00043f80` and `0x00000009`, and a block walk of them reads a record whose
address is `0x00043f80` — outside every region the planner knows — whose size is nine bytes, and whose
next header it computes wants 36,767,434,797 bytes out of the 32,752 that remain. The payload is Thumb
code: word 3 (`0xe000ed08`) is the `SCB->VTOR` literal of an exception table. So the delivered loader
would have refused this image at plan time, and no cold start could ever have run.

Upstream says why, in `drivers/gpu/drm/msm/adreno/a6xx_gmu.c` (Linux v6.6, fetched from
`kernel.googlesource.com`):

- `a6xx_gmu.c:1640` — `else if (adreno_is_a630_family(adreno_gpu)) { /* HFI v1, has sptprac */ gmu->legacy = true;`
  and the same branch allocates only a debug region: an a630 has **no icache and no dummy page**, so the
  `0x4000` and `0x60000000` windows the board's ABI asked for were an a650 requirement.
- `a6xx_gmu.c:704` — the legacy branch of `a6xx_gmu_fw_load` refuses the image above `0x8000` bytes
  (`"GMU firmware is bigger than the available region"`) and then
  `gmu_write_bulk(gmu, REG_A6XX_GMU_CM3_ITCM_START, (u32*) fw_image->data, fw_image->size)`. No record
  walk, no icache, no planner: the file *is* the TCM contents. It runs past ITCM (`GMU_CM3_ITCM_START`
  is `0x0c00`, 4096 dwords; `GMU_CM3_DTCM_START` is `0x1c00`) and the 32 KiB file ends at `0x2bff`,
  which is why one file covers both memories — and why the version word `a6xx_gmu_start` reads at
  `DTCM + 0xff8` is the file's own word 2046 (here zero, so the release waits for `0xbabeface`).

The board now states this rather than leaving it to a caller: `Sdm845GmuConfig.legacy` is set to 1 by
`Sdm845GmuBoardConfigInit` (the chip id it already pins is the a630's), validation holds a legacy image
to the log and HFI windows only, and `Sdm845GmuLoadAndStartHfi` copies the file word by word into
`GMU_CM3_ITCM_START` and reads every word back instead of planning blocks (`blocks` stays 0). The block
path remains for the a650 family, which is what it was written for.

`package/test_sdm845gmu.c` now feeds the real 32 KiB `Sdm845GmuFirmwareImage` through the real loader:
it pins the first two words and the last one, that the copy stops at the end of the file, that the DTCM
version word is the file's own zero, that the release posts `0xbabeface`, that `HFI_CTRL_STATUS & 1`
sets, and that the full cold start still sends the chip's messages 4, 3, 14 and 10. The legacy config
deliberately uses an icache and a dummy window that are *not* the a650's, so the check that a legacy
image ignores their geometry is a real one. `work/tmp/legacy_loader_negatives.py` catches ten mutations
of the loader, the tail and the test's pins, and `scripts/check-gmu-firmware.py` now also holds the
file's form and the loader's path together: it
fails if the image stops looking like the bulk-copy image (first words), if the copy leaves
`GMU_CM3_ITCM_START`, if the `0x8000` refusal goes, if the board stops declaring the image legacy, or if
the test stops pinning the first word or `blocks == 0`.

The legacy boot tail is in the same loader now, in phase 6 where the firmware is released and before the
queues are asked for in phase 7, in upstream's order (`a6xx_gmu.c:818-829`):

* **The rail request.** `a6xx_gmu_gfx_rail_on` (`:403-418`) clears `REG_A6XX_GMU_BOOT_SLUMBER_OPTION`
  (offset `0x23f8`), writes the highest level's arc vote into `REG_A6XX_GMU_GX_VOTE_IDX` (`0x23f9`,
  low byte) and `REG_A6XX_GMU_MX_VOTE_IDX` (`0x23fa`, next byte), then waits for the boot-slumber answer
  on request 22 / ack 30. The vote is `gx_arc_votes[nr_gpu_freqs - 1]`, which here is the last row of
  `AdrenoHfiStartupConfig.gpu`; `Sdm845GmuColdStart` copies it into the device before the load because a
  later `PowerGx` has no config in hand.
* **SPTPRAC.** `a6xx_sptprac_enable` (`:359-378`) returns immediately on a non-legacy GMU, otherwise
  writes `0x00778000` to `REG_A6XX_GMU_GX_SPTPRAC_POWER_CONTROL` (offset `0x81`) and waits for
  `REG_A6XX_GMU_SPTPRAC_PWR_CLK_STATUS` (offset `0x50d0`) to show `(value & 0x38) == 0x28`, that is
  `GMU_UP_POWER_STATE | SPTPRAC_GDSC_POWER_ON`. The two GX headswitch bits (`0xc0`) are *not* part of
  that mask: they come down with the answer to `GMU_OOB_GPU_SET`, which is why the board's `gx_before`
  after a cold start is `0xc0 | 0x28` rather than zero.
* **A SPTPRAC timeout is not a boot failure.** Upstream logs it and carries on to the HFI start; the
  board does the same and keeps the raw status word in `Sdm845GmuResult.sptprac_status` so a caller can
  tell that the domain never reported ready. The test runs exactly that case: with the fake pinned never
  ready, the load still reaches phase 8 with `sptprac_observed == 0`.
* **The out-of-band pair follows the device.** `Sdm845GmuLoadAndStartHfi` records `c->legacy` on the
  device, and `Sdm845GmuPowerGx` picks `GMU_OOB_GPU_SET`'s legacy 16/24 or the newer 30/31 from it
  (`a6xx_gmu.c:259-293`, `:307`). A legacy GMU never answers 30, so asking on the newer pair is a
  timeout, which one of the negative controls reproduces by dropping the branch.

## The attach join

`package/Sdm845GpuProbe.c` wants four prepared register adapters, a services pair, a carved arena, the
firmware image, the SMMU routing and the startup tables. A kernel driver has none of those; it has six
mapped windows and a clock. `package/Sdm845GpuAttach.c` is that join and nothing else: the caller passes
the windows, the two clock callbacks, the arena, the firmware pair, the root table and the startup
tables, and the module derives RSCC as the core window's tail, builds the adapters with bounds checks
and runs the probe once.

Three decisions are worth keeping:

* **RSCC is derived, not passed.** `a6xx_gmu.c` sets `gmu->rscc = gmu->base + 0x23000`, so the board
  slices its own core window instead of asking a caller to split it. The slice stops at the core window's
  end (0xd000 bytes here), which is why `SDM845_GPU_ATTACH_RSCC_BYTES` is the 0x200 the cold start's RSC
  registers actually reach (`+0x004`, `+0x101`, `+0x180..0x184`) and not a claimed 0x10000 block.
* **Two defaults, one refusal.** A zero SID becomes the measured 4 and a zero CbNDX becomes 0, because
  both have measured values. A zero root table is refused: there is no measured candidate, and a zero
  would make every later stage translate through nothing.
* **The clock has one path.** Every adapter's `wait_us` and the GMU's `services.wait_us` go through the
  caller's own callback, so the whole attach delays on the driver's clock and the host test can count it.
  An earlier revision had the span adapters ignoring the caller's clock entirely.

`scripts/check-gpu-windows.py` holds the header's six minima, the derived RSCC slice and the PDC's second
`reg` entry against `dts/sdm845.dtsi`, with the device tree as the authority, because that is where a
caller gets its windows. Measured: `ok: 7 window facts agree with sdm845.dtsi`.

The probe stops at the first stage that fails, so on a fake register file that reads as powered up the
GCC stage runs to completion (seven writes) and the GPUCC stage stops it on the CX domain's status
before writing anything. The host test pins exactly that, plus every window guard, so the join is
exercised end to end without hardware.

## The driver's GPU half compiles here now

`drivers/Adreno650` is the vendored `NativeAdreno` driver. Its GPU half -- `NativeAdrenoService.cpp`,
`NativeAdrenoGmuConfig.cpp`, `NativeAdrenoGmuPlatform.cpp` -- was written against the SM8550
`ShengGmu` ABI, and `scripts/build-adreno650.py` left all three out of the archive with a comment
saying so. That comment was honest and the consequence was not: the archive linked, `CONFIG_XNU_NATIVE_ADRENO`
loaded it, and the one file that would have called a cold start was never compiled.

Five headers in `drivers/Adreno650/` supply the ABI. None of them implements anything: each is a
translation into `package/`, so there is still exactly one GMU implementation on this board.

* `ShengGmu.h` -- the five-window enum, the eleven statuses, `ShengGmuIo`/`ShengGmuServices`,
  `ShengGmuConfig`/`ShengGmuResult`/`ShengGmuDevice`, the vote inputs, and both entry points as
  `static inline` calls into `Sdm845GmuLoadAndStartHfi`/`Sdm845GmuColdStart`.
* `ShengGmuCommandDb.h` -- the include `NativeAdrenoService.cpp:29` takes unconditionally. It carries
  no constant, because the command DB window is a caller input on this board.
* `ShengGmuSource.h` -- `SHENG_GMU_FIRMWARE_BYTES` (32768) and `sheng_gmu_firmware_sha256`, the same
  digest `scripts/gen-gmu-firmware.py` pins.
* `ShengGmuVotesSource.h` -- `SHENG_GMU_VOTES_CHIP_ID` as an alias of `SDM845_GMU_CHIP_ID`, not a
  second number.
* `ShengGmuCommandDbSource.h` -- `SHENG_GMU_COMMAND_DB_BASE 0x861E0000` and `..._BYTES 0x20000`.

**The three `__has_include` guards are why the last three files matter more than they look.**
`NativeAdrenoService.cpp:32/36/40` wraps its entire cold-start block in
`#if __has_include("ShengGmuSource.h")` and its two siblings. A missing header there is not a compile
error; it is a driver that builds, links, loads and boots nothing, without a line in the log. The
shim's job is as much to make that block exist as to satisfy the compiler.

Four defects surfaced while making the shim compile, and every one of them was real:

* **The first draft's adapter dangled.** `ShengGmuIoAdapter` pointed the board's cookie at a
  stack-local struct, so the pointer was dead the moment the call returned. Deleted: the two callback
  sets have identical signatures, so `ShengGmuBoardIo` copies `cookie`/`read32`/`write32`/`barrier`
  through and only re-slices the three windows the board's enum has (`ShengGmuGpu` and
  `ShengGmuCxMisc` are dropped -- an a630 cold start never touches them, and
  `Sdm845GmuIo.bytes` has no slot to hold them).
* **`ShengGmuDevice` cannot be the board's struct.** The driver stores a five-window `ShengGmuIo` and a
  `ShengGmuServices` that carries `sha256`; `Sdm845GmuDevice` holds three windows and no hash callback.
  A `typedef` produced `assigning to 'Sdm845GmuServices' from incompatible type 'ShengGmuServices'`,
  so the shim defines its own device and translates across the boundary -- `poisoned` and
  `boot_attempted` included, so a GMU that faulted once is not retried behind the driver's back.
* **`AdrenoHfiStartupArgument` does not exist.** The kit's enum is
  `Success/Invalid/Busy/Poisoned/ClockError/WaitError/Timeout/PlatformFault/TransportError`.
* **`{0}` is a warning in C++ under `-Werror`.** `(T){}` is a GNU extension there and a
  missing-field-initializer elsewhere, so `SHENG_GMU_ZERO(type)` picks `type{}` in C++ and
  `(type){0}` in C.

The shim also found a bug in the driver itself: `gmu_device_` was declared and read but never filled.
`bind()` filled `gmu_io_` and `services()` filled a local, and nothing copied either into the device
that `ShengGmuColdStart` is handed, so the cold start would have refused with `Argument` before
touching a register. `NativeAdrenoService.cpp` now assigns both immediately before the limits, with a
comment that says why.

Two claims in the shim are deliberately weaker than the SM8550 kit's, and both are recorded rather
than papered over. There is no `sha256` call on this path, so `complete_hash_verified` is always `0`:
the a630 loader copies 32 KiB straight into ITCM and reads every word back, which is a different
proof, not a missing one. And `SHENG_GMU_COMMAND_DB_BASE` is inferred, not measured: the live FDT's
`/soc/qcom,cmd-db@861e0000` declares `reg = <0xc3f000c 0x8>` -- eight bytes for a 144-byte header --
and the unit address it does publish sits inside the board's own `removed_region`
(`0x85fc0000+0x4b40000`). The extent comes from upstream's `aop-cmd-db-mem@85fe0000`, used as an
upper bound; over-stating is safe because `Sdm845CmdDb` range-checks every access, under-stating
would truncate the walk.

`scripts/check-gmu-abi-shim.py` holds all of it: every `ShengGmu*`/`SHENG_GMU_*` name the driver uses
is defined by one of the five headers, the window order and the three mapped windows, the eleven
statuses, `complete_hash_verified = 0`, `legacy = 1` as the last assignment before `return built;` in
both config translators, the two-language zero macro, the digest and length against
`firmware/a630_gmu.bin`, the chip id against `Sdm845Gmu.h`, the command DB window against the board's
carve-out, and that `NativeAdrenoService.cpp` both includes `ShengGmuCommandDb.h` before the guards
and assigns `gmu_device_.io`/`.services`. Measured: `ok: drivers/Adreno650's 5 shim headers define all
23 ShengGmu names the driver uses, the five-window order with 3 mapped, the eleven statuses and both
entry points, report complete_hash_verified = 0 and legacy = 1, and carry this board's numbers
(32768 bytes, digest b0..1f, chip id 0x06030001, command DB 0x861e0000+0x20000 inside
removed_region); the allocator offers both memory profiles (a650 icache 0xffc000/debug 0x7000 at
0x60400000, a630 icache 0x10000/debug 0x4000 at 0x6000c000), picks one from the chip id's major 6
minor 3, the assembler reads the layout instead of a second copy of the numbers, and the service
passes 0x06030001 into it`. Twenty-nine mutations under `work/tmp/shim_negatives.py` fail it,
including the three that would have made this round's work cosmetic: a firmware length copied from the
SM8550 kit, a window enum in the board's order, and the device left empty before the cold start.

What this does not prove: the three `.cpp` files were never compiled here. They need
`IOKit/IOTypes.h` and `.cache/xnu-work`, neither of which exists on this host -- that build is the
Linux CI's. The local evidence is `work/tmp/shim_smoke.c`, which links the shim against the real
`Sdm845Gmu.c`, `Sdm845CmdDb.c` and `Sdm845GmuBoardConfig.c` and runs as both C11 and C++17 under
`-Wall -Wextra -Werror`.

### The memory profile is the family's, not the driver's

Making the GPU half compile exposed a second mismatch, and this one would have stopped the first real
cold start on a size check rather than a link error. `NativeAdrenoGmuDefaultSizes()` returned the
**a650/a660** layout -- icache `0xffc000`, dummy `0x4000`, debug `0x7000`, log and HFI `0x4000` -- with
five fixed IOVAs, debug at `0x60400000`. `NativeAdrenoGmuConfig.cpp` then held its own second copy of
those five numbers in a local `enum` and refused to assemble anything that did not match them. But an
a630 allocates neither an icache payload nor a dummy: `a6xx_gmu_memory_alloc(gmu, &gmu->debug, SZ_16K,
0, "debug")` at `a6xx_gmu.c:1644-1645` is the only payload a legacy port gets, 16 KiB with **no fixed
address**, and `Sdm845Gmu.c:200` refuses a legacy boot whose debug span is not exactly `0x4000` bytes
with a nonzero IOVA, while `Sdm845GmuBoardConfig.c:77` serves the debug buffer by aliasing the dummy
span. So the driver would have assembled a config the board rejects, and the assembler would have
rejected the a630 layout first anyway.

The fix is three changes and one principle. `NativeAdrenoGmuSizes` now carries `debug_iova`, because
the address is a property of the family rather than of the caller; `NativeAdrenoGmuLegacySizes()`
returns `{0x10000, 0x4000, 0x4000, 0x4000, 0x4000, GmuLegacyDebugIova}` and
`NativeAdrenoGmuSizesForChip(chip_id)` picks between the two with `adreno_is_a630_family`'s test
(`major==6 && minor==3`); and `NativeAdrenoGmuMemoryLayout` now records the five sizes it actually
reserved, so `NativeAdrenoGmuConfig.cpp` reads `layout.debug_bytes` instead of owning a copy. The
principle is the lesson: **a second copy of a number is a second place for it to be wrong**, and that
copy is precisely what made the a630 profile invisible -- the driver would have refused it before the
board ever saw it, and the refusal would have looked like a board bug.

Two honest differences from Linux, both written down rather than hidden. This port keeps all five
spans where a6xx keeps three, because `Sdm845Gmu.c`'s `validate()` requires four page-aligned
non-overlapping spans with nonzero IOVAs and the cold start zeroes them; a legacy image never writes a
firmware block into the icache, so its `0x10000` is inert. And because the allocation order here is
dummy, log, HFI, debug rather than a6xx's icache, dummy, debug, log, HFI, the legacy debug span lands
at `0x6000c000` where Linux would place it at `0x60004000`. Only the address differs: every span is
still inside the aperture, page aligned and disjoint, which is all the firmware is told. Whether INIT's
debug address must be nonzero at all on this chip is **not measured**; the board's comment claims INIT
tells the firmware where its log is, and this port keeps that claim rather than quietly dropping the
span.

`NativeAdrenoGmuContext` grew a chip-id overload (`bringUp(..., uint32_t chip_id, ...)` plus
`NativeAdrenoGmuContextBringupChip`/`...RoutesChip`), and `NativeAdrenoService.cpp` now passes
`SHENG_GMU_VOTES_CHIP_ID` into it with a comment saying that without the id this board would map a
layout its own cold start refuses. `chip_id == 0` keeps the a650 profile, which is what the driver's
own host tests pin.

Those tests were updated with the code: `test_gmuconfig.cpp` lost a stale `NativeAdrenoGmuDefaultSizes(0x10000)`
argument (the function never took one) and gained a legacy assembly case; `test_gmumem.cpp` gained a
legacy layout block pinning `0x6000c000`/`end_iova == 0x6000d000` and a `NativeAdrenoGmuSizesForChip`
case for both families; `test_gmumap.cpp` gained the sixth initializer its brace list needed. They
**cannot be run here** -- `NativeAdrenoMemory.cpp` needs `IOKit/IOBufferMemoryDescriptor.h` and the
fixture needs `posix_memalign` -- but they do **parse**, which is more than round 54 could claim.
`work/tmp/host_syntax.py` syntax-checks twenty-seven driver sources and tests against a few dozen
lines of stand-in headers in `work/tmp/stub/`, under `-Wall -Wextra`; the check is deliberately not
wired into `scripts/run-checks.py`, because it proves only that the code still parses, not that it
links or runs.  The files it cannot reach are the ones that need the full IOKit class library
(`IOService`, `IOUserClient`, the memory descriptors) or XNU's `kern/` headers; the list of what it
does reach grew from eleven to twenty-seven this round after `boolean_t` and the PM4 kit were added
to the stub include path. The evidence for this section's *values* is
`scripts/check-gmu-abi-shim.py`'s new `check_memory_profile`, which pins both profiles' numbers, the
`major==6 && minor==3` test, the `debug_iova` threading into the debug selection and `end_iova`, the
absence of the `0xffc000`/`0x7000` literals in `NativeAdrenoGmuConfig.cpp`, and the chip id reaching
`bringUp`. Eleven mutations cover it, all caught.

### Nothing voted the GPU clock

`package/Sdm845Gcc.c` votes six branches and `package/Sdm845Gpucc.c` brings up the CX GDSC, the
`gmu_clk_src` row and two branches, and both had host tests and a checker. The driver called neither.
It bound the GMU window and walked straight into the SMMU and the cold start, so on a cold board the
first GMU register write would have landed on a clock tree that was never enabled -- and a gated clock
does not fault, it ignores the write, so the symptom would have been a cold start that hangs with no
error line anywhere. Nothing in the driver looked wrong at review time: the missing piece was an
absence, and absences do not show up in a diff.

The join is `drivers/Adreno650/ShengGmuClock.h`, header-only, because the driver owns its own windows:
this board publishes no clock-controller service (the three IOKit personalities in `Info.plist` are the
GPU, the SMMU and the GMU), so `NativeAdrenoService.cpp` maps GCC `0x100000+0x1f0000` and GPUCC
`0x5090000+0x9000` itself with `IODeviceMemory::withRange`, exactly the way the command DB already
reaches its range. Both windows and their sizes are in `ShengGmuClockSource.h` and are **measured**,
not inferred: they are the two `reg` properties of `clock-controller@100000` and
`clock-controller@5090000` in `dts/sdm845.dtsi`. The sizes are also the minimums each module needs --
the highest GCC register is `0x71018` (`Sdm845GccGpuSnocDvmCbcr`) and the highest GPUCC register is
`0x1540` (`Sdm845GpuccCxStatus`), and the checker compares the window against those two constants
rather than against a number it carries itself.

`ShengGmuClockPowerUp()` keeps the order the board header demands: `Sdm845GccEnableGpu()` first, and
`return -1` on anything but `Sdm845GccSuccess` before `Sdm845GpuccBringUp()` is called once. A branch
that never reports halt-clear is a `Timeout`, not a warning -- the caller must not program GPUCC on top
of it. The 200 MHz `gmu_clk_src` row off `GPLL0_DIV` belongs to `Sdm845GpuccBringUp()`; the join never
configures PLL1 and never spells the row, so the 500 MHz PLL1 path stays the board's business.

`tests/host/clock_smoke.c` runs seven cases over a fake register file, in **both** languages because the
header is C and the driver is C++: a cold board reaching all six branches and `rcg_cfg_after == 0x602`
with PLL1 untouched; a stuck `SnocDvm` returning `Timeout` with **zero** GPUCC writes and reads and
GDSCR still `0x00222001`; a GPUCC failure reported apart with the GCC votes not rolled back; an I/O
error; the two argument refusals; the bounds checks a base-only window needs (unaligned, one byte
short, at the end); and a window with no wait callback. `scripts/check-gmu-clock-order.py` pins the
order, the refusals, the bounds checks, the call site and the smoke test's own assertions;
`work/tmp/clock_negatives.py` mutates each of those twenty ways and every one is caught. Six of those
mutations found real holes in the checker: the top-register rule was comparing against the tree's number
instead of the constant actually mapped, `defines` could not see enum members (the board's offsets are
enumerators), the bounds rules were whole-file so one function satisfied both, `IODeviceMemory::withRange(`
also matched the command-DB mapping, and two smoke assertions appeared in several cases so deleting one
in the right case passed.

The first real Linux compile of `drivers/Adreno650` then found two more, both invisible to this host's
parse-only check: the join's fallback wait spun on a `volatile` counter, which clang 18 rejects with
`increment of object of volatile-qualified type 'volatile unsigned int' is deprecated
[-Werror,-Wdeprecated-volatile]`, and the service's clock log printed `clocks.writes`, a field the GPUCC
result does not have (`no member named 'writes' in 'Sdm845GpuccResult'`). The first is now an ordinary
loop whose body holds the fence; the second prints `clocks.polls`, which is what the GPUCC module counts.
`check-gmu-clock-order.py` gained two rules for exactly these: no `for (volatile` in the join, and every
`branches.*`/`clocks.*` field the log reads must exist in the corresponding result struct; the negative
suite grew to twenty-two and both new cases are caught.

### The cold start leaves the GX domain off, on purpose

`Sdm845GmuPowerGx()` has existed since the legacy boot tail landed: it sends HFI id 30 with the level,
takes the `GMU_OOB_GPU_SET` handshake (16/24 on this chip, 30/31 on a newer one), and reads
`GMU_SPTPRAC_PWR_CLK_STATUS` back to prove the rail came up. `package/test_sdm845gmu.c` exercises it
three ways and `package/test_sdm845gpupath.c` walks it end to end. Nothing in `drivers/` called it.

That is not a cosmetic gap, because a cold start **deliberately** leaves GX collapsed: the boot slumber
vote at the tail of the legacy path asks the firmware to keep the rail down until someone turns it on.
So the driver's next lines -- allocate the ring, install the SQE image, start the CP -- write into a
powered-down domain. On this chip those writes do not fault. They are dropped, and the CP then waits
forever for a buffer nobody filled: a bring-up that hangs with no error anywhere, which is the same
shape of failure as the missing clock vote above and just as invisible in a diff.

The someone is upstream's `hw_init()`, which opens with the comment "Make sure the GMU keeps the GPU on
while we set it up" and calls `a6xx_gmu_set_oob(&a6xx_gpu->gmu, GMU_OOB_GPU_SET)`, refusing the rest of
the bring-up if that fails. The level it powers at is the **fastest** OPP, because
`a6xx_gmu_pwrlevels_probe()` ends with `gmu->current_perf_index = gmu->nr_gpu_freqs - 1` over a table
whose last entry is 710 MHz -- index 7, not a middle level that would come up at three quarters of the
rate the OPP table promises.

`drivers/Adreno650/ShengGmuPower.h` carries that as `SHENG_GMU_BOOT_PERF_INDEX 7u` plus two inline
translations, `ShengGmuPowerGx()` and `ShengGmuSetFreq()`, which go through
`ShengGmuBoardDevice`/`ShengGmuCopyDevice` like the rest of the shim -- the copy-back matters because a
refused vote can still have poisoned the HFI queues or consumed the one startup attempt, and a retry that
forgot either would re-enter a sequence the firmware has already seen. `NativeAdrenoService.cpp` calls it
after the cold start and before the ring, and the chain below is now gated on `gx_on` rather than on
`started` alone, so `ready_` can no longer be set with the rail down.

`tests/host/power_smoke.c` pins the level, the two argument refusals on both entry points, the
`StateMismatch` a device without a completed startup gets, the `Argument` an out-of-range level gets, the
`Poisoned` a poisoned device keeps across the crossing, and that no refusal wrote a register. It builds as
C and as C++, because the driver that calls the header is C++.
`scripts/check-gmu-power-on.py` holds the level, the translations, the refusals, the call site's order and
the `gx_on` gate; `work/tmp/power_negatives.py` mutates each of those sixteen ways and every one is
caught. Two of those mutations found real holes: the status rule accepted any call to the board function
even when the join then invented its own return value, and the gate rule matched
`!gx_on` as a prefix, so `!gx_on_seen` passed.

### The chip decides the packet stream, and the CP needs its own address space

Two more places in the driver assumed a newer chip without saying so.

The first is `NativeAdrenoCpInitConfig.generation`. `NativeAdrenoCpInit::run()` treats it as a
switch: `6` means the a6xx sequence, anything else means the a7xx one. Both construction sites
passed a literal `0`, and a zero there is not "unset" -- it is the answer "not an a6xx". On this
board that would have sent `CP_THREAD_CONTROL` followed by a 7-word `CP_ME_INIT` and a power-up
register list, where `a6xx_cp_init()` sends one 8-word `CP_ME_INIT`
(`0x0000002f`, `0x00000003`, `0x20000000`, then four zeros) and no thread control and no list at
all. The packet stream would have described a GPU this board does not have, and the first
symptom would have been a CP that never starts with no register obviously wrong.

`drivers/Adreno650/ShengGmuGeneration.h` answers the question once:
`ShengGmuCoreGeneration(chip_id)` returns `6` when the major nibble is 6 and `7` otherwise, with
`ShengGmuIsA6xx()` for callers that only want the yes/no. `NativeAdrenoGpuConfig` carries the chip
id, `NativeAdrenoGpu.cpp` derives the generation from it, sets it on the ring before `attach()`
(the prologue, the fence form and `CP_RB_CNTL`'s NO_UPDATE are all generation-dependent), and
passes it into its `NativeAdrenoCpInitConfig`. `NativeAdrenoService.cpp` does the same for the
ring it owns, and skips both the a740 power-up-list build and its publish when the generation is
6 -- an a630 takes no list.

The second is the GPU's address space. `gpu_context_ready_` was declared, read once, and never
set, so the whole ring/SQE/CP branch was dead code: every boot stopped at "the GPU context
(iommus 0/1) is not built". The four IOVAs the branch used were literal zeros, and the ring mapped
into the GMU context's VM. That is the wrong space as well as an empty one: the GMU's streams are
`iommus = <&adreno_smmu 5>` and carry the firmware's traffic, while the ring, the SQE image and
the power-up list are read by the CP through the GPU's own streams, `iommus = <&adreno_smmu 0>`.
So the join calls `NativeAdrenoGpuContextBringupRoutes()` with stream id **0** -- not the
GMU's stream, which the node's own `iommus` supplies -- then takes the four addresses from
`NativeAdrenoGpuContextBuffers()`: buffer 0 is the SQE, 1 is the ring, 2 is memptrs and 3 is the
power-up list. `fence_iova` is buffer 2 and not a fourth allocation because the ring's fence word
is memptrs `+4`. Everything downstream (`ring_.attach`, the pwrup mapping, `execbuf_->attach`,
`core_->open`) uses `NativeAdrenoGpuContextVm()`.

`scripts/check-gpu-context-join.py` holds the formula, the two construction sites, the
setGeneration-before-attach order, the `generation != 6` guards, the buffer-to-address order, the
stream id and the absence of any remaining `vm_.map(&ring_mem_...)`; `work/tmp/gpu_context_negatives.py`
breaks each claim in turn and all seventeen are caught. `work/tmp/host_syntax.py` now also parses
`NativeAdrenoGpu.cpp`, so a typo in the generation threading fails on this host.

### The SQE image is not the file the vendor partition stores

`firmware/a630_sqe.fw` is 31,980 bytes, and the first four are a header. Linux's
`adreno_fw_create_bo()` allocates `fw->size - 4` and copies `&fw->data[4]`, so a port that maps the
file whole starts the SQE on `0x00000000` and shifts every instruction by one dword -- a failure that
produces no register dump, only a hung CP. The payload is 31,976 bytes with its own hash, and
`scripts/gen-sqe-firmware.py` commits both numbers: it verifies the file and the payload, strips the
header, and emits `Sdm845SqeFirmware.c` with the bytes, the length, an FNV-1a for cheap host
assertions, the SHA-256 and the version word.

The version word is the second trap. It is `0x016EE187`, i.e. 1.87, and Linux's
`a6xx_ucode_check_version()` refuses an a630 image below `0x190` unless it carries the patched-nibble
marker, because that gate exists to protect the `WHERE_AM_I` opcode. This port never emits
`WHERE_AM_I` -- `NativeAdrenoRing.cpp`'s a6xx prologue is two CCU invalidates and, on a table switch,
the SRAM-init sequence -- so 1.87 is usable here and the reason is written down rather than assumed.
The day someone adds that opcode, `scripts/check-sqe-firmware.py` will already be asserting the gap.

The hand-off itself had the same shape as the other three joins: the driver declares
`native_adreno_sqe_firmware_image` and `_size` weak, so an archive without the generated object links
fine, copies nothing, and still writes `CP_SQE_INSTR_BASE` -- a valid address full of zeros. The
service now refuses that case with `no SQE image, the CP would fetch zeros` before the CP start, and
`scripts/check-driver-symbols.py` classifies all four weak globals as supplied by the two generated
images (none absent), so a renamed definition is a check failure rather than a quiet skip.

### The interrupt set is the core's, not the driver's

`drivers/Adreno650/NativeAdrenoIrq.h` carried both sets from the start and said why
in a sentence no call site obeyed: "Writing the A7XX set on an A6xx core leaves the
two IB interrupts masked, which is how a hang shows up as 'the fence never came'
rather than as an interrupt."  Both call sites — `NativeAdrenoGpu.cpp`'s own
bring-up and the service's CP start — took the default overload, which is the A7XX
set.  On this chip the CP would still start (the ring prologue and `CP_ME_INIT` are
writes the CP performs whether or not anyone is listening), and then the first
submitted buffer would never raise `CP_IB1`/`CP_IB2`; the fence would simply stop,
with no interrupt logged and no error returned, because the CPU never hears about
the completion it is polling for.

The A6XX set is eleven terms and sums to `0x03d0e242`: AHB, ATB async, CP_HW,
**CP_IB1**, **CP_IB2**, CP_PM4, CP fence, ATB bus, hang, UCHE OOB and UCHE trap.
The a7xx set adds CP_SW, GPC, CP_RB_DONE_TS, TSB_WRITE and FUSE and drops the two
IB bits — five bits a6xx has no use for, two it cannot do without.  `CP_RB` on a6xx
shares CP_PM4's bit position, which is why the two sets are not a superset
relationship.

Both call sites now pass `generation==6` from `ShengGmuCoreGeneration(...)`, and the
CP-started log line prints `irq_.enabled()` instead of the a7xx constant — it used
to say "interrupts masked" while printing an enable register.  `scripts/check-irq-mask-generation.py`
parses both masks, pins `kEnableA6xx == 0x03D0E242`, and checks every bit in both
directions, both overloads' declarations, both call sites, the log text and the
absence of a bare `programMask(nullptr)`; twenty mutations under
`work/tmp/irq_mask_negatives.py` fail it, including one per IB bit and one per
a7xx-only bit.

#### An enabled mask with nothing behind it is worse than no mask

Choosing the right set was only half of it.  `programMask` writes `RBBM_INT_0_MASK`
and reads it back; nothing in this driver has ever called `NativeAdrenoIrq::handle`,
which is the only code that reads `RBBM_INT_0_STATUS` and writes `RBBM_INT_CLEAR_CMD`,
and no IOKit interrupt source is installed anywhere under `drivers/Adreno650`.  The
GPU's line (`interrupts = <0x0 300 0x4>` in the SoC dtsi) is level-triggered, so the
first `CP_IB1` would leave the line high with nobody to clear it — the machine would
see a permanent interrupt storm at exactly the moment the CP first completed a buffer,
and the log would say the CPU had enabled interrupts successfully.

`programMask(programmed, a6xx, serviced)` now says whether anything is going to
service the line.  With `serviced == false` it programs zero and reports zero; both
call sites pass `false` and say why in a comment, and the CP-started line prints
`interrupt mask=%08x (no source installed; polling)`.  The port polls its fences
through `NativeAdrenoRing::wait`, so a zero mask costs nothing today; when an
interrupt source is installed, the call site flips to `true` and the checker's last
rule — which fails if `registerInterrupt` or `getInterruptHandler` ever appears —
stops the policy from outliving its reason.

### The ring's NO_UPDATE switch was a dead boot argument

`NativeAdrenoRing::program()` writes `CP_RB_CNTL` from a cached `control_` word that
`attach()` fills, then ORs `RingNoUpdate` (bit 27) in only for generation 6 and only
when the diagnostic boot argument `alioth-gpu-no-update` is set.  The expression that
did this read

    const uint32_t control=control_?control_:(ilog2(...))|(generation_==6 && noUpdate?RingNoUpdate:0);

— so the boot argument was unreachable: `attach()` always fills `control_`, the
`control_ ? control_ :` branch always wins, and the bit could never be set.  Keeping
the bit OFF is the correct default (`fix122` measured a ring that looked full after one
submission when it was on, because this part's CP does keep writing its read-pointer
shadow), but a diagnostic switch that cannot be switched is not a default, it is dead
code.  `drivers/Adreno650/tests/test_ring.cpp` also still expected the bit in the default
a6xx word — a test that would have failed the first time anyone ran the driver's own host
tests, which nothing on this host or in CI does.

`NativeAdrenoRing` gained `bool no_update_` and `setNoUpdate(bool)`, `program()` now
computes `control_ | ((generation_==6 && (no_update_ || noUpdate)) ? RingNoUpdate : 0)`,
and the host test pins both words: the default one without bit 27 and the override one
with it.  `scripts/check-ring-no-update.py` holds the whole story — the header's member
and setter, `attach()` never baking the bit into the cached word, `program()` OR-ing
the override rather than being shadowed by the cache, the boot-argument read, and the
two test expectations; thirteen mutations under `work/tmp/ring_no_update_negatives.py`
fail it.

### The shadow read was justified by a different chip

The paragraph above used to say the reason the bit must stay off was that "a part with
hardware APRIV must let the CP keep writing its read-pointer shadow".  That reason is
wrong twice over, and the second way is the interesting one.

Wrong the first way: this chip is `0x06030001`, and Linux's own table says it has no
hardware APRIV at all.  `adreno_device.c:372-389` is the a630 entry —

    { 0x06030001, 0x06030002, &a630_info, ... }
    ADRENO_6XX_GEN1, .revn = 630, .fw = {a630_sqe.fw, a630_gmu.bin}, .gmem = SZ_1M,
    .quirks = ADRENO_QUIRK_HAS_CACHED_COHERENT,

— and `ADRENO_QUIRK_HAS_HW_APRIV` is not in it.  The a650 entry (`:407-428`) and the a660
entry (`:429-444`) carry the quirk; this one does not.  `a6xx_gpu_init` turns that into
`hw_apriv = !!(info->quirks & ADRENO_QUIRK_HAS_HW_APRIV)` (`a6xx_gpu.c:2339-2340`), so
mainline writes `CP_RB_CNTL | AXXX_CP_RB_CNTL_NO_UPDATE` here (`:1399-1403`), allocates no
`shadow_bo` (`:1152`, which needs `hw_apriv || has_whereami`), writes no `CP_RB_RPTR_ADDR`,
and `a6xx_get_rptr` polls the register (`:2167`).  `has_whereami` cannot save it either:
it needs an SQE whose low twelve bits reach `0x190` (`:1089-1094`) and this board ships
`0x016EE187`.

Wrong the second way, and the one that matters: the comment above `program()` used to
resolve that contradiction by asserting that "this board's A650 carries
ADRENO_QUIRK_HAS_HW_APRIV (a6xx_catalog.c, chip id 0x06050002)".  Chip `0x06050002` is
not this board.  The code was right — `fix122` measured the CP writing the shadow here,
with `NO_UPDATE` set, the shadow stayed at zero and the ring looked full after its first
submission — but the *justification* named another part's table entry, so nothing about
it could be checked against this one, and it silently contradicted the enum comment two
hundred lines above it that said the opposite.

The fix is a claim that can be checked: the shadow is read because it was measured on
this silicon, the chip id is named, and the a650 quirk is named only to say it is absent.
`readRptr()`'s comment now carries the measurement (`[gpu wptr] writes=6, CP_RB_RPTR
stuck at 0x68, [swap queue] no-request=131`) and the chip id, and
`scripts/check-ring-no-update.py` fails if either goes missing, if `0x06050002`,
`0x06050001` or `a6xx_catalog.c:1061` appear anywhere in the three files, or if
`ADRENO_QUIRK_HAS_HW_APRIV` appears on a line that does not deny it.  It also fails when
`test_ring.cpp`'s PASS line goes back to claiming the ring takes `NO_UPDATE`, which the
default word has not done since the paragraph above was written.

The general lesson, which cost a round to learn: a comment that cites a table entry
belonging to another chip is not evidence, it is a plausible-looking guess.  When the
driver's behaviour is right for a reason the upstream source does not predict, the honest
record is the measurement — with its numbers — and an explicit note that upstream would
do something else.

### The read pointer was read through a stale cache line

`NativeAdrenoRing::readRptr()` asked the fence page for the CP's read pointer on
generation 6 and on the secondary and preempt rings.  The secondary and preempt arms
invalidated the page first; the generation-6 arm did not:

    if(fence_ && generation_==6) {
        const uint32_t shadow=fence_[0];        /* no cache_.acquire() before this */
        ...
    }

Neither the ring nor the fence page is write-combined — `git grep makeWriteCombined`
over `NativeAdrenoService.cpp` and `NativeAdrenoRing.cpp` finds nothing — so the fence
page is ordinary cacheable memory, and `attach()` has just filled it from the CPU with
`for(size_t i=0;i<fence_bytes_/4;++i)fence_[i]=0;`.  A clean cached line is a HIT, so
`fence_[0]` kept returning that zero no matter what the CP wrote.  The consequence is
a stall with no error line: `used=(next_-rptr)&mask` grows with every submission, the
ring never reuses a word, and once the write pointer wraps the next submission returns
`kIOReturnNoResources` — the ring looks full because the driver never saw it drain.

Every other reader of that page in the same file already invalidated first — `wait()`
(`:749`), `observeFence()` (`:731`), `fenceValue()` (`:578`), `timeline()` (`:568`),
`resetExecutedTable()` (`:463`), `executedTable()` (`:473`), and `readRptr()`'s own
secondary arm (`:175`).  The generation-6 arm was the single exception, which is why
nothing else in the file showed the bug.

The fix is one arm instead of two: `from_page` names all three cases, and the
invalidate happens before the word is read.

    const bool from_page=fence_ && (generation_==6 || secondary_ || preempt_);
    if(from_page) {
        if(cache_.acquire(cache_.cookie,fence_,fence_bytes_))return poison();
        const uint32_t shadow=fence_[0];
        if(shadow>=ring_bytes_/4)return poison(); /* unusable read pointer */
        *value=shadow;rptr_shadow_=shadow;return kIOReturnSuccess;
    }

The invalidate is page-granular because it has to be: `acquireDeviceWrites()` refuses
`(offset|bytes)&4095`, so the call covers `fence_bytes_` exactly as `fence_acquire`
does.

Invalidating a page the CPU has just dirtied creates the mirror-image bug, and the
first version of this fix had it.  An invalidate DISCARDS a dirty line without writing
it back, so `attach()`'s zeroing — and the ring's starting read pointer inside it —
would have been thrown away and the CP would have inherited whatever the page held from
the previous boot.  `attach()` therefore publishes the fence page before `program()`
calls `readRptr()`, and `attachSecondary()` publishes both pages it zeroes.  `restart()`
and `restartSecondary()` already did this, for the same reason; `attach()` was relying
on the generation-6 read never invalidating.

The host fakes had to widen: they asserted one publish size (`bytes==32768`), and a
4096-byte fence publish tripped that `CHECK` in `test_cpinit.cpp`, `test_client.cpp`,
`test_userclient.cpp` and `test_gpu.cpp`.  Two cases also failed the *first* publish
(`fail_publish=1`), which after this change would fail `attach()` instead of the ring
commit they meant to break, so both became relative (`peer.publish+1`), and
`test_ring.cpp`'s first case now pins `peer.publish==2` — the fence page from
`attach()`, then the ring from the submission.

`scripts/check-ring-no-update.py` gained three rules and nine mutations under
`work/tmp/ring_rptr_negatives.py` fail them: `readRptr()` must invalidate before it
reads `fence_[0]`, the invalidate must cover the whole page, and both attach paths must
publish what they zeroed — the fence page in `attach()`, the fence page and the ring in
`attachSecondary()`.  The `from_page` predicate is pinned too, because narrowing it back
to `generation_==6` is exactly how the bug was written the first time.

### `a6xx_idle()` was one bit of one register

`NativeAdrenoRing::idle()`'s doc comment claimed to be `a6xx_idle()`, and the service
calls it right after the CP-start fence with a comment calling it "the second half: the
fence says the packet ran, the idle word says the core finished with it".  What it
actually tested was

    if(!(status&GpuBusyIgnAhb))return kIOReturnSuccess;

with `GpuBusyIgnAhb=1u<<23`.  Linux's `a6xx_idle()` is two functions, and the second one
(`_a6xx_check_idle`, `a6xx_gpu.c:18-34`) asks three questions:

    /* Check that the GMU is idle */
    if (!adreno_has_gmu_wrapper(adreno_gpu) && !a6xx_gmu_isidle(&a6xx_gpu->gmu))
        return false;
    /* Check tha the CX master is idle */
    if (gpu_read(gpu, REG_A6XX_RBBM_STATUS) & ~A6XX_RBBM_STATUS_CP_AHB_BUSY_CX_MASTER)
        return false;
    return !(gpu_read(gpu, REG_A6XX_RBBM_INT_0_STATUS) & A6XX_RBBM_INT_0_MASK_RBBM_HANG_DETECT);

The middle test is the one that reads as a trap in hindsight: it is a **negated** mask,
so every bit of `RBBM_STATUS` has to be clear *except* `CP_AHB_BUSY_CX_MASTER` (bit 0).
The port tested bit 23 (`GPU_BUSY_IGN_AHB`) — one of the roughly twenty busy bits, and
not the one the driver allows to stay set.  A CP that had written its timestamp but left
UCHE, RB, SP or the CX master busy therefore answered "idle", and the next packet went
into a busy core.  The same bit value appears in two different registers (`0x00800000` is
`GPU_BUSY_IGN_AHB` in `RBBM_STATUS` at `0x0210` and `GPUBUSYIGNAHB` in the GMU's
`GPU_GMU_AO_GPU_CX_BUSY_STATUS` at `0x930c`), which is how a plausible-looking single-bit
check can be wrong twice over.

The GMU's busy status lives in the GMU core window, not the GPU one, so the ring cannot
reach it through its own `io_`.  `idle()` now takes a second adapter,
`NativeAdrenoRingGmu`, the same shape `hwcg()` and `counters()` already use for their GMU
dword, and the service builds it from `gmu_io_` when the cold start bound it.  A null
adapter is a GMU that was never initialized, which `a6xx_gmu_isidle()` also calls idle
(`if (!gmu->initialized) return true;`, `a6xx_gmu.c:1028`).  The register is addressed as
`0x930c * 4u` bytes because `gmu_read()`/`gmu_write()` add `4 * offset` to the window
base — the raw dword number would read a different register, which is the same mistake
`counters()` documents for `0x930e` and `0x5041`.

The host case pins each condition separately, because the point is that they are
independent: the GMU bit alone blocks (with a clean GPU window), `GPU_BUSY_IGN_AHB` and
`UCHE_BUSY` each block, bit 0 alone does not, a latched `RBBM_HANG_DETECT` blocks, a null
adapter passes, and a failed GMU read is poison rather than a timeout.  The checker
requires the comparisons themselves (`cxbusy&GmuGpuBusyIgnAhb`,
`status&~CpAhbBusyCxMaster`, `interrupts&RbbmHangDetect`), not the enum names — the first
version of those rules accepted a body that still declared the constants and never used
them, which a mutation deleting just the `if` line exposed.

### The Linux pipeline is green

The first fully green run of `.github/workflows/format2.yml` is
[46335364744](https://github.com/keyfan/UniXNU-enchilada-fmt2/actions/runs/46335364744)
on `327cd6b`; all sixteen steps passed, including the six that had never run
before: `Select the defconfig`, `Check the selected configuration`,
`Fetch modules (writes unixnu.lock)`, `Assemble the build tree`,
`Validate the porting record and the resolved feed set` and `Upload the lock
file`.  That is the local `unixnu status` / `defconfig` / `fetch` / `tree` chain
running against the published repositories on a clean checkout, which is the
condition the migration record asked for.

Getting there took four failures, and every one of them was something a Windows
run cannot see:

1. The workflow carried its own hand-written clang matrix, and the copy had
   drifted: `test_sdm845displaybringup` still linked its old set, so the Linux
   linker reported three undefined references (`Sdm845CornerVoteRate`,
   `Sdm845RscDefaultConfig`, `Sdm845CornerVoteAttach`) that every local run
   passed.  The table now lives in `scripts/run-board-tests.py`, and the
   workflow calls that script.
2. `package/Sdm845Ufs.c`, `Sdm845DsiPanel.c` and `Sdm845Gmu.c` named `NULL`
   without including `<stddef.h>`: the Windows headers pull it in through
   another include, the runner's clang does not.  All three include it now, and
   `check-porting.py` refuses a source that says `NULL` without one of the four
   headers that define it.
3. `clock_smoke.c` and `power_smoke.c` lived under the developer's `work/tmp`,
   which is not in the repository, so the two checkers that describe them
   failed with "missing (the join has no host test)".  They live under
   `tests/host` now, and `run-board-tests.py` builds and runs them with the
   rest — twenty-six host tests on the runner.
4. `check-hfi-wire.py` defaulted `--clang` to the Windows-only
   `tools/llvm-mingw` path, so the runner reported one problem without
   compiling anything.  It now takes `$CLANG`, then `$CC`, then `clang` on
   `PATH`, and only then the bundled toolchain.

What the green run does **not** prove: it does not build the kernel, and it does
not compile `drivers/Adreno650/*.cpp` against real IOKit headers — the job's
steps stop at assembling the tree and writing `unixnu.lock`.  Those two remain
the next Linux-only gates, and they need the kernel step, not another checker.

The workflow now carries that step as a second job, `kernel`, dispatched by hand
(`gh workflow run format2.yml`, or the Run workflow button) rather than on every
push because the first `scripts/linux/setup-toolchain.py` compiles a patched
LLVM from source.  That install is cached as a tarball keyed on the setup script's
hash (`actions/cache/restore` before the install, `actions/cache/save` after it,
`sudo tar` on both sides because `/opt/unixnu-linux` is root's), so only the first
dispatch pays the build.  The tarball also carries the three `/usr/bin` shims the
setup copies (`xcrun`, `plutil`, `codesign`), and a cache hit still replays the
package step from `setup-toolchain.py --print-packages`, because what is cached is
what the script built, not the runner's libraries.  It installs the toolchain, repeats `defconfig`/`fetch`/`tree`
in its own workspace, runs `unixnu build kernel` — the step this host refuses —
and uploads `kernel.macho` and its report as an artifact.  The first dispatch is
what will tell us whether the kernel side compiles, separately from whether the
board's checks pass; until it is green, "the pipeline runs `unixnu tree`" is the
accurate claim, not "the pipeline builds the phone's kernel".

The job builds with `--skip-prelink`, and that is a statement about its scope, not a
shortcut: `unixnu build kernel` always runs `kernel.prelink()`, and prelink needs a
kernelcache — `[kernel.prelink].kernelcache`, or an `[ipsw]` to take one from — while
this repository carries neither (the kernelcache is an Apple artifact).  Prelinked
kernels are a release input, supplied per run with `--kernelcache` or `--ipsw`; the
compile gate stages the native Mach-O and its record says `prelink_skipped`.  The
checker refuses the flag while a kernelcache source exists and demands it while none
does, so the two cannot drift apart silently.  A failed build prints the tail of every
`out/<os>/<config>/logs/*.log` into the run and uploads them as `kernel-logs`, because
the compiler's actual error is never the line unixnu prints; the build step itself is
capped at 300 minutes so a hung job fails with its logs rather than the job timeout.

### The archive builders do not assume a host

Two recipes produce the archives the kernel links, and both spelled their binutils
as if only one host existed.  `scripts/build-adreno650.py` ran `xcrun ar` and
`xcrun nm`; `scripts/build-enchilada-gmu.py` ran `llvm-ar`.  On the Linux runner
`xcrun` does not exist, and on a Windows checkout `llvm-ar` is only on `PATH`
when the developer put it there.  The kernel build's own record names the
compiler and every flag, but never the archiver or `nm`, so both recipes would
have failed inside `unixnu build kernel` on a host where every check passed.

Both now resolve the tool the same way: `$AR` / `$NM` first, then `llvm-ar` /
`llvm-nm`, then `ar` / `nm`, then `gar` / `gnm`, and only then `xcrun` on macOS.
An explicit override stays first so a cross build can name an unusual archiver
without editing the recipe.  `scripts/check-build-toolchain.py` pins that order
in both files and refuses a literal `['xcrun', 'ar']`, `['xcrun', 'nm']` or
`['llvm-ar', 'rcs'` step; eight mutations under `work/tmp/build_toolchain_negatives.py`
cover each removal and each regression.

### The component archive forgot six of its own objects

The first Linux run that reached `component-Adreno650` printed `PASS: 32 NativeAdreno
a650 objects archived` and then refused the archive: `NativeAdreno symbols used but not
built here: __ZN17NativeAdrenoBoard11parseIommusE…, __ZN18NativeAdrenoSha2564hashE…,
__ZN20NativeAdrenoFirmware8validateE…, __ZN22NativeAdrenoKernelTime6now_usE…,
__ZN22NativeAdrenoGmuService9metaClassE, __ZN23NativeAdrenoSmmuService9metaClassE` and
the four `_native_adreno_*_image*` globals.  Six translation units the service itself
calls — `NativeAdrenoBoard`, `NativeAdrenoSha256`, `NativeAdrenoFirmware`,
`NativeAdrenoKernelTime`, `NativeAdrenoGmuService`, `NativeAdrenoSmmuService` — were
simply absent from `scripts/build-adreno650.py`'s source list.  Every local check passed
because the archive audit only runs during the kernel recipe, on Linux, after the XNU
bootstrap; the omission was invisible until then.

The six are now in the list, and the four firmware globals are named as board-supplied:
`scripts/gen-gmu-firmware.py` and `scripts/gen-sqe-firmware.py` emit them into
`build/enchilada-gmu/libEnchiladaGmu.a`, so the audit must not demand a second copy of
each image.  `scripts/check-adreno-archive.py` pins the membership rule without compiling
anything: every `drivers/Adreno650/*.cpp` is either in the archive's list or one of seven
documented exclusions with a reason (the staged accelerator, the old ABI shim, the weak
firmware defaults, the legacy single-ring entry, the a7xx power-up list builder and two
host tests), the six helpers must be listed, the four globals must be named, the archive
must stay at `build/adreno740/libAdreno740.a` and no `package/Sdm845*.c` may enter it.
Eight mutations under `work/tmp/adreno_archive_negatives.py` cover each rule and each
regression.

### The board archive was compiled as C++

The first run that reached `archive-08-build-enchilada-gmu` with a real tree did not build
the archive; it failed on the first source file:

```
Sdm845Gcc.c:94:28: error: suggest braces around initialization of subobject [-Werror,-Wmissing-braces]
Sdm845Gcc.c:94:29: error: missing field 'after' initializer [-Werror,-Wmissing-field-initializers]
```

The offending line is `*r = (Sdm845GccResult){0};` — the ordinary C way to zero a result
structure.  The recipe never chose a language: it takes the XNU build record for
`IOPlatformExpert.cpp`, which is an Objective-C++ compile, and reuses its arguments
verbatim, so every board source was compiled as `-xc++ -std=gnu++2b` with
`--driver-mode=g++` and the C++-only flags.  Compiling plain C as C++ rejects constructs
the kernel itself accepts, and it would have gone on rejecting them one file at a time.
`scripts/build-enchilada-gmu.py` now translates the record for C sources: `-xc++` becomes
`-xc`, `-std=gnu++…` becomes `-std=gnu11`, and `--driver-mode=g++`,
`-fsized-deallocation`, `-fc++-static-destructors=none` and the other C++-only switches
are dropped; everything that describes the target or the kernel ABI is kept untouched.

The same section is where the archive's own membership became a check.
`scripts/check-board-archive.py` compares the recipe's `SOURCES` list with
`package/Sdm845*.c` (the two generated images excepted, because they are written into the
build directory by their generators), requires every object to be named after its source,
requires `board.toml` to keep `build-enchilada-gmu.py` in `[kernel] archives` and the
defconfig to force-load `{tree}/build/enchilada-gmu/libEnchiladaGmu.a`, and requires the
C translation to stay in place.  Six mutations under
`work/tmp/board_archive_negatives.py` cover a dropped source, a phantom source, a renamed
object, the board list losing the archive, the link losing it, and the C++ language
returning.

### The board's GPU entry names the two numbers nobody else may guess

`Sdm845GpuProbe` joins the four stages, but its caller still had to know how long the firmware
image is and which SMMU context the board measured for the GMU. Both are board facts, and both
already appeared in more than one file. `package/Sdm845GpuBoot.h` now says them once:
`SDM845_GPU_BOOT_FIRMWARE_BYTES` 32768 (`firmware/a630_gmu.bin` is exactly 32 KiB),
`SDM845_GPU_BOOT_SMMU_SID` 4 and `SDM845_GPU_BOOT_CBNDX` 0 (the pair `Sdm845GpuProbe.h` documents),
and `SDM845_GPU_BOOT_POLL_BUDGET` 101 for the ten startup messages -- the read count the
cold start's own 10000 us bound reaches at its 100 us interval, and one the board config
gate accepts (see the next subsection for why 200000 was neither).

`Sdm845GpuBootPlanInit()` zeroes its output first, refuses any other image length with
`Sdm845GpuProbeArgument`, and fills the plan's SMMU pair and poll budget from those constants;
`Sdm845GpuBoot()` then hands the plan to the probe unchanged, and a refusal clears the result so a
failed boot cannot leave a half-filled report behind. The test pins all of it, including the
arena-too-small refusal that proves the probe itself is the thing being called.

`scripts/check-gpu-boot.py` pins the four constants, the byte length of the blob on disk, the
refusal and the defaults, the forwarding call, the recipe, the test table and this section. Its
seventeen mutations in `work/tmp/gpu_boot_negatives.py` move the image length, the SID, the CBNDX
and the budget, turn either budget alias back into a literal, drop the shared definition, revert
the driver's argument, drop the zeroing, forward to the wrong function, remove the recipe line and
forget the test.

### A default the gate it feeds refuses

`SDM845_GPU_BOOT_POLL_BUDGET` was `200000`. The gate that consumes it is
`Sdm845GmuBoardConfigInit()`, and its rule is `if (!poll_budget || poll_budget > 1024) return
Sdm845GmuBoardConfigPollBudget;`. So a caller who did the documented thing -- left `poll_budget`
zero and let the entry fill in the board's default -- was refused before a single register was
touched, and `Sdm845GpuBoot()` reported `Sdm845GpuProbeBoardConfig`. Measured with a two-line
harness over the real gate:

| budget | `Sdm845GmuBoardArenaInit` |
| --- | --- |
| `0` | `PollBudget` |
| `1` | `Success` |
| `101` | `Success` |
| `1024` | `Success` |
| `1025` | `PollBudget` |
| `200000` | `PollBudget` |

The number was not merely too big, it was meaningless: `Sdm845Gmu`'s `poll()` reads once per
100 us and returns `Sdm845GmuTimeout` as soon as `now - start >= 10000`, so the most reads the
cold start can ever perform is `10000/100 + 1 = 101` -- the `+1` because the first read happens
before the first sleep, exactly as `readl_poll_timeout()` counts. `200000` was a number that
means "no limit" written where a count was expected, and `1024` was picked as "ten times the
time bound", so the two disagreed with each other and neither was derived from the loop.

The default is now `101`, which is simultaneously the reachable count and inside the gate. Both
bounds are checks rather than comments: `scripts/check-gpu-boot.py` fails when the default
exceeds `GATE_CEILING`, when it exceeds `WALL_CLOCK_US // INTERVAL_US + 1`, and when it is not
equal to that reachable count -- so the default cannot drift away from the loop again.

The reason no test caught it is worth keeping. `package/test_sdm845gpuboot.c` asserted
`probe.poll_budget == SDM845_GPU_BOOT_POLL_BUDGET`, which is a tautology, and its one
`Sdm845GpuBoot()` case used `arena_bytes = 0x1000`, below the arena minimum, so the probe failed
at `Sdm845GmuBoardConfigWindow` *before* reaching the budget check. Every other host test that
does exercise the gate passes a small literal (64, 512) and never the board's default. The test
now hands `probe.poll_budget` to `Sdm845GmuBoardArenaInit()` and requires
`Sdm845GmuBoardConfigSuccess`, plus the two arithmetic bounds on the constant itself.

`work/tmp/gpu_boot_negatives.py` grew from eight cases to thirteen. The three new ones mutate
the header and the checker together, because a rule that compares a source constant with the
checker's own copy is only reachable when both move: a budget above the ceiling (`5000`), one
above the wall-clock count (`200`), and one that no longer equals the reachable count (`50`).

### One number, three copies, and two of the derivations invented

Fixing the default in `Sdm845GpuBoot.h` left the same quantity defined twice more, and neither of
the other two agreed with it:

| file | macro | value | what its comment claimed |
| --- | --- | --- | --- |
| `package/Sdm845GpuAttach.h` | `SDM845_GPU_ATTACH_POLL_BUDGET` | `512u` | "a6xx_gmu_start's own budget at this clock" |
| `package/Sdm845GpuBoot.h` | `SDM845_GPU_BOOT_POLL_BUDGET` | `101u` | the count the 10000 us bound reaches |
| `drivers/Adreno650/NativeAdrenoService.cpp` | *(none)* | `1000` | nothing -- a bare literal |

All three feed the same field, `Sdm845GmuConfig.poll_budget`. Two of them are larger than the
101 reads `poll()` can ever perform, which means they are **behaviourally identical to 101** --
the wall clock stops the loop first -- while being textually different claims about where the
number came from. That is why fixing one left the others looking fine.

The `512` claim is not merely wrong, it has no source. `grep`-ing the whole driver for the number
returns only `SZ_512K` region sizes and the a512 chip revision:

```
tmp\gmu\adreno_device.c:54:  .gmem  = SZ_512K,
tmp\gmu\adreno_device.c:216: .revn = 512,
tmp\gmu\adreno_gpu.h:304:    static inline int adreno_is_a512(...)
```

`a6xx_gmu_start()`, the function the comment names, polls with

```c
ret = gmu_poll_timeout(gmu, REG_A6XX_GMU_CM3_FW_INIT_RESULT, val,
                       (val & mask) == reset_val, 100, 10000);
```

-- a 100 us interval and a 10000 us timeout, and no 512 anywhere. The number was invented and
then given a citation.

`package/Sdm845Gmu.h` now owns it:

```c
#define SDM845_GMU_POLL_BUDGET 101u
```

and the other two are aliases of that name rather than copies of its value:

```c
#define SDM845_GPU_ATTACH_POLL_BUDGET SDM845_GMU_POLL_BUDGET
#define SDM845_GPU_BOOT_POLL_BUDGET   SDM845_GMU_POLL_BUDGET
```

with the driver passing `SDM845_GMU_POLL_BUDGET` to `NativeAdrenoAssembleGmuConfig()` instead of
its own `1000`. The host tests did not change at all, which is the evidence that the three were
the same number: `test_sdm845gpuattach` compares against the macro symbol, not against `512`.

`scripts/check-gpu-boot.py` resolves the alias rather than pinning a literal -- a checker that
pinned `101u` would fail the alias, and one relaxed to accept either spelling would stop noticing
a second copy reappearing. It now requires `SDM845_GMU_POLL_BUDGET` to exist in `Sdm845Gmu.h` and
equal the reachable count, each alias to name that macro rather than a number, and the driver to
pass the name. `work/tmp/gpu_boot_negatives.py` grew from thirteen cases to seventeen: the owner
deleted, either alias turned back into a literal, an alias pointing at the other header, and the
driver's argument reverted to `1000`.

### The cold start ends before the rail is up

`Sdm845GpuBoot` stops when the HFI handshake is complete, and that is where Linux starts the
second half: `a6xx_gmu_init()` is followed by `a6xx_gmu_set_oob(GMU_OOB_GPU_SET)` and then
`a6xx_gmu_set_initial_freq()`, which leaves `current_perf_index` at `nr_gpu_freqs - 1` — level 7 of
the seven-row OPP table, 710 MHz. Nothing in this repository ran those two steps, so the two
tested modules `Sdm845GmuPowerGx` and `Sdm845GmuSetFreq` had no caller and a chip that stopped at
the handshake would have answered the first vote, accepted it, and changed nothing, because a
collapsed GX has no clock to raise.

`package/Sdm845GpuStart.c` owns the order and nothing else: the cold start, then the rail, then the
vote. Its steps are injectable so a host test can pass stubs and record the order (`"BPF"`), the
defaults are the three real package functions (`default_boot`, `default_power_gx`,
`default_set_freq`), a partial ops table is an `Argument` refusal rather than a mix of stubs and
silicon, `SDM845_GPU_START_PERF_INDEX` names the 710 MHz row once, and the sequence stops at
`Sdm845GpuStartPower` when `GMU_OOB_GPU_SET` fails *or* when it reports success while
`gx_on` is still zero — the exact silent half-start this port keeps finding.

`scripts/check-gpu-start.py` pins the constant, the three defaults, the order inside
`Sdm845GpuStart`'s body, the two rail refusals, the test's order string and its explicit-index
case, the build recipe and the test table. Eight mutations (the vote moved before the rail, the
`gx_on` check removed, a default replaced by a copy, the constant changed to 6, the order string
edited, the recipe line dropped, the table key renamed, the perf override removed) are all caught
by `work/tmp/gpu_start_negatives.py`.

### An a630 has no HFI frequency message

`Sdm845GmuPowerGx` used to ask for the level with HFI message 30, `GX_BW_PERF_VOTE`, on every GMU
family. An a630's firmware speaks HFI v1 and has no handler for that message — `package/Sdm845Gmu.c`
already said so in `Sdm845GmuSetFreq`'s comment, and the legacy startup sequence was written for the
same reason. On the chip the vote is a message nobody answers: the wait runs out with the rail still
collapsed, so the CP never starts. The host double answers every id it is handed, which is why
`package/test_sdm845gmu.c`'s `expect_power_gx_legacy` could assert a success the silicon cannot give.

Linux splits by family in `a6xx_gmu_set_freq()` (`a6xx_gmu.c:107-166`): the legacy branch writes
`GMU_DCVS_ACK_OPTION = 0`, `GMU_DCVS_PERF_SETTING = ((3 & 0xf) << 28) | perf_index` and
`GMU_DCVS_BW_SETTING = 0xff`, runs the `GMU_OOB_DCVS_SET` handshake (request 23, answer 31) and
clears it through `GMU_HOST2GMU_INTR_SET`, then reads `GMU_DCVS_RETURN` and only logs a non-zero
answer. The non-legacy branch sends the HFI vote and nothing else.
`a6xx_gmu_set_initial_freq()` runs from `a6xx_gmu_fw_start()` (`:1010`) — inside the cold start and
before `hw_init()`'s `GMU_OOB_GPU_SET` — so the level is chosen before the rail is asked for.

The DCVS writes now live in one helper, `set_freq_legacy`, called by both `Sdm845GmuSetFreq` (a
change with the rail already up) and `Sdm845GmuPowerGx` (the level the rail comes up at); the vote
sits only in the branch whose firmware implements it. `PowerGx` still reads the rail word after the
level, even when the level did not take, because "the vote failed" and "the rail is down" are
different answers for the caller. `scripts/check-gmu-power-on.py` gained the board rule (the helper
exists once, its five writes and the `GMU_DCVS_RETURN` read, the legacy branch asks the helper and
does not vote, the rail read precedes the failure return) and the case rule (the legacy power-on
test pins the pre-call send count and the DCVS words). Five mutations are caught by
`work/tmp/power_negatives.py`, which now runs twenty-two cases.

### The kernel link needs the board to answer six questions

The first run that got every archive built and every patch applied reached `ld` and
stopped there:

```
ld: symbol(s) not found for architecture arm64
  "_arm64_platform_sleep_hook", referenced from: _armcpu_start in ArmCpu.o
  "_boot_log_export_put", referenced from: ... in NativeAdrenoPublish.o
  "_native_gop_handoff_call", referenced from: ... in NativeAdrenoPublish.o
  "_native_gop_handoff_memory", referenced from: ... in NativeAdrenoPublish.o
  "_native_gpu_dcvs", referenced from: ... in NativeAdrenoSubmit.o
  "_native_pmap_user_mappings", referenced from: ... in NativeAdrenoMemory.o
```

None of these is a missing source file; every one is a hook a *component* expects its
*platform* to answer, and no archive in this port answered them because this is the first
board to build these components together.  `package/Sdm845KernelHooks.c` is the
enchilada's answer to all six, and every answer is honest about what the board cannot do:

| symbol | answer | why |
| --- | --- | --- |
| `native_pmap_user_mappings` | `0` | no pmap walk exists here; every caller reads 0 as "no user mapping to report" |
| `native_gpu_dcvs` | 15 zero words | no frequency governor runs yet; the array is a report slot, not a state source |
| `boot_log_export_put` | `0` | the boot-log instrument (`CONFIG_XNU_BOOT_PROGRESS`) is off; 0 means "not stored", not a false success |
| `native_gop_handoff_call` | `0xE00002C7` | `kIOReturnUnsupported`: this board builds no display presenter |
| `native_gop_handoff_memory` | `NULL` | no scanout memory exists without that presenter |
| `arm64_platform_sleep_hook` | `NULL` | ArmCpu installs its own fallback when the pointer is present; a missing symbol is a link error instead |

The same link also exposed a second, unrelated defect: `_Sdm845CmdDbAttach` and
`_Sdm845CmdDbLookup` were present in `libEnchiladaGmu.a` but the link asked for
`__Z17Sdm845CmdDbAttachP11Sdm845CmdDb13Sdm845CmdDbIojj` — the C++ spelling.  The board's
reader is compiled as C; the driver includes `Sdm845CmdDb.h` from C++ through `ShengGmu.h`,
and the header had no `extern "C"` guard, so the declaration got C++ linkage.  The guard is
now around the five declarations, with a comment naming the two spellings the linker
compared.

`scripts/check-kernel-hooks.py` holds both halves: each of the six symbols is defined with
the answer above, the file never claims a success (`kIOReturnSuccess` or `return 1`), the
DCVS array is the 15-word volatile array, the sleep hook is a pointer initialised to NULL,
the C++ header keeps its `extern "C"` guard before the first declaration, and the archive
recipe still compiles the file.  Eight mutations under `work/tmp/kernel_hooks_negatives.py`
cover a pmap that claims a page, an export that claims storage, a hand-off that reports
success, hand-off memory that hands out a pointer, a sleep hook that is only a declaration,
a shrunken DCVS array, a header that loses its guard, and a recipe that drops the file.

The first Linux run of that test then failed on the hand-off alone: `0xE00002C7` does not
fit in an `int`, so the function returned `0xFFFFFFFFE00002C7` once the caller promoted it
to 64 bits, and the test compared it with the unsigned literal.  The test now casts the
return to `uint32_t` before comparing, which is what `kern_return_t` is; the implementation
still returns `(int)SDM845_KERNEL_HOOKS_UNSUPPORTED`.

### The assembled tree did not carry `firmware/`

The kernel run after the archive fix got through the toolchain, the defconfig, the
fetch, the tree, the XNU bootstrap and all 67 patches, and then died in
`archive-08-build-enchilada-gmu`:

```
FileNotFoundError: .../out/enchilada/ipados-17.7.11-21H461/enchilada/tree/firmware/a630_gmu.bin
```

`scripts/unixnu/tree.py` does not copy the device repository: it links the module
directories it resolved (`drivers`, `kits`, `patches`, `refer`, `package`), links the
framework's `components.toml` and `.cache/firmware`, and copies every `scripts/`
directory over the tree's own.  A copied script resolves `ROOT` to the TREE, so
`scripts/gen-gmu-firmware.py`'s `ROOT / 'firmware' / 'a630_gmu.bin'` pointed at a
directory the tree never had.  Every local check passed because they run in the
repository, where `firmware/` is right there; the tree only exists inside a build.

Two things changed.  The framework now links every remaining top-level directory of the
device repository into the tree, skipping the module directories it already owns and the
tree's own (`build`, `scripts`, `.cache`), so board data a script reads is present by
construction rather than by a list somebody has to remember to extend.
`scripts/check-tree-layout.py` then holds the two sides together without running a build:
it reads the rule out of `scripts/unixnu/tree.py`, collects every top-level directory
this board's build recipes reach through `ROOT` (validators are excluded — they run at
the checkout root, which is why `board.toml` and `MIGRATION.md` reads are not build
inputs), and fails when a recipe reads a directory the tree leaves out, a directory that
does not exist here, or repository metadata.  Six of the eight mutations under
`work/tmp/tree_layout_negatives.py` cover the carry loop removed, `firmware/` added to
the provided set, the provided set emptied, a recipe reading a missing directory, a
recipe reading `.git`, and a framework without a tree assembler.  The measured answer is
one board directory — `firmware` — plus six references that are modules or the tree's
own.

The general lesson is the one the archive section states in a different form: a check
that runs where the author works cannot see what a build assembles.  `unixnu tree` is
the only step that decides what a build can read, so the repository has to state what it
expects the tree to contain.

The same run's next failure was the same lesson one directory over.  With `firmware/`
carried, `archive-08-build-enchilada-gmu` reached the recipe and reported

```
missing source: .../tree/package/Sdm845Gcc.c
```

because in the assembled tree `package/` is the BASE repository's package: `feeds.py`
registers the base package as `main` and the device package as `device`, and
`tree.py` links only `main` at `tree/package`, putting the board's own package under
`tree/kits/<board.kit>/`.  `scripts/build-enchilada-gmu.py` had spelled every source as
`ROOT / 'package/Sdm845…c'`, which is right in the checkout and wrong in the tree.  The
recipe now resolves the package the way `scripts/build-adreno650.py` already did — the
first `kits/*/Sdm845Gmu.c` wins, `package/` is the fallback for the checkout — and the
checker grew a fourth rule: a build recipe that compiles board sources must name the
resolved directory (`BOARD`/`PACKAGE`), and its source list must use it, so a literal
`ROOT / 'package/…'` in `SOURCES` fails before a CI run does.  Eight mutations now cover
the two rules together.  Both defects were reachable only from a tree, which is why the
resolve job's `Assemble the build tree` step and the kernel job's archive steps have to
stay in the loop.

### The prelink names an artifact the build does not produce

`unixnu build kernel` runs two things: `kernel.build()` and then `kernel.prelink()`.
Prelink reads `[kernel.prelink].kernel` from `board.toml`, and this board still named
the format-1 tree's `build/xnu/ios-obj/DEVELOPMENT_ARM64_SWEET/mach.development.sweet`.
`scripts/build-xnu-4k-baseline.sh` builds one machine configuration — `MACHINE_CONFIGS=BCM2837`
under `OBJROOT=build/xnu/ios-obj` — and leaves exactly one kernel artifact:
`build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped`.
So a full XNU build would have succeeded and prelink would then report "not found; run
unixnu build kernel first", which is the most misleading message in the tree: it blames
the step that just worked.

The board now names that artifact. `scripts/check-prelink-kernel.py` reads both files:
it parses the baseline's `out = Path('build/xnu/ios-obj/DEVELOPMENT_ARM64_<machine>')`,
its `MACHINE_CONFIGS=<machine>` and the `mach.development.<machine>.unstripped` name it
unlinks, refuses a baseline that disagrees with itself, and requires the board's path to
be exactly that directory and file name with no other machine's name anywhere in it.
It also holds the kernel job's artifact upload to the framework checkout: `unixnu build
kernel` writes `out/<os>/<config>/<device>/kernel/kernel.macho` there, so the job's
`device/out/**` path named a directory no step ever creates. Fourteen mutations under
`work/tmp/prelink_kernel_negatives.py` cover the format-1 path returning, a wrong
directory, a dropped `.unstripped` suffix, a path escaping the tree, a missing key, three
ways the baseline itself could drift, an upload from the device checkout, an upload that
stops naming the Mach-O, and a missing upload step.

With that path fixed the kernel job on `acdba64` compiled and linked the whole kernel:
`== kernel: native only .../kernel/kernel.macho sha256
6e93fc7031a2ecc202b75660ab7d901cdb5f3eec9d4a082c57f07039d12fb121`, an 18,667,632-byte
Mach-O, after the 67 patches, the storage headers, both corecrypto archives,
ArmDTPlatform, ArmCpu, the mockfs fixture, RamBlock, Adreno650 and the board archive.
The only failing step was the upload that looked under `device/out` and found nothing,
which is how the missing artifact path became visible in the first place.  The dispatch
after that fix is the first run this repository has had where both jobs are green:
`resolve` runs all sixteen steps (defconfig, the selected configuration, `fetch` writing
`unixnu.lock`, the assembled tree, the porting record, the lock upload) and `kernel`
uploads `kernel-macho` — 6,370,477 bytes compressed — beside `unixnu-lock`.

### What the linked kernel says about itself

The artifact from that run is a 64-bit arm64 `MH_EXECUTE`: 18,667,632 bytes,
25 load commands, flags `MH_NOUNDEFS|MH_PIE` (`0x200001`), a single `__TEXT` segment at
`0xFFFFFFF007004000+0x16C000` with `fileoff 0` and `filesize 1,490,944`, a
`__TEXT_EXEC` segment at `0xFFFFFFF007250000+0x7E0000`, and `__LINKEDIT` present.  Its
entry comes from `LC_UNIXTHREAD` with `ARM_THREAD_STATE64`: `pc = 0xFFFFFFF00742D488`,
which is `0x40000` above the entry the 2026-11-03 device image recorded
(`0xFFFFFFF0073EC488`) — the code grew a 256 KiB page ahead of the same entry, and both
land in `__TEXT_EXEC`.

`scripts/check-kernel-image.py` reads the file itself, because this host has no Mach-O
tool and CI's `llvm-objdump` spelling is not worth pinning: it parses the header, every
load command and every segment, then requires arm64 `MH_EXECUTE`, one `__TEXT` at the
kernel base with `fileoff 0`, an `LC_UNIXTHREAD` entry inside a segment whose `maxprot`
is executable, `__LINKEDIT`, and segment ranges that fit the file.  It also requires the
workflow to keep a `Check the kernel image` step that runs it, and it prints `skip: no
kernel image here` when run outside a build (the resolve job has no kernel).  Nine
mutations under `work/tmp/kernel_image_negatives.py` patch a copy of the real artifact:
a 32-bit magic, an x86_64 cputype, a dylib filetype, a `__TEXT` off the kernel base, an
entry outside every executable segment, an entry in a read-only segment, a truncated
file, a missing step, and a step that calls the checker with extra arguments.

### The kext's three personalities could not match, and nothing published them

`drivers/Adreno650/Info.plist` declares three `IOKitPersonalities` against
`IOPlatformDevice` — the GPU service, the Adreno SMMU service and the GMU service —
and every one of them carried `IOProbeScore 1000` and **no `IONameMatch` at all**.  A
personality with no name key is not "unmatched": `IOService::matchInternal()`
(`iokit/Kernel/IOService.cpp:7570-7652`) counts only the keys a table actually has, and
the platform device answers `compareNames()` for any name at all, so each personality
would have matched the first platform nub IOKit offered it — a CPU node, an interrupt
controller or a reserved-memory child — and all three services would have raced for the
same node instead of the GPU, the SMMU and the GMU.  The C guards inside the services
(`advertisesAdreno`, `advertisesGmu`, `advertisesSmmu`) turned that into a silent
no-attach rather than a crash, but only because they too were prefixes: `"qcom,adreno"`
is a prefix of `"qcom,adreno-gmu-630.2"`, so the GPU guard would have accepted the GMU
node as well.

The personalities now name the exact strings from `UniXNU-sdm845-common/dts/sdm845.dtsi`:
`qcom,adreno-630.2`/`qcom,adreno` for `gpu@5000000`, `qcom,sdm845-smmu-v2`/`qcom,adreno-smmu`
for `iommu@5040000`, and `qcom,adreno-gmu-630.2`/`qcom,adreno-gmu` for `gmu@506a000`; no
name is claimed twice; and the three guards call `adrenoCompatibleIs()` in
`drivers/Adreno650/NativeAdrenoCompatible.h`, which walks the `compatible` property as the
NUL-separated list `IODTCompareNubName()` reads (`iokit/Kernel/IODeviceTreeSupport.cpp:915-992`)
and compares whole strings, so the prefix trap is gone.

The second half of the defect is that a native-only kernel never publishes these
personalities at all.  A built-in kext reaches IOKit through
`__PRELINK_INFO:__kmod_info` — `OSKext::loadKernelComponents()` reads that section
(`libkern/c++/OSKext.cpp:1106-1125`) and `_PrelinkInfoDictionary`
(`libkern/c++/OSKext.cpp:10881`) — and the Mach-O this port produces has every prelink
segment at `0xFFFFFFF007BE4000` with `vmsize 0` and `filesize 0`: the workflow builds
with `--skip-prelink`, so the personalities are not published by a native-only kernel
and no IOKit match ever runs.  That is why the GPU
chain's real entry point is not IOKit matching but a board call into
`package/Sdm845GpuProbe.h`, and the record has to say both facts out loud.
`scripts/check-kext-matching.py` holds the plist, the device tree, the three C guards and
that sentence together; its mutations change a name, drop a name, duplicate a name, move
a guard back to a prefix scan and delete the record's sentence, and all five are caught.

### The kernel series has to apply to the XNU it pins

The first dispatched kernel job got past the toolchain, `defconfig`, `fetch` and `tree`,
then stopped in one second at

```
kernel: prepare XNU d8b80295118e
kernel: patch zzz-boot-progress.patch
error: patch failed: bsd/kern/bsd_init.c:773
error: bsd/kern/bsd_init.c: patch does not apply
```

`scripts/unixnu/patches.py` applies `[kernel] patch_series` in order and aborts on the
first rejection.  The OS profile's series begins with `zzz-boot-progress.patch`, and three
of its hunks instrument blocks that do not exist when it runs: the `XNU_SHENG_PMGR` block
comes from a sheng-platform-power patch this SoC layer does not carry, and the owner-root
and owner-mount blocks come from the *device* series, which is applied after the OS series.
The patch now applies to the pinned XNU on its own: those three hunks were dropped and the
reason is written into the patch's header, so the layers that add the blocks can instrument
themselves.  The check is mechanical and reproducible: the ten files the patch touches were
fetched at `d8b80295118e` and `git apply --check` ran against them, once to reproduce the three
failures and once to show zero.

The lesson is worth the paragraph: the series order is `soc`, `os`, `device`, so an OS patch
may only rely on stock XNU.  A patch that references a later layer's symbol looks fine in the
repository where both layers were developed together and fails on the first clean checkout.

### The defconfig cannot promise a closure the build refuses

The second dispatched kernel job got further — toolchain, `defconfig`, `fetch`, `tree`, the
whole patch series, `prepare-xnu-source.py` — and died in the bootstrap pass:

```
== kernel: bootstrap pass for compile records and kernel headers
NativeRamBlock requires the qualified original storage/AES prelink closure
```

`scripts/build-xnu-4k-baseline.sh:222` refuses `XNU_NATIVE_RAM_BLOCK=1` unless
`XNU_SOURCE_STORAGE=1` or `XNU_NATIVE_AES=1`, and this board has neither:
`CONFIG_XNU_NATIVE_AES` is off because the prelink-only `SoftwareAES` adapter crashed the
format-1 image (`OSMetaClass::postModLoad` read the unmapped
`IOAESAccelerator::gMetaClass`), and source storage needs the signed root policies the port
does not carry.  The switch had been migrated as `y` from format 1 and no local check ever
looked at it, so a six-hour job was the first thing to notice.

`CONFIG_XNU_NATIVE_RAM_BLOCK` is now `n`, with the guard quoted in the comment and the reason
recorded: the kernel roots from UFS via `rd=ufsroot0` and the payload volume is the boot
ramdisk, so the RAM transport is not on the path.  When the qualified closure exists, the AES
switch and this line move together.

`scripts/check-kernel-closures.py` mirrors nine guards of the baseline script, each pinned by
the script's own error string so a rule cannot outlive the guard it copies: RAM block, native
AES, virtio block, owner root probe, owner root audit, owner root trust, the Adreno firmware
probe, mockfs and the pthread source recipe.  Ten mutations under
`work/tmp/kernel_closure_negatives.py` exit 1, including the case where the script's message is
reworded.

The next run got one guard further and stopped at

```
The offline executable-root fixture requires the real CPU/pthread components
```

`build-xnu-4k-baseline.sh:258` refuses `XNU_SOURCE_MOCKFS=1` unless `XNU_ARMCPU=1` **and**
`XNU_SOURCE_PTHREAD=1`; the CPU switch is on, the pthread one is deliberately off (SWEET supplies
pthread inside XNU, so a second provider would define the same symbols twice), and
`docs/guide/build-kernel.md` describes `XNU_SOURCE_MOCKFS` as "the mockfs test file", not a boot
path.  `CONFIG_XNU_SOURCE_MOCKFS` is now `n` with that reasoning in the comment; the fixture
returns only together with the pthread recipe.

The same run exposed a smaller mistake: the job's log steps looked in `device/out/**/logs`,
while `unixnu` writes to the *framework* checkout's `out/<os>/<config>/logs`, so the failure
report said "No files were found".  The steps now read
`../UniXNU-fmt2/out/*/*/logs/*.log` and upload `UniXNU-fmt2/out/**/logs/*.log`.

### The patch list has to name every layer

`board.toml`'s `[kernel] patch_series` is an ordinary array, so it replaces the arch profile's
list instead of extending it (`docs/porting/soc-support.md`).  This board carried
`["soc:", "os:", "device:"]` — the 56 arm64 patches were simply absent, and the first real
kernel compile said so twice without ever naming a patch: `osfmk/arm/pmap/pmap.h:476:7:
error: duplicate member 'reserved10'` (the arch series renames one of the two fields) and
`bsd/net/necp_client.c:71:10: fatal error: 'CodeSignature/Entitlements.h' file not found`
(the arch series rewrites that include to `CoreEntitlements`).  The old comment explaining
that the arch series was "deliberately absent" was measured against xnu-8796, a different
revision; this profile pins xnu-10063.141.1, the revision the series was written for.

`scripts/check-patch-series.py` reads the list and the files it names: the four layers must
appear in build order (arch, soc, os, device), every reference must resolve to a series file,
every entry in a series must resolve to a patch in this checkout (including `component:` and
layer-prefixed entries, mirroring `scripts/unixnu/patches.py`), no patch file name may be
claimed by two layers, and the arch series may not shrink below forty patches.  The clean tree
reports `arch 56, soc 0, os 3, device 8 — 67 patch(es) in all`; nine mutations (dropped layer,
layer out of order, misspelled path, missing patch file, twenty-patch arch series, duplicate OS
layer, unknown prefix, empty list, a device series that repeats an arch patch) all fail.

Restoring the arch layer exposed a second defect the CI had never reached: the device series
repeated `offline-owner-boot-manifest.patch` and `offline-owner-systemos-mount.patch`, which the
arch series already applies.  The first `git apply` succeeds and the second fails with "patch
does not apply" — a message that names the file, not the duplicate.  The two entries were
removed from `patches/xnu/series` (the arch copies own the feature); the tool below is what
found it.  With the duplicates gone, `scripts/check-patch-apply.py` applies all 67 patches in
order to the pinned XNU `d8b80295118e` in a scratch tree, fetching only the 73 files they touch:
`ok: all 67 patch(es) apply in order to xnu d8b80295118e (73 file(s) fetched)`.  That tool needs
the network and a `git` on PATH, so it stays a developer tool rather than a workflow step.

The first link, on 2026-11-30, then failed with a symbol the OS layer declares and does not
define: `Undefined symbols for architecture arm64: "_native_owner_cache_mounted_device",
referenced from: _native_owner_mac_allow in mac_vfs.o`.  The definition (`volatile dev_t
native_owner_cache_mounted_device = NODEV;`, plus the `native_owner_system_bind_stage/status`
ladder and `native_owner_system_bind()` itself) lives in the newer copies of the two owner
patches that the device layer used to carry - the copies removed above, 140 insertions larger
than the framework's.  The generic owner feature belongs to the framework's arch series, so the
newer copies were moved into `UniXNU-fmt2/patches/xnu/` in place of the older ones, and the two
unused files were deleted from this repository.  `scripts/check-patch-series.py` now also refuses
a patch file in the device directory that the device series does not name: a patch nobody
applies reads as coverage but changes nothing.

The same link then failed once more on the same symbol, now for a different reason: the
definition sits inside `#if defined(XNU_OWNER_CACHE_MOUNT) && XNU_OWNER_CACHE_MOUNT`, and this
board turns `CONFIG_XNU_OWNER_CACHE_MOUNT` off.  `security/mac_vfs.c` names the symbol
unconditionally (declared `weak_import`, which a static kernel link does not honour as an
absence), so the instrument being off removed the definition a compiled-in reader needed.  The
patch now defines it before the guard, as `(dev_t)-1` (NODEV), so a port that leaves the
instrument off still links and the reader sees "no cached device mounted".

## The composition

Every module has a host test and `test_sdm845gpuattach.c` runs the production steps over one fake
register file, but both stop where the next stage begins: the attach test's fake reports a GPUCC status
timeout before any of that stage's writes, and `test_sdm845gpuprobe.c` replaces the four steps with stub
ops entirely. So nothing ran GCC, GPUCC, the SMMU install and the GMU cold start with the real image in
one call — which is where a defect in the wiring lives: a callback the probe copies but never uses, a
status the bring-up drops between stages, a register the next stage finds changed.

`package/test_sdm845gpupath.c` is that one call. It builds four fake windows at the attach header's
minima (`0x1f0000` GCC, `0x9000` GPUCC, `0x10000` SMMU, plus the GMU's three), hands `Sdm845GpuProbe`
the production ops and the real 32 KiB `Sdm845GmuFirmwareImage`, and asserts the whole chain: six GCC
votes with `all_on` and no hwcg shortcut; `gmu_clk_src` on the 200 MHz row with both branches up; the
context bank routed to SID 4 with the caller's `0xa8301000` root table under the measured ID1
`0x20008005`; the image at `CM3_ITCM_START` from `0x00043f80`; the CM3 posting `0xbabeface`; the legacy
tail's rail request and SPTPRAC; `HFI_CTRL_STATUS` bit 0; the 4/3/14/10 messages with one
acknowledgement each; and no CM3 or AO fault. 64 checks.

Two things this test taught, both worth keeping:

* **A fake that reports success instead of what was written makes the poll decoration.** The first
  version's GCC window cleared `CBCR_CLK_OFF` on every write, so a mutated stage that kept the gate set
  still walked through the halt poll — the negative control caught nothing. The fake now stores the
  written word, and the control (`the GCC vote never lets go of the gate`) fails where it should.
* **A cold start leaves the GX domain off.** Upstream's `a6xx_gmu_fw_start` only votes the boot slumber
  in `a6xx_gmu_gfx_rail_on`; the first `GMU_OOB_GPU_SET` belongs to the power-up path, so
  `SPTPRAC_PWR_CLK_STATUS` reads `0xc0 | 0x28` afterwards. The module test pinned that; the composition
  test now drives the following `Sdm845GmuPowerGx` as well, which is also the only place the legacy
  16/24 pair is used, and watches the headswitch bits come down.

What it does not prove: the HFI wire format (the peer is a documented double, not a model of the
queues), any real register or timing, or the driver-side C++ integration. Those need the Linux build and
a boot. A separate mutation script (`work/tmp/gpupath_negatives.py`) breaks each stage in turn — the
GPUCC row, the HFI init write, the S2CR index, the GCC gate, the board's legacy flag — and requires the
composition to fail on the expected line, then restores every file.

## The display composition

The display side had four modules and four host tests, and nothing that ran them together: the
order lived in prose in `package/README.md` and in the header comments, which is the place a
kext would have to restate it and the place a mistake would be least visible.
`Sdm845DisplayBringUp` closes that the same way `Sdm845GpuProbe` closed the GPU side - one
function, one plan, a stage enum and a completed mask - and
`package/test_sdm845displaybringup.c` drives it against four fakes with a first-touch order log.

Three things the test pins are worth keeping in mind.  The PHY is touched before the PLL, and the
reason is in the module that forces it: `dsi_10nm_set_usecase` writes `CMN_CLK_CFG1` whole and
clears the global-clock bit, so a PLL configured first would have its output switched back off by
the PHY step.  The panel's 19 ms reset sequence runs only after the link's bit clock is live,
which is what the order log proves rather than assumes.  And the clock stage's own failure mode is
reachable: a stuck GPLL0 gate stops the walk inside DISPCC with nothing later touched, which is
the behaviour a board wants when a rail comes up slowly.

The shutdown is deliberately incomplete: it sends the off list, brings the pins down and
disables the link, and leaves the display clocks running.  Powering a display clock down under a
lit panel and then re-enabling it is a sequencing problem this port does not have hardware time
to settle, so the module says so in a comment instead of guessing.

## The boot both paths share

The GPU composition and the display composition were tested separately, each against its own copy of
the board, and that is not how a kernel calls them. On a cold boot both run against one GCC block, and
they both read-modify-write the same register: 0x52004 carries the GPU GPLL0 pair on bits 15 and 16
(SDM845_GCC_GPLL0_ENABLE, SDM845_GCC_GPLL0_DIV_ENABLE) and the display pair on bits 18 and 19
(SDM845_DISPCC_GPLL0_ENABLE, SDM845_DISPCC_GPLL0_DIV_ENABLE). A stage that wrote a snapshot instead of
re-reading would clear its neighbour -- a bug the format-1 tree had; both modules re-read today, but
nothing had run them one after the other.

package/test_sdm845bootpath.c does exactly that on one board: one GCC window, one GPUCC, one DISPCC,
one PHY, one DSI controller, one panel and one GMU. It walks GPU-then-display and display-then-GPU and
requires 0x52004 to end at 0xD8000 in both, with the six GPU branch votes and the four display bus
votes still set and neither controller's RCG row disturbed (GPUCC at 0x602, DISPCC at 0x405). A third
scenario holds the display's AXI gate down (0xb024 never halt-clears): the display stops at its clock
stage with Sdm845DispccTimeout, the link and the panel are never touched, the votes it had already
cast stay, and the GPU then comes up on the same board -- a dead display does not take the GPU with
it. 122 checks.

Five mutations are required to fail: a failed clock stage that is ignored so the link comes up anyway,
the GPU dropping its divider vote, the display writing only its own mask (clearing the GPU's bits), the
display's GPLL0 vote moved off 0x52004, and the stuck gate no longer held down.

## GPUCC bring-up

`package/Sdm845Gpucc.c` / `.h` implement the CX-domain and GPUCC bring-up the GMU needs before its
first register access: clear `GPU_CX_GDSCR.SW_COLLAPSE` and poll `PWR_ON`, program `gmu_clk_src` to
the 200 MHz row, write the `0x1098` wake/sleep fields (mask `0xff0`, value `0xff0`) while the branch
is disabled and only then enable it, enable `0x109c`, and read the whole clock tree back. The 200 MHz
row is CFG `0x00000602`: `clk-rcg2.c` stores `pre_div = 2*h-1` and computes
`rate = parent*2/(pre_div+1)`, so divider field 2 against the 300 MHz `GPLL0_OUT_MAIN_DIV` parent gives
exactly 200 MHz, matching Linux's `clk_set_rate(gmu->core_clk, 200000000)`. The write goes through
the upstream shared-RCG sequence (`CMD_ROOT_EN` -> CFG -> poll `CMD_UPDATE` -> release), and a
read-back mismatch is reported as `Sdm845GpuccStateMismatch` instead of being assumed away.
The GPU's own clocks and power are controlled entirely by the GMU: upstream `sdm845.dtsi` says so
in the `gpu@5000000` node ("Look ma, no clocks"), and Linux only sets `gmu->core_clk` and
`hub_clk`. The AP therefore never programs a gfx3d RCG, and the only AP-side frequency lever is
the HFI perf-index vote in `Sdm845GmuSetFreq`.
`Sdm845GpuccConfigurePll1` brings FABIA `gpu_cc_pll1` up (`L=0x1a`, alpha `0xaab` = 499.2 MHz) for the
500 MHz row, which the SDM845 boot path does not use. The R350 death is explained by the old probe's
`0x00000f0f`, which reaches the enable bit and the reserved low nibble, not just the wake/sleep
fields. `package/test_sdm845gpucc.c` runs seven scenarios against a fake register file and passes.

The call order the cold start needs is `Sdm845GccEnableGpu` (parents and GMU interconnect) →
`Sdm845GpuccBringUp` (CX domain, GMU clock, GPUCC branches) → `Sdm845GmuSmmu` (the GMU's context bank) →
`Sdm845GmuColdStart` (firmware and the HFI startup messages). Nothing above the first step is safe
before the GPLL0 gates are voted, and no GMU register may be touched before CX is on and both GPUCC
branches run. `package/Sdm845GpuBringUp.c` / `.h` own that order as one call (`Sdm845GpuBringUp`,
with `Sdm845GpuBringUpDefaultOps` naming the four real functions): it stops at the first failure and
reports the stage, so a board or driver caller has one place to read the sequence. Its host test
`package/test_sdm845gpubringup.c` pins the order, the stop rule and the stage names with stub ops.
`Sdm845GpuProbe` wraps it: the caller fills a plan and gets the arena carve, the SMMU context from
`Sdm845GmuSmmuConfiguration`, a zeroed device and the four stages in one call,
`package/test_sdm845gpuprobe.c` pins that join and every refusal that must precede the first
register.

## GMU SMMU context

`package/Sdm845GmuSmmu.c` / `.h` program the KGSL SMMU context bank the GMU uses: geometry from
`ID1 = 0x20008005` (NUMCB 5, pgshift 12, numpage 8, cb_base 0x8000), the eleven-word context order
(CBA2R, CBAR, TCR2, TCR, TTBR0, TTBR1, S1_MAIR0/1, SCTLR), a chosen stream-match slot for the
caller's SID (see below), a `sTLBIALLNSNH` + `sTLBGSYNC` and a read-back of every register, plus
`Sdm845GmuSmmuFault` for the FSR/FAR/FSYNR0 decode. `Sdm845GmuSmmuSelectSlot` exports the slot rule on
its own, so a caller that only needs a slot reads the table without writing. `package/test_sdm845gmusmmu.c`
exercises geometry, the measured defaults, install, the selector, the refusal paths and the fault decode
against a fake register file.

## The GMU's stream-match slot is not slot 0

The first version of `Sdm845GmuSmmuInstall` wrote the caller's SID into `SMR0` and the matching
`S2CR0`, because that is the entry the format-1 probe read back. The probe's own record says the
machine does **not** arrive with an empty table: `SMR0` reads `0x80000004` - valid, stream 4 - before
anything in this port runs, and the same record notes that writing a different stream into slot 0
stopped the phone (R359/R360). The board's production default is stream 5
(`package/Sdm845GpuAttach.c:306` falls back to `5u`, and the SoC tree says
`gmu: iommus = <&adreno_smmu 5>`), so the first boot through the real entry would have made exactly
the write the probe recorded as fatal.

A context bank is not a stream-match slot. `cbndx` indexes the eight context banks (`CBAR`, `TCR`,
`TTBR0`, `SCTLR` and the rest are all `cb_base + cbndx * 0x1000`), while `SMR0..SMR7` are eight
independent routing entries, each pairing a 16-bit stream ID with a context bank through its
`S2CR`. The old code conflated the two by computing `SMR0 + cbndx * 4`.

The install now chooses a slot before it touches anything else, and reports what it chose
(`smr_index`, `smr_scanned`):

| register file on entry | SID asked for | slot used | slots read |
| --- | --- | --- | --- |
| `SMR0 = 0x80000004` | 5 | 1 | 8 |
| `SMR0 = 0x80000004` | 4 | 0 (unchanged, reused) | 1 |
| all eight valid, distinct streams | 5 | none - refuse, `smr_index = 0xffffffff` | 8 |

The order inside the function matters as much as the rule: the scan runs **before** the eleven-word
context-bank write, so a table with neither a match nor a free entry returns without having
reprogrammed the bank. The first version of the host test caught this - it asserted
`writes == before` on the full-table case and failed, because the scan had been placed after the
context writes.

`scripts/check-gmu-smmu.py` holds all of it in one place: the eight GR0/GR1 offsets and six
context-bank values against the header, the `ID1` decode, the eleven-word order, the scan-before-write
rule, the match/free/refuse rules, the read-back aimed at the chosen slot, the absence of any
`Smr0 + c->cbndx * 4u` write, the board default (stream 5) against the SoC tree, and the three cases
in the host test. Its ok line:

    ok: the GMU SMMU code writes the eleven-word context in order, chooses the stream-match slot
    through one selector instead of assuming slot 0 (reusing a match, taking the first free entry,
    refusing a full table before any write), the driver asks that selector for the GPU's own stream
    instead of borrowing the GMU's slot, and the board default (stream 5) agrees with the tree while
    the measured SMR0 = 0x80000004 stays recorded

Thirteen mutations under `work/tmp/gmu_smmu_negatives.py` exit 1: the recorded `SMR0` value changed, a
slot write aimed at the context bank again, the reuse rule dropped, the first-free rule dropped, the
full-table refusal dropped, the selector given a write, the install given its own copy of the rule, the
install no longer asking the selector, the GPU context borrowing the GMU's slot again, the GPU context
no longer asking for a slot, the read-back aimed at slot 0, and the test no longer pinning the refusal
or the selector.

## One stream-match slot routes one stream

The driver builds two SMMU contexts on the same window. The GMU context carries the firmware's stream
(`iommus = <&adreno_smmu 5>` in the SoC tree). The GPU
context carries the CP's own stream, which is 0 (`iommus = <&adreno_smmu 0>`), because the ring, the
SQE image and the power-up list are read through it. `NativeAdrenoService.cpp` passed
`const unsigned gpu_slots[1]={slot};` - the GMU context's slot - to the second attach.

One SMR entry pairs one stream ID with one context bank, and the kit says so in its contract:
"All target S2CRs must already fault; valid target SMRs must be exact matches. ... No masked
attachment, bypass, privilege override, implicit slot selection or context reassignment is
supported." With the GMU's entry live, the GPU attach scans the same slot, finds a valid SMR for a
different SID, and returns `ArmSmmu4KBusy`. The GPU context never comes up, `gpu_context_ready_` stays
false, the ring branch is never reached, and the CP never starts - a failure with no register write to
blame, only two callers that thought the slot was theirs.

`Sdm845GmuSmmuSelectSlot(io, sid, &slot, &scanned)` is the rule, exported from the board module: an
entry that already routes exactly this SID is reused, else the first invalid entry, else
`0xffffffffu`. It reads and writes nothing else, and `Sdm845GmuSmmuInstall` now calls it instead of
carrying a second copy. The driver binds the live window through `Sdm845GmuSmmuIo` and asks for the
GPU's slot before the attach; a full table logs `no free stream-match slot for the GPU stream` and
leaves the ring unbuilt rather than attaching on top of another master's route.

## Only the bank and the asid are the payload's to state

The bring-up used to demand four boot arguments - `gpu-bank`, `gpu-asid`, `gpu-sid`, `gpu-slot` - and
`board.toml`'s `kernel_args` names none of them, so on the device `start()` never entered the block at
all. Two of those four were never the payload's to state. The stream is the GMU node's own `iommus`
(`iommus = <&adreno_smmu 5>`), which `start()` was already parsing, logging as `%lu stream IDs from
iommus, first %u`, and then throwing away. The slot is whatever the live stream-match table says is
free - the same `Sdm845GmuSmmuSelectSlot()` the board install uses, which reads and writes nothing.
Asking the payload to repeat either one is redundant, and `gpu-sid` is exactly the number whose
hand-typed copy stopped the phone in R359/R360.

So the gate stopped requiring `gpu-sid` and `gpu-slot`; `sid` falls back to `tree_sid_` (recorded when
the `iommus` parse succeeds) and `slot` comes from the selector, with `gpu-sid` and `gpu-slot` kept as
optional overrides for a slot already known to be right. A refusal now says which of the four is
missing: `bring-up needs a context bank and an asid, a stream to route (iommus or gpu-sid) and a free
stream-match slot`. The same `pick_io` and window are reused by the GPU-context block below instead of
being constructed twice.

`scripts/check-gmu-smmu.py` pins the fallback line, the `tree_sid_=sids[0];tree_sid_valid_=true;`
record, that `gpu-sid` and `gpu-slot` appear exactly once each in the file (as overrides - a second
occurrence means the gate demands them again), and that the GMU context takes its slot from the
selector. Four more mutations in `work/tmp/gmu_smmu_negatives.py` cover the fallback, the record, a
re-added `gpu-sid` gate and a GMU context that stops asking - seventeen cases at that point; the bank
rules below take the same suite to twenty-eight.

## The context bank is not the payload's either

The gate still required `gpu-bank`, and `board.toml` names no GPU argument at all, so the useful default
was 0. The machine was measured with `SMR0 = 0x80000004` and `S2CR0 = 0`: a valid entry that routes
stream 4 into **context bank 0**. Programming bank 0 with the GMU's `TTBR0`, `TCR` and `SCTLR` would
replace a translation this board did not install - the same class of write as changing the stream in
slot 0, which is one of the two the format-1 probe recorded as fatal (R359/R360). A bank is a resource
like a slot: the live table says which ones the machine already uses.

`Sdm845GmuSmmuSelectBank(io, sid, &bank, &scanned)` is the rule, exported next to the slot selector: it
probes `ID1` for the bank count, scans the eight stream-match entries, ignores entries whose SMR is not
valid (their S2CR holds nothing meaningful), reuses the bank a live entry routing this SID names, else
takes the lowest bank no live entry names, else reports `SDM845_SMMU_BANK_ANY` (`0xffffffffu`) after
writing nothing. `Sdm845GmuSmmuInstall` accepts `BANK_ANY` in `c->cbndx`, resolves it through the
selector before the context-bank words are written, reports the bank it programmed in `result->cbndx`,
and every context-bank write uses that local index - `c->cbndx` survives only as the initial assignment.

So only `gpu-asid` remains a required boot argument. `gpu-bank`, like `gpu-sid` and `gpu-slot`, is an
optional override, and the refusal line reads `bring-up needs an asid, a stream to route (iommus or
gpu-sid), a free context bank and a free stream-match slot; bank=%u asid=%u sid=%u slot=%u`.
`scripts/check-gmu-smmu.py` now pins the selector's scan, its `used[entry_bank] = 1u;` bookkeeping, the
`BANK_ANY` refusal, the install's `if (cbndx == SDM845_SMMU_BANK_ANY)` path, that no context-bank write
uses `c->cbndx`, and that the driver calls the bank selector; the host test covers an empty table (bank
0), a table whose bank 0 belongs to stream 4 (stream 5 takes bank 1), a stream that keeps its own bank,
a third bank, a full table that refuses with zero writes, and an install that reports
`hr.cbndx == 1u && hr.bank_scanned == 8u && hr.smr_index == 1u`. Thirty-six mutations in
`work/tmp/gmu_smmu_negatives.py` cover every rule.

## The command DB names its own version

The cold-start block had one more argument nobody could supply: `gpu-cmddb-version`. The shim's
`ShengGmuCommandDbInputs()` took an `expected` version and refused the table with
`if (db.version != expected) return ShengGmuDbTruncated;`. On the SM8550 that is reasonable - its table
sits at a documented address a caller can read first. On this board it is circular. The live FDT's
`/soc/qcom,cmd-db@861e0000` declares `reg = <0xc3f000c 0x8>`: one address, eight bytes, impossible for the
144-byte header the reader needs, and the named address falls inside `removed_region`
(`0x85fc0000+0x4b40000`). The table is whatever the firmware publishes at boot, and the port's window
(`drivers/Adreno650/ShengGmuCommandDbSource.h`) is an inference, not something a payload can read before the
boot. So the only way to learn the version was the argument that the argument itself gated - a boot that can
never be completed without a guess, on a board where a wrong guess is not diagnosable.

The demand is gone. `ShengGmuCommandDbInputs(const uint8_t *data, size_t bytes, ShengGmuVoteInputs *out)` now
reports the header's le32 in `out->version`, and the service logs it:
`NativeAdreno: command-db version 0x%x, gfx=%u mx=%u cx=%u bytes`. What the reader still validates is what it
can validate without the number: the four magic bytes `db 30 03 0c`, a slave walk bounded by
`SDM845_CMD_DB_MAX_SLAVES` and ended by a zero slave id, and the presence of all three level lists
(`gfx.lvl`, `mx.lvl`, `cx.lvl`) plus the four BCM blocks. A wrong table is refused as `ShengGmuDbBadMagic`,
`ShengGmuDbMissing` or a range error - just no longer on a version nobody knew.

`tests/host/cmddb_inputs_smoke.c` builds a one-slave table with all seven keys and pins the reported version
`0x00040013`, the three aux spans, the four BCM addresses, a bad magic, a missing `cx.lvl`, a short region and
both null arguments. `scripts/check-gmu-abi-shim.py` gained `check_command_db_version()`: the shim must keep
the three-argument shape, must not name `expected` anywhere, must assign `out->version = db.version;`,
`ShengGmuVoteInputs` must carry `version`, the service must not mention `gpu-cmddb-version`, must call the
shim with three arguments and must log the version it read, and the smoke test must still pin its four
needles. Five more mutations in `work/tmp/shim_negatives.py` cover each rule in turn - and running that
suite again also caught a stale anchor left by the SMMU include added in the previous round, which is the
same drift class this checker exists to find in the tree.

## The CP start enables the SQE before it asks for a packet

`NativeAdrenoCpInit::run()` wrote `CP_SQE_INSTR_BASE` and then submitted `CP_ME_INIT` through the ring.
Linux's `a6xx_hw_init()` writes one more register between those two steps: `gpu_write(gpu, REG_A6XX_CP_SQE_CNTL, 1);`
at `a6xx_gpu.c:1417`, under the comment `/* Enable the SQE_to start the CP engine */`, and only then calls
`a6xx_cp_init()` at `:1419`. The SQE is the unit that fetches the packet. With it held disabled the submission
sits in the ring, `ring->submit()` still returns a fence, `ring->wait()` times out, and the log shows a stopped CP
without a line naming the cause. Nothing in `drivers/Adreno650` named the register except the a7xx table
(`NativeAdrenoA740HwInit.h:36`), while `NativeAdrenoCpInit.h` already documented that the caller "wrote
CP_SQE_INSTR_BASE before CP_SQE_CNTL, as a6xx hw_init does" - the sequence the header described was not the one
the code performed.

The module now holds `CpSqeCntl = 0x0808` and `CpSqeEnable = 1u`, and writes the register on the a6xx branch only,
after the base and before the first packet:

```
if(a6xx && io->write32(io->cookie,CpSqeCntl,CpSqeEnable))return poison();
```

The a7xx path leaves the register to its own `hw_init`; the value 3 seen at `a6xx_gpu.c:1513` is the halt written by
the hang path, not part of a start. `tests/test_cpinit.cpp` pins both directions: the a6xx case requires the base's
two dwords, then `0x0808` with value 1, then the packet; the a7xx case asserts that `0x0808` is never written.

`scripts/check-cp-sqe-enable.py` pins the three constants, the exact write statement, the order
`base < cntl < submit` inside `run()`, the two test pins and the header sentence. Eight mutations in
`work/tmp/cp_sqe_enable_negatives.py` cover the constants, the missing write, a write moved after the packet, a
dropped `a6xx &&` guard and each test pin.

## Two SMMU contexts, two banks

The cold start builds two translation contexts: the GMU's, for the firmware's own traffic (`iommus =
<&adreno_smmu 5>`), and the GPU's, for the ring, the SQE image and the power-up list (`iommus =
<&adreno_smmu 0>`). Both were created with the same `bank` and `asid` values, and that is not harmless:
`NativeAdrenoGpuContext::bringUp()` prepares a domain for the bank it is handed and `smmu_.program(io)`
writes that bank's `TTBR0`, `TCR`, `TCR2` and `SCTLR` (`ArmSmmu4K`'s prepare/program pair). Programming
the GMU's bank a second time therefore replaces the page tables the GMU context had just installed, and
the HFI queues and firmware image it had mapped stop translating - the cold start's own work, undone by
the line after it.

The driver now asks `Sdm845GmuSmmuSelectBank(&pick_io, 0u, &gpu_bank, &gpu_bank_scanned)` for the GPU
stream's own bank, after the GMU's entry is already in the stream-match table. The selector marks the
bank named by every live entry, so the answer skips the bootloader's stream 4 (bank 0 on this machine)
as well as the GMU's newly taken bank. `package/test_sdm845gmusmmu.c` pins the picture: stream 4 in
bank 0, stream 5 in bank 1, and stream 0 answered with bank 2.

`scripts/check-gmu-smmu.py` holds the two calls and forbids the GPU context attaching on `bank`; three
more mutations in `work/tmp/gmu_smmu_negatives.py` cover the borrowed bank, a driver that stops asking
the selector, and the deleted test case.

## The cold start is opt-in, and the payload never opted in

`drivers/Adreno650/NativeAdrenoService.cpp` opens its GPU sequence with

    uint32_t bringup=0;
    if(PE_parse_boot_argn("gpu-bringup",&bringup,sizeof(bringup)) && bringup) {

and `board.toml`'s `payload.kernel_args` - the only command line the payload builds - named
twenty-five arguments and none of them was `gpu-bringup`. The driver therefore loaded, matched
its provider, powered the clock tree and returned: the cold start never ran, the GMU stayed in
reset and no log line said so. The opt-in is deliberate (a broken GPU must not take the boot
down with it) but an opt-in nobody passes is a feature that exists only in the source.

Two arguments are the payload's to give. `gpu-bringup=1` says the experiment is wanted.
`gpu-asid=1` is the one context number the driver cannot derive: the stream comes from the GMU
node's `iommus`, and the stream-match slot and the context bank come from the live SMMU table,
but an address space id is a choice, and ASID 0 is the SMMU's "no translation" value. The
board now passes exactly those two. `gpu-bank`, `gpu-sid` and `gpu-slot` remain accepted by the
driver as manual overrides for reproducing a measurement, and `scripts/check-gpu-boot-args.py`
refuses a `board.toml` that passes any of them.

The checker also holds the other direction: every `gpu-*` name the driver reads must be one of
the two the board passes or one of the three documented overrides, and the `gpu-bringup` read
must still be the gate of the cold-start block rather than a log line. Four of its mutations
delete the opt-in from `board.toml`, pass ASID 0, pass a derived slot, and stop testing the
`bringup` value.

## The GMU keeps the GPU until the clear is written

The out-of-band handshake is a request, not a toggle. `Sdm845GmuPowerGx` asks the GMU to hand the GPU
over with `GMU_OOB_GPU_SET` (ack 24 legacy / 31 newer) and `gfx_rail_on` asks for `GMU_OOB_BOOT_SLUMBER`
(ack 30); both are written through `GMU_HOST2GMU_INTR_SET`. Nothing in this port ever wrote the matching
*clear* bit back to that register, so after the cold start the GMU still believed the host owned the GPU
and its own power management never resumed. Linux ends `a6xx_hw_init()` with exactly those two clears
(`a6xx_gpu.c:1460` and `:1462-1465`, legacy only), and `a6xx_gmu_clear_oob()` writes them to the request
register - the same one the request used, with `a6xx_gmu_oob_bits` giving the clear offsets.

`Sdm845GmuReleaseGpu()` is that tail: on a legacy GMU it writes `1u << 24` and then `1u << 30`, on a
newer one `1u << 31`, and returns the I/O status. The service calls it in the CP-start success branch,
before the execbuf is created, and logs `NativeAdreno: GMU did not take the GPU back` if the write fails.
`package/test_sdm845gmu.c` pins the two legacy writes, the single newer write and the refusal paths;
`scripts/check-gmu-power-on.py` holds the declaration, the three clear defines, the legacy guard, the
call's place between `cp.run(` and `execbuf_=new NativeAdrenoSubmit;`, and the test pins. Five more
mutations in `work/tmp/power_negatives.py` cover a clear that uses the newer bit on a legacy GMU, a
boot-slumber request that is never retired, a service that never hands back, a duplicate hand-back, and
a release case that stops pinning the two-write count; two more cover the shim boundary below, for
twenty-nine in all.


### The hand-back goes through the shim, not around it

The first version of that call passed the driver's own record straight to the board function:

    const Sdm845GmuStatus handback=Sdm845GmuReleaseGpu(&gmu_device_,&released);

`gmu_device_` is a `ShengGmuDevice`, and `Sdm845GmuReleaseGpu()` takes a `Sdm845GmuDevice *`. The Linux kernel job
refused it in about a second:

    NativeAdrenoService.cpp:738:88: error: no matching function for call to 'Sdm845GmuReleaseGpu'
      note: candidate function not viable: no known conversion from 'ShengGmuDevice *' to
            'Sdm845GmuDevice *' for 1st argument

The shim exists for exactly this crossing, and every other board entry point the driver reaches
(`ShengGmuPowerGx`, `ShengGmuSetFreq`, `ShengGmuColdStart`, `ShengGmuLoadAndStartHfi`) already went through it. The
hand-back now does too: `ShengGmuReleaseGpu()` in `drivers/Adreno650/ShengGmuPower.h` builds the board record with
`ShengGmuBoardDevice`, calls `Sdm845GmuReleaseGpu(&board, &result)` and copies the state back with
`ShengGmuCopyDevice` -- the queue records, `poisoned`, `boot_attempted` and the startup record, so a failed hand-back
cannot pretend the GMU is fresh.

`check-gmu-power-on.py` pins the wrapper (the board device, the translation, the board call and the copy-back) and
refuses any `Sdm845Gmu*` entry point called with `&gmu_device_` in the service. That is the rule the kernel job was
enforcing the hard way, and it now fails locally in under a second.


## The GPU never left secure mode

An a6xx CP starts life trusting only secure memory. Linux closes `a6xx_hw_init()` with
`a6xx_zap_shader_init(gpu)` (`a6xx_gpu.c:1430`): when a zap image is available it loads it and asks the CP
to leave secure mode with `CP_SET_SECURE_MODE` 0 (`:1432-1433`); when there is none the call returns
`-ENODEV`, the driver warns `Zap shader not enabled - using SECVID_TRUST_CNTL instead`, and it writes

    gpu_write(gpu, REG_A6XX_RBBM_SECVID_TRUST_CNTL, 0x0);

instead (`:1447`). The comment above that arm is not reassuring, and it is right not to be.

This port ships no zap image - `firmware/` holds `a630_gmu.bin` and `a630_sqe.fw` and nothing else - and it
wrote no `RBBM_SECVID_TRUST_CNTL` at all: the name appeared only in the a7xx register table. The ring, the
SQE microcode and every context buffer are ordinary non-secure memory, so a CP left in secure mode faults
on the first indirect buffer instead of fetching it. That failure has no line of its own in any log: it
arrives as `ring_.wait()` timing out on a CP that never advanced, which is the same shape as a hung engine
and was being read as one.

`NativeAdrenoCpInit::trustNonSecure()` is the second arm, and it is one dword: `RBBM_SECVID_TRUST_CNTL`
(a6xx.xml.h:1677, offset `0x0f400`) set to `TrustNonSecure` (`0u`). The service calls it after the CP has
completed `CP_ME_INIT` and before it attaches the interrupt line, and logs
`NativeAdreno: could not take the GPU out of secure mode` when the write fails. The host case pins the
offset, the value, the single write and both refusals (a missing `write32` must refuse before any MMIO).
`scripts/check-cp-sqe-enable.py` now holds the enum, the write, the place between `cp.run(` and
`irq_.attach(`, the "exactly once" count and the header declaration; the eight secure-mode mutations in
`work/tmp/cp_sqe_enable_negatives.py` - the offset, the value, the write, the service call, its position,
the test's two pins and the declaration - bring that suite to sixteen.

## The start gets a second, not two milliseconds

The CP start is the one step whose success is not a register the driver can read back: it is a
packet the ring hands to the SQE and a timestamp the CP writes when it has run it. Whether that
timestamp arrives inside the wait is therefore the whole of "did the GPU start", and the wait's
budget decides the answer.

This port gave the whole start two milliseconds:

```c
ring_status=ring_.wait(start_fence,&clock,2000,nullptr)
    ==NativeAdrenoRingFenceComplete?kIOReturnSuccess:kIOReturnTimeout;
```

Linux gives the same two observations a second each. `ADRENO_IDLE_TIMEOUT` is
`msecs_to_jiffies(1000)` (`adreno_gpu.h:188`) and every `spin_until()` in the driver spins to that
deadline (`:190-200`). `a6xx_cp_init()` then spends it twice:

```c
a6xx_flush(gpu, ring);
return a6xx_idle(gpu, ring) ? 0 : -EINVAL;
```
(`a6xx_gpu.c:1048-1049`)

`a6xx_idle()` (`:36-50`) first waits for `adreno_idle()` — the read pointer catching the write
pointer, i.e. the ring drained — and then for `_a6xx_check_idle()`, the GMU reporting idle and
`RBBM_STATUS` losing `CP_AHB_BUSY_CX_MASTER`. Two seconds of patience, in other words, against this
port's two milliseconds once.

Two milliseconds is shorter than a cold cache's first packet. The packet has to be fetched from an
uncached ring buffer, decoded by an SQE that has just been enabled, and answered by a CP whose
microcode was loaded moments earlier; a start that takes eight milliseconds is healthy and this
port called it a hang. Worse, the failure was reported as `kIOReturnTimeout` with nothing
distinguishing "the CP is slow" from "the CP never ran at all".

So the budget is now named once, in `NativeAdrenoCpInit.h`, and both waits use it:

```c
enum : uint32_t {NativeAdrenoCpStartTimeoutUs = 1000000u};
```

and the service waits the way the driver does, fence first and idle second:

```c
ring_status=ring_.wait(start_fence,&clock,NativeAdrenoCpStartTimeoutUs,nullptr)
    ==NativeAdrenoRingFenceComplete?kIOReturnSuccess:kIOReturnTimeout;
if(!ring_status)
    ring_status=ring_.idle(&clock,NativeAdrenoCpStartTimeoutUs);
if(ring_status)
    IOLog("NativeAdreno: CP start never became visible (0x%x)\n", ring_status);
```

The second half matters on its own: a CP that wrote its timestamp and left `RBBM_STATUS` busy has
finished the packet but is not ready for the next one, and `NativeAdrenoRing::idle()` is exactly
that pair (read pointer caught up, `GpuBusyIgnAhb` clear). The ring's `idle()` reads `CP_RB_RPTR`
on an a7xx and the memptrs shadow on an a6xx (`NativeAdrenoRing.cpp:159-163`), which is the same
word the ring already publishes its timestamps through, so no new mapping is involved.

`NativeAdrenoGpu::start()` has the same wait and takes its budget from
`NativeAdrenoGpuConfig::start_timeout_us`. Its comment now names `ADRENO_IDLE_TIMEOUT` and warns
that a short budget reports a working CP as a hang; the code was left alone because this class has
no production caller and its only test drives a fake clock that never advances the read pointer,
so an idle wait there would spin to its timeout rather than pass.

`scripts/check-cp-sqe-enable.py` pins the constant, its one-second value, the service's use of it,
the absence of the old literal, the fence-then-idle order and the log line. Six mutations cover
it, for twenty-two in all: the constant back to two milliseconds, the wait back to its own
literal, the idle call removed, the idle call spent twice, the log line dropped, and the
secure-mode write moved ahead of the idle wait.

## The chip is not configured before the ring is

`a6xx_hw_init()` is two halves. The second half - the SQE base, the ring, `CP_SQE_CNTL`, `a6xx_cp_init()` - is
what this port had been building up to for several rounds. The first half is `hw_init()`
(`a6xx_gpu.c:1209-1343`), which runs *before* the ring exists and programs the defaults the chip needs in order
to fetch anything at all. This port performed none of it: `grep` found no write of `RBBM_SECVID_TSB_CNTL`,
`UCHE_ADDR_MODE_CNTL`, `CP_MEM_POOL_SIZE` or `CP_AHB_CNTL` anywhere in `drivers/Adreno650`, and the only file
naming them (`NativeAdrenoA740HwInit.h`) is the a7xx table that nothing includes.

Three of those writes decide whether a start can work:

* `RBBM_SECVID_TSB_TRUSTED_BASE` and `_SIZE` left at their reset values reserve part of the address space
  for the trusted memory range. Linux zeroes both (`:1232-1233`) with the comment "we don't actually support
  secure memory rendering at this point in time and we don't want to block off part of the virtual memory
  space". A port that maps the ring and the SQE image into that window gets a fault that looks like a bad
  translation.
* The twelve `*_ADDR_MODE_CNTL = 1` writes (`:1236-1247`, "Turn on 64 bit addressing for all blocks") are
  what let a block interpret a 64-bit address at all. The GMU firmware is loaded above 4 GiB; without them the
  CP fetches from a truncated address.
* `CP_AHB_CNTL = 1` (`:1325`) sets the AHB default slave response to ERROR, so a bad register access faults
  instead of hanging the bus - the difference between a diagnosable failure and a silent one.

The rest is equally load-bearing and equally absent: `UCHE_FILTER_CNTL 0x804`, `UCHE_CACHE_WAYS 0x4`, the three
64-bit UCHE ranges (`WRITE_RANGE_MAX 0x0001ffffffffffc0`, `TRAP_BASE` and `WRITE_THRU_BASE
0x0001fffffffff000`), `CP_ROQ_THRESHOLDS_2 0x010000c0` / `_1 0x8040362c`, `CP_MEM_POOL_SIZE 128`,
`PC_DBG_ECO_CNTL 0x00180000`, `RBBM_PERFCTR_CNTL 1`, `RBBM_INTERFACE_HANG_INT_CNTL (1<<30)|0x1fffff`,
`UCHE_CLIENT_PF 1`, `RBBM_VBIF_CLIENT_QOS_CNTL 0x3` and `VBIF_GATE_OFF_WRREQ_EN 0x00000009`.

### The a630 is not every a6xx

Two of `hw_init()`'s choices are family decisions, and copying the wrong arm would be worse than writing
nothing. The GBIF halt pair at `:1215-1220` is gated on `a6xx_has_gbif()`, and that function is

```c
static inline bool a6xx_has_gbif(struct adreno_gpu *gpu) { if(adreno_is_a630(gpu)) return false; return true; }
```

(`a6xx_gpu.h`) - an a630 has no GBIF block to halt, and the two writes this port already performs during
preemption (`NativeAdrenoRing.cpp:204-211`, `:622-636`) are a different sequence entirely. So the preamble
deliberately omits them, and the host case asserts that `0x3c45` and `0x0016` never appear in the write list.

The other choice is `VBIF_GATE_OFF_WRREQ_EN`: the if-arm serves the a610/a640/a650 GBIF QSB block, the else-arm
serves an a630 with `0x00000009` (`:1265-1266`). An a630 takes the else-arm, and so does this port.

`UCHE_GMEM_RANGE_MIN/MAX` is skipped only for the a650 family (`:1278-1281`), so an a630 *does* write it, and
the window follows the chip's GMEM: `adreno_device.c:383` gives the a630 `SZ_1M`, so the range is
`[0x00100000, 0x001fffff]`.

### The preamble is forty writes, and the smoke test found two of them missing

`NativeAdrenoCpInit::preamble(io, gmem_bytes)` is the a630 subset: 40 dword writes in `hw_init()`'s order, with
`gmem_bytes` as its only argument (zero is refused, so a caller cannot silently place the GMEM window at a
default). The service calls it before `cp.run(`, with `0x00100000u` - the a630's megabyte - and the comment
names the three consequences above.

The first run of `work/tmp/preamble_smoke.cpp` failed with `peer.count == 38` against an expected 40, and the
cause is the kind of bug that only a counted write list catches: the UCHE range table iterated from index 1,
so the first of the three ranges was never written. The loop now walks the whole table, and the smoke test pins
each of the 40 writes by index. That is the reason the host case is written as a table of positions rather than
a set of "contains" checks.

`tests/test_cpinit.cpp` pins the offsets in order, both GMEM sizes (1 MiB and 2 MiB), the three refusals
(`nullptr`, a `NativeAdrenoRingIo` without `write32`, `gmem_bytes == 0`) with an empty write list, and a
mid-list write failure that poisons the object after exactly six writes.

`scripts/check-cp-sqe-enable.py` holds the declaration, all 33 enum offsets against `a6xx.xml.h`, the zeroed
trusted range, the twelve-entry address-mode table (each name exactly once), thirteen value pins, the computed
GMEM window, the absence of the GBIF halt, the refusal, the call's place before `cp.run(`, its 1 MiB argument
and nine test pins. Nine mutations in `work/tmp/cp_sqe_enable_negatives.py` cover it, for thirty-one in all: a
moved offset, a trusted size that is not zeroed, a dropped address-mode name, the GBIF halt re-added, the a610
`PC_DBG_ECO_CNTL` value, a frozen GMEM window, a preamble that runs after the start, a service that claims 2 MiB,
and a test that stops pinning the GBIF omission.

Two of the checker's own rules were too weak to catch those mutations and had to be tightened: the offset
message printed a four-digit spelling for a five-digit offset, and the GMEM rule accepted any text containing
`gmem_end` and `0x00100000u`, including a hard-coded `UINT64_C(0x001fffff)`. The rule now matches the
computation itself.

## The GMU's registers are four blocks, not three

An a630's GMU node declares three `reg` entries, and they are not the three blocks
this board used to name:

    gmu: gmu@506a000 {
        reg = <0x0 0x0506a000 0x0 0x30000>,
              <0x0 0x0b280000 0x0 0x10000>,
              <0x0 0x0b480000 0x0 0x10000>;
        reg-names = "gmu", "gmu_pdc", "gmu_pdc_seq";

`a6xx_gmu_rpmh_init()` writes through two different pointers: `pdcptr` is the
`gmu_pdc` resource and `seqptr` is `gmu_pdc_seq`, and the five sequencer
microcode words go through **`seqptr`** while the TCS1 and TCS3 handshakes and
`PDC_GPU_ENABLE_PDC` go through **`pdcptr`**. The RSC registers are not a node at
all — `gmu->rscc` is a separate resource when the tree has one and `gmu->mmio +
0x23000` when it does not, which is this tree's case, so the RSC block is the
core window's tail and is `0xd000` bytes long, not the `0x10000` the board
header used to claim.

That is four blocks: core, RSC tail, PDC, PDC sequencer. The board had three
slots, so the sequencer microcode was written into the PDC window — the TCS
register space — and the cold start would have polled a status bit that no write
in this port had set. Nothing caught it, because the PDC window's own `0x10000`
happened to satisfy the RSC window's `0x10000` pin by accident.

The driver made it worse in a way the board could not see: `NativeAdrenoService`
filled `gmu_windows[0..2]` from `windowAddress(0..2)` in order, so the board's
"RSCC" slot received the **PDC block** and its "PDC" slot the **sequencer
block**, and the real RSC tail was never bound at all. Every RSC write in the
cold start would have landed in PDC space.

The fix is a fourth window at each layer: `Sdm845GmuPdcSeq` in the board enum
with `SDM845_GMU_PDC_SEQ_BYTES`, `ShengGmuPdcSeq` in the shim (appended, so the
kit's own five indices keep their meaning) with `SHENG_GMU_WINDOWS_MAPPED` raised
to 4, `Sdm845GpuAttachPdcSeq` and `SDM845_GPU_ATTACH_MIN_PDC_SEQ` in the attach
header, and a driver that binds each block **by name** — core from entry 0, PDC
from entry 1, sequencer from entry 2, and the RSC slice derived from the core
window with `SDM845_GPU_ATTACH_RSCC_OFFSET` instead of aliased from the PDC
entry.

Two numbers moved with it. `SDM845_GMU_RSCC_BYTES` became `0xd000` — the size
the tree can actually deliver — and the attach header's `0x200` claim became
`0x1000`: the highest RSC dword this module writes is `RSCC_SEQ_MEM_0_DRV0 + 4`
= dword `0x184` = byte `0x610`, so a 0x200-byte block was never enough either.

`scripts/check-gmu-pdc-writes.py` now reads both patterns, sorts them by file
position, and fails when the first five entries are not the sequencer block or
any later one is not the PDC block. `scripts/check-gpu-windows.py` pins the GMU
node's three entries, the derived RSC slice, a floor for each PDC minimum
derived from the words written through it (20 bytes for the microcode, dword
`0x15e3` for the TCS data), and the driver's four named bindings — including a
rule that fails if the index loop comes back. Ten mutations in
`work/tmp/gmu_window_negatives.py` cover it: the microcode back in the PDC
block, a TCS bank in the sequencer block, the RSC slice aliased from the PDC
entry, the RSC slice keeping the core window's size, the sequencer entry bound
as the PDC block, the PDC block bound from the sequencer entry, the index loop
restored, the RSC claim back to `0x10000`, and the sequencer minimum shrunk
below the microcode it carries.

Two host tests failed when the change landed, and both failures were the
model's, not the tests': `test_sdm845gmu` asserted the microcode in
`fake.pdc`, and `test_sdm845gpuwindows` used a literal `0xfffc` as its
"too short" window — which is *longer* than the new `0xd000` pin, so the
binder accepted it.

### The fourth window was denied in the header that names it

`package/Sdm845GpuAttach.h` listed the windows the driver passes and, beside
`gmu reg[1]`, wrote that `reg[2] "gmu_pdc_seq" is not used by the cold start`.
That sentence survived the round that added the window: the enum below it has
`Sdm845GpuAttachPdcSeq`, `Sdm845GpuAttach.c` fills
`request->windows[Sdm845GpuAttachPdcSeq]` into `gmu_cookie.span[Sdm845GmuPdcSeq]`,
and `Sdm845Gmu.c` writes the five sequencer microcode words through it. A reader
who trusted the prose would delete the window and break the cold start on the
first TCS handshake.

`scripts/check-gpu-windows.py` now reads the attach header, `package/README.md`
and this file: a sentence that calls `gmu_pdc_seq` unused fails, and the header
must still say the window is used. Two mutations under
`work/tmp/gpu_windows_negatives.py` cover it — restoring the old denial, and
removing the sentence while leaving the enum.

The same header carried the same mistake one line up: `gpu reg[1] "cx_mem" is
not used either`. It is the CX misc window — `NativeAdrenoService.cpp` maps
`windows[1]` into `gmu_windows[ShengGmuCxMisc]` and the GMU platform reads and
writes its bytes — so the sentence was wrong in the same direction. The
checker now holds both names: `gmu_pdc_seq` and `cx_mem` may not be called
unused in the attach header or in `package/README.md` (this file is exempt
because it is the change log that has to quote the old sentence), and the
header must keep saying that each is a window the kernel binds. Ten mutations
cover the pair — the two old denials, the two sentences removed while leaving
the enum, and the six window arithmetic cases from before.

## The CP can write any register, and by default it may

`hw_init()`'s last act is `a6xx_set_cp_protect(gpu)` (`a6xx_gpu.c:1366`). Without it the command processor is
unrestricted: every packet that names a register writes it, so a malformed stream does not fail where it is
wrong, it corrupts whichever block it named and the failure surfaces later, in an unrelated engine, as a hang.
With it the same mistake raises `ACCESS_FAULT_ON_VIOL_EN` and arrives at the register that caused it.

The shape is three writes and a table (`a6xx_gpu.c:900-945`):

- `CP_PROTECT_CNTL` (`0x084f`) gets `ACCESS_PROT_EN | ACCESS_FAULT_ON_VIOL_EN | LAST_SPAN_INF_RANGE` = `0xb`.
  The third bit is the one that matters for the table: it makes the *last* span run to the end of the register
  space instead of stopping at its length field.
- The first `count - 1` entries of the family's table go to `CP_PROTECT(0)` onward, and entries that encode to
  zero are skipped rather than written.
- The last entry goes to `CP_PROTECT(count - 1)` by hand — slot 31 on an a630, which is `0x086f` — because it
  is the one `LAST_SPAN_INF_RANGE` leaves open. In the a630 table that entry is `0x80011c00`: base `0x11c00`,
  length zero, no-write.

An a630 takes the shared table (`a6xx_gpu.c:738-771`, the comment names a615/a616/a618/a619/a630/a640/a680);
the a650, a660 and a690 families each carry their own, and this port does not run on those. Each entry is
`A6XX_PROTECT_NORDWR` (bit 31 set: reads refused too) or `A6XX_PROTECT_RDONLY`, with the length in bits 18..31
and the base register in bits 0..17 (`a6xx_gpu.h:45-55`). `NativeAdrenoCpInit::protect()` writes the control
word first, then the thirty-two entries in order, and the service calls it between the `hw_init()` preamble
and `cp.run(`.

`tests/test_cpinit.cpp` pins the 33 writes by index, the `0xb` control word, every range against its slot, the
encoding of the open-ended last entry, and the two refusals (`nullptr`, a `NativeAdrenoRingIo` without
`write32`) with an empty write list. `scripts/check-cp-sqe-enable.py` gained `check_protect()`: the four enum
names, the control word's position ahead of the ranges, the `slot + 1u < CpProtectSlots` bound, the
skip-zero rule, the last-slot placement, the service call's position between preamble and start, the header
declaration and six test pins. Ten mutations in `work/tmp/cp_sqe_enable_negatives.py` cover it, for forty-one
in all.

The checker's own first version of the open-ended assertion was wrong in the way these things usually are: it
decoded the length from bits 18..31 without masking the NORDWR bit first, so the entry's own bit 31 read as
part of the length and the rule rejected a table that was right. `((expected[-1] & 0x7fffffff) >> 18) & 0x3fff`
is the fix, and the mutation that mistypes a range still lands.

## The blocks' clocks are gated by a table, and the table is the family's

`hw_init()` calls `a6xx_set_hwcg(gpu, true)` at `a6xx_gpu.c:1250`, between the twelve `*_ADDR_MODE_CNTL` writes
and the VBIF/GBIF QoS choice -- so before the CP ranges and before the UBWC parameters. Its shape is small and
its content is not: the a630's half of it is 105 register writes.

The shape, quoted from `a6xx_set_hwcg()` (`:698-735`):

```c
if ((!state && !val) || (state && (val == clock_cntl_on)))
    return;
...
gmu_rmw(gmu, REG_A6XX_GPU_GMU_GX_SPTPRAC_CLOCK_CONTROL, 1, 0);   /* Disable SP clock */
for (i = 0; i < info->hwcg_count; i++)
    gpu_write(gpu, info->hwcg[i].offset, state ? info->hwcg[i].value : 0);
gmu_rmw(gmu, REG_A6XX_GPU_GMU_GX_SPTPRAC_CLOCK_CONTROL, 0, 1);
gpu_write(gpu, REG_A6XX_RBBM_CLOCK_CNTL, state ? clock_cntl_on : 0);
```

Four things about it are worth writing down, because three of them are silent when wrong.

**The early return is not an optimisation.** The first read is of `RBBM_CLOCK_CNTL`, and a call that finds it
already equal to the family's word writes nothing at all -- not the table, not the SP-clock drop. This port has
no recovery path yet, so the only direction it takes is enable; but a warm reset that leaves the gates on must
not be reprogrammed, because the table's values are not idempotent in the presence of a running block.

**The SP clock is a GMU register.** `GPU_GMU_GX_SPTPRAC_CLOCK_CONTROL` is `0x00000080` in the GMU's own
register file (`a6xx_gmu.xml.h`), not in the GPU's -- so the sequence needs two windows, and the driver's
`NativeAdrenoCpInitGmu` adapter exists for exactly that. `hwcg()` refuses a missing GMU window rather than
skipping the drop: skipping it programs 105 registers with the SP clock still running.

**The word is the family's.** `clock_cntl_on` is `0x8aa8aa02` for an a630, `0xaaa8aa82` for an a610, and
`0x8aa8aa82` for everything else. The port writes the a630's.

**The table is the family's, and it is not the generic one.** `a630_hwcg[]` in `a6xx_catalog.c` carries 105
entries where the generic `a6xx_hwcg[]` carries more, and the two disagree in a value that looks like a typo and
is not: `RBBM_CLOCK_CNTL_RAC` is `0x05022022` for an a630 and `0x25222022` generically. The generic table also
carries four `GPU_GMU_AO_GMU_CGC_*` writes that an a630 must not receive. Copying the generic table -- the
obvious thing to do, since it is the one in `a6xx_gpu.c` above the per-family ones -- would gate four registers
the a630 does not have.

The host case pins 106 writes (105 rows plus the clock-control word), the two GMU accesses in order with the SP
bit observed clear and then set, the already-on path (no writes in either peer), and five refusals. The checker
compares all 105 rows by offset and value against the extracted table, requires the read, the early return, the
drop, the walk, the raise and the final write in that order, and requires the walk's bound to be `HwcgRows`
rather than a literal that can drift from it. Fifty-eight mutations under `work/tmp/cp_sqe_enable_negatives.py`
fail it.

## The acknowledgement budget was another board's

Every HFI message the cold start sends is answered by a GMU that has to run
firmware to answer it. How long the host is willing to wait is therefore a
statement about the firmware, and the statement this port shipped was not
measured on this board: `package/Sdm845GpuAttach.h` carried

```
SDM845_GPU_ATTACH_POLLS_PER_COMMAND   4u
SDM845_GPU_ATTACH_WAIT_INTERVAL_US  100u
SDM845_GPU_ATTACH_COMMAND_TIMEOUT_US 1000u
SDM845_GPU_ATTACH_TOTAL_TIMEOUT_US  10000u
```

with a comment saying where they came from -- `ShengGmuStartupLimits{4, 100,
1000, 10000}` in the SM8550 kit -- and `NativeAdrenoService.cpp`, the file that
actually runs on the machine, kept its own literal copy of the same four
numbers rather than reading them.

Four polls of a hundred microseconds are **three intervals**, not four: the
last read happens at 300 us and the loop then reports a timeout, while
`command_timeout_us` would not have cut it off until 1000 us. So the window a
firmware had to answer in was 300 us, and it was decided by a table copied from
a different SoC's bring-up kit.

Linux waits five thousand. `a6xx_hfi_wait_for_ack()` (`a6xx_hfi.c:100-119`)
is

```c
gmu_poll_timeout(gmu, REG_A6XX_GMU_GMU2HOST_INTR_INFO, val,
                 val & A6XX_GMU_GMU2HOST_INTR_INFO_MSGQ, 100, 5000)
```

and `gmu_poll_timeout` (`a6xx_gmu.h:140-142`) is `readl_poll_timeout` on
`gmu->mmio + (addr << 2)` with those two numbers. `readl_poll_timeout` reads
*before* it sleeps, so a 5000 us timeout at a 100 us interval is fifty-one
reads -- at 0, 100, ... 5000 us -- and the answer count is the timeout divided
by the interval plus one. Writing fifty here was the first thing this round got
wrong, and the checker caught it with "the polls cover 4900 us of a 5000 us
command timeout, so the last 100 us are unreachable".

The cost of the mistake is not a crash. `AdrenoHfiStartupValidateServices()`
bounds the four numbers but cannot know whether they are long enough, and
`AdrenoHfiStartupRun()` poisons the device on any stage failure. A firmware
that needs 400 us to answer INIT and a firmware that was never loaded produce
the same `AdrenoHfiStartupTimeout` at the same stage, the same poisoned device
and the same log line -- the difference between a slow GMU and an absent one
was unobservable, which is exactly the distinction this port keeps needing.

The four numbers now read

```
SDM845_GPU_ATTACH_POLLS_PER_COMMAND    51u
SDM845_GPU_ATTACH_WAIT_INTERVAL_US    100u
SDM845_GPU_ATTACH_COMMAND_TIMEOUT_US 5000u
SDM845_GPU_ATTACH_TOTAL_TIMEOUT_US 100000u
```

with the arithmetic in the header: the poll window has to cover the command
timeout, and the total has to hold five command timeouts because the legacy
sequence sends five messages before the ACD table. `NativeAdrenoService.cpp`
now builds `ShengGmuStartupLimits` from the four macros and includes the header,
so there is one statement of the budget instead of two.

`scripts/check-gmu-hfi-budget.py` holds it: it pins the four defines, refuses
the kit's `4`/`1000`/`10000` anywhere in a `SDM845_GPU_ATTACH_*` define, checks
the poll-window and five-command arithmetic, refuses a `ShengGmuStartupLimits`
literal in the driver and requires the four macro names and the include, and
reads the kit's own three bounds out of `AdrenoHfiStartup.c` to refuse a budget
past them. Ten mutations under `work/tmp/hfi_budget_negatives.py` fail it --
including the one that puts the driver's private `{4, 100, 1000, 10000}` copy
back.

## A hang is measurable only because two counters were told to count

`hw_init()` ends with two counter groups (`a6xx_gpu.c:1330-1331`, `:1358-1363`), and neither existed in this
port. They are the difference between a hang you can see and a hang you can measure: without the first, the
CP's own perfcounter reads zero whatever the ring did; without the second, the GMU reports no busy ticks,
which is the number a clock or power diagnosis starts from.

The CP side is one write. `gpu_write(gpu, REG_A6XX_CP_PERFCTR_CP_SEL(0), PERF_CP_ALWAYS_COUNT)` selects CP0
and tells it to count every cycle. `REG_A6XX_CP_PERFCTR_CP_SEL(i0)` is `0x000008d0 + i0` and
`PERF_CP_ALWAYS_COUNT` is 0, so the write is `0x08d0 = 0`.

The GMU side is three, and they live in a different block. `gpu_write(gmu, ...)` in Linux is
`gmu_write(gmu, ...)`, which adds `4 * offset` to `gmu->mmio` — the GMU core window, not the GPU window. So:

| what | GMU dword | byte offset | value |
| --- | --- | --- | --- |
| `GPU_GMU_AO_GPU_CX_BUSY_MASK` | `0x930e` | `0x24c38` | `0xff000000` |
| `GMU_CX_GMU_POWER_COUNTER_SELECT_0` | `0x5041` | `0x14104` | `rmw`, mask `0xff`, set `BIT(5)` |
| `GMU_CX_GMU_POWER_COUNTER_ENABLE` | `0x5040` | `0x14100` | `1` |

The select register is the one worth reading twice. Linux writes it with `gmu_rmw(..., 0xff, BIT(5))`, which
clears the low byte and sets bit 5 — it does not overwrite the register. A plain write of `BIT(5)` would clear
the counter-source bits the field carries, and the counter would count whatever source 0 happens to be. That is
the sort of defect that does not fail: the counter runs, the number is plausible, and the diagnosis drawn from
it is wrong.

This port performs the writes as one step, `NativeAdrenoCpInit::counters()`, after the decode parameters and
before the command stream, through the same `NativeAdrenoCpInitGmu` adapter the clock gates introduced. Linux
splits them — CP0 before `a6xx_set_ubwc_config`, the trio after the CP protect ranges — but nothing reads either
counter until someone is diagnosing, so one failure line naming both is worth more than matching the order.

The host case pins one GPU write (`0x08d0 = 0`) and three GMU writes at byte offsets `0x24c38`, `0x14104` and
`0x14100`, with the select read back as `0x0000ff00` and written as `0x0000ff20` — the high byte survives, which
is the whole point of the mask. The checker requires the five steps in order, the `0xff` mask on the select
write, and the GMU core window rather than the GPU one. Sixty-seven mutations under
`work/tmp/cp_sqe_enable_negatives.py` fail it.

## A texture is decoded from a bank, and the bank is a guess unless it is written

`a6xx_set_ubwc_config(gpu)` (`a6xx_gpu.c:947-1021`) is the last thing `hw_init()` does with the
decode path (`:1333`). UBWC is the compressed-surface layout every buffer this GPU will ever sample
is written in, and the parameter that decides whether it reads back correctly is `hbb_lo`: the two
bits of the highest DDR bank, offset by the thirteen the hardware requires. The function's own
comment says what the value should be and where it does not come from:

> The Highest Bank Bit value represents the bit of the highest DDR bank. We then subtract 13 from it
> (13 is the minimum value allowed by hw) and write the lowest two bits of the remaining value as
> hbb_lo and the one above it as hbb_hi to the hardware. This should ideally use DRAM type detection.

It does not use DRAM type detection. It starts at `hbb_lo = 2` — "HBB = 15" — and then every arm
that changes it belongs to another family: a610 takes `1`, a619_holi takes `0`, a650/a660 take `3`,
a690 takes `2` with `amsbc` and `rgb565_predicator` set, 7c3 takes `1`. An a630 matches none of
them, so it keeps the initialisers: `hbb_lo = 2` and zero for `hbb_hi`, `min_acc_len`, `ubwc_mode`,
`amsbc`, `rgb565_predicator` and `uavflagprd_inv`. a618 is the one family that returns before
writing anything at all; an a630 is not it.

The four writes that follow are the same number placed three ways:

| register | offset | value on an a630 | why |
| --- | --- | --- | --- |
| `RB_NC_MODE_CNTL` | `0x8e08` | `0x4` | `hbb_lo << 1`; also carries `amsbc`, `min_acc_len`, `ubwc_mode` and `rgb565_predicator`, all zero here |
| `TPL1_NC_MODE_CNTL` | `0xb604` | `0x4` | same word, without the RB-only bits |
| `SP_NC_MODE_CNTL` | `0xae02` | `0x4` | same word, without `amsbc` |
| `UCHE_MODE_CNTL` | `0x0e01` | `0x400000` | `hbb_lo << 21`, plus `min_acc_len << 23` |

`NativeAdrenoCpInit::ubwc()` writes exactly those four, in that order, and the service calls it
between `cp.protect(&cp_io)` and `cp.run(` — the same place `hw_init()` puts it, after the register
ranges and before anything is submitted.

The failure mode is why this is worth its own entry point. A wrong `hbb_lo` is not a fault and not
a timeout: the GPU decodes the compressed surface from the wrong bank and the result is a tiled,
striped picture. On this port the a650 family's row is the tempting one to copy — it is the row
`ShengGmu` was written against, and `0x1e`/`0x16`/`0x3e`/`0x400000` are what it would produce — and
copying it would look like success until the first frame was drawn. `scripts/check-cp-sqe-enable.py`
therefore forbids the other families' literals (`0x1eu`, `0x3eu`, `0x16u`) anywhere in `ubwc()`'s
body, not merely from the write statements: the rule is that an a630 sets nothing but `hbb_lo`.

`check_ubwc()` pins the seven enum names and their values, the shared mode word
(`nc_mode = UbwcHbbLoA630 << UbwcHbbLoShift`), the three blocks that take it, UCHE's own shift of
21, the write order, the absence of every other family's constants, the service call's position
between protect and start, and five test pins. Eight mutations cover it in
`work/tmp/cp_sqe_enable_negatives.py`, which now runs forty-nine cases.

Two of my own mistakes are recorded here because both were caught by the mutation suite rather than
by reading: the first negative anchored a service block that had already grown a comment, and the
second expected the checker's message with a comma the checker does not emit. A mutation suite is
only as good as its anchors, and an anchor that silently matches nothing is a case that has stopped
testing anything — the suite asserts every anchor appears exactly once for that reason.

## The timestamp is read inside the request it needs

`NativeAdrenoTimer::read()` read the always-on counter and nothing else.  Linux reads it
differently, and the difference is the whole point:

```c
static u64 a6xx_gmu_get_timestamp(struct msm_gpu *gpu)
{
	u64 value;

	mutex_lock(&a6xx_gpu->gmu.lock);

	/* Force the GPU power on so we can read this register */
	a6xx_gmu_set_oob(&a6xx_gpu->gmu, GMU_OOB_PERFCOUNTER_SET);
	value = gpu_read64(gpu, REG_A6XX_CP_ALWAYS_ON_COUNTER);
	a6xx_gmu_clear_oob(&a6xx_gpu->gmu, GMU_OOB_PERFCOUNTER_SET);

	mutex_unlock(&a6xx_gpu->gmu.lock);
	return value;
}
```

The counter sits behind a domain that can be collapsed.  A read taken outside the request
returns whatever the last powered instant left in the register, and the caller has no way to
tell that from a measurement.  The request is what makes the number mean something.

The bits are the family's, like every other out-of-band bit in this port.  `a6xx_gmu_oob_bits[]`
gives `GMU_OOB_PERFCOUNTER_SET` `set 17, ack 25, clear 25` for a legacy GMU and
`set_new 28, ack_new 30, clear_new 29` for the rest; an a630 is legacy, so it uses the first
three.  None of the six numbers existed anywhere in this repository before this round, which is
why the bracket could not be written by copying a neighbour.

**The board's half.**  `Sdm845GmuReadTimestamp()` takes the request through the same `set_oob()`
helper `gfx_rail_on()` and `sptprac_enable()` use — write `HOST2GMU_INTR_SET`, poll
`GMU2HOST_INTR_INFO` for the answer, and write the clear whatever came back — then reads the
counter's two dwords at GMU dwords `0x5088`/`0x5089` high, low, high, and keeps the pair only
when the two high words agree.  A rollover costs a retry, not a value.  `TIMESTAMP_RETRIES` is
eight, the same count the driver's `TimerRetries` uses, because the two read the same register
and should give up at the same point.

The board's dword and the driver's byte offset name the same register — `0x14220 / 4 == 0x5088` —
and both files now say so, because that identity is the only thing that keeps the two halves from
drifting apart silently.

**The driver's half.**  `NativeAdrenoTimer` gained a GMU handle (`NativeAdrenoTimeGmuIo`: read,
write, wait, and the family flag) and `attachGmu()`.  The bracket is conditional:

```c
const bool bracket = source_ == NativeAdrenoTimeGmu && gmu_.write32 != nullptr;
```

The CP counter is not behind a switchable domain, so asking the GMU about it would be a request
that changes nothing; and a timer attached without a GMU handle keeps working exactly as before.

An unanswered request is a refusal, not a warning.  The first draft read the counter anyway and
returned the value with a timeout alongside it, on the reasoning that the request may have been
taken even if the answer was not seen.  That is wrong for the reason the bracket exists: the
counter is behind the domain the request was supposed to wake, so a read taken after an
unanswered request is precisely the number with no measurement behind it.  The code now writes
the clear and returns `kIOReturnTimeout` without touching the counter.

**What the tests pin.**  The board's unit test runs the value, the rollover, a counter that never
settles, a GMU that never answers, the newer family's bits, both refusals and an I/O failure; the
driver's `test_timer.cpp` pins the request and clear bits for both families, the ack poll count
(`waits == 100`), that the CP source sends nothing, that a silent GMU leaves `peer.reads == 0`,
and that a handle without `write32` is refused.

**A lesson about the stub.**  The driver test failed the first time with
`unbound.attach(nullptr,NativeAdrenoTimeCp)==kIOReturnBadArgument` — and the driver was right.
`work/tmp/stub/IOKit/IOTypes.h` numbered the return codes differently from
`drivers/Adreno650/tests/XnuMemoryFixture.h` (`kIOReturnBadArgument` was 2 in the fixture and 1
in the stub), so a value produced by a translation unit built against the stub could never
compare equal to the fixture's constant.  The stub now carries the fixture's numbers, with a
comment saying why the two must agree.  A host stub is a copy of an ABI, and a copy that drifts
silently turns every assertion that crosses it into a coin flip.

`scripts/check-gmu-timestamp.py` pins all of it: the two counter dwords, the six bits, the
`set_oob` call, the read after the request, the high/low/high order, the rollover comparison, the
`(high << 32) | low` assembly, the bounded retry, the clear through `HOST2GMU_INTR_SET` after the
read, the poisoned refusal before the request, the driver's bracket predicate, the four code
positions in order, the timeout that returns before the counter, and twenty test pins.
`work/tmp/gmu_timestamp_negatives.py` runs twenty-six mutations against it, all caught.

## The driver's tests had never been built

The GPU driver under `drivers/Adreno650` carries twenty-four host C++ test files.  They were
written for the macOS side and nothing in this repository ever compiled them: `scripts/
run-board-tests.py` covers `package/`, the workflow called it and stopped, and the driver's
tests were run by hand on a developer's machine, if at all.  A test nobody builds is a claim
nobody checks, and this round built them on the host to find out what the claim was worth.

Four did not compile.  `test_gpumem` and three others included `IOKit/IOTypes.h`, which exists
only on the macOS SDK; the first host stub for it then split the return codes from
`drivers/Adreno650/tests/XnuMemoryFixture.h` (`kIOReturnBadArgument` was 2 in the stub and 1 in
the fixture), so a value produced against the stub could never compare equal to the fixture's
constant.  The stub now carries the fixture's numbers, with a comment saying why the two must
agree.  `test_cpinit` initialised `NativeAdrenoCpInitConfig` with three fields where the
structure has four and the default `generation = 0` selects the a7xx sequence, which is what
those cases intend; seven initialisers gained the trailing zero.  `test_gmuplatform` built five
of the six `ShengGmuWindows` after round 108 appended `ShengGmuPdcSeq`, so `bind()` refused at
its first check.

Three more compiled and asserted things the driver never did, which is the more interesting
outcome:

- `test_gpu` expected `NativeAdrenoIrq::mask()` in `RBBM_INT_0_MASK`.  `NativeAdrenoGpu.cpp:63`
  deliberately calls `irq_.programMask(nullptr, generation == 6, false)`, and `serviced = false`
  makes that function write zero: a mask nobody clears leaves the level-triggered line high
  from the first indirect buffer onward.  The test now pins `0u` and checks that it differs
  from the a6xx mask.
- `test_gpu`'s fake register file was `0x10000` words, but the always-on counter the timer
  reads sits at byte `0x14220`.  The first timestamp read in that test indexed past the end of
  the vector and tripped the fake's own bounds check.  The file is now `0x40000` words, the
  size of the GPU window the registers live in.
- `test_gpu`'s "unanswered GMU" case built a config with no `gmu` field, so there was no
  bracket to time out on and the read succeeded; the case made the exact mistake the bracket
  exists to prevent.  It now binds a handle that never acknowledges.
- `test_ring` looped to seven attach write failures where `program()` makes six calls (twelve
  dwords: `CP_RB_BASE` twice, `CP_RB_CNTL`, `CP_RB_RPTR_ADDR` twice, `CP_SCRATCH(2)`; `CP_RB_WPTR`
  is deliberately not written).  The seventh failure therefore produced no error, and the
  assertion that followed had never been reached before.
- `test_ring` also asserted the context-reset prologue on a ring that never changed context.
  `reset_pending_` starts false and `useContext()` is what raises it, which matches mainline's
  `if (ctx->seqno == a6xx_gpu->base.base.cur_ctx_seqno) return;`.  The test now pins the
  CCU-only prologue of a first submission, switches context and pins the full nineteen-word
  entry, then pins that a third submission in the same context is CCU-only again.
- The same block compared `CP_SET_PROTECTED_MODE 0` against `0x705f0001`.  `AdrenoPM4Type7()`
  sets bit 23 from `odd_bit(opcode)`, and `0x5f` has six set bits, so the word is `0x70df0001`.
  The literal was wrong because the arm had never run.
- `test_cpinit` read `CP_PROTECT` slot 31's length without masking bit 31 (which the
  `A6XX_PROTECT_NORDWR` encoding shares with the flag), expected a log entry for a write that
  was refused, and pinned the SP clock with the wrong polarity in two places.  Its
  "failed raise" case asserted that nothing was written, but the second GMU write is the raise,
  which happens after all 105 table rows; the case is now split into the drop and the raise.

`scripts/run-driver-tests.py` builds and runs all ten with the stubs in
`drivers/Adreno650/tests/hoststub`, and the workflow calls it next to the board tests.  The
table is explicit, not discovered: a test's link set is a statement about the production code
it exercises, and `test_ring` links the preemption record writer on purpose.  Three driver
translation units are AArch64-only and are never linked here (`NativeAdrenoPreempt.cpp` is now
guarded around its single `dsb`, `NativeAdrenoCpu.cpp` reads system registers, and the IOKit
class implementations need the real IOKit).

The panel that made the bracket reachable at all: `NativeAdrenoGpuConfig` gained
`NativeAdrenoTimeGmuIo gmu`, and `NativeAdrenoGpu::start()` refuses half a handle before the
board is touched ("both directions or neither"), then calls `timer_.attachGmu(&config->gmu)`
only when the handle has a writer.  `scripts/check-gmu-timestamp.py` pins the field, the
refusal, the conditional attach and the test's two bracket pins; the mutation suite is thirty
cases, all caught.  The whole suite runs from a clean checkout:

    python scripts/run-driver-tests.py
    failures 0

## The flash plan is the phone's own partition table

The handset answers `adb devices` as `27f4f45d recovery` and its shell is `uid=0(root)`, so every number the flash needs was read from the phone on 2026-12-01 instead of taken from a reference board. `docs/FLASHING.md` records them; `scripts/check-flash-plan.py` holds `board.toml` and both documents to them.

- `boot_a` is `/dev/block/sde11`, 131,072 sectors of 512 bytes (64 MiB), and `boot_b` is `sde39` at the same size. The stock `boot_a` header parses as `ANDROID!` with kernel 13,436,699 B at `0x8000`, ramdisk 18,376,167 B at `0x1000000`, tags `0x100`, page size 4096 and header version 1 -- which is `[bootimg]` and `[bootimg.image]` field for field. The bootloader that loaded that header is the one that has to parse this port's image, and it asks for the same layout.
- `system_a` (`sda13`, 5,857,280 sectors = 2.79 GiB) already carries the volume this port builds: its boot sector reports `total sectors = 294,912` (= 144 MiB / 512) and its root directory carries the label field `ENCHILADAES`, which is what `mformat -v ENCHILADAESP` leaves in an eleven-character field, plus one `EFI` directory. That is the same volume `payload.py` writes (`sectors = size_mib * 2048`), so the flash target and the build target agree by measurement rather than by convention.
- Both stock boot images were pulled off the phone and hashed on it and again on the host, and the two hashes agree: `boot_a` `8b6b62d619122a4a5ecf8cf18a068b017ec06a6cd2a89f0ea26167db6523beff`, `boot_b` `81845a81da542db512de6d0c6736e4e7fd65d84486c633df9c9f4297d8b795b7`; `dtbo_a` `34c44c67b498af5bdafcb71c9ed5854f5b186d2cceb6ebbc23b064bb38007159` was hashed without being written. Both images are 67,108,864 bytes -- the whole partition, zeros at the tail -- and live outside the repository under `oneplus6-ios/work/device-backup/`. `docs/FLASHING.md` carries the restore command. **The recovery image moved on 2026-12-02**: the owner re-flashed their own TWRP build (3.7.0_11-0, sha256 `7e37e6df...`) and asked that this build be the one kept from now on, so the hashes above are history. `docs/recovery-baseline.toml` is now the only place the image, its size and its hash are written; `scripts/flash-first-boot.py` reads it instead of carrying a literal, and `scripts/check-flash-plan.py` holds the tool, both documents and this record to it.
- The first boot writes `boot_a`. That was measured the hard way on 2026-12-01: `fastboot boot boot.img` answered `Booting FAILED (remote: 'Failed to load/authenticate boot image: Load Error')`, and the same line came back for the format-1 `boot-noramdisk.img` (header v0), a variant with a 1 MiB ramdisk, a hand-edited header v0 and a header-v0 image with the trailing FDT stripped. `unlocked: yes` and `secure: yes` are both true, and this ABL will not `boot` an image it cannot authenticate. `fastboot flash boot_a boot.img` followed by `fastboot reboot`, however, reached the **UniXNU firmware menu** (`timeout = 3`, entry `enchilada first boot: XNU to console`) and entered `QUALCOMM CrashDump Mode` when the countdown handed over -- the furthest this port has run on hardware. So the plan writes two partitions, and the saved stock `boot_a` is a required argument of the tool, not advice.
- The volume on the phone is the volume the image job built: `dd` read the first 144 MiB of `system_a` back off the phone and its sha256, `945ed224fcd42a5295599e9a3fbbd0daccd84732be19ffbebad90ea2b903fb6a`, is the artifact's. Its FAT32 root holds `EFI/UNIXNU/UNIXNU.TOM`, `EFI/UNIXNU/PAYLOADS/KERNEL.ADT` and `KERNEL.MACHO`; `UNIXNU.TOM` is `version = 1`, `[boot] timeout = 3`, `default = "xnu"`, and the `xnu` entry names `Payloads/kernel.macho` with the same `gpu-bringup=0` argument list the payload JSON carries.
- The boot image carries **no ramdisk**: `board.toml [payload] in_boot_image = false`, and `scripts/unixnu/cli.py cmd_bootimg()` is what reads it. The reason is a window, not a transfer size: the firmware's own DEBUG line is `ENCHILADAMEM: initrd 0x8454D000-0x856FEF79 mapped as reserved Success` -- 0x11b1f79 = 17.7 MiB -- while the ABL accepted a 203 MiB boot image. Measured on this handset: a 16 MiB zero-filled ramdisk reached the firmware menu, a 32 MiB one took the SoC into EDL, and the 144 MiB payload volume came back to fastboot after `Booting OKAY`. Without the key the release would attach that volume as the ramdisk, eight times the mapped window.

The checker's mutations move one thing each -- page size, header version, payload size, label, a stock hash, a device node, the rollback command, the write order, the `in_boot_image` key, the initrd window, a document that still claims the first boot writes no `boot_a`, a missing rollback write, and a tool that stopped reading `FAILED` -- and every one is caught. It reads files only, so it runs on a host with no phone attached.

## The CPUs never told XNU what the timebase was

The SoC layer's `/cpus` node listed eight `cpu@N` children and nothing else.
The vendor FDT does not carry a `timebase-frequency` under `/cpus` either --
Linux reads `/soc/timer`'s `clock-frequency` (the live FDT says `0x124f800`,
19.2 MHz) -- so nothing on the Linux side noticed, and every check this port
had was happy with the node.

The ADT generator is not the Linux side.
`scripts/unixnu/devicetree.py:388-404` builds one `cpuN` node per enabled CPU
and copies `/cpus`'s `timebase-frequency` into each one; XNU reads its timebase
from that property.  The first dispatched run of the image job stopped the
payload step with `unixnu: cpus: timebase-frequency requires one cell`, which
is the generator refusing to invent a number.

`dts/sdm845.dtsi` (SoC layer) now declares `timebase-frequency = <19200000>;`
in `/cpus`.  The value is not a choice: it is the same 19.2 MHz the architected
timer runs at, and `scripts/check-cpus.py` compares the two rather than pinning
a number with nothing behind it.  The checker also holds the nodes the ADT
generator depends on: `cpu@0`..`cpu@7` in order, their `reg` values the eight
MPIDR affinities `0x000`..`0x700`, and a `/psci` node with a `method`.  Eight
mutations under `work/tmp/cpus_negatives.py` are all caught: the timebase
removed, the timebase disagreeing with the timer, `cpu@7` removed, `cpu@3`
pointing at another core, a CPU without `reg`, the PSCI method removed, and a
board `/cpus` override.

## The first boot waits for a phone that is not there yet

The first version of `scripts/flash-first-boot.py` refused the moment
`fastboot devices` came back empty. That is the wrong default for this port,
because the runbook it implements expects the operator to power-cycle the
phone by hand -- the state the phone was in on 2026-12-01, when
`fastboot reboot recovery` answered `Rebooting into recovery OKAY` and the
phone then stopped enumerating entirely until it was power-cycled.

So the tool has two waits and both exist because of measured behaviour:

- `--settle SECONDS` polls for a device instead of refusing at once, and when
  nothing appears it refuses with the key combination to use (Power + Volume
  Down for about ten seconds; if that does nothing, Power alone for fifteen
  seconds, then Power + Volume Down again). A tool that refuses the moment it
  looks finds nothing every time, so it can never be the thing that runs.
- `--watch SECONDS` watches where the phone goes after the reboot. This is
  the only verdict a host reaches without a cable: a phone that comes back to
  fastboot did not reach a console, and a phone that stays off the bus for the
  whole window is the shape of a boot that did. The command returning says
  nothing at all -- `fastboot reboot recovery` returned `OKAY` on a phone that
  was about to disappear.

The selftest asks about verdicts, not prose: a tool that boots and never looks
again still reports `booted`, so the assertions count polls rather than trust a
flag, and the selftest's own runs are silenced so a passing check pass prints
one line. Two of the six negative controls for this tool were wrong before
they were right -- mutating a function's *name* produces a traceback rather
than a checker message, and an assertion on `booted` is satisfied by the
non-watching tool it was meant to catch.

## The first boot is a program, not a paragraph

`docs/FLASHING.md` says what the first boot is: write the payload volume to
`system_a`, write the boot image to `boot_a`, reboot.  A document cannot refuse,
so `scripts/flash-first-boot.py` is the same runbook with the guards in code:
exactly one fastboot device, `current-slot` = a, a `max-download-size` that holds
144 MiB in one transfer, a payload of exactly the volume's size, a boot image
that is `ANDROID!` with 4096-byte pages, header version 1 and no ramdisk, and a
`--rollback` file that is 64 MiB and hashes to the stock `boot_a` measured off
this handset.  Anything else stops before the first write.

Its `selftest()` runs every refusal against a fake fastboot once inside the
program and again on every `scripts/check-flash-plan.py` pass, so a guard that
stopped refusing fails the gate rather than the phone.  The first version of
the tool had two defects the selftest caught: `getvar slot-successful:a`
returned `a: yes` because the parser split on the first colon in the variable
name, and the v0 mutation wrote into the os_version word instead of the
header-version word.  Both were invisible until something exercised them.

The first version also refused a phone whose `slot-successful:a` was not
`yes`, which was the runbook's rule.  Measured in the bootloader on
2026-12-01, this phone answers `no` -- the format-1 builds wrote
`system_a` and the slot stopped being marked successful -- so the tool
refused the very phone the runbook was measured on.  The flag is now a
warning: the first boot writes `boot_a` on a slot nothing has marked
successful, so the flag gates nothing in this plan, while `current-slot`
still must be `a` and `max-download-size` (805306368 bytes measured) still
must hold the 144 MiB transfer.

A later defect was worse because it hid a refusal: fastboot printed
`Booting FAILED (remote: 'Failed to load/authenticate boot image: Load Error')`
and exited 0, and the tool's first version trusted the exit status and
reported "the phone came back to fastboot after 0 s" as a success.  It now
treats a `FAILED` line as the verdict and the exit code as corroboration, and
its selftest pins that case.

The checker briefly read a stale `__pycache__` entry for the tool: a
same-size edit inside the same second leaves a `.pyc` the import system
still trusts, and the negative control caught the checker agreeing with
old bytecode.  `check_tool()` now compiles the source text directly.

The tool then learned the probe route the runbook had already measured.
Writing `boot_a` on every run was right for the first boot and wrong for a
probe: a probe exists to replace the boot image with something that may
loop, and this phone has no recovery on either slot once `boot_a` stops
holding TWRP.  `--probe` therefore plans `flash system_a`, `flash boot_b`,
`--set-active=b`, `reboot`, and never names `boot_a` at all.  It still
demands `--rollback ../device-backup/boot_a.stock.img` and hashes it,
because that file is the proof of what `boot_a` keeps while the probe runs.
The selftest pins both halves: the probe plan's four commands, and its
refusal of a missing rollback image and of a phone already on slot `b`.

## The image job is the only step that makes something flashable

The kernel job compiles a Mach-O and uploads it. Nothing in this repository
turned that kernel into the two files the phone reads: the payload volume and
the boot image. Three commands do it, and all three are Linux-only.
`unixnu build payload` writes the 144 MiB FAT32 volume from a kernel and the
ADT that `board.toml` describes; it needs `mformat` and `mcopy`.
`unixnu build firmware` writes the firmware volume from the Mu-Silicium
checkout `board.toml` pins, and it needs EDK II's BaseTools and `make`.
`unixnu bootimg` puts the boot shim around that volume, and it needs a
freestanding aarch64 clang plus `llvm-objcopy`. None of the three runs on the
Windows host this port is written on, and the tree passed every check it had
without ever producing an image that could be flashed.

The `image` job is those three steps in that order, and only when dispatched.
It reuses the `kernel-macho` artifact of its own run instead of compiling a
second kernel, checks out Mu-Silicium at the revision `board.toml [firmware]`
pins, builds the payload from the downloaded kernel, builds the firmware
volume from that checkout's own `Mu_Basecore` submodule (`--edk2
../uefi/Mu_Basecore`: `board.toml [firmware]` leaves it out of the submodule
list on purpose, and `package.edk2_dir()` refuses to guess a tree), and makes
the boot image with `--ramdisk none`: the firmware maps
`0x8454D000-0x856FEF79` of initrd (17.7 MiB) and the payload volume is
144 MiB, so a boot image that carried it would reset the SoC into EDL before
any of this port's code ran. It uploads the two payload volumes and `boot.img`,
and a missing image is an error rather than a warning.

The header it asks for is the stock `boot_a` header measured in the section
above: 4096-byte pages, kernel at 0x8000, tags at 0x100, header version 1,
base 0. `scripts/check-image-job.py` holds the job to the board's numbers --
the dependency on the kernel job, the dispatch-only condition, the three
commands, the pinned Mu-Silicium revision (which must equal
`board.toml [firmware] revision`), the uploaded paths and the header fields --
and with `--image` it reads a produced boot image and checks the magic, the
header version, the kernel and tags addresses, that the ramdisk is empty and
that the kernel fits. Seventeen mutations under
`work/tmp/image_job_negatives.py` are all caught: the job deleted, `--ramdisk
none` dropped, the pinned revision changed, the page size halved in
`board.toml`, `in_boot_image` turned back on, the boot image dropped from the
upload, `if-no-files-found` relaxed to a warning, the header version raised to
2, the read-back step removed, the original header unpack restored, the
platform seed dropped from the payload step, the EDK II tree dropped, the
GPU-off switch dropped, the GPU-on volume dropped from the upload, the two
payload builds swapped, the RELEASE target dropped, and a patch the checkout
does not carry put back in the list.

The first run that built a boot image also showed that this checker had been
comparing `board.toml` against its own copy of the numbers. The image job
reported `Build the boot image` green and then failed one step later with

```
FAIL: .../boot/boot.img: tags at 0x1e00000, not 0x100
```

`board.toml [bootimg]` spells four scalars (`pagesize`, `kernel_offset`,
`ramdisk_offset`, `tags_offset`) and `[bootimg.image]` spells the rest
(`header_version`, `base`). `scripts/unixnu/bootimg.py` `settings()` read only
the second table, so every scalar fell back to `DEFAULTS` -- `tags_offset`
0x1e00000, a Mu-Silicium default for a different device -- and the produced
header said so. The check agreed with the board because it read the board, not
the framework: a checker that restates a number instead of asking the code that
consumes it can only catch a typo, never a missing wire.

`settings()` merges the `[bootimg]` scalars now, with `[bootimg.image]` still
winning as the more specific table, and `scripts/check-image-job.py` asks the
framework for the resolved header instead of comparing against its own copy:
`settings_from_framework()` imports the sibling `UniXNU-fmt2` checkout and
fails if it is absent, so a board table the framework stops reading fails here
rather than one step after the build. Six mutations are caught -- the merge
removed again from the framework, and `tags_offset`, `kernel_offset`,
`header_version`, `ramdisk_offset` and `base` each changed in `board.toml`.
`tests/build/test_bootimg_settings.py` in the framework holds the merge itself
(five cases: the board's offsets win, `[bootimg.image]` still wins over a
scalar above it, a board that names nothing keeps the defaults, the device
config still supplies what the board omits, and non-mkbootimg keys such as
`dtb_node` do not leak into the command line); reverting the merge fails it
with `31457280 != 256`, which is the same number the image job printed.

The first dispatched run of that job died at the payload step with
`the platform seed is not stored in any repository: pass --unique-chip-id HEX
(or UNIXNU_UNIQUE_CHIP_ID)`: `board.toml [payload.adt] unique_chip_id` is
`"required"`, so the seed has to arrive from outside the tree. The job now
takes `secrets.UNIXNU_UNIQUE_CHIP_ID` when the repository has one and
otherwise generates a random 32-bit seed and warns, which is what the format-1
pipeline did -- a seed only has to be a seed, not this phone's identity.

### The firmware is built RELEASE, and the patch list is the checkout's

The first dispatched image job that got past the payload died at the firmware
step with `error: can't open patch '.../uefi/Resources/MuPatches/mu-edk2-pcddxe-probe.patch'`.
That entry came in with the format-2 scaffold from the format-1 tree, where it
was a 2026-11-07 diagnostic -- four DEBUG prints on PcdDxe's entry path, to be
"removed once answered".  It was answered: the DXE failure was the build
target, not the PCD database.  And the file was never part of the pinned
checkout's `Resources/MuPatches/`, so a pipeline that inherited the entry could
not get past `git apply`.  The list is now exactly the four patches that exist
in the checkout (`Auth-Service`, `Boot-Manager`, `Timer`, `Usb-Bus`), and
`scripts/check-image-job.py` compares the list against that set instead of
trusting the comment above it.

The target is the second half.  `firmware.py` defaults to DEBUG, and the
2026-11-07 bring-up measured what that means on this phone: the DXE dispatcher
logged 14 LoadImage failures, every one Out of Resources, the DXE page pool ran
out after APRIORI index 31, six architectural protocols were never installed
and DxeCore asserted at DxeMain.c(581).  The community
`boot-enchilada-2301.1` image starts because it is a RELEASE build.  The image
job now passes `--target RELEASE`, and the checker refuses a job that does not.

The boot image step then stopped on `the firmware needs a Mu-Silicium
checkout: --uefi DIR (or UNIXNU_UEFI)`: `cmd_bootimg()` assembles the
volume from the checkout's `BootShim/BootShim.S` and
`Resources/Scripts/mkbootimg.py`, so it needs the same `--uefi ../uefi`
the firmware step already had.  Three steps, three of them needing the
checkout, and only one of them named it -- which is the kind of gap a
chain of separate commands hides and a single `unixnu release` would
not have.

### One kernel, two volumes

The image job builds the payload twice.  `payload-gpu-off.img` carries
`--kernel-arg gpu-bringup=0` and belongs to the first boot; `payload-gpu-on.img`
is the same kernel with the board's own arguments, for the boot after the
console has proved the kernel reaches userland.  The order is the point: the
GPU-off build runs first, is copied out, and only then does the second build
overwrite `payload.img`.  A job that built the GPU-on volume first would ship
two copies of the same image and hand the "first boot" the very thing this
split exists to keep out of it -- a collapsed GX rail or a wrong SMMU bank
takes the phone off the bus with no line to read.

`scripts/check-image-job.py` holds both names, both upload paths and the
build order; `scripts/check-flash-plan.py` holds `docs/FLASHING.md` to
`fastboot flash system_a payload-gpu-off.img`.  The images are the artifact of
the run, not of a comment.

### The boot image reader had never read a boot image

`check_image()` unpacked `struct.unpack_from('<10I', data, 8)` into **eight**
names. The header after the magic is kernel size, kernel address, ramdisk
size, ramdisk address, second size, second address, tags address, page size,
header version, os version -- so the eight-name form read the *page size* out
of `tags_addr` and the *header version* out of `page_size`. Nothing noticed
because `--image` had never been given a file: the checker's eight mutations
all damaged the workflow text, not the reader.

The first real file it was pointed at was `work/out/boot-noramdisk.img`, the
1,732,608-byte boot image built by this same `mkbootimg.py` path in format 1
(and the one that reached the firmware menu). It reported "page size 256 is
not 4096", which is `tags_addr`; the correct read of that file is kernel
1,725,666 bytes at 0x8000, no ramdisk, tags 0x100, page 4096, header version
0. After the fix the same file fails on exactly one field -- it is a format-1
v0 image, and this board's stock `boot_a` is v1 -- and a copy with the header
version set to 1 passes completely. Nine mutations of a real image are all
caught under `work/tmp/image_file_negatives.py`: page size, header version,
kernel address, tags address, a ramdisk size, a ramdisk address, a kernel
longer than the file, no kernel, and no magic.

Two things came out of that. `selftest()` now builds a header with the board's
own numbers and reads it back on every run, so the arithmetic that was wrong
is exercised even when no image is passed; and the `image` job reads the image
it just built back through `run-checks.py --stage image` (the path goes in
`UNIXNU_BOOT_IMAGE`), before uploading it, so the reader is pointed at a real
file in every run. That stage exists because the workflow never names a
checker directly: `--verify-workflow` refuses a workflow that spells one out,
so the read-back had to be a table entry like every other check.

`unixnu bootimg` also gained a fallback for the device tree: the payload step
is what compiles `device-tree/hardware.dtb` under the build's work directory,
and `[bootimg]` names no `dtb`, so `unixnu release` would have stopped at
"device tree (--dtb) not found: None" one command after the payload that
produced the file. The fallback uses that compiled tree when `--dtb` and
`[bootimg] dtb` are both absent.

## The topology policy that was a comment

`[payload.adt] cpu_topology = "smp"` reads like the switch that keeps XNU's
topology parser on one cluster. It was not a switch. The schema-2 generator,
`scripts/unixnu/devicetree.py generate()`, built the ADT's cpu nodes from the
hardware DTS and copied `unixnu,cluster-type` whenever a node carried it, and
never looked at `options['cpu_topology']` at all.

That is harmless only for as long as the DTS stays silent, which is the current
state: `dts/sdm845.dtsi` declares eight `cpu@N` nodes with `reg` and
`enable-method` and no `unixnu,cluster-type`, so the generated ADT (and the
fixture the contract check reads) carries no cluster-type, and XNU's parser
defaults to `CLUSTER_TYPE_SMP`. The trap is the next edit: adding the hardware
E/P split to the DTS -- a natural thing to do while describing the SoC -- would
have switched the kernel to two clusters while this line still said `smp`, and
the board would have died in `ml_parse_cpu_topology` with nothing pointing at
the table that lied.

`generate()` now reads the key, refuses anything but `hardware` or `smp`, and
in the `smp` branch skips the cluster-type append even when the DTS declares
one. `scripts/check-adt-topology.py` holds the three sides together: the
generator reads the key and branches before the append, `board.toml` asks for
`smp`, and the ADT fixture carries no `cluster-type`. Six mutations under
`work/tmp/adt_topology_negatives.py` are each caught.

While auditing the table, four schema-1 keys turned out to be read by nothing in
schema 2: `tool` (the external make-enchilada-adt.py), `cpu_regs` and
`psci_method` (its flags; the affinities now come from the DTS `reg` values and
the method from `/psci`), and `ipad_identity` (the DTS product node's job).
They are gone from the table, with a comment saying where each one went.

## The probe knob that armed nothing

`[payload]` in `board.toml` documents four entry-probe settings, and the code
that reads them is not in this repository: it is the framework's
`scripts/unixnu/payload.py`. That split is how a knob can exist, be documented,
be set -- and reach nothing.

The probe used to be armed by `panic_screen` or `entry_probe_reset_delay`, and
stage 4 (`--reset-after SYMBOL`) was appended only when *both*
`entry_probe_reset_delay` and `entry_probe_reset_after` were set. But the
documented way to run stage 4 is to set the symbol and leave the delay at zero.
That path took the `--no-reset` branch: no `--reset-after`, no stage 4, no
probe at all -- the kernel went into the payload unpatched and the phone booted
to the same crash. The run then reads as a result about the kernel when it is a
result about the tool chain, which is the most expensive kind of wrong answer
this port can produce.

`payload.py` now selects by key rather than by pair: `entry_probe_reset_after`
alone arms the probe and selects stage 4; `entry_probe_reset_delay` is the
fallback branch; `--no-reset` is the branch where neither is set. So the two
modes can never be sent together.

`scripts/check-probe-knobs.py` reads the framework source and holds it to that
contract, and reads this board's `[payload]` table to refuse a key the
framework does not read, a delay outside the parser's 0..3600 range, and the
two modes set at once:

    ok: 6 entry-probe knob(s) reach the framework's payload.py -- the probe is
    armed by panic_screen, entry_probe_reset_delay or entry_probe_reset_after,
    stage 4 is selected by the symbol alone, the delay is the fallback, and
    board.toml sets neither at the same time

Seven mutations under `work/tmp/probe_knobs_negatives.py` are each caught: the
old double gate restored, the arming condition dropping the symbol, stage 4
selected by another key, the board setting both modes, the board setting a key
nobody reads, and a delay outside the range.

## The pool covers the window DarwinBoot hands the kernel

`native-4k-bootstrap-capacity.patch` reserves a pool of `BOOTSTRAP_TABLE_SIZE`
bytes for the small tables `start.s` builds with the MMU still off, and teaches
the assembler to stop at the end of it:

    add $6, x25, #(BOOTSTRAP_TABLE_BYTES >> 12), lsl #12
    cmp $4, $6
    b.hs Lbootstrap_tables_exhausted

Stopping there is the safe choice, but it is also silent: the MMU is off,
nothing can print, and the CPU spins in `Lbootstrap_tables_exhausted` until the
watchdog resets the phone. From the outside that is a kernel that never
started, which is exactly the symptom this port spent a month on. So the pool
is a hardware fact and not a constant.

What it must cover is the *window* DarwinBoot hands the kernel, not the DRAM.
At 4 KiB with 2 MiB blocks one table covers 1 GiB, and that window is
`[payload.adt] owned_memory_size`: it is written into
/chosen as `darwinboot-memory-size`, DarwinBoot reads that property into
`WindowSize` and stores `Args->MemorySize = WindowSize`, `start.s` loads the same
word as `BA_MEM_SIZE` and sizes both mappings with it, and `arm_vm_init()` takes
`mem_size` from `args->memSize`. `payload.dram_size` describes the /memory node
instead and is only an upper bound, because a window larger than the DRAM cannot
be allocated. The mapping needs

    two roots  +  tables(0x80000000, window)  +  tables(0xfffffff007004000, window)

The physical base is gigabyte-aligned; the kernel's virtual base is not -- it
sits `0x07004000` into a gigabyte, so its mapping needs one more table than the
physical one. For this board the window is `0x80000000`, two gigabytes, so the
mapping needs 2 + 2 + 3 = 7 of the 16 pages the patch reserves, nine to spare.
The 5.96 GiB the memory node declares would need 2 + 6 + 7 = 15, and the assembly
model alone covers any window up to `0x1b8e00000`, 6.89 GiB; an 8 GiB window -- the
largest `owned_memory_size` may be -- needs 19 and would spin in
`Lbootstrap_tables_exhausted`.

That is not the binding model. `arm_vm_init.c:1924-1934` re-derives the page count
inside `#if DEVELOPMENT || DEBUG` from the worst possible physmap slide and panics
when the result exceeds the pool:

    bytes_mapped = dynamic_memory_begin - gVirtBase
                 = (topOfKernelData - physBase) + physmap_slide + mem_size
                   + PTOV_TABLE_SIZE * ARM_TT_TWIG_SIZE;
    l1_entries   = 1 + ceil(bytes_mapped / ARM_TT_L1_SIZE);
    pages_used   = 2 * (l1_entries + 1);          /* <= BOOTSTRAP_TABLE_SIZE */

`physmap_slide` is `early_random() & ARM64_PHYSMAP_SLIDE_MASK`, up to a full gigabyte
(`arm_vm_init.c:1817`), and `PTOV_TABLE_SIZE * ARM_TT_TWIG_SIZE` is 8 * 2 MiB
(`:369`, `proc_reg.h:1392`). This port builds with `KERNEL_CONFIGS=DEVELOPMENT`, so
the check compiles and the panic is reachable. For this board's 2 GiB window it
demands 12 of the 16 pages -- five less slack than the assembly model -- and it
lowers the pool's capacity to `0x13b000000`, 4.92 GiB. A window of 5.96 GiB, the
whole memory node, passes the assembly model with one page to spare and fails this
one with four pages missing: that is the case the second model exists to catch.

`scripts/check-bootstrap-pool.py` holds that arithmetic to `board.toml`, to the
patch's own define and to the kernel's link address, and prints the slack:

    ok: the kernel is handed 0x80000000 (the board's owned_memory_size), the mapping needs 7 of the patch's 16 pages (2 roots, 2 physical tables, 3 virtual tables from 0xfffffff007004000) with 9 to spare, the DEVELOPMENT sanity check in arm_vm_init.c:1930 demands 12 even with a full 1 GiB physmap slide, and the pool covers any window up to 0x13b000000 while the memory node declares 0x17d4a0000

For two rounds this check measured `payload.dram_size` instead. That is the
/memory node, and the kernel never receives it: the check proved a 15-page fit
for a mapping of 7 pages, and it would have accepted an 8 GiB window that does
not fit. The old 133 MiB overclaim in `payload.dram_size` (`0x1fc8a0000`) is
still worth remembering, but its cost was the /memory node, not this pool. The
check now also refuses a window larger than the memory node declares and reports
the pool's capacity, and a board that names no window falls back to DarwinBoot's
256 MiB default rather than to an invented one. Eight mutations under
`work/tmp/bootstrap_pool_negatives.py` are each caught: an 8 GiB window, a
window past the memory node, a pool cut to six pages, the cursor branch
removed, the end-of-pool arithmetic no longer derived from
`BOOTSTRAP_TABLE_BYTES`, and that window-less board.

The magenta bar in the next section is the empirical half of the same fact: it
only appears if the tables were built -- i.e. if the pool was not exhausted.

## The kernel does reach the MMU, and the screen says so

Every hardware result in this file before this section came from the firmware
side: the menu appears, the countdown ends, the phone lands in `QUALCOMM
CrashDump Mode`. Nothing in that sequence said how far the *kernel* got, and
the difference matters -- a kernel that faults on its first instruction and one
that faults after building its page tables need opposite fixes.

`scripts/patch-xnu-entry-probe.py` answers it without a serial cable. It
redirects three instructions of the kernel to caves in the padding after the
entry point, and each cave paints a 24x24 pixel square in the bottom-right
corner of the frame buffer before continuing:

| stage | site | painted when |
| --- | --- | --- |
| 1 | `__start` (`0xfffffff00742d488`, a single `b _start_first_cpu`) | the kernel's first instruction ran |
| 2 | immediately before `msr SCTLR_EL1, x0` (`0xfffffff00742f350`) | the bootstrap page tables were built |
| 3 | immediately after the same `msr`, with an optional delay | the MMU is on and execution continued |

The paint routine reads the frame buffer out of the boot args the firmware
handed over (`x0` at entry, `x20` after `_start_first_cpu` moves it): display
pointer at `+0x28`, row bytes at `+0x38`, width at `+0x40`, height at `+0x48`.
Slots are 36 px apart so the three squares do not overlap -- blue at
`width-84`, magenta at `width-48`, both at `height-48`.

Measured on the handset on 2026-12-01, with the format-1 `boot-noramdisk.img`
in `boot_a` (the format-2 `boot.img` does not start on this bootloader at all;
see the section above) and `payload-stage3.img` in `system_a`:

- The UniXNU menu appears with its countdown.
- **Both squares appear**, blue then magenta, on the menu screen.
- Six seconds later the phone resets, and the whole cycle repeats every
  ~10 s: 3 s menu timeout + 6 s stage-3 wait + boot.

The two squares are the measurement. Stage 1 proves the entry branch is taken;
stage 2 proves `_start_first_cpu` ran to the MMU write, which means it also ran
the bootstrap page-table construction that precedes it; stage 3 proves the
`msr SCTLR_EL1, x0` completed and execution continued past it. A fault before
the MMU would have stopped after the blue square, and a fault *at* the MMU
write would have stopped after magenta with no reset -- stage 3's reset is
what distinguishes "the MMU turned on" from "the MMU write faulted".

So the failure this port is chasing is **after** the MMU is enabled, in the
code that runs with translation on. That is a much smaller space: `common_start`
(`0xfffffff00742f290`) sets `CPACR_EL1`, clears `TPIDR_EL1`, and branches to
`_arm_init` (`0xfffffff007a27234`), whose first work is `arm_set_kernel_tbi()`
and then `PE_init_platform(FALSE, args)`.

The probe is a diagnostic, not a fix, and it is deliberately not wired into the
build: it patches a copy of the kernel, it refuses a kernel whose three pinned
instruction words are not the ones it knows, and it refuses to run if the caves
it wants are not empty. `--reset-delay` and `--panic-screen` cannot be combined:
the panic screen needs `0xa1f` bytes starting right after the last probe cave,
and stage 3 pushes that start past the end of the padding
(`panic screen is 0xa1f bytes at 0xfffffff00742d620, the padding ends at
0xfffffff00742dff0`). That is the constraint, not a bug: use stage 3 to
bisect, and the panic screen alone once the fault is pinned to a function.

### Where it stops, one call at a time

Stage 3 says the MMU is on; it cannot say what ran after it. Stage 4 is the
same cave driven by a call site instead: `--reset-after SYMBOL --in FUNCTION`
finds the `bl` to `SYMBOL` inside `FUNCTION` and redirects it to the cave,
which waits and then resets. A reset therefore means "this call executed and
returned"; the phone coming back to the menu without one means the fault is at
or before it.

`_arm_init` (`0xfffffff007a27234`) is the first C code the kernel runs, and its
calls are a ladder:

| # | call | address |
| --- | --- | --- |
| 1 | `_arm_set_kernel_tbi` | `0xfffffff007a27270` |
| 2 | `_PE_set_kc_header` | `0xfffffff007a27768` |
| 3 | `_kernel_collection_adjust_mh_addrs` | `0xfffffff007a277a0` |
| 4 | `_memmove` | `0xfffffff007a277c4` |
| 5 | `_cpu_data_init` | `0xfffffff007a277dc` |
| 6 | `_PE_init_platform` | `0xfffffff007a277e8` |
| 7 | `_configure_timer_apple_regs` | `0xfffffff007a277ec` |
| 8 | `_wfe_timeout_configure` / `_wfe_timeout_init` | `0xfffffff007a277f0` / `0xfffffff007a277f4` |
| 9 | `_configure_misc_apple_boot_args` / `_configure_misc_apple_regs` | `0xfffffff007a277f8` / `0xfffffff007a27800` |
| 10 | `_SecureDTLookupEntry` / `_SecureDTGetProperty` | `0xfffffff007a27818` / `0xfffffff007a27838` |
| 11 | `_ml_parse_cpu_topology` | `0xfffffff007a27880` |

Measured on the handset on 2026-12-01, `--reset-after _PE_init_platform --in
_arm_init`: the blue and magenta squares appear and the phone resets six
seconds later, once per ~10 s cycle. So `_arm_init` runs, the KASLR rebase and
the kernel-collection fixups complete, `cpu_data_init` runs, and
**`PE_init_platform(FALSE, args)` returns** -- with translation on throughout.

That moves the search past everything the earlier sections could see. The next
rung on the ladder is `_arm_vm_init`, which is where the kernel builds its own
pmap over the memory the device tree declares; a fault there would be the first
one after platform init.

One thing made that result unambiguous. A kernel that hard-faults before the
probe site does not loop quietly: the same payload without any probe reached
`QUALCOMM CrashDump Mode` after the countdown, and that screen is the
bootloader reacting to a fault. The stage-4 run never showed it -- the phone
reset and came back to the menu, over and over -- so the reset was the cave's
`PSCI SYSTEM_RESET`, not a fault handler. Without that contrast a reboot loop
would be indistinguishable from the failure it is supposed to bisect.

## The tree the kernel is handed is not a device tree

`_arm_init` reads two numbers out of the ADT before it touches anything else:
`dram-base` and `dram-size` from `/chosen`, and it panics -- `Unable to find
'chosen' DT node`, then `dram-base` or `dram-size` -- if either is missing. The
payload volume carries that tree as `EFI/UNIXNU/Payloads/kernel.adt`, and until
this round nothing in either repository read it. It is not an FDT: the magic is
`0x06000000`, every property is a 32-byte name and a length in front of its
data, and every child node carries its own name as its first property. `dtc`
refuses it and so does every FDT reader here, which is exactly why it went
unread -- `work/tmp/fdtdump.py` fails on it with `assert magic == 0xD00DFEED`.

The format is written down in `make-enchilada-adt.py:39-45`:
`struct.pack('<II', len(properties), len(children))`, then per property
`struct.pack('<32sI', key, len(data)) + data + bytes(-len(data) % 4)`, children
concatenated in place. Parsing the shipped 13,344-byte file that way gives the
root six properties (`name`, `compatible = J120AP`, `#address-cells = 2`,
`#size-cells = 2`, `model = iPad7,1`, `target-type = J120`) and seven children
-- `arm-io`, `chosen`, `cpus`, `defaults`, `options`, `product`, `psci` --
which is the set XNU walks.

The number worth pinning is `chosen.dram-size = 0x17d4a0000`. That is the same
fold the device tree and `board.toml` declare (`0x80000000 + 0x17d4a0000`), and
it is the one field the earlier 133 MiB overclaim would have moved: the ADT is
generated from the format-1 facts, so a `dram_size` fixed in `board.toml` but
not in the generator would have handed the kernel a window larger than the
phone decodes. `check-adt-contract.py` compares the two files directly and
refuses a tree whose fold disagrees.

The other three nodes are checked too, because the same walk reads them: `arm-io` must keep `device_type = arm-io` and the two-cell bus geometry with a `ranges` map, `product` must name the pad and carry a non-empty `product-id`, `defaults` must keep `kern.maxvnodes`, and `options` must stay an empty node -- a value there would override the build from the tree. Thirteen mutations under `work/tmp/adt_contract_negatives.py` are each caught:
`dram-size` back to `0x1fc8a0000`, `dram-base` moved to `0x88000000`, a cpu
timebase of 24 MHz, a cpu `reg` of `0x900`, `cpu0` waiting instead of running,
`psci` claiming `arm,psci-0.2`, a model that is not an iPad, a `compatible`
that is not `J120AP`, a `darwinboot-memory-size` below the 256 MiB floor
the generator accepts, `arm-io` renamed to `arm-xi`, its `#address-cells` cut to one, `kern.maxvnodes` renamed out of `defaults` and a blanked `product-id`. The clean run is repeated before and after, so a
mutation that breaks the fixture cannot be mistaken for a passing control.

## The reference copy is not the board's cold start

`package/A650Gmu.c` and `package/A650Gmu.h` are pipa's Adreno 650 cold start -- the file the
SDM845 port was derived from, line by line. They name the SM8250 GMU block `0x3d6a000`, the
RSCC block `0x3de0000` and the PDC block `0xb290000`; this handset's GMU is at `0x506a000` and
its cold start is `package/Sdm845Gmu.c`. Nothing includes the reference header and the archive
recipe never listed its source, so it has been dead weight since the fork -- which is exactly
why it is dangerous: the next editor looking for "the GMU cold start" in `package/` finds two
files, and only one of them runs.

`scripts/check-board-archive.py` now holds that apart. Its first rules were about the recipe's
own list (a package source the recipe forgets is never compiled, a listed source that does not
exist, an object not named after its source, and the archive the board actually force-loads).
The rules added here are the other half: the reference copy must not be in the list, both
reference files must carry `REFERENCE ONLY` in their first ten lines, and no other file in
`package/` may include `A650Gmu.h`. The recipe's own prose is checked too -- it said "The
twenty board sources" while `package/` held twenty-five, which is the kind of sentence that
makes a reviewer stop counting.

Ten mutations under `work/tmp/board_archive_negatives.py` are each caught, and the untouched
tree prints:

    ok: the board archive compiles all 24 Sdm845 sources in package/ (none omitted, none
    phantom, every object named after its source) into build/enchilada-gmu/libEnchiladaGmu.a,
    which board.toml force-loads, and the Adreno 650 reference (A650Gmu.c, A650Gmu.h) is
    marked 'REFERENCE ONLY' and compiled nowhere

## The archive plan is a plan, not a paragraph

`ARCHIVES.md` maps each of the twenty-five format 1 `[kernel] archives` entries to a format 2
disposition and a status, and the status column is the only place that says which rows are
already in `board.toml`. It had drifted twice at once: seven rows said "in board.toml" while
the array held eight entries (row 25 carries two -- the `Adreno650` component and the board GMU
archive `build-enchilada-gmu.py`, named only in passing inside its plan cell), and the sentence
under the table called the eight entries "2 arch, 3 components, 3 scripts" when the list is
four components and four scripts. Both numbers add to eight, which is exactly why the wrong
one survived review.

`scripts/check-archives-plan.py` now checks the plan against the file it plans: the rows are
1..25 in order, every `component:` entry in `[kernel] archives` has an "in board.toml" row
that names it, every script entry is named by a row or is one of the three "keep (arch
archive)" rows whose order is the format 1 list's, and the three prose counts (entries,
remaining, still "port") are recomputed from the table and the array. Eight mutations under
`work/tmp/archives_plan_negatives.py` are each caught, and the untouched tree prints:

    ok: ARCHIVES.md maps the 25 format 1 entries one to a row, all 8 [kernel] archives entries
    have an "in board.toml" row that names them (4 components, 4 scripts), 17 rows are still
    tracked here and the port count agrees

The point is not the arithmetic. It is that the seventeen rows still to port are the objective's
"archive plan", and a plan whose own status column cannot be trusted is how a migration stalls
without anyone noticing: the work looks done in the paragraph that describes it.

## The command line is an interface with no compiler

A boot argument is a name two files must agree on and nothing checks: a
difference of one letter does not fail the build, it makes the read return
zero and the code take its default. That is how the GPU path was skipped in
silence -- `NativeAdrenoService.cpp` gates on `gpu-bringup`, `board.toml`'s
`[payload] kernel_args` did not pass it, and the driver returned after
powering the clock tree at `gpu-bringup`'s absence (round 94). Naming the two
required arguments fixed that instance, not the class.

`scripts/check-boot-args.py` reads both ends: every `PE_parse_boot_argn("...")`
literal in the production sources under `drivers/Adreno650` and `package/`
(host tests excluded), and every name in `[payload] kernel_args`. The rule is
not equality, because a switch may legitimately have a compiled-in default and
no business on the command line. It is: every name the sources read is either
declared or listed in `OPTIONAL` with the reason it is not; no optional name is
passed; every declared name is read by a driver or belongs to the framework's
own command line; no name appears twice; and `REQUIRED` -- `gpu-bringup` and
`gpu-asid` -- is present. Measured on this tree: sixteen names read, two
required and passed, fourteen optional and deliberately not passed, twenty-six
arguments on the command line.

The framework half of that list is not decoration: `-noprogress` is a flag
without a value and `nointr_consio` is read by the kernel's own PE, so a check
that only understood `name=value` would call both of them unread. The
`alioth-*` names are the other side of the same coin -- the Adreno driver is a
fork of the alioth tree and kept its tuning switches; passing them would be a
decision, not a default, so `OPTIONAL` records each one and the check refuses
to let one appear on the command line by accident.

## The line is copied into a buffer, and one of its numbers is measured

`check-boot-args.py` asks whether each *name* on the command line reaches the
code that reads it. It does not ask whether the line itself survives the copy
that carries it: DarwinBoot copies `[payload] kernel_args` into a 1024-byte
buffer, so an argument list that grows past it is truncated at the end -- and
the end is where this board's measured values live (`rpmhrsc`, `rpmhtcs`,
`sweetfb_offy` are the last three of the twenty-six). Nothing in the build
would say a word.

The two mailbox numbers had a second problem of their own. They are measured
facts -- the RSC is at `0x179e0000` on this phone rather than upstream's
`0x179c0000`, and the TCS block is `0x179e0d00` inside the second window of the
same node -- and the format-1 payload carried them as bare arguments that
nothing compared with the device tree beside them. `scripts/check-kernel-args.py`
reads the `reg` property out of `rsc: rsc@179e0000` in `sdm845.dtsi`, takes the
base of each of its two windows, and requires `rpmhrsc` and `rpmhtcs` to spell
them. It also requires `rd` (the profile roots from UFS), refuses a name that
appears twice, refuses a dash-prefixed flag that grew a value, and holds the
whole line to the 1000-byte budget with a 128-byte ceiling per entry.

Measured on this tree: 26 arguments, 344 bytes. Seven negative controls in
`work/tmp/kernel_args_negatives.py` are each caught: the RSC vote back at
upstream's `0x179c0000`, the TCS block moved off `0xd00`, `rd` removed, a
duplicated `gpu-asid`, `-noprogress=1`, a capitalised name, and a filler
argument past the budget.

## The board's patches are not on the early path

The entry probe has narrowed the stall to somewhere after `PE_init_platform`
returns inside `_arm_init` and before `_arm_vm_init` reports anything. Before
bisecting builds it is worth establishing which half of the patch set can even
be guilty: the assembled kernel is the arch profile's fifty-seven patches, zero
SoC patches, three OS patches and this repository's eight, and
`scripts/check-early-boot-patches.py` reads every `+++` line to see which of
them land on `osfmk/arm/`, `pexpert/` or `osfmk/kern/startup.c`.

None of the board's eight does. They touch `osfmk/kern/processor.c`,
`sched_clutch.c`, `sched_prim.c`, `iokit/KernelConfigTables.cpp`,
`bsd/kern/kern_exec.c`, `bsd/vm/vm_unix.c`, `osfmk/vm/vm_shared_region.c`,
`bsd/kern/sys_generic.c`, `bsd/vfs/vfs_lookup.c`, `security/mac_file.c` and
`security/mac_vfs.c` -- scheduler, exec, VFS and MAC, all of which run long
after the first CPU turns its MMU on. The format-2 board delta cannot explain
the hang.

Ten of the arch profile's fifty-seven do, and three land on the exact functions
the probe has been walking: `native-4k-user-abi.patch` edits
`osfmk/arm/arm_init.c` (and the commpage), `native-dt-panic-region.patch` edits
`pexpert/arm/pe_init.c` -- the platform-init file that
`PE_init_platform` is compiled from -- and `native-panic-reset.patch` edits the
same file plus `pexpert/pexpert/pexpert.h` (see "A panic can restart the phone"
below). The others are pmap (`native-4k-bootstrap-capacity`,
`non-apple-iommu-bootstrap`, `non-apple-pmap-field`, `zzx-pmap-sync-64bit-pa`),
`native-trust-cache-runtime` on `startup.c`, `native-arm-pan` on the BCM2837
header and `cxx-flag-dependencies` on `pexpert/conf/Makefile.template`. The
checker pins all ten by name and the files they touch, so a new patch entering
the early path is a recorded decision; the next bisect starts from
`native-4k-user-abi.patch` and `native-dt-panic-region.patch`, not from the
board series.

## One archive the link never asked for

The archive list decides what is *built*; the defconfig decides what is *linked*.
`archive_plan()` in `scripts/unixnu/kernel.py` runs every `[kernel] archives`
entry, and `scripts/build-xnu-4k-baseline.sh` force-loads only the archives the
switches in `configs/enchilada_defconfig` select. Between those two files an
entry can be compiled and then discarded, and nothing said so.

`build-mockfs-fixture.py` was. It builds
`build/mockfs-fixture/libmockfs_fixture.a`, which `CONFIG_XNU_SOURCE_MOCKFS=n`
never links. It came across with the format 1 list, it was compiled on every
kernel run, and its row in `ARCHIVES.md` still said `in board.toml`. It is gone
from `[kernel] archives` now, and row 7 says `not built` with the switch
spelled out.

`component:RamBlock` looks like the same case and is not. Its
`build/ram-block/libRamBlock.a` is also never linked
(`CONFIG_XNU_NATIVE_RAM_BLOCK=n`), but `archive_plan()` raises
`[kernel] archives needs component entries for: RamBlock` for every buildable
kernel component that no `component:` entry names, so removing it stops the
build before a single file is compiled. The first attempt did exactly that, and
the kernel job failed at `unixnu build kernel` with that message. It stays, is
built, and is declared `build-only` in `ARCHIVES.md` row 10 and in the checker
below: an exception the guard knows about, not an omission it cannot see.

`scripts/check-archives-linked.py` already walked one direction: every link
input the defconfig names has to have a producer. It now walks the other too.
`ENTRY_SWITCH` says which switch has to be on for an entry's output to reach the
link, and `BUILD_ONLY` names the entries the framework makes the build run
anyway, each with the reason. An entry that is neither linked nor declared is a
failure that names the archive it would have discarded.

The measured line is `ok: 1 force-loaded archives and 4 switch-selected link
inputs, every one produced by a recipe that runs, and all 7 of the 7 [kernel]
archives entries that PRODUCERS can trace are consumed by a switch that is on, a
force-load, or a declared build-only entry`, followed by
`build-only component:RamBlock: archive_plan() requires a component: entry for
every buildable kernel component; CONFIG_XNU_NATIVE_RAM_BLOCK is n, so nothing
links it`. Three mutations under `work/tmp/archives_linked_negatives.py` are
caught: an undeclared component archive put back, a dead script archive put
back, and a demanded archive losing its entry — the last keeps the forward rule
honest while the reverse rule is added.

## The reset after `arm_vm_init` never fired

The stage 4 probe answered its question: with the reset placed after
`PE_init_platform` returns, in `_arm_init`, the handset ran a ten-second loop --
3 s menu countdown, 6 s cave, PSCI reset -- which means the kernel entered
`_arm_init`, ran the KASLR rebase and the platform init, and came back out.

Stage 5 moved the same cave one call later, to the return from `_arm_vm_init`,
and on 2026-12-01 the handset did not loop. After `fastboot flash boot_b` with
the format 1 boot image and `fastboot flash system_a` with the stage 5 payload,
`fastboot --set-active=b` and a reboot, the device enumerated as
`Qualcomm HS-USB Diagnostics 900E (COM3)` and stayed there for thirteen minutes:
no fastboot, no adb, no reset. That is CrashDump Mode, the same screen the
unpatched payload produces.

The two observations together put the failure between the two cave sites. The
kernel survives `PE_init_platform`; it does not survive to the end of
`arm_vm_init`, whose return the cave would have turned into a reset. Everything
between the two -- `configure_timer_apple_regs`, `wfe_timeout_configure`,
`wfe_timeout_init`, `configure_misc_apple_boot_args`, `configure_misc_apple_regs`,
the `SecureDTLookupEntry`/`SecureDTGetProperty` pair for `chosen`/`dram-base`/
`dram-size`, and `arm_vm_init` itself -- is now the suspect list, and
`arm_init.c`'s own `panic()` sites (`Unable to find 'chosen' DT node` at two
places, and the `dram-base`/`dram-size` pair) are the first ones to rule out
because they are plain text in a panic message the device never showed.

What the run did not establish: whether the failure is a panic inside
`arm_vm_init` or a hang, and whether the panic message reached the console. The
`serial=3` console needs a USB serial cable that is not attached, the pstore and
ramoops this TWRP carries are both empty, and the bootloader's `minidump` is a
60-entry Qualcomm segment table with no XNU strings in it. So the next probe has
to make the device report on its own.

Two changes are owed before the next attempt:

  * the cave has to survive a crash, not only a return. A panic parks the SoC in
    CrashDump Mode instead of resetting it, which is why this run ended with the
    phone waiting for a human and the slot retry counter untouched. A variant
    that patches the panic funnel to issue the same PSCI reset would turn a
    panic into an ordinary failed boot, and the bootloader's slot retry counter
    would eventually fall back to `boot_a`;
  * the slot has to be switched back before anything is left alone. This run
    ended with `current-slot: b` and a kernel that crashes, so a power cycle
    re-enters CrashDump until someone holds power for ten seconds and then
    presses volume-down and power. `boot_a` still holds TWRP and was never
    written, which is the only reason the handset is recoverable at all.

## A panic had nowhere to write

`CONFIG_XNU_DT_PANIC_REGION` is what replaces the Apple `PLATFORM_PANIC_LOG_PADDR`
this board has no address for: `pe_init.c`'s `check_for_panic_log()`
(`pexpert/arm/pe_init.c:103`) takes the buffer out of the device tree instead. It is
called from `PE_init_platform` itself (`:526`), so from the moment platform init
returns, every panic has somewhere to go -- but only if two things exist: a root node
`pram`, whose `reg` is the range, and `/chosen`'s `embedded-panic-log-size`, whose
value is the length. Either one alone is useless: a range with no length is never
mapped, and a length with no range is a size over nothing.

The format-2 generator emitted neither. `scripts/unixnu/devicetree.py` had no reader
for the key and no `pram` child, so the first `SecureDTLookupEntry` returned,
`gPanicBase` stayed NULL, and a panic between `PE_init_platform` and `bsd_init` wrote
nowhere. That is the shape the handset presents: a custom payload reaches the firmware
menu, counts down, hands over to the kernel, and parks in `QUALCOMM CrashDump Mode`
with nothing to read -- no console (`serial=3` wants a UART this board does not wire),
no pstore, and the sweetlog ring living in the root volume's last blocks, which cannot
be written before the store is mounted. Measured on 2026-12-01: 16 MiB of logdump all
zero, 60 Qualcomm minidump segments, and not one XNU string in any of them. A crash
report that cannot report is worse than none, because it looks like a hang.

The board now states the range explicitly: `[payload.adt] panic_log =
"0xac300000:0x100000"`, the `ramoops` carve-out the live FDT already declares and
nothing else on this board uses. The generator refuses anything that is not a whole
number of 4 KiB pages between 4 KiB and 1 MiB, refuses a range past the DRAM fold, and
emits both halves -- `embedded-panic-log-size` as a 32-bit length in `/chosen`, and
`pram` with a two-cell 64-bit `reg`, which is exactly the `2 * sizeof(uintptr_t)` that
`check_for_panic_log()` insists on.

`scripts/check-panic-log.py` holds the three files to each other: the board's range, the
DTS node with its `no-map`, and the generator's two writes, plus
`CONFIG_XNU_DT_PANIC_REGION=y` in the defconfig. Its measured line:

    ok: the panic log is 0x100000 bytes at 0xac300000 (1024 KiB), the ramoops
    carve-out the live FDT declares, wired through embedded-panic-log-size and a
    two-cell pram node into a kernel built with CONFIG_XNU_DT_PANIC_REGION

Nine mutations each exit 1 (`work/tmp/panic_log_negatives.py`): an unaligned base, a
size below a page, a size larger than the carve-out, a range past the DRAM fold, a range
that is not the ramoops node, a ramoops node that stops being `no-map`, the generator
dropping the `/chosen` length, the generator dropping the `pram` node, and the kernel
turning `CONFIG_XNU_DT_PANIC_REGION` off.

The honest limit: this only covers panics from `PE_init_platform` onward. A fault
before that call -- or an exception that never reaches `panic()` -- still leaves nothing
behind, which is why the probe's reset cave remains the other half of the story.

## A panic can restart the phone

Giving the panic log a home only matters if something reads it afterwards, and on this
board nothing did. XNU's panic funnel ends in `panic_spin_forever()`
(`osfmk/kern/debug.c:1239-1250`, a `for (;;) __builtin_arm_wfe()`), and everything that
could reset the SoC instead goes through `PEHaltRestart()`. That function is a chain of
nullable callbacks:

    osfmk/kern/debug.c:1252      kdp_machine_reboot_type() -> PEHaltRestart(type)
    iokit/Kernel/IOPlatformExpert.cpp:1104  PEHaltRestart() -> PEHaltRestartInternal()
    iokit/Kernel/IOPlatformExpert.cpp:1094  skip_to_haltRestart: -> gIOPlatform->haltRestart()
    iokit/Kernel/IOPlatformExpert.cpp:363   if (PE_halt_restart) ... else return -1

`PE_halt_restart` is declared `NULL` at `:336` and **no translation unit in this tree ever
assigns it** -- `git grep 'PE_halt_restart *='` finds nothing. So `haltRestart()` answers
-1, `halt_all_cpus()` (`osfmk/arm64/machine_routines.c:799-813`) prints "MACH Reboot",
reads -1 as "the machine kept running", and parks in its own `while(1)`. The SoC then
sits in whatever state the fault left it until the watchdog bites, which is the
`QUALCOMM CrashDump Mode` screen the handset has been showing. The `panic-reset` arm of
the tree cannot help: `DEBUGGER_OPTION_PANICLOGANDREBOOT` (`debug.h:556`) is set only by
the *userspace* panic path (`bsd/kern/kern_shutdown.c:163-165`, from `RB_PANIC_FORCERESET`),
and a kernel fault never reaches it.

`patches/xnu/native-panic-reset.patch` closes the chain. It adds two functions next to
`PE_create_console()` in `pexpert/arm/pe_init.c`:

  * `PE_panic_reset()`, which issues PSCI `SYSTEM_RESET` (`0x84000009`) over `smc #0` and
    parks on `wfe` if the firmware ever returns -- the conduit `sdm845.dtsi:41-46`
    declares for `psci` (`method = "smc"`);
  * `PE_panic_reset_armed()`, which reads the `panic-reset` boot argument and defaults to
    armed when it is absent.

and calls them from `skip_to_haltRestart:` in `IOPlatformExpert.cpp`, for the three halt
types that ask for a restart (`kPEPanicRestartCPU`, `kPEPanicRestartCPUNoCallouts`,
`kPERestartCPU`) and no others: `kPEPanicSync` asks for a flush and `kPEHangCPU` asks to
hang, and both reach that label. The placement is the point. The label sits after
`IOCPURunPlatformPanicActions()` for `kPEPanicEnd` and after the `kPEPanicSync` arm, so
the panic text has already been copied into the `pram` buffer above by the time the reset
goes out; a reset placed at the top of the funnel would erase the very log the previous
section bought.

Two build details are load-bearing, and each is silent on its own. The macro has to reach
both objects -- `pe_init.o` defines the functions and `IOPlatformExpert.cpo` calls them --
and `EXTRA_MAKE_ARGS` is a *replacement*: a second `pe_init.o_CFLAGS_ADD` line would drop
`-DXNU_DT_PANIC_REGION`. So `scripts/build-xnu-4k-baseline.sh` carries both macros on one
line and a separate `IOPlatformExpert.cpo_CFLAGS_ADD`, with a stamp file per object so
toggling the knob rebuilds them. `configs/enchilada_defconfig` turns
`CONFIG_XNU_PANIC_RESET=y` on, and `[payload] kernel_args` spells `panic-reset=1`.

`scripts/check-panic-reset.py` reads all four files (patch, series, build script,
defconfig) and the command line. It reconstructs the patch's *added* lines rather than
scanning the raw diff -- the first version matched the raw text and passed a patch whose
hunks were all context -- and it requires the reset to be attached to
`skip_to_haltRestart`, the condition to be exactly the three restart types, and the
series to keep `native-dt-panic-region.patch` ahead of it, since both edit `pe_init.c`.
Its measured line:

    ok: native-panic-reset.patch resets through PSCI SYSTEM_RESET on the three restart
    types at skip_to_haltRestart, is patch 21 of 57 in the arm64 series, behind
    native-dt-panic-region, and reaches both pe_init.o and IOPlatformExpert.cpo through
    XNU_PANIC_RESET=y, armed by panic-reset=1 with a debug= value that leaves DB_NMI
    clear so osfmk/kern/debug.c:1556 reaches the reboot

### The reset is only reachable with the right debug bit

A halt path that exists and is never called is the same as one that does not, and the
command line this board has carried since bring-up (`debug=0xc`) sat on exactly that
seam. `osfmk/kern/debug.c:348` binds the `debug` boot argument to `debug_boot_arg`
through `TUNABLE`, and `:415-428` sets `panicDebugging = TRUE` whenever `DB_NMI` (`0x4`,
`debug.h:522`) is present. Nine hundred lines later, `:1556` reads
`if (!panicDebugging) { kdp_machine_reboot_type(...); }` -- so with `0x4` set the panic
funnel skips the reboot call outright and lands in `panic_spin_forever()`, and
`native-panic-reset.patch` would have been compiled in, linked, and unreachable.

`0xc` is `0x8 | 0x4`: `DB_KPRT` is the bit that buys console output, and `DB_NMI` only
adds a debugger connection this board cannot offer. The command line now says `debug=0x8`,
and `scripts/check-panic-reset.py` grew a `debug_argument()` rule that refuses any
`debug=` value with `0x4` set and any second `debug=` entry, with the message naming
`osfmk/kern/debug.c:1556` so the next reader does not have to rediscover the chain. The
two new mutations ("the command line sets DB_NMI again", "the command line passes debug
twice") take the negative suite to fourteen cases, all caught.

The same bit is why the probe's earlier runs never produced a reboot: the sequence that
caves in at stage 5 did so inside `arm_vm_init`, before any panic funnel exists, so
neither this patch nor the `debug=` value could have fired. Both halves matter -- a fault
after `PE_create_console()` now resets the phone, and a fault before it still does not.

The patch itself is dry-run against the pinned XNU revision with `git apply --check`
after its predecessor, which is how the `a/`/`b/` prefixes and the LF endings were
settled. The honest limit: a reset on the panic path frees the handset and preserves the
log, but it does not make the log readable over USB -- reading `pram` back still needs a
second boot stage, and until then the log is only as useful as the next probe's ability
to re-read that memory.

## The status line said the tree was not reproducible

`unixnu status` ended with `not reproducible: 1 local source(s) are not pinned by
unixnu.lock` for as long as this repository has had a `local` path beside its sdm845
source -- and it was an alarm nobody could act on. The lock is defined to never
record local sources (`feeds.py`: "Local sources are never recorded"), and
`feeds.py:resolve_soc()` prefers the checkout the moment `local` is present, so the
sentence was true in the narrow sense and wrong in the useful one: the sdm845 entry
carries a published commit, and the checkout beside this repository is that commit's
working tree.

The framework now says so. `cmd_status()` asks a new `module_pin()` for a module's
commit -- `feeds.pinned_revision()` for a git module, the `[[source]]` commit for a
local one -- and the local branch reports `pinned <sha> (local checkout)` when the
tree is clean and at that commit. It keeps the module in the unpinned list, with the
reason named, in the two cases that are real: `(local checkout, uncommitted changes)`
and `(local checkout, at <sha>)` when the checkout has moved off the pin. A local
module with no pin at all still reports as before.

`scripts/check-status-pin.py` holds the halves together: `feeds.toml` must keep both
the git pin and the local path, the checkout beside this repository must be clean and
at that commit (`git rev-parse HEAD`), and `cli.py` must only append to the unpinned
list inside the `if why:` branch. Its measured line:

    ok: feeds.toml pins the sdm845 SoC at c2f383c2e45d and keeps a local checkout,
    ...\UniXNU-sdm845-common is clean at c2f383c2e45d, and cmd_status() only calls a
    local source unpinned when it names a reason

The wrapper was lying in the same way: `run()` judged `unixnu status` by its exit
code, and the command exits 0 while saying it. `FRAMEWORK_CHECKS` now carries a
forbidden phrase for that row (`"not reproducible"`), so the message fails the gate
even when the code is 0 -- the message is the finding. Twelve mutations cover the new
check (`work/tmp/status_pin_negatives.py`): the pin removed, the pin shortened, the
git URL made relative, the local path removed, the local path pointed at a different
checkout, an uncommitted file in the checkout, `module_pin()` deleted, its
`[[source]]` lookup removed, the status read of `read_sources()` removed, the
`(local checkout` label dropped, the guarded append made unconditional, and the
reason dropped from the message. All are caught.

The limit worth stating: a clean checkout at the pin is only as good as the commit
it names -- this check proves the two agree, not that either was tested on the phone.
It also cannot see a local module that the lock was supposed to pin but never did;
that case still reports as before, which is why the message stays in the output for
genuinely unpinned sources.

## A failed cold start names its cause now

The objective's GPU half is one sentence: the GMU firmware starts the HFI, `ctl bit0` is
set and `CM3_FAULT` is not. On this handset there is no debugger, no `/dev/mem`, no
pstore and no serial console (`serial=3` wants a UART this board does not wire), so the
only evidence a failed bring-up leaves is the line the driver prints. Until this round
that line was

    IOLog("NativeAdreno: ColdStart status=%d fw_ready=%u hfi_ready=%u stage=%u\n", ...)

-- a status number and a stage number, with the two words that say *why* sitting unread
in `gmu_startup_.load`: `ao_fault_status` and `cm3_fault_status`. Those are the masks
`a6xx_gmu_resume()` installs before it enables the interrupt. `A6XX_GMU_IRQ_MASK` is
`WDOG_BITE | FENCE_ERR | HOST_AHB_BUS_ERROR` = `0x29` (`a6xx_gmu_xml.h:402/405/407`) and
`A6XX_HFI_IRQ_MASK` is `CM3_FAULT` = `1 << 23` (`:333`). A number that is already a
bitfield is not an explanation.

`drivers/Adreno650/NativeAdrenoGmuFault.{h,cpp}` turn the two words into the names the
masks are written in -- `watchdog-bite`, `fence-error`, `host-ahb-bus-error`,
`cm3-fault` -- joined with `+` in increasing bit order, `none` for a zero word, and
`unknown-0x%08x` for a bit the masks do not name, so a fault this table does not know is
still reported rather than dropped. The copy is bounded by the caller's buffer and stays
terminated, and a null buffer or a zero length writes nothing and says it wrote nothing.

`NativeAdrenoService.cpp` decodes both words only when the cold start failed, and prints
one line carrying the phase it stopped in, the firmware init result, the HFI control
status, the reset and SPTPRAC flags, and both words beside their text:

    NativeAdreno: GMU cold start stopped at phase 6 fw_init=... hfi=... reset=1 sptprac=...
                  ao=00000000 [none] cm3=00800000 [cm3-fault]

`scripts/check-gmu-fault-report.py` holds the pair together with the masks the board
refuses on (`AO_FATAL 0x29`, `CM3_FATAL 1 << 23` in `package/Sdm845Gmu.c`), so the names
and the refusal cannot drift apart:

    ok: a failed GMU cold start prints the phase, the firmware init result, the HFI status,
    the reset and SPTPRAC flags, and both fatal words as watchdog-bite, fence-error,
    host-ahb-bus-error and cm3-fault instead of one bare status number

Fourteen mutations were run against it and all were caught: the AO mask losing the AHB
error bit, the CM3 mask moving off bit 23, a name changing, a bit moving under its name,
an unnamed bit being dropped instead of reported, an idle word rendering as an empty
string, the service not decoding the AO word, the phase or the SPTPRAC flag dropping out
of the line, the diagnosis printing unconditionally, the test forgetting a name, the
runner forgetting the test, and the board's two masks moving.

The limit: this is the failure half. It cannot make a cold start succeed, and it says
nothing about a GMU that fails before the driver reaches the cold start at all -- the
board probe has no in-kernel caller yet, so on the handset this line has never been
printed.

## The cold start's order is a gate now

The host doubles answer every write with the value just written, and none of them can
see order. A boot register written before the one it must follow, a read-back that
was quietly dropped, a reset pulse released before the log index was set -- each
still passes every C test in this repo, and each is a cold start that never returns
from `a6xx_gmu_start()`.

`scripts/check-gmu-start-sequence.py` reads `package/Sdm845Gmu.c` instead of running
it. It holds four groups of facts:

- the phase numbers are 1..8 in that order, with phase 8 immediately before the
  success return -- the phase a failure reports is how a cold start is diagnosed;
- phase 5 writes `a6xx_gmu_fw_start()`'s twelve registers in its order with its
  values (`0`, `2`, the HFI table address, `1`, `FENCE_RANGE`, `0x4052`, the repacked
  chip id, the log address and length, the three bus/cache enables, and `0x9c40400`),
  and then reads the same list back;
- phase 6 is assert -> log index -> release, and the SPTPRAC timeout is still
  swallowed the way `a6xx_gmu_fw_start` logs it and carries on;
- phase 7 writes `GMU_HFI_CTRL_INIT` and polls `GMU_HFI_CTRL_STATUS` before
  `check_faults()`, and the post-handshake pair clears `GMU2HOST` then masks it with
  `~CM3_FATAL` only.

The last rule is the one worth a paragraph. `a6xx_gmu_gfx_rail_on()` votes
`gx_arc_votes[nr_gpu_freqs - 1]` -- the highest level, which is the LAST row of a
table whose row 0 is the off entry. The board's `Sdm845GmuBuildStartup` builds that
table from `gpu_hz[8] = {0, 257000000, 342000000, 414000000, 520000000, 596000000,
675000000, 710000000}` and `gpu_level[8] = {0, 64, 128, 192, 256, 320, 384, 416}`, so
`config->gpu[config->gpu_count - 1].vote` is the 710 MHz row. A descending table, or
a vote taken from row 0, would ask the RPMh for the off level's arc vote while the
rail is coming up.

Its measured line:

    ok: the cold start runs phases 1..8 in order, writes a6xx_gmu_fw_start's twelve
    boot registers and values and reads them back, pulses the reset around the log
    index, starts the HFI before checking the faults, clears and masks GMU2HOST after
    a successful handshake, and votes the highest row of an ascending OPP table

Eleven mutations cover it (`work/tmp/gmu_start_sequence_negatives.py`): two boot
registers swapped, `CM3_CFG` changed to `0x4050`, the fence range's top bit dropped,
the read-back comparison disabled, the reset pulse reordered, the fault check
replaced by success, the mask changed to `~0u`, the vote taken from row 0, the OPP
table written descending, the SPTPRAC timeout made fatal again, and a phase number
skipped. All are caught, and the clean tree passes before and after.

The limit: this pins the sequence the source describes, not the one the silicon will
execute. A register whose value is right and whose address decode is wrong still
passes here; only the phone can settle that.
## The context bank had no tables

### A caller with no walker names a pool

The tables exist, but the probe still demanded a root the caller had to have built, and board code
had no way to build one: `kits/ArmSmmu4K` is the only walker in this tree and until round 167
nothing in `package/` could call it. So `Sdm845GpuProbePlan`, `Sdm845GpuBootPlan` and the attach
request each carry three fields -- `smmu_pool`, `smmu_pool_bytes`, `smmu_pool_physical` -- and a
plan with `ttbr0 == 0` and a pool set builds the tables from the config the board just assembled:
one arena decides both the leaves and the context, instead of two ideas of what the spans are.
`Sdm845GpuProbeSmmuTable` is the failure that names the build, and the probe holds the built root
to the MAIR0 index the context describes (`(mair0 & 0x0000ff00)`), because a leaf that selects a
non-cacheable index through a context that says write-back is a fault that looks like a hang.

The empty root is its own refusal now. Before this round a plan with `ttbr0 == 0` and no pool
reached `Sdm845GmuSmmuConfiguration(0, ...)`, which accepts a zero address, and installed a context
bank whose TTBR0 translates nothing -- the firmware would fault through it and the log would only
say the cold start failed. `Sdm845GpuProbe` returns `Sdm845GpuProbeSmmuConfig` for that plan before
the first stage runs.

`scripts/check-gmu-smmu-table.py` grew the rules for all of it: the three fields on each of the
three structs, the kit call inside the pool block, the `table_built` flag, the MAIR0 gate, the
empty-root refusal before `Sdm845GmuSmmuConfiguration`, the attach door's `!ttbr0 && !smmu_pool`
(two refusals in one condition, because a caller must name one of the two), and the pool cases in
both host tests. Its measured line is

    ok: the GMU's context tables are built by kits/ArmSmmu4K and not by a second walker, the four spans are writeable and outer-shareable inside a 32-bit input and 40-bit output profile rooted in the caller's pool, a caller with no walker names a pool and the probe builds, gates on MAIR0 and refuses an empty root, and the leaves select the write-back index Sdm845GmuSmmuConfiguration's MAIR0 describes

and the six pool mutations join the suite: the probe installing a zero root, the MAIR0 gate
dropped, the attach door refusing a pool, the plan losing the field, the boot dropping the copy,
and the probe test forgetting the small-pool case. Twenty-two mutations in all.

The GMU cannot fetch its firmware until the Adreno SMMU's context bank describes the
memory it fetches: `Sdm845GmuSmmuConfiguration` writes `TTBR0`, `TCR`, `TCR2`, `SCTLR`
and both MAIR words into one bank, and `Sdm845GpuProbePlan` takes the same root from its
caller. Until this round the only code that could produce such a root was the driver's
C++ side, through a live `NativeAdrenoGpuContext`; a payload, or a kernel hook with no
IOKit service behind it, had nothing to hand the context.

The obvious fix is a page-table walker in `package/`, and that is exactly what must not
be written. `kits/ArmSmmu4K` already carries the format, the descriptor encodings and the
level arithmetic, and it is already compiled into this board's archive (`board.toml` lists
`ArmSmmu4K` and `scripts/build-adreno650.py` compiles `kits/ArmSmmu4K/ArmSmmu4K*.c`). A
second copy would drift from it the first time either side changed a descriptor bit, and
nothing in the host tests would notice, because both halves would be compiled from the
board's own idea of the format.

So `package/Sdm845GmuSmmuTable.c` is a chooser, not a walker: it takes the caller's
physical pool, describes the four spans of a board config (`icache`, `dummy`, `log`,
`hfi`) as writeable, outer-shareable leaves inside a 32-bit input and 40-bit output
profile, hands them to `ArmSmmu4KBuild`, and returns the root the kit chose. Measured on
this host, the four spans of a real `Sdm845GmuBoardArenaInit` config live in four 1 GiB
regions and need 7 pages of a 16-page pool, the kit's MAIR is `0xff44` -- non-cacheable at
index 0, Normal write-back at index 1 -- and index 1 is the byte
`Sdm845GmuSmmuConfiguration`'s `MAIR0 = 0x0000ff00` already describes, so the leaves and
the installed context agree about the attribute the CPU writes back through.

Two refusals are worth naming because they are what the host test pins:

* A physical address outside the 40-bit output profile is refused, not truncated. The
  config form takes each span's CPU address as its physical address -- the payload's
  identity, where V == P for the region it reserved -- and on this host the arena sits
  far above 40 bits, so the same call that succeeds on the phone returns `Argument`
  here. That is the rule, not a host artefact.
* A config with no spans is refused rather than building a root that maps nothing.

`scripts/check-gmu-smmu-table.py` holds the shape: the kit is the builder, the source
carries no walker of its own, the leaves are writeable and outer-shareable, the result
roots the tables in the pool the caller named, the attribute index is the context's, and
the refusals above are present.

Measured ok line:

    ok: the GMU's context tables are built by kits/ArmSmmu4K and not by a second walker,
    the four spans are writeable and outer-shareable inside a 32-bit input and 40-bit
    output profile rooted in the caller's pool, and the leaves select the write-back
    index Sdm845GmuSmmuConfiguration's MAIR0 describes

Twenty-two mutations fail it, under `work/tmp/smmu_table_negatives.py`: a second walker
appearing in the source, the kit call renamed, the leaves losing write or outer sharing,
`mair0` re-encoded, the root check dropped, the attribute index turned non-cacheable, the
pool floor dropping to one page, the identity rule dropped, an empty config building a
root, the recipe forgetting the module, the runner dropping the kit include, the context
describing another attribute, the recipe dropping the kit include, and the test no longer
reading the descriptor's attribute index.

One of those fifteen was not in the first commit. The round landed with the module, the
test and the checker green, and CI's kernel job then failed at the compile:
`Sdm845GmuSmmuTable.c:24:10: fatal error: 'ArmSmmu4K.h' file not found`. The
kernel build runs `scripts/build-enchilada-gmu.py` from the assembled tree, where
the package appears as `kits/enchilada` and each kit keeps its own directory
(`scripts/unixnu/tree.py` links them that way), while the host build that had just
passed gets one `-I` per test from `run-board-tests.py`. So the recipe's `EXTRA`
list is the only place both builds agree, and it held the AdrenoFirmware include
because every earlier board header included only that kit. The fix adds
`-I <root>/kits/ArmSmmu4K`, and the checker now refuses a recipe without it,
because the failure it produces is a compile error only the kernel job can see.
What this does not do: it produces the value, it does not install it. Nothing on the
device calls it yet, because the GPU chain has no in-kernel entry -- `Sdm845GpuProbe`,
`Sdm845GpuBoot` and `Sdm845GpuStart` are reached only from host tests, and
`drivers/Adreno650` installs no IOKit personality. The module exists so that whichever
entry point comes next has a root to name.

## A probe has to carry the kernel it probes

Measured on serial 27f4f45d on 2026-12-02, while trying to answer whether
`pmap_bootstrap` returns: the probe build was flashed to `boot_b`, the slot
switched, and the phone came back to fastboot in **4.3 s** with no UniXNU menu
and no CrashDump. The same happened after `payload-gpu-off.img` was written to
`system_a`, after it was written to `system_b`, and after the probe build was
written to `boot_a`.

The first of those has a plain explanation, and it is the one that changes the
tool: a format-2 `boot.img` carries the UniXNU firmware in its kernel field, not
XNU. The kernel that runs is `Payloads/kernel.macho` inside the payload volume
of the slot the firmware starts from. A probe that writes only `boot_b` boots
the firmware and then the previous kernel in `system_b` — a probe of nothing.

`scripts/flash-first-boot.py --probe` now writes the payload to the probe
slot's own volume (`system_b`) before the boot image, and its report separates
a fast return from a real verdict: anything under fifteen seconds is printed as
"too quick for a kernel to have started" and names the measured four seconds,
because a bootloader that never started the image must not be read as code that
failed. `scripts/check-flash-plan.py` holds both halves of that rule and the
`Payloads/kernel.macho` sentence in `docs/FLASHING.md`.

The rest looked like the uncomfortable part — **a probe image on slot b, read as
"does not start on this handset"** — and it is not. With a verified-complete
payload volume in `system_b` (`UNIXNU.TOM` 707 B, `KERNEL.ADT` 13,488 B,
`KERNEL.MACHO` 18,675,056 B, read off the image's FAT32), `--set-active=b` was
accepted, `slot-unbootable:b` read `no`, and the phone still returned to
fastboot in four seconds. That reading was taken with `slot-retry-count:b` at
zero, and a slot with no retries left is not tried at all: the four seconds were
a verdict about the slot state, not about the image. Measured on 2026-12-03,
`--set-active=b` resets that counter, and the same probe then boots — the phone
leaves the bus, reaches DXE, and dies in the same CrashDump the identical image
produces on slot `a`. The next section is about the write that does the
resetting. The tool still carries `--probe-slot a` for a probe that must not
depend on slot b being handed over: it writes the payload and the boot image
into slot a and says which recovery image it is about to replace, and
`--restore` writes that image back into `boot_a` and sets the active slot to `a`
without needing the payload, the probe build or any assumption about the slot the
phone is on.

### Naming the slot through fastboot is the write that clears the mark

`fastboot getvar all` on 2026-12-04 read `slot-unbootable:b: yes` with
`slot-retry-count:b: 0` on this handset, and `slot-unbootable:a: no` with
`slot-retry-count:a: 7`.  That is the same shape the four-second returns of
2026-12-02 were telling: `--set-active=b` is accepted and still does not start
`b`, because the bootloader only names an active slot — the choice it boots is
the highest-priority slot that its own table calls bootable, and `b` is not.

The obvious reading is that the 32-byte `struct bootloader_control` at
`misc+2048` has to be rewritten by hand, and that reading is wrong.  On
2026-12-04 the slot `a` table was written into `misc` — the whole 1 MiB
partition from fastboot, 32 bytes with `dd` from TWRP — and read back holding
the values that were already there (`slot-retry-count` still 7): the bootloader
does not take its verdict from that copy.  What does move it is the command that
names the slot.  `fastboot --set-active=b` cleared `slot-unbootable:b` and
restored `slot-retry-count:b` to 7, and the same probe that had returned in four
seconds then booted.  Naming the slot and clearing the mark are one write, and
it is the bootloader's own.

So the probe's other half is that command, and the tool runs it and reads the
result back instead of claiming a table it wrote:

```sh
python scripts/recover-phone.py --repair-slot b   # fastboot --set-active=b, then verify
python scripts/recover-phone.py --repair-slot a   # fastboot --set-active=a, then verify
```

`--repair-slot b` issues `fastboot --set-active=b` and then reads `current-slot`,
`slot-unbootable:b`, `slot-retry-count:b` and `slot-successful:b` back, failing
if `current-slot` is not `b` or `slot-unbootable:b` is still `yes`.  From TWRP,
where `fastboot` is not running, it stands down and says so rather than writing
bytes whose effect is not there.  A trial slot spends one try per start and,
when they run out, the bootloader marks `b` unbootable and falls back to `a` by
itself, so a probe that dies before it can say anything returns the phone to
Android without a hand on the power key.  `--repair-slot a` is
`fastboot --set-active=a`: it restores slot `a`'s retry budget, and Android
marks that slot successful again on its next boot (measured: `--set-active`
clears `slot-successful` on the slot it names).

## One command puts the phone back

Every probe attempt in this port has ended the same way: the handset stops
answering and somebody holds the power button for fifteen seconds.  That is not a
procedure a record should leave to memory, so it is now one command:

```sh
python scripts/recover-phone.py --dry-run
python scripts/recover-phone.py
```

It reads `docs/recovery-baseline.toml`, hashes the image before it writes, and
refuses anything whose size or digest is not the one recorded there.  From
fastboot it flashes `boot_a`, sets slot `a` and reboots once; in TWRP it stands
down without touching the phone; with nothing on USB it prints the key sequence
and exits 1 rather than guessing.

The baseline itself changed on 2026-12-02: the owner re-flashed their own TWRP
build (`3.7.0_11-0`, `twrp_enchilada-eng`, Android 11 `RQ1A.210205.004`) and asked
that this be the recovery kept from then on.  Its digest is
`7e37e6dff9391f7f15c7d42c4b000ebdf5319692ef9d4faead61475e8bbab50f`, read on the phone and
again from the pulled file.  The earlier OnePlus stock image is still saved
beside it; the record no longer names it as the recovery to restore.

What this does not do: it cannot force a phone that is off, wedged in CrashDump
or sitting in a boot loop to answer.  The key sequence is the only input that
reaches the bootloader from those states, and it needs a human.  The script's
job is to make the state after that input one command, not to remove the
human.

The first version of that command did not work, and the way it failed is worth
keeping.  It passed `--set-active a` as two arguments; this phone's fastboot
answers `fastboot: usage: unknown command b` and changes nothing, so the tool
would have flashed `boot_a` and then rebooted into whatever slot was already
active.  The selftest asserted exactly that argument list, and the gate pinned
it, so both agreed with the mistake.  What found it was running the same
argument by hand: `--set-active=b` returned `Setting current slot to 'b' OKAY`.
The command now carries one argument with the value joined by `=`, the selftest
asserts the joined form and the one-argument shape, and
`scripts/check-flash-plan.py` fails if the two-argument form comes back.

The same session measured what slot `b` is: not a spare.  A known-good
2026-12-01 boot image written to `boot_b` and selected with `--set-active=b` did
not come back to fastboot in four seconds — the screen read **CrashDump Mode**
and nothing appeared on USB for ninety seconds, until a fifteen-second power
hold.  So the earlier note in `scripts/flash-first-boot.py` that slot `b`
"returns to fastboot in four seconds" described a phone whose `boot_b` was
empty, not a property of the slot.  Slot `a` holds the recovery image this
handset cannot be left without and slot `b` takes it into a dump, so the plan
flashes `a` and keeps the baseline beside it; there is no free slot to probe.

## The firmware had no boot path

The pinned Mu-Silicium checkout ships `Platforms/OnePlus/enchiladaPkg` — display, UFS, USB — and
nothing else of this board's boot. `board.toml` asked for the UniXNU payload with
`ENABLE_SECUREBOOT = 0`, `MEMORY_PROTECTION = TRUE` and `UNIXNU_PAYLOAD = 1`, and the comment above
those defines said the UniXNU modules came from "the companion Mu-Silicium patch". There was no
companion patch: the format-1 repository carried `scripts/make-enchilada-uefi.py`, which copies
`uefi/EnchiladaBootMemoryDxe` into the checkout and adds four INF lines to `enchilada.dsc`,
`enchilada.fdf` and `Include/DXE.inc`; the format-2 repository inherited the `preflight` hook in
`scripts/unixnu/firmware.py:39-43` and never ported the script.

Measured, comparing the two firmware volumes by their FFS UI names (`work/tmp/r552_ffs.py`,
`work/tmp/r560_walk.py`):

| | 2026-12-01 image (reached the menu) | CI image (returned to fastboot in 4 s) |
|---|---|---|
| files | 94 | 90 |
| `UniXNU` (APPLICATION) | 105,520 B | — |
| `UniXNUDxe` (DRIVER) | 24,688 B | — |
| `DarwinBoot` (DRIVER) | 34,358 B | — |
| `EnchiladaBootMemoryDxe` (DRIVER) | 26,214 B | — |

`only in the older volume: ['DarwinBoot', 'EnchiladaBootMemoryDxe', 'UniXNU', 'UniXNUDxe']`;
`only in the current volume: []`. A firmware with no boot manager application and no
`UniXNUDxe` boot option reaches BDS with nothing to run, which is what a four-second return to
fastboot with no menu and no kernel execution looks like.

`scripts/patch-firmware.py` is the format-1 edit carried over: it copies
`uefi/EnchiladaBootMemoryDxe` into the checkout when it is missing, appends the UniXNU application
and driver plus `EnchiladaBootMemoryDxe` to `enchilada.dsc` with `[LibraryClasses]` entries for
`UniXNULib` and `FdtLib`, appends `DarwinBootPkg/Driver/DarwinBoot.inf` after `UniXNUDxe`, adds the
two application lines and the loader to `enchilada.fdf`, and loads the boot-memory driver in
`Include/DXE.inc` after `DevicePathDxe` (a FAT volume needs the device-path protocol). It also
carries the uefi-sheng SEC fixes the boot-memory driver depends on: `gSiliciumEntryArgHobGuid`
declared in `SiliciumPkg.dec`, the ABL's x0 saved in that HOB by `ModuleEntryPoint.S`, and the
data caches cleaned and invalidated before SEC's first store; and the BootShim header and
cache-maintenance fixes. It is idempotent and refuses a checkout whose anchors moved. The first
CI build with only the five DXE edits stopped at `error 4000: Value of Guid
[gSiliciumEntryArgHobGuid] is not found under [Guids]` — the driver consumes the GUID and no
package declared it — which is why `scripts/check-firmware-modules.py` now also requires the
definition and the SEC edit. `board.toml` runs it as
`preflight = ["scripts/patch-firmware.py"]`.

`scripts/check-firmware-modules.py` holds both halves: the source rule (the prerelease hook is
named, every module's INF is added to at least two files — a package entry and a flash-map entry —
and the patcher's selftest passes) and the artifact rule (with `UNIXNU_BOOT_IMAGE`, unpack the boot
image's kernel field, decompress the firmware volume and require the four UI names). It fails on
the CI image naming all four missing modules and passes on `work/tmp/boot-v1.img`, which is the
differential that found the defect. Seven negative controls in
`work/tmp/firmware_module_negatives.py` are each caught: the preflight entry dropped, the
preflight naming another script, the boot manager added to the dsc but not the flash map, a broken
patcher selftest, the fastboot image, a file that is not a boot image, and the 2026-12-01 image
having to pass.

## The slot table was 61 bytes and the bootloader never read it

A phone whose only operating system is TWRP has no Android to mark its slot
successful. `fastboot getvar` read `slot-successful:a: no`,
`slot-unbootable:a: no` and `slot-retry-count:a: 7` for both slots, and the
first 8 KiB of `misc` were all zeros: no `struct bootloader_control` had ever
been written there.

The first version of `scripts/recover-phone.py` wrote a 61-byte block at offset
2048 (per slot `{priority, suffix[3], successful, bootable, padding[3]}`, CRC-32
at offset 57). That is not the structure. AOSP's
`system/core/bootloader_message/include/bootloader_message/bootloader_control.h`
asserts `sizeof(struct bootloader_control) == 32`, with a two-byte
`slot_metadata` (`priority:4 | tries_remaining:3 | successful_boot:1`, then
`verity_corrupted:1 | reserved:7`) and the CRC at offset 28 covering the 28 bytes
before it. Read as 32 bytes, the 61-byte block said slot a had priority 0, which
means "do not boot this".

The tool now writes the 32-byte block, flushes with `sync`, reads the bytes back
off the partition and refuses if they differ from what it wrote or if the CRC
does not cover them. Its selftest pins the size, the magic, `nb_slot = 2`, the
packed slot bits (`0xFF` for slot a, `0xFE` for slot b) and the CRC.

It did not stop the loop. With the correct 32-byte table on the device and read
back byte for byte, `fastboot getvar` still answered `slot-successful:a: no` and
`slot-retry-count:a: 7`. This bootloader does not take its A/B decision from the
`BCAB` block at `misc + 2048`. So the 61-byte table was a real defect in the
tool and is fixed, but it was not the cause of the reboot loop, and `misc` is
not where to look next.

## The port does not re-enumerate without a VBUS cycle

Every reboot, into TWRP or into fastboot, left the host with no device until the
cable was pulled and put back.

Measured on the host (Windows 10.0.26300): the phone sits on the only root hub,
`USB\ROOT_HUB30\4&6970116&0&0`, at `Port_#0009.Hub_#0001`; the keyboard and its
receiver are on ports 5 and 6 of that same hub. After `adb reboot bootloader`,
113 seconds of polling found nothing. Port 9 read back `no device connected`, so
the port was electrically empty rather than holding a stale device.

The hub reports `wHubCharacteristic = 0x0000`: ganged power, no per-port
switching. `IOCTL_USB_HUB_CYCLE_PORT` returns `ERROR_NOT_SUPPORTED` (50), and
`pnputil /restart-device` on the root hub and on the xHCI controller
(`PCI\VEN_8086&DEV_7AE0`) both succeeded and changed nothing. Restarting a hub
drives SE0 on the lines; it does not take VBUS away, and the phone's `dwc3` only
re-attaches after a real VBUS cycle. The stale `USB\VID_2A70&PID_90xx` nodes in
the device tree are all `CM_PROB_PHANTOM` (code 45) "device not connected", so
removing them accomplishes nothing either.

Two remedies remain and there is no host-side third one: unplug the cable, or
put the phone behind a hub that can switch port power (`uhubctl`-class).

## The target was inherited from a tree that could not boot

The image that reaches the UniXNU menu is a DEBUG build. The one this
repository builds is RELEASE, and it returns to fastboot in 4.4 s without
drawing the firmware's own screen. Measured on 2026-12-02:

| | 2026-12-01 image (`work/tmp/boot-v1.img`) | the CI image |
|---|---|---|
| `DxeCore` | 161,840 B, carries `ASSERT` and `DxeMain.c` | 95,792 B, carries neither |
| `SecurityStubDxe` | 39,000 B | 5,208 B |
| `PcdDxe` | 37,658 B | 14,618 B |
| inflated flash descriptor | 3,145,920 B | 3,145,920 B |
| FFS files | 94 | 94, the same names |
| boot shim | sha256 `5cc5ae33…` | sha256 `5cc5ae33…` |

Both images inflate to the same 3 MiB descriptor, carry the same 94 modules by
name (the four boot-path modules among them), and their 192-byte boot shims are
byte-identical. The two patchers were run over two pristine copies of the
pinned checkout and diffed over the nine files they touch — `enchilada.dsc`,
`enchilada.fdf`, `Include/DXE.inc`, `SiliciumPkg.dec`, `Sec/Sec.inf`,
`Sec/Sec.c`, `Sec/AArch64/ModuleEntryPoint.S`, `Sec/AArch64/Helper.S` and
`BootShim/BootShim.S` — and they produce the same bytes in all nine. The build
target is the only difference left.

`board.toml` therefore states the target as a measured property:
`[firmware] target = "DEBUG"`. The image job reads that key out of the board
instead of pinning a literal:

```
target="$(python3 -c 'import tomllib; print(tomllib.load(open("board.toml", "rb"))["firmware"]["target"])')"
python ../UniXNU-fmt2/unixnu build firmware --uefi ../uefi --edk2 ../uefi/Mu_Basecore --target "$target" -D "$PWD"
```

`scripts/check-image-job.py` requires the key, requires the job to read it, and
fails if the job passes any other value — a literal here was a belief that
could drift away from the board with nothing failing.

The 2026-11-07 note that DEBUG exhausted the DXE page pool described a tree
without the four boot-path modules. `EnchiladaBootMemoryDxe` alone is 26 KiB of
PE32, and the pool that ran out at APRIORI index 31 was measured before
`scripts/patch-firmware.py` existed. With the modules in the volume the DEBUG
build fits in the same 3 MiB descriptor and starts.

The dead `UNIXNU_PAYLOAD = "1"` define went with it: the string appears nowhere
in the pinned checkout, and the patcher inserts the module INF lines
unconditionally, so the define read as if the DSC had a switch it does not have.

## The device tree the boot image carries is the first gate

The 2026-12-03 measurement, on this handset, with one firmware volume and two
device trees. `work/tmp/art-debug-250` is the CI artifact of run 250
(`ef4943c`, `-b DEBUG`, `Build/enchiladaPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd`,
`boot.img` 1,204,224 B, sha256 `17e5ea64…`). Its own appended tree is 16,216 B:
the board's `dts/enchilada.dts` compiled by `unixnu tree`, which is a console
skeleton with no `/chosen` and no `/soc`.

| image | appended tree | what the phone did |
| --- | --- | --- |
| the CI artifact as built | 16,216 B skeleton | back in fastboot within 10 s, no 900E, no screen |
| the same volume, tree replaced | 555,398 B `enchilada.dtb` | off USB for 20 s, then `Qualcomm HS-USB Diagnostics 900E (COM3)` and stays |

Both were built from the same `gz` stream (1,180,438 B, byte-identical), so the
only variable is the tree: `work/tmp/boot-debugFV-fullDTB.img` is 1,740,800 B
with `kernel_size = 1,196,654` and `dtb_sha256 = 91b5ebf5…`, and its round trip
was checked (`gz=True dtb=True`). The 555,398 B tree is
`Mu-Silicium/Resources/DTBs/enchilada.dtb`, the same bytes `work/tmp/boot-v1.img`
carries, and the image that reached the menu on 2026-12-01.

Two things follow, and they are different:

1. `unixnu tree` compiles the board's own `dts/enchilada.dts`, and
   `cli.py`'s `cmd_bootimg` falls back to that compiled file when `--dtb` is not
   passed. The CI job passes no `--dtb` (`format2.yml:489`), so every CI boot
   image so far carried the skeleton — a tree that does not survive the
   firmware's own DXE phase on this board. The skeleton is not wrong as a
   description of the SoC; it is wrong as the tree a boot image hands to a
   firmware whose drivers expect `/chosen` and `/soc`.
2. The firmware volume itself is sound: with a tree that has those nodes it runs
   past DXE and into the payload. The failure the phone then shows is the one
   already recorded above — `Reports DataAbort at 0x0000000000000000` after the
   countdown — so the remaining defect is in the payload path, not in the
   volume's module list.

The recovery after each attempt is the recorded TWRP image
(`scripts/recover-phone.py`), and the phone has to be keyed out of 900E first:
a 10-second power hold, then power+volume-down for fastboot.

`scripts/check-boot-dtb.py` is the gate now.  It reads `[bootimg] dtb` from `board.toml`, requires the image job to pass `--dtb ../uefi/<that tree>`, and, when `scripts/run-checks.py` hands it a built image, walks the tree appended after the kernel field: the FDT magic must be there, the tree must be bigger than the compiled skeleton, and it must have a `/soc` node.  The CI image from run 250 fails all three of the second half (`16,216` B, 106 node names, no `/soc`); `work/tmp/boot-debugFV-fullDTB.img` passes (`555,398` B, `/soc` present).  Six negative controls in `work/tmp/boot_dtb_negatives.py` break the job, the board key and the image in turn and all six are caught.

## Four artifacts, and only one of them reached the menu

Names I had been using were wrong, and the wrong name sent two rounds after the
loader pin. `work/tmp/art-dec02`, `art-debug-1` and `art-debug-250` are one file:
`boot.img` 1,204,224 B, sha256 `17e5ea6449d5f752...`, `fd_sha256
502b56afe2909d56...`, `dtb_sha256 f003d50c8373dec2...`. It is the `-b DEBUG`
artifact of run 250 (`ef4943c`) -- the image the section above records as **back
in fastboot within ten seconds**. It never reached the menu.

| artifact | boot.img | sha256 | fd_sha256 | appended tree | what the phone did |
| --- | --- | --- | --- | --- | --- |
| `work/tmp/boot-v1.img`, 2026-12-01, Windows host `X:/work/UniXNU`, `DEBUG_CLANGPDB` | 1,732,608 B | `19b5f2f9...` | -- | 555,398 B vendor `enchilada.dtb` | reached the UniXNU menu |
| run 250 `ef4943c` (`art-debug-250`, `art-dec02`, `art-debug-1`) | 1,204,224 B | `17e5ea64...` | `502b56af...` | 16,216 B skeleton | back in fastboot in 10 s |
| run `3be8dc9` (`art-47030740532`) | 1,736,704 B | `dc548495...` | `f2be63dd...` | 555,398 B | 900E after about 26 s |
| the pin revert `71ca035` (`art-pin`) | 1,736,704 B | `8f8c8fe7...` | `d30ff5cc...` | 555,398 B | not flashed |

Each firmware volume holds the same 93 modules. Compared pairwise, through
`check-firmware-modules.py`'s own reader rather than a scan of the raw file (the
volume is gzip, then an LZMA `FV_IMAGE` section, so nothing outside it is
readable):

- `art-pin` against `art-47030740532`: **one** module differs and it has the same
  size -- the difference is a PDB path string inside it. Reverting
  `components.toml`'s DarwinBoot revision to `3c757340` therefore changed no
  module at all: the firmware build does not read that pin. The revert has been
  undone (`4cf142a6`). That is the second time the same pair of images exonerated
  the pin.
- `boot-v1.img` against any CI image: **47 of 93** modules differ, and **14** of
  them differ in size -- `AcpiTableDxe` 44,114 / 43,602, `ArmCpuDxe` 42,572 /
  43,596, `BdsDxe` 381,582 / 382,094, `BootManagerMenuApp` 94,308 / 94,820,
  `DarwinBoot` 34,358 / 35,894, `EnchiladaBootMemoryDxe` 26,214 / 25,702,
  `HiiDatabase` 123,984 / 123,472, `PrintDxe` 23,626 / 24,138,
  `SecurityStubDxe` 39,000 / 40,024, `SetupBrowser` 108,678 / 109,190,
  `SmbiosDxe` 31,308 / 30,796, `StatusCodeHandlerRuntimeDxe` 21,632 / 21,120,
  `UniXNU` 105,520 / 117,296, `UniXNUDxe` 24,688 / 24,176.

So the menu build is a different firmware tree, not a different pin, and the
largest single change in it is `UniXNU` itself: the format-2 package adds
`FontOcLike.c` and `UiOcLike.c`, and the module is 11,776 B larger. The next
variable is that module, and the three board/fork modules after it -- not the
loader revision.

There is deliberately no gate on module identity beyond the four names
`check-firmware-modules.py` requires. No CI image has ever reached the menu, so a
rule that demanded "the module a menu image had" would name a build this
repository cannot reproduce. An earlier draft of this round added exactly that
rule, keyed on four `unixnu.toml` option names only the newest loader carries; it
was withdrawn when the table above showed the menu image's loader carries none of
them.

## The image diff is a tool now

`scripts/check-boot-images.py` answers the question a boot failure actually
asks: which module changed.  It decompresses a boot image the way
`check-firmware-modules.py` does -- Android header, gzip `kernel` field, the LZMA
`FV_IMAGE` section, the DXE volume -- then reports, per module, only one image
having it, a size change, or a same-size change split into a body edit and a
trailing build stamp.  Size deltas carry a second label, because the linker pads
to 512-byte pages: a delta within one page is rounding, anything larger is real.
Artifacts stay out of the repository; the tool takes two paths, and `--selftest`
builds two volumes in memory so the comparison is testable without any artifact.

The readings it made on the artifacts this round had:

- `work/tmp/boot-v1.img` against run `3be8dc9`: 47 of 93 modules differ, 14 by
  size.  Ten of those fourteen are within one 512-byte page -- rounding, not
  code.  Four are real: `ArmCpuDxe` +1024, `SecurityStubDxe` +1024,
  `DarwinBoot` +1536 and `UniXNU` **+11776**.  Thirty-three more keep their size
  and differ in the body, which is what a different toolchain does to every
  object it compiles: the 2026-12-01 image came from `clang` on a Windows host
  with `DEBUG_CLANGPDB`, every CI image from the Linux build.
- The pin-revert artifact against run `3be8dc9`: **one** module differs,
  `PcdDxe`, at equal size.  That is the whole effect of reverting the DarwinBoot
  revision in `components.toml` -- the second independent statement that the
  firmware build does not read that pin.
- Both images carry the same 555,398-byte tree, byte for byte, so the tree is not
  a variable between them.

The tool is registered in the check table as `check-boot-images --selftest`,
so the comparison is held even when no artifact is on disk; the artifact path is
what a boot failure should be read with.

### The loader version is not the difference, measured three ways

The tool settles the question the last two rounds kept circling. Run against
`work/tmp/art-dec02` (run 250, `ef4943c`, 1,204,224 B, 16,216-byte skeleton
tree) and `work/tmp/art-47030740532` (run `3be8dc9`, 1,736,704 B, 555,398-byte
vendor tree):

```
boot.img: 1204224 B, tree 16216 B
boot.img: 1736704 B, tree 555398 B
tree: differs (16216 vs 555398 B, sha256 f003d50c8373dec2 vs 91b5ebf57d69fb22)
modules: 93 vs 93
  size: DarwinBoot 45622 -> 35894 (-9728, growth)
  size deltas: 0 of 1 within one 512-byte page (rounding), the rest are real: DarwinBoot -9728
  body: PcdDxe
summary: 2 module(s) differ (1 resized, 1 in the body, 0 build stamp only)
```

Three data points now say the same thing:

| pair | modules that differ | what the phone did |
| --- | --- | --- |
| `art-pin` vs `art-47030740532` (the pin revert) | 1, `PcdDxe`, same size | neither flashed |
| `art-dec02` vs `art-47030740532` (two framework revisions apart) | 2, `DarwinBoot` -9,728 B and `PcdDxe` | back in fastboot in 10 s vs 900E |
| `boot-v1.img` vs `art-47030740532` (menu build vs CI) | 47, 14 by size | reached the menu vs 900E |

`DarwinBoot` differs by 9,728 B between the two CI runs, so the loader did move
between them -- and both of those images fail, one in ten seconds and one in
twenty-six. The one image that reached the menu is 47 modules away from either,
`UniXNU` by 11,776 B among them. The loader revision is therefore a red herring:
it changes between failing builds as much as it changes between a failing build
and the menu build. What separates the menu build is the whole firmware tree, and
`UniXNU` is its largest single module.

## Android owns slot a, and the tool refuses to write it

The 2026-12-03 factory reset left a phone that boots Android 10
(`QKQ1.190716.003/2101210427:user/release-keys`) from slot `_a` with
`ro.boot.verifiedbootstate=orange`. That is an install this repository cannot
copy: the build is `user`, so `adb root` answers `adbd cannot run as root in
production builds`, and `dd if=/dev/block/by-name/boot_a` from the shell is
refused. There is no saved stock boot image to restore from, which makes the
partition the one piece of state a mistake cannot undo.

The tool wrote it by default. `scripts/flash-first-boot.py` put the payload into
`system_a` and the firmware into `boot_a` -- the Android system partition and the
stock kernel -- because the port had been developed against a phone with no
Android left on it. On a phone that has Android, that default is the whole
mistake.

`first_boot()` now refuses a plan that writes `system_a` or `boot_a` unless
`replace_android` is true, and the parameter defaults to false:
`this plan writes system_a and boot_a, which hold the stock Android install;
probe slot b instead, or pass --replace-android to give the install up`. A probe
on slot `a` is refused the same way, because `--probe-slot a` also writes
`boot_a`. The way back writes nothing: `android_floor()` sends
`fastboot --set-active=a` and `fastboot reboot`, and the next boot lands in
Android because Android was never moved. `--android` is that command.

`docs/FLASHING.md` now opens with who owns the slot, and `check-flash-plan.py`
refuses a runbook that does not (`## Android owns slot a`, `--replace-android`,
`flash-first-boot.py --android`, the `adb root` refusal), a checker that does not
see `android_floor()`, a `first_boot()` without the parameter, or one whose
default is not false. The selftest grew three cases: the plan is refused without
the flag, the `--probe-slot a` plan is refused without it, and `--android` plans
exactly `['--set-active=a', 'reboot']` and nothing else.

Measured on the handset the same day: `adb reboot` came back to Android in about
twenty-five seconds with `sys.boot_completed=1`, slot `_a` and fingerprint
`OnePlus/OnePlus6/OnePlus6:10/QKQ1.190716.003/2101210427:user/release-keys`, so
the floor is a measurement and not a hope.

Then the same day, `fastboot getvar all` showed why the floor must be careful and
why a probe had never started at all: slot b's retry budget was **0**, and
`--set-active=a` **clears** slot a's `slot-successful` flag:

| step | `current-slot` | `slot-retry-count:b` | `slot-successful:a` |
| --- | --- | --- | --- |
| before | `a` | 0 | `yes` |
| `--set-active=b` | `b` | 7 | `yes` |
| `--set-active=a` | `a` | 7 | `no` |
| one Android boot later | `a` | 7 | `yes` |

`android_floor()` and `restore()` now read `current-slot` first and switch only
when the bootloader is elsewhere, and the probe comment records that
`--set-active=b` is what gives slot b its seven tries. A phone that is already on
slot `a` is left alone: switching it would have cost the flag that says Android
is the good slot.

Slot `b` has the same problem from the other side: it holds Android's own boot
image, and `adbd` on this build cannot open partitions, so there is no way to
take a copy before a probe overwrites it. `flash-first-boot.py` therefore
refuses a slot-b probe until `--overwrite-slot-b-boot` says that the loss is
accepted, needs no `--rollback` for that shape because nothing writes `boot_a`,
and reports `--set-active=a` plus a reboot as the way back rather than a flash.

The last hole in the same promise was the way back itself: `restore()` flashed the
recovery image into `boot_a` without asking, and after the factory reset that
partition holds the stock Android boot image. It now needs `--replace-android`
too, so every path that costs Android a partition says so in the same word.

And there is no way to save that boot image first: on fastboot 37.0.0 `fastboot fetch
boot_b` answers `Device does not support fetch command` (measured 2026-12-03), and
`adbd` on a production build cannot open partitions, so the consent flag is the only
gate a slot-b probe has.

## Slot b was never tried, and the menu is reached before the crash

For three rounds the record said a probe image on slot `b` does not start on this
handset, because every attempt came back to fastboot in about four seconds. That
reading was wrong, and the mistake is worth keeping: `fastboot getvar all` on
2026-12-02 reported `slot-retry-count:b: 0`. A slot with no retries left is not
attempted at all, so the bootloader returned to its menu without loading
anything, and the four seconds were a verdict about the slot table, not about
the image.

Measured on 2026-12-03, in this order, on serial 27f4f45d:

1. `slot-retry-count:b` was still 0; `--set-active=b` set it to 7.
2. `scripts/flash-first-boot.py --payload payload-stage5.img --boot boot-v1.img
   --probe --overwrite-slot-b-boot` flashed `system_b` and `boot_b`, switched to
   slot `b` and rebooted. The phone left the USB bus, showed the **UniXNU menu**
   on its own screen, and then died in `QUALCOMM CrashDump Mode` (900E).

So slot `b` boots, the firmware and the payload are intact, and the crash is the
**hand-off to XNU** -- which is exactly where the 2026-12-01 run also ended. The
menu is reached; what fails is what runs after it.

Two lessons about the instrument, both earned the hard way. First, a crashed
phone is absent from the USB bus in precisely the same way as a phone that is
off or was never powered, so no amount of polling tells the two apart: the
screen is the only place a CrashDump is visible from this host, and the answer
above had to be read off the handset by its owner. Second, an idle poll inside
`watch_return()` (the phone still enumerating right after `fastboot reboot`)
manufactured a "0 s" return, which was then read as "the probe never started".
A measurement with no instrument behind it invents its own answer.

Third, and this one settles what the screen can say at all: the string
`DataAbort` does not exist anywhere in the firmware volume. Walking every FFS
file of the menu build's uncompressed DXE volume (94 modules, 6,799,368 bytes)
finds no `DataAbort`, no `Synchronous Exception`, no `Address Size Abort`. What
the volume does carry is one exception printer, in `ArmCpuDxe`:
`%a Exception at 0x%016lx` followed by the register dump, where `%a` is a fault
description from a table that includes `Data abort` with a lower-case `b`.
`Out of Resources` is in the same volume, but as EDK2's status-string table entry
for `EFI_OUT_OF_RESOURCES`, not as a message from this port's own path. So the
wording read off the handset is the owner's paraphrase of an EDK2 exception
report, not a literal line, and any argument that quotes it as text -- including
"the strings are not in the volume, so it must be XNU" -- is arguing about a
transcription. The instrument for the hand-off is the reset probe, whose answers
are a reboot or a crash screen and never a string.

The same run exposed a defect in the tool that had been hiding this: after
`fastboot reboot`, `watch_return()` polled at once and the phone was still
enumerating on the bus, so every run reported "came back to fastboot after 0 s"
and printed "too quick for a kernel to have started" for a phone that had in
fact left the bus and crashed. It now waits for the device to leave before it
starts counting, and says plainly when the phone never left at all.

The way back from that state is the key chord, not a fastboot command: hold
power about fifteen seconds, then power + volume-down for fastboot, then
`fastboot --set-active=a` and `fastboot reboot`. Measured 2026-12-03: Android 10
came up on slot `_a` again with `sys.boot_completed=1` and the same
fingerprint. `boot_b` no longer holds Android's own boot image -- a slot-b probe
gives that up, which is why the tool demands `--overwrite-slot-b-boot` -- but
slot `a`, the one Android boots from, was never written.

## The hand-off needs a prelinked kernel

The probe on 2026-12-03 settled where the port dies: the UniXNU menu is drawn, the
countdown runs, and the phone drops into `QUALCOMM CrashDump Mode` at the moment
the loader hands the kernel to XNU. That is one step later than the image
discussion above assumed, and the kernel's own load commands say why.

| kernel | bytes | `__TEXT` | entry | `__PRELINK_TEXT` | `__PRELINK_INFO` |
| --- | --- | --- | --- | --- | --- |
| `work/tmp/kernel-probe-r24.macho` (2026-11-03, booted XNU to launchd) | 51,822,592 | `0xfffffff007004000+0x154000` | `0xfffffff0073ec488` | `0x6a4000` | `0x76000` |
| `kernel.macho` in every payload since 2026-12-01 | 18,673,240 | `0xfffffff007004000+0x16c000` | `0xfffffff00742d488` | `0x0` | `0x0` |

The two numbers on the right are the prelinked kexts and the plist that describes
them: 6.6 MiB of the kernel that started, nothing at all in the ones that do not.
`unixnu build kernel --skip-prelink` strips them because prelink needs the iPadOS
kernelcache, which comes from an IPSW and is not in this repository --
`format2.yml:255` says so in the build step that runs it. A kernel without
`__PRELINK_INFO` has no kexts to start from, so `_bsd_init` cannot happen, and the
failure lands exactly where the phone shows it.

This also explains why the slot and the firmware tree never mattered: `boot_a`
with the format-2 firmware, slot `b` with the format-1 firmware, and the
2026-12-01 image all reach the same point, because all three hand over the same
kind of kernel.

`scripts/check-kernel-image.py` now reports both segments in its ok line and
carries `--require-prelink`, which fails with the 2026-11-03 numbers as its
evidence. CI keeps calling it without the flag -- the compile gate builds
`--skip-prelink` on purpose -- but prints the note that names the consequence, and
the runbook asks for the flag before a payload is flashed. Six negative controls
(`work/tmp/kernel_prelink_negatives.py`) hold it: the 2026-11-03 kernel passes,
the current one fails, the current one passes without the flag, a segment whose
name is corrupted fails, a zeroed entry fails, and a dylib fails.

The honest limit: this repository cannot build the kernel XNU needs. Producing a
prelinked one requires the iPadOS kernelcache as an input, which is not carried
here, so the port's device ceiling today is "menu, then hand-off". Every claim
about GPU work beyond that ceiling is host-verified only.

The section at the end of this file measures the part of that limit which was a
host question rather than a repository one: the cache is on this host and the
graft runs.  The ceiling is still a ceiling until the volume is rebuilt and
flashed, but the input it was blamed on is not missing.

## The payload carries a command line nobody compared

The payload volume holds `unixnu.toml`, and one key of it is the command line
XNU receives.  `board.toml`'s `[payload] kernel_args` declares 27 arguments; the
image job builds two volumes from it -- `payload-gpu-off.img` with
`--kernel-arg gpu-bringup=0`, and `payload-gpu-on.img` with no `--kernel-arg` of
its own so that it inherits the whole table -- and nothing compared either
volume with the table or the two steps with each other.

Measured on 2026-12-03 against the volumes already on disk
(`work/tmp/payload-stage5.img` and `payload-armvm.img`, both 150,994,944 bytes):

| argument       | `board.toml` | the volumes carry |
| -------------- | ------------ | ----------------- |
| `debug`        | `0x8`        | `0xc`             |
| `gpu-bringup`  | `1`          | `0`               |
| `panic-reset`  | `1`          | absent            |

So the volumes flashed between 2026-12-01 and today ran a different command line
than the tree declares: a louder debug mask, the GPU bring-up off, and no panic
reset.  Neither fact explains the `DataAbort` the menu produces, but it does mean
every screen reading taken from those runs was taken with a command line the
repository does not describe, and any conclusion that leans on `debug=` or on
the GPU being on has to be re-read against the volume that was actually flashed.

`scripts/check-payload-args.py` holds both halves.  The source rule walks the
image job's steps in order, binds each `cp .../payload-gpu-{off,on}.img` to the
last `build payload` line above it, requires the off volume's build command to
name `gpu-bringup=0`, and forbids the on volume's build command from naming
`gpu-bringup` at all.  The volume rule reads a FAT32 payload without mounting
it, finds `/EFI/UniXNU/unixnu.toml`, and compares its `args` against the
declared table argument by argument -- with `--role off` skipping the
`gpu-bringup` comparison, because that volume is supposed to differ exactly
there, and `--role on` requiring `gpu-bringup=1` and `gpu-asid=1`.

Eight mutations of the tree fail it (`work/tmp/payload_args_negatives.py`): the
off build passing `gpu-bringup=0` changed to `1`, the on build naming
`gpu-bringup` itself, either `cp` step deleted, `board.toml` losing `gpu-asid=1`,
`board.toml` declaring `gpu-bringup=0`, a volume carrying a louder `debug` mask,
and a volume that lost an argument.  The last two edit a copy of a real payload
in place, so the FAT stays valid and only the command line changes.

The honest boundary: the source side is checked on every run, the volume side
only when an artifact is downloaded.  The on volume is built in CI, so a host
that has never downloaded one cannot prove its command line -- and the check
says so by being silent about volumes it was not given.

## The 8-second probe never fired, and what answered was the crash dump

`board.toml` was changed to arm the third probe: `entry_probe_reset_delay = 8`,
which resets the phone eight seconds after XNU turns its MMU on.  The question it
asks is narrow -- does the kernel start at all -- and the two answers are
different shapes.  Eight seconds and a reboot means the kernel ran and the fault
is later; a crash screen means the fault is before the MMU is on.  A third
outcome is possible and it is the one that happened.

The run: CI `47090676888` built `payload-gpu-on.img` from commit `5934533`, and
`scripts/check-payload-args.py --image ... --role on` confirmed it carries all 27
arguments `board.toml` declares -- the first artifact since 2026-12-01 whose
command line matches the tree.  Flashed to slot b with the boot image from the
same run (`1,740,800` bytes, the vendor tree, the format-2 firmware), the phone
left the bus and did not come back for the full 120 s watch.

Then the host said what it was: `Qualcomm HS-USB Diagnostics 900E (COM3)` on the
same port the phone always uses.  Not an eight-second reset loop, not the
fastboot prompt -- the crash dump.  The probe arms inside XNU, after the MMU is
on, so an eight-second reboot would have been the kernel answering; what came
back instead was the phone giving up, which is a different answer.

What that bounds, exactly: the kernel did not reach the point where the probe
arms.  It does not say the kernel was never entered -- the host cannot see the
gap between "the loader jumped" and "the kernel turned the MMU on", and a null
call in either one ends the same way from here.  What it does say is that the
fault lives in the window between choosing a boot entry and the MMU coming up,
and that window is the one a probe can still bisect.

Two things follow.  First, every probe experiment from here on measures the
kernel, so none of them can fire until the hand-off stops faulting; the probe
stays armed because it is the cleanest way to notice when that changes.  Second,
the loader is now the instrument's subject, and the source under test is not the
one the catalogue pins -- the format-2 firmware has been building whatever
`components.toml` names, and that name has been moving.

The instrument was in the image.  The probe writes into the zero padding after
the kernel entry -- one 0x60-byte cave per stage -- and a cave that was never
written stays zero, so the kernel is its own record of which question it can
answer.  Read out of the artifact that was flashed:

| kernel                                  | stage 1 | stage 2 | stage 3 | stage 4 |
| --------------------------------------- | ------- | ------- | ------- | ------- |
| `work/tmp/probe3_kernel.macho` (today)  | written | written | written | zero    |
| `stage5_..._kernel.macho` (2026-12-01)  | written | written | zero    | written |

The 2026-12-01 build was asked the stage-4 question (reset after
`_pmap_bootstrap`); today's was asked the stage-3 one (reset eight seconds after
the MMU is on).  So the silence from the phone is a fact about the kernel, not
about the tool chain -- which is the exact confusion that cost the last four
rounds elsewhere in this document.

`scripts/check-probe-installed.py` reads those caves and holds them against
`board.toml`: every armed stage must have been written, and every written stage
must be armed.  It rebases the patcher's site constants by the same
`entry pc - 0xFFFFFFF00B9D0488` delta the patcher uses, so a kernel linked at
another address still reads correctly.  Five controls
(`work/tmp/probe_installed_negatives.py`): today's kernel against today's board
passes; the 2026-12-01 kernel against today's board fails on both counts; today's
kernel against a board that arms stage 4 fails; a copy of today's kernel with
cave 3 zeroed fails; a file that is not a Mach-O is refused.

The honest boundary runs both ways.  This says the question was installed, not
that the question is well chosen: a stage-3 probe that never fires tells you the
kernel did not reach the MMU enable, but not why.  And by elimination of a probe
that did not fire it says where the fault is not; it does not name the faulting
instruction, because the only camera on that screen is a person holding a phone.

## The prelink the workflow skips runs on this host

The hand-off section above drew a ceiling: "this repository cannot build the
kernel XNU needs", because prelink needs the iPadOS kernelcache and the
repository carries neither it nor the 20H392 cache the board's own comment names.
Half of that is still true -- the cache is not in the tree.  But the cache is on
this host, the tool is plain Python, and the command `kernel.py:367` assembles
runs here.

Measured on 2026-12-03.  `work/tmp/kernelcache.decompressed` is 46,415,872 bytes
and its sha256 is `f18b4df865405f2a287b84977d7aca745e056d656d9fc9df1662970ce2969de7`
-- the digest `profiles/os/ipados-17.7.11-21H461/profile.toml` records and
`unixnu` compares against, so the check that guards the cache passes.  Run
against the kernel that was flashed, with the 31 roots the OS profile lists:

```
python kits/XnuPrelink/emit_prelink.py --kernel probe3_kernel.macho \
    --prelinked kernelcache.decompressed --slide=-0x1000000 \
    --root <each of the 31 roots> \
    --early-security-init com.apple.driver.AppleMobileFileIntegrity=0xfffffff005ab4ae0 \
    --output r682_prelinked.macho
```

It exits 0 and prints `Experimental candidate: 51519488 bytes; executable bytes
unchanged; runtime unqualified`.  The output is 51,519,488 bytes against the
18,675,056 that went to the phone, and it carries the three segments the
2026-11-03 kernel that reached launchd carried:

| segment | `r682_prelinked.macho` | 2026-11-03 kernel |
| --- | --- | --- |
| `__TEXT` | `0xfffffff007004000+0x16c000` | `0xfffffff007004000+0x154000` |
| entry | `0xfffffff00742d488` | `0xfffffff0073ec488` |
| `__PRELINK_TEXT` | `0x6a4000` | `0x6a4000` |
| `__PRELINK_INFO` | `0x76000` | `0x76000` |
| `__PRELINK_DATA` | `0x154000` | `0x154000` |

`scripts/check-kernel-image.py --require-prelink` passes on it, and the probe
survives the graft: `scripts/check-probe-installed.py --kernel
r682_prelinked.macho` still says stages 1, 2 and 3 are written against a board
that arms the delay.  The kernel the payload step needs can therefore be
produced on this host, which is one thing the earlier ceiling did not claim.

The honest boundary is the word the tool prints itself: *unqualified*.  The kexts
come from the 17.7.11 cache while the kernel is the XNU baseline built here, so
whether those 31 roots graft onto this kernel without a version fault is the
question a flash answers, not this paragraph.  Two steps also still sit between
this file and the phone: the kernel has to go back into the payload's FAT32
volume (`/EFI/UniXNU/Payloads/kernel`), and that volume has to be written to a
`system_*` partition from fastboot.  Which one is not a detail: slot a is the
Android this handset still boots, so the write goes to the probe slot's volume --
`system_b` -- and `scripts/flash-first-boot.py --probe --probe-slot b` is the
path that does it, asking for `--overwrite-slot-b-boot` because the stock image
in `boot_b` cannot be read back on a user build.  The first-boot plan that
writes `system_a` and `boot_a` needs `--replace-android` and is the other
decision, not this experiment.  Nothing in `board.toml` or the workflow changes
yet -- the compile gate still builds `--skip-prelink` on purpose, because on CI
it has no cache input.

## What the phone did with the prelinked kernel (2026-12-04)

Two runs, both on the probe slot, both leaving the Android 10 install on slot a
untouched.

**R684 -- does the kernel reach the MMU enable?**  The payload was
`payload-gpu-on.img` with `kernel.macho` replaced by `r682_prelinked.macho`
(stage-3 build), written to `system_b` together with a `boot_b` and selected with
`--set-active=b`.  The phone left the bus for 120 s and came back to Android only
after `slot-retry-count:b` fell from 7 to 0 -- seven boot attempts, roughly 17 s
each -- and the panel showed the loader's handoff frame with the green, blue and
magenta squares.  Stage 1 and stage 2 painted, then stage 3 reset the SoC eight
seconds after the MMU came on: the kernel does reach the MMU enable at
`_arm_vm_init`.

**R685 -- where does it go after that?**  Same volume, kernel replaced by
`r685_prelinked_panic.macho` (the panic screen, stages 1, 2 and the renderer in
caves 3 and 4), `unixnu.toml` with `panic-reset=0`, `--set-active=b`.  Segment
table is the one above; the `0xa1f` panic blob's sha is identical before and after
the prelink, so the renderer crossed the graft intact.  The result was the same
loader frame, the same three squares and **no panic text at all**, with the phone
frozen rather than looping.  That is not a new fault and it is not proof the
prelink failed: the kernel never reaches kext loading, so a prelinked kext table
has nothing to do.  The screen is also silent when the renderer finds no 32-bit
`v_baseaddr` -- it parks without drawing (`xnu-panic-screen.c`, the `park()` at
`g.base == 0 || v->v_depth != 32`) -- so a frozen frame cannot tell "hung" from
"panicked before the frame buffer was usable".

**The next run removes the first ambiguity and only the first.**  The renderer
used to `park()` the core when it found no usable frame buffer, which swallowed
a real panic and left the SoC spinning -- that is why the R685/R686 frame looked
frozen.  `scripts/xnu-panic-screen.c` now skips the pixel stores in that case,
still formats the message, and finishes with `PSCI SYSTEM_RESET` (the same
`smc #0` / `0x84000009` call `native-panic-reset.patch` makes at
`skip_to_haltRestart`).  With `panic_screen = true`, `entry_probe_reset_delay = 0`
and `panic-reset=1` a panic therefore reboots the phone instead of hanging on a
frame; a hang still resets nothing, so the frozen frame is the answer.
`scripts/check-panic-reset.py` accepts `panic-reset=0` only for the attended
panic-screen run it was written to allow.

### The prelinked kernel panics, and the click is now a reset (2026-12-04)

Flashing `r689_payload.img` (the same volume as R685, with the unbaked r686
kernel repatched `--panic-screen --no-reset`, panic screen 0x9ff bytes at
`0xfffffff00742d5c0`) to `system_b` + `boot_b` and `fastboot --set-active=b`
armed slot b with seven tries.  The phone stayed off the bus for the full 180 s
watch, then came up in **Android 10 on slot a** with `ro.boot.bootreason`
`bootloader` and an uptime of 198 s.  The slot table as the bootloader left it:

    current-slot: a          slot-unbootable:b: yes
    slot-retry-count:a: 7    slot-retry-count:b: 0
    slot-successful:a: yes   slot-successful:b: no

Seven tries were consumed and slot b was marked unbootable -- every single
attempt ended in a reset.  The contrast with R686 is the point: the same renderer,
the same kernel, the same payload, only `park()` replaced by `PSCI SYSTEM_RESET`,
and the phone now reboots instead of freezing while `slot-retry-count:b` stays
put.  So the kernel does panic, the panic is what stops it before kext loading,
and the phone no longer needs a fifteen-second power hold to come back.

**What it still cannot say.**  There is no message.  `_boot_progress_panic_text`
is not among the kernel's symbols (51,575 of them in the r686 image), so the
patcher's `-DPANIC_TEXT=` defines nothing, `g.log` stays 0 and the renderer has
nowhere to copy the string; the frame buffer is not usable at the panic point, so
nothing is drawn either.  The one remaining channel is the kernel's own pram log
at `0xac300000` (`board.toml`, `panic_log = "0xac300000:0x100000"`, wired through
`native-dt-panic-region.patch`), but that range is `no-map` reserved memory the
kernel does not necessarily map, and reading it back needs a second stage that
runs before the payload allocator reuses the range -- while the frame buffer only
exists after the very point where this kernel dies.  Getting the file and line
out is now a loader-side job, not a XNU-side one.

### The message now leaves the kernel, and the firmware reads it (2026-12-04)

The loader-side job is built and waiting for one flash.  Two changes carry it:

* `scripts/xnu-panic-screen.c` writes the formatted message into the board's
  panic_log range (`0xac300000`, 1 MiB) before it parks.  It can: the bootstrap
  V=P identity table is still installed at the panic point, so the physical
  range is its own address, and `writable()` asks the MMU with `AT S1E1W`
  before the first store -- a second fault inside `panic()` would lose the
  message.  The record is `u64 magic` (`"XUNXPNR"`), `u32 length`,
  `u32 generation`, text at offset 16; length and magic are published after the
  text, so a record cut short is never read as a whole one.
  `patch-xnu-entry-probe.py --panic-record BASE:SIZE` defines the range, and
  `scripts/unixnu/payload.py` passes the board's own `panic_log` value, so the
  kernel and the devicetree name one range.  The page counters are gone from the
  output: they cost more than the padding had left (`0x9c8` bytes of a `0xa30`
  budget) and the message is what this run asks.
* `uefi/EnchiladaPanicRelayDxe` reads that range on the next boot and prints it
  on the panel before BDS repaints the screen, then spins.  With no record it
  writes a marker (`"XUNXMRK"` plus a generation) instead.  The marker is the
  control: if the next boot finds it, a `PSCI SYSTEM_RESET` leaves DRAM alone
  and the channel works; if it does not, the reset clears DRAM and the record
  has to be read without one.  Either answer is worth the flash, and the
  absence of both is itself a result.

The driver is built through the same device-repo path as
`EnchiladaBootMemoryDxe`: `scripts/patch-firmware.py` copies it into the
checkout and adds it to `enchilada.dsc` and `Include/DXE.inc`, and
`scripts/check-firmware-modules.py` now pins five modules instead of four.

### The record range is not the pram range, and the driver says whether it runs (2026-12-04)

The first record attempt wrote nothing and showed nothing.  Two independent
causes, both settled from the hand-off the loader printed:

* The bootstrap tables map exactly two blocks: the kernel's own physical run as
  V=P, and the kernel virtual range (`osfmk/arm64/start.s`).  On the 2026-12-04
  hand-off the image landed at physical `0xac4a4000` (entry `0xac82d488`), so
  the V=P window begins there.  The pram range, `0xac300000`, is 1.6 MiB
  *below* it -- not mapped at all when the hook runs.  `writable()` was telling
  the truth; there was simply nowhere to write.  The record now uses
  `[payload.adt] panic_record = "0xb0800000:0x100000"`, 64 MiB above the image
  base: inside the window for any image the prelink step can produce, clear of
  the boot args at `0xad6ac000`.  `check-panic-log.py` holds the driver's
  `PANIC_BASE` and this key to the same number, because two files that must
  agree will sooner or later disagree.
* The relay driver could not report its own existence.  Every branch except the
  empty one returned silently, so "not dispatched" and "dispatched, nothing to
  read" looked identical on the panel.  It now prints the magic and length it
  finds, holds the panel for five seconds, and then boots on -- a dead loop
  would leave the phone hanging in firmware on every boot and it has to keep
  falling back to the other slot by itself.

Why the panic screen still cannot draw the text: the frame buffer description
`VINFO` carries may be unusable this early, and when it is, the hook deliberately
skips pixel writes and keeps only the log.  The record is the channel that does
not depend on the display working, which is why it is the one worth fixing.

### DRAM survives the reset, and the mapping test was always false (2026-12-04)

The relay driver ran on every attempt and printed the same line: `PANICRELAY: marker
survived, generation 1`.  Two things follow.

* A `PSCI SYSTEM_RESET` leaves DRAM alone.  The marker the driver wrote at
  `0xb0800000` on one boot was still there on the next, so the record channel is
  sound: the kernel can write a message and the firmware can read it after the
  phone has come back.  Nothing about the reset destroys it.
* The kernel never wrote the record, and the reason was in the test, not the
  address.  `writable()` asked `AT S1E1W` and then checked `(par >> 60) != 0`.
  `PAR_EL1` bits [63:52] are RES0 -- the architecture makes that test always
  false -- so the hook concluded "not mapped" on every panic it ever took and
  skipped the write silently, which is why the panel stayed empty while the phone
  reset itself correctly.  Both helpers now test bit 0 (the fault) and then check
  that the translated page is the page asked for, which is the identity mapping
  the code wants.

Two smaller facts from the same run, both worth keeping:

* `DEBUG()` does not go where `AsciiPrint()` goes.  The driver's `DEBUG` lines
  reached the panel through Mu-Silicium's frame buffer serial port, while
  `AsciiPrint` went to the UART: at the point a DXE driver in `DXE.inc` runs,  
  `ConOut` is still `SimpleTextInOutSerial`, and `ConSplitter`/`GraphicsConsole`
  start later.  Anything that has to be read off a photograph must not go through
  `ConOut`, which is why the driver now answers in colour on the frame buffer.
* Once `pmap_bootstrap()` has replaced the bootstrap `TTBR0`, the V=P identity
  window is gone and the physical range is only reachable as
  `physmap_base + pa`.  `physmap_base` is set inside `arm_vm_init()` itself, so
  the hook now falls back to `*(u64 *)&physmap_base + pa` when the identity
  address faults, and gives up quietly when the variable is still zero.


### The firmware may only read pages its own descriptors describe (2026-12-05)

* Naming a fixed physical address for the record was the wrong end of the
  problem.  At the point `panic()` runs the kernel has neither address space:
  `pmap_bootstrap()` has already replaced the bootstrap `TTBR0` that held the
  V=P identity window, and `physmap_base` is still zero because it is assigned
  inside `arm_vm_init()`, after the page tables the record would need.  Both
  probes therefore failed and the panel stayed blue, the colour that means "the
  marker survived, there is no record".
* The record is now written into a page the kernel owns and can always write:
  the 4 KiB page that holds `_panic_text_len` (`0xfffffff007b50000`), handed to
  the hook as `-DPANIC_SLOT` by `scripts/patch-xnu-entry-probe.py`.  The only
  test is MMU write permission (`AT S1E1W` and `PAR_EL1.F`), not an identity
  comparison against the address itself.
* The relay driver cannot know that address, so it looks for
  `0x52504e58554e4958` ("XUNXPNR") on 4 KiB boundaries.  A bare sweep from
  `0x80000000` is wrong: the first hole raises `Data abort: Translation fault,
  third level` (`ESR EC 0x25`, `ISS 0x7`) and `ArmCpuDxe` asserts in
  `CpuExceptionHandlerLib.c(438)`, stopping the phone before the UniXNU menu --
  the 2026-12-05 photograph is that assert, not a kernel panic.
* The sweep therefore walks the GCD instead: `gDS->GetMemorySpaceDescriptor()`
  one descriptor at a time, reading only `EfiGcdMemoryTypeSystemMemory` pages and
  jumping to each descriptor's end to skip holes.  Firmware only maps what it
  describes, and a page it calls SystemMemory is one it can read.


### The GCD does not describe this phone's DRAM, so the sweep found nothing (2026-12-05)

The 2026-12-05 r705 photograph settled the previous section's open question and
inverted it.  The screen carried the sweep's own skip lines:

    PANICRELAY: skip 0x80600000-0x853FDFFF type 0 attr 0
    PANICRELAY: skip 0x85700000-0x85CFFFFF type 2 attr 0x4001
    PANICRELAY: skip 0xA0000000-0xB07FFFFF type 0 attr 0
    PANICRELAY: skip 0xB0800000-0xB08FFFFF type 1 attr 0

* `type 0` is `EfiGcdMemoryTypeNonExistent`.  The span the kernel is loaded into,
  `0xA0000000-0xB07FFFFF`, is described by the firmware as **non-existent**, and
  most of the rest is either `NonExistent` or `Reserved`.  The few ranges that
  are `EfiGcdMemoryTypeSystemMemory` carry `attr 0x2` (write-combining) or
  `0x4001` (uncached plus execute-never), never `EFI_MEMORY_WB`.
* The filter added in the previous section (`SystemMemory && WB && !RP`) was
  therefore correct by its own premise and useless in fact: it skipped every
  range, `Pages` stayed 0, and the record page `0xacf4c000` -- inside the
  non-existent span -- was never read.  "The kernel did not write the record"
  was never tested.
* What does build a translation is `MapRange()`: it calls `AddMemorySpace` plus
  `SetMemorySpaceAttributes(EFI_MEMORY_WB)`, the firmware builds the pages, and
  the read then works.  That is exactly how the marker at `0xb0800000` -- also
  reported `type 1 attr 0` -- is read back and printed as `DRAM SURVIVED`.
  So the driver now claims the window the kernel image occupies
  (`0xac000000-0xae000000`) with `MapRange()` and reads every page in it, rather
  than asking the GCD which pages are allowed.
* The page to inspect is `0xacff0000`, not `0xacf4c000`: the kernel loads at
  physical `0xac4a4000` (the loader prints it at hand-off) and `_panic_text_len`
  sits `0xb4c000` into the image, so the record lands at `0xac4a4000 + 0xb4c000`.
  `0xacf4c000` was computed from a base of `0xac404000` that the loader has never
  reported.

The lesson generalises past this driver: on a Qualcomm firmware that hands the
OS a hand-built memory map, the GCD is a bookkeeping table for what the firmware
allocated, not a description of installed DRAM.  Any code that must touch raw
physical memory has to declare the range first (`AddMemorySpace` +
`SetMemorySpaceAttributes`) and then read it.


## The loader's last window is now instrumented, and it is not where the hang is

The panel kept the UniXNU menu, the hand-off page and the four words of the
loader's own large-type screen, no green hand-off square appeared, and the
arrow keys did not move the selection.  That last fact was the useful one: a
CPU parked in `WaitForEvent` would have redrawn the menu.  A CPU that loops
would not.  Everything pointed at `ExitBootServices` and the two calls beside
it -- `GetMemoryMap` and `DescribeWindow` -- and nothing in that window could
be seen.

So `drivers/DarwinBoot` is now carried by this repository.  `feeds.py` resolves
a device directory before the catalogue's git source (`components.py`
`_priority`: device 4, base 6, git 7; `check-unixnu.py` asserts `device beats
base`), and `drivers/Adreno650` is the same arrangement.  The directory is the
pinned catalogue revision `98f528dd` verbatim, so the firmware build compiles
what is reviewed here, and `board.toml`'s `packages` already names
`{tree}/drivers/DarwinBoot` for `PACKAGES_PATH`.

`DiagDraw` gets four marks inside the `ExitBootServices` retry loop.  They are
words on the panel, not `DEBUG` lines, and nothing in that loop may `Print`: a
console write allocates, and an allocation changes the memory map key the very
next `ExitBootServices` presents.  The order is `1 map` after `GetMemoryMap`,
`2 inputs` after the input records, `3 outside` after the free-memory table,
`4 window` after `DescribeWindow`.  The last word on the screen is the call
that never came back.

A photograph of the run answered it, and the answer inverted the hypothesis.
The screen carried `1 map` and `2 inputs`, and the three 24x24 squares in a row
in the bottom-right corner were green, blue and magenta.  Those are exactly
`Entry.S`'s slot 0 (`x = width-120`) and the entry probe's stage 1 slot 1
(`width-84`) and stage 2 slot 2 (`width-48`); `patch-xnu-entry-probe.py`'s
`PAINT` template says so in a comment, and the menu draws only its version
string there.  The green square is painted by `DarwinEnter`, which the loop
calls only after `ExitBootServices` returns `EFI_SUCCESS`.  So the loader's
exit succeeded, and the kernel entry ran both of its bars.  The boot does not
stop in the loader at all: it stops after the MMU is enabled, which is where
stage 2 hands over.

`board.toml` therefore turns the panic screen off and asks stage 4: reset six
seconds after `_pmap_bootstrap` returns inside `_arm_vm_init`.  A reboot means
the call returned and the fault is later; a frozen panel means the bootstrap
pool stopped the cursor inside it.  One instrument per run -- the panic screen
fills the same cave.

Two smaller corrections came out of the same reading.  The kernel's physmap is
a linear map of physical memory, `VA = physmap_base + pa`, so a record address
must be added to `physmap_base` unchanged; subtracting a kernel base produces a
`0xfffffff0070b080000`-shaped address that is unmapped, and the first store
there faults.  And `PANIC_SLOT_OFFSET` in `EnchiladaPanicRelayDxe.c` (0xb4c000)
is 0x40000 short of the measured `_panic_text_len` offset (0xb8c000 from the
link address 0xfffffff007004000).

## Building the firmware on Windows, without CI

The firmware can be built on this machine in under a minute.  `format2.yml`
line 482 is the only place that ever invoked it:
`unixnu build firmware --uefi ../uefi --edk2 ../uefi/Mu_Basecore --target "$target"`,
and `scripts/unixnu/firmware.py` is a thin wrapper around EDK II.  Reproduced
by hand, the pieces that matter are:

* `PYTHON_COMMAND` must be a real interpreter.  The Microsoft Store alias
  `python3.exe` resolves to a stub; a copy of the CPython 3.12 executable named
  `python3.exe` on `PATH` fixes it.
* `PYTHONPATH` needs `<edk2>/BaseTools/Source/Python`, or `build.py` fails with
  `No module named 'AutoGen'`.
* `BASE_TOOLS_PATH` must be set.  `BinWrappers/WindowsLike/Trim.bat` and
  `build.bat` both expand it, and an unset value shows up as
  `can't open file 'X:\Source\Python\Trim\Trim.py'`.
* `<edk2>/BaseTools/BinWrappers/WindowsLike` must be on `PATH`, not the
  `PosixLike` directory: these are bash scripts and Windows needs the `.bat`
  twins.
* `CLANG_BIN` and `CLANG_HOST_BIN` both point at `llvm-mingw/bin`;
  `tools_def.template` reads `ENV(CLANG_BIN)` for the target prefix and
  `ENV(CLANG_HOST_BIN)make` for the make program.
* `PACKAGES_PATH` is the `packages` list from `board.toml` joined with `;`.
  `CONF_PATH` is a directory holding `target.txt`, `tools_def.txt` and
  `build_rule.txt` copied from `BaseTools/Conf/*.template`.
* The tree is deep enough to break `MAX_PATH`; `subst X: <workspace>` and
  build from `X:` -- otherwise `Worker [n]: [WinError 3]`.

The build command is the one `firmware.py` assembles: `build.py -p
Platforms/OnePlus/enchiladaPkg/enchilada.dsc -a AARCH64 -b DEBUG -t CLANGPDB
-n 8` plus the `[firmware.defines]` list and `FD_BASE`/`FD_SIZE`/`FD_BLOCKS`
from `Resources/Configs/enchilada.toml`.  It produces a 3,145,728-byte
`SILICIUM_UEFI.fd` and compiles `{tree}/drivers/DarwinBoot`, which is the point:
a loader change no longer needs a push and a seven-minute workflow to see.
