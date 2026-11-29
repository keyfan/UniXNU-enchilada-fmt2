/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 display clock votes -- see Sdm845Dispcc.h for the register sources and halt rules. */
#include "Sdm845Dispcc.h"

typedef enum { HaltNone, HaltDelay, HaltBranch, HaltVoted } Sdm845DispccHaltKind;

typedef struct {
    const Sdm845GccIo *io; /* the block this branch lives in */
    size_t offset;
    uint32_t mask;
    Sdm845DispccHaltKind halt;
    size_t hwcg_offset; /* 0 when the branch declares no hwcg register */
    uint32_t hwcg_mask;
} Sdm845DispccBranchInfo;

/* Order is the enable order: the two DISPCC parents, then the two GCC bus clocks, then the DISPCC
 * branches from bus to function. */
static const Sdm845DispccBranchInfo kDisplayBranches[Sdm845DispccBranchCount] = {
    {0, Sdm845DispccGpll0Cfg, SDM845_DISPCC_GPLL0_ENABLE, HaltDelay, 0, 0},
    {0, Sdm845DispccGpll0Cfg, SDM845_DISPCC_GPLL0_DIV_ENABLE, HaltDelay, 0, 0},
    {0, Sdm845DispccGccAhbCbcr, SDM845_DISPCC_CBCR_ENABLE, HaltBranch, Sdm845DispccGccAhbCbcr,
     SDM845_DISPCC_GCC_AHB_HWCG},
    {0, Sdm845DispccGccAxiCbcr, SDM845_DISPCC_CBCR_ENABLE, HaltVoted, 0, 0},
    {0, Sdm845DispccAhbCbcr, SDM845_DISPCC_CBCR_ENABLE, HaltBranch, 0, 0},
    {0, Sdm845DispccAxiCbcr, SDM845_DISPCC_CBCR_ENABLE, HaltBranch, 0, 0},
    {0, Sdm845DispccMdpCbcr, SDM845_DISPCC_CBCR_ENABLE, HaltBranch, 0, 0},
    {0, Sdm845DispccMdpLutCbcr, SDM845_DISPCC_CBCR_ENABLE, HaltBranch, 0, 0},
    {0, Sdm845DispccRotCbcr, SDM845_DISPCC_CBCR_ENABLE, HaltBranch, 0, 0},
    {0, Sdm845DispccVsyncCbcr, SDM845_DISPCC_CBCR_ENABLE, HaltBranch, 0, 0},
};

/* The first four entries live in GCC, the rest in DISPCC; resolve the table lazily so the same static
 * table works for both blocks. */
static const Sdm845GccIo *branch_io(const Sdm845DispccIo *io, unsigned index)
{
    return index < (unsigned)Sdm845DispccAhb ? io->gcc : io->dispcc;
}

static int rd(const Sdm845GccIo *io, size_t off, uint32_t *v)
{
    uint32_t value = 0;
    int ok = io->read32(io->cookie, off, &value);
    *v = value;
    return ok;
}

static int wr(const Sdm845GccIo *io, size_t off, uint32_t v)
{
    return io->write32(io->cookie, off, v);
}

static int valid_block(const Sdm845GccIo *io)
{
    return io && io->read32 && io->write32 && io->barrier && io->wait_us;
}

/* clk_branch2_check_halt(enabling = true): done when CBCR_CLK_OFF is clear or the NOC FSM reports
 * FSM_STATUS_ON. */
static int halt_cleared(uint32_t value)
{
    if ((value & SDM845_DISPCC_CBCR_CLK_OFF) == 0) return 1;
    return ((value & SDM845_DISPCC_CBCR_NOC_FSM_MASK) >> SDM845_DISPCC_CBCR_NOC_FSM_SHIFT) ==
           SDM845_DISPCC_FSM_STATUS_ON;
}

static Sdm845DispccStatus wait_halt(const Sdm845GccIo *io, const Sdm845DispccBranchInfo *info,
                                    uint32_t *last, unsigned *polls)
{
    if (info->halt == HaltDelay) {
        if (io->wait_us(io->cookie, SDM845_DISPCC_HALT_DELAY_US)) return Sdm845DispccIoError;
        return Sdm845DispccSuccess;
    }
    if (info->hwcg_offset) {
        uint32_t hwcg = 0;
        if (rd(io, info->hwcg_offset, &hwcg)) return Sdm845DispccIoError;
        if (hwcg & info->hwcg_mask) {
            *last = hwcg;
            return Sdm845DispccSuccess;
        }
    }
    for (unsigned i = 0; i < SDM845_DISPCC_HALT_POLLS; ++i) {
        if (rd(io, info->offset, last)) return Sdm845DispccIoError;
        ++*polls;
        if (halt_cleared(*last)) return Sdm845DispccSuccess;
        if (io->wait_us(io->cookie, 1u)) return Sdm845DispccIoError;
    }
    return Sdm845DispccTimeout;
}

