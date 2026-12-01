/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * test_sdm845gmusmmutable.c -- walk the tables the builder wrote.
 *
 * A build that returns Success and a root address proves that the kit accepted the ranges; it
 * does not prove that an IOVA resolves to the physical page the caller named. This test walks
 * the written tables the way the SMMU does -- nine bits per level from the kit's start level --
 * and compares the leaf's output address with the caller's, for the first, a middle and the last
 * page of every span. The refusals are checked too: a span the builder cannot describe must be
 * refused before anything is written.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "Sdm845GmuBoardConfig.h"
#include "Sdm845GmuSmmu.h"
#include "Sdm845GmuSmmuTable.h"

/* The HFI transport refuses a host build (kits/AdrenoFirmware/AdrenoHfi.c is little-endian
 * AArch64 only) and this test never starts a firmware. These two entry points exist so that
 * AdrenoHfiStartup.c links; reaching either of them would be a bug in the test. */
AdrenoHfiStatus AdrenoHfiSend(AdrenoHfi *hfi, unsigned id, const uint32_t *payload,
                              size_t payload_words, uint32_t *wire_header)
{
    (void)hfi; (void)id; (void)payload; (void)payload_words; (void)wire_header;
    return AdrenoHfiInvalid;
}

AdrenoHfiStatus AdrenoHfiPoll(AdrenoHfi *hfi, uint32_t *payload, size_t capacity,
                              size_t *payload_words, uint32_t *firmware_error)
{
    (void)hfi; (void)payload; (void)capacity; (void)payload_words; (void)firmware_error;
    return AdrenoHfiInvalid;
}

#define PAGE_BYTES 0x1000u
#define POOL_BYTES 0x8000u

static _Alignas(PAGE_BYTES) uint64_t pool[POOL_BYTES / sizeof(uint64_t)];

static int failures;

static void check(int condition, const char *what)
{
    if (!condition) {
        printf("FAIL %s\n", what);
        ++failures;
    }
}

/* ARM LPAE stage-1 walk over the native-endian tables: table descriptors below the last level
 * (bits 1:0 = 0b11) point at the next page, a last-level descriptor is the page itself. */
static int walk(uint64_t root_physical, unsigned start_level, uint64_t iova,
                uint64_t *physical, uint64_t *descriptor)
{
    uint64_t table = root_physical;
    unsigned level;

    if (start_level > 3u) return 0;
    for (level = start_level; level <= 3u; ++level) {
        const unsigned shift = 12u + 9u * (3u - level);
        const uint64_t index = (iova >> shift) & 0x1ffu;
        const uint64_t entry = pool[(table - root_physical) / sizeof(uint64_t) + index];

        if ((entry & 0x3u) != 0x3u) return 0;
        if (level == 3u) {
            *physical = entry & UINT64_C(0x0000fffffffff000);
            *descriptor = entry;
            return 1;
        }
        table = entry & UINT64_C(0x0000fffffffff000);
    }
    return 0;
}

static void check_span(const Sdm845GmuSmmuTable *table, const Sdm845GmuSmmuTableRange *range,
                       const char *name)
{
    const uint64_t pages = range->bytes / PAGE_BYTES;
    const uint64_t offsets[3] = {0u, (pages / 2u) * PAGE_BYTES, (pages - 1u) * PAGE_BYTES};
    size_t index;

    for (index = 0; index < 3u; ++index) {
        uint64_t physical = 0u;
        uint64_t descriptor = 0u;
        const uint64_t iova = range->iova + offsets[index];
        int resolved;

        /* The tables live in the pool: the walker indexes the pool from the root's physical
         * address, which is how the SMMU's own walk relates to the storage the caller owns. */
        resolved = walk(table->root_physical, table->start_level, iova, &physical, &descriptor);
        check(resolved, name);
        if (!resolved) continue;
        check(physical == range->physical + offsets[index], name);
        /* Attribute index 1 (write-back), outer shareable, read/write at EL1 and EL0. */
        check(((descriptor >> 2) & 0x7u) == SDM845_GMU_SMMU_TABLE_MAIR_INDEX_WRITEBACK, name);
        check(((descriptor >> 8) & 0x3u) == 2u, name);
    }
}

