/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for Sdm845Gpucc.c: a fake GPUCC register file that models the behaviours the bring-up
 * depends on -- CX_GDSCR.PWR_ON follows the SW_COLLAPSE bit, a branch reports its enable bit back,
 * the shared RCG latches CMD_UPDATE and keeps CMD_ROOT_OFF clear only while CMD_ROOT_EN is held, and
 * the FABIA PLL reports LOCK_DET once OPMODE reaches RUN. Run with the host compiler; no hardware,
 * no kernel headers. */
#include "Sdm845Gpucc.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t r[0x2000 / 4];
    unsigned writes;
    int drop_cfg;   /* simulate CFG writes that never reach the register */
} Fake;

static uint32_t idx(size_t off) { return (uint32_t)(off / 4); }

static int f_read(void *cookie, size_t off, uint32_t *v)
{
    Fake *f = cookie;
    if (off >= sizeof(f->r)) return -1;
    *v = f->r[idx(off)];
    return 0;
}

static int f_write(void *cookie, size_t off, uint32_t v)
{
    Fake *f = cookie;
    if (off >= sizeof(f->r)) return -1;
    ++f->writes;
    if (off == Sdm845GpuccCxGdscr) {
        /* The GDSC collapses while bit 0 is set; clearing it lets PWR_ON rise in both GDSCR and the
         * hardware status register, exactly as the qcom GDSC block reports it. */
        if (v & SDM845_GPUCC_CX_SW_COLLAPSE) {
            f->r[idx(off)] = v & ~SDM845_GPUCC_GDSC_PWR_ON;
            f->r[idx(Sdm845GpuccCxStatus)] = 0u;
        } else {
            f->r[idx(off)] = v | SDM845_GPUCC_GDSC_PWR_ON;
            f->r[idx(Sdm845GpuccCxStatus)] = SDM845_GPUCC_GDSC_PWR_ON;
        }
        return 0;
    }
    if (off == Sdm845GpuccGmuRcgCmd) {
        /* clk_rcg2_set_force_enable(): CMD_ROOT_EN holds the root on; CMD_UPDATE self-clears when the
         * hardware takes the new CFG; CMD_ROOT_OFF mirrors "no force enable". */
        uint32_t stored = v;
        if (stored & SDM845_GPUCC_RCG_CMD_ROOT_EN) stored &= ~SDM845_GPUCC_RCG_CMD_ROOT_OFF;
        else stored |= SDM845_GPUCC_RCG_CMD_ROOT_OFF;
        stored &= ~SDM845_GPUCC_RCG_CMD_UPDATE;
        f->r[idx(off)] = stored;
        return 0;
    }
    if (off == Sdm845GpuccGmuRcgCfg && f->drop_cfg) return 0;
    if (off == Sdm845GpuccPll1OpMode) {
        uint32_t mode = f->r[idx(Sdm845GpuccPll1Mode)];
        /* alpha_pll_fabia_enable(): LOCK_DET rises after OPMODE=RUN, ACTIVE mirrors the FSM state. */
        if (v & SDM845_GPUCC_PLL_OPMODE_RUN)
            mode |= SDM845_GPUCC_PLL_MODE_LOCK_DET | SDM845_GPUCC_PLL_MODE_ACTIVE;
        else
            mode &= ~(SDM845_GPUCC_PLL_MODE_LOCK_DET | SDM845_GPUCC_PLL_MODE_ACTIVE);
        f->r[idx(Sdm845GpuccPll1Mode)] = mode;
    }
    f->r[idx(off)] = v;
    return 0;
}

static int f_barrier(void *cookie) { (void)cookie; return 0; }
static int f_wait(void *cookie, unsigned us) { (void)cookie; (void)us; return 0; }

static Sdm845GpuccIo io_of(Fake *f)
{
    Sdm845GpuccIo io = {f, f_read, f_write, f_barrier, f_wait};
    return io;
}

static Fake cold_board(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.r[idx(Sdm845GpuccCxGdscr)] = 0x00222001u;        /* SW_COLLAPSE set */
    f.r[idx(Sdm845GpuccCxGmuCbcr)] = 0x00004220u;      /* fields default, branch off */
    f.r[idx(Sdm845GpuccGmuRcgCmd)] = SDM845_GPUCC_RCG_CMD_ROOT_OFF;   /* root off, TCXO row */
    return f;
}

