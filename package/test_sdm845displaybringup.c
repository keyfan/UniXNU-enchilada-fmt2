/*
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Host test for Sdm845DisplayBringUp.c: the four display stages run in one call against one fake
 * board, and the reverse order for a shutdown.
 *
 * The fake register files are modelled on the ones in the four module tests, not copied from them:
 * what this file adds is the composition (did the stages run, in that order, with the right result
 * threaded through), so a disagreement here is a wiring defect rather than a register-definition
 * one.  The command blobs are synthetic on purpose - the real 103/18-byte blobs are byte-checked
 * against the board device tree by test_sdm845dsipanel.c and scripts/check-dsi-command-blobs.py, and
 * duplicating them in a third place would only add a copy that can drift.
 */
#include "Sdm845DisplayBringUp.h"

#include <stdio.h>
#include <string.h>

static unsigned g_checks;
static unsigned g_failures;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        ++g_checks;                                                                                \
        if (!(cond)) {                                                                             \
            ++g_failures;                                                                          \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                 \
        }                                                                                          \
    } while (0)

#define CHECK_EQ(actual, expected)                                                                 \
    do {                                                                                           \
        unsigned long long check_actual = (unsigned long long)(actual);                            \
        unsigned long long check_expected = (unsigned long long)(expected);                        \
        ++g_checks;                                                                                \
        if (check_actual != check_expected) {                                                      \
            ++g_failures;                                                                          \
            printf("FAIL %s:%d: %s == 0x%llx, want 0x%llx\n", __FILE__, __LINE__, #actual,         \
                   check_actual, check_expected);                                                  \
        }                                                                                          \
    } while (0)

/* ---------------------------------------------------------------- the bus, and the order it saw */

enum { WindowGcc = 0, WindowDispcc, WindowPhy, WindowDsi, WindowPanel, WindowCount };

typedef struct {
    unsigned order[WindowCount]; /* first-touch sequence number per window, 0 = never touched */
    unsigned step;
    unsigned touches[WindowCount];
} Bus;

static Bus g_bus;
/* The order stamp of the corner vote's first TCS write, compared against the clock window's. */
static unsigned g_vote_order;

static void touch(unsigned window)
{
    if (g_bus.order[window] == 0u) {
        g_bus.order[window] = ++g_bus.step;
    }
    ++g_bus.touches[window];
}

/* The GCC and DISPCC windows: one flat array each and the branch model from test_sdm845dispcc.c. */
enum { GccWords = 0x52008 / 4, DispccWords = 0x500c / 4 };

typedef struct {
    uint32_t gcc[GccWords];
    uint32_t dispcc[DispccWords];
    unsigned writes;
    unsigned waits;
    size_t stuck; /* an offset in the GCC window whose halt never clears; 0 = none */
} ClockFake;

typedef struct {
    ClockFake *fake;
    unsigned window; /* WindowGcc or WindowDispcc */
} ClockCookie;

static uint32_t *clock_cell(ClockCookie *cookie, size_t offset)
{
    if (cookie->window == WindowGcc) {
        if (offset >= GccWords * 4u) return NULL;
        return &cookie->fake->gcc[offset / 4u];
    }
    if (offset >= DispccWords * 4u) return NULL;
    return &cookie->fake->dispcc[offset / 4u];
}

static int clock_read(void *cookie, size_t offset, uint32_t *value)
{
    ClockCookie *block = cookie;
    uint32_t *cell = clock_cell(block, offset);
    if (!cell) return 1;
    touch(block->window);
    *value = *cell;
    return 0;
}

static int clock_write(void *cookie, size_t offset, uint32_t value)
{
    ClockCookie *block = cookie;
    uint32_t *cell = clock_cell(block, offset);
    if (!cell) return 1;
    touch(block->window);
    ++block->fake->writes;
    *cell = value;
    /*
     * A branch register in this fake behaves like the hardware: the halt bit stays whatever the
     * write left it at, and a vote only takes effect when the enable bit is written.  The one
     * exception is the gate the failure scenario sticks (GCC's GPLL0 branch, which DISPCC votes
     * first), which is how the clock stage is made to time out without inventing a fault-injection
     * hook the module does not have.
     */
    if ((value & 1u) && !(block->window == WindowGcc && offset == block->fake->stuck)) {
        *cell &= ~0x80000000u;
    }
    if (offset == 0x2088u) {
        *cell &= ~1u; /* CMD_UPDATE self-clears once the RCG latches the new CFG */
    }
    return 0;
}

