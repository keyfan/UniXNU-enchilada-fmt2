/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for Sdm845Gpucc.c: a fake GPUCC register file that models the two behaviours the
 * bring-up depends on -- CX_GDSCR.PWR_ON follows the SW_COLLAPSE bit, and a branch reports its
 * enable bit back. Run with the host compiler; no hardware, no kernel headers. */
#include "Sdm845Gpucc.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t r[0x2000 / 4];
    unsigned writes;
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
    f->r[idx(off)] = v;
    ++f->writes;
    if (off == Sdm845GpuccCxGdscr) {
        /* The GDSC collapses while bit 0 is set; clearing it lets PWR_ON rise in both GDSCR and the
         * hardware status register, exactly as the qcom GDSC block reports it. */
        if (v & SDM845_GPUCC_CX_SW_COLLAPSE) {
            f->r[idx(Sdm845GpuccCxGdscr)] = v & ~SDM845_GPUCC_GDSC_PWR_ON;
            f->r[idx(Sdm845GpuccCxStatus)] = 0u;
        } else {
            f->r[idx(Sdm845GpuccCxGdscr)] = v | SDM845_GPUCC_GDSC_PWR_ON;
            f->r[idx(Sdm845GpuccCxStatus)] = SDM845_GPUCC_GDSC_PWR_ON;
        }
    }
    return 0;
}

static int f_barrier(void *cookie) { (void)cookie; return 0; }
static int f_wait(void *cookie, unsigned us) { (void)cookie; (void)us; return 0; }

static Sdm845GpuccIo io_of(Fake *f)
{
    Sdm845GpuccIo io = {f, f_read, f_write, f_barrier, f_wait};
    return io;
}

int main(void)
{
    /* 1. Cold board: CX collapsed, both branches off, GMU clock still on TCXO -> refused. */
    Fake cold; memset(&cold, 0, sizeof(cold));
    cold.r[idx(Sdm845GpuccCxGdscr)] = 0x00222001u;        /* SW_COLLAPSE set */
    cold.r[idx(Sdm845GpuccCxGmuCbcr)] = 0x00004220u;      /* fields default, branch off */
    cold.r[idx(Sdm845GpuccCxoCbcr)] = 0x00000000u;
    cold.r[idx(Sdm845GpuccGmuRcgCfg)] = 0x00000000u;      /* SRC = TCXO */
    cold.r[idx(Sdm845GpuccPll1L)] = SDM845_GPUCC_PLL1_L;
    cold.r[idx(Sdm845GpuccPll1Alpha)] = SDM845_GPUCC_PLL1_ALPHA;
    cold.r[idx(Sdm845GpuccPll1Status)] = 1u;              /* PLL1 locked */
    Sdm845GpuccIo io = io_of(&cold);
    Sdm845GpuccResult r;
    assert(Sdm845GpuccProbe(&io, &r) == Sdm845GpuccSuccess);
    assert(!r.cx_on && !r.gmu_branch_on && !r.cxo_branch_on && r.pll1_locked && !r.rcg_on_known_source);
    assert(Sdm845GpuccBringUp(&io, &r) == Sdm845GpuccClockNotLocked);
    assert(r.cx_on);
    assert((cold.r[idx(Sdm845GpuccCxGdscr)] & SDM845_GPUCC_CX_SW_COLLAPSE) == 0);
    assert(r.gmu_branch_on);
    assert((cold.r[idx(Sdm845GpuccCxGmuCbcr)] & SDM845_GPUCC_CBCR_WAKE_SLEEP_MASK) == SDM845_GPUCC_CBCR_WAKE_SLEEP);
    assert((cold.r[idx(Sdm845GpuccCxGmuCbcr)] & SDM845_GPUCC_CBCR_ENABLE) != 0);
    assert(r.cxo_branch_on);

    /* 2. Warm board: everything already up and the GMU clock on GPLL0_DIV -> success, no rewrites. */
    Fake warm; memset(&warm, 0, sizeof(warm));
    warm.r[idx(Sdm845GpuccCxGdscr)] = 0x80222000u;
    warm.r[idx(Sdm845GpuccCxStatus)] = SDM845_GPUCC_GDSC_PWR_ON;
    warm.r[idx(Sdm845GpuccCxGmuCbcr)] = 0x00004f21u;
    warm.r[idx(Sdm845GpuccCxoCbcr)] = 0x00000001u;
    warm.r[idx(Sdm845GpuccGmuRcgCfg)] = SDM845_GPUCC_RCG_SRC_GPLL0D;
    warm.r[idx(Sdm845GpuccPll1Status)] = 1u;
    Sdm845GpuccIo io2 = io_of(&warm);
    assert(Sdm845GpuccBringUp(&io2, &r) == Sdm845GpuccSuccess);
    assert(r.cx_on && r.gmu_branch_on && r.cxo_branch_on && r.rcg_on_known_source);
    assert(warm.writes == 0);

    /* 3. Argument checks. */
    assert(Sdm845GpuccProbe(NULL, &r) == Sdm845GpuccArgument);
    assert(Sdm845GpuccProbe(&io, NULL) == Sdm845GpuccArgument);
    Sdm845GpuccIo bad = {0};
    assert(Sdm845GpuccProbe(&bad, &r) == Sdm845GpuccArgument);

    puts("sdm845-gpucc: 3 scenarios passed");
    return 0;
}

