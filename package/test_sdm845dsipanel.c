/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for Sdm845DsiPanel.c.
 *
 * The two command blobs are copied here verbatim from dts/enchilada.dts and the register offsets are
 * restated rather than included, so this test is the second independent copy: scripts/
 * check-dsi-command-blobs.py re-extracts the blobs from the device tree and fails if the arrays below
 * drift, and an edit to an offset in the header breaks the expectations here. */
#include <stdio.h>
#include <string.h>

#include "Sdm845DsiPanel.h"

static unsigned g_failures;
static unsigned g_checks;

#define CHECK(cond)                                                                     \
    do {                                                                                \
        ++g_checks;                                                                     \
        if (!(cond)) {                                                                  \
            ++g_failures;                                                               \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                       \
        }                                                                               \
    } while (0)

#define CHECK_EQ(actual, expected)                                                      \
    do {                                                                                \
        ++g_checks;                                                                     \
        unsigned long a_ = (unsigned long)(actual);                                      \
        unsigned long e_ = (unsigned long)(expected);                                    \
        if (a_ != e_) {                                                                  \
            ++g_failures;                                                               \
            printf("FAIL %s:%d: %s == %lu, expected %lu\n", __FILE__, __LINE__, #actual, \
                   a_, e_);                                                              \
        }                                                                               \
    } while (0)

/* Register offsets, restated against the shifted base 0x0ae94004. */
#define OFF_CTRL 0x000u
#define OFF_STATUS0 0x004u
#define OFF_DMA_BASE 0x044u
#define OFF_DMA_LEN 0x048u
#define OFF_TRIG_DMA 0x08cu

#define LOG_MAX 128u
#define DMA_CAP 32u

/* qcom,mdss-dsi-on-command, 103 bytes. */
static const uint8_t kOnCommand[] = {
    0x05, 0x01, 0x00, 0x00, 0x0a, 0x00, 0x02, 0x11, 0x00, 0x39, 0x01, 0x00,
    0x00, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a, 0x15, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x02, 0x35, 0x00, 0x39, 0x01, 0x00, 0x00, 0x00, 0x00, 0x03, 0xf0,
    0xa5, 0xa5, 0x39, 0x01, 0x00, 0x00, 0x00, 0x00, 0x03, 0xf0, 0x5a, 0x5a,
    0x15, 0x01, 0x00, 0x00, 0x00, 0x00, 0x02, 0xb0, 0x07, 0x15, 0x01, 0x00,
    0x00, 0x00, 0x00, 0x02, 0xb6, 0x12, 0x39, 0x01, 0x00, 0x00, 0x00, 0x00,
    0x03, 0xf0, 0xa5, 0xa5, 0x15, 0x01, 0x00, 0x00, 0x00, 0x00, 0x02, 0x53,
    0x20, 0x15, 0x01, 0x00, 0x00, 0x00, 0x00, 0x02, 0x55, 0x00, 0x05, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x02, 0x29, 0x00,
};

/* qcom,mdss-dsi-off-command, 18 bytes. */
static const uint8_t kOffCommand[] = {
    0x05, 0x01, 0x00, 0x00, 0x28, 0x00, 0x02, 0x28, 0x00, 0x05, 0x01, 0x00,
    0x00, 0xa0, 0x00, 0x02, 0x10, 0x00,
};