static int clock_barrier(void *cookie)
{
    (void)cookie;
    return 0;
}

static int clock_wait(void *cookie, unsigned microseconds)
{
    ClockCookie *block = cookie;
    ++block->fake->waits;
    (void)microseconds;
    return 0;
}

/* The DSI PHY window: the status registers are hardware-owned, everything else keeps what it got. */
enum { PhyWords = 0x7c0 / 4 };

typedef struct {
    uint32_t regs[PhyWords];
    unsigned writes;
    unsigned waits;
    unsigned refgen_stuck; /* the PHY never reports its reference generator ready */
} PhyFake;

static int phy_read(void *cookie, size_t offset, uint32_t *value)
{
    PhyFake *fake = cookie;
    if (offset >= sizeof(fake->regs)) return 1;
    touch(WindowPhy);
    if (offset == 0xecu) { /* CMN_PHY_STATUS: REFGEN is up */
        *value = fake->refgen_stuck ? 0x0u : 0x1u;
        return 0;
    }
    if (offset == 0x7a0u) { /* the PLL's COMMON_STATUS_ONE: locked */
        *value = 0x1u;
        return 0;
    }
    *value = fake->regs[offset / 4u];
    return 0;
}

static int phy_write(void *cookie, size_t offset, uint32_t value)
{
    PhyFake *fake = cookie;
    if (offset >= sizeof(fake->regs)) return 1;
    touch(WindowPhy);
    ++fake->writes;
    fake->regs[offset / 4u] = value;
    return 0;
}

static int phy_barrier(void *cookie)
{
    (void)cookie;
    return 0;
}

static int phy_wait(void *cookie, unsigned microseconds)
{
    PhyFake *fake = cookie;
    ++fake->waits;
    (void)microseconds;
    return 0;
}

/* The controller window: a command DMA that is never busy, with the registers that matter kept. */
enum { DsiWords = 0x400 / 4 };

typedef struct {
    uint32_t regs[DsiWords];
    unsigned writes;
    unsigned triggers;
    unsigned polls;
} DsiFake;

static int dsi_read(void *cookie, size_t offset, uint32_t *value)
{
    DsiFake *fake = cookie;
    if (offset >= sizeof(fake->regs)) return 1;
    touch(WindowDsi);
    if (offset == 0x4u) { /* STATUS0: the DMA finished */
        ++fake->polls;
        *value = 0u;
        return 0;
    }
    *value = fake->regs[offset / 4u];
    return 0;
}

static int dsi_write(void *cookie, size_t offset, uint32_t value)
{
    DsiFake *fake = cookie;
    if (offset >= sizeof(fake->regs)) return 1;
    touch(WindowDsi);
    ++fake->writes;
    if (offset == 0x8cu && value == 1u) ++fake->triggers;
    fake->regs[offset / 4u] = value;
    return 0;
}

static int dsi_barrier(void *cookie)
{
    (void)cookie;
    return 0;
}

static int dsi_wait(void *cookie, unsigned microseconds)
{
    (void)cookie;
    (void)microseconds;
    return 0;
}

/* The panel pins and the rail. */
typedef struct {
    unsigned level[32];
    unsigned rail_on;
    unsigned rail_uv;
    unsigned writes;
    unsigned reads;
    unsigned delays;
    unsigned elapsed_ms;
    int fail_rail;
} PanelFake;

static int panel_gpio_write(void *cookie, unsigned gpio, unsigned level)
{
    PanelFake *fake = cookie;
    if (gpio >= 32u) return 1;
    touch(WindowPanel);
    ++fake->writes;
    fake->level[gpio] = level;
    return 0;
}

static int panel_gpio_read(void *cookie, unsigned gpio, unsigned *level)
{
    PanelFake *fake = cookie;
    if (gpio >= 32u) return 1;
    touch(WindowPanel);
    ++fake->reads;
    *level = fake->level[gpio];
    return 0;
}

static int panel_delay(void *cookie, unsigned milliseconds)
{
    PanelFake *fake = cookie;
    touch(WindowPanel);
    ++fake->delays;
    fake->elapsed_ms += milliseconds;
    return 0;
}

static int panel_rail(void *cookie, unsigned microvolts, int on)
{
    PanelFake *fake = cookie;
    touch(WindowPanel);
    if (fake->fail_rail) return 1;
    fake->rail_on = on ? 1u : 0u;
    fake->rail_uv = microvolts;
    return 0;
}

