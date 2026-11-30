/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Sdm845UfsPower.h - the GCC side of the UFS controller.
 *
 * The device tree names nine clocks on ufshc and two on ufsphy, and nothing in
 * this port voted any of them: the controller's first register access would
 * land on a gated AHB branch. This module enables the branches whose halt bit
 * the GCC can report, in the order Linux's gcc-sdm845 clock driver describes.
 *
 * The offsets are the driver's own (drivers/clk/qcom/gcc-sdm845.c, v6.6):
 *   gcc_ufs_phy_ahb_clk        halt_reg 0x77010, enable bit 0, BRANCH_HALT
 *   gcc_ufs_phy_axi_clk        halt_reg 0x7700c, enable bit 0, BRANCH_HALT
 *   gcc_aggre_ufs_phy_axi_clk  halt_reg 0x82024, enable bit 0, BRANCH_HALT
 *   gcc_ufs_phy_unipro_core_clk halt_reg 0x77054, enable bit 0, BRANCH_HALT
 *   gcc_ufs_phy_ice_core_clk   halt_reg 0x77058, enable bit 0, BRANCH_HALT
 *   gcc_ufs_mem_clkref_clk     halt_reg 0x8c000, enable bit 0, BRANCH_HALT
 *   gcc_ufs_phy_phy_aux_clk    halt_reg 0x7708c, enable bit 0, BRANCH_HALT
 * and the UFS PHY power domain's GDSCR at 0x77004 (PWR_ON bit 31, SW_COLLAPSE
 * bit 0), the same layout as every other SDM845 GDSCR.
 *
 * Three more gates exist and are deliberately NOT voted here: the TX symbol-0
 * (0x77014), RX symbol-0 (0x77018) and RX symbol-1 (0x770a8) clocks are
 * BRANCH_HALT_SKIP in the driver -- there is no halt bit to wait on -- and the
 * QMP PHY starts the lane that needs them, so the PHY driver owns them. Voting
 * them from here would claim a hand-off this module cannot verify.
 *
 * The controller also has a block reset, gcc_ufs_phy_bcr at 0x77000, bit 0.
 * The reset controller's assert sets that bit and its deassert clears it
 * (drivers/clk/qcom/reset.c); nothing in this port deasserted it, so the first
 * register read could land on a block held in reset. The deassert is done here,
 * after the AHB branch reports on, and read back so a reset that did not take
 * is reported rather than assumed.
 */
#ifndef SDM845_UFS_POWER_H
#define SDM845_UFS_POWER_H

#include <stdint.h>

#define SDM845_UFS_GDSCR 0x00077004u
#define SDM845_UFS_AHB_BRANCH 0x00077010u
#define SDM845_UFS_AXI_BRANCH 0x0007700cu
#define SDM845_UFS_AGGRE_AXI_BRANCH 0x00082024u
#define SDM845_UFS_UNIPRO_BRANCH 0x00077054u
#define SDM845_UFS_ICE_BRANCH 0x00077058u
#define SDM845_UFS_CLKREF_BRANCH 0x0008c000u
#define SDM845_UFS_PHY_AUX_BRANCH 0x0007708cu
#define SDM845_UFS_BCR 0x00077000u
#define SDM845_UFS_BCR_BIT 1u
#define SDM845_UFS_TX_SYMBOL_BRANCH 0x00077014u
#define SDM845_UFS_RX_SYMBOL0_BRANCH 0x00077018u
#define SDM845_UFS_RX_SYMBOL1_BRANCH 0x000770a8u
#define SDM845_UFS_GCC_BYTES 0x0008c004u
#define SDM845_UFS_GDSCR_PWR_ON 0x80000000u
#define SDM845_UFS_GDSCR_SW_COLLAPSE 1u
#define SDM845_UFS_BRANCH_ENABLE 1u
#define SDM845_UFS_BRANCH_CLK_OFF 0x80000000u
#define SDM845_UFS_HALT_POLLS 200u
#define SDM845_UFS_HALT_DELAY_US 10u

typedef enum {
    Sdm845UfsBranchAhb = 0,
    Sdm845UfsBranchAxi,
    Sdm845UfsBranchAggreAxi,
    Sdm845UfsBranchUnipro,
    Sdm845UfsBranchIce,
    Sdm845UfsBranchClkref,
    Sdm845UfsBranchPhyAux,
    Sdm845UfsBranchCount
} Sdm845UfsBranch;

typedef enum {
    Sdm845UfsPowerSuccess = 0,
    Sdm845UfsPowerArgument,
    Sdm845UfsPowerIoError,
    Sdm845UfsPowerTimeout,
    Sdm845UfsPowerStateMismatch
} Sdm845UfsPowerStatus;

typedef struct {
    void *cookie;
    int (*read32)(void *cookie, uint32_t address, uint32_t *value);
    int (*write32)(void *cookie, uint32_t address, uint32_t value);
    void (*barrier)(void *cookie);
    int (*wait_us)(void *cookie, unsigned microseconds);
} Sdm845UfsPowerIo;

typedef struct {
    uint32_t gdscr_before;
    uint32_t gdscr_after;
    uint32_t bcr_before;
    uint32_t bcr_after;
    uint32_t before[Sdm845UfsBranchCount];
    uint32_t after[Sdm845UfsBranchCount];
    unsigned polls;
    unsigned writes;
    unsigned gdsc_on : 1;
    unsigned ahb_on : 1;
    unsigned axi_on : 1;
    unsigned aggre_axi_on : 1;
    unsigned unipro_on : 1;
    unsigned ice_on : 1;
    unsigned clkref_on : 1;
    unsigned phy_aux_on : 1;
    unsigned bcr_deasserted : 1;
    unsigned all_on : 1;
} Sdm845UfsPowerResult;

/* Enables the UFS PHY power domain and the seven halt-reporting branches.
 * Idempotent: a branch already enabled with its clock reporting on is left
 * alone, so a second call after a failed later stage finishes the job. */
Sdm845UfsPowerStatus Sdm845UfsPowerUp(const Sdm845UfsPowerIo *io,
                                     Sdm845UfsPowerResult *result);

const char *Sdm845UfsPowerBranchName(unsigned branch);

#endif
