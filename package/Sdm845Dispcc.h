/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 display clock votes -- the gates and the MDP source the panel path stands on.
 *
 * The board device tree now describes the display subsystem (mdss/dsi0/dsi0_phy/dsi0_pll/dispcc in
 * the SoC layer, panel@0 in the board file), so the next thing the payload needs before a framebuffer
 * handover is the clock tree underneath it. Nothing in this port votes any display clock yet: the
 * GPU modules cover GPUCC and the six GPU branches in GCC, and the display path has its own.
 *
 * Two blocks are involved, exactly as Linux has them:
 *   - GCC at 0x00100000: four branches. gcc_disp_gpll0_clk_src (0x52004 bit 18) and
 *     gcc_disp_gpll0_div_clk_src (0x52004 bit 19) are the parents the DISPCC MDP source divides from;
 *     gcc_disp_ahb_clk (0xb00c bit 0) and gcc_disp_axi_clk (0xb024 bit 0) are the bus clocks the
 *     display register window and its AXI traffic need.
 *   - DISPCC at 0x0af00000: six branches and one RCG. ahb (0x4004), axi (0x4008), mdp (0x200c),
 *     mdp_lut (0x201c), rot (0x2014) and vsync (0x2024), plus disp_cc_mdss_mdp_clk_src at cmd_rcgr
 *     0x2088.
 *
 * Values come from Linux v6.6 drivers/clk/qcom/dispcc-sdm845.c and the matching branch definitions in
 * drivers/clk/qcom/gcc-sdm845.c, with the halt semantics from drivers/clk/qcom/clk-branch.c.
 *
 * Why only six of the twenty DISPCC branches: the rest belong to the DSI0 link (pclk0, byte0,
 * byte0_intf, esc0) and to the DisplayPort path. Their parents are the DSI PHY PLLs, which the DSI PHY
 * driver programs and this board code does not, so voting them here would report a clock whose parent
 * is still off. They are left to whoever brings the DSI link up, and that is recorded rather than
 * quietly omitted.
 *
 * The MDP source rows this module offers are the two that divide GPLL0 and therefore need no PLL
 * programming of their own:
 *   - 200 MHz: F(200000000, P_GPLL0_OUT_MAIN, 3) -> hid_div 5, source 4 -> CFG 0x00000405
 *   - 300 MHz: F(300000000, P_GPLL0_OUT_MAIN, 2) -> hid_div 3, source 4 -> CFG 0x00000403
 * The 344 and 430 MHz rows take disp_cc_pll0 (a FABIA PLL at DISPCC 0x0), which this module
 * deliberately does not touch: nothing needs it yet and an unlocked PLL would be a silent fault.
 *
 * Halt rules, as implemented and not simplified:
 *   - BRANCH_HALT / BRANCH_VOTED: poll up to 200 x 1 us until CBCR_CLK_OFF (bit 31) is clear or
 *     CBCR_NOC_FSM_STATUS (bits 30:28) reads FSM_STATUS_ON (2).
 *   - BRANCH_HALT_DELAY (the two DISPCC GPLL0 gates): no status bit exists, delay 10 us.
 *   - Hardware gated mode: gcc_disp_ahb_clk declares hwcg at 0xb00c bit 1; when set, skip the poll.
 * 0x52004 carries two display bits (18 and 19) next to the two GPU bits (15 and 16), so every write
 * here is a read-modify-write of the one bit this branch owns. */