/* The on list, decoded by hand from the array above: dtype, payload length, wait, payload. */
static const struct {
    uint8_t dtype;
    uint8_t length;
    uint16_t wait_ms;
    uint8_t payload[3];
} kOnExpected[] = {
    {0x05u, 2u, 10u, {0x11u, 0x00u, 0x00u}}, /* DCS 0x11 sleep out, then 10 ms */
    {0x39u, 3u, 0u, {0xf0u, 0x5au, 0x5au}},  /* vendor: manufacturer command set unlock */
    {0x15u, 2u, 0u, {0x35u, 0x00u, 0x00u}},  /* DCS_SET_TEAR_SCANLINE 0 */
    {0x39u, 3u, 0u, {0xf0u, 0xa5u, 0xa5u}},  /* vendor: lock again */
    {0x39u, 3u, 0u, {0xf0u, 0x5au, 0x5au}},  /* vendor: unlock for the next group */
    {0x15u, 2u, 0u, {0xb0u, 0x07u, 0x00u}},  /* vendor: panel parameter, index 0x07 */
    {0x15u, 2u, 0u, {0xb6u, 0x12u, 0x00u}},  /* vendor: panel parameter 0xb6 */
    {0x39u, 3u, 0u, {0xf0u, 0xa5u, 0xa5u}},
    {0x15u, 2u, 0u, {0x53u, 0x20u, 0x00u}},  /* DCS_WRITE_CONTROL_DISPLAY 0x20 */
    {0x15u, 2u, 0u, {0x55u, 0x00u, 0x00u}},  /* DCS_WRITE_POWER_SAVE 0 */
    {0x05u, 2u, 0u, {0x29u, 0x00u, 0x00u}},  /* DCS_SET_DISPLAY_ON */
};

/* ---- fake controller ---------------------------------------------------------------- */

typedef struct {
    size_t offset;
    uint32_t value;
} WriteLog;

typedef struct {
    uint32_t ctrl;       /* what a CTRL read returns */
    unsigned busy_polls; /* STATUS0 reports busy for this many reads, then clears */
    unsigned status0_reads;
    unsigned reads;
    unsigned writes;
    unsigned waits;
    unsigned wait_us_total;
    unsigned fail_read_at;   /* 1-based ordinal of a read that fails; 0 = none */
    unsigned fail_write_at;  /* 1-based ordinal of a write that fails; 0 = none */
    unsigned fail_barrier;
    WriteLog log[LOG_MAX];
    unsigned log_count;
    Sdm845GccIo table;
} Fake;

static void fake_init(Fake *f) {
    memset(f, 0, sizeof(*f));
    f->ctrl = 0x00000105u; /* ENABLE | CMD_MODE_EN folded into a live CTRL, plus CLK_EN */
    f->table.cookie = f;
}

static int fake_read(void *cookie, size_t offset, uint32_t *value) {
    Fake *f = (Fake *)cookie;
    ++f->reads;
    if (f->fail_read_at != 0u && f->reads == f->fail_read_at) return -1;
    if (offset == OFF_CTRL) {
        *value = f->ctrl;
        return 0;
    }
    if (offset == OFF_STATUS0) {
        ++f->status0_reads;
        *value = f->status0_reads <= f->busy_polls ? SDM845_DSI_PANEL_STATUS0_CMD_DMA_BUSY : 0u;
        return 0;
    }
    *value = 0u;
    return 0;
}

static int fake_write(void *cookie, size_t offset, uint32_t value) {
    Fake *f = (Fake *)cookie;
    ++f->writes;
    if (f->fail_write_at != 0u && f->writes == f->fail_write_at) return -1;
    if (f->log_count < LOG_MAX) {
        f->log[f->log_count].offset = offset;
        f->log[f->log_count].value = value;
        ++f->log_count;
    }
    return 0;
}

static int fake_barrier(void *cookie) {
    Fake *f = (Fake *)cookie;
    return f->fail_barrier ? -1 : 0;
}

static int fake_wait_us(void *cookie, unsigned us) {
    Fake *f = (Fake *)cookie;
    ++f->waits;
    f->wait_us_total += us;
    return 0;
}

static void fake_bind(Fake *f) {
    f->table.read32 = fake_read;
    f->table.write32 = fake_write;
    f->table.barrier = fake_barrier;
    f->table.wait_us = fake_wait_us;
}

/* ---- scenarios --------------------------------------------------------------------- */

