/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU SMMU (KGSL SMMU, 0x05040000) context programming for SDM845.
 *
 * Everything here is pinned by the format-1 probe's measurements on this exact board:
 *   - ID1 = 0x20008005 -> NUMCB 5, NUMS2CB 0, NUMPAGENDXB 2, pgshift 12, numpage 8,
 *     cb_base 0x8000; context bank n lives at (numpage + n) << pgshift.
 *   - GR1 frame is at smmu + (1 << pgshift) = +0x1000; CBAR(n) is dword 0 + n, CBA2R(n) is 0x800 + n.
 *   - CBAR = 0x0001f300: TYPE 1 = S1 translate / S2 bypass, S1_MEMATTR 0xf (write-back), BPSHCFG 3.
 *   - CB_SCTLR = 0x00001067: M | TRE | AFE | CFRE | CFIE | S1_ASIDPNE.
 *   - CB_TCR = 0x00803510 (T0SZ 16 -> 48-bit VA, IPS 0x35); CB_TCR2 = 0x00038011.
 *   - SMR0 = 0x80000004 (valid, SID 4), S2CR0 = 0x00000000 (TYPE 0 translate, CBNDX 0).
 *   - Writing SID 3 into SMR0 kills the machine (R359/R360), and so does S2CR0.TYPE = 1 (R363).
 *     Any configuration in which the CM3 can actually read its queue table also kills it; only the
 *     "read faults" configuration survives, which is why the fault path below is a first-class API.
 *
 * Slot 0 is not ours to take. SMR0 was already valid with SID 4 when the board code first read it (R358),
 * written by whatever ran before: the bootloader or the previous kernel. Install therefore scans the eight
 * stream-match slots, reuses the one that already routes the SID the caller asked for, and otherwise takes
 * the first invalid slot; it never overwrites a valid entry that routes a different stream, because the only
 * measurement anyone has of this register is that the wrong value in it stops the phone. A table with no
 * free and no matching slot is refused with no writes at all, and `smr_index` says which slot the install
 * used (0xffffffffu when it refused).
 *
 * The install order is the one the eleven-word plan in AdrenoSmmuCtxWordV1.c uses: CBA2R, CBAR,
 * TCR2, TCR, TTBR0, TTBR1, S1_MAIR0, S1_MAIR1, SCTLR; then the stream match registers and a TLBI. */
#ifndef SDM845_GMU_SMMU_H
#define SDM845_GMU_SMMU_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    Sdm845SmmuGr0Smr0 = 0x800,
    Sdm845SmmuGr0S2cr0 = 0xc00,
    Sdm845SmmuGr0Sgfsr = 0x48,
    Sdm845SmmuGr0Sgfar = 0x40,
    Sdm845SmmuGr0Tlbivmid = 0x64,
    Sdm845SmmuGr0Tlbiallnsnh = 0x68,
    Sdm845SmmuGr0Tlbgsync = 0x70,      /* sTLBGSYNC */
    Sdm845SmmuGr0Tlbgstatus = 0x74,    /* sTLBGSTATUS */
};

#define SDM845_SMMU_CBAR_S1_TRANS_S2_BYPASS 0x0001f300u
#define SDM845_SMMU_SCTLR_DEFAULT           0x00001067u
#define SDM845_SMMU_TCR_DEFAULT             0x00803510u
#define SDM845_SMMU_TCR2_DEFAULT            0x00038011u
#define SDM845_SMMU_S2CR_TRANS              0x00000000u
#define SDM845_SMMU_SMR_VALID               0x80000000u
/* A context-bank index of this value means "no bank was named": the install asks
 * Sdm845GmuSmmuSelectBank() where the caller's stream can live instead of programming bank 0. */
#define SDM845_SMMU_BANK_ANY                0xffffffffu

typedef struct {
    void *cookie;
    int (*read32)(void *cookie, size_t byte_offset, uint32_t *value);
    int (*write32)(void *cookie, size_t byte_offset, uint32_t value);
    int (*barrier)(void *cookie);
    int (*wait_us)(void *cookie, unsigned microseconds);
} Sdm845GmuSmmuIo;

