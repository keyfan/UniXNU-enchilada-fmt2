/*
 * ShengGmuClockSource.h -- the two clock-controller windows this board's GPU needs before its first
 * GMU register write.
 *
 * Unlike SHENG_GMU_COMMAND_DB_BASE, these two are MEASURED, not inferred: the SoC device tree
 * describes both nodes and the live FDT agrees with it.
 *
 *     gcc:    clock-controller@100000  { reg = <0x0 0x00100000 0x0 0x1f0000>; }
 *     gpucc:  clock-controller@5090000 { reg = <0x0 0x05090000 0x0 0x9000>;   }
 *
 * (oneplus6-ios/work/UniXNU-sdm845-common/dts/sdm845.dtsi, the two nodes whose comments point at
 * package/Sdm845Gcc.c and package/Sdm845Gpucc.c as "the mechanism, not the description" -- these
 * constants are how the mechanism reaches the windows.)
 *
 * Why the driver maps them itself instead of resolving the nodes: this board has no clock-controller
 * service published, and adding one is a separate unit. The command DB already sets the precedent of a
 * physical range mapped with IODeviceMemory::withRange, and the sizes here are the DTS's own, so the
 * mapping cannot describe a window the tree does not.
 *
 * The sizes are also the minimum the two board modules need: the highest GCC register
 * package/Sdm845Gcc.c touches is 0x71018 (inside 0x1f0000) and the highest GPUCC register
 * package/Sdm845Gpucc.c touches is 0x1540 (inside 0x9000). scripts/check-gmu-clock-order.py holds
 * those three facts together so a moved register cannot silently leave the window.
 */
#ifndef SHENG_GMU_CLOCK_SOURCE_H
#define SHENG_GMU_CLOCK_SOURCE_H

/* The kernel clock controller: six GPU branches, GPLL0 and GPLL0_DIV included. */
#define SHENG_GMU_GCC_BASE 0x00100000u
#define SHENG_GMU_GCC_BYTES 0x001F0000u

/* The GPU clock controller: the CX GDSC, gmu_clk_src, and the two GMU branches. */
#define SHENG_GMU_GPUCC_BASE 0x05090000u
#define SHENG_GMU_GPUCC_BYTES 0x00009000u

#endif