static void expect_parse_on(void) {
    Sdm845DsiPanelCommand commands[SDM845_DSI_PANEL_ON_COMMANDS];
    Sdm845DsiPanelParse parse;
    memset(&parse, 0, sizeof(parse));

    CHECK_EQ(sizeof(kOnCommand), 103u);
    CHECK_EQ(Sdm845DsiPanelParseCommands(kOnCommand, sizeof(kOnCommand), commands,
                                         SDM845_DSI_PANEL_ON_COMMANDS, &parse),
             Sdm845DsiPanelSuccess);
    CHECK_EQ(parse.commands, 11u);
    CHECK_EQ(parse.commands, SDM845_DSI_PANEL_ON_COMMANDS);
    CHECK_EQ(parse.longs, 4u);
    CHECK_EQ(parse.shorts, 7u);
    CHECK_EQ(parse.bytes_consumed, 103u);
    CHECK_EQ(parse.total_wait_ms, 10u);

    CHECK_EQ(sizeof(kOnExpected) / sizeof(kOnExpected[0]), 11u);
    for (unsigned i = 0; i < 11u; ++i) {
        CHECK_EQ(commands[i].dtype, kOnExpected[i].dtype);
        CHECK_EQ(commands[i].length, kOnExpected[i].length);
        CHECK_EQ(commands[i].wait_ms, kOnExpected[i].wait_ms);
        CHECK_EQ(commands[i].last, 1u);    /* every entry declares the end-of-set flag */
        CHECK_EQ(commands[i].ack, 0u);     /* no bus turnaround anywhere in the list */
        CHECK_EQ(commands[i].channel, 0u); /* virtual channel 0 */
        for (unsigned b = 0; b < kOnExpected[i].length; ++b)
            CHECK_EQ(commands[i].payload[b], kOnExpected[i].payload[b]);
    }
}

static void expect_parse_off(void) {
    Sdm845DsiPanelCommand commands[4];
    Sdm845DsiPanelParse parse;
    memset(&parse, 0, sizeof(parse));

    CHECK_EQ(sizeof(kOffCommand), 18u);
    CHECK_EQ(Sdm845DsiPanelParseCommands(kOffCommand, sizeof(kOffCommand), commands, 4u, &parse),
             Sdm845DsiPanelSuccess);
    CHECK_EQ(parse.commands, 2u);
    CHECK_EQ(parse.commands, SDM845_DSI_PANEL_OFF_COMMANDS);
    CHECK_EQ(parse.longs, 0u);
    CHECK_EQ(parse.shorts, 2u);
    CHECK_EQ(parse.bytes_consumed, 18u);
    CHECK_EQ(parse.total_wait_ms, 200u);
    CHECK_EQ(commands[0].dtype, 0x05u);
    CHECK_EQ(commands[0].wait_ms, 40u);
    CHECK_EQ(commands[0].payload[0], 0x28u); /* display off, then 40 ms */
    CHECK_EQ(commands[1].dtype, 0x05u);
    CHECK_EQ(commands[1].wait_ms, 160u);
    CHECK_EQ(commands[1].payload[0], 0x10u); /* sleep in, then 160 ms */
}

