/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 GCC GPU clock votes -- the parent gates the GPUCC clock tree stands on.
 *
 * Sdm845GpuccProgramGmuClock() programs gmu_clk_src to the 200 MHz row, whose parent is
 * GPLL0_OUT_MAIN_DIV. That parent is not free: on SDM845 it reaches GPUCC only through two GCC
 * branches, gcc_gpu_gpll0_clk_src (0x52004 bit 15) and gcc_gpu_gpll0_div_clk_src (0x52004 bit 16).
 * Linux enables them implicitly, because the clock framework prepares and enables a parent when the
 * child is enabled; a bare-metal port has to vote them itself or the RCG is fed by a gated branch and
 * the GMU boot handshake runs against a dead clock.
 *
 * The other four branches are the GMU's own AHB and interconnect clocks. Linux lists them in the gmu
 * node's clock-names as "axi" (gcc_ddrss_gpu_axi_clk) and "memnoc" (gcc_gpu_memnoc_gfx_clk), and keeps
 * gcc_gpu_cfg_ahb_clk and gcc_gpu_snoc_dvm_gfx_clk on because the GPU register window is unreachable
 * without them. The format-1 probe measured all four already enabled by the bootloader on this board
 * (R358), so this module is a no-op there and only a repair path on a cold or reset board -- but a
 * cold-start port must not assume a bootloader.
 *
 * Values come from Linux v6.6 drivers/clk/qcom/gcc-sdm845.c (lines 1431, 1573, 1589, 1605, 1634, 1647)
 * and the halt semantics from drivers/clk/qcom/clk-branch.c (clk_branch2_check_halt, clk_branch_wait).
 * Offsets are byte offsets into the GCC block at 0x00100000 (size 0x1f0000).
 *
 * Halt rules, as implemented here and not simplified:
 *   - BRANCH_HALT / BRANCH_VOTED (clk_branch2_ops): poll up to 200 x 1 us until CBCR_CLK_OFF (bit 31)
 *     is clear or CBCR_NOC_FSM_STATUS (bits 30:28) reads FSM_STATUS_ON (2). A VOTED branch still polls
 *     on enable; only disable skips the poll.
 *   - BRANCH_HALT_DELAY (the two GPLL0 gates): no status bit exists. Delay 10 us and move on.
 *   - Hardware gated mode: when a branch declares hwcg_reg/hwcg_bit and that bit is set, the poll is
 *     skipped entirely (gcc_gpu_cfg_ahb_clk, 0x71004 bit 1).
 * Every branch is a read-modify-write of its own enable bit: 0x52004 holds two bits, so a blind write
 * would clear the neighbour. */
#ifndef SDM845_GCC_H
#define SDM845_GCC_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    Sdm845GccGpll0Cfg = 0x52004,      /* gcc_gpu_gpll0_clk_src + gcc_gpu_gpll0_div_clk_src */
    Sdm845GccGpuCfgAhbCbcr = 0x71004, /* also the hwcg register, bit 1 */
    Sdm845GccGpuMemnocCbcr = 0x7100c,
    Sdm845GccGpuSnocDvmCbcr = 0x71018,
    Sdm845GccDdrssGpuAxiCbcr = 0x44038,
};

#define SDM845_GCC_CBCR_ENABLE        0x00000001u
#define SDM845_GCC_CBCR_CLK_OFF       0x80000000u
#define SDM845_GCC_CBCR_NOC_FSM_MASK  0x70000000u
#define SDM845_GCC_CBCR_NOC_FSM_SHIFT 28
#define SDM845_GCC_FSM_STATUS_ON      2u

#define SDM845_GCC_GPLL0_ENABLE       0x00008000u  /* 0x52004 bit 15 */
#define SDM845_GCC_GPLL0_DIV_ENABLE   0x00010000u  /* 0x52004 bit 16 */
#define SDM845_GCC_CFG_AHB_HWCG       0x00000002u  /* 0x71004 bit 1 */

#define SDM845_GCC_HALT_POLLS         200u
#define SDM845_GCC_HALT_DELAY_US      10u

typedef enum {
    Sdm845GccGpll0,      /* gcc_gpu_gpll0_clk_src       0x52004 bit 15, BRANCH_HALT_DELAY */
    Sdm845GccGpll0Div,   /* gcc_gpu_gpll0_div_clk_src   0x52004 bit 16, BRANCH_HALT_DELAY */
    Sdm845GccCfgAhb,     /* gcc_gpu_cfg_ahb_clk         0x71004 bit 0,  BRANCH_HALT + hwcg bit 1 */
    Sdm845GccSnocDvm,    /* gcc_gpu_snoc_dvm_gfx_clk    0x71018 bit 0,  BRANCH_HALT */
    Sdm845GccMemnoc,     /* gcc_gpu_memnoc_gfx_clk      0x7100c bit 0,  BRANCH_VOTED */
    Sdm845GccDdrssAxi,   /* gcc_ddrss_gpu_axi_clk       0x44038 bit 0,  BRANCH_VOTED */
    Sdm845GccBranchCount
} Sdm845GccBranch;

typedef enum {
    Sdm845GccSuccess, Sdm845GccArgument, Sdm845GccIoError, Sdm845GccTimeout, Sdm845GccStateMismatch
} Sdm845GccStatus;

typedef struct {
    void *cookie;
    int (*read32)(void *cookie, size_t byte_offset, uint32_t *value);
    int (*write32)(void *cookie, size_t byte_offset, uint32_t value);
    int (*barrier)(void *cookie);
    int (*wait_us)(void *cookie, unsigned microseconds);
} Sdm845GccIo;

typedef struct {
    uint32_t before[Sdm845GccBranchCount];
    uint32_t after[Sdm845GccBranchCount];
    unsigned polls;
    unsigned writes;
    unsigned gpll0_on : 1;
    unsigned gpll0_div_on : 1;
    unsigned cfg_ahb_on : 1;
    unsigned snoc_dvm_on : 1;
    unsigned memnoc_on : 1;
    unsigned ddrss_axi_on : 1;
    unsigned cfg_ahb_in_hwcg : 1;
    unsigned all_on : 1;
} Sdm845GccResult;

/* Read-only snapshot of the six GPU branches. */
Sdm845GccStatus Sdm845GccProbeGpu(const Sdm845GccIo *io, Sdm845GccResult *result);

/* Vote all six branches on, in parent-before-child order: the two GPLL0 gates, then cfg_ahb,
 * snoc_dvm, memnoc and ddrss_axi. Idempotent: a branch that already has its enable bit set causes no
 * write. A branch that never reports halt-clear (and is not hardware gated) is a Timeout, not a
 * warning: the caller must not program GPUCC on top of it. */
Sdm845GccStatus Sdm845GccEnableGpu(const Sdm845GccIo *io, Sdm845GccResult *result);

#ifdef __cplusplus
}
#endif
#endif
