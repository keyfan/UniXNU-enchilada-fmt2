/*-
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * The chain, end to end: a clock rate reaches a TCS command register.
 *
 * Two fakes stand in for the two pieces of hardware the chain touches: a
 * firmware table in a 4 KiB window at 0x861e0000 (the live FDT's `qcom,cmd-db`
 * address) and the apps RSC's TCS window at 0x179e0d00. The test builds the
 * table byte for byte, then asks for a rate and reads the words the transport
 * left behind -- so a broken link anywhere between `Sdm845CmdDbLookup()` and
 * `Sdm845RscWrite()` shows up as a wrong register, not as a passing mock.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Sdm845CornerVote.h"

#define FAILURES_MAX 64u

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fail("check failed: " #cond);                                      \
        }                                                                      \
    } while (0)

#define CHECK_EQ(got, want)                                                    \
    do {                                                                       \
        uint32_t g_ = (uint32_t)(got);                                         \
        uint32_t w_ = (uint32_t)(want);                                        \
        if (g_ != w_) {                                                        \
            char m_[128];                                                      \
            (void)snprintf(m_, sizeof(m_), "%s: wanted 0x%08x, got 0x%08x",    \
                           #got, (unsigned)w_, (unsigned)g_);                  \
            fail(m_);                                                          \
        }                                                                      \
    } while (0)

#define CHECK_INT(got, want)                                                   \
    do {                                                                       \
        int g_ = (int)(got);                                                   \
        int w_ = (int)(want);                                                  \
        if (g_ != w_) {                                                        \
            char m_[128];                                                      \
            (void)snprintf(m_, sizeof(m_), "%s: wanted %d, got %d", #got,      \
                           w_, g_);                                            \
            fail(m_);                                                          \
        }                                                                      \
    } while (0)

#define CHECK_STATUS(got, want)                                                \
    do {                                                                       \
        Sdm845CornerVoteStatus g_ = (got);                                     \
        Sdm845CornerVoteStatus w_ = (want);                                    \
        if (g_ != w_) {                                                        \
            char m_[160];                                                      \
            (void)snprintf(m_, sizeof(m_), "%s: wanted %s, got %s", #got,      \
                           Sdm845CornerVoteStatusName(w_),                     \
                           Sdm845CornerVoteStatusName(g_));                    \
            fail(m_);                                                          \
        }                                                                      \
    } while (0)

static unsigned g_failures;
static const char *g_case;

static void fail(const char *what)
{
    if (g_failures < FAILURES_MAX) {
        printf("FAIL %s: %s\n", g_case, what);
    }
    g_failures++;
}

/* ---- the firmware table ------------------------------------------------ */

#define REGION_SIZE 4096u
#define REGION_BASE 0x861E0000u
#define RAIL_ADDRESS 0x00012C00u

typedef struct {
    uint8_t bytes[REGION_SIZE];
    uint32_t reads;
    uint32_t out_of_region;
    uint32_t fail_at;
} DbFake;

static int db_read(const void *cookie, uint32_t offset, void *dst, uint32_t len)
{
    DbFake *fake = (DbFake *)cookie;

    fake->reads++;
    if ((fake->fail_at != 0u) && (fake->reads == fake->fail_at)) {
        return -1;
    }
    if ((offset > REGION_SIZE) || (len > REGION_SIZE - offset)) {
        fake->out_of_region++;
        return -1;
    }
    (void)memcpy(dst, fake->bytes + offset, len);
    return 0;
}

static void put16(uint8_t *at, uint16_t value)
{
    at[0] = (uint8_t)(value & 0xFFu);
    at[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)(value & 0xFFu);
    at[1] = (uint8_t)((value >> 8) & 0xFFu);
    at[2] = (uint8_t)((value >> 16) & 0xFFu);
    at[3] = (uint8_t)(value >> 24);
}

static void put_id(uint8_t *at, const char *id)
{
    (void)memset(at, 0, SDM845_CMD_DB_ID_SIZE);
    (void)memcpy(at, id, strlen(id));
}

static void line_header(DbFake *fake, uint32_t index, uint16_t slave,
                        uint16_t header_offset, uint16_t data_offset,
                        uint16_t count, uint16_t version)
{
    uint8_t *at = fake->bytes + 8u + (index * SDM845_CMD_DB_RSC_HEADER_SIZE);

    put16(at + 0u, slave);
    put16(at + 2u, header_offset);
    put16(at + 4u, data_offset);
    put16(at + 6u, count);
    put16(at + 8u, version);
}