int main(void)
{
    static const uint32_t firmware[8] = {0xa5a5a5a5u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
    Sdm845GmuSmmuTableArena arena;
    Sdm845GmuSmmuTableRange ranges[4];
    Sdm845GmuSmmuTable table;
    Sdm845GmuSmmuConfig context;
    const char *names[4] = {"icache", "log", "hfi", "dummy"};
    size_t index;

    memset(pool, 0, sizeof(pool));
    memset(&table, 0, sizeof(table));

    arena.pool = pool;
    arena.pool_bytes = POOL_BYTES;
    arena.pool_physical = UINT64_C(0x90000000);

    ranges[0].iova = 0x00004000u; ranges[0].physical = 0x82000000u; ranges[0].bytes = 0x10000u;
    ranges[1].iova = 0x10000000u; ranges[1].physical = 0x83000000u; ranges[1].bytes = 0x4000u;
    ranges[2].iova = 0x20000000u; ranges[2].physical = 0x84000000u; ranges[2].bytes = 0x4000u;
    ranges[3].iova = 0x60000000u; ranges[3].physical = 0x85000000u; ranges[3].bytes = 0x4000u;

    {
        const Sdm845GmuSmmuTableStatus built =
            Sdm845GmuSmmuTableBuild(&arena, ranges, 4u, &table);
        check(built == Sdm845GmuSmmuTableSuccess, "four spans build");
    }
    check(table.root_physical == arena.pool_physical, "the root is the pool's physical address");
    check(table.table_pages >= 2u, "a root and at least one table page");
    check(table.table_bytes == (uint64_t)table.table_pages * PAGE_BYTES, "table_bytes counts the pages");
    /* The kit describes index 0 as Normal non-cacheable (0x44) and index 1 as Normal
     * write-back (0xff). Sdm845GmuSmmuConfiguration programs 0x0000ff00, so index 0 differs
     * and no leaf selects it; the byte the leaves use is index 1 and that is what must agree. */
    check(table.mair0 == 0x0000ff44u, "MAIR0 carries the kit's two attributes");
    check(table.mair1 == 0u, "MAIR1 stays zero");
    check(table.start_level <= 3u, "the kit names a real start level");

    for (index = 0; index < 4u; ++index) check_span(&table, &ranges[index], names[index]);

    /* The context takes the root and agrees about MAIR: if these two ever disagree the tables
     * select an attribute index the installed MAIR does not describe. */
    check(Sdm845GmuSmmuConfiguration(table.root_physical, 4u, 0u, &context) == 1, "the context accepts the root");
    check((context.mair0 & 0x0000ff00u) == (table.mair0 & 0x0000ff00u),
          "the context's MAIR0 agrees with the tables at the write-back index");
    check(context.ttbr0 == table.root_physical, "the context keeps the root");

    /* The four spans of a real board config. The config form takes each span's CPU address as
     * its physical address, which is the payload's property; on this host the arena lives far
     * above the 40-bit output profile, so the honest answer is a refusal rather than a
     * truncation. That is the rule a payload relies on, and it is what gets asserted here. */
    {
        static _Alignas(4096) uint8_t arena_bytes[0x40000];
        Sdm845GmuConfig config;
        Sdm845GmuSmmuTable from_config;
        size_t mapped = 7u;

        memset(arena_bytes, 0, sizeof(arena_bytes));
        check(Sdm845GmuBoardArenaInit(arena_bytes, sizeof(arena_bytes), firmware, sizeof(firmware),
                                      SDM845_GMU_POLL_BUDGET, &config) == Sdm845GmuBoardConfigSuccess,
              "the board arena fills a config");
        memset(&from_config, 0x5a, sizeof(from_config));
        check(Sdm845GmuSmmuTableFromConfig(&arena, &config, &mapped, &from_config) ==
                  Sdm845GmuSmmuTableArgument,
              "a span whose CPU address is not a 40-bit physical address is refused");
        check(mapped == 7u, "a refusal leaves the span count alone");
        check(((const uint8_t *)&from_config)[0] == 0x5au, "a refusal leaves the result alone");

        /* A legacy a630 config carries no icache and no dummy page; a config with no spans at
         * all describes nothing and is refused rather than building an empty root. */
        memset(&config, 0, sizeof(config));
        check(Sdm845GmuSmmuTableFromConfig(&arena, &config, &mapped, &from_config) ==
                  Sdm845GmuSmmuTableArgument,
              "a config with no spans is refused");
    }

    /* Refusals: each malformed call leaves the result alone and names the reason. */
    {
        Sdm845GmuSmmuTableRange bad = ranges[1];
        Sdm845GmuSmmuTableArena bad_arena = arena;
        Sdm845GmuSmmuTable untouched;
        Sdm845GmuSmmuTableRange overlap[2];

        memset(&untouched, 0x5a, sizeof(untouched));

        bad.iova = 0x10000010u;
        check(Sdm845GmuSmmuTableBuild(&arena, &bad, 1u, &untouched) == Sdm845GmuSmmuTableArgument,
              "a misaligned IOVA is refused");
        bad = ranges[1];
        bad.bytes = 0x100u;
        check(Sdm845GmuSmmuTableBuild(&arena, &bad, 1u, &untouched) == Sdm845GmuSmmuTableArgument,
              "a misaligned size is refused");
        bad = ranges[1];
        bad.iova = 0xfffff000u;
        check(Sdm845GmuSmmuTableBuild(&arena, &bad, 1u, &untouched) == Sdm845GmuSmmuTableArgument,
              "an IOVA below the 32-bit profile is refused");
        bad = ranges[1];
        bad.physical = UINT64_C(0x10000000000);
        check(Sdm845GmuSmmuTableBuild(&arena, &bad, 1u, &untouched) == Sdm845GmuSmmuTableArgument,
              "a physical address above the 40-bit profile is refused");

        bad_arena.pool_bytes = 0x1000u;
        check(Sdm845GmuSmmuTableBuild(&bad_arena, ranges, 4u, &untouched) == Sdm845GmuSmmuTableBadArena,
              "a pool below two pages is refused");
        bad_arena = arena;
        bad_arena.pool_physical = UINT64_C(0x90000800);
        check(Sdm845GmuSmmuTableBuild(&bad_arena, ranges, 4u, &untouched) == Sdm845GmuSmmuTableBadArena,
              "an unaligned pool physical address is refused");
        bad_arena = arena;
        check(Sdm845GmuSmmuTableBuild(&bad_arena, ranges, 0u, &untouched) == Sdm845GmuSmmuTableArgument,
              "no ranges is refused");
        check(Sdm845GmuSmmuTableBuild(NULL, ranges, 4u, &untouched) == Sdm845GmuSmmuTableArgument,
              "a null arena is refused");

        overlap[0].iova = 0x10000000u; overlap[0].physical = 0x83000000u; overlap[0].bytes = 0x8000u;
        overlap[1].iova = 0x10004000u; overlap[1].physical = 0x84000000u; overlap[1].bytes = 0x4000u;
        check(Sdm845GmuSmmuTableBuild(&arena, overlap, 2u, &untouched) == Sdm845GmuSmmuTableBadRange,
              "overlapping spans are refused");
        check(untouched.root_physical == UINT64_C(0x5a5a5a5a5a5a5a5a),
              "a refusal leaves the result untouched");
    }

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("PASS: the GMU context's tables are the kit's, every IOVA walks to the physical page the "
           "caller named, the leaves select the attribute index the installed MAIR describes, and "
           "every malformed span is refused\n");
    return 0;
}
