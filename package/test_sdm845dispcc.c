/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the SDM845 display clock module.
 *
 * The register map is restated here on purpose: if Sdm845Dispcc.c renumbers a constant, this test has
 * to fail rather than follow it.
 *
 * The fake tells the two blocks apart by cookie, not by offset: every offset in the module is relative
 * to its own window, so 0x208c means "DISPCC MDP RCG CFG" while 0xb00c means "GCC disp ahb CBCR". An
 * offset-only fake silently routes one into the other, which is the bug this test caught while it was
 * being written.
 *
 * What is pinned:
 *   - the MDP source rows: 200 MHz is CFG 0x00000405 and 300 MHz is 0x00000403, both through the
 *     shared-RCG sequence (force the root on, write CFG, pulse UPDATE, release, read back)
 *   - idempotence: a CFG that already matches causes no write at all
 *   - a swallowed CFG write is a StateMismatch, not a success
 *   - halt semantics: BRANCH_HALT polls, BRANCH_HALT_DELAY only waits, hwcg skips the poll, and a NOC
 *     FSM status of FSM_STATUS_ON counts as on
 *   - 0x52004 is one register with two display bits next to the two GPU bits, so a display vote must
 *     not clear its neighbour or the GPU's
 *   - refusals: an unsupported hz, a missing callback, a missing block, an I/O error
 *
 * What is out of scope: the DSI link clocks (pclk0/byte0/esc0) and disp_cc_pll0. Their parents are the
 * DSI PHY PLLs, which this board code does not program.
 */
#include <stdio.h>
#include <string.h>

#include "Sdm845Dispcc.h"

static unsigned g_failures;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                 \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

