/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 GPUCC clock and CX power bring-up, the step the GMU cold start requires before it may touch
 * a single GMU register. Values come from Linux v6.6 drivers/clk/qcom/gpucc-sdm845.c and
 * drivers/clk/qcom/clk-rcg2.c, and the FABIA PLL register map from drivers/clk/qcom/clk-alpha-pll.c
 * (v6.12, lines 119-130); some were measured on this board by the format-1 probe (R346/R358/R370).
 * Register offsets are dword offsets into the GPUCC block at 0x05090000 (size 0x9000).
 *
 * Ordering matters and is not negotiable:
 *   1. CX GDSC on: clear GPU_CX_GDSCR.SW_COLLAPSE (0x106c bit 0), poll GPU_CX_GDSCR.PWR_ON
 *      (bit 31); the hardware handshake lives at GDS_HW_CTRL 0x1540 bit 31.
 *   2. gmu_clk_src (0x1120) to the 200 MHz row. Linux never leaves this RCG on TCXO: a6xx_gmu_resume()
 *      calls clk_set_rate(gmu->core_clk, 200000000) before clk_bulk_prepare_enable(), and the firmware
 *      times its boot handshake against that clock. The divider encoding is not guessed: clk-rcg2.c
 *      F(f, s, h, m, n) stores pre_div = 2*h-1 and calc_rate() computes rate = parent*2/(pre_div+1),
 *      so 1.5 -> field 2 against the 300 MHz GPLL0_OUT_MAIN_DIV parent, i.e. CFG 0x0602. The write is
 *      wrapped in the upstream shared-RCG sequence (CMD_ROOT_EN, CFG, CMD_UPDATE poll, release).
 *   3. gpu_cc_cx_gmu_clk (0x1098): the wake/sleep fields (mask 0xff0, value 0xff0) must be written
 *      WHILE THE BRANCH IS DISABLED. R350 key 393 OR-ed 0x00000f0f into a running branch and the
 *      machine died -- that value also hits the enable and reserved low bits. R351 was built to test
 *      the upstream order but never ran. This module implements the upstream order: fields first,
 *      then enable bit 0.
 *   4. gpu_cc_cxo_clk (0x109c): enable bit 0, poll halt.
 *
 * Everything is read back and reported, so a board that is already partly configured is visible
 * rather than silently overwritten: an already-200 MHz RCG or an already-running PLL1 is reported,
 * not rewritten. */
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
    /* gpu_cc_pll1 sits at offset 0x100; FABIA relative offsets from clk-alpha-pll.c:119-130. */
    Sdm845GpuccPll1Mode = 0x100,
    Sdm845GpuccPll1L = 0x104,
    Sdm845GpuccPll1UserCtl = 0x10c,
    Sdm845GpuccPll1UserCtlU = 0x110,
    Sdm845GpuccPll1ConfigCtl = 0x114,
    Sdm845GpuccPll1TestCtl = 0x11c,
    Sdm845GpuccPll1Status = 0x124,
    Sdm845GpuccPll1OpMode = 0x12c,
    Sdm845GpuccPll1Frac = 0x138,
    Sdm845GpuccGxGdscr = 0x100c,
    Sdm845GpuccGxStatus = 0x1010,
};

/* GPU_CX_GDSCR / GDS_HW_CTRL: measured on this board (R346/R358). */
#define SDM845_GPUCC_CX_SW_COLLAPSE 0x00000001u
#define SDM845_GPUCC_GDSC_PWR_ON    0x80000000u

/* gpu_cc_cx_gmu_clk / gpu_cc_cxo_clk CBCR: bit 0 is CLK_ENABLE, bits 4..11 are wake/sleep. */
#define SDM845_GPUCC_CBCR_ENABLE    0x00000001u
#define SDM845_GPUCC_CBCR_WAKE_SLEEP 0x00000ff0u
#define SDM845_GPUCC_CBCR_WAKE_SLEEP_MASK 0x00000ff0u

/* gmu_clk_src RCG (clk-rcg2.c: CMD_REG 0x0, CFG_REG 0x4, hid_width = 5, mnd_width = 0). */
#define SDM845_GPUCC_RCG_CMD_UPDATE  0x00000001u
#define SDM845_GPUCC_RCG_CMD_ROOT_EN 0x00000002u
#define SDM845_GPUCC_RCG_CMD_ROOT_OFF 0x80000000u
#define SDM845_GPUCC_RCG_CFG_DIV_MASK 0x0000001fu
#define SDM845_GPUCC_RCG_CFG_SRC_SHIFT 8
#define SDM845_GPUCC_RCG_CFG_SRC_MASK 0x00000700u
#define SDM845_GPUCC_RCG_CFG_MODE_MASK 0x00003000u
#define SDM845_GPUCC_RCG_CFG_HW_CTRL 0x00100000u
#define SDM845_GPUCC_RCG_CFG_WRITE_MASK 0x0010371fu  /* DIV | SRC | MODE | HW_CLK_CTRL */
#define SDM845_GPUCC_RCG_SRC_TCXO   0u
#define SDM845_GPUCC_RCG_SRC_PLL1   3u
#define SDM845_GPUCC_RCG_SRC_GPLL0D 6u

