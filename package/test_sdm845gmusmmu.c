/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for Sdm845GmuSmmu.c against a fake SMMU register file built from this board's ID1. */
#include "Sdm845GmuSmmu.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct { uint32_t r[0x10000 / 4]; unsigned writes; } Fake;

static int f_read(void *cookie, size_t off, uint32_t *v)
{
    Fake *f = cookie;
    if (off + 4 > sizeof(f->r)) return -1;
    *v = f->r[off / 4];
    return 0;
}

static int f_write(void *cookie, size_t off, uint32_t v)
{
    Fake *f = cookie;
    if (off + 4 > sizeof(f->r)) return -1;
    f->r[off / 4] = v;
    ++f->writes;
    return 0;
}

static int f_barrier(void *cookie) { (void)cookie; return 0; }
static int f_wait(void *cookie, unsigned us) { (void)cookie; (void)us; return 0; }

int main(void)
{
    Fake f; memset(&f, 0, sizeof(f));
    f.r[0x000 / 4] = 0x00000000u;              /* ID0 */
    f.r[0x004 / 4] = 0x20008005u;              /* ID1: NUMCB 5, NUMS2CB 0, NUMPAGENDXB 2, 4K pages */
    Sdm845GmuSmmuIo io = {&f, f_read, f_write, f_barrier, f_wait};
    Sdm845GmuSmmuResult r;

    assert(Sdm845GmuSmmuProbe(&io, &r) == 1);
    assert(r.numcb == 5 && r.pgshift == 12 && r.numpage == 8 && r.cb_base == 0x8000 && r.cb_offset == 0x8000);

    Sdm845GmuSmmuConfig c = {
        4, 0, 0x00000000a8301000ull, SDM845_SMMU_CBAR_S1_TRANS_S2_BYPASS,
        SDM845_SMMU_SCTLR_DEFAULT, SDM845_SMMU_TCR_DEFAULT, SDM845_SMMU_TCR2_DEFAULT, 0x0000ff00u, 0x00000000u
    };
    assert(Sdm845GmuSmmuInstall(&io, &c, &r) == 1);
    assert(r.cbar_after == c.cbar && r.sctlr_after == c.sctlr && r.tcr_after == c.tcr && r.ttbr_after == 0xa8301000u);
    assert(r.smr_after == 0x80000004u && r.s2cr_after == 0u);
    assert(f.r[0x1000 / 4] == c.cbar);                    /* GR1 frame at +0x1000 */
    assert(f.r[(0x8000 + 0x020) / 4] == 0xa8301000u);     /* CB0 TTBR0 low word */
    assert(f.r[(0x8000 + 0x024) / 4] == 0x00000000u);     /* CB0 TTBR0 high word */

    /* The board-defaults helper fills the measured context and refuses what the install would. */
    Sdm845GmuSmmuConfig made;
    assert(Sdm845GmuSmmuConfiguration(0xa8301000ull, 4, 0, &made) == 1);
    assert(made.cbar == c.cbar && made.sctlr == c.sctlr && made.tcr == c.tcr && made.tcr2 == c.tcr2);
    assert(made.mair0 == 0x0000ff00u && made.mair1 == 0u && made.sid == 4u && made.cbndx == 0u);
    assert(Sdm845GmuSmmuConfiguration(0xa8301002ull, 4, 0, &made) == 0);
    assert(Sdm845GmuSmmuConfiguration(0xa8301000ull, 0x10000u, 0, &made) == 0);
    assert(Sdm845GmuSmmuConfiguration(0xa8301000ull, 4, 64, &made) == 0);

    /* A misaligned root table must be refused, and a bad bank index too. */
    Sdm845GmuSmmuConfig bad = c; bad.ttbr0 = 0xa8301802ull;
    assert(Sdm845GmuSmmuInstall(&io, &bad, &r) == 0);
    bad = c; bad.cbndx = 5;
    assert(Sdm845GmuSmmuInstall(&io, &bad, &r) == 0);

    /* Fault decode picks up FSR/FAR/FSYNR0/FAR from CB0. */
    f.r[(0x8000 + 0x058) / 4] = 0x00000402u;
    f.r[(0x8000 + 0x060) / 4] = 0x282fd000u;
    f.r[(0x8000 + 0x068) / 4] = 0x00000021u;
    assert(Sdm845GmuSmmuFault(&io, 0, &r) == 1);
    assert(r.fsr == 0x00000402u && r.far == 0x282fd000u && r.fsynr0 == 0x00000021u);

    puts("sdm845-gmu-smmu: geometry, defaults, install, refusals and fault decode passed");
    return 0;
}
