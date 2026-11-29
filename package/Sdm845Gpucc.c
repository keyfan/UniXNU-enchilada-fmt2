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
                                   unsigned budget, unsigned delay_us, uint32_t *last, unsigned *polls)
{
    for (unsigned i = 0; i < budget; ++i) {
        if (rd(io, off, last)) return Sdm845GpuccIoError;
        ++*polls;
        if ((*last & mask) == expected) return Sdm845GpuccSuccess;
        if (io->wait_us(io->cookie, delay_us)) return Sdm845GpuccIoError;
    }
    return Sdm845GpuccTimeout;
}

static int cfg_for_hz(uint32_t hz, uint32_t *cfg)
{
    switch (hz) {
    case 19200000u:   *cfg = SDM845_GPUCC_GMU_CFG_19P2MHZ; return 0;
    case 200000000u:  *cfg = SDM845_GPUCC_GMU_CFG_200MHZ;  return 0;
    case 500000000u:  *cfg = SDM845_GPUCC_GMU_CFG_500MHZ;  return 0;
    default:          return -1;
    }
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
        rd(io, Sdm845GpuccGmuRcgD, &r->rcg_d) || rd(io, Sdm845GpuccPll1Mode, &r->pll_mode) ||
        rd(io, Sdm845GpuccPll1L, &r->pll_l) || rd(io, Sdm845GpuccPll1Frac, &r->pll_frac) ||
        rd(io, Sdm845GpuccPll1UserCtl, &r->pll_user_ctl) || rd(io, Sdm845GpuccPll1Status, &r->pll_status) ||
        rd(io, Sdm845GpuccGxGdscr, &r->gx_gdscr) || rd(io, Sdm845GpuccGxStatus, &r->gx_status))
        return Sdm845GpuccIoError;

    r->cx_on = (r->cx_gdscr_before & SDM845_GPUCC_GDSC_PWR_ON) != 0;
    r->gmu_branch_on = (r->cbcr_gmu_before & SDM845_GPUCC_CBCR_ENABLE) != 0;
    r->cxo_branch_on = (r->cbcr_cxo_after & SDM845_GPUCC_CBCR_ENABLE) != 0;
    r->pll1_locked = (r->pll_mode & SDM845_GPUCC_PLL_MODE_LOCK_DET) != 0;
    uint32_t src = (r->rcg_cfg_before & SDM845_GPUCC_RCG_CFG_SRC_MASK) >> SDM845_GPUCC_RCG_CFG_SRC_SHIFT;
    r->rcg_on_known_source = (src == SDM845_GPUCC_RCG_SRC_PLL1) || (src == SDM845_GPUCC_RCG_SRC_GPLL0D);
    return Sdm845GpuccSuccess;
}

