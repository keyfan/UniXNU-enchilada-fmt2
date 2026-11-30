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

    /* The stream-match slot is chosen, never assumed: slot 0 was found valid for SID 4 on this machine,
     * and the probe recorded a fatal write there when the SID changed. A different SID must take the next
     * free slot and leave slot 0 exactly as it was. */
    {
        Fake g; memset(&g, 0, sizeof(g));
        g.r[0x000 / 4] = 0x00000000u; g.r[0x004 / 4] = 0x20008005u;
        g.r[0x800 / 4] = 0x80000004u; g.r[0xc00 / 4] = 0x00000000u;
        Sdm845GmuSmmuIo gio = {&g, f_read, f_write, f_barrier, f_wait};
        Sdm845GmuSmmuResult gr;
        Sdm845GmuSmmuConfig gc = c; gc.sid = 5;
        assert(Sdm845GmuSmmuInstall(&gio, &gc, &gr) == 1);
        /* All eight slots are read: a match further down the table is still better than
         * taking a free slot, because it leaves the routing the machine already had. */
        assert(gr.smr_index == 1u && gr.smr_scanned == 8u);
        assert(g.r[0x800 / 4] == 0x80000004u);
        assert(g.r[0x804 / 4] == 0x80000005u && g.r[0xc04 / 4] == 0u);
        assert(gr.smr_after == 0x80000005u && gr.s2cr_after == 0u);
    }
    /* The same SID reuses the slot that already routes it instead of growing the table. */
    {
        Fake g; memset(&g, 0, sizeof(g));
        g.r[0x000 / 4] = 0x00000000u; g.r[0x004 / 4] = 0x20008005u;
        g.r[0x800 / 4] = 0x80000004u; g.r[0xc00 / 4] = 0x00000000u;
        Sdm845GmuSmmuIo gio = {&g, f_read, f_write, f_barrier, f_wait};
        Sdm845GmuSmmuResult gr;
        Sdm845GmuSmmuConfig gc = c; gc.sid = 4;
        assert(Sdm845GmuSmmuInstall(&gio, &gc, &gr) == 1);
        assert(gr.smr_index == 0u && gr.smr_scanned == 1u);
        assert(g.r[0x800 / 4] == 0x80000004u);
        assert(g.r[0x804 / 4] == 0u);
    }
    /* A table with no free slot and no match is refused before any write. */
    {
        Fake g; memset(&g, 0, sizeof(g));
        g.r[0x000 / 4] = 0x00000000u; g.r[0x004 / 4] = 0x20008005u;
        unsigned s;
        for (s = 0; s < 8u; ++s) {
            g.r[(0x800 + s * 4) / 4] = 0x80000000u | (0x10u + s);
            g.r[(0xc00 + s * 4) / 4] = s % 5u;
        }
        Sdm845GmuSmmuIo gio = {&g, f_read, f_write, f_barrier, f_wait};
        Sdm845GmuSmmuResult gr;
        Sdm845GmuSmmuConfig gc = c; gc.sid = 5;
        const unsigned before = g.writes;
        assert(Sdm845GmuSmmuInstall(&gio, &gc, &gr) == 0);
        assert(gr.smr_index == 0xffffffffu && gr.smr_scanned == 8u);
        assert(g.writes == before);
        assert(g.r[0x800 / 4] == 0x80000010u);
    }
    /* The selector is the one rule, and it reads: a caller that only needs a slot (the GPU context's
     * stream 0 in the driver) must not be able to get one by writing anything. */
    {
        Fake g; memset(&g, 0, sizeof(g));
        unsigned scanned = 0;
        uint32_t slot = 0;
        Sdm845GmuSmmuIo gio = {&g, f_read, f_write, f_barrier, f_wait};
        assert(Sdm845GmuSmmuSelectSlot(&gio, 5u, &slot, &scanned) == 1);
        assert(slot == 0u && scanned == 8u && g.writes == 0u);
        g.r[0x800 / 4] = 0x80000004u;
        assert(Sdm845GmuSmmuSelectSlot(&gio, 5u, &slot, &scanned) == 1);
        assert(slot == 1u && scanned == 8u && g.writes == 0u);
        assert(Sdm845GmuSmmuSelectSlot(&gio, 4u, &slot, &scanned) == 1);
        assert(slot == 0u && scanned == 1u && g.writes == 0u);
        g.r[0x80c / 4] = 0x80000005u;
        assert(Sdm845GmuSmmuSelectSlot(&gio, 5u, &slot, &scanned) == 1);
        assert(slot == 3u && scanned == 4u && g.writes == 0u);
        {
            unsigned s;
            for (s = 0; s < 8u; ++s) g.r[(0x800 + s * 4) / 4] = 0x80000000u | (0x20u + s);
        }
        assert(Sdm845GmuSmmuSelectSlot(&gio, 5u, &slot, &scanned) == 0);
        assert(slot == 0xffffffffu && scanned == 8u && g.writes == 0u);
    }
    /* The context bank is chosen from the live table for the same reason the slot is: bank 0 already
     * routes stream 4 on this machine, so programming it would replace a translation the board did not
     * install. The selector reads only, and the install honours SDM845_SMMU_BANK_ANY. */
    {
        Fake g; memset(&g, 0, sizeof(g));
        unsigned scanned = 0;
        uint32_t bank = 0;
        Sdm845GmuSmmuIo gio = {&g, f_read, f_write, f_barrier, f_wait};
        g.r[0x004 / 4] = 0x20008005u;
        assert(Sdm845GmuSmmuSelectBank(&gio, 5u, &bank, &scanned) == 1);
        assert(bank == 0u && scanned == 8u && g.writes == 0u);
        /* Bank 0 now routes stream 4, so stream 5 takes the lowest bank nobody names. */
        g.r[0x800 / 4] = 0x80000004u;
        g.r[0xc00 / 4] = 0x00000000u;
        assert(Sdm845GmuSmmuSelectBank(&gio, 5u, &bank, &scanned) == 1);
        assert(bank == 1u && scanned == 8u && g.writes == 0u);
        /* An entry that already routes the caller's own SID keeps its bank, wherever it is. */
        assert(Sdm845GmuSmmuSelectBank(&gio, 4u, &bank, &scanned) == 1);
        assert(bank == 0u && scanned == 1u && g.writes == 0u);
        g.r[0x808 / 4] = 0x80000005u;
        g.r[0xc08 / 4] = 0x00000002u;
        assert(Sdm845GmuSmmuSelectBank(&gio, 5u, &bank, &scanned) == 1);
        assert(bank == 2u && scanned == 3u && g.writes == 0u);
        /* Every bank the ID1 reports is named by a live entry: refuse before any write. */
        {
            unsigned s;
            for (s = 0; s < 5u; ++s) {
                g.r[(0x800 + s * 4) / 4] = 0x80000000u | (0x10u + s);
                g.r[(0xc00 + s * 4) / 4] = s;
            }
        }
        assert(Sdm845GmuSmmuSelectBank(&gio, 5u, &bank, &scanned) == 0);
        assert(bank == SDM845_SMMU_BANK_ANY && scanned == 8u && g.writes == 0u);
        /* The install asks the selector when the caller names no bank, and reports the one it used. */
        {
            Fake h; memset(&h, 0, sizeof(h));
            Sdm845GmuSmmuIo hio = {&h, f_read, f_write, f_barrier, f_wait};
            Sdm845GmuSmmuResult hr;
            Sdm845GmuSmmuConfig hc = c;
            h.r[0x004 / 4] = 0x20008005u;
            h.r[0x800 / 4] = 0x80000004u;
            hc.sid = 5u;
            hc.cbndx = SDM845_SMMU_BANK_ANY;
            assert(Sdm845GmuSmmuInstall(&hio, &hc, &hr) == 1);
            assert(hr.cbndx == 1u && hr.bank_scanned == 8u && hr.smr_index == 1u);
            assert(h.r[0x1004 / 4] == hc.cbar);                 /* CBAR(1) */
            assert(h.r[(0x9000 + 0x020) / 4] == 0xa8301000u);   /* CB1 TTBR0 low word */
            assert(h.r[0x800 / 4] == 0x80000004u);              /* stream 4 untouched */
        }
    }
    /* The GPU context's stream 0 must not land on the GMU's bank either: the GMU install chose bank 1
     * because stream 4 already names bank 0, and the selector for stream 0 must skip both live banks and
     * answer bank 2. Two contexts on one bank would have the second program replace the first's page
     * tables through ArmSmmu4K's prepare/program pair. */
    {
        Fake g; memset(&g, 0, sizeof(g));
        unsigned scanned = 0;
        uint32_t bank = 0;
        Sdm845GmuSmmuIo gio = {&g, f_read, f_write, f_barrier, f_wait};
        g.r[0x004 / 4] = 0x20008005u;
        g.r[0x800 / 4] = 0x80000004u; g.r[0xc00 / 4] = 0x00000000u;
        g.r[0x804 / 4] = 0x80000005u; g.r[0xc04 / 4] = 0x00000001u;
        assert(Sdm845GmuSmmuSelectBank(&gio, 0u, &bank, &scanned) == 1);
        assert(bank == 2u && scanned == 8u && g.writes == 0u);
    }
    puts("sdm845-gmu-smmu: geometry, defaults, install, the selector, refusals and fault decode passed");
    return 0;
}
