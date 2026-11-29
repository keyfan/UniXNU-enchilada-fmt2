/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The four HFI startup payloads, word by word.
 *
 * The composition tests pin the message ids (4, 3, 14, 10) and their word counts
 * (58, 159, 1, 0), which says the sequence is complete and in order, but not what
 * it says.  Everything the GMU is told about frequency, voltage and bandwidth
 * lives in those words, so a vote written at the wrong offset, a Hz value written
 * where kHz belongs, or a lost commit bit reaches the firmware silently: the GMU
 * would load, start, and then run at whatever it decides.
 *
 * The layouts are upstream's, from drivers/gpu/drm/msm/adreno/a6xx_hfi.h (Linux
 * v6.6):
 *   struct a6xx_hfi_msg_perf_table      header, num_gpu_levels, num_gmu_levels,
 *                                       struct perf_gx_level gx_votes[16] {u32
 *                                       vote, u32 acd, u32 freq},
 *                                       struct perf_level cx_votes[4] {vote, freq}
 *   struct a6xx_hfi_msg_bw_table        header, bw_level_num, cnoc_cmds_num,
 *                                       ddr_cmds_num, cnoc_wait_bitmask,
 *                                       ddr_wait_bitmask, cnoc_cmds_addrs[6],
 *                                       cnoc_cmds_data[2][6], ddr_cmds_addrs[8],
 *                                       ddr_cmds_data[16][8]
 *   struct a6xx_hfi_msg_core_fw_start   header, handle
 *   struct a6xx_hfi_msg_start           header
 * The payload excludes the header, which is why the perf table's first word is
 * num_gpu_levels and not the header word.
 *
 * The numbers below are measured: they are what Sdm845GmuBuildStartup produces
 * for the rail tables in the board's OPP nodes (GPU 257..710 MHz at RPMh levels
 * 0x40..0x1a0, GMU 200 MHz at 0x30) and the four BCM addresses the archive is
 * told.  Each vote packs the primary rail's level in bits 31:16, the secondary
 * rail's index in bits 15:8 and the primary rail's index in bits 7:0, so
 * 0x00400101 is "GPU rail level 0x40, MX index 1, GPU index 1".
 */
#include <stdio.h>
#include <string.h>

#include "AdrenoHfiStartup.h"
#include "Sdm845Gmu.h"

static unsigned g_checks;
static unsigned g_failures;

#define CHECK(cond) do { \
    ++g_checks; \
    if (!(cond)) { ++g_failures; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

#define CHECK_EQ(actual, expected) do { \
    unsigned long long check_actual = (unsigned long long)(actual); \
    unsigned long long check_expected = (unsigned long long)(expected); \
    ++g_checks; \
    if (check_actual != check_expected) { \
        ++g_failures; \
        printf("FAIL %s:%d: %s == 0x%llx, want 0x%llx\n", __FILE__, __LINE__, #actual, \
               check_actual, check_expected); \
    } \
} while (0)

/* The board's OPP rail tables, little-endian pairs: a leading zero, then the RPMh
 * levels in ascending order.  kGfx is gpu_opp_table's eight entries (the off row
 * plus 257..710 MHz), kMx the GPU's MX rails, kCx the GMU's CX rails (0x30 is the
 * 200 MHz row, 0x80 the 400 MHz one that a boost would use). */
static const uint8_t kGfx[] = {0x00,0x00, 0x40,0x00, 0x80,0x00, 0xc0,0x00,
                               0x00,0x01, 0x40,0x01, 0x80,0x01, 0xa0,0x01};
static const uint8_t kMx[]  = {0x00,0x00, 0x40,0x00};
static const uint8_t kCx[]  = {0x00,0x00, 0x30,0x00};

#define MC0 0x10000000u
#define SH0 0x20000000u
#define ACV 0x30000000u
#define CN0 0x40000000u

static AdrenoHfiStartupConfig build(void)
{
    AdrenoHfiStartupConfig config;
    memset(&config, 0, sizeof config);
    CHECK_EQ(Sdm845GmuBuildStartup(kGfx, sizeof kGfx, kMx, sizeof kMx, kCx, sizeof kCx,
                                   MC0, SH0, ACV, CN0, &config), AdrenoHfiStartupSuccess);
    return config;
}