/* ---------------------------------------------------------------- the blob the plan carries */

/* Two short writes, the first with a 10 ms settle: dtype, last, vc, ack, wait, len_hi, len_lo. */
static const uint8_t kOn[] = {
    0x05, 0x01, 0x00, 0x00, 10, 0x00, 0x02, 0x29, 0x00,
    0x15, 0x01, 0x00, 0x00, 0x00, 0x00, 0x02, 0x35, 0x00,
};
static const uint8_t kOff[] = {
    0x05, 0x01, 0x00, 0x00, 40, 0x00, 0x02, 0x28, 0x00,
    0x05, 0x01, 0x00, 0x00, 160, 0x00, 0x02, 0x10, 0x00,
};
/* A 0x39 long write whose header promises five bytes but only two follow. */
static const uint8_t kTruncated[] = {0x39, 0x01, 0x00, 0x00, 0x00, 0x00, 0x05, 0xf0, 0x5a};

static const Sdm845PanelPowerStep kReset[] = {{1, 5}, {0, 2}, {1, 12}};

/* ---------------------------------------------------------------- the board */

static ClockFake g_clock;
static PhyFake g_phy;
static DsiFake g_dsi;
static PanelFake g_panel;
static ClockCookie g_gcc_cookie;
static ClockCookie g_dispcc_cookie;
static Sdm845GccIo g_gcc_io;
static Sdm845GccIo g_dispcc_io;
static Sdm845GccIo g_phy_io;
static Sdm845GccIo g_dsi_io;
static Sdm845DispccIo g_dispcc_pair;
static Sdm845DsiLinkIo g_link;
static Sdm845PanelPowerIo g_panel_io;
static Sdm845PanelPowerConfig g_panel_config;
static Sdm845DsiLinkMode g_mode;
static Sdm845DsiPanelCommand g_commands[12];
static uint8_t g_dma_buffer[32];
static Sdm845DisplayPlan g_plan;

enum { DmaCapacity = 32u };

static void bind_io(Sdm845GccIo *io, void *cookie, int (*read32)(void *, size_t, uint32_t *),
                    int (*write32)(void *, size_t, uint32_t), int (*barrier)(void *),
                    int (*wait_us)(void *, unsigned))
{
    io->cookie = cookie;
    io->read32 = read32;
    io->write32 = write32;
    io->barrier = barrier;
    io->wait_us = wait_us;
}

