/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU SMMU context programming -- see Sdm845GmuSmmu.h for the measured constants. */
#include "Sdm845GmuSmmu.h"

static int rd(const Sdm845GmuSmmuIo *io, size_t off, uint32_t *v)
{
    uint32_t value = 0;
    int ok = io->read32(io->cookie, off, &value);
    *v = value;
    return ok;
}

static int wr(const Sdm845GmuSmmuIo *io, size_t off, uint32_t v)
{
    return io->write32(io->cookie, off, v);
}

static int geometry(const Sdm845GmuSmmuIo *io, Sdm845GmuSmmuResult *r)
{
    if (rd(io, 0x000u, &r->id0) || rd(io, 0x004u, &r->id1)) return -1;
    r->numcb = r->id1 & 0xffu;
    r->pgshift = (r->id1 & (1u << 31)) ? 16u : 12u;
    uint32_t numpage_shift = (r->id1 >> 28) & 0x7u;
    r->numpage = 1u << (numpage_shift + 1u);
    r->cb_base = r->numpage << r->pgshift;
    if (r->numcb == 0u || r->numcb > 16u) return -1;
    return 0;
}

static size_t cb(const Sdm845GmuSmmuResult *r, unsigned cbndx)
{
    return ((size_t)r->numpage + cbndx) << r->pgshift;
}

int Sdm845GmuSmmuProbe(const Sdm845GmuSmmuIo *io, Sdm845GmuSmmuResult *r)
{
    if (!r) return 0;
    *r = (Sdm845GmuSmmuResult){0};
    if (!io || !io->read32 || !io->write32 || !io->barrier || !io->wait_us) return 0;
    if (geometry(io, r)) return 0;
    r->cb_offset = (uint32_t)cb(r, 0);
    size_t gr1 = 1u << r->pgshift;
    if (rd(io, Sdm845SmmuGr0Smr0, &r->smr_before) || rd(io, Sdm845SmmuGr0S2cr0, &r->s2cr_before) ||
        rd(io, gr1 + 0x000u, &r->cbar_before) || rd(io, cb(r, 0) + 0x000u, &r->sctlr_before) ||
        rd(io, cb(r, 0) + 0x020u, &r->ttbr_before))
        return 0;
    return 1;
}

int Sdm845GmuSmmuSelectSlot(const Sdm845GmuSmmuIo *io, uint32_t sid, uint32_t *slot, unsigned *scanned)
{
    unsigned index = 0, used = 0xffffffffu, looked = 0;
    if (!io || !io->read32 || !slot) return 0;
    *slot = 0xffffffffu;
    if (scanned) *scanned = 0;
    /* Every entry is read, not just up to the first free one: a match further down the table is still
     * better than taking a free slot, because it leaves the routing the machine already had. */
    for (index = 0; index < 8u; ++index) {
        uint32_t smr = 0, s2cr = 0;
        ++looked;
        if (rd(io, Sdm845SmmuGr0Smr0 + index * 4u, &smr) ||
            rd(io, Sdm845SmmuGr0S2cr0 + index * 4u, &s2cr))
            return 0;
        (void)s2cr;
        if ((smr & SDM845_SMMU_SMR_VALID) && (smr & 0xffffu) == (sid & 0xffffu)) {
            used = index;
            break;
        }
        if (!(smr & SDM845_SMMU_SMR_VALID) && used == 0xffffffffu)
            used = index;
    }
    if (scanned) *scanned = looked;
    *slot = used;
    return used != 0xffffffffu;
}

