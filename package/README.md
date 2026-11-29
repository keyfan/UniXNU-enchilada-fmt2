# package/

Board-level GPU power and GMU cold-start code.

`A650Gmu.c` / `A650Gmu.h` are seeded verbatim from `FFT-infra/UniXNU-alioth`
(`package/pipa/A650Gmu.c`, `A650Gmu.h`) as the reference implementation; they
are not yet adapted to this board. `GpuPowerBoard.h` is the Sheng board's
power/clock policy header and documents the two hard constraints:

1. Reading a block whose clock or rail is off can hang the bus instead of
   failing.
2. The GMU blocks (core, RSCC, CX_MISC) are readable only when CX is on and
   both the GPUCC AHB clock and `gpu_cc_cx_gmu_clk` run.

Adaptation still required: SDM845 clock tree (PLL1, `gpu_cc_gmu_clk_src`
220 MHz, `hub_clk_src` 200 MHz, CXO_AON/DEMET), the 19-entry RSCC/PDC setup
table from `a6xx_gmu.c`, and the A630 firmware/HFI naming in place of A650.