static void reset_board(void)
{
    memset(&g_clock, 0, sizeof(g_clock));
    memset(&g_phy, 0, sizeof(g_phy));
    memset(&g_dsi, 0, sizeof(g_dsi));
    memset(&g_panel, 0, sizeof(g_panel));
    memset(&g_bus, 0, sizeof(g_bus));
    memset(&g_commands, 0, sizeof(g_commands));

    /* A cold board: every branch is halted. */
    g_clock.gcc[0xb00c / 4] = 0x80000000u;
    g_clock.gcc[0xb024 / 4] = 0x80000000u;
    g_clock.dispcc[0x4004 / 4] = 0x80000000u;
    g_clock.dispcc[0x4008 / 4] = 0x80000000u;
    g_clock.dispcc[0x200c / 4] = 0x80000000u;
    g_clock.dispcc[0x201c / 4] = 0x80000000u;
    g_clock.dispcc[0x2014 / 4] = 0x80000000u;
    g_clock.dispcc[0x2024 / 4] = 0x80000000u;

    g_gcc_cookie.fake = &g_clock;
    g_gcc_cookie.window = WindowGcc;
    g_dispcc_cookie.fake = &g_clock;
    g_dispcc_cookie.window = WindowDispcc;
    bind_io(&g_gcc_io, &g_gcc_cookie, clock_read, clock_write, clock_barrier, clock_wait);
    bind_io(&g_dispcc_io, &g_dispcc_cookie, clock_read, clock_write, clock_barrier, clock_wait);
    bind_io(&g_phy_io, &g_phy, phy_read, phy_write, phy_barrier, phy_wait);
    bind_io(&g_dsi_io, &g_dsi, dsi_read, dsi_write, dsi_barrier, dsi_wait);

    g_dispcc_pair.gcc = &g_gcc_io;
    g_dispcc_pair.dispcc = &g_dispcc_io;
    g_link.phy = &g_phy_io;

    g_panel_io.cookie = &g_panel;
    g_panel_io.gpio_write = panel_gpio_write;
    g_panel_io.gpio_read = panel_gpio_read;
    g_panel_io.delay_ms = panel_delay;
    g_panel_io.rail = panel_rail;

    g_panel_config.reset_sequence = kReset;
    g_panel_config.reset_steps = sizeof(kReset) / sizeof(kReset[0]);
    g_panel_config.vddio_uv = 1850000u;
    g_panel_config.reset_gpio = 6u;
    g_panel_config.poc_gpio = 25u;
    g_panel_config.vci_gpio = 26u;

    /* The measured panel timing: 1080x2280 at 60 Hz, 24 bpp, four lanes. */
    memset(&g_mode, 0, sizeof(g_mode));
    g_mode.width = 1080u;
    g_mode.height = 2280u;
    g_mode.hfp = 112u;
    g_mode.hbp = 36u;
    g_mode.hpw = 16u;
    g_mode.vfp = 36u;
    g_mode.vbp = 12u;
    g_mode.vpw = 8u;
    g_mode.fps = 60u;
    g_mode.bpp = 24u;
    g_mode.lanes = 4u;

    memset(&g_plan, 0, sizeof(g_plan));
    g_plan.dispcc = &g_dispcc_pair;
    g_plan.link = &g_link;
    g_plan.mode = &g_mode;
    g_plan.panel = &g_panel_io;
    g_plan.panel_config = &g_panel_config;
    g_plan.dsi = &g_dsi_io;
    g_plan.dma_buffer = g_dma_buffer;
    g_plan.dma_capacity = DmaCapacity;
    g_plan.dma_address = 0x8c000000u;
    g_plan.on_commands = kOn;
    g_plan.on_bytes = sizeof(kOn);
    g_plan.off_commands = kOff;
    g_plan.off_bytes = sizeof(kOff);
    g_plan.command_buffer = g_commands;
    g_plan.command_capacity = sizeof(g_commands) / sizeof(g_commands[0]);
    g_plan.corner = NULL;
    g_plan.mdp_rate_hz = 0u;
    g_vote_order = 0u;
}

static unsigned total_writes(void)
{
    return g_clock.writes + g_phy.writes + g_dsi.writes + g_panel.writes;
}

/* ------------------------------------------------ the corner vote: a fabricated table and one TCS */

#define VoteDbBytes 512u
#define VoteRail 0x00012C00u
#define VoteTcsBytes (SDM845_RSC_TCS_WINDOW / 4u)

typedef struct {
    uint8_t bytes[VoteDbBytes];
} VoteDb;

typedef struct {
    uint32_t words[VoteTcsBytes];
    uint32_t control;
    uint32_t enable;
    uint32_t pending;
    uint32_t never_complete;
    uint32_t writes;
    uint32_t reads;
    uint32_t delays;
} VoteTcs;

static VoteDb g_votedb;
static VoteTcs g_votetcs;
static Sdm845CmdDbIo g_votedb_io;
static Sdm845RscIo g_votetcs_io;
static Sdm845CornerVote g_vote;

static void put16_at(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)(value & 0xFFu);
    at[1] = (uint8_t)((value >> 8) & 0xFFu);
}

static void put32_at(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)(value & 0xFFu);
    at[1] = (uint8_t)((value >> 8) & 0xFFu);
    at[2] = (uint8_t)((value >> 16) & 0xFFu);
    at[3] = (uint8_t)((value >> 24) & 0xFFu);
}

/* The table a bootloader would hand over: one BCM slave whose first entry is the CX rail.  This is
 * the same byte layout test_sdm845cornervote.c builds; it is repeated here rather than shared so the
 * two tests keep failing independently. */