/* Frequency rows of gpu_cc_gmu_clk_src (gpucc-sdm845.c), as full CFG words. */
#define SDM845_GPUCC_GMU_CFG_19P2MHZ 0x00000001u  /* TCXO,      div field 1 */
#define SDM845_GPUCC_GMU_CFG_200MHZ  0x00000602u  /* GPLL0_DIV, div field 2 (1.5) */
#define SDM845_GPUCC_GMU_CFG_500MHZ  0x00000301u  /* PLL1,      div field 1 */

/* gpu_cc_pll1: linux,alpha-fabia-v2. L/alpha from gpucc-sdm845.c gpu_cc_pll1_config; 0xaab/2^24
 * gives 499.2 MHz from the 19.2 MHz TCXO, which is the "500 MHz" OPP in the Linux table. */
#define SDM845_GPUCC_PLL1_L         0x0000001au
#define SDM845_GPUCC_PLL1_ALPHA     0x00000aabu

/* PLL_MODE bits (clk-alpha-pll.h) and PLL_OPMODE values. Lock lives in MODE bit 31, not STATUS --
 * alpha_pll_fabia_enable() waits on PLL_LOCK_DET via wait_for_pll_enable_lock(). */
#define SDM845_GPUCC_PLL_MODE_OUTCTRL       0x00000001u
#define SDM845_GPUCC_PLL_MODE_BYPASSNL      0x00000002u
#define SDM845_GPUCC_PLL_MODE_RESET_N       0x00000004u
#define SDM845_GPUCC_PLL_MODE_VOTE_FSM_ENA  0x00100000u
#define SDM845_GPUCC_PLL_MODE_UPDATE_BYPASS 0x00800000u
#define SDM845_GPUCC_PLL_MODE_ACTIVE        0x40000000u
#define SDM845_GPUCC_PLL_MODE_LOCK_DET      0x80000000u
#define SDM845_GPUCC_PLL_USER_CTL_OUT_MASK  0x00000007u
#define SDM845_GPUCC_PLL_OPMODE_STANDBY     0u
#define SDM845_GPUCC_PLL_OPMODE_RUN         1u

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
    uint32_t pll_mode, pll_l, pll_frac, pll_user_ctl, pll_status;
    uint32_t gx_gdscr, gx_status;
    unsigned polls;
    unsigned cx_on : 1;
    unsigned gmu_branch_on : 1;
    unsigned cxo_branch_on : 1;
    unsigned pll1_locked : 1;
    unsigned pll1_configured : 1;
    unsigned rcg_programmed : 1;
    unsigned rcg_on_known_source : 1;
} Sdm845GpuccResult;

/* Snapshot without changing anything. */
Sdm845GpuccStatus Sdm845GpuccProbe(const Sdm845GpuccIo *io, Sdm845GpuccResult *result);

/* Program gpu_cc_pll1 to L=0x1a/alpha=0xaab and bring it out of reset into RUN + OUTCTRL. Used only
 * by the 500 MHz gmu_clk_src row; the GMU cold start runs at 200 MHz off GPLL0_DIV and does not need
 * it. An already running PLL is reported, not reprogrammed. VOTE_FSM mode is refused (the board
 * never enables the PLL vote FSM). */
Sdm845GpuccStatus Sdm845GpuccConfigurePll1(const Sdm845GpuccIo *io, Sdm845GpuccResult *result);

/* Set gmu_clk_src to one of its three table rows (19.2 MHz, 200 MHz, 500 MHz) through the upstream
 * shared-RCG sequence, then verify the read-back CFG. 500 MHz requires pll1_locked in *result.
 * Idempotent: a CFG already equal to the row causes no register writes. */
Sdm845GpuccStatus Sdm845GpuccProgramGmuClock(const Sdm845GpuccIo *io, Sdm845GpuccResult *result,
                                             uint32_t hz);

/* The full ordered bring-up: CX GDSC, gmu_clk_src = 200 MHz, then the two GPUCC branches in the
 * upstream order, then a read-back of the clock tree. Idempotent: an already-on domain, branch or
 * clock is reported, not rewritten. */
Sdm845GpuccStatus Sdm845GpuccBringUp(const Sdm845GpuccIo *io, Sdm845GpuccResult *result);

#ifdef __cplusplus
}
#endif
#endif