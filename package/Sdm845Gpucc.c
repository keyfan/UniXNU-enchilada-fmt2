/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 GPUCC bring-up -- see Sdm845Gpucc.h for the ordering rules and their evidence. */
#include "Sdm845Gpucc.h"

static int rd(const Sdm845GpuccIo *io, size_t off, uint32_t *v)
{
    uint32_t value = 0;
    int ok = io->read32(io->cookie, off, &value);
    *v = value;
    return ok;
}

static int wr(const Sdm845GpuccIo *io, size_t off, uint32_t v)
{
    return io->write32(io->cookie, off, v);
}

static Sdm845GpuccStatus wait_bits(const Sdm845GpuccIo *io, size_t off, uint32_t mask, uint32_t expected,
                                   unsigned budget, uint32_t *last, unsigned *polls)
{
    for (unsigned i = 0; i < budget; ++i) {
        if (rd(io, off, last)) return Sdm845GpuccIoError;
        ++*polls;
        if ((*last & mask) == expected) return Sdm845GpuccSuccess;
        if (io->wait_us(io->cookie, 10)) return Sdm845GpuccIoError;
    }
    return Sdm845GpuccTimeout;
}

Sdm845GpuccStatus Sdm845GpuccProbe(const Sdm845GpuccIo *io, Sdm845GpuccResult *r)
{
    if (!r) return Sdm845GpuccArgument;
    *r = (Sdm845GpuccResult){0};
    if (!io || !io->read32 || !io->write32 || !io->barrier || !io->wait_us) return Sdm845GpuccArgument;

    if (rd(io, Sdm845GpuccCxGdscr, &r->cx_gdscr_before) || rd(io, Sdm845GpuccCxStatus, &r->cx_status) ||
        rd(io, Sdm845GpuccCxGmuCbcr, &r->cbcr_gmu_before) || rd(io, Sdm845GpuccCxoCbcr, &r->cbcr_cxo_after) ||
        rd(io, Sdm845GpuccGmuRcgCmd, &r->rcg_cmd) || rd(io, Sdm845GpuccGmuRcgCfg, &r->rcg_cfg_before) ||
        rd(io, Sdm845GpuccGmuRcgM, &r->rcg_m) || rd(io, Sdm845GpuccGmuRcgN, &r->rcg_n) ||
        rd(io, Sdm845GpuccGmuRcgD, &r->rcg_d) || rd(io, Sdm845GpuccPll1L, &r->pll_l) ||
        rd(io, Sdm845GpuccPll1Alpha, &r->pll_alpha) || rd(io, Sdm845GpuccPll1UserCtl, &r->pll_user_ctl) ||
        rd(io, Sdm845GpuccPll1Status, &r->pll_status) || rd(io, Sdm845GpuccGxGdscr, &r->gx_gdscr) ||
        rd(io, Sdm845GpuccGxStatus, &r->gx_status))
        return Sdm845GpuccIoError;

    r->cx_on = (r->cx_gdscr_before & SDM845_GPUCC_GDSC_PWR_ON) != 0;
    r->gmu_branch_on = (r->cbcr_gmu_before & SDM845_GPUCC_CBCR_ENABLE) != 0;
    r->cxo_branch_on = (r->cbcr_cxo_after & SDM845_GPUCC_CBCR_ENABLE) != 0;
    r->pll1_locked = (r->pll_status & 0x00000001u) != 0;
    uint32_t src = r->rcg_cfg_before & SDM845_GPUCC_RCG_SRC_MASK;
    r->rcg_on_known_source = (src == SDM845_GPUCC_RCG_SRC_PLL1) || (src == SDM845_GPUCC_RCG_SRC_GPLL0D);
    return Sdm845GpuccSuccess;
}