static void vote_table_build(void)
{
    uint8_t *entry;

    (void)memset(&g_votedb, 0, sizeof(g_votedb));
    put32_at(g_votedb.bytes + 0u, 0x00040013u);
    g_votedb.bytes[4] = SDM845_CMD_DB_MAGIC_0;
    g_votedb.bytes[5] = SDM845_CMD_DB_MAGIC_1;
    g_votedb.bytes[6] = SDM845_CMD_DB_MAGIC_2;
    g_votedb.bytes[7] = SDM845_CMD_DB_MAGIC_3;
    /* The slave header: BCM (5), entries at header size, aux data a page in, one entry. */
    put16_at(g_votedb.bytes + 8u + 0u, 5u);
    put16_at(g_votedb.bytes + 8u + 2u, 0u);
    put16_at(g_votedb.bytes + 8u + 4u, 0x0100u);
    put16_at(g_votedb.bytes + 8u + 6u, 1u);
    put16_at(g_votedb.bytes + 8u + 8u, 0x0102u);
    /* Entry 0: id[8] "cx.lvl", two priority words, address, length, aux offset. */
    entry = g_votedb.bytes + SDM845_CMD_DB_HEADER_SIZE;
    (void)memcpy(entry, "cx.lvl", 6u);
    put32_at(entry + 16u, VoteRail);
    put16_at(entry + 20u, 0u);
    put16_at(entry + 22u, 0u);
}

static int votedb_read(const void *cookie, uint32_t offset, void *dst, uint32_t len)
{
    const VoteDb *db = cookie;

    if (offset > VoteDbBytes || len > VoteDbBytes - offset) {
        return 1;
    }
    (void)memcpy(dst, db->bytes + offset, len);
    return 0;
}

static uint32_t *tcs_word(uint32_t offset)
{
    return &g_votetcs.words[offset / 4u];
}

static int tcs_read(void *cookie, uint32_t address, uint32_t *value)
{
    uint32_t offset = address - SDM845_RSC_TCS_BASE;

    (void)cookie;
    if (address < SDM845_RSC_TCS_BASE || offset >= SDM845_RSC_TCS_WINDOW) {
        return 1;
    }
    ++g_votetcs.reads;
    if (offset == SDM845_RSC_REG_IRQ_STATUS) {
        /* One-shot, as the real block is: the completion bit clears when it is written back. */
        *value = g_votetcs.pending;
        g_votetcs.pending = 0u;
        return 0;
    }
    *value = *tcs_word(offset);
    return 0;
}

static int tcs_write(void *cookie, uint32_t address, uint32_t value)
{
    uint32_t offset = address - SDM845_RSC_TCS_BASE;

    (void)cookie;
    if (address < SDM845_RSC_TCS_BASE || offset >= SDM845_RSC_TCS_WINDOW) {
        return 1;
    }
    ++g_votetcs.writes;
    if (g_votetcs.writes == 1u) {
        /* The first TCS touch is what the order assertion compares against the GCC window. */
        g_vote_order = ++g_bus.step;
    }
    if (offset == SDM845_RSC_REG_IRQ_CLEAR) {
        g_votetcs.pending = 0u;
        return 0;
    }
    *tcs_word(offset) = value;
    if (offset == SDM845_RSC_REG_CONTROL && (value & SDM845_RSC_CONTROL_AMC_TRIGGER) != 0u &&
        g_votetcs.never_complete == 0u) {
        g_votetcs.pending = 1u;
    }
    return 0;
}

static int tcs_delay(void *cookie, uint32_t microseconds)
{
    (void)cookie;
    (void)microseconds;
    ++g_votetcs.delays;
    return 0;
}

static void vote_attach(void)
{
    Sdm845RscConfig rsc;

    (void)memset(&g_votetcs, 0, sizeof(g_votetcs));
    vote_table_build();
    g_votedb_io.cookie = &g_votedb;
    g_votedb_io.read = votedb_read;
    g_votetcs_io.cookie = &g_votetcs;
    g_votetcs_io.write32 = tcs_write;
    g_votetcs_io.read32 = tcs_read;
    g_votetcs_io.delay_us = tcs_delay;
    Sdm845RscDefaultConfig(&rsc, g_votetcs_io);
    (void)memset(&g_vote, 0, sizeof(g_vote));
    CHECK_EQ(Sdm845CornerVoteAttach(&g_vote, g_votedb_io, 0x861E0000u, VoteDbBytes, &rsc),
             Sdm845CornerVoteSuccess);
    CHECK_EQ(g_vote.rail_address, VoteRail);
}

/* ---------------------------------------------------------------- the scenarios */

