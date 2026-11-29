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
| 7 | `build-mockfs-fixture.py` | keep (arch archive) | in board.toml |
| 8 | `build-libpthread-kernel.py` | keep (OS archive) | port (verify path under format 2) |
| 9 | `build-enchilada-storage.py` | port: UFS LUN/PHY constants | port |
| 10 | `build-arm-driver.py NativeRamBlock` | `component:RamBlock` | in board.toml |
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
3. `component:GopFramebuffer` can now be added: the board DTS describes the
   Samsung SOFEF00_M panel under `&dsi0` with the measured timings, the command
   blobs and the three DSI pins, the SoC dtsi carries `mdss`, `dsi0`,
   `dsi0_phy`, `dsi0_pll` and `dispcc`, and `package/Sdm845Dispcc.c` votes the
   DISPCC and GCC display clocks. What is still missing for a lit panel is the
   PM8998 rail description and the DSI link/PHY PLL programming, both board code.

The count that matters for the resolver is the `[kernel] archives` array in
`board.toml`; today it has 8 entries (2 arch, 3 components, 3 scripts). The
remaining 17 are tracked here rather than silently added, because an archive
entry that names a missing script fails the tree assembly rather than the
resolution step.

## Board GPU cold start

`package/Sdm845Gcc.c`, `package/Sdm845Gpucc.c`, `package/Sdm845Dispcc.c`,
`package/Sdm845Gmu.c`, `package/Sdm845GmuSmmu.c`,
`package/Sdm845GmuBoardConfig.c`, `package/Sdm845GmuPlatform.c`,
`package/Sdm845GpuWindows.c`, `package/Sdm845GpuBringUp.c` and
`package/Sdm845GpuProbe.c` are board code, not
components: they need an archive entry of their own, `build-enchilada-gmu.py`,
which compiles

    package/Sdm845Gcc.c
    package/Sdm845Gpucc.c
    package/Sdm845Dispcc.c
    package/Sdm845Gmu.c
    package/Sdm845GmuSmmu.c
    package/Sdm845GmuBoardConfig.c
    package/Sdm845GmuPlatform.c
    package/Sdm845GpuWindows.c
    package/Sdm845GpuBringUp.c
    package/Sdm845GpuProbe.c
    kits/AdrenoFirmware/AdrenoFirmware.c
    kits/AdrenoFirmware/AdrenoHfi.c
    kits/AdrenoFirmware/AdrenoHfiStartup.c
    kits/AdrenoFirmware/AdrenoHfiVotes.c

into the kernel link. `component:Adreno650` (entry 25, `scripts/build-adreno650.py`)
is the other half: the driver's own objects and the three kits, without the
alioth board package, probe, firmware arrays or staged accelerator that this
repository does not carry. The two archives must not compile the same source, or
the link gets two definitions of every board symbol; the split is exactly board
code here, component code there.

What remains for both is the XNU build record each script reads, which only
exists after a kernel build on Linux.