static void expect_packets(void) {
    Sdm845DsiPanelCommand commands[SDM845_DSI_PANEL_ON_COMMANDS];
    Sdm845DsiPanelParse parse;
    CHECK_EQ(Sdm845DsiPanelParseCommands(kOnCommand, sizeof(kOnCommand), commands,
                                         SDM845_DSI_PANEL_ON_COMMANDS, &parse),
             Sdm845DsiPanelSuccess);

    Sdm845DsiPanelPacket packet;
    uint8_t dma[DMA_CAP];
    unsigned length = 0u;

    /* A short write keeps its payload bytes in the header and sends four bytes. */
    CHECK_EQ(Sdm845DsiPanelBuildPacket(&commands[0], &packet), Sdm845DsiPanelSuccess);
    CHECK_EQ(packet.header[0], 0x05u);
    CHECK_EQ(packet.header[1], 0x11u);
    CHECK_EQ(packet.header[2], 0x00u);
    CHECK_EQ(packet.size, 4u);
    CHECK_EQ(packet.payload_length, 0u);

    memset(dma, 0xaa, sizeof(dma));
    CHECK_EQ(Sdm845DsiPanelBuildDmaBuffer(&commands[0], dma, sizeof(dma), &length),
             Sdm845DsiPanelSuccess);
    CHECK_EQ(length, 4u);
    CHECK_EQ(dma[0], 0x11u); /* word count low / parameter 1 */
    CHECK_EQ(dma[1], 0x00u); /* word count high / parameter 2 */
    CHECK_EQ(dma[2], 0x05u); /* the data identifier */
    CHECK_EQ(dma[3], 0x80u); /* last packet, and not long */
    CHECK_EQ(dma[4], 0xaau); /* nothing beyond the four bytes was touched */

    /* A long write carries its length in the header and its bytes after it, padded to four. */
    CHECK_EQ(Sdm845DsiPanelBuildPacket(&commands[1], &packet), Sdm845DsiPanelSuccess);
    CHECK_EQ(packet.header[0], 0x39u);
    CHECK_EQ(packet.header[1], 0x03u);
    CHECK_EQ(packet.header[2], 0x00u);
    CHECK_EQ(packet.size, 7u);
    CHECK_EQ(packet.payload_length, 3u);
    CHECK_EQ(packet.payload[0], 0xf0u);

    CHECK_EQ(Sdm845DsiPanelBuildDmaBuffer(&commands[1], dma, sizeof(dma), &length),
             Sdm845DsiPanelSuccess);
    CHECK_EQ(length, 8u);
    CHECK_EQ(dma[0], 0x03u);
    CHECK_EQ(dma[1], 0x00u);
    CHECK_EQ(dma[2], 0x39u);
    CHECK_EQ(dma[3], 0xc0u); /* last | long */
    CHECK_EQ(dma[4], 0xf0u);
    CHECK_EQ(dma[5], 0x5au);
    CHECK_EQ(dma[6], 0x5au);
    CHECK_EQ(dma[7], 0xffu); /* the one byte of pad */

    /* A longer long write pads with as many 0xff bytes as the rounding needs. */
    Sdm845DsiPanelCommand wide;
    memset(&wide, 0, sizeof(wide));
    wide.dtype = 0x39u;
    wide.last = 1u;
    wide.length = 5u;
    for (unsigned i = 0; i < 5u; ++i) wide.payload[i] = (uint8_t)(0x60u + i);
    CHECK_EQ(Sdm845DsiPanelBuildPacket(&wide, &packet), Sdm845DsiPanelSuccess);
    CHECK_EQ(packet.size, 9u);
    memset(dma, 0xaa, sizeof(dma));
    CHECK_EQ(Sdm845DsiPanelBuildDmaBuffer(&wide, dma, sizeof(dma), &length),
             Sdm845DsiPanelSuccess);
    CHECK_EQ(length, 12u);
    CHECK_EQ(dma[8], 0x64u); /* the fifth payload byte: 0x60 + 4 */
    CHECK_EQ(dma[9], 0xffu);
    CHECK_EQ(dma[10], 0xffu);
    CHECK_EQ(dma[11], 0xffu);
}

static void expect_send_one(void) {
    Sdm845DsiPanelCommand commands[SDM845_DSI_PANEL_ON_COMMANDS];
    Sdm845DsiPanelParse parse;
    CHECK_EQ(Sdm845DsiPanelParseCommands(kOnCommand, sizeof(kOnCommand), commands,
                                         SDM845_DSI_PANEL_ON_COMMANDS, &parse),
             Sdm845DsiPanelSuccess);

    Fake f;
    fake_init(&f);
    fake_bind(&f);
    uint8_t dma[DMA_CAP];
    Sdm845DsiPanelResult result;
    memset(&result, 0, sizeof(result));

    CHECK_EQ(Sdm845DsiPanelSendCommand(&f.table, dma, sizeof(dma), 0x9d400000u, &commands[1],
                                       &result),
             Sdm845DsiPanelSuccess);
    CHECK_EQ(result.commands_sent, 1u);
    CHECK_EQ(result.bytes_sent, 8u);
    CHECK_EQ(result.dma_length, 8u);
    CHECK_EQ(result.ctrl_before, 0x00000105u);
    CHECK_EQ(result.ctrl_after, result.ctrl_before); /* the restore puts back what was there */
    CHECK_EQ(result.polls, 1u);
    CHECK_EQ(result.reads, 2u); /* CTRL, then one STATUS0 */
    CHECK_EQ(result.writes, 5u); /* prepare, base, len, trigger, restore */

    CHECK_EQ(f.log_count, 5u);
    CHECK_EQ(f.log[0].offset, OFF_CTRL);
    CHECK_EQ(f.log[0].value, 0x00000105u); /* both bits were already set */
    CHECK_EQ(f.log[0].value & SDM845_DSI_PANEL_CTRL_ENABLE, SDM845_DSI_PANEL_CTRL_ENABLE);
    CHECK_EQ(f.log[0].value & SDM845_DSI_PANEL_CTRL_CMD_MODE_EN, SDM845_DSI_PANEL_CTRL_CMD_MODE_EN);
    CHECK_EQ(f.log[1].offset, OFF_DMA_BASE);
    CHECK_EQ(f.log[1].value, 0x9d400000u);
    CHECK_EQ(f.log[2].offset, OFF_DMA_LEN);
    CHECK_EQ(f.log[2].value, 8u);
    CHECK_EQ(f.log[3].offset, OFF_TRIG_DMA);
    CHECK_EQ(f.log[3].value, 1u);
    CHECK_EQ(f.log[4].offset, OFF_CTRL);
    CHECK_EQ(f.log[4].value, 0x00000105u);

    /* A dormant controller is brought up for the transfer and then put back down: prepare must
     * assert both bits, and the restore must clear them again. */
    fake_init(&f);
    fake_bind(&f);
    f.ctrl = 0x00000100u; /* only CLK_EN */
    memset(&result, 0, sizeof(result));
    CHECK_EQ(Sdm845DsiPanelSendCommand(&f.table, dma, sizeof(dma), 0x9d400000u, &commands[0],
                                       &result),
             Sdm845DsiPanelSuccess);
    CHECK_EQ(f.log[0].value, 0x00000105u);
    CHECK_EQ(f.log[4].value, 0x00000100u);
}