static void expect_bringup(void)
{
    Sdm845DisplayResult result;

    reset_board();
    CHECK_EQ(Sdm845DisplayBringUp(&g_plan, &result), Sdm845DisplaySuccess);
    CHECK_EQ(result.stage, Sdm845DisplayStageCount);
    CHECK_EQ(result.completed, 0xfu);

    /* The clocks: six DISPCC branches and the four GCC ones the module votes. */
    CHECK_EQ(result.dispcc_status, Sdm845DispccSuccess);
    CHECK_EQ(result.dispcc.all_on, 1u);
    CHECK_EQ(result.dispcc.rcg_programmed, 1u);
    CHECK_EQ(g_clock.dispcc[0x208c / 4] & 0x0010371fu, 0x00000405u);

    /* The link: the measured pixel clock and the divider pair, then the PLL is locked. */
    CHECK_EQ(result.link_status, Sdm845DsiLinkSuccess);
    CHECK_EQ(result.link.plan.pclk_hz, 174359040u);
    CHECK_EQ(result.link.plan.cmn_clk_cfg0, 0x0061u);
    CHECK_EQ(result.link.pll_locked, 1u);
    CHECK_EQ(result.link.global_clk_on, 1u);

    /* The panel: the rail at 1.85 V, both enable pins high, the 19 ms reset sequence. */
    CHECK_EQ(result.panel_status, Sdm845PanelPowerSuccess);
    CHECK_EQ(result.panel.on, 1u);
    CHECK_EQ(result.panel.elapsed_ms, 19u);
    CHECK_EQ(g_panel.rail_on, 1u);
    CHECK_EQ(g_panel.rail_uv, 1850000u);
    CHECK_EQ(g_panel.level[6], 1u);
    CHECK_EQ(g_panel.level[25], 1u);
    CHECK_EQ(g_panel.level[26], 1u);

    /* The commands: two entries, the first with its 10 ms settle. */
    CHECK_EQ(result.command_status, Sdm845DsiPanelSuccess);
    CHECK_EQ(result.on_parse.commands, 2u);
    CHECK_EQ(result.commands.commands_sent, 2u);
    CHECK_EQ(result.commands.waited_ms, 10u);
    CHECK_EQ(g_dsi.triggers, 2u);

    /* The order: clocks, then the PHY, then the pins, then the controller. */
    CHECK(g_bus.order[WindowGcc] && g_bus.order[WindowDispcc] && g_bus.order[WindowPhy] &&
          g_bus.order[WindowPanel] && g_bus.order[WindowDsi]);
    CHECK(g_bus.order[WindowGcc] < g_bus.order[WindowPhy]);
    CHECK(g_bus.order[WindowDispcc] < g_bus.order[WindowPhy]);
    CHECK(g_bus.order[WindowPhy] < g_bus.order[WindowPanel]);
    CHECK(g_bus.order[WindowPanel] < g_bus.order[WindowDsi]);
}

static void expect_shutdown(void)
{
    Sdm845DisplayResult result;

    reset_board();
    CHECK_EQ(Sdm845DisplayShutDown(&g_plan, &result), Sdm845DisplaySuccess);
    CHECK_EQ(result.completed, (1u << Sdm845DisplayStageCommands) | (1u << Sdm845DisplayStagePanel) |
                                   (1u << Sdm845DisplayStageLink));
    CHECK_EQ(result.off_parse.commands, 2u);
    CHECK_EQ(result.commands.waited_ms, 200u);
    CHECK_EQ(result.panel_status, Sdm845PanelPowerSuccess);
    CHECK_EQ(result.panel.on, 0u);
    CHECK_EQ(result.panel.rail_on, 0u);
    CHECK_EQ(result.link_status, Sdm845DsiLinkSuccess);
    CHECK_EQ(result.link.global_clk_on, 0u);

    /* The reverse order: the off list first, then the pins, then the link. */
    CHECK(g_bus.order[WindowDsi] < g_bus.order[WindowPanel]);
    CHECK(g_bus.order[WindowPanel] < g_bus.order[WindowPhy]);
}