static void expect_config(void)
{
    const AdrenoHfiStartupConfig c = build();

    CHECK_EQ(c.gpu_count, 8u);
    CHECK_EQ(c.gmu_count, 2u);
    CHECK_EQ(c.bandwidth_count, 1u);
    CHECK_EQ(c.cnoc_count, 1u);
    CHECK_EQ(c.ddr_count, 3u);

    /* 8 gpu levels, off first, each with the packed vote and kHz the firmware reads. */
    static const uint64_t gpu_hz[8] = {0, 257000000, 342000000, 414000000,
                                       520000000, 596000000, 675000000, 710000000};
    static const uint32_t gpu_vote[8] = {0x00000000u, 0x00400101u, 0x00800102u, 0x00c00103u,
                                         0x01000104u, 0x01400105u, 0x01800106u, 0x01a00107u};
    for (unsigned i = 0; i < 8; ++i) {
        CHECK_EQ(c.gpu[i].hz, gpu_hz[i]);
        CHECK_EQ(c.gpu[i].vote, gpu_vote[i]);
    }
    static const uint64_t gmu_hz[2] = {0, 200000000};
    static const uint32_t gmu_vote[2] = {0x00000000u, 0x00300101u};
    for (unsigned i = 0; i < 2; ++i) {
        CHECK_EQ(c.gmu[i].hz, gmu_hz[i]);
        CHECK_EQ(c.gmu[i].vote, gmu_vote[i]);
    }

    /* The bandwidth table's three DDR commands are MC0, SH0 and ACV, in that order;
     * CN0 is the single CNOC command.  All four are 4-byte aligned and non-zero. */
    CHECK_EQ(c.cnoc_addresses[0], CN0);
    for (unsigned i = 1; i < 6; ++i) CHECK_EQ(c.cnoc_addresses[i], 0u);
    CHECK_EQ(c.ddr_addresses[0], MC0);
    CHECK_EQ(c.ddr_addresses[1], SH0);
    CHECK_EQ(c.ddr_addresses[2], ACV);
    for (unsigned i = 3; i < 8; ++i) CHECK_EQ(c.ddr_addresses[i], 0u);

    /* One bandwidth level, and all three DDR commands commit on it (wait mask bit
     * 0 set): the archived builder writes a single level, so the three commits are
     * one bitmask rather than one bit per command. */
    CHECK_EQ(c.cnoc_wait_mask, 1u);
    CHECK_EQ(c.ddr_wait_mask, 1u);
    CHECK_EQ(c.cnoc_data[0][0], 0x40000000u);
    CHECK_EQ(c.cnoc_data[1][0], 0x60000001u);
    for (unsigned i = 1; i < 6; ++i) {
        CHECK_EQ(c.cnoc_data[0][i], 0u);
        CHECK_EQ(c.cnoc_data[1][i], 0u);
    }
    for (unsigned i = 0; i < 3; ++i) CHECK_EQ(c.ddr_data[0][i], 0x40000000u);
    for (unsigned i = 3; i < 8; ++i) CHECK_EQ(c.ddr_data[0][i], 0u);
    for (unsigned level = 1; level < 16; ++level)
        for (unsigned i = 0; i < 8; ++i) CHECK_EQ(c.ddr_data[level][i], 0u);
}

static void expect_perf_table(void)
{
    const AdrenoHfiStartupConfig c = build();
    uint32_t payload[159];
    uint32_t id = 0;
    size_t words = 0;

    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStagePerformance, &id, payload, 159, &words),
             AdrenoHfiStartupSuccess);
    CHECK_EQ(id, 4u);                     /* HFI_H2F_MSG_PERF_TABLE */
    CHECK_EQ(words, 58u);

    CHECK_EQ(payload[0], 8u);             /* num_gpu_levels */
    CHECK_EQ(payload[1], 2u);             /* num_gmu_levels */
    for (unsigned i = 0; i < 8; ++i) {
        CHECK_EQ(payload[2 + 3 * i], c.gpu[i].vote);
        CHECK_EQ(payload[3 + 3 * i], 0xffffffffu);          /* acd: none */
        CHECK_EQ(payload[4 + 3 * i], c.gpu[i].hz / 1000u);  /* kHz, not Hz */
    }
    for (unsigned i = 0; i < 2; ++i) {
        CHECK_EQ(payload[50 + 2 * i], c.gmu[i].vote);
        CHECK_EQ(payload[51 + 2 * i], c.gmu[i].hz / 1000u);
    }
    /* gx_votes are 16 slots of 3 words (so cx_votes begin at 2 + 48 = 50) and
     * cx_votes are 4 slots of 2; the two slots this board does not use are zero,
     * which keeps a future fifth level from reading a stale word. */
    for (unsigned i = 50u + 2u * c.gmu_count; i < 58u; ++i) CHECK_EQ(payload[i], 0u);
}

