/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * test_sdm845cmddb.c - the command DB reader against a table built in memory.
 *
 * The table is assembled byte for byte the way drivers/soc/qcom/cmd-db.c
 * documents it: a 144-byte header (version, magic db 30 03 0c, eight 16-byte
 * slave headers, checksum, reserved), then a 24-byte entry array per slave,
 * then the aux data each entry points at.  The reader never sees the base as
 * a constant, so the test can put the table anywhere -- it uses the live
 * FDT's node address 0x861e0000, not because the reader knows it but to prove
 * the offsets are all relative.
 */

#include "Sdm845CmdDb.h"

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
        Sdm845CmdDbStatus got_ = (expr);                                       \
        if (got_ != (want)) {                                                  \
            printf("FAIL %s:%d: %s = %s, wanted %s\n", __FILE__, __LINE__,     \
                   #expr, Sdm845CmdDbStatusName(got_),                         \
                   Sdm845CmdDbStatusName(want));                               \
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

#define REGION_SIZE 4096u
#define REGION_BASE 0x861E0000u

typedef struct {
    uint8_t bytes[REGION_SIZE];
    uint32_t reads;
    uint32_t out_of_region;
    uint32_t fail_at;
    uint32_t fail_offset;
} Fake;

static int fake_read(const void *cookie, uint32_t offset, void *dst, uint32_t len) {
    Fake *fake = (Fake *)cookie;
    fake->reads++;
    if (fake->fail_at != 0u && fake->reads == fake->fail_at) {
        return -1;
    }
    if (offset > REGION_SIZE || len > REGION_SIZE - offset) {
        fake->out_of_region++;
        return -1;
    }
    if (fake->fail_offset != 0u && offset >= fake->fail_offset) {
        return -1;
    }
    memcpy(dst, fake->bytes + offset, len);
    return 0;
}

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

/* slave header at 8 + 16 * index */
static void slave_header(Fake *fake, uint32_t index, uint16_t slave,
                         uint16_t header_offset, uint16_t data_offset,
                         uint16_t count, uint16_t version) {
    uint8_t *at = fake->bytes + 8u + (index * SDM845_CMD_DB_RSC_HEADER_SIZE);
    put16(at + 0u, slave);
    put16(at + 2u, header_offset);
    put16(at + 4u, data_offset);
    put16(at + 6u, count);
    put16(at + 8u, version);
}

/* entry at 144 + header_offset + 24 * slot */
static void entry(Fake *fake, uint16_t header_offset, uint16_t slot, const char *id,
                  uint32_t address, uint16_t length, uint16_t aux) {
    uint8_t *at = fake->bytes + SDM845_CMD_DB_HEADER_SIZE + header_offset +
                  (slot * SDM845_CMD_DB_ENTRY_SIZE);
    put_id(at, id);
    put32(at + 16u, address);
    put16(at + 20u, length);
    put16(at + 22u, aux);
}

static void build(Fake *fake) {
    memset(fake, 0, sizeof(*fake));
    memset(fake->bytes, 0xEE, sizeof(fake->bytes));
    put32(fake->bytes + 0u, 0x00040013u); /* version 4.19-ish, reported verbatim */
    fake->bytes[4] = SDM845_CMD_DB_MAGIC_0;
    fake->bytes[5] = SDM845_CMD_DB_MAGIC_1;
    fake->bytes[6] = SDM845_CMD_DB_MAGIC_2;
    fake->bytes[7] = SDM845_CMD_DB_MAGIC_3;
    /* index 0: BCM (5), two entries, aux area at 0x100 */
    slave_header(fake, 0u, 5u, 0x0000u, 0x0100u, 2u, 0x0102u);
    entry(fake, 0x0000u, 0u, "cx.lvl", 0x00012C00u, 0u, 0u);
    entry(fake, 0x0000u, 1u, "ebi.lvl", 0x00013C00u, 0u, 0u);
    /* index 1: VRM (4), one entry with four bytes of aux data */
    slave_header(fake, 1u, 4u, 0x0040u, 0x0180u, 1u, 0x0201u);
    entry(fake, 0x0040u, 0u, "ldoa14", 0x0002C100u, 4u, 0x0010u);
    /* aux bytes at 144 + 0x180 + 0x10 = 0x1B4 */
    fake->bytes[SDM845_CMD_DB_HEADER_SIZE + 0x180u + 0x10u + 0u] = 0x11u;
    fake->bytes[SDM845_CMD_DB_HEADER_SIZE + 0x180u + 0x10u + 1u] = 0x22u;
    fake->bytes[SDM845_CMD_DB_HEADER_SIZE + 0x180u + 0x10u + 2u] = 0x33u;
    fake->bytes[SDM845_CMD_DB_HEADER_SIZE + 0x180u + 0x10u + 3u] = 0x44u;
    /* index 2 stays zero: slv_id 0 ends the walk.  The 0xEE fill above would
     * otherwise leave a non-zero terminator and the walk would report a slave
     * id the hardware does not have. */
    memset(fake->bytes + 8u + (2u * SDM845_CMD_DB_RSC_HEADER_SIZE), 0x00,
           (SDM845_CMD_DB_MAX_SLAVES - 2u) * SDM845_CMD_DB_RSC_HEADER_SIZE);
}

static void case_attach(Fake *fake) {
    Sdm845CmdDb db;
    Sdm845CmdDbIo io = {fake, fake_read};

    build(fake);
    CHECK_STATUS(Sdm845CmdDbAttach(&db, io, REGION_BASE, REGION_SIZE),
                 Sdm845CmdDbSuccess);
    CHECK_EQ(db.base, REGION_BASE);
    CHECK_EQ(db.size, REGION_SIZE);
    CHECK_EQ(db.version, 0x00040013u);
    CHECK_EQ(db.slaves, 2u);
    CHECK_EQ(db.entries, 3u);
    /* version, magic, and five field reads for each of the two live headers
     * plus the zero terminator the walk reads before it stops. */
    CHECK_EQ(fake->reads, 1u + 1u + 3u * 5u);
    CHECK_EQ(fake->out_of_region, 0u);
}

static void case_lookup(Fake *fake) {
    Sdm845CmdDb db;
    Sdm845CmdDbIo io = {fake, fake_read};
    Sdm845CmdDbEntry entry;
    uint32_t address = 0u;

    build(fake);
    CHECK_STATUS(Sdm845CmdDbAttach(&db, io, REGION_BASE, REGION_SIZE),
                 Sdm845CmdDbSuccess);

    CHECK_STATUS(Sdm845CmdDbLookup(&db, "cx.lvl", &entry), Sdm845CmdDbSuccess);
    CHECK_EQ(strcmp(entry.id, "cx.lvl"), 0);
    CHECK_EQ(entry.address, 0x00012C00u);
    CHECK_EQ(entry.slave, 5u);
    CHECK_EQ(entry.version, 0x0102u);
    CHECK_EQ(entry.aux_length, 0u);

    CHECK_STATUS(Sdm845CmdDbLookup(&db, "ebi.lvl", &entry), Sdm845CmdDbSuccess);
    CHECK_EQ(entry.address, 0x00013C00u);

    CHECK_STATUS(Sdm845CmdDbLookup(&db, "ldoa14", &entry), Sdm845CmdDbSuccess);
    CHECK_EQ(entry.address, 0x0002C100u);
    CHECK_EQ(entry.slave, 4u);
    CHECK_EQ(entry.version, 0x0201u);
    CHECK_EQ(entry.aux_length, 4u);
    CHECK_EQ(entry.aux_offset, SDM845_CMD_DB_HEADER_SIZE + 0x180u + 0x10u);

    {
        uint8_t aux[4] = {0u, 0u, 0u, 0u};
        uint32_t copied = 0u;
        CHECK_STATUS(Sdm845CmdDbReadAux(&db, &entry, aux, sizeof(aux), &copied),
                     Sdm845CmdDbSuccess);
        CHECK_EQ(copied, 4u);
        CHECK_EQ(aux[0], 0x11u);
        CHECK_EQ(aux[1], 0x22u);
        CHECK_EQ(aux[2], 0x33u);
        CHECK_EQ(aux[3], 0x44u);
    }

    CHECK_STATUS(Sdm845CmdDbLookupAddress(&db, "cx.lvl", &address),
                 Sdm845CmdDbSuccess);
    CHECK_EQ(address, 0x00012C00u);
    CHECK_EQ(fake->out_of_region, 0u);
}

static void case_misses(Fake *fake) {
    Sdm845CmdDb db;
    Sdm845CmdDbIo io = {fake, fake_read};
    Sdm845CmdDbEntry entry;

    build(fake);
    CHECK_STATUS(Sdm845CmdDbAttach(&db, io, REGION_BASE, REGION_SIZE),
                 Sdm845CmdDbSuccess);
    /* A prefix is not a key: strncpy would have padded "cx" and matched the
     * eight-byte id, but the reader pads with NULs and "cx\0\0\0\0\0\0" is
     * genuinely not "cx.lvl\0\0". */
    CHECK_STATUS(Sdm845CmdDbLookup(&db, "cx", &entry), Sdm845CmdDbIdNotFound);
    CHECK_STATUS(Sdm845CmdDbLookup(&db, "cxlvl", &entry), Sdm845CmdDbIdNotFound);
    CHECK_STATUS(Sdm845CmdDbLookup(&db, "CX.LVL", &entry), Sdm845CmdDbIdNotFound);
    CHECK_STATUS(Sdm845CmdDbLookup(&db, "ldoa140", &entry), Sdm845CmdDbIdNotFound);
    /* Longer than the eight-byte field: refused, never truncated. */
    CHECK_STATUS(Sdm845CmdDbLookup(&db, "123456789", &entry), Sdm845CmdDbArgument);
    CHECK_STATUS(Sdm845CmdDbLookup(&db, "", &entry), Sdm845CmdDbArgument);
    CHECK_STATUS(Sdm845CmdDbLookup(&db, NULL, &entry), Sdm845CmdDbArgument);
    CHECK_STATUS(Sdm845CmdDbLookup(&db, "cx.lvl", NULL), Sdm845CmdDbArgument);
    CHECK_STATUS(Sdm845CmdDbLookup(NULL, "cx.lvl", &entry), Sdm845CmdDbArgument);
    CHECK_EQ(fake->out_of_region, 0u);
}

static void case_region_edges(Fake *fake) {
    Sdm845CmdDb db;
    Sdm845CmdDbIo io = {fake, fake_read};
    uint32_t address = 0u;

    build(fake);
    CHECK_STATUS(Sdm845CmdDbAttach(&db, io, REGION_BASE,
                                   SDM845_CMD_DB_HEADER_SIZE - 1u),
                 Sdm845CmdDbTruncated);
    CHECK_STATUS(Sdm845CmdDbAttach(&db, io, REGION_BASE, 0u), Sdm845CmdDbTruncated);
    CHECK_STATUS(Sdm845CmdDbAttach(NULL, io, REGION_BASE, REGION_SIZE),
                 Sdm845CmdDbArgument);
    {
        Sdm845CmdDbIo empty = {NULL, NULL};
        CHECK_STATUS(Sdm845CmdDbAttach(&db, empty, REGION_BASE, REGION_SIZE),
                     Sdm845CmdDbArgument);
    }

    /* A header that claims more entries than fit: attach must refuse before a
     * lookup can walk off the end. */
    build(fake);
    put16(fake->bytes + 8u + 6u, 0xFFFFu);
    CHECK_STATUS(Sdm845CmdDbAttach(&db, io, REGION_BASE, REGION_SIZE),
                 Sdm845CmdDbTruncated);

    /* A slave id the hardware does not have. */
    build(fake);
    put16(fake->bytes + 8u, 9u);
    CHECK_STATUS(Sdm845CmdDbAttach(&db, io, REGION_BASE, REGION_SIZE),
                 Sdm845CmdDbBadSlave);

    /* Wrong magic. */
    build(fake);
    fake->bytes[7] = 0x0du;
    CHECK_STATUS(Sdm845CmdDbAttach(&db, io, REGION_BASE, REGION_SIZE),
                 Sdm845CmdDbBadMagic);

    /* Aux data that runs past the window. */
    build(fake);
    put16(fake->bytes + SDM845_CMD_DB_HEADER_SIZE + 0x0040u + 20u, 0x0FFFu);
    CHECK_STATUS(Sdm845CmdDbAttach(&db, io, REGION_BASE, REGION_SIZE),
                 Sdm845CmdDbSuccess);
    {
        Sdm845CmdDbEntry entry;
        CHECK_STATUS(Sdm845CmdDbLookup(&db, "ldoa14", &entry),
                     Sdm845CmdDbAuxOutOfRange);
    }

    /* A zero address is not a resource: LookupAddress refuses it even though
     * the id exists. */
    build(fake);
    put32(fake->bytes + SDM845_CMD_DB_HEADER_SIZE + 16u, 0u);
    CHECK_STATUS(Sdm845CmdDbAttach(&db, io, REGION_BASE, REGION_SIZE),
                 Sdm845CmdDbSuccess);
    CHECK_STATUS(Sdm845CmdDbLookupAddress(&db, "cx.lvl", &address),
                 Sdm845CmdDbIdNotFound);
    CHECK_STATUS(Sdm845CmdDbLookupAddress(&db, "cx.lvl", NULL),
                 Sdm845CmdDbArgument);

    CHECK_EQ(fake->out_of_region, 0u);
}

static void case_io_failures(Fake *fake) {
    Sdm845CmdDb db;
    Sdm845CmdDbIo io = {fake, fake_read};
    Sdm845CmdDbEntry entry;

    build(fake);
    fake->fail_at = 1u; /* the version word */
    CHECK_STATUS(Sdm845CmdDbAttach(&db, io, REGION_BASE, REGION_SIZE),
                 Sdm845CmdDbTruncated);

    build(fake);
    fake->fail_at = 3u; /* the first slave's slv_id */
    CHECK_STATUS(Sdm845CmdDbAttach(&db, io, REGION_BASE, REGION_SIZE),
                 Sdm845CmdDbTruncated);

    build(fake);
    CHECK_STATUS(Sdm845CmdDbAttach(&db, io, REGION_BASE, REGION_SIZE),
                 Sdm845CmdDbSuccess);
    fake->fail_offset = SDM845_CMD_DB_HEADER_SIZE + 0x0000u; /* the entry array */
    CHECK_STATUS(Sdm845CmdDbLookup(&db, "cx.lvl", &entry), Sdm845CmdDbTruncated);

    /* A copy that does not fit is refused, not silently shortened. */
    build(fake);
    CHECK_STATUS(Sdm845CmdDbAttach(&db, io, REGION_BASE, REGION_SIZE),
                 Sdm845CmdDbSuccess);
    CHECK_STATUS(Sdm845CmdDbLookup(&db, "ldoa14", &entry), Sdm845CmdDbSuccess);
    {
        uint8_t aux[2] = {0u, 0u};
        uint32_t copied = 0u;
        fake->fail_offset = 0u;
        CHECK_STATUS(Sdm845CmdDbReadAux(&db, &entry, aux, sizeof(aux), &copied),
                     Sdm845CmdDbTruncated);
        CHECK_EQ(copied, 0u);
        CHECK_STATUS(Sdm845CmdDbReadAux(&db, &entry, NULL, 4u, &copied),
                     Sdm845CmdDbTruncated);
        CHECK_STATUS(Sdm845CmdDbReadAux(NULL, &entry, aux, 4u, &copied),
                     Sdm845CmdDbArgument);
    }
    CHECK_EQ(fake->out_of_region, 0u);
}

static void case_names(void) {
    CHECK_EQ(strcmp(Sdm845CmdDbStatusName(Sdm845CmdDbSuccess), "success"), 0);
    CHECK_EQ(strcmp(Sdm845CmdDbStatusName(Sdm845CmdDbBadMagic), "bad magic"), 0);
    CHECK_EQ(strcmp(Sdm845CmdDbStatusName(Sdm845CmdDbIdNotFound), "id not found"),
             0);
    CHECK_EQ(strcmp(Sdm845CmdDbStatusName(Sdm845CmdDbAuxOutOfRange),
                    "aux data beyond the region"),
             0);
    CHECK_EQ(strcmp(Sdm845CmdDbStatusName(Sdm845CmdDbStatusCount), "unknown"), 0);
    CHECK_EQ(strcmp(Sdm845CmdDbStatusName((Sdm845CmdDbStatus)99), "unknown"), 0);
}

int main(void) {
    static Fake fake;

    case_attach(&fake);
    case_lookup(&fake);
    case_misses(&fake);
    case_region_edges(&fake);
    case_io_failures(&fake);
    case_names();

    if (g_failures != 0) {
        printf("sdm845-cmddb: %d check(s) failed\n", g_failures);
        return 1;
    }
    printf("sdm845-cmddb: the header, two slave walks, the aux bytes, the padded "
           "keys and every refusal path around them passed\n");
    return 0;
}