static void line_entry(DbFake *fake, uint16_t header_offset, uint16_t slot,
                       const char *id, uint32_t address)
{
    uint8_t *at = fake->bytes + SDM845_CMD_DB_HEADER_SIZE + header_offset +
                  (slot * SDM845_CMD_DB_ENTRY_SIZE);

    put_id(at, id);
    put32(at + 16u, address);
    put16(at + 20u, 0u);
    put16(at + 22u, 0u);
}

/* The table the device would hand over: one BCM slave with the CX rail. */
static void db_build(DbFake *fake, uint32_t rail, int with_rail)
{
    (void)memset(fake, 0, sizeof(*fake));
    (void)memset(fake->bytes, 0xEE, sizeof(fake->bytes));
    put32(fake->bytes + 0u, 0x00040013u);
    fake->bytes[4] = SDM845_CMD_DB_MAGIC_0;
    fake->bytes[5] = SDM845_CMD_DB_MAGIC_1;
    fake->bytes[6] = SDM845_CMD_DB_MAGIC_2;
    fake->bytes[7] = SDM845_CMD_DB_MAGIC_3;
    /* The 0xEE fill would give every unused slave header an id past
     * MAX_SLV_ID and the walk would report a slave the hardware does not have:
     * index 0 is the real one, the rest are the terminator. */
    (void)memset(fake->bytes + 8u + SDM845_CMD_DB_RSC_HEADER_SIZE, 0x00,
                 (SDM845_CMD_DB_MAX_SLAVES - 1u) * SDM845_CMD_DB_RSC_HEADER_SIZE);
    line_header(fake, 0u, 5u, 0x0000u, 0x0100u, with_rail ? 2u : 1u, 0x0102u);
    if (with_rail) {
        line_entry(fake, 0x0000u, 0u, SDM845_RPMHPD_CX_RESOURCE_ID, rail);
        line_entry(fake, 0x0000u, 1u, "ebi.lvl", 0x00013C00u);
    } else {
        line_entry(fake, 0x0000u, 0u, "ebi.lvl", 0x00013C00u);
    }
}

/* ---- the TCS window --------------------------------------------------- */

#define WINDOW_WORDS (SDM845_RSC_TCS_WINDOW / 4u)
#define DRV_WORDS (SDM845_RSC_DRV_WINDOW / 4u)
#define LOG_MAX 96u

typedef struct {
    uint32_t value;
    uint32_t is_write;
} Entry;

typedef struct {
    uint32_t memory[WINDOW_WORDS];
    uint32_t drv_memory[DRV_WORDS];
    uint32_t drv_accesses;
    uint32_t outside_accesses;
    uint32_t writes;
    uint32_t reads;
    uint32_t delays;
    Entry log[LOG_MAX];
    uint32_t log_count;
    uint32_t fail_write_at;
    uint32_t pending_mask;
} TcsFake;

static void tcs_log(TcsFake *fake, uint32_t value, uint32_t is_write)
{
    if (fake->log_count < LOG_MAX) {
        fake->log[fake->log_count].value = value;
        fake->log[fake->log_count].is_write = is_write;
    }
    fake->log_count++;
}

static int tcs_in_window(uint32_t address)
{
    uint32_t offset = address - SDM845_RSC_TCS_BASE;

    return (address >= SDM845_RSC_TCS_BASE) && (offset < SDM845_RSC_TCS_WINDOW) &&
           ((offset % 4u) == 0u);
}

static int tcs_write(void *cookie, uint32_t address, uint32_t value)
{
    TcsFake *fake = (TcsFake *)cookie;

    fake->writes++;
    tcs_log(fake, value, 1u);
    if ((fake->fail_write_at != 0u) && (fake->fail_write_at == fake->writes)) {
        return 1;
    }
    if (!tcs_in_window(address)) {
        uint32_t drv_base = SDM845_RSC_TCS_BASE - SDM845_RSC_TCS_OFFSET;

        if ((address >= drv_base) && (address < drv_base + SDM845_RSC_DRV_WINDOW)) {
            fake->drv_accesses++;
            fake->drv_memory[(address - drv_base) / 4u] = value;
            return 0;
        }
        fake->outside_accesses++;
        return 1;
    }
    {
        uint32_t offset = address - SDM845_RSC_TCS_BASE;

        fake->memory[offset / 4u] = value;
        if (((offset % SDM845_RSC_TCS_STRIDE) == SDM845_RSC_REG_CONTROL) &&
            ((value & SDM845_RSC_CONTROL_AMC_TRIGGER) != 0u)) {
            fake->pending_mask |= (1u << (offset / SDM845_RSC_TCS_STRIDE));
        }
    }
    return 0;
}