static void expect_send_list(void) {
    Sdm845DsiPanelCommand commands[SDM845_DSI_PANEL_ON_COMMANDS];
    Sdm845DsiPanelParse parse;
    CHECK_EQ(Sdm845DsiPanelParseCommands(kOnCommand, sizeof(kOnCommand), commands,
                                         SDM845_DSI_PANEL_ON_COMMANDS, &parse),
             Sdm845DsiPanelSuccess);

    Fake f;
    fake_init(&f);
    fake_bind(&f);
    uint8_t dma[DMA_CAP];
    Sdm845DsiPanelResult result;
    memset(&result, 0, sizeof(result));

    CHECK_EQ(Sdm845DsiPanelSendCommands(&f.table, dma, sizeof(dma), 0x9d400000u, commands,
                                        SDM845_DSI_PANEL_ON_COMMANDS, &result),
             Sdm845DsiPanelSuccess);
    CHECK_EQ(result.status, Sdm845DsiPanelSuccess);
    CHECK_EQ(result.commands_sent, 11u);
    /* Seven short writes of four bytes and four long writes of eight. */
    CHECK_EQ(result.bytes_sent, 7u * 4u + 4u * 8u);
    CHECK_EQ(result.writes, 11u * 5u);
    CHECK_EQ(result.reads, 11u * 2u);
    CHECK_EQ(result.polls, 11u);
    /* Only the sleep-out asks for a settle time; the rest run back to back. */
    CHECK_EQ(result.waited_ms, 10u);
    CHECK_EQ(f.waits, 1u);
    CHECK_EQ(f.wait_us_total, 10000u);

    /* The off list delays twice, for 200 ms in total. */
    Sdm845DsiPanelCommand off[4];
    Sdm845DsiPanelParse off_parse;
    CHECK_EQ(Sdm845DsiPanelParseCommands(kOffCommand, sizeof(kOffCommand), off, 4u, &off_parse),
             Sdm845DsiPanelSuccess);
    fake_init(&f);
    fake_bind(&f);
    memset(&result, 0, sizeof(result));
    CHECK_EQ(Sdm845DsiPanelSendCommands(&f.table, dma, sizeof(dma), 0x9d400000u, off, 2u, &result),
             Sdm845DsiPanelSuccess);
    CHECK_EQ(result.commands_sent, 2u);
    CHECK_EQ(result.waited_ms, 200u);
    CHECK_EQ(f.waits, 2u);
    CHECK_EQ(f.wait_us_total, 200000u);
    /* Every transfer re-uses the same buffer address. */
    CHECK_EQ(f.log[1].offset, OFF_DMA_BASE);
    CHECK_EQ(f.log[6].offset, OFF_DMA_BASE);
    CHECK_EQ(f.log[6].value, 0x9d400000u);
}