static void expect_refusals(void)
{
    Sdm845DisplayResult result;
    unsigned before;

    reset_board();
    CHECK_EQ(Sdm845DisplayBringUp(NULL, &result), Sdm845DisplayArgument);
    CHECK_EQ(result.completed, 0u);

    before = total_writes();
    g_plan.panel_config = NULL;
    CHECK_EQ(Sdm845DisplayBringUp(&g_plan, &result), Sdm845DisplayArgument);
    g_plan.panel_config = &g_panel_config;
    g_plan.dma_capacity = SDM845_DSI_PANEL_DMA_MAX - 1u;
    CHECK_EQ(Sdm845DisplayBringUp(&g_plan, &result), Sdm845DisplayArgument);
    g_plan.dma_capacity = DmaCapacity;
    g_plan.command_buffer = NULL;
    CHECK_EQ(Sdm845DisplayBringUp(&g_plan, &result), Sdm845DisplayArgument);
    g_plan.command_buffer = g_commands;
    g_plan.on_commands = NULL;
    CHECK_EQ(Sdm845DisplayBringUp(&g_plan, &result), Sdm845DisplayArgument);
    g_plan.on_commands = kOn;
    g_plan.on_bytes = 0u;
    CHECK_EQ(Sdm845DisplayBringUp(&g_plan, &result), Sdm845DisplayArgument);
    g_plan.on_bytes = sizeof(kOn);
    CHECK_EQ(total_writes(), before); /* a refused plan touches nothing */

    CHECK_EQ(Sdm845DisplayShutDown(&g_plan, &result), Sdm845DisplaySuccess);
    g_plan.off_commands = NULL;
    CHECK_EQ(Sdm845DisplayShutDown(&g_plan, &result), Sdm845DisplayArgument);
    g_plan.off_commands = kOff;
    CHECK_EQ(Sdm845DisplayBringUp(&g_plan, NULL), Sdm845DisplayArgument);
}

static void expect_clock_failure(void)
{
    Sdm845DisplayResult result;

    reset_board();
    /* The shared GPLL0 gate is stuck: the first DISPCC branch never reports halt-clear, so the
       display stops there and the link, the pins and the controller stay untouched. */
    g_clock.stuck = 0xb00cu;
    CHECK_EQ(Sdm845DisplayBringUp(&g_plan, &result), Sdm845DisplayDispccError);
    CHECK_EQ(result.stage, Sdm845DisplayStageDispcc);
    CHECK_EQ(result.completed, 0u);
    CHECK_EQ(g_bus.touches[WindowPhy], 0u);
    CHECK_EQ(g_bus.touches[WindowPanel], 0u);
    CHECK_EQ(g_bus.touches[WindowDsi], 0u);
    (void)result;
}

static void expect_link_failure(void)
{
    Sdm845DisplayResult result;

    reset_board();
    /* The PHY never reports its reference generator ready, so the link stops inside EnablePhy. */
    g_phy.refgen_stuck = 1;
    CHECK_EQ(Sdm845DisplayBringUp(&g_plan, &result), Sdm845DisplayLinkError);
    CHECK_EQ(result.stage, Sdm845DisplayStageLink);
    CHECK_EQ(result.completed, 0x1u);
    CHECK_EQ(result.link_status, Sdm845DsiLinkTimeout);
    CHECK_EQ(g_bus.touches[WindowPanel], 0u);
    CHECK_EQ(g_bus.touches[WindowDsi], 0u);
}

static void expect_panel_failure(void)
{
    Sdm845DisplayResult result;

    reset_board();
    g_panel.fail_rail = 1;
    CHECK_EQ(Sdm845DisplayBringUp(&g_plan, &result), Sdm845DisplayPanelError);
    CHECK_EQ(result.stage, Sdm845DisplayStagePanel);
    CHECK_EQ(result.completed, 0x3u); /* clocks and link ran */
    CHECK_EQ(result.panel_status, Sdm845PanelPowerIoError);
    CHECK_EQ(g_bus.touches[WindowDsi], 0u);
}

static void expect_command_failure(void)
{
    Sdm845DisplayResult result;

    reset_board();
    g_plan.on_commands = kTruncated;
    g_plan.on_bytes = sizeof(kTruncated);
    CHECK_EQ(Sdm845DisplayBringUp(&g_plan, &result), Sdm845DisplayCommandError);
    CHECK_EQ(result.stage, Sdm845DisplayStageCommands);
    CHECK_EQ(result.completed, 0x7u);
    CHECK_EQ(result.command_status, Sdm845DsiPanelMalformed);
    CHECK_EQ(g_dsi.triggers, 0u);
    CHECK_EQ(g_bus.touches[WindowDsi], 0u);
}