static int tcs_read(void *cookie, uint32_t address, uint32_t *value)
{
    TcsFake *fake = (TcsFake *)cookie;

    fake->reads++;
    if (!tcs_in_window(address)) {
        uint32_t drv_base = SDM845_RSC_TCS_BASE - SDM845_RSC_TCS_OFFSET;

        if ((address >= drv_base) && (address < drv_base + SDM845_RSC_DRV_WINDOW)) {
            fake->drv_accesses++;
            *value = fake->drv_memory[(address - drv_base) / 4u];
            tcs_log(fake, *value, 0u);
            return 0;
        }
        tcs_log(fake, 0u, 0u);
        fake->outside_accesses++;
        return 1;
    }
    {
        uint32_t offset = address - SDM845_RSC_TCS_BASE;
        uint32_t tcs = offset / SDM845_RSC_TCS_STRIDE;

        if ((offset % SDM845_RSC_TCS_STRIDE) == SDM845_RSC_REG_IRQ_STATUS) {
            if ((fake->pending_mask & (1u << tcs)) != 0u) {
                fake->memory[offset / 4u] |= (1u << tcs);
                fake->pending_mask &= ~(1u << tcs);
            }
        }
        *value = fake->memory[offset / 4u];
        tcs_log(fake, *value, 0u);
    }
    return 0;
}

static int tcs_delay(void *cookie, uint32_t microseconds)
{
    TcsFake *fake = (TcsFake *)cookie;

    fake->delays++;
    (void)microseconds;
    return 0;
}

static void tcs_reset(TcsFake *fake)
{
    (void)memset(fake, 0, sizeof(*fake));
}

static void tcs_config(TcsFake *fake, Sdm845RscConfig *config)
{
    (void)memset(config, 0, sizeof(*config));
    config->io.cookie = fake;
    config->io.write32 = tcs_write;
    config->io.read32 = tcs_read;
    config->io.delay_us = tcs_delay;
    config->drv_base = SDM845_RSC_DRV_BASE;
    config->tcs_offset = SDM845_RSC_TCS_OFFSET;
    config->drv_id = SDM845_RSC_DRV_ID;
    config->sync_budget = 4u;
    config->poll_budget = 5u;
    config->delay_us = 1u;
}

static uint32_t command_word(const TcsFake *fake, uint32_t reg, uint32_t command)
{
    return fake->memory[(reg + command) / 4u];
}

static void expect_no_transport(const TcsFake *fake)
{
    CHECK_EQ(fake->writes, 0u);
}

static void attach(TcsFake *tcs, DbFake *db, Sdm845CornerVote *vote,
                   Sdm845RscConfig *config, int with_rail)
{
    Sdm845CmdDbIo io = {db, db_read};

    db_build(db, RAIL_ADDRESS, with_rail);
    tcs_config(tcs, config);
    CHECK_STATUS(Sdm845CornerVoteAttach(vote, io, REGION_BASE, REGION_SIZE, config),
                 Sdm845CornerVoteSuccess);
}

static void case_attach(void)
{
    TcsFake tcs;
    DbFake db;
    Sdm845CornerVote vote;
    Sdm845RscConfig config;

    g_case = "attach";
    tcs_reset(&tcs);
    attach(&tcs, &db, &vote, &config, 1);

    CHECK_EQ(vote.rail_address, RAIL_ADDRESS);
    CHECK_EQ(vote.pd.resource_address, RAIL_ADDRESS);
    CHECK_EQ(vote.pd.rsc.tcs_offset, SDM845_RSC_TCS_OFFSET);
    CHECK_INT(vote.pd.current_corner, 0);
    CHECK_EQ(vote.db.base, REGION_BASE);
    CHECK_EQ(vote.db.slaves, 1u);
    CHECK(db.reads > 0u);
    CHECK_EQ(db.out_of_region, 0u);
    /* Resolving an address is a table read; it must not touch the bus. */
    expect_no_transport(&tcs);
    CHECK_EQ(tcs.reads, 0u);
}