#ifndef SDM845_DISPCC_H
#define SDM845_DISPCC_H
#include <stddef.h>
#include <stdint.h>
#include "Sdm845Gcc.h"
#ifdef __cplusplus
extern "C" {
#endif

/* GCC block offsets (0x00100000 window). */
enum {
    Sdm845DispccGpll0Cfg = 0x52004,   /* gcc_disp_gpll0_clk_src bit 18 + _div bit 19 */
    Sdm845DispccGccAhbCbcr = 0xb00c,  /* also the hwcg register, bit 1 */
    Sdm845DispccGccAxiCbcr = 0xb024,
};

/* DISPCC block offsets (0x0af00000 window). */
enum {
    Sdm845DispccMdpRcgCmd = 0x2088,
    Sdm845DispccMdpRcgCfg = 0x208c,
    Sdm845DispccAhbCbcr = 0x4004,
    Sdm845DispccAxiCbcr = 0x4008,
    Sdm845DispccMdpCbcr = 0x200c,
    Sdm845DispccMdpLutCbcr = 0x201c,
    Sdm845DispccRotCbcr = 0x2014,
    Sdm845DispccVsyncCbcr = 0x2024,
};

#define SDM845_DISPCC_CBCR_ENABLE        0x00000001u
#define SDM845_DISPCC_CBCR_CLK_OFF       0x80000000u
#define SDM845_DISPCC_CBCR_NOC_FSM_MASK  0x70000000u
#define SDM845_DISPCC_CBCR_NOC_FSM_SHIFT 28
#define SDM845_DISPCC_FSM_STATUS_ON      2u

#define SDM845_DISPCC_GPLL0_ENABLE     0x00040000u /* 0x52004 bit 18 */
#define SDM845_DISPCC_GPLL0_DIV_ENABLE 0x00080000u /* 0x52004 bit 19 */
#define SDM845_DISPCC_GCC_AHB_HWCG     0x00000002u /* 0xb00c bit 1 */

#define SDM845_DISPCC_HALT_POLLS    200u
#define SDM845_DISPCC_HALT_DELAY_US 10u

/* RCG register bits, shared with the GPUCC source (clk-rcg2.c). */
#define SDM845_DISPCC_RCG_CMD_UPDATE     0x00000001u
#define SDM845_DISPCC_RCG_CMD_ROOT_EN    0x00000002u
#define SDM845_DISPCC_RCG_CMD_ROOT_OFF   0x80000000u
#define SDM845_DISPCC_RCG_CFG_SRC_SHIFT  8
#define SDM845_DISPCC_RCG_CFG_SRC_MASK   0x00000700u
#define SDM845_DISPCC_RCG_CFG_WRITE_MASK 0x0010371fu
#define SDM845_DISPCC_RCG_SRC_TCXO       0u

/* disp_cc_parent_map_3: TCXO 0, disp_cc_pll0 1, GPLL0_OUT_MAIN 4, GPLL0_OUT_MAIN_DIV 5. */
#define SDM845_DISPCC_RCG_SRC_GPLL0_MAIN 4u

#define SDM845_DISPCC_RCG_POLLS 500u

typedef enum {
    Sdm845DispccGpll0,    /* gcc_disp_gpll0_clk_src      0x52004 bit 18, BRANCH_HALT_DELAY */
    Sdm845DispccGpll0Div, /* gcc_disp_gpll0_div_clk_src  0x52004 bit 19, BRANCH_HALT_DELAY */
    Sdm845DispccGccAhb,   /* gcc_disp_ahb_clk            0xb00c bit 0,  BRANCH_HALT + hwcg bit 1 */
    Sdm845DispccGccAxi,   /* gcc_disp_axi_clk            0xb024 bit 0,  BRANCH_VOTED */
    Sdm845DispccAhb,      /* disp_cc_mdss_ahb_clk        0x4004 bit 0 */
    Sdm845DispccAxi,      /* disp_cc_mdss_axi_clk        0x4008 bit 0 */
    Sdm845DispccMdp,      /* disp_cc_mdss_mdp_clk        0x200c bit 0 */
    Sdm845DispccMdpLut,   /* disp_cc_mdss_mdp_lut_clk    0x201c bit 0 */
    Sdm845DispccRot,      /* disp_cc_mdss_rot_clk        0x2014 bit 0 */
    Sdm845DispccVsync,    /* disp_cc_mdss_vsync_clk      0x2024 bit 0 */
    Sdm845DispccBranchCount
} Sdm845DispccBranch;

typedef enum {
    Sdm845DispccSuccess,
    Sdm845DispccArgument,
    Sdm845DispccIoError,
    Sdm845DispccTimeout,
    Sdm845DispccStateMismatch,
    Sdm845DispccClockNotSupported
} Sdm845DispccStatus;

/* One callback table per block; the shape is the GCC one, so a caller that already bound GCC for the
 * GPU votes can reuse the same callbacks with a different window. */
typedef struct {
    const Sdm845GccIo *gcc;
    const Sdm845GccIo *dispcc;
} Sdm845DispccIo;

typedef struct {
    uint32_t before[Sdm845DispccBranchCount];
    uint32_t after[Sdm845DispccBranchCount];
    uint32_t rcg_cmd;
    uint32_t rcg_cfg_before;
    uint32_t rcg_cfg_after;
    unsigned polls;
    unsigned writes;
    unsigned gpll0_on : 1;
    unsigned gpll0_div_on : 1;
    unsigned gcc_ahb_on : 1;
    unsigned gcc_axi_on : 1;
    unsigned ahb_on : 1;
    unsigned axi_on : 1;
    unsigned mdp_on : 1;
    unsigned mdp_lut_on : 1;
    unsigned rot_on : 1;
    unsigned vsync_on : 1;
    unsigned gcc_ahb_in_hwcg : 1;
    unsigned rcg_programmed : 1;
    unsigned all_on : 1;
} Sdm845DispccResult;

/* Read-only snapshot of the ten branches. No writes, no waits. */
Sdm845DispccStatus Sdm845DispccProbe(const Sdm845DispccIo *io, Sdm845DispccResult *result);

/* Program disp_cc_mdss_mdp_clk_src to a GPLL0 row (200 or 300 MHz) through the shared-RCG sequence:
 * force the root on, write CFG, pulse CMD_UPDATE, poll it clear, release the root, read back. A
 * read-back that does not carry the written CFG is a StateMismatch, not a warning. Idempotent: a CFG
 * that already matches causes no write. */
Sdm845DispccStatus Sdm845DispccProgramMdpClock(const Sdm845DispccIo *io, Sdm845DispccResult *result,
                                               uint32_t hz);

/* The whole display bring-up: the four GCC branches (parents first), then the MDP source at 200 MHz,
 * then the six DISPCC branches. A branch that never reports halt-clear (and is not hardware gated) is
 * a Timeout, because the caller must not hand a framebuffer over on top of a dead clock. */
Sdm845DispccStatus Sdm845DispccEnableDisplay(const Sdm845DispccIo *io, Sdm845DispccResult *result);

#ifdef __cplusplus
}
#endif
#endif
