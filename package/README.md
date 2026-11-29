# package/

Board-level GPU power and GMU cold-start code.

`Sdm845Gmu.c` / `Sdm845Gmu.h` are the SDM845 / Adreno 630 port: a line-for-line derivation of
`A650Gmu.c` / `A650Gmu.h` (kept verbatim as the reference) with the board constants changed — chip id
`0x06030001`, the a630 RSC sequencer microcode, and the SDM845 windows (GMU core `0x0506a000+0x30000`,
RSCC at `+0x23000`, PDC `0x0b280000+0x10000`, PDC sequence `0x0b480000+0x10000`). The API is the
load-and-start of the HFI queues, the cold start's startup messages, the frequency vote, the GX power
request and the startup tables built from the command DB. `SDM845-GMU-PORT.md` lists every difference,
what the caller must supply, and what is still missing before a device boot.

`Sdm845Gpucc.c` / `Sdm845Gpucc.h` program the GPUCC half of that bring-up: the CX GDSC, `gmu_clk_src`
at the 200 MHz row through the upstream shared-RCG sequence, the CX GMU and CXO branch enables, the
hardware clock-tree read-back, and — only when asked — FABIA `gpu_cc_pll1` for the 500 MHz row.

`Sdm845GmuSmmu.c` / `Sdm845GmuSmmu.h` program the GMU's own SMMU context: the S2CR/CBAR words, the
LPAE tables the caller supplies, and the fault decode.

`GpuPowerBoard.h` is the Sheng board's power/clock policy header and documents the two hard
constraints:

1. Reading a block whose clock or rail is off can hang the bus instead of failing.
2. The GMU blocks (core, RSCC, CX_MISC) are readable only when CX is on and both the GPUCC AHB clock
   and `gpu_cc_cx_gmu_clk` run.

Host tests (they build and run on any host, no device needed):

- `test_sdm845gmu.c`, with the documented transport double in `test_sdm845gmu_hfi.c`: the load-and-start
  phases 1-8, then the cold start's 4/3/14/10 startup messages, the frequency vote and the GX power
  request, against a fake GMU/RSCC/PDC register file. The HFI peer stands in for the GMU firmware
  because `AdrenoHfi.c` is little-endian AArch64 only; the kit's `test_hfi.c` and `test_startup.c`
  remain the authority on the wire format.
- `test_sdm845gpucc.c`: the CX GDSC, the parked `gmu_clk_src` write, FABIA PLL1 and the 500 MHz row.
- `test_sdm845gmusmmu.c`: the geometry checks, the install path, the refusals and the fault decode.

Build entries: `scripts/build-enchilada-gmu.py` archives these sources for the kernel link, and
`scripts/build-adreno650.py` builds the kernel driver archive.