static void case_vote_from_rate(void)
{
    TcsFake tcs;
    DbFake db;
    Sdm845CornerVote vote;
    Sdm845RscConfig config;
    Sdm845RpmpdVote result;

    g_case = "vote-from-rate";
    tcs_reset(&tcs);
    attach(&tcs, &db, &vote, &config, 1);

    CHECK_STATUS(Sdm845CornerVoteRate(&vote, 430000000u, &result),
                 Sdm845CornerVoteSuccess);
    CHECK_EQ(result.corner, SDM845_RPMHPD_CORNER_NOM);
    CHECK_INT(result.increased, 1);
    CHECK_EQ(result.rsc.commands, 1u);
    CHECK_EQ(result.rsc.completed, 1u);
    /* One command: the table's address, the corner in the data word. */
    CHECK_EQ(command_word(&tcs, SDM845_RSC_REG_CMD_MSGID, 0u), 0x00010108u);
    CHECK_EQ(command_word(&tcs, SDM845_RSC_REG_CMD_ADDR, 0u), RAIL_ADDRESS);
    CHECK_EQ(command_word(&tcs, SDM845_RSC_REG_CMD_DATA, 0u), SDM845_RPMHPD_CORNER_NOM);
    CHECK_EQ(command_word(&tcs, SDM845_RSC_REG_CMD_ENABLE, 0u), 0u);
    CHECK_EQ(command_word(&tcs, SDM845_RSC_REG_IRQ_CLEAR, 0u), 1u);
    CHECK_EQ(tcs.drv_accesses, 0u);
    CHECK_EQ(tcs.outside_accesses, 0u);
}

static void case_descent(void)
{
    TcsFake tcs;
    DbFake db;
    Sdm845CornerVote vote;
    Sdm845RscConfig config;
    Sdm845RpmpdVote result;

    g_case = "descent";
    tcs_reset(&tcs);
    attach(&tcs, &db, &vote, &config, 1);

    CHECK_STATUS(Sdm845CornerVoteRate(&vote, 344000000u, &result),
                 Sdm845CornerVoteSuccess);
    CHECK_EQ(result.corner, SDM845_RPMHPD_CORNER_SVS_L1);
    (void)memset(&tcs.memory, 0, sizeof(tcs.memory));
    tcs.log_count = 0u;

    CHECK_STATUS(Sdm845CornerVoteRate(&vote, 19200000u, &result),
                 Sdm845CornerVoteSuccess);
    CHECK_EQ(result.corner, SDM845_RPMHPD_CORNER_MIN_SVS);
    CHECK_INT(result.increased, 0);
    /* A descent asks for no response, but the transport still reclaims the slot. */
    CHECK_EQ(command_word(&tcs, SDM845_RSC_REG_CMD_MSGID, 0u), 0x00010008u);
    CHECK_EQ(command_word(&tcs, SDM845_RSC_REG_CMD_ADDR, 0u), RAIL_ADDRESS);
    CHECK_EQ(command_word(&tcs, SDM845_RSC_REG_CMD_DATA, 0u),
             SDM845_RPMHPD_CORNER_MIN_SVS);
    CHECK_EQ(result.rsc.polls, 1u);
}

static void case_missing_rail(void)
{
    TcsFake tcs;
    DbFake db;
    Sdm845CornerVote vote;
    Sdm845RscConfig config;
    Sdm845CmdDbIo io = {&db, db_read};
    Sdm845RpmpdVote result;

    g_case = "missing-rail";
    tcs_reset(&tcs);
    db_build(&db, RAIL_ADDRESS, 0);
    tcs_config(&tcs, &config);

    CHECK_STATUS(Sdm845CornerVoteAttach(&vote, io, REGION_BASE, REGION_SIZE, &config),
                 Sdm845CornerVoteNoRail);
    CHECK_EQ((uint32_t)vote.db_status, (uint32_t)Sdm845CmdDbIdNotFound);
    /* With no rail there is no address to vote on, and the vote says so rather
     * than writing a zero. */
    CHECK_STATUS(Sdm845CornerVoteRate(&vote, 430000000u, &result),
                 Sdm845CornerVoteNoRail);
    expect_no_transport(&tcs);
}

static void case_zero_rail(void)
{
    TcsFake tcs;
    DbFake db;
    Sdm845CornerVote vote;
    Sdm845RscConfig config;

    g_case = "zero-rail";
    tcs_reset(&tcs);
    db_build(&db, 0u, 1);
    tcs_config(&tcs, &config);

    CHECK_STATUS(Sdm845CornerVoteAttach(&vote, (Sdm845CmdDbIo){&db, db_read},
                                        REGION_BASE, REGION_SIZE, &config),
                 Sdm845CornerVoteNoRail);
    CHECK_EQ(vote.rail_address, 0u);
    CHECK_EQ(vote.pd.resource_address, 0u);
    expect_no_transport(&tcs);
}