#define CHECK_EQ(a, b)                                                                             \
    do {                                                                                           \
        unsigned long long lhs = (unsigned long long)(a), rhs = (unsigned long long)(b);            \
        if (lhs != rhs) {                                                                          \
            printf("FAIL %s:%d: %s == %s (0x%llx vs 0x%llx)\n", __FILE__, __LINE__, #a, #b, lhs,    \
                   rhs);                                                                           \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

/* The GCC window has to reach 0x52004 (the shared GPLL0 gate register); the DISPCC window 0x5008. */
enum { GccWords = 0x52008 / 4, DispccWords = 0x500c / 4, BlockCount = 2 };

typedef struct {
    uint32_t gcc[GccWords];
    uint32_t dispcc[DispccWords];
    unsigned reads;
    unsigned writes;
    unsigned waits;
    uint64_t now_us;
    size_t stuck_at;    /* absolute offset whose CLK_OFF never clears */
    size_t drop_cfg_at; /* absolute offset whose CFG write is swallowed */
    int fail_read_at;   /* absolute offset, or -1 */
    int fail_write_at;  /* absolute offset, or -1 */
} Fake;

typedef struct {
    Fake *fake;
    unsigned window; /* 0 = GCC, 1 = DISPCC */
} Block;

static size_t absolute(const Block *block, size_t offset)
{
    return block->window == 0 ? offset : 0x0af00000u + offset;
}

static uint32_t *cell(const Block *block, size_t offset)
{
    Fake *fake = block->fake;
    if (block->window == 0) {
        if (offset >= GccWords * 4u) return 0;
        return &fake->gcc[offset / 4u];
    }
    if (offset >= DispccWords * 4u) return 0;
    return &fake->dispcc[offset / 4u];
}

static int fake_read(void *cookie, size_t offset, uint32_t *value)
{
    Block *block = cookie;
    Fake *fake = block->fake;
    uint32_t *target = cell(block, offset);
    if (!target || (int)absolute(block, offset) == fake->fail_read_at) return 1;
    ++fake->reads;
    *value = *target;
    return 0;
}

static int fake_write(void *cookie, size_t offset, uint32_t value)
{
    Block *block = cookie;
    Fake *fake = block->fake;
    uint32_t *target = cell(block, offset);
    size_t at = absolute(block, offset);
    if (!target || (int)at == fake->fail_write_at) return 1;
    ++fake->writes;
    if (at == fake->drop_cfg_at) return 0; /* the register silently keeps its old value */
    *target = value;
    /* Model the hardware: writing the enable bit takes the branch out of halt, unless it is stuck. */
    if ((value & 1u) && at != fake->stuck_at) *target &= ~0x80000000u;
    /* Model the hardware: CMD_UPDATE self-clears once the RCG has latched the new CFG. */
    if (offset == 0x2088u || offset == 0x1120u) *target &= ~1u;
    return 0;
}

static int fake_barrier(void *cookie)
{
    (void)cookie;
    return 0;
}

static int fake_wait(void *cookie, unsigned microseconds)
{
    Block *block = cookie;
    ++block->fake->waits;
    block->fake->now_us += microseconds;
    return 0;
}

static Fake g_fake;
static Block g_blocks[BlockCount];
static Sdm845GccIo g_gcc_io;
static Sdm845GccIo g_dispcc_io;
static Sdm845DispccIo g_io;

static void bind_block(Sdm845GccIo *io, unsigned window)
{
    g_blocks[window].fake = &g_fake;
    g_blocks[window].window = window;
    memset(io, 0, sizeof(*io));
    io->cookie = &g_blocks[window];
    io->read32 = fake_read;
    io->write32 = fake_write;
    io->barrier = fake_barrier;
    io->wait_us = fake_wait;
}

static void reset_fake(void)
{
    memset(&g_fake, 0, sizeof(g_fake));
    g_fake.fail_read_at = -1;
    g_fake.fail_write_at = -1;
    g_fake.stuck_at = (size_t)-1;
    g_fake.drop_cfg_at = (size_t)-1;
    /* A cold board: every branch halted, the RCG registers at their reset value. */
    g_fake.gcc[0xb00c / 4] = 0x80000000u;
    g_fake.gcc[0xb024 / 4] = 0x80000000u;
    g_fake.dispcc[0x4004 / 4] = 0x80000000u;
    g_fake.dispcc[0x4008 / 4] = 0x80000000u;
    g_fake.dispcc[0x200c / 4] = 0x80000000u;
    g_fake.dispcc[0x201c / 4] = 0x80000000u;
    g_fake.dispcc[0x2014 / 4] = 0x80000000u;
    g_fake.dispcc[0x2024 / 4] = 0x80000000u;

    bind_block(&g_gcc_io, 0);
    bind_block(&g_dispcc_io, 1);
    g_io.gcc = &g_gcc_io;
    g_io.dispcc = &g_dispcc_io;
}

int main(void)
{
    Sdm845DispccResult result;

    /* ---- 1. the 200 MHz row goes through the shared-RCG sequence ---- */
    reset_fake();
    memset(&result, 0, sizeof(result));
    CHECK_EQ(Sdm845DispccProgramMdpClock(&g_io, &result, 200000000u), Sdm845DispccSuccess);
    CHECK_EQ(result.rcg_programmed, 1u);
    CHECK_EQ(g_fake.dispcc[0x208c / 4] & 0x0010371fu, 0x00000405u);
    CHECK_EQ(g_fake.dispcc[0x2088 / 4] & 0x3u, 0u); /* UPDATE and ROOT_EN released */
    CHECK_EQ(result.rcg_cmd, 0u);                  /* the CMD register is back to idle */

    /* ---- 2. the 300 MHz row, and a refusal for every other row ---- */
    reset_fake();
    memset(&result, 0, sizeof(result));
    CHECK_EQ(Sdm845DispccProgramMdpClock(&g_io, &result, 300000000u), Sdm845DispccSuccess);
    CHECK_EQ(g_fake.dispcc[0x208c / 4] & 0x0010371fu, 0x00000403u);
    CHECK_EQ(Sdm845DispccProgramMdpClock(&g_io, &result, 430000000u), Sdm845DispccClockNotSupported);
    CHECK_EQ(Sdm845DispccProgramMdpClock(&g_io, &result, 19200000u), Sdm845DispccClockNotSupported);
    CHECK_EQ(Sdm845DispccProgramMdpClock(&g_io, &result, 0u), Sdm845DispccClockNotSupported);

    /* ---- 3. idempotence: a matching CFG causes no write ---- */
    reset_fake();
    memset(&result, 0, sizeof(result));
    g_fake.dispcc[0x208c / 4] = 0x00000405u;
    {
        unsigned before = g_fake.writes;
        CHECK_EQ(Sdm845DispccProgramMdpClock(&g_io, &result, 200000000u), Sdm845DispccSuccess);
        CHECK_EQ(g_fake.writes, before);
        CHECK_EQ(result.rcg_programmed, 0u);
        CHECK_EQ(result.rcg_cfg_after & 0x0010371fu, 0x00000405u);
    }

    /* ---- 4. a swallowed CFG write is a StateMismatch, not a success ---- */
    reset_fake();
    memset(&result, 0, sizeof(result));
    g_fake.drop_cfg_at = 0x0af00000u + 0x208cu;
    CHECK_EQ(Sdm845DispccProgramMdpClock(&g_io, &result, 200000000u), Sdm845DispccStateMismatch);
    CHECK_EQ(result.rcg_programmed, 0u);

    /* ---- 5. probe reports a cold board without writing ---- */
    reset_fake();
    memset(&result, 0, sizeof(result));
    CHECK_EQ(Sdm845DispccProbe(&g_io, &result), Sdm845DispccSuccess);
    CHECK_EQ(result.all_on, 0u);
    CHECK_EQ(result.gpll0_on, 0u);
    CHECK_EQ(result.gcc_ahb_on, 0u);
    CHECK_EQ(result.mdp_on, 0u);
    CHECK_EQ(result.rcg_cfg_before, 0u);
    CHECK_EQ(g_fake.writes, 0u);
    CHECK_EQ(g_fake.waits, 0u);

    /* ---- 6. the full bring-up on a cold board ---- */
    reset_fake();
    memset(&result, 0, sizeof(result));
    CHECK_EQ(Sdm845DispccEnableDisplay(&g_io, &result), Sdm845DispccSuccess);
    CHECK_EQ(result.all_on, 1u);
    CHECK_EQ(result.rcg_programmed, 1u);
    CHECK_EQ(g_fake.dispcc[0x208c / 4] & 0x0010371fu, 0x00000405u);
    CHECK_EQ(g_fake.gcc[0x52004 / 4] & 0x000c0000u, 0x000c0000u); /* display bits 18 and 19 */
    /* Ten branch votes: two gates, two GCC buses, six DISPCC branches. */
    CHECK_EQ(result.writes, 10u);
    CHECK(g_fake.waits >= 2u); /* the two HALT_DELAY waits */
    CHECK(g_fake.now_us >= 20u);

    /* ---- 7. the GPU bits in 0x52004 survive a display vote ---- */
    reset_fake();
    memset(&result, 0, sizeof(result));
    g_fake.gcc[0x52004 / 4] = 0x00008000u | 0x00010000u; /* gcc_gpu_gpll0_clk_src + _div */
    CHECK_EQ(Sdm845DispccEnableDisplay(&g_io, &result), Sdm845DispccSuccess);
    CHECK_EQ(g_fake.gcc[0x52004 / 4] & 0x00018000u, 0x00018000u); /* both GPU bits still set */
    CHECK_EQ(g_fake.gcc[0x52004 / 4] & 0x000c0000u, 0x000c0000u); /* and both display bits set */

    /* ---- 8. a warm board writes nothing ---- */
    reset_fake();
    memset(&result, 0, sizeof(result));
    g_fake.gcc[0x52004 / 4] = 0x000c0000u;
    g_fake.gcc[0xb00c / 4] = 0x1u;
    g_fake.gcc[0xb024 / 4] = 0x1u;
    g_fake.dispcc[0x4004 / 4] = 0x1u;
    g_fake.dispcc[0x4008 / 4] = 0x1u;
    g_fake.dispcc[0x200c / 4] = 0x1u;
    g_fake.dispcc[0x201c / 4] = 0x1u;
    g_fake.dispcc[0x2014 / 4] = 0x1u;
    g_fake.dispcc[0x2024 / 4] = 0x1u;
    g_fake.dispcc[0x208c / 4] = 0x00000405u;
    CHECK_EQ(Sdm845DispccEnableDisplay(&g_io, &result), Sdm845DispccSuccess);
    CHECK_EQ(result.all_on, 1u);
    CHECK_EQ(result.writes, 0u);
    CHECK_EQ(result.rcg_programmed, 0u);

    /* ---- 9. hardware gated mode skips the poll ---- */
    reset_fake();
    memset(&result, 0, sizeof(result));
    g_fake.gcc[0xb00c / 4] = 0x80000002u; /* CLK_OFF still set, hwcg bit 1 set */
    CHECK_EQ(Sdm845DispccProbe(&g_io, &result), Sdm845DispccSuccess);
    CHECK_EQ(result.gcc_ahb_in_hwcg, 1u);
    CHECK_EQ(result.gcc_ahb_on, 0u);
    {
        unsigned waits_before = g_fake.waits;
        CHECK_EQ(Sdm845DispccEnableDisplay(&g_io, &result), Sdm845DispccSuccess);
        /* The two HALT_DELAY gates wait 10 us each; the hwcg branch contributes no poll iterations. */
        CHECK(g_fake.waits - waits_before <= 22u);
    }

    /* ---- 10. NOC FSM status clears the halt without setting the enable bit ---- */
    reset_fake();
    memset(&result, 0, sizeof(result));
    g_fake.gcc[0xb024 / 4] = 0x80000000u | (2u << 28); /* CLK_OFF set, FSM_STATUS_ON */
    CHECK_EQ(Sdm845DispccProbe(&g_io, &result), Sdm845DispccSuccess);
    /* The flag tracks the enable bit, not the halt state: FSM_STATUS_ON only tells wait_halt() to stop
     * polling, so a board in that state still has to be voted. */
    CHECK_EQ(result.gcc_axi_on, 0u);
    CHECK_EQ(result.all_on, 0u);
    {
        unsigned before = g_fake.writes;
        CHECK_EQ(Sdm845DispccEnableDisplay(&g_io, &result), Sdm845DispccSuccess);
        CHECK(g_fake.writes > before); /* the vote was issued even though the branch reported no halt */
        CHECK_EQ(g_fake.gcc[0xb024 / 4] & 1u, 1u);
    }

    /* ---- 11. a stuck branch is a Timeout ---- */
    reset_fake();
    memset(&result, 0, sizeof(result));
    g_fake.stuck_at = 0x0af00000u + 0x200cu; /* disp_cc_mdss_mdp_clk never leaves halt */
    CHECK_EQ(Sdm845DispccEnableDisplay(&g_io, &result), Sdm845DispccTimeout);
    CHECK_EQ(result.mdp_on, 0u);

    /* ---- 12. argument refusals do no I/O ---- */
    reset_fake();
    memset(&result, 0, sizeof(result));
    CHECK_EQ(Sdm845DispccProbe(0, &result), Sdm845DispccArgument);
    CHECK_EQ(Sdm845DispccProbe(&g_io, 0), Sdm845DispccArgument);
    CHECK_EQ(Sdm845DispccProgramMdpClock(0, &result, 200000000u), Sdm845DispccArgument);
    CHECK_EQ(Sdm845DispccProgramMdpClock(&g_io, 0, 200000000u), Sdm845DispccArgument);
    {
        Sdm845DispccIo broken = g_io;
        broken.gcc = 0;
        CHECK_EQ(Sdm845DispccProbe(&broken, &result), Sdm845DispccArgument);
        CHECK_EQ(Sdm845DispccEnableDisplay(&broken, &result), Sdm845DispccArgument);
        broken = g_io;
        broken.dispcc = 0;
        CHECK_EQ(Sdm845DispccProbe(&broken, &result), Sdm845DispccArgument);
        CHECK_EQ(Sdm845DispccProgramMdpClock(&broken, &result, 200000000u), Sdm845DispccArgument);
    }
    CHECK_EQ(g_fake.reads, 0u);
    CHECK_EQ(g_fake.writes, 0u);

    /* ---- 13. an I/O error is reported, not swallowed ---- */
    reset_fake();
    memset(&result, 0, sizeof(result));
    g_fake.fail_write_at = (int)(0x0af00000u + 0x200cu);
    CHECK_EQ(Sdm845DispccEnableDisplay(&g_io, &result), Sdm845DispccIoError);

    if (g_failures) {
        printf("sdm845-dispcc: %u checks failed\n", g_failures);
        return 1;
    }
    printf("sdm845-dispcc: the display clock rows, the shared-RCG sequence, the halt rules and the "
           "refusal controls passed\n");
    return 0;
}