static void expect_bandwidth_table(void)
{
    const AdrenoHfiStartupConfig c = build();
    uint32_t payload[159];
    uint32_t id = 0;
    size_t words = 0;

    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStageBandwidth, &id, payload, 159, &words),
             AdrenoHfiStartupSuccess);
    CHECK_EQ(id, 3u);                     /* HFI_H2F_MSG_BW_TABLE */
    CHECK_EQ(words, 159u);

    CHECK_EQ(payload[0], 1u);             /* bw_level_num */
    CHECK_EQ(payload[1], 1u);             /* cnoc_cmds_num */
    CHECK_EQ(payload[2], 3u);             /* ddr_cmds_num */
    CHECK_EQ(payload[3], 1u);             /* cnoc_wait_bitmask */
    CHECK_EQ(payload[4], 1u);             /* ddr_wait_bitmask */

    CHECK_EQ(payload[5], CN0);            /* cnoc_cmds_addrs[0] */
    for (unsigned i = 6; i < 11; ++i) CHECK_EQ(payload[i], 0u);
    CHECK_EQ(payload[11], 0x40000000u);   /* cnoc_cmds_data[0][0]: commit */
    for (unsigned i = 12; i < 17; ++i) CHECK_EQ(payload[i], 0u);
    CHECK_EQ(payload[17], 0x60000001u);   /* cnoc_cmds_data[1][0]: valid + commit */
    for (unsigned i = 18; i < 23; ++i) CHECK_EQ(payload[i], 0u);
    CHECK_EQ(payload[23], MC0);
    CHECK_EQ(payload[24], SH0);
    CHECK_EQ(payload[25], ACV);
    for (unsigned i = 26; i < 31; ++i) CHECK_EQ(payload[i], 0u);
    CHECK_EQ(payload[31], 0x40000000u);   /* ddr_cmds_data[0][0]: MC0 commit */
    CHECK_EQ(payload[32], 0x40000000u);   /* ddr_cmds_data[0][1]: SH0 commit */
    CHECK_EQ(payload[33], 0x40000000u);   /* ddr_cmds_data[0][2]: ACV commit */
    for (unsigned i = 34; i < 39; ++i) CHECK_EQ(payload[i], 0u);
    for (unsigned i = 39; i < 159; ++i) CHECK_EQ(payload[i], 0u);

    /* The three DDR addresses must not collide with the CNOC one, which is what
     * AdrenoHfiStartupValidate refuses. */
    CHECK(MC0 != CN0 && SH0 != CN0 && ACV != CN0);
}

static void expect_tail(void)
{
    const AdrenoHfiStartupConfig c = build();
    uint32_t payload[159];
    uint32_t id = 0;
    size_t words = 99;

    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStageCoreStart, &id, payload, 159, &words),
             AdrenoHfiStartupSuccess);
    CHECK_EQ(id, 14u);                    /* HFI_H2F_MSG_CORE_FW_START */
    CHECK_EQ(words, 1u);
    CHECK_EQ(payload[0], 0u);             /* the only handle this port sends */

    words = 99;
    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStageStart, &id, payload, 159, &words),
             AdrenoHfiStartupSuccess);
    CHECK_EQ(id, 10u);                    /* HFI_H2F_MSG_START */
    CHECK_EQ(words, 0u);
}

static void expect_refusals(void)
{
    const AdrenoHfiStartupConfig c = build();
    uint32_t payload[159];
    uint32_t id = 0;
    size_t words = 99;

    /* A payload buffer one word short is refused rather than written past. */
    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStageBandwidth, &id, payload, 158, &words),
             AdrenoHfiStartupInvalid);
    CHECK_EQ(words, 0u);

    /* The optional stages this board does not configure refuse. */
    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStageAcdEnable, &id, payload, 159, &words),
             AdrenoHfiStartupInvalid);
    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStageAcdTable, &id, payload, 159, &words),
             AdrenoHfiStartupInvalid);
    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStageIfpc, &id, payload, 159, &words),
             AdrenoHfiStartupInvalid);
    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStageNone, &id, payload, 159, &words),
             AdrenoHfiStartupInvalid);
    CHECK_EQ(AdrenoHfiStartupEncode(NULL, AdrenoHfiStageStart, &id, payload, 159, &words),
             AdrenoHfiStartupInvalid);
}

int main(void)
{
    expect_config();
    expect_perf_table();
    expect_bandwidth_table();
    expect_tail();
    expect_refusals();
    printf("sdm845-hfi-payload: %u checks, %u failures\n", g_checks, g_failures);
    if (g_failures) return 1;
    printf("sdm845-hfi-payload: the four startup payloads say what the board measured -- "
           "eight GPU levels with packed votes and kHz, the bandwidth table's commit words, "
           "and the two-word tail\n");
    return 0;
}