static void case_bad_magic(void)
{
    TcsFake tcs;
    DbFake db;
    Sdm845CornerVote vote;
    Sdm845RscConfig config;

    g_case = "bad-magic";
    tcs_reset(&tcs);
    db_build(&db, RAIL_ADDRESS, 1);
    db.bytes[6] = 0x04u;
    tcs_config(&tcs, &config);

    CHECK_STATUS(Sdm845CornerVoteAttach(&vote, (Sdm845CmdDbIo){&db, db_read},
                                        REGION_BASE, REGION_SIZE, &config),
                 Sdm845CornerVoteCommandDb);
    CHECK_EQ((uint32_t)vote.db_status, (uint32_t)Sdm845CmdDbBadMagic);
    expect_no_transport(&tcs);
}

static void case_window_too_small(void)
{
    TcsFake tcs;
    DbFake db;
    Sdm845CornerVote vote;
    Sdm845RscConfig config;

    g_case = "window-too-small";
    tcs_reset(&tcs);
    db_build(&db, RAIL_ADDRESS, 1);
    tcs_config(&tcs, &config);

    CHECK_STATUS(Sdm845CornerVoteAttach(&vote, (Sdm845CmdDbIo){&db, db_read},
                                        REGION_BASE,
                                        SDM845_CMD_DB_HEADER_SIZE - 1u, &config),
                 Sdm845CornerVoteCommandDb);
    /* The size is checked before the magic, so nothing is read at all. */
    CHECK_EQ(db.reads, 0u);
    expect_no_transport(&tcs);
}

static void case_table_read_fails(void)
{
    TcsFake tcs;
    DbFake db;
    Sdm845CornerVote vote;
    Sdm845RscConfig config;

    g_case = "table-read-fails";
    tcs_reset(&tcs);
    db_build(&db, RAIL_ADDRESS, 1);
    db.fail_at = 3u;
    tcs_config(&tcs, &config);

    CHECK_STATUS(Sdm845CornerVoteAttach(&vote, (Sdm845CmdDbIo){&db, db_read},
                                        REGION_BASE, REGION_SIZE, &config),
                 Sdm845CornerVoteCommandDb);
    CHECK_EQ(vote.rail_address, 0u);
    expect_no_transport(&tcs);
}

static void case_rate_too_high(void)
{
    TcsFake tcs;
    DbFake db;
    Sdm845CornerVote vote;
    Sdm845RscConfig config;
    Sdm845RpmpdVote result;

    g_case = "rate-too-high";
    tcs_reset(&tcs);
    attach(&tcs, &db, &vote, &config, 1);

    CHECK_STATUS(Sdm845CornerVoteRate(&vote, 500000000u, &result),
                 Sdm845CornerVoteRateTooHigh);
    CHECK_EQ((uint32_t)vote.voter_status, (uint32_t)Sdm845RpmpdRateTooHigh);
    expect_no_transport(&tcs);
}

static void case_corner_refusals(void)
{
    TcsFake tcs;
    DbFake db;
    Sdm845CornerVote vote;
    Sdm845RscConfig config;
    Sdm845RpmpdVote result;

    g_case = "corner-refusals";
    tcs_reset(&tcs);
    attach(&tcs, &db, &vote, &config, 1);

    CHECK_STATUS(Sdm845CornerVoteCorner(&vote, 48u, &result),
                 Sdm845CornerVoteSuccess);
    CHECK_EQ(result.corner, 48u);
    CHECK_EQ(command_word(&tcs, SDM845_RSC_REG_CMD_ADDR, 0u), RAIL_ADDRESS);
    CHECK_EQ(command_word(&tcs, SDM845_RSC_REG_CMD_DATA, 0u), 48u);

    CHECK_STATUS(Sdm845CornerVoteCorner(&vote, 50u, &result),
                 Sdm845CornerVoteUnknownCorner);
    CHECK_STATUS(Sdm845CornerVoteCorner(&vote, SDM845_RPMHPD_CORNER_TURBO_L1, &result),
                 Sdm845CornerVoteSuccess);
    CHECK_EQ(result.corner, 416u);
    CHECK_INT(result.increased, 1);
}