int main(void)
{
    Sdm845GpuccResult r;

    /* 1. Cold board: CX collapsed, both branches off, GMU clock parked on TCXO. The bring-up now
     * programs the 200 MHz row instead of refusing, and must not touch PLL1 to do it. */
    Fake cold = cold_board();
    Sdm845GpuccIo io = io_of(&cold);
    assert(Sdm845GpuccProbe(&io, &r) == Sdm845GpuccSuccess);
    assert(!r.cx_on && !r.gmu_branch_on && !r.cxo_branch_on && !r.pll1_locked && !r.rcg_on_known_source);
    assert(Sdm845GpuccBringUp(&io, &r) == Sdm845GpuccSuccess);
    assert(r.cx_on && r.gmu_branch_on && r.cxo_branch_on);
    assert(r.rcg_programmed && r.rcg_on_known_source);
    assert(r.rcg_cfg_after == SDM845_GPUCC_GMU_CFG_200MHZ);
    assert(cold.r[idx(Sdm845GpuccGmuRcgCfg)] == SDM845_GPUCC_GMU_CFG_200MHZ);
    assert(!r.pll1_configured && !r.pll1_locked);
    assert(cold.r[idx(Sdm845GpuccPll1L)] == 0u && cold.r[idx(Sdm845GpuccPll1Frac)] == 0u);
    assert((cold.r[idx(Sdm845GpuccCxGdscr)] & SDM845_GPUCC_CX_SW_COLLAPSE) == 0);
    assert((cold.r[idx(Sdm845GpuccCxGmuCbcr)] & SDM845_GPUCC_CBCR_WAKE_SLEEP_MASK) == SDM845_GPUCC_CBCR_WAKE_SLEEP);
    assert((cold.r[idx(Sdm845GpuccCxGmuCbcr)] & SDM845_GPUCC_CBCR_ENABLE) != 0);
    assert((cold.r[idx(Sdm845GpuccGmuRcgCmd)] & SDM845_GPUCC_RCG_CMD_UPDATE) == 0);
    assert(cold.r[idx(Sdm845GpuccGmuRcgCmd)] & SDM845_GPUCC_RCG_CMD_ROOT_OFF);

    /* 2. Warm board: everything already up on the 200 MHz row -> success, no register writes. */
    Fake warm = cold_board();
    warm.r[idx(Sdm845GpuccCxGdscr)] = 0x80222000u;
    warm.r[idx(Sdm845GpuccCxStatus)] = SDM845_GPUCC_GDSC_PWR_ON;
    warm.r[idx(Sdm845GpuccCxGmuCbcr)] = 0x00004f21u;
    warm.r[idx(Sdm845GpuccCxoCbcr)] = 0x00000001u;
    warm.r[idx(Sdm845GpuccGmuRcgCfg)] = SDM845_GPUCC_GMU_CFG_200MHZ;
    warm.r[idx(Sdm845GpuccGmuRcgCmd)] = 0x00000000u;
    Sdm845GpuccIo io2 = io_of(&warm);
    assert(Sdm845GpuccBringUp(&io2, &r) == Sdm845GpuccSuccess);
    assert(r.cx_on && r.gmu_branch_on && r.cxo_branch_on && r.rcg_on_known_source);
    assert(warm.writes == 0);

    /* 3. PLL1: configure from cold, then a repeated call must be a no-op. */
    Fake pll = cold_board();
    Sdm845GpuccIo io3 = io_of(&pll);
    assert(Sdm845GpuccProbe(&io3, &r) == Sdm845GpuccSuccess);
    assert(!r.pll1_locked);
    assert(Sdm845GpuccConfigurePll1(&io3, &r) == Sdm845GpuccSuccess);
    assert(r.pll1_configured && r.pll1_locked);
    assert(pll.r[idx(Sdm845GpuccPll1L)] == SDM845_GPUCC_PLL1_L);
    assert(pll.r[idx(Sdm845GpuccPll1Frac)] == SDM845_GPUCC_PLL1_ALPHA);
    assert(pll.r[idx(Sdm845GpuccPll1OpMode)] == SDM845_GPUCC_PLL_OPMODE_RUN);
    assert(pll.r[idx(Sdm845GpuccPll1Mode)] & SDM845_GPUCC_PLL_MODE_OUTCTRL);
    assert(pll.r[idx(Sdm845GpuccPll1Mode)] & SDM845_GPUCC_PLL_MODE_RESET_N);
    assert(pll.r[idx(Sdm845GpuccPll1UserCtl)] == SDM845_GPUCC_PLL_USER_CTL_OUT_MASK);
    unsigned after = pll.writes;
    assert(Sdm845GpuccConfigurePll1(&io3, &r) == Sdm845GpuccSuccess);
    assert(pll.writes == after);

    /* 4. The 500 MHz row needs the PLL: refused before it runs, accepted after. */
    Fake hi = cold_board();
    Sdm845GpuccIo io4 = io_of(&hi);
    assert(Sdm845GpuccProbe(&io4, &r) == Sdm845GpuccSuccess);
    assert(Sdm845GpuccProgramGmuClock(&io4, &r, 500000000u) == Sdm845GpuccClockNotLocked);
    assert(hi.writes == 0);
    assert(Sdm845GpuccConfigurePll1(&io4, &r) == Sdm845GpuccSuccess);
    assert(Sdm845GpuccProgramGmuClock(&io4, &r, 500000000u) == Sdm845GpuccSuccess);
    assert(hi.r[idx(Sdm845GpuccGmuRcgCfg)] == SDM845_GPUCC_GMU_CFG_500MHZ);
    assert(r.rcg_programmed);

    /* 5. A repeated ProgramGmuClock call is idempotent. */
    after = hi.writes;
    assert(Sdm845GpuccProgramGmuClock(&io4, &r, 500000000u) == Sdm845GpuccSuccess);
    assert(hi.writes == after);

    /* 6. A CFG write that never lands is reported, not assumed. */
    Fake mute = cold_board();
    mute.drop_cfg = 1;
    Sdm845GpuccIo io5 = io_of(&mute);
    assert(Sdm845GpuccBringUp(&io5, &r) == Sdm845GpuccStateMismatch);

    /* 7. Argument and table checks. */
    assert(Sdm845GpuccProgramGmuClock(&io5, &r, 12345u) == Sdm845GpuccArgument);
    assert(Sdm845GpuccProgramGmuClock(NULL, &r, 200000000u) == Sdm845GpuccArgument);
    assert(Sdm845GpuccProgramGmuClock(&io5, NULL, 200000000u) == Sdm845GpuccArgument);
    assert(Sdm845GpuccConfigurePll1(NULL, &r) == Sdm845GpuccArgument);
    assert(Sdm845GpuccProbe(NULL, &r) == Sdm845GpuccArgument);
    assert(Sdm845GpuccProbe(&io5, NULL) == Sdm845GpuccArgument);
    Sdm845GpuccIo bad = {0};
    assert(Sdm845GpuccProbe(&bad, &r) == Sdm845GpuccArgument);

    puts("sdm845-gpucc: 7 scenarios passed");
    return 0;
}