typedef struct {
    uint32_t sid;        /* SMR id, 4 on this board */
    uint32_t cbndx;      /* 0 */
    uint64_t ttbr0;      /* root table physical address */
    uint32_t cbar, sctlr, tcr, tcr2, mair0, mair1;
} Sdm845GmuSmmuConfig;

typedef struct {
    uint32_t id0, id1, pgshift, numpage, numcb, cb_base, cb_offset;
    uint32_t smr_before, s2cr_before, cbar_before, sctlr_before, ttbr_before;
    uint32_t smr_after, s2cr_after, cbar_after, sctlr_after, ttbr_after, tcr_after, tcr2_after;
    uint32_t smr_index;       /* the stream-match slot the install used; 0xffffffffu when it refused */
    unsigned smr_scanned;     /* how many slots it looked at before deciding */
    uint32_t cbndx;           /* the context bank the install programmed (the chosen one when it was ANY) */
    unsigned bank_scanned;    /* how many banks the selector looked at before deciding */
    uint32_t sgfsr, sgfar, fsr, fsynr0, far;
    unsigned tlbi_polls;
} Sdm845GmuSmmuResult;

/* Read the geometry and the current context-bank state; changes nothing. */
int Sdm845GmuSmmuProbe(const Sdm845GmuSmmuIo *io, Sdm845GmuSmmuResult *result);

/* Choose the stream-match slot `sid` would take, without writing anything: an entry that already routes
 * exactly this SID is reused, else the first invalid entry, else *slot = 0xffffffffu and 0 returns. The
 * caller that only needs the slot (a second context deciding where its own stream can live) uses this
 * instead of copying the rule; Sdm845GmuSmmuInstall() uses it too, so there is one rule. */
int Sdm845GmuSmmuSelectSlot(const Sdm845GmuSmmuIo *io, uint32_t sid, uint32_t *slot, unsigned *scanned);

/* Choose the context bank `sid` should be routed to, without writing anything: the bank a live entry that
 * already routes exactly this SID names is reused, else the lowest bank no live entry names, else
 * *bank = 0xffffffffu and 0 returns. A context bank is not the payload's to pick either: the machine was found
 * with SMR0/S2CR0 routing stream 4 into bank 0 (see the header note), so programming bank 0 would replace a
 * translation this board did not install. `scanned` reports how many slots were read. */
int Sdm845GmuSmmuSelectBank(const Sdm845GmuSmmuIo *io, uint32_t sid, uint32_t *bank, unsigned *scanned);

/* Program context bank `cbndx`, route `sid` to it and synchronise the TLB. Every write is read back
 * into the result; a mismatch returns 0. The stream-match entry is chosen, not assumed: see the slot rule
 * above. `cbndx` may be SDM845_SMMU_BANK_ANY, in which case the bank comes from Sdm845GmuSmmuSelectBank()
 * and the one that was programmed is reported in result->cbndx. */
int Sdm845GmuSmmuInstall(const Sdm845GmuSmmuIo *io, const Sdm845GmuSmmuConfig *config, Sdm845GmuSmmuResult *result);

/* Decode the last fault of a context bank (FSR/FAR/FSYNR0). */
int Sdm845GmuSmmuFault(const Sdm845GmuSmmuIo *io, unsigned cbndx, Sdm845GmuSmmuResult *result);

/* Fill the single context this board routes its GMU stream into, from the constants the board tests measured:
 * CBAR S1 translate/S2 bypass, the SCTLR/TCR/TCR2 defaults, MAIR0 0x0000ff00 (attribute index 1 = Normal
 * non-cacheable, which is what the GMU's buffers are mapped as) and MAIR1 0. Refuses a ttbr0 that is not 4 KiB
 * aligned, a sid above 0xffff and a cbndx above 63. Returns 1 on success and leaves *out untouched otherwise. */
int Sdm845GmuSmmuConfiguration(uint64_t ttbr0, uint32_t sid, unsigned cbndx, Sdm845GmuSmmuConfig *out);

#ifdef __cplusplus
}
#endif
#endif
