/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Sdm845GmuSmmuTable.c -- build the GMU context's stage-1 tables with the kit's builder.
 *
 * The join this module owns is small on purpose: it checks the two things the kit cannot
 * know (that the caller's spans are page-aligned, and that they fit the 32-bit input
 * profile this board's IOVAs live in), translates them into ArmSmmu4KRange records, and
 * lets ArmSmmu4KBuild write the tables and decide capacity. A private table walker here
 * would be a second implementation of the thing the driver already trusts, and the two
 * would disagree at the first profile change.
 *
 * The leaf attributes are the ones the installed context already names: the kit keeps
 * non-cacheable at MAIR0 index 0 and write-back at index 1, Sdm845GmuSmmuConfiguration
 * programs MAIR0 = 0x0000ff00 (index 1 = Normal, outer and inner write-back, non-transient),
 * and these spans are coherent buffers the CPU and the CM3 both touch, so the leaves select
 * index 1 and outer sharing rather than device memory.
 */

#include "Sdm845GmuSmmuTable.h"

#include <stddef.h>
#include <stdint.h>

#include "ArmSmmu4K.h"

#define SDM845_GMU_SMMU_TABLE_MAX_RANGES 8u
#define SDM845_GMU_SMMU_TABLE_INPUT_LIMIT (UINT64_C(1) << SDM845_GMU_SMMU_TABLE_INPUT_BITS)
#define SDM845_GMU_SMMU_TABLE_OUTPUT_LIMIT (UINT64_C(1) << SDM845_GMU_SMMU_TABLE_OUTPUT_BITS)
#define SDM845_GMU_SMMU_TABLE_PAGE_SHIFT 12u
#define SDM845_GMU_SMMU_TABLE_PAGE_MASK (SDM845_GMU_SMMU_TABLE_PAGE_BYTES - 1u)

static int page_aligned(uint64_t value)
{
    return (value & SDM845_GMU_SMMU_TABLE_PAGE_MASK) == 0u;
}

/* One span's shape, checked before the kit sees it: a span the caller cannot describe is an
 * Argument here rather than a kit range error that names no span. */
static Sdm845GmuSmmuTableStatus check_range(const Sdm845GmuSmmuTableRange *range)
{
    const uint64_t bytes = range->bytes;

    if (!bytes || !page_aligned(bytes)) return Sdm845GmuSmmuTableArgument;
    if (!page_aligned(range->iova) || !page_aligned(range->physical)) return Sdm845GmuSmmuTableArgument;
    if (range->iova + bytes > SDM845_GMU_SMMU_TABLE_INPUT_LIMIT) return Sdm845GmuSmmuTableArgument;
    if (range->physical + bytes > SDM845_GMU_SMMU_TABLE_OUTPUT_LIMIT) return Sdm845GmuSmmuTableArgument;
    return Sdm845GmuSmmuTableSuccess;
}

static Sdm845GmuSmmuTableStatus kit_failure(ArmSmmu4KStatus status)
{
    switch (status) {
    case ArmSmmu4KCapacity:
        return Sdm845GmuSmmuTableCapacity;
    case ArmSmmu4KArgument:
    case ArmSmmu4KBadRange:
    case ArmSmmu4KOverlap:
    case ArmSmmu4KUnsupported:
    case ArmSmmu4KBudget:
        return Sdm845GmuSmmuTableBadRange;
    default:
        return Sdm845GmuSmmuTableBadRange;
    }
}

Sdm845GmuSmmuTableStatus Sdm845GmuSmmuTableBuild(const Sdm845GmuSmmuTableArena *arena,
                                                 const Sdm845GmuSmmuTableRange *ranges,
                                                 size_t count, Sdm845GmuSmmuTable *out)
{
    ArmSmmu4KRange kit_ranges[SDM845_GMU_SMMU_TABLE_MAX_RANGES];
    ArmSmmu4KConfig config;
    ArmSmmu4KResult result;
    size_t leaf_budget = 0;
    size_t index;

    if (!arena || !arena->pool || !ranges || !count || !out) return Sdm845GmuSmmuTableArgument;
    if (count > SDM845_GMU_SMMU_TABLE_MAX_RANGES) return Sdm845GmuSmmuTableArgument;
    if (arena->pool_bytes < SDM845_GMU_SMMU_TABLE_MIN_POOL_BYTES) return Sdm845GmuSmmuTableBadArena;
    if (!page_aligned(arena->pool_bytes)) return Sdm845GmuSmmuTableBadArena;
    if (!page_aligned(arena->pool_physical)) return Sdm845GmuSmmuTableBadArena;
    if (((uintptr_t)arena->pool & SDM845_GMU_SMMU_TABLE_PAGE_MASK) != 0u) return Sdm845GmuSmmuTableBadArena;

    for (index = 0; index < count; ++index) {
        const Sdm845GmuSmmuTableStatus shape = check_range(&ranges[index]);
        if (shape != Sdm845GmuSmmuTableSuccess) return shape;
        kit_ranges[index].iova = ranges[index].iova;
        kit_ranges[index].physical = ranges[index].physical;
        kit_ranges[index].bytes = ranges[index].bytes;
        kit_ranges[index].permissions = ArmSmmu4KRead | ArmSmmu4KWrite;
        kit_ranges[index].writeback = 1u;      /* MAIR index 1: Normal write-back */
        kit_ranges[index].shareability = 2u;   /* outer shareable: the CM3 is outside the CPU's inner share domain */
        leaf_budget += ranges[index].bytes >> SDM845_GMU_SMMU_TABLE_PAGE_SHIFT;
    }

    config.input_bits = SDM845_GMU_SMMU_TABLE_INPUT_BITS;
    config.output_bits = SDM845_GMU_SMMU_TABLE_OUTPUT_BITS;
    config.table_physical = arena->pool_physical;
    config.leaf_budget = leaf_budget;

    result.root_physical = 0u;
    result.mair = 0u;
    result.table_pages = 0u;
    result.leaf_pages = 0u;
    result.start_level = 0u;
    result.upper_region = 0u;

    {
        const ArmSmmu4KStatus built = ArmSmmu4KBuild(&config, kit_ranges, count,
                                                    (uint64_t *)arena->pool,
                                                    (size_t)(arena->pool_bytes >> SDM845_GMU_SMMU_TABLE_PAGE_SHIFT),
                                                    &result);
        if (built != ArmSmmu4KSuccess) return kit_failure(built);
    }

    if (!result.root_physical || result.root_physical != arena->pool_physical) return Sdm845GmuSmmuTableBadRange;
    if (!result.table_pages) return Sdm845GmuSmmuTableBadRange;

    out->root_physical = result.root_physical;
    out->mair = result.mair;
    out->mair0 = (uint32_t)(result.mair & 0xffffffffu);
    out->mair1 = (uint32_t)(result.mair >> 32);
    out->table_pages = (uint32_t)result.table_pages;
    out->leaf_pages = (uint32_t)result.leaf_pages;
    out->start_level = result.start_level;
    out->table_bytes = (uint64_t)result.table_pages << SDM845_GMU_SMMU_TABLE_PAGE_SHIFT;
    return Sdm845GmuSmmuTableSuccess;
}

Sdm845GmuSmmuTableStatus Sdm845GmuSmmuTableFromConfig(const Sdm845GmuSmmuTableArena *arena,
                                                      const Sdm845GmuConfig *config,
                                                      size_t *mapped, Sdm845GmuSmmuTable *out)
{
    Sdm845GmuSmmuTableRange ranges[4];
    size_t count = 0;
    const Sdm845GmuMemory *spans[4];
    size_t index;

    if (!arena || !config || !out) return Sdm845GmuSmmuTableArgument;

    spans[0] = &config->icache;
    spans[1] = &config->dummy;
    spans[2] = &config->log;
    spans[3] = &config->hfi;

    for (index = 0; index < 4; ++index) {
        const Sdm845GmuMemory *span = spans[index];
        Sdm845GmuSmmuTableStatus shape;

        if (!span->cpu || !span->bytes) continue;
        ranges[count].iova = span->iova;
        ranges[count].physical = (uint64_t)(uintptr_t)span->cpu;
        ranges[count].bytes = (uint32_t)span->bytes;
        shape = check_range(&ranges[count]);
        if (shape != Sdm845GmuSmmuTableSuccess) return shape;
        ++count;
    }

    if (!count) return Sdm845GmuSmmuTableArgument;
    if (mapped) *mapped = count;
    return Sdm845GmuSmmuTableBuild(arena, ranges, count, out);
}
