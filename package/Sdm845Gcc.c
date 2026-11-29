/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 GCC GPU clock votes -- see Sdm845Gcc.h for the register sources and halt rules. */
#include "Sdm845Gcc.h"

typedef enum { HaltNone, HaltDelay, HaltBranch, HaltVoted } Sdm845GccHaltKind;

typedef struct {
    size_t offset;
    uint32_t mask;
    Sdm845GccHaltKind halt;
    size_t hwcg_offset;   /* 0 when the branch declares no hwcg register */
    uint32_t hwcg_mask;
    unsigned result_bit;  /* index into Sdm845GccResult's bit flags, in enum order */
} Sdm845GccBranchInfo;

/* Order is the enable order: parents first. gcc_gpu_gpll0_clk_src and gcc_gpu_gpll0_div_clk_src share
 * 0x52004 and differ only in their bit, so both writes are read-modify-writes of the same register. */
static const Sdm845GccBranchInfo kGpuBranches[Sdm845GccBranchCount] = {
    {Sdm845GccGpll0Cfg, SDM845_GCC_GPLL0_ENABLE, HaltDelay, 0, 0, 0},
    {Sdm845GccGpll0Cfg, SDM845_GCC_GPLL0_DIV_ENABLE, HaltDelay, 0, 0, 1},
    {Sdm845GccGpuCfgAhbCbcr, SDM845_GCC_CBCR_ENABLE, HaltBranch, Sdm845GccGpuCfgAhbCbcr, SDM845_GCC_CFG_AHB_HWCG, 2},
    {Sdm845GccGpuSnocDvmCbcr, SDM845_GCC_CBCR_ENABLE, HaltBranch, 0, 0, 3},
    {Sdm845GccGpuMemnocCbcr, SDM845_GCC_CBCR_ENABLE, HaltVoted, 0, 0, 4},
    {Sdm845GccDdrssGpuAxiCbcr, SDM845_GCC_CBCR_ENABLE, HaltVoted, 0, 0, 5},
};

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

static int valid_io(const Sdm845GccIo *io)
{
    return io && io->read32 && io->write32 && io->barrier && io->wait_us;
}

/* clk_branch2_check_halt(enabling = true): done when CBCR_CLK_OFF is clear or the NOC FSM reports
 * FSM_STATUS_ON. BRANCH_HALT and BRANCH_VOTED only differ on disable, which this module never does. */
static int halt_cleared(uint32_t value)
{
    if ((value & SDM845_GCC_CBCR_CLK_OFF) == 0) return 1;
    return ((value & SDM845_GCC_CBCR_NOC_FSM_MASK) >> SDM845_GCC_CBCR_NOC_FSM_SHIFT) == SDM845_GCC_FSM_STATUS_ON;
}

static Sdm845GccStatus wait_halt(const Sdm845GccIo *io, const Sdm845GccBranchInfo *info, uint32_t *last,
                                 unsigned *polls)
{
    if (info->halt == HaltDelay) {
        if (io->wait_us(io->cookie, SDM845_GCC_HALT_DELAY_US)) return Sdm845GccIoError;
        return Sdm845GccSuccess;
    }
    if (info->hwcg_offset) {
        uint32_t hwcg = 0;
        if (rd(io, info->hwcg_offset, &hwcg)) return Sdm845GccIoError;
        if (hwcg & info->hwcg_mask) {
            /* clk_branch_in_hwcg_mode(): the hardware owns the gate, there is no bit to poll. */
            *last = hwcg;
            return Sdm845GccSuccess;
        }
    }
    for (unsigned i = 0; i < SDM845_GCC_HALT_POLLS; ++i) {
        if (rd(io, info->offset, last)) return Sdm845GccIoError;
        ++*polls;
        if (halt_cleared(*last)) return Sdm845GccSuccess;
        if (io->wait_us(io->cookie, 1u)) return Sdm845GccIoError;
    }
    return Sdm845GccTimeout;
}

static void set_flags(Sdm845GccResult *r)
{
    r->gpll0_on = (r->after[Sdm845GccGpll0] & SDM845_GCC_GPLL0_ENABLE) != 0;
    r->gpll0_div_on = (r->after[Sdm845GccGpll0Div] & SDM845_GCC_GPLL0_DIV_ENABLE) != 0;
    r->cfg_ahb_on = (r->after[Sdm845GccCfgAhb] & SDM845_GCC_CBCR_ENABLE) != 0;
    r->snoc_dvm_on = (r->after[Sdm845GccSnocDvm] & SDM845_GCC_CBCR_ENABLE) != 0;
    r->memnoc_on = (r->after[Sdm845GccMemnoc] & SDM845_GCC_CBCR_ENABLE) != 0;
    r->ddrss_axi_on = (r->after[Sdm845GccDdrssAxi] & SDM845_GCC_CBCR_ENABLE) != 0;
    r->cfg_ahb_in_hwcg = (r->after[Sdm845GccCfgAhb] & SDM845_GCC_CFG_AHB_HWCG) != 0;
    r->all_on = r->gpll0_on && r->gpll0_div_on && r->cfg_ahb_on && r->snoc_dvm_on && r->memnoc_on &&
                r->ddrss_axi_on;
}

Sdm845GccStatus Sdm845GccProbeGpu(const Sdm845GccIo *io, Sdm845GccResult *r)
{
    if (!r) return Sdm845GccArgument;
    *r = (Sdm845GccResult){0};
    if (!valid_io(io)) return Sdm845GccArgument;
    for (unsigned i = 0; i < (unsigned)Sdm845GccBranchCount; ++i) {
        if (rd(io, kGpuBranches[i].offset, &r->before[i])) return Sdm845GccIoError;
    }
    for (unsigned i = 0; i < (unsigned)Sdm845GccBranchCount; ++i) r->after[i] = r->before[i];
    set_flags(r);
    return Sdm845GccSuccess;
}

Sdm845GccStatus Sdm845GccEnableGpu(const Sdm845GccIo *io, Sdm845GccResult *r)
{
    Sdm845GccStatus s = Sdm845GccProbeGpu(io, r);
    if (s != Sdm845GccSuccess) return s;

    for (unsigned i = 0; i < (unsigned)Sdm845GccBranchCount; ++i) {
        const Sdm845GccBranchInfo *info = &kGpuBranches[i];
        /* Re-read instead of reusing the probe snapshot: 0x52004 carries both GPLL0 gates, so the
         * second vote must see the bit the first one set. A blind read-modify-write off the snapshot
         * would clear the neighbour. */
        uint32_t value = 0;
        if (rd(io, info->offset, &value)) return Sdm845GccIoError;
        r->before[i] = value;
        if (value & info->mask) continue;  /* already voted */
        if (wr(io, info->offset, value | info->mask)) return Sdm845GccIoError;
        ++r->writes;
        if (io->barrier(io->cookie)) return Sdm845GccIoError;
        s = wait_halt(io, info, &r->after[i], &r->polls);
        if (s != Sdm845GccSuccess) return s;
    }

    for (unsigned i = 0; i < (unsigned)Sdm845GccBranchCount; ++i) {
        if (rd(io, kGpuBranches[i].offset, &r->after[i])) return Sdm845GccIoError;
    }
    set_flags(r);
    return Sdm845GccSuccess;
}