static void expect_timeout(void) {
    Sdm845DsiPanelCommand commands[SDM845_DSI_PANEL_ON_COMMANDS];
    Sdm845DsiPanelParse parse;
    CHECK_EQ(Sdm845DsiPanelParseCommands(kOnCommand, sizeof(kOnCommand), commands,
                                         SDM845_DSI_PANEL_ON_COMMANDS, &parse),
             Sdm845DsiPanelSuccess);

    Fake f;
    fake_init(&f);
    fake_bind(&f);
    f.busy_polls = SDM845_DSI_PANEL_POLL_BUDGET; /* never clears */
    uint8_t dma[DMA_CAP];
    Sdm845DsiPanelResult result;
    memset(&result, 0, sizeof(result));

    CHECK_EQ(Sdm845DsiPanelSendCommand(&f.table, dma, sizeof(dma), 0x9d400000u, &commands[0],
                                       &result),
             Sdm845DsiPanelTimeout);
    CHECK_EQ(result.polls, SDM845_DSI_PANEL_POLL_BUDGET);
    CHECK_EQ(result.status0, SDM845_DSI_PANEL_STATUS0_CMD_DMA_BUSY);
    CHECK_EQ(result.commands_sent, 1u);
    /* The restore still happened after the timeout: a stuck transfer must not leave CMD_MODE_EN
     * asserted, or the next prepare would be a silent no-op. */
    CHECK_EQ(f.log[f.log_count - 1].offset, OFF_CTRL);
    CHECK_EQ(f.log[f.log_count - 1].value, f.ctrl);
    CHECK_EQ(result.ctrl_after, result.ctrl_before);

    /* The list stops at the command that timed out and reports what went out. */
    fake_init(&f);
    fake_bind(&f);
    f.busy_polls = SDM845_DSI_PANEL_POLL_BUDGET;
    memset(&result, 0, sizeof(result));
    CHECK_EQ(Sdm845DsiPanelSendCommands(&f.table, dma, sizeof(dma), 0x9d400000u, commands, 11u,
                                        &result),
             Sdm845DsiPanelTimeout);
    CHECK_EQ(result.commands_sent, 0u);
    CHECK_EQ(result.status, Sdm845DsiPanelTimeout);
}

static void expect_io_failures(void) {
    Sdm845DsiPanelCommand commands[SDM845_DSI_PANEL_ON_COMMANDS];
    Sdm845DsiPanelParse parse;
    CHECK_EQ(Sdm845DsiPanelParseCommands(kOnCommand, sizeof(kOnCommand), commands,
                                         SDM845_DSI_PANEL_ON_COMMANDS, &parse),
             Sdm845DsiPanelSuccess);

    uint8_t dma[DMA_CAP];
    Sdm845DsiPanelResult result;

    {
        Fake f;
        fake_init(&f);
        fake_bind(&f);
        f.fail_read_at = 1u; /* the CTRL read that starts prepare */
        memset(&result, 0, sizeof(result));
        CHECK_EQ(Sdm845DsiPanelSendCommand(&f.table, dma, sizeof(dma), 0x9d400000u, &commands[0],
                                           &result),
                 Sdm845DsiPanelIoError);
        CHECK_EQ(f.writes, 0u); /* nothing was written after the read failed */
    }
    {
        Fake f;
        fake_init(&f);
        fake_bind(&f);
        f.fail_write_at = 1u; /* the prepare write */
        CHECK_EQ(Sdm845DsiPanelSendCommand(&f.table, dma, sizeof(dma), 0x9d400000u, &commands[0],
                                           &result),
                 Sdm845DsiPanelIoError);
        CHECK_EQ(f.writes, 1u);
    }
    {
        Fake f;
        fake_init(&f);
        fake_bind(&f);
        f.fail_write_at = 4u; /* the trigger */
        CHECK_EQ(Sdm845DsiPanelSendCommand(&f.table, dma, sizeof(dma), 0x9d400000u, &commands[0],
                                           &result),
                 Sdm845DsiPanelIoError);
        CHECK_EQ(f.log_count, 3u);
    }
    {
        Fake f;
        fake_init(&f);
        fake_bind(&f);
        f.fail_barrier = 1u;
        CHECK_EQ(Sdm845DsiPanelSendCommand(&f.table, dma, sizeof(dma), 0x9d400000u, &commands[0],
                                           &result),
                 Sdm845DsiPanelIoError);
    }
    {
        Fake f;
        fake_init(&f);
        fake_bind(&f);
        f.fail_write_at = 5u; /* the restore write */
        CHECK_EQ(Sdm845DsiPanelSendCommand(&f.table, dma, sizeof(dma), 0x9d400000u, &commands[0],
                                           &result),
                 Sdm845DsiPanelIoError);
        CHECK_EQ(f.log_count, 4u);
    }
    {
        Fake f;
        fake_init(&f);
        fake_bind(&f);
        f.fail_read_at = 3u; /* the second STATUS0 read, i.e. mid poll */
        f.busy_polls = 10u;
        CHECK_EQ(Sdm845DsiPanelSendCommand(&f.table, dma, sizeof(dma), 0x9d400000u, &commands[0],
                                           &result),
                 Sdm845DsiPanelIoError);
        CHECK_EQ(result.reads, 2u); /* the CTRL read and the first STATUS0 read landed */
        CHECK_EQ(result.polls, 1u); /* and the poll counter kept that first sample */
    }
}

