/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * cmddb_inputs_smoke.c - the shim's command-DB inputs against a table built in memory.
 *
 * The shim is the only place a driver asks this board for the GMU's power-level lists, and it used to demand the
 * table's version as an argument.  Nothing on this board can read 0x861e0000 before the boot (the node's reg is
 * eight bytes), so the demand made the cold start depend on a guess.  These cases pin the replacement contract:
 * the header's version is REPORTED in ShengGmuVoteInputs.version, the three level lists and the four BCM blocks
 * must all be found, and a bad magic or a short region is still a refusal.
 */

#include "ShengGmu.h"

#include <stdio.h>
#include <string.h>

static int g_failures;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            g_failures++;                                                      \
        }                                                                      \
    } while (0)

#define CHECK_STATUS(expr, want)                                               \
    do {                                                                       \
        ShengGmuDbStatus got_ = (expr);                                        \
        if (got_ != (want)) {                                                  \
            printf("FAIL %s:%d: %s = %d, wanted %d\n", __FILE__, __LINE__,     \
                   #expr, (int)got_, (int)(want));                             \
            g_failures++;                                                      \
        }                                                                      \
    } while (0)

#define CHECK_EQ(got, want)                                                    \
    do {                                                                       \
        unsigned long got_ = (unsigned long)(got);                             \
        unsigned long want_ = (unsigned long)(want);                           \
        if (got_ != want_) {                                                   \
            printf("FAIL %s:%d: %s = %lu (0x%lx), wanted %lu (0x%lx)\n",       \
                   __FILE__, __LINE__, #got, got_, got_, want_, want_);        \
            g_failures++;                                                      \
        }                                                                      \
    } while (0)

#define TABLE_SIZE 4096u
#define TABLE_VERSION 0x00040013u

typedef struct {
    uint8_t bytes[TABLE_SIZE];
} Table;

static void put16(uint8_t *at, uint16_t value) {
    at[0] = (uint8_t)(value & 0xFFu);
    at[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *at, uint32_t value) {
    at[0] = (uint8_t)(value & 0xFFu);
    at[1] = (uint8_t)((value >> 8) & 0xFFu);
    at[2] = (uint8_t)((value >> 16) & 0xFFu);
    at[3] = (uint8_t)(value >> 24);
}

static void put_id(uint8_t *at, const char *id) {
    memset(at, 0, SDM845_CMD_DB_ID_SIZE);
    memcpy(at, id, strlen(id));
}

/* The slave header lives at 8 + 16 * index, the entry array at 144 + header_offset, and the aux data at
 * 144 + data_offset + aux - the same arithmetic the reader uses for the Windows table. */
static void entry(Table *table, uint16_t header_offset, uint16_t slot, const char *id, uint32_t address,
                  uint16_t length, uint16_t aux) {
    uint8_t *at = table->bytes + SDM845_CMD_DB_HEADER_SIZE + header_offset +
                  (slot * SDM845_CMD_DB_ENTRY_SIZE);
    put_id(at, id);
    put32(at + 16u, address);
    put16(at + 20u, length);
    put16(at + 22u, aux);
}

static void build(Table *table) {
    memset(table, 0, sizeof(*table));
    put32(table->bytes + 0u, TABLE_VERSION);
    table->bytes[4] = SDM845_CMD_DB_MAGIC_0;
    table->bytes[5] = SDM845_CMD_DB_MAGIC_1;
    table->bytes[6] = SDM845_CMD_DB_MAGIC_2;
    table->bytes[7] = SDM845_CMD_DB_MAGIC_3;
    /* One slave (id 3) with the seven keys the shim needs, aux area at 0x200: three four-byte level lists. */
    {
        uint8_t *at = table->bytes + 8u;
        put16(at + 0u, 3u);
        put16(at + 2u, 0x0000u);
        put16(at + 4u, 0x0200u);
        put16(at + 6u, 7u);
        put16(at + 8u, 0x0102u);
    }
    entry(table, 0x0000u, 0u, "gfx.lvl", 0x00000000u, 4u, 0x0000u);
    entry(table, 0x0000u, 1u, "mx.lvl", 0x00000004u, 4u, 0x0004u);
    entry(table, 0x0000u, 2u, "cx.lvl", 0x00000008u, 4u, 0x0008u);
    entry(table, 0x0000u, 3u, "SH0", 0x00000010u, 0u, 0u);
    entry(table, 0x0000u, 4u, "MC0", 0x00000014u, 0u, 0u);
    entry(table, 0x0000u, 5u, "ACV", 0x00000018u, 0u, 0u);
    entry(table, 0x0000u, 6u, "CN0", 0x0000001Cu, 0u, 0u);
    table->bytes[SDM845_CMD_DB_HEADER_SIZE + 0x0200u + 0x0u] = 0x11u;
    table->bytes[SDM845_CMD_DB_HEADER_SIZE + 0x0200u + 0x4u] = 0x22u;
    table->bytes[SDM845_CMD_DB_HEADER_SIZE + 0x0200u + 0x8u] = 0x33u;
}

static void case_parse(Table *table) {
    ShengGmuVoteInputs inputs;
    build(table);
    CHECK_STATUS(ShengGmuCommandDbInputs(table->bytes, TABLE_SIZE, &inputs), ShengGmuDbSuccess);
    /* The version is the header's word, reported rather than demanded. */
    CHECK_EQ(inputs.version, TABLE_VERSION);
    CHECK_EQ(inputs.gfx.length, 4u);
    CHECK_EQ(inputs.mx.length, 4u);
    CHECK_EQ(inputs.cx.length, 4u);
    CHECK(inputs.gfx.bytes != NULL && inputs.gfx.bytes[0] == 0x11u);
    CHECK(inputs.mx.bytes != NULL && inputs.mx.bytes[0] == 0x22u);
    CHECK(inputs.cx.bytes != NULL && inputs.cx.bytes[0] == 0x33u);
    CHECK_EQ(inputs.sh0.address, 0x00000010u);
    CHECK_EQ(inputs.mc0.address, 0x00000014u);
    CHECK_EQ(inputs.acv.address, 0x00000018u);
    CHECK_EQ(inputs.cn0_address, 0x0000001Cu);
}

static void case_bad_magic(Table *table) {
    ShengGmuVoteInputs inputs;
    build(table);
    table->bytes[5] ^= 0xFFu;
    CHECK_STATUS(ShengGmuCommandDbInputs(table->bytes, TABLE_SIZE, &inputs), ShengGmuDbBadMagic);
}

static void case_missing_level(Table *table) {
    ShengGmuVoteInputs inputs;
    build(table);
    /* The key is compared over all eight stored bytes; blanking one byte is a missing key, not a truncation. */
    table->bytes[SDM845_CMD_DB_HEADER_SIZE + 2u * SDM845_CMD_DB_ENTRY_SIZE + 0u] = 'X';
    CHECK_STATUS(ShengGmuCommandDbInputs(table->bytes, TABLE_SIZE, &inputs), ShengGmuDbMissing);
}

static void case_arguments(Table *table) {
    ShengGmuVoteInputs inputs;
    build(table);
    CHECK_STATUS(ShengGmuCommandDbInputs(NULL, TABLE_SIZE, &inputs), ShengGmuDbArgument);
    CHECK_STATUS(ShengGmuCommandDbInputs(table->bytes, TABLE_SIZE, NULL), ShengGmuDbArgument);
}

static void case_short_region(Table *table) {
    ShengGmuVoteInputs inputs;
    build(table);
    CHECK(ShengGmuCommandDbInputs(table->bytes, 16u, &inputs) != ShengGmuDbSuccess);
}

int main(void) {
    Table table;
    case_parse(&table);
    case_bad_magic(&table);
    case_missing_level(&table);
    case_arguments(&table);
    case_short_region(&table);
    if (g_failures == 0) {
        printf("sdm845-cmddb-inputs: the header's version is reported, all seven keys are found and every refusal passed\n");
        return 0;
    }
    printf("%d failure(s)\n", g_failures);
    return 1;
}
