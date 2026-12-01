/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Sdm845GmuSmmuTable.h -- the page tables the GMU's context bank was missing.
 *
 * Sdm845GmuSmmuConfiguration takes a ttbr0 and writes it into the context bank, and
 * Sdm845GpuProbePlan takes the same value from its caller. Until this module, only the
 * driver's C++ side could produce one (kits/ArmSmmu4K through the live context), so a
 * board-only probe -- the payload, or a kernel hook with no IOKit service behind it --
 * had no way to install the context the cold start needs before its firmware executes.
 *
 * The builder is the kit's, not a second copy: ArmSmmu4KBuild writes the tables, this
 * module decides which four spans they describe and hands back the root address.
 *
 * What it does not do: allocate, map MMIO, clean caches or activate anything. The pool is
 * the caller's, physically contiguous and 4 KiB aligned, and the caller owns the CPU/physical
 * relation the tables claim -- exactly the contract kits/ArmSmmu4K/ArmSmmu4K.h states.
 */
#ifndef SDM845_GMU_SMMU_TABLE_H
#define SDM845_GMU_SMMU_TABLE_H

#include <stddef.h>
#include <stdint.h>

#include "Sdm845Gmu.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The IOVAs the board's windows live at are 32-bit (Sdm845GmuBoardConfig.h refuses anything that
 * does not fit), so a 32-bit input profile describes them all; the output side covers the
 * phone's 0x80000000..0x1fd4a0000 DRAM, which needs 33 bits of a 40-bit profile. */
#define SDM845_GMU_SMMU_TABLE_INPUT_BITS 32u
#define SDM845_GMU_SMMU_TABLE_OUTPUT_BITS 40u
/* A pool below this cannot hold even a root and one table; anything larger is described by the
 * kit's own capacity check rather than by a second estimate here. */
#define SDM845_GMU_SMMU_TABLE_MIN_POOL_BYTES 0x2000u
#define SDM845_GMU_SMMU_TABLE_PAGE_BYTES 0x1000u
/* MAIR attribute index the kit returns for a normal-memory leaf: ArmSmmu4KResult.mair keeps
 * non-cacheable at index 0 and write-back at index 1, and Sdm845GmuSmmuConfiguration programs
 * MAIR0 = 0x0000ff00, so the write-back index is the one this board's context already uses. */
#define SDM845_GMU_SMMU_TABLE_MAIR_INDEX_WRITEBACK 1u

typedef enum {
    Sdm845GmuSmmuTableSuccess = 0,
    Sdm845GmuSmmuTableArgument, /* null pointer, zero ranges, a page-unaligned span */
    Sdm845GmuSmmuTableBadArena, /* pool null, not 4 KiB aligned in CPU or physical space, too small */
    Sdm845GmuSmmuTableBadRange, /* the kit refused the ranges: overlap, alias or an out-of-profile IOVA */
    Sdm845GmuSmmuTableCapacity  /* the pool could not hold the tables the ranges need */
} Sdm845GmuSmmuTableStatus;

typedef struct {
    void *pool;              /* caller-owned contiguous storage, 4 KiB aligned */
    uint32_t pool_bytes;     /* SDM845_GMU_SMMU_TABLE_MIN_POOL_BYTES or more */
    uint64_t pool_physical;  /* the physical address the SMMU will walk */
} Sdm845GmuSmmuTableArena;

typedef struct {
    uint64_t iova;
    uint64_t physical;
    uint32_t bytes;          /* 4 KiB multiple */
} Sdm845GmuSmmuTableRange;

typedef struct {
    uint64_t root_physical;  /* the ttbr0 value Sdm845GmuSmmuConfiguration takes */
    uint64_t mair;           /* the kit's MAIR for the leaves it wrote */
    uint32_t mair0;          /* mair's low word: what MAIR0 must be for these leaves */
    uint32_t mair1;
    uint32_t table_pages;
    uint32_t leaf_pages;
    unsigned start_level;
    uint64_t table_bytes;    /* table_pages * 4 KiB, the part of the pool the kit wrote */
} Sdm845GmuSmmuTable;

/* Describe the caller's ranges with one set of tables in the caller's pool. Nothing is written
 * to *out unless the build succeeded; the ranges must be sorted and disjoint (the kit's rule). */
Sdm845GmuSmmuTableStatus Sdm845GmuSmmuTableBuild(const Sdm845GmuSmmuTableArena *arena,
                                                 const Sdm845GmuSmmuTableRange *ranges,
                                                 size_t count, Sdm845GmuSmmuTable *out);

/* The same for the four spans of a config whose CPU addresses ARE the physical ones -- the
 * payload case, where the firmware and the kernel run with V == P for the region it reserved.
 * A driver that maps its arena somewhere else must use Sdm845GmuSmmuTableBuild with the
 * physical addresses it knows. Returns in *mapped how many spans were described (a null span
 * is skipped: a legacy a630 config carries no icache and no dummy page). */
Sdm845GmuSmmuTableStatus Sdm845GmuSmmuTableFromConfig(const Sdm845GmuSmmuTableArena *arena,
                                                      const Sdm845GmuConfig *config,
                                                      size_t *mapped, Sdm845GmuSmmuTable *out);

#ifdef __cplusplus
}
#endif

#endif