static void expect_refusals(void) {
    Sdm845DsiPanelCommand commands[16];
    Sdm845DsiPanelParse parse;
    Sdm845DsiPanelResult result;
    uint8_t dma[DMA_CAP];

    /* A bus without the full shape is refused before anything is written. */
    CHECK_EQ(Sdm845DsiPanelSendCommands(NULL, dma, sizeof(dma), 0u, commands, 1u, &result),
             Sdm845DsiPanelArgument);
    Fake f;
    fake_init(&f);
    CHECK_EQ(Sdm845DsiPanelSendCommands(&f.table, dma, sizeof(dma), 0u, commands, 1u, &result),
             Sdm845DsiPanelArgument); /* callbacks are still NULL */
    CHECK_EQ(Sdm845DsiPanelSendCommands(&f.table, NULL, sizeof(dma), 0u, commands, 1u, &result),
             Sdm845DsiPanelArgument);
    CHECK_EQ(Sdm845DsiPanelSendCommands(&f.table, dma, sizeof(dma), 0u, NULL, 1u, &result),
             Sdm845DsiPanelArgument);
    CHECK_EQ(Sdm845DsiPanelSendCommands(&f.table, dma, sizeof(dma), 0u, commands, 0u, &result),
             Sdm845DsiPanelArgument);
    CHECK_EQ(f.writes, 0u);

    CHECK_EQ(Sdm845DsiPanelParseCommands(NULL, 4u, commands, 16u, &parse), Sdm845DsiPanelArgument);
    CHECK_EQ(Sdm845DsiPanelParseCommands(kOnCommand, 0u, commands, 16u, &parse),
             Sdm845DsiPanelArgument);
    CHECK_EQ(Sdm845DsiPanelParseCommands(kOnCommand, 103u, commands, 0u, &parse),
             Sdm845DsiPanelArgument);
    CHECK_EQ(Sdm845DsiPanelParseCommands(kOnCommand, 103u, NULL, 16u, &parse),
             Sdm845DsiPanelArgument);
    CHECK_EQ(Sdm845DsiPanelParseCommands(kOnCommand, 103u, commands, 4u, &parse),
             Sdm845DsiPanelCapacity);

    fake_bind(&f);
    CHECK_EQ(Sdm845DsiPanelParseCommands(kOnCommand, 103u, commands, 16u, &parse),
             Sdm845DsiPanelSuccess);

    /* A buffer too small for even a short write is refused rather than overflowed. */
    unsigned small = 0u;
    CHECK_EQ(Sdm845DsiPanelBuildDmaBuffer(&commands[0], dma, 3u, &small), Sdm845DsiPanelCapacity);
    unsigned length = 0u;
    CHECK_EQ(Sdm845DsiPanelBuildDmaBuffer(&commands[0], dma, sizeof(dma), &length),
             Sdm845DsiPanelSuccess);
    CHECK_EQ(length, 4u);

    /* Packet builders refuse what the controller cannot express. */
    Sdm845DsiPanelPacket packet;
    Sdm845DsiPanelCommand bad;
    CHECK_EQ(Sdm845DsiPanelBuildPacket(NULL, &packet), Sdm845DsiPanelArgument);
    CHECK_EQ(Sdm845DsiPanelBuildPacket(&commands[0], NULL), Sdm845DsiPanelArgument);
    memset(&bad, 0, sizeof(bad));
    bad.dtype = 0x39u;
    CHECK_EQ(Sdm845DsiPanelBuildPacket(&bad, &packet), Sdm845DsiPanelArgument); /* zero length */
    bad.length = 3u;
    bad.dtype = 0x05u; /* a short write has room for two parameter bytes only */
    CHECK_EQ(Sdm845DsiPanelBuildPacket(&bad, &packet), Sdm845DsiPanelArgument);
    bad.dtype = 0x39u;
    bad.channel = 4u;
    CHECK_EQ(Sdm845DsiPanelBuildPacket(&bad, &packet), Sdm845DsiPanelArgument);
    bad.length = (uint16_t)(SDM845_DSI_PANEL_MAX_PAYLOAD + 1u);
    bad.channel = 0u;
    CHECK_EQ(Sdm845DsiPanelBuildPacket(&bad, &packet), Sdm845DsiPanelArgument);
    CHECK_EQ(Sdm845DsiPanelBuildDmaBuffer(&commands[0], NULL, 8u, &length), Sdm845DsiPanelArgument);

    CHECK_EQ(strcmp(Sdm845DsiPanelStatusName(Sdm845DsiPanelTimeout), "timeout"), 0);
    CHECK_EQ(strcmp(Sdm845DsiPanelStatusName(Sdm845DsiPanelSuccess), "success"), 0);
    CHECK_EQ(strcmp(Sdm845DsiPanelStatusName((Sdm845DsiPanelStatus)99), "unknown"), 0);
}