static void expect_corner_vote(void)
{
    Sdm845DisplayResult result;

    reset_board();
    vote_attach();
    g_plan.corner = &g_vote;
    g_plan.mdp_rate_hz = 200000000u;

    CHECK_EQ(Sdm845DisplayBringUp(&g_plan, &result), Sdm845DisplaySuccess);
    CHECK_EQ(result.corner_status, Sdm845CornerVoteSuccess);
    CHECK_EQ(result.corner_voted, 1u);
    CHECK_EQ(result.completed, 0x1fu);

    /* 200 MHz is not one of the tree's four MDP rates: a rate rounds up to the next row, and the
     * 344 MHz row's corner is SVS_L1.  The command word the transport left behind is the proof. */
    CHECK_EQ(result.corner_vote.corner, SDM845_RPMHPD_CORNER_SVS_L1);
    CHECK_EQ(result.corner_vote.increased, 1u);
    CHECK_EQ(result.corner_vote.rsc.msgid, 0x00010108u);
    CHECK_EQ(result.corner_vote.rsc.completed, 1u);
    CHECK_EQ(*tcs_word(SDM845_RSC_REG_CMD_ADDR), VoteRail);
    CHECK_EQ(*tcs_word(SDM845_RSC_REG_CMD_DATA), SDM845_RPMHPD_CORNER_SVS_L1);
    CHECK_EQ(*tcs_word(SDM845_RSC_REG_CMD_ENABLE), 0u);

    /* CX was voted before the first display clock gate, not after it. */
    CHECK(g_vote_order != 0u);
    CHECK(g_vote_order < g_bus.order[WindowGcc]);
    CHECK(g_vote_order < g_bus.order[WindowDispcc]);

    /* And the four stages still ran: the vote is an addition, not a replacement. */
    CHECK_EQ(result.dispcc.all_on, 1u);
    CHECK_EQ(g_panel.rail_uv, 1850000u);
    CHECK_EQ(g_dsi.triggers, 2u);
}

static void expect_corner_refusals(void)
{
    Sdm845DisplayResult result;
    unsigned before;

    reset_board();
    vote_attach();
    before = g_votetcs.writes;
    g_plan.corner = &g_vote;
    g_plan.mdp_rate_hz = 0u;
    CHECK_EQ(Sdm845DisplayBringUp(&g_plan, &result), Sdm845DisplayArgument);
    CHECK_EQ(result.completed, 0u);
    CHECK_EQ(g_votetcs.writes, before); /* a vote with no rate is a plan error and writes nothing */

    /* A transport that never completes cannot vote: the stage that would have run is named, and the
     * clock tree is not touched. */
    reset_board();
    vote_attach();
    g_votetcs.never_complete = 1u;
    g_plan.corner = &g_vote;
    g_plan.mdp_rate_hz = 200000000u;
    CHECK_EQ(Sdm845DisplayBringUp(&g_plan, &result), Sdm845DisplayCornerError);
    CHECK_EQ(result.stage, Sdm845DisplayStageCorner);
    CHECK_EQ(result.corner_status, Sdm845CornerVoteTransport);
    CHECK_EQ(result.corner_voted, 0u);
    CHECK_EQ(result.completed, 0u);
    CHECK(g_votetcs.writes != 0u); /* the TCS was written, then the fence never came */
    CHECK_EQ(g_votetcs.pending, 0u);
    CHECK_EQ(total_writes(), 0u);
}

static void expect_stage_names(void)
{
    CHECK(strcmp(Sdm845DisplayStageName(Sdm845DisplayStageDispcc), "dispcc") == 0);
    CHECK(strcmp(Sdm845DisplayStageName(Sdm845DisplayStageLink), "link") == 0);
    CHECK(strcmp(Sdm845DisplayStageName(Sdm845DisplayStagePanel), "panel") == 0);
    CHECK(strcmp(Sdm845DisplayStageName(Sdm845DisplayStageCommands), "commands") == 0);
    CHECK(strcmp(Sdm845DisplayStageName(Sdm845DisplayStageCorner), "corner") == 0);
    CHECK(strcmp(Sdm845DisplayStageName(Sdm845DisplayStageCount), "complete") == 0);
}

int main(void)
{
    expect_bringup();
    expect_shutdown();
    expect_refusals();
    expect_clock_failure();
    expect_link_failure();
    expect_panel_failure();
    expect_command_failure();
    expect_corner_vote();
    expect_corner_refusals();
    expect_stage_names();

    printf("sdm845-display: %u checks, %u failures\n", g_checks, g_failures);
    if (g_failures != 0u) {
        return 1;
    }
    printf("sdm845-display: the corner vote, the clock tree, the link, the panel and the command list "
           "ran in one call, the shutdown walked back out and every refusal touched nothing\n");
    return 0;
}