static void case_arguments(void)
{
    TcsFake tcs;
    DbFake db;
    Sdm845CornerVote vote;
    Sdm845RscConfig config;
    Sdm845RpmpdVote result;
    Sdm845CmdDbIo io = {&db, db_read};
    Sdm845CmdDbIo unreadable = {&db, 0};

    g_case = "arguments";
    tcs_reset(&tcs);
    (void)memset(&vote, 0, sizeof(vote));
    db_build(&db, RAIL_ADDRESS, 1);
    tcs_config(&tcs, &config);

    CHECK_STATUS(Sdm845CornerVoteAttach(0, io, REGION_BASE, REGION_SIZE, &config),
                 Sdm845CornerVoteArgument);
    CHECK_STATUS(Sdm845CornerVoteAttach(&vote, io, REGION_BASE, REGION_SIZE, 0),
                 Sdm845CornerVoteArgument);
    CHECK_STATUS(Sdm845CornerVoteAttach(&vote, unreadable, REGION_BASE, REGION_SIZE,
                                        &config),
                 Sdm845CornerVoteArgument);
    CHECK_STATUS(Sdm845CornerVoteAttach(&vote, io, REGION_BASE, 0u, &config),
                 Sdm845CornerVoteArgument);
    CHECK_EQ(db.reads, 0u);
    expect_no_transport(&tcs);

    CHECK_STATUS(Sdm845CornerVoteRate(0, 430000000u, &result),
                 Sdm845CornerVoteArgument);
    CHECK_STATUS(Sdm845CornerVoteRate(&vote, 430000000u, 0),
                 Sdm845CornerVoteArgument);
    CHECK_STATUS(Sdm845CornerVoteCorner(0, 48u, &result),
                 Sdm845CornerVoteArgument);
    CHECK_STATUS(Sdm845CornerVoteCorner(&vote, 48u, 0),
                 Sdm845CornerVoteArgument);
    /* A vote before an attach is a NoRail, not an Argument: the caller did give
     * a domain, it just has no address yet. */
    CHECK_STATUS(Sdm845CornerVoteRate(&vote, 430000000u, &result),
                 Sdm845CornerVoteNoRail);
    expect_no_transport(&tcs);
}

static void case_transport_failure(void)
{
    TcsFake tcs;
    DbFake db;
    Sdm845CornerVote vote;
    Sdm845RscConfig config;
    Sdm845RpmpdVote result;

    g_case = "transport-failure";
    tcs_reset(&tcs);
    attach(&tcs, &db, &vote, &config, 1);
    tcs.fail_write_at = 2u;

    CHECK_STATUS(Sdm845CornerVoteRate(&vote, 430000000u, &result),
                 Sdm845CornerVoteTransport);
    CHECK_EQ((uint32_t)vote.voter_status, (uint32_t)Sdm845RpmpdTransport);
    /* A half-written TCS leaves the corner where it was. */
    CHECK_EQ(vote.pd.current_corner, 0u);
    CHECK_EQ(command_word(&tcs, SDM845_RSC_REG_CMD_ENABLE, 0u), 0u);
}

static void case_names(void)
{
    g_case = "names";

    CHECK_INT(
        strcmp(Sdm845CornerVoteStatusName(Sdm845CornerVoteSuccess), "Success"), 0);
    CHECK_INT(
        strcmp(Sdm845CornerVoteStatusName(Sdm845CornerVoteCommandDb), "CommandDb"),
        0);
    CHECK_INT(strcmp(Sdm845CornerVoteStatusName(Sdm845CornerVoteNoRail), "NoRail"),
              0);
    CHECK_INT(strcmp(Sdm845CornerVoteStatusName(Sdm845CornerVoteTransport),
                     "Transport"),
              0);
    CHECK_INT(strcmp(Sdm845CornerVoteStatusName(Sdm845CornerVoteStatusCount), "?"),
              0);
}

int main(void)
{
    case_attach();
    case_vote_from_rate();
    case_descent();
    case_missing_rail();
    case_zero_rail();
    case_bad_magic();
    case_window_too_small();
    case_table_read_fails();
    case_rate_too_high();
    case_corner_refusals();
    case_arguments();
    case_transport_failure();
    case_names();

    if (g_failures != 0u) {
        printf("sdm845-corner-vote: %u failure(s)\n", g_failures);
        return 1;
    }
    printf("sdm845-corner-vote: the table lookup, the two votes, the descent and "
           "every refusal path between them passed\n");
    return 0;
}