static void expect_malformed(void) {
    Sdm845DsiPanelCommand commands[16];
    Sdm845DsiPanelParse parse;

    /* A blob cut one byte short loses the tail of its last payload. */
    CHECK_EQ(Sdm845DsiPanelParseCommands(kOnCommand, 102u, commands, 16u, &parse),
             Sdm845DsiPanelMalformed);
    /* A header alone is not a command: the length field counts later. */
    CHECK_EQ(Sdm845DsiPanelParseCommands(kOnCommand, 6u, commands, 16u, &parse),
             Sdm845DsiPanelMalformed);

    /* A zero-length command carries no DCS byte. */
    const uint8_t zero_length[] = {0x05u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
    CHECK_EQ(Sdm845DsiPanelParseCommands(zero_length, sizeof(zero_length), commands, 16u, &parse),
             Sdm845DsiPanelMalformed);

    /* A short data type with three payload bytes has nowhere to put the third. */
    const uint8_t short_three[] = {0x15u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x03u,
                                   0x53u, 0x20u, 0x00u};
    CHECK_EQ(Sdm845DsiPanelParseCommands(short_three, sizeof(short_three), commands, 16u, &parse),
             Sdm845DsiPanelMalformed);

    /* A payload wider than this driver will build is refused, not truncated. */
    const uint8_t wide[] = {0x39u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x11u,
                            0x51u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
                            0x00u, 0x00u, 0x00u};
    CHECK_EQ(Sdm845DsiPanelParseCommands(wide, sizeof(wide), commands, 16u, &parse),
             Sdm845DsiPanelMalformed);
}

int main(void) {
    expect_parse_on();
    expect_parse_off();
    expect_packets();
    expect_send_one();
    expect_send_list();
    expect_timeout();
    expect_io_failures();
    expect_refusals();
    expect_malformed();

    printf("sdm845-dsi-panel: %u checks, %u failures\n", g_checks, g_failures);
    if (g_failures == 0) {
        printf("sdm845-dsi-panel: the eleven-command on list, the two-command off list, the DMA "
               "repack, the busy-wait, the timeout and the refusals passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}