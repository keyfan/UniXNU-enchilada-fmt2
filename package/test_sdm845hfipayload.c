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

/* a6xx_build_bw_table's addresses: the firmware's own BCM block, not an iova this kernel maps. DDR first
 * (MC0, SH0, ACV), then the three CNOC votes. */
#define DDR0_MC0 0x50000u
#define DDR0_SH0 0x5005cu
#define DDR0_ACV 0x5000cu
#define DDR0_CNOC0 0x50034u
#define DDR0_CNOC1 0x5007cu
#define DDR0_CNOC2 0x5004cu

static AdrenoHfiStartupConfig build(void)
{
    AdrenoHfiStartupConfig config;
    memset(&config, 0, sizeof config);
    CHECK_EQ(Sdm845GmuBuildStartup(kGfx, sizeof kGfx, kMx, sizeof kMx, kCx, sizeof kCx, &config),
             AdrenoHfiStartupSuccess);
    return config;
}

static void expect_config(void)
{
    const AdrenoHfiStartupConfig c = build();

    CHECK_EQ(c.gpu_count, 8u);
    CHECK_EQ(c.gmu_count, 2u);
    CHECK_EQ(c.bandwidth_count, 1u);
    CHECK_EQ(c.cnoc_count, 3u);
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

    /* a6xx_build_bw_table's three DDR commands and three CNOC commands, in the order the firmware
     * reads them ("the values for the sdm845 GMU are known and fixed"). */
    CHECK_EQ(c.cnoc_addresses[0], DDR0_CNOC0);
    CHECK_EQ(c.cnoc_addresses[1], DDR0_CNOC1);
    CHECK_EQ(c.cnoc_addresses[2], DDR0_CNOC2);
    for (unsigned i = 3; i < 6; ++i) CHECK_EQ(c.cnoc_addresses[i], 0u);
    CHECK_EQ(c.ddr_addresses[0], DDR0_MC0);
    CHECK_EQ(c.ddr_addresses[1], DDR0_SH0);
    CHECK_EQ(c.ddr_addresses[2], DDR0_ACV);
    for (unsigned i = 3; i < 8; ++i) CHECK_EQ(c.ddr_addresses[i], 0u);

    /* One bandwidth level for an a630 ("the 630 GMU doesn't do bus scaling"), with the DDR commands waited
     * on together (0x07) and the CNOC commands on the first and third (0x05), exactly as Linux writes them. */
    CHECK_EQ(c.cnoc_wait_mask, 0x05u);
    CHECK_EQ(c.ddr_wait_mask, 0x07u);
    CHECK_EQ(c.cnoc_data[0][0], 0x40000000u);
    CHECK_EQ(c.cnoc_data[0][1], 0x00000000u);
    CHECK_EQ(c.cnoc_data[0][2], 0x40000000u);
    CHECK_EQ(c.cnoc_data[1][0], 0x60000001u);
    CHECK_EQ(c.cnoc_data[1][1], 0x20000001u);
    CHECK_EQ(c.cnoc_data[1][2], 0x60000001u);
    for (unsigned level = 0; level < 2; ++level)
        for (unsigned i = 3; i < 6; ++i) CHECK_EQ(c.cnoc_data[level][i], 0u);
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

    CHECK_EQ(payload[0], 1u);             /* bw_level_num: an a630 has one level */
    CHECK_EQ(payload[1], 3u);             /* cnoc_cmds_num */
    CHECK_EQ(payload[2], 3u);             /* ddr_cmds_num */
    CHECK_EQ(payload[3], 0x05u);          /* cnoc_wait_bitmask: commands 0 and 2 */
    CHECK_EQ(payload[4], 0x07u);          /* ddr_wait_bitmask: all three */

    CHECK_EQ(payload[5], DDR0_CNOC0);
    CHECK_EQ(payload[6], DDR0_CNOC1);
    CHECK_EQ(payload[7], DDR0_CNOC2);
    for (unsigned i = 8; i < 11; ++i) CHECK_EQ(payload[i], 0u);
    CHECK_EQ(payload[11], 0x40000000u);   /* cnoc_cmds_data[0][0]: commit */
    CHECK_EQ(payload[12], 0x00000000u);   /* cnoc_cmds_data[0][1]: no vote */
    CHECK_EQ(payload[13], 0x40000000u);   /* cnoc_cmds_data[0][2]: commit */
    for (unsigned i = 14; i < 17; ++i) CHECK_EQ(payload[i], 0u);
    CHECK_EQ(payload[17], 0x60000001u);   /* cnoc_cmds_data[1][0]: valid + commit */
    CHECK_EQ(payload[18], 0x20000001u);   /* cnoc_cmds_data[1][1]: request, no commit */
    CHECK_EQ(payload[19], 0x60000001u);   /* cnoc_cmds_data[1][2]: valid + commit */
    for (unsigned i = 20; i < 23; ++i) CHECK_EQ(payload[i], 0u);
    CHECK_EQ(payload[23], DDR0_MC0);
    CHECK_EQ(payload[24], DDR0_SH0);
    CHECK_EQ(payload[25], DDR0_ACV);
    for (unsigned i = 26; i < 31; ++i) CHECK_EQ(payload[i], 0u);
    CHECK_EQ(payload[31], 0x40000000u);   /* ddr_cmds_data[0][0]: MC0 commit */
    CHECK_EQ(payload[32], 0x40000000u);   /* ddr_cmds_data[0][1]: SH0 commit */
    CHECK_EQ(payload[33], 0x40000000u);   /* ddr_cmds_data[0][2]: ACV commit */
    for (unsigned i = 34; i < 159; ++i) CHECK_EQ(payload[i], 0u);

    /* No address may repeat: AdrenoHfiStartupValidate refuses a collision, and the six upstream constants are
     * distinct. */
    CHECK(DDR0_MC0 != DDR0_SH0 && DDR0_SH0 != DDR0_ACV && DDR0_MC0 != DDR0_ACV);
    CHECK(DDR0_CNOC0 != DDR0_CNOC1 && DDR0_CNOC1 != DDR0_CNOC2 && DDR0_CNOC0 != DDR0_CNOC2);
}

