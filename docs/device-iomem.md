# What the phone's `/proc/iomem` says about the windows this port describes

Measured on the device the repository is being ported for — serial `27f4f45d`, booted in
recovery — on 2026-11-30, with `adb shell cat /proc/iomem`.  The running kernel is the vendor's
`4.9.179-perf+ #1 SMP PREEMPT Thu Jan 21 05:13:11 CST 2021 aarch64`.  This is not the kernel this
port builds; it is the only kernel currently running on the phone, and its device tree is the same
hardware description the port has been reading from `/sys/firmware/fdt`.  What it proves is the
address and the SIZE of each register window the port programs, not anything about XNU.

The lines quoted below are copied verbatim; `cat /proc/iomem` prints lowercase hex without a `0x`.

| window | the line from `/proc/iomem` | base | size |
| --- | --- | --- | --- |
| gcc | `00100000-002effff : cc_base` | 0x00100000 | 0x001f0000 |
| gpu | `05000000-0503ffff : kgsl-3d0` | 0x05000000 | 0x00040000 |
| adreno_smmu | `05040000-0504ffff : /soc/arm,smmu-kgsl@5040000` | 0x05040000 | 0x00010000 |
| gpucc | `05090000-05098fff : cc_base` | 0x05090000 | 0x00009000 |
| ufshc | `01d84000-01d864ff : /soc/ufshc@1d84000` | 0x01d84000 | 0x00002500 |
| ufsphy | `01d87000-01d87da7 : phy_mem` | 0x01d87000 | 0x00000da8 |
| ufs_ice | `01d90000-01d97fff : /soc/ufsice@1d90000` | 0x01d90000 | 0x00008000 |
| dispcc | `0af00000-0af0ffff : cc_base` | 0x0af00000 | 0x00010000 |
| disp_rsc_mailbox | `0af20000-0af200ff : /soc/mailbox@af20000` | 0x0af20000 | 0x00000100 |
| disp_rsc_tcs | `0af21c00-0af24bff : /soc/mailbox@af20000` | 0x0af21c00 | 0x00003000 |
| rsc_mailbox | `179e0000-179e00ff : /soc/mailbox@179e0000` | 0x179e0000 | 0x00000100 |
| rsc_tcs | `179e0d00-179e3cff : /soc/mailbox@179e0000` | 0x179e0d00 | 0x00003000 |
| apps_smmu | `15000000-1507ffff : base` | 0x15000000 | 0x00080000 |

`MemTotal: 5767708 kB` — 5.5 GiB visible to the running kernel, against the 5.96 GiB the two DRAM
banks fold to (`0x80000000+0x17d4a0000`): the difference is the 343.3 MiB of carved-out memory
plus the kernel's own image and page tables.

Two windows the port describes are absent from this list, and their absence is not evidence
against them: `mdss@ae00000` and `gmu@506a000` are not mapped by the recovery kernel's device
tree (the display and the GPU are both left unconfigured in recovery).  Their sizes come from the
live FDT's `reg` properties, recorded in `MIGRATION.md` and in the SoC device tree.
