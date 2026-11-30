/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Sdm845UfsPower.c - bring the UFS controller's GCC branches up. */
#include "Sdm845UfsPower.h"

static const struct {
    const char *name;
    uint32_t offset;
} kBranch[Sdm845UfsBranchCount] = {
    {"ahb", SDM845_UFS_AHB_BRANCH},
    {"axi", SDM845_UFS_AXI_BRANCH},
    {"aggre-axi", SDM845_UFS_AGGRE_AXI_BRANCH},
    {"unipro", SDM845_UFS_UNIPRO_BRANCH},
    {"ice", SDM845_UFS_ICE_BRANCH},
    {"clkref", SDM845_UFS_CLKREF_BRANCH},
    {"phy-aux", SDM845_UFS_PHY_AUX_BRANCH},
};

static int io_ready(const Sdm845UfsPowerIo *io)
{
    return io && io->read32 && io->write32 && io->barrier && io->wait_us;
}

static Sdm845UfsPowerStatus read_reg(const Sdm845UfsPowerIo *io, uint32_t offset,
                                     uint32_t *value)
{
    if (io->read32(io->cookie, offset, value)) return Sdm845UfsPowerIoError;
    return Sdm845UfsPowerSuccess;
}

static Sdm845UfsPowerStatus write_reg(const Sdm845UfsPowerIo *io, uint32_t offset,
                                      uint32_t value, Sdm845UfsPowerResult *result)
{
    if (io->write32(io->cookie, offset, value)) return Sdm845UfsPowerIoError;
    result->writes++;
    return Sdm845UfsPowerSuccess;
}

/* Polls a branch's halt bit until the clock reports on. A branch that is
 * already enabled and reporting on costs one read and no write. */
static Sdm845UfsPowerStatus enable_branch(const Sdm845UfsPowerIo *io,
                                          unsigned index,
                                          Sdm845UfsPowerResult *result,
                                          unsigned *on)
{
    const uint32_t offset = kBranch[index].offset;
    uint32_t value = 0;
    Sdm845UfsPowerStatus status = read_reg(io, offset, &value);
    if (status) return status;
    result->before[index] = value;
    if ((value & SDM845_UFS_BRANCH_ENABLE) == 0u) {
        status = write_reg(io, offset, value | SDM845_UFS_BRANCH_ENABLE, result);
        if (status) return status;
        io->barrier(io->cookie);
    }
    for (unsigned poll = 0; poll < SDM845_UFS_HALT_POLLS; ++poll) {
        status = read_reg(io, offset, &value);
        if (status) return status;
        result->polls++;
        if ((value & SDM845_UFS_BRANCH_CLK_OFF) == 0u) {
            result->after[index] = value;
            *on = 1;
            return Sdm845UfsPowerSuccess;
        }
        if (io->wait_us(io->cookie, SDM845_UFS_HALT_DELAY_US))
            return Sdm845UfsPowerIoError;
    }
    result->after[index] = value;
    return Sdm845UfsPowerTimeout;
}

/* Records a branch's state as soon as it is known, so a timeout on a later
 * branch still reports every branch that did come up. */
static void record_branch(Sdm845UfsPowerResult *result, unsigned index, unsigned on)
{
    switch (index) {
    case Sdm845UfsBranchAhb: result->ahb_on = on; break;
    case Sdm845UfsBranchAxi: result->axi_on = on; break;
    case Sdm845UfsBranchAggreAxi: result->aggre_axi_on = on; break;
    case Sdm845UfsBranchUnipro: result->unipro_on = on; break;
    case Sdm845UfsBranchIce: result->ice_on = on; break;
    case Sdm845UfsBranchClkref: result->clkref_on = on; break;
    case Sdm845UfsBranchPhyAux: result->phy_aux_on = on; break;
    default: break;
    }
}

/* The controller's block reset: qcom_reset_assert sets bit 0 and deassert
 * clears it (drivers/clk/qcom/reset.c). The deassert runs after the AHB branch
 * reports on, and the read-back makes a reset that did not take an error
 * rather than an assumption. */
static Sdm845UfsPowerStatus deassert_reset(const Sdm845UfsPowerIo *io,
                                           Sdm845UfsPowerResult *result)
{
    uint32_t value = 0;
    Sdm845UfsPowerStatus status = read_reg(io, SDM845_UFS_BCR, &value);
    if (status) return status;
    result->bcr_before = value;
    if (value & SDM845_UFS_BCR_BIT) {
        status = write_reg(io, SDM845_UFS_BCR, value & ~SDM845_UFS_BCR_BIT, result);
        if (status) return status;
        io->barrier(io->cookie);
    }
    status = read_reg(io, SDM845_UFS_BCR, &result->bcr_after);
    if (status) return status;
    if (result->bcr_after & SDM845_UFS_BCR_BIT) return Sdm845UfsPowerStateMismatch;
    result->bcr_deasserted = 1;
    return Sdm845UfsPowerSuccess;
}

Sdm845UfsPowerStatus Sdm845UfsPowerUp(const Sdm845UfsPowerIo *io,
                                      Sdm845UfsPowerResult *result)
{
    if (!io_ready(io) || !result) return Sdm845UfsPowerArgument;
    *result = (Sdm845UfsPowerResult){0};

    Sdm845UfsPowerStatus status = read_reg(io, SDM845_UFS_GDSCR, &result->gdscr_before);
    if (status) return status;
    if (result->gdscr_before & SDM845_UFS_GDSCR_SW_COLLAPSE) {
        status = write_reg(io, SDM845_UFS_GDSCR,
                           result->gdscr_before & ~SDM845_UFS_GDSCR_SW_COLLAPSE, result);
        if (status) return status;
        io->barrier(io->cookie);
    }
    for (unsigned poll = 0; poll < SDM845_UFS_HALT_POLLS; ++poll) {
        status = read_reg(io, SDM845_UFS_GDSCR, &result->gdscr_after);
        if (status) return status;
        result->polls++;
        if (result->gdscr_after & SDM845_UFS_GDSCR_PWR_ON) break;
        if (io->wait_us(io->cookie, SDM845_UFS_HALT_DELAY_US))
            return Sdm845UfsPowerIoError;
        if (poll + 1u == SDM845_UFS_HALT_POLLS) return Sdm845UfsPowerTimeout;
    }
    result->gdsc_on = (result->gdscr_after & SDM845_UFS_GDSCR_PWR_ON) ? 1u : 0u;
    if (!result->gdsc_on) return Sdm845UfsPowerStateMismatch;

    unsigned on[Sdm845UfsBranchCount] = {0};
    for (unsigned index = 0; index < Sdm845UfsBranchCount; ++index) {
        status = enable_branch(io, index, result, &on[index]);
        if (status) {
            record_branch(result, index, on[index]);
            return status;
        }
        record_branch(result, index, on[index]);
    }
    result->all_on = result->ahb_on && result->axi_on && result->aggre_axi_on &&
                     result->unipro_on && result->ice_on && result->clkref_on &&
                     result->phy_aux_on;
    if (!result->all_on) return Sdm845UfsPowerStateMismatch;
    return deassert_reset(io, result);
}

const char *Sdm845UfsPowerBranchName(unsigned branch)
{
    return branch < Sdm845UfsBranchCount ? kBranch[branch].name : "?";
}