static int cfg_for_hz(uint32_t hz, uint32_t *cfg)
{
    switch (hz) {
    case 200000000u: *cfg = (5u << 0) | (SDM845_DISPCC_RCG_SRC_GPLL0_MAIN << SDM845_DISPCC_RCG_CFG_SRC_SHIFT); return 0;
    case 300000000u: *cfg = (3u << 0) | (SDM845_DISPCC_RCG_SRC_GPLL0_MAIN << SDM845_DISPCC_RCG_CFG_SRC_SHIFT); return 0;
    default: return -1;
    }
}

static Sdm845DispccStatus wait_bits(const Sdm845GccIo *io, size_t off, uint32_t mask, uint32_t expected,
                                    unsigned budget, uint32_t *last, unsigned *polls)
{
    for (unsigned i = 0; i < budget; ++i) {
        if (rd(io, off, last)) return Sdm845DispccIoError;
        ++*polls;
        if ((*last & mask) == expected) return Sdm845DispccSuccess;
        if (io->wait_us(io->cookie, 1u)) return Sdm845DispccIoError;
    }
    return Sdm845DispccTimeout;
}

static void set_flags(Sdm845DispccResult *r)
{
    r->gpll0_on = (r->after[Sdm845DispccGpll0] & SDM845_DISPCC_GPLL0_ENABLE) != 0;
    r->gpll0_div_on = (r->after[Sdm845DispccGpll0Div] & SDM845_DISPCC_GPLL0_DIV_ENABLE) != 0;
    r->gcc_ahb_on = (r->after[Sdm845DispccGccAhb] & SDM845_DISPCC_CBCR_ENABLE) != 0;
    r->gcc_axi_on = (r->after[Sdm845DispccGccAxi] & SDM845_DISPCC_CBCR_ENABLE) != 0;
    r->ahb_on = (r->after[Sdm845DispccAhb] & SDM845_DISPCC_CBCR_ENABLE) != 0;
    r->axi_on = (r->after[Sdm845DispccAxi] & SDM845_DISPCC_CBCR_ENABLE) != 0;
    r->mdp_on = (r->after[Sdm845DispccMdp] & SDM845_DISPCC_CBCR_ENABLE) != 0;
    r->mdp_lut_on = (r->after[Sdm845DispccMdpLut] & SDM845_DISPCC_CBCR_ENABLE) != 0;
    r->rot_on = (r->after[Sdm845DispccRot] & SDM845_DISPCC_CBCR_ENABLE) != 0;
    r->vsync_on = (r->after[Sdm845DispccVsync] & SDM845_DISPCC_CBCR_ENABLE) != 0;
    r->gcc_ahb_in_hwcg = (r->after[Sdm845DispccGccAhb] & SDM845_DISPCC_GCC_AHB_HWCG) != 0;
    r->all_on = r->gpll0_on && r->gpll0_div_on && r->gcc_ahb_on && r->gcc_axi_on && r->ahb_on &&
                r->axi_on && r->mdp_on && r->mdp_lut_on && r->rot_on && r->vsync_on;
}

Sdm845DispccStatus Sdm845DispccProbe(const Sdm845DispccIo *io, Sdm845DispccResult *r)
{
    if (!r) return Sdm845DispccArgument;
    *r = (Sdm845DispccResult){0};
    if (!io || !valid_block(io->gcc) || !valid_block(io->dispcc)) return Sdm845DispccArgument;
    for (unsigned i = 0; i < (unsigned)Sdm845DispccBranchCount; ++i) {
        const Sdm845GccIo *block = branch_io(io, i);
        if (rd(block, kDisplayBranches[i].offset, &r->before[i])) return Sdm845DispccIoError;
    }
    for (unsigned i = 0; i < (unsigned)Sdm845DispccBranchCount; ++i) r->after[i] = r->before[i];
    if (rd(io->dispcc, Sdm845DispccMdpRcgCmd, &r->rcg_cmd)) return Sdm845DispccIoError;
    if (rd(io->dispcc, Sdm845DispccMdpRcgCfg, &r->rcg_cfg_before)) return Sdm845DispccIoError;
    r->rcg_cfg_after = r->rcg_cfg_before;
    set_flags(r);
    return Sdm845DispccSuccess;
}