int Sdm845GmuSmmuSelectBank(const Sdm845GmuSmmuIo *io, uint32_t sid, uint32_t *bank, unsigned *scanned)
{
    Sdm845GmuSmmuResult probe;
    uint32_t used[8] = {0};
    unsigned index = 0, looked = 0;
    if (!io || !io->read32 || !bank) return 0;
    *bank = SDM845_SMMU_BANK_ANY;
    if (scanned) *scanned = 0;
    if (!Sdm845GmuSmmuProbe(io, &probe) || probe.numcb == 0u) return 0;
    /* Only a slot with a valid SMR routes a stream, and only its S2CR names the bank that stream reaches;
     * an invalid SMR's S2CR may hold anything and says nothing about ownership. */
    for (index = 0; index < 8u; ++index) {
        uint32_t smr = 0, s2cr = 0, entry_bank = 0;
        ++looked;
        if (rd(io, Sdm845SmmuGr0Smr0 + index * 4u, &smr) ||
            rd(io, Sdm845SmmuGr0S2cr0 + index * 4u, &s2cr))
            return 0;
        if (!(smr & SDM845_SMMU_SMR_VALID)) continue;
        entry_bank = s2cr & 0xffu;
        if ((smr & 0xffffu) == (sid & 0xffffu)) {
            if (scanned) *scanned = looked;
            if (entry_bank >= probe.numcb) return 0;
            *bank = entry_bank;
            return 1;
        }
        if (entry_bank < 8u) used[entry_bank] = 1u;
    }
    for (index = 0; index < probe.numcb && index < 8u; ++index) {
        if (!used[index]) {
            *bank = index;
            break;
        }
    }
    if (scanned) *scanned = looked;
    return *bank != SDM845_SMMU_BANK_ANY;
}

int Sdm845GmuSmmuInstall(const Sdm845GmuSmmuIo *io, const Sdm845GmuSmmuConfig *c, Sdm845GmuSmmuResult *r)
{
    uint32_t cbndx = 0;
    if (!io || !c || !r) return 0;
    if (!Sdm845GmuSmmuProbe(io, r)) return 0;
    cbndx = c->cbndx;
    r->bank_scanned = 0;
    if (cbndx == SDM845_SMMU_BANK_ANY) {
        unsigned bank_scanned = 0;
        if (!Sdm845GmuSmmuSelectBank(io, c->sid, &cbndx, &bank_scanned)) {
            r->cbndx = SDM845_SMMU_BANK_ANY;
            r->bank_scanned = bank_scanned;
            return 0;
        }
        r->bank_scanned = bank_scanned;
    }
    if (cbndx >= r->numcb || (c->ttbr0 & 0xfffull)) return 0;
    r->cbndx = cbndx;
    size_t gr1 = 1u << r->pgshift;
    size_t bank = cb(r, cbndx);

    /* The stream-match slot is chosen before anything is written: a table with no free slot and no
     * matching entry must refuse without having reprogrammed the context bank first. */
    /* Stream match: SID -> bank. Slot 0 is not ours: the machine was found with SMR0 already valid for
     * SID 4, and writing a different SID there is one of the two writes the probe recorded as fatal. Scan
     * for the slot that already routes this SID, else the first invalid one; never overwrite a valid entry
     * that routes a different stream. The context bank is not the slot: one bank can be reached by several
     * streams and the register index is the stream's, not the bank's. */
    {
        uint32_t used = 0xffffffffu;
        unsigned scanned = 0;
        const int chosen = Sdm845GmuSmmuSelectSlot(io, c->sid, &used, &scanned);
        r->smr_scanned = scanned;
        r->smr_index = used;
        if (!chosen)
            return 0;
        if (wr(io, Sdm845SmmuGr0Smr0 + used * 4u, SDM845_SMMU_SMR_VALID | (c->sid & 0xffffu)) ||
            wr(io, Sdm845SmmuGr0S2cr0 + used * 4u, (cbndx & 0xffu)) ||
            io->barrier(io->cookie))
            return 0;
    }

    /* The eleven-word order: CBA2R, CBAR, TCR2, TCR, TTBR0, TTBR1, S1_MAIR0, S1_MAIR1, SCTLR. */
    if (wr(io, gr1 + 0x800u + cbndx * 4u, 0x00000001u) ||       /* CBA2R: VA64 */
        wr(io, gr1 + 0x000u + cbndx * 4u, c->cbar) ||
        wr(io, bank + 0x010u, c->tcr2) ||
        wr(io, bank + 0x030u, c->tcr) ||
        wr(io, bank + 0x020u, (uint32_t)(c->ttbr0 & 0xffffffffu)) ||
        wr(io, bank + 0x024u, (uint32_t)(c->ttbr0 >> 32)) ||
        wr(io, bank + 0x028u, 0u) || wr(io, bank + 0x02cu, 0u) ||
        wr(io, bank + 0x038u, c->mair0) || wr(io, bank + 0x03cu, c->mair1) ||
        wr(io, bank + 0x000u, c->sctlr) || io->barrier(io->cookie))
        return 0;

    /* Invalidate, then wait for the sync to complete (sTLBGSTATUS bit 0 clear). */
    if (wr(io, Sdm845SmmuGr0Tlbiallnsnh, 1u) || wr(io, Sdm845SmmuGr0Tlbgsync, 1u) || io->barrier(io->cookie))
        return 0;
    for (r->tlbi_polls = 0; r->tlbi_polls < 1000u; ++r->tlbi_polls) {
        uint32_t status = 0;
        if (rd(io, Sdm845SmmuGr0Tlbgstatus, &status)) return 0;
        if (!(status & 1u)) break;
        if (io->wait_us(io->cookie, 10)) return 0;
    }

    /* Read everything back. */
    if (rd(io, gr1 + 0x000u + cbndx * 4u, &r->cbar_after) ||
        rd(io, bank + 0x000u, &r->sctlr_after) || rd(io, bank + 0x020u, &r->ttbr_after) ||
        rd(io, bank + 0x030u, &r->tcr_after) || rd(io, bank + 0x010u, &r->tcr2_after) ||
        rd(io, Sdm845SmmuGr0Smr0 + r->smr_index * 4u, &r->smr_after) ||
        rd(io, Sdm845SmmuGr0S2cr0 + r->smr_index * 4u, &r->s2cr_after))
        return 0;
    return r->cbar_after == c->cbar && r->sctlr_after == c->sctlr &&
           r->ttbr_after == (uint32_t)(c->ttbr0 & 0xffffffffu) && r->tcr_after == c->tcr &&
           r->tcr2_after == c->tcr2 && r->smr_after == (SDM845_SMMU_SMR_VALID | (c->sid & 0xffffu)) &&
           r->s2cr_after == (cbndx & 0xffu);
}

