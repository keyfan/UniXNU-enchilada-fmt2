/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 GPUCC clock and CX power bring-up, the step the GMU cold start requires before it may touch
 * a single GMU register. Values come from Linux v6.6 drivers/clk/qcom/gpucc-sdm845.c and were partly
 * measured on this board by the format-1 probe (R346/R358/R370). Register offsets are dword offsets
 * into the GPUCC block at 0x05090000 (size 0x9000).
 *
 * Ordering matters and is not negotiable:
 *   1. CX GDSC on: clear GPU_CX_GDSCR.SW_COLLAPSE (0x106c bit 0), poll GPU_CX_GDSCR.PWR_ON
 *      (bit 31); the hardware handshake lives at GDS_HW_CTRL 0x1540 bit 31.
 *   2. gpu_cc_cx_gmu_clk (0x1098): the wake/sleep fields (mask 0xff0, value 0xff0) must be written
 *      WHILE THE BRANCH IS DISABLED. R350 key 393 OR-ed 0x00000f0f into a running branch and the
 *      machine died -- that value also hits the enable and reserved low bits. R351 was built to test
 *      the upstream order but never ran. This module implements the upstream order: fields first,
 *      then enable bit 0.
 *   3. gpu_cc_cxo_clk (0x109c): enable bit 0, poll halt.
 *   4. gmu_clk_src (0x1120): read back first. If it already selects GPU_CC_PLL1 (3) or GPLL0_DIV (6)
 *      and is running, leave it alone; only when it still sits on TCXO do we report that. The RCG
 *      divider encoding is deliberately not guessed here.
 *
 * Everything is read back and reported, so a board that is already partly configured is visible
 * rather than silently overwritten. */
#ifndef SDM845_GPUCC_H
#define SDM845_GPUCC_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    Sdm845GpuccCxGdscr = 0x106c,
    Sdm845GpuccCxStatus = 0x1540,
    Sdm845GpuccCxGmuCbcr = 0x1098,
    Sdm845GpuccCxoCbcr = 0x109c,
    Sdm845GpuccGmuRcgCmd = 0x1120,
    Sdm845GpuccGmuRcgCfg = 0x1124,
    Sdm845GpuccGmuRcgM = 0x1128,
    Sdm845GpuccGmuRcgN = 0x112c,
    Sdm845GpuccGmuRcgD = 0x1130,
    Sdm845GpuccPll1L = 0x104,
    Sdm845GpuccPll1Alpha = 0x108,
    Sdm845GpuccPll1UserCtl = 0x110,
    Sdm845GpuccPll1Status = 0x11c,
    Sdm845GpuccGxGdscr = 0x100c,
    Sdm845GpuccGxStatus = 0x1010,
};

#define SDM845_GPUCC_CX_SW_COLLAPSE 0x00000001u
#define SDM845_GPUCC_GDSC_PWR_ON    0x80000000u
#define SDM845_GPUCC_CBCR_ENABLE    0x00000001u
#define SDM845_GPUCC_CBCR_WAKE_SLEEP 0x00000ff0u
#define SDM845_GPUCC_CBCR_WAKE_SLEEP_MASK 0x00000ff0u
#define SDM845_GPUCC_RCG_SRC_MASK   0x00000007u   /* CFG_RCGR.SRC is bits 0..2 */
#define SDM845_GPUCC_RCG_SRC_TCXO   0u
#define SDM845_GPUCC_RCG_SRC_PLL1   3u
#define SDM845_GPUCC_RCG_SRC_GPLL0D 6u
#define SDM845_GPUCC_PLL1_L         0x0000001au
#define SDM845_GPUCC_PLL1_ALPHA     0x00000aabu

typedef enum {
    Sdm845GpuccSuccess, Sdm845GpuccArgument, Sdm845GpuccIoError, Sdm845GpuccTimeout,
    Sdm845GpuccStateMismatch, Sdm845GpuccClockNotLocked
} Sdm845GpuccStatus;

typedef struct {
    void *cookie;
    int (*read32)(void *cookie, size_t byte_offset, uint32_t *value);
    int (*write32)(void *cookie, size_t byte_offset, uint32_t value);
    int (*barrier)(void *cookie);
    int (*wait_us)(void *cookie, unsigned microseconds);
} Sdm845GpuccIo;

typedef struct {
    uint32_t cx_gdscr_before, cx_gdscr_after, cx_status;
    uint32_t cbcr_gmu_before, cbcr_gmu_after, cbcr_cxo_after;
    uint32_t rcg_cmd, rcg_cfg_before, rcg_cfg_after, rcg_m, rcg_n, rcg_d;
    uint32_t pll_l, pll_alpha, pll_user_ctl, pll_status;
    uint32_t gx_gdscr, gx_status;
    unsigned polls;
    unsigned cx_on : 1;
    unsigned gmu_branch_on : 1;
    unsigned cxo_branch_on : 1;
    unsigned pll1_locked : 1;
    unsigned rcg_on_known_source : 1;
} Sdm845GpuccResult;

/* Snapshot without changing anything. */
Sdm845GpuccStatus Sdm845GpuccProbe(const Sdm845GpuccIo *io, Sdm845GpuccResult *result);

/* The full ordered bring-up: CX GDSC, then the two GPUCC branches in the upstream order, then a
 * gmu_clk_src check. Idempotent: an already-on domain or branch is reported, not rewritten. */
Sdm845GpuccStatus Sdm845GpuccBringUp(const Sdm845GpuccIo *io, Sdm845GpuccResult *result);

#ifdef __cplusplus
}
#endif
#endif