Sdm845DispccStatus Sdm845DispccProgramMdpClock(const Sdm845DispccIo *io, Sdm845DispccResult *r,
                                               uint32_t hz)
{
    const Sdm845GccIo *block;
    Sdm845DispccStatus s;
    uint32_t cfg = 0, cur = 0, cmd = 0;

    if (!r || !io || !valid_block(io->dispcc)) return Sdm845DispccArgument;
    if (cfg_for_hz(hz, &cfg)) return Sdm845DispccClockNotSupported;
    block = io->dispcc;

    if (rd(block, Sdm845DispccMdpRcgCfg, &cur)) return Sdm845DispccIoError;
    if ((cur & SDM845_DISPCC_RCG_CFG_WRITE_MASK) == cfg) {
        r->rcg_cfg_after = cur;
        return Sdm845DispccSuccess;
    }
    if (rd(block, Sdm845DispccMdpRcgCmd, &cmd)) return Sdm845DispccIoError;
    r->rcg_cmd = cmd;

    /* Shared RCG update: force the root on first so the CFG write latches even while the branch that
     * consumes this clock is still off (clk_rcg2_shared_set_rate parks, shared_enable latches). */
    if (wr(block, Sdm845DispccMdpRcgCmd, cmd | SDM845_DISPCC_RCG_CMD_ROOT_EN) ||
        block->barrier(block->cookie))
        return Sdm845DispccIoError;
    s = wait_bits(block, Sdm845DispccMdpRcgCmd, SDM845_DISPCC_RCG_CMD_ROOT_OFF, 0u,
                  SDM845_DISPCC_RCG_POLLS, &cmd, &r->polls);
    if (s != Sdm845DispccSuccess) return s;

    if (wr(block, Sdm845DispccMdpRcgCfg, (cur & ~SDM845_DISPCC_RCG_CFG_WRITE_MASK) | cfg) ||
        block->barrier(block->cookie))
        return Sdm845DispccIoError;
    if (wr(block, Sdm845DispccMdpRcgCmd, cmd | SDM845_DISPCC_RCG_CMD_UPDATE) ||
        block->barrier(block->cookie))
        return Sdm845DispccIoError;
    s = wait_bits(block, Sdm845DispccMdpRcgCmd, SDM845_DISPCC_RCG_CMD_UPDATE, 0u,
                  SDM845_DISPCC_RCG_POLLS, &cmd, &r->polls);
    if (s != Sdm845DispccSuccess) return s;

    if (wr(block, Sdm845DispccMdpRcgCmd,
           cmd & ~(SDM845_DISPCC_RCG_CMD_ROOT_EN | SDM845_DISPCC_RCG_CMD_UPDATE)) ||
        block->barrier(block->cookie))
        return Sdm845DispccIoError;
    /* Read the CMD register back: the field means "what the register holds once the sequence is done",
     * and a lingering ROOT_EN or UPDATE is exactly what a caller wants to see. */
    if (rd(block, Sdm845DispccMdpRcgCmd, &r->rcg_cmd)) return Sdm845DispccIoError;

    if (rd(block, Sdm845DispccMdpRcgCfg, &r->rcg_cfg_after)) return Sdm845DispccIoError;
    if ((r->rcg_cfg_after & SDM845_DISPCC_RCG_CFG_WRITE_MASK) != cfg) return Sdm845DispccStateMismatch;
    r->rcg_programmed = 1;
    return Sdm845DispccSuccess;
}

Sdm845DispccStatus Sdm845DispccEnableDisplay(const Sdm845DispccIo *io, Sdm845DispccResult *r)
{
    Sdm845DispccStatus s = Sdm845DispccProbe(io, r);
    if (s != Sdm845DispccSuccess) return s;

    /* The MDP source first: the branch enable below only latches a source that is already correct. */
    s = Sdm845DispccProgramMdpClock(io, r, 200000000u);
    if (s != Sdm845DispccSuccess) return s;

    for (unsigned i = 0; i < (unsigned)Sdm845DispccBranchCount; ++i) {
        const Sdm845DispccBranchInfo *info = &kDisplayBranches[i];
        const Sdm845GccIo *block = branch_io(io, i);
        /* Re-read rather than reuse the probe snapshot: 0x52004 carries both display gates, so the
         * second vote must see the bit the first one set. */
        uint32_t value = 0;
        if (rd(block, info->offset, &value)) return Sdm845DispccIoError;
        r->before[i] = value;
        if (value & info->mask) continue; /* already voted */
        if (wr(block, info->offset, value | info->mask)) return Sdm845DispccIoError;
        ++r->writes;
        if (block->barrier(block->cookie)) return Sdm845DispccIoError;
        s = wait_halt(block, info, &r->after[i], &r->polls);
        if (s != Sdm845DispccSuccess) return s;
    }

    for (unsigned i = 0; i < (unsigned)Sdm845DispccBranchCount; ++i) {
        const Sdm845GccIo *block = branch_io(io, i);
        if (rd(block, kDisplayBranches[i].offset, &r->after[i])) return Sdm845DispccIoError;
    }
    set_flags(r);
    return Sdm845DispccSuccess;
}