int Sdm845GmuSmmuFault(const Sdm845GmuSmmuIo *io, unsigned cbndx, Sdm845GmuSmmuResult *r)
{
    if (!io || !r) return 0;
    if (!Sdm845GmuSmmuProbe(io, r)) return 0;
    if (cbndx >= r->numcb) return 0;
    size_t bank = cb(r, cbndx);
    if (rd(io, bank + 0x058u, &r->fsr) || rd(io, bank + 0x060u, &r->far) ||
        rd(io, bank + 0x068u, &r->fsynr0) || rd(io, Sdm845SmmuGr0Sgfsr, &r->sgfsr) ||
        rd(io, Sdm845SmmuGr0Sgfar, &r->sgfar))
        return 0;
    return 1;
}

int Sdm845GmuSmmuConfiguration(uint64_t ttbr0, uint32_t sid, unsigned cbndx, Sdm845GmuSmmuConfig *out)
{
    /* [PORT] the board tests' 0xa8301000 root table, arm-smmu's CBAR/SCTLR/TCR/TCR2 defaults, and MAIR0
     * keeping Normal non-cacheable at attribute index 1 (the GMU's buffers are mapped without IOMMU_CACHE). */
    if (!out || (ttbr0 & 0xfffull) || sid > 0xffffu || cbndx > 63) return 0;
    out->sid = sid;
    out->cbndx = cbndx;
    out->ttbr0 = ttbr0;
    out->cbar = SDM845_SMMU_CBAR_S1_TRANS_S2_BYPASS;
    out->sctlr = SDM845_SMMU_SCTLR_DEFAULT;
    out->tcr = SDM845_SMMU_TCR_DEFAULT;
    out->tcr2 = SDM845_SMMU_TCR2_DEFAULT;
    out->mair0 = 0x0000ff00u;
    out->mair1 = 0x00000000u;
    return 1;
}