Sdm845GpuccStatus Sdm845GpuccConfigurePll1(const Sdm845GpuccIo *io, Sdm845GpuccResult *r)
{
    Sdm845GpuccStatus s;
    uint32_t mode = 0;

    if (!r || !io || !io->read32 || !io->write32 || !io->barrier || !io->wait_us) return Sdm845GpuccArgument;
    if (rd(io, Sdm845GpuccPll1Mode, &mode)) return Sdm845GpuccIoError;
    r->pll_mode = mode;
    if ((mode & SDM845_GPUCC_PLL_MODE_LOCK_DET) && (mode & SDM845_GPUCC_PLL_MODE_OUTCTRL)) {
        r->pll1_locked = 1;
        return Sdm845GpuccSuccess;
    }
    /* alpha_pll_fabia_enable() votes the clock in FSM mode instead of touching OPMODE. This board
     * has no vote register wired up, so refuse rather than pretend. */
    if (mode & SDM845_GPUCC_PLL_MODE_VOTE_FSM_ENA) return Sdm845GpuccStateMismatch;

    /* clk_fabia_pll_configure(): L and alpha (FRAC for FABIA), then UPDATE_BYPASS so the values are
     * latched by the reset rather than by a live update, and RESET_N asserted. CONFIG_CTL and
     * TEST_CTL are left alone: gpu_cc_pll1_config leaves them zero and
     * clk_alpha_pll_write_config() skips zero values. */
    if (wr(io, Sdm845GpuccPll1L, SDM845_GPUCC_PLL1_L) || wr(io, Sdm845GpuccPll1Frac, SDM845_GPUCC_PLL1_ALPHA))
        return Sdm845GpuccIoError;
    mode |= SDM845_GPUCC_PLL_MODE_UPDATE_BYPASS | SDM845_GPUCC_PLL_MODE_RESET_N;
    if (wr(io, Sdm845GpuccPll1Mode, mode) || io->barrier(io->cookie)) return Sdm845GpuccIoError;

    /* Upstream enable sequence, in order. */
    if (wr(io, Sdm845GpuccPll1Mode, mode & ~SDM845_GPUCC_PLL_MODE_OUTCTRL) || io->barrier(io->cookie))
        return Sdm845GpuccIoError;
    if (wr(io, Sdm845GpuccPll1OpMode, SDM845_GPUCC_PLL_OPMODE_STANDBY) || io->barrier(io->cookie))
        return Sdm845GpuccIoError;
    if (wr(io, Sdm845GpuccPll1Mode, mode) || io->barrier(io->cookie)) return Sdm845GpuccIoError;
    if (wr(io, Sdm845GpuccPll1OpMode, SDM845_GPUCC_PLL_OPMODE_RUN) || io->barrier(io->cookie))
        return Sdm845GpuccIoError;
    /* wait_for_pll_enable_lock(): PLL_LOCK_DET in MODE, 200 iterations of udelay(1). */
    s = wait_bits(io, Sdm845GpuccPll1Mode, SDM845_GPUCC_PLL_MODE_LOCK_DET,
                  SDM845_GPUCC_PLL_MODE_LOCK_DET, 200u, 1u, &mode, &r->polls);
    if (s != Sdm845GpuccSuccess) return s;

    if (rd(io, Sdm845GpuccPll1UserCtl, &r->pll_user_ctl)) return Sdm845GpuccIoError;
    if (wr(io, Sdm845GpuccPll1UserCtl, r->pll_user_ctl | SDM845_GPUCC_PLL_USER_CTL_OUT_MASK) ||
        io->barrier(io->cookie)) return Sdm845GpuccIoError;
    if (wr(io, Sdm845GpuccPll1Mode, mode | SDM845_GPUCC_PLL_MODE_OUTCTRL) || io->barrier(io->cookie))
        return Sdm845GpuccIoError;

    r->pll_mode = mode | SDM845_GPUCC_PLL_MODE_OUTCTRL;
    r->pll1_locked = 1;
    r->pll1_configured = 1;
    return Sdm845GpuccSuccess;
}