Sdm845GpuccStatus Sdm845GpuccBringUp(const Sdm845GpuccIo *io, Sdm845GpuccResult *r)
{
    Sdm845GpuccStatus s = Sdm845GpuccProbe(io, r);
    if (s != Sdm845GpuccSuccess) return s;

    /* 1. CX domain. GPU_CX_GDSCR bit 0 is SW_COLLAPSE: 1 means collapsed (off). */
    if (!r->cx_on) {
        if (wr(io, Sdm845GpuccCxGdscr, r->cx_gdscr_before & ~SDM845_GPUCC_CX_SW_COLLAPSE) ||
            io->barrier(io->cookie)) return Sdm845GpuccIoError;
        s = wait_bits(io, Sdm845GpuccCxStatus, SDM845_GPUCC_GDSC_PWR_ON, SDM845_GPUCC_GDSC_PWR_ON, 100000u,
                      &r->cx_status, &r->polls);
        if (s != Sdm845GpuccSuccess) return s;
        if (rd(io, Sdm845GpuccCxGdscr, &r->cx_gdscr_after)) return Sdm845GpuccIoError;
        r->cx_on = (r->cx_gdscr_after & SDM845_GPUCC_GDSC_PWR_ON) != 0;
    } else {
        r->cx_gdscr_after = r->cx_gdscr_before;
    }

    /* 2. gpu_cc_cx_gmu_clk: wake/sleep fields first, WHILE DISABLED, then enable. */
    if (!r->gmu_branch_on) {
        uint32_t v = (r->cbcr_gmu_before & ~SDM845_GPUCC_CBCR_WAKE_SLEEP_MASK) | SDM845_GPUCC_CBCR_WAKE_SLEEP;
        if (wr(io, Sdm845GpuccCxGmuCbcr, v & ~SDM845_GPUCC_CBCR_ENABLE) || io->barrier(io->cookie))
            return Sdm845GpuccIoError;
        if (wr(io, Sdm845GpuccCxGmuCbcr, (v & ~SDM845_GPUCC_CBCR_ENABLE) | SDM845_GPUCC_CBCR_ENABLE) ||
            io->barrier(io->cookie)) return Sdm845GpuccIoError;
        s = wait_bits(io, Sdm845GpuccCxGmuCbcr, SDM845_GPUCC_CBCR_ENABLE, SDM845_GPUCC_CBCR_ENABLE, 20000u,
                      &r->cbcr_gmu_after, &r->polls);
        if (s != Sdm845GpuccSuccess) return s;
        r->gmu_branch_on = (r->cbcr_gmu_after & SDM845_GPUCC_CBCR_ENABLE) != 0;
    } else {
        r->cbcr_gmu_after = r->cbcr_gmu_before;
    }

    /* 3. gpu_cc_cxo_clk. */
    if (!r->cxo_branch_on) {
        if (wr(io, Sdm845GpuccCxoCbcr, r->cbcr_cxo_after | SDM845_GPUCC_CBCR_ENABLE) || io->barrier(io->cookie))
            return Sdm845GpuccIoError;
        s = wait_bits(io, Sdm845GpuccCxoCbcr, SDM845_GPUCC_CBCR_ENABLE, SDM845_GPUCC_CBCR_ENABLE, 20000u,
                      &r->cbcr_cxo_after, &r->polls);
        if (s != Sdm845GpuccSuccess) return s;
        r->cxo_branch_on = (r->cbcr_cxo_after & SDM845_GPUCC_CBCR_ENABLE) != 0;
    }

    /* 4. gmu_clk_src: report only. Sdm845GpuccConfigureRcg is intentionally not called: the RCG
     * divider encoding for GPLL0_DIV/1.5 has not been measured on this board, and a wrong M/N/D
     * would leave the GMU clock running at the wrong rate with no way to tell from the HALTs. */
    if (rd(io, Sdm845GpuccGmuRcgCfg, &r->rcg_cfg_after)) return Sdm845GpuccIoError;
    uint32_t src = r->rcg_cfg_after & SDM845_GPUCC_RCG_SRC_MASK;
    r->rcg_on_known_source = (src == SDM845_GPUCC_RCG_SRC_PLL1) || (src == SDM845_GPUCC_RCG_SRC_GPLL0D);
    if (src == SDM845_GPUCC_RCG_SRC_TCXO) return Sdm845GpuccClockNotLocked;
    return Sdm845GpuccSuccess;
}