static void expect_legacy_payloads(void)
{
    AdrenoHfiStartupConfig c = build();
    /* What Sdm845GmuColdStart puts in the config it hands the protocol for an a630: the flag, the debug
     * buffer INIT reports, and the boot state. COLD is 1 (a6xx_gmu.h:31), not 0: this path has just
     * written the image into ITCM and taken the CM3 out of reset, so the firmware is booting cold. */
    c.legacy = 1;
    c.debug_address = 0x60000000u;
    c.debug_size = 0x4000u;
    c.boot_state = ADRENO_HFI_COLD_BOOT;

    uint32_t payload[159];
    uint32_t id = 0;
    size_t words = 0;

    /* INIT: struct a6xx_hfi_msg_gmu_init_cmd {seg_id, dbg_buffer_addr, dbg_buffer_size, boot_state}. */
    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStageInit, &id, payload, 159, &words),
             AdrenoHfiStartupSuccess);
    CHECK_EQ(id, 0u);                     /* HFI_H2F_MSG_INIT */
    CHECK_EQ(words, 4u);
    CHECK_EQ(payload[0], 0u);             /* seg_id */
    CHECK_EQ(payload[1], 0x60000000u);
    CHECK_EQ(payload[2], 0x4000u);
    CHECK_EQ(payload[3], 1u);             /* GMU_COLD_BOOT, which is 1 and not 0 */

    /* The same INIT with a warm state: the encoder must carry whatever the caller set, so the one word
     * above is a fact about the board's choice and not a constant the encoder invents. */
    c.boot_state = ADRENO_HFI_WARM_BOOT;
    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStageInit, &id, payload, 159, &words),
             AdrenoHfiStartupSuccess);
    CHECK_EQ(words, 4u);
    CHECK_EQ(payload[3], 0u);
    c.boot_state = ADRENO_HFI_COLD_BOOT;

    /* FW_VERSION: one word, the version the driver says it supports, "1.10". */
    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStageFwVersion, &id, payload, 159, &words),
             AdrenoHfiStartupSuccess);
    CHECK_EQ(id, 1u);                     /* HFI_H2F_MSG_FW_VERSION */
    CHECK_EQ(words, 1u);
    CHECK_EQ(payload[0], 0x100a0000u);

    /* The v1 performance table: two words per level and no ACD word, over the whole fixed struct. */
    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStagePerformance, &id, payload, 159, &words),
             AdrenoHfiStartupSuccess);
    CHECK_EQ(id, 4u);                     /* HFI_H2F_MSG_PERF_TABLE */
    CHECK_EQ(words, 42u);
    CHECK_EQ(payload[0], 8u);
    CHECK_EQ(payload[1], 2u);
    static const uint32_t gpu_vote[8] = {0x00000000u, 0x00400101u, 0x00800102u, 0x00c00103u,
                                         0x01000104u, 0x01400105u, 0x01800106u, 0x01a00107u};
    static const uint32_t gpu_khz[8] = {0u, 257000u, 342000u, 414000u,
                                        520000u, 596000u, 675000u, 710000u};
    for (unsigned i = 0; i < 8; ++i) {
        CHECK_EQ(payload[2 + 2 * i], gpu_vote[i]);
        CHECK_EQ(payload[3 + 2 * i], gpu_khz[i]);
    }
    /* gx_votes are 16 rows of two words (so cx_votes begin at 2 + 32 = 34); the eight rows this board does
     * not use, and the two spare cx rows, stay zero. */
    for (unsigned i = 2u + 2u * c.gpu_count; i < 34u; ++i) CHECK_EQ(payload[i], 0u);
    CHECK_EQ(payload[34], 0x00000000u);
    CHECK_EQ(payload[35], 0u);
    CHECK_EQ(payload[36], 0x00300101u);
    CHECK_EQ(payload[37], 200000u);
    for (unsigned i = 34u + 2u * c.gmu_count; i < 42u; ++i) CHECK_EQ(payload[i], 0u);

    /* The bandwidth table is the same message on both paths, and TEST closes an HFI v1 startup. */
    words = 99;
    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStageBandwidth, &id, payload, 159, &words),
             AdrenoHfiStartupSuccess);
    CHECK_EQ(id, 3u);
    CHECK_EQ(words, 159u);

    words = 99;
    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStageTest, &id, payload, 159, &words),
             AdrenoHfiStartupSuccess);
    CHECK_EQ(id, 5u);                     /* HFI_H2F_MSG_TEST */
    CHECK_EQ(words, 0u);

    /* The two stages that belong to the other path are refused in both directions. */
    words = 99;
    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStageCoreStart, &id, payload, 159, &words),
             AdrenoHfiStartupInvalid);
    CHECK_EQ(words, 0u);
    CHECK_EQ(AdrenoHfiStartupEncode(&c, AdrenoHfiStageStart, &id, payload, 159, &words),
             AdrenoHfiStartupInvalid);

    const AdrenoHfiStartupConfig modern = build();
    CHECK_EQ(AdrenoHfiStartupEncode(&modern, AdrenoHfiStageInit, &id, payload, 159, &words),
             AdrenoHfiStartupInvalid);
    CHECK_EQ(AdrenoHfiStartupEncode(&modern, AdrenoHfiStageFwVersion, &id, payload, 159, &words),
             AdrenoHfiStartupInvalid);
    CHECK_EQ(AdrenoHfiStartupEncode(&modern, AdrenoHfiStageTest, &id, payload, 159, &words),
             AdrenoHfiStartupInvalid);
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
    expect_legacy_payloads();
    expect_tail();
    expect_refusals();
    printf("sdm845-hfi-payload: %u checks, %u failures\n", g_checks, g_failures);
    if (g_failures) return 1;
    printf("sdm845-hfi-payload: the startup payloads say what the board measured -- "
           "eight GPU levels with packed votes and kHz, the bandwidth table's commit words, "
           "the a630's INIT/FW_VERSION/TEST with its two-word performance rows, and the "
           "two-word tail\n");
    return 0;
}