Sdm845GpuccStatus Sdm845GpuccProgramGmuClock(const Sdm845GpuccIo *io, Sdm845GpuccResult *r, uint32_t hz)
{
    Sdm845GpuccStatus s;
    uint32_t cfg = 0, cur = 0, cmd = 0;

    if (!r || !io || !io->read32 || !io->write32 || !io->barrier || !io->wait_us) return Sdm845GpuccArgument;
    if (cfg_for_hz(hz, &cfg)) return Sdm845GpuccArgument;
    if (hz == 500000000u && !r->pll1_locked) return Sdm845GpuccClockNotLocked;

    if (rd(io, Sdm845GpuccGmuRcgCfg, &cur)) return Sdm845GpuccIoError;
    if ((cur & SDM845_GPUCC_RCG_CFG_WRITE_MASK) == cfg) {
        r->rcg_cfg_after = cur;
        return Sdm845GpuccSuccess;
    }
    if (rd(io, Sdm845GpuccGmuRcgCmd, &cmd)) return Sdm845GpuccIoError;
    r->rcg_cmd = cmd;

    /* Shared RCG update (clk_rcg2_shared_enable in reverse: force the root on first, so the CFG write
     * latches even while the branch that consumes this clock is still off). */
    if (wr(io, Sdm845GpuccGmuRcgCmd, cmd | SDM845_GPUCC_RCG_CMD_ROOT_EN) || io->barrier(io->cookie))
        return Sdm845GpuccIoError;
    s = wait_bits(io, Sdm845GpuccGmuRcgCmd, SDM845_GPUCC_RCG_CMD_ROOT_OFF, 0u, 500u, 1u, &cmd, &r->polls);
    if (s != Sdm845GpuccSuccess) return s;

    if (wr(io, Sdm845GpuccGmuRcgCfg, (cur & ~SDM845_GPUCC_RCG_CFG_WRITE_MASK) | cfg) || io->barrier(io->cookie))
        return Sdm845GpuccIoError;
    if (wr(io, Sdm845GpuccGmuRcgCmd, cmd | SDM845_GPUCC_RCG_CMD_UPDATE) || io->barrier(io->cookie))
        return Sdm845GpuccIoError;
    s = wait_bits(io, Sdm845GpuccGmuRcgCmd, SDM845_GPUCC_RCG_CMD_UPDATE, 0u, 500u, 1u, &cmd, &r->polls);
    if (s != Sdm845GpuccSuccess) return s;

    if (wr(io, Sdm845GpuccGmuRcgCmd, cmd & ~(SDM845_GPUCC_RCG_CMD_ROOT_EN | SDM845_GPUCC_RCG_CMD_UPDATE)) ||
        io->barrier(io->cookie)) return Sdm845GpuccIoError;
    r->rcg_cmd = cmd;

    if (rd(io, Sdm845GpuccGmuRcgCfg, &r->rcg_cfg_after)) return Sdm845GpuccIoError;
    if ((r->rcg_cfg_after & SDM845_GPUCC_RCG_CFG_WRITE_MASK) != cfg) return Sdm845GpuccStateMismatch;
    r->rcg_programmed = 1;
    r->rcg_on_known_source = ((r->rcg_cfg_after & SDM845_GPUCC_RCG_CFG_SRC_MASK) >> SDM845_GPUCC_RCG_CFG_SRC_SHIFT)
                             != SDM845_GPUCC_RCG_SRC_TCXO;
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
                      10u, &r->cx_status, &r->polls);
        if (s != Sdm845GpuccSuccess) return s;
        if (rd(io, Sdm845GpuccCxGdscr, &r->cx_gdscr_after)) return Sdm845GpuccIoError;
        r->cx_on = (r->cx_gdscr_after & SDM845_GPUCC_GDSC_PWR_ON) != 0;
    } else {
        r->cx_gdscr_after = r->cx_gdscr_before;
    }

    /* 2. gmu_clk_src = 200 MHz (GPLL0_OUT_MAIN_DIV / 1.5). Done while both branches are still off,
     * exactly like a6xx_gmu_resume() sets the rate before clk_bulk_prepare_enable(). GPLL0 feeds the
     * CPUs of a running system, so the 300 MHz parent is live; if it were not, the read-back would
     * not tell us, and that assumption is recorded in SDM845-GMU-PORT.md. */
    s = Sdm845GpuccProgramGmuClock(io, r, 200000000u);
    if (s != Sdm845GpuccSuccess) return s;

    /* 3. gpu_cc_cx_gmu_clk: wake/sleep fields first, WHILE DISABLED, then enable. */
    if (!r->gmu_branch_on) {
        uint32_t v = (r->cbcr_gmu_before & ~SDM845_GPUCC_CBCR_WAKE_SLEEP_MASK) | SDM845_GPUCC_CBCR_WAKE_SLEEP;
        if (wr(io, Sdm845GpuccCxGmuCbcr, v & ~SDM845_GPUCC_CBCR_ENABLE) || io->barrier(io->cookie))
            return Sdm845GpuccIoError;
        if (wr(io, Sdm845GpuccCxGmuCbcr, (v & ~SDM845_GPUCC_CBCR_ENABLE) | SDM845_GPUCC_CBCR_ENABLE) ||
            io->barrier(io->cookie)) return Sdm845GpuccIoError;
        s = wait_bits(io, Sdm845GpuccCxGmuCbcr, SDM845_GPUCC_CBCR_ENABLE, SDM845_GPUCC_CBCR_ENABLE, 20000u,
                      10u, &r->cbcr_gmu_after, &r->polls);
        if (s != Sdm845GpuccSuccess) return s;
        r->gmu_branch_on = (r->cbcr_gmu_after & SDM845_GPUCC_CBCR_ENABLE) != 0;
    } else {
        r->cbcr_gmu_after = r->cbcr_gmu_before;
    }

    /* 4. gpu_cc_cxo_clk. */
    if (!r->cxo_branch_on) {
        if (wr(io, Sdm845GpuccCxoCbcr, r->cbcr_cxo_after | SDM845_GPUCC_CBCR_ENABLE) || io->barrier(io->cookie))
            return Sdm845GpuccIoError;
        s = wait_bits(io, Sdm845GpuccCxoCbcr, SDM845_GPUCC_CBCR_ENABLE, SDM845_GPUCC_CBCR_ENABLE, 20000u,
                      10u, &r->cbcr_cxo_after, &r->polls);
        if (s != Sdm845GpuccSuccess) return s;
        r->cxo_branch_on = (r->cbcr_cxo_after & SDM845_GPUCC_CBCR_ENABLE) != 0;
    }

    /* 5. Clock-tree read-back: the GMU clock must not still be parked on TCXO. */
    if (rd(io, Sdm845GpuccGmuRcgCfg, &r->rcg_cfg_after)) return Sdm845GpuccIoError;
    uint32_t src = (r->rcg_cfg_after & SDM845_GPUCC_RCG_CFG_SRC_MASK) >> SDM845_GPUCC_RCG_CFG_SRC_SHIFT;
    r->rcg_on_known_source = (src == SDM845_GPUCC_RCG_SRC_PLL1) || (src == SDM845_GPUCC_RCG_SRC_GPLL0D);
    if (src == SDM845_GPUCC_RCG_SRC_TCXO) return Sdm845GpuccClockNotLocked;
    return Sdm845GpuccSuccess;
}