# package/

Board-level GPU power and GMU cold-start code.

`Sdm845Gmu.c` / `Sdm845Gmu.h` are the SDM845 / Adreno 630 port: a line-for-line
derivation of `A650Gmu.c` / `A650Gmu.h` (kept verbatim as the reference) with the
board constants changed — chip id `0x06030001`, the a630 RSC sequencer microcode,
and the SDM845 windows (GMU core `0x0506a000+0x30000`, RSCC at `+0x23000`, PDC
`0x0b280000+0x10000`). `SDM845-GMU-PORT.md` lists every difference, what the
caller must supply, and what is still missing (OPP tables, GPUCC clock tree,
SMMU context, host test).

`GpuPowerBoard.h` is the Sheng board's power/clock policy header and documents
the two hard constraints:

1. Reading a block whose clock or rail is off can hang the bus instead of
   failing.
2. The GMU blocks (core, RSCC, CX_MISC) are readable only when CX is on and
   both the GPUCC AHB clock and `gpu_cc_cx_gmu_clk` run.

`Sdm845Gpucc.c` implements the CX GDSC and GPUCC branch half of the clock tree with a host test
(`test_sdm845gpucc.c`). Still required: PLL1 and the `gmu_clk_src` divider, the SDM845 GPU/GMU OPP
tables, and the GMU SMMU context programming.
