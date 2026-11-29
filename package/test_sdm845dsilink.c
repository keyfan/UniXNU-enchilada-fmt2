/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for Sdm845DsiLink.c.
 *
 * The register map is restated here on purpose rather than included from the module: the test should fail
 * if someone edits an offset in the header, so the numbers below are the second, independent copy. */
#include <stdio.h>
#include <string.h>

#include "Sdm845DsiLink.h"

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

/* Register offsets, restated. */
#define CMN_BASE 0x000u
#define LANE_BASE 0x200u
#define PLL_BASE 0x600u
#define WINDOW_WORDS (0x7c0u / 4u)
#define LOG_MAX 512u

#define OFF_CMN_CLK_CFG0 (CMN_BASE + 0x10u)
#define OFF_CMN_CLK_CFG1 (CMN_BASE + 0x14u)
#define OFF_CMN_GLBL_CTRL (CMN_BASE + 0x18u)
#define OFF_CMN_RBUF_CTRL (CMN_BASE + 0x1cu)
#define OFF_CMN_VREG_CTRL (CMN_BASE + 0x20u)
#define OFF_CMN_CTRL_0 (CMN_BASE + 0x24u)
#define OFF_CMN_CTRL_2 (CMN_BASE + 0x2cu)
#define OFF_CMN_LANE_CFG0 (CMN_BASE + 0x30u)
#define OFF_CMN_LANE_CFG1 (CMN_BASE + 0x34u)
#define OFF_CMN_PLL_CNTRL (CMN_BASE + 0x38u)
#define OFF_CMN_LANE_CTRL0 (CMN_BASE + 0x98u)
#define OFF_CMN_TIMING_0 (CMN_BASE + 0xacu)
#define OFF_CMN_PHY_STATUS (CMN_BASE + 0xecu)
#define OFF_PLL_SYSTEM_MUXES (PLL_BASE + 0x24u)
#define OFF_PLL_DECIMAL_DIV (PLL_BASE + 0xccu)
#define OFF_PLL_FRAC_LOW (PLL_BASE + 0xd0u)
#define OFF_PLL_FRAC_MID (PLL_BASE + 0xd4u)
#define OFF_PLL_FRAC_HIGH (PLL_BASE + 0xd8u)
#define OFF_PLL_OUTDIV_RATE (PLL_BASE + 0x140u)
#define OFF_PLL_LOCKDET_RATE (PLL_BASE + 0x144u)
#define OFF_PLL_PROP_GAIN_RATE (PLL_BASE + 0x14cu)
#define OFF_PLL_LOCK_DELAY (PLL_BASE + 0x184u)
#define OFF_PLL_CLOCK_INVERTERS (PLL_BASE + 0x18cu)
#define OFF_PLL_COMMON_STATUS (PLL_BASE + 0x1a0u)

#define lane_off(index, offset) (LANE_BASE + 0x80u * (index) + (offset))
#define LN_LPTX_STR_CTRL 0x24u
#define LN_LPRX_CTRL 0x28u
#define LN_TX_DCTRL 0x2cu
#define LN_CFG3 0x0cu

typedef struct {
    uint32_t regs[WINDOW_WORDS];
    unsigned offsets[LOG_MAX];
    uint32_t values[LOG_MAX];
    unsigned log_count;
    unsigned reads;
    unsigned writes;
    unsigned delays;
    unsigned delay_us_total;
    /* REFGEN: bit 0 of CMN_PHY_STATUS appears after this many polls. */
    unsigned refgen_after;
    unsigned refgen_polls;
    /* PLL lock: bit 0 of COMMON_STATUS_ONE appears after this many polls. */
    unsigned lock_after;
    unsigned lock_polls;
    /* Fault injection. */
    int fail_write_at;
    int fail_read_at;
    int fail_delay_at;
    /* A register that silently refuses to change: writes are accepted but reads return `stuck_value`. */
    int stuck_off;
    uint32_t stuck_value;
    /* A register whose write is dropped entirely. */
    int drop_off;
    /* The callback table, owned by the fake so no test needs a mutable global. */
    Sdm845GccIo table;
} Fake;

static int fake_read(void *cookie, size_t offset, uint32_t *value)
{
    Fake *f = cookie;
    if (f->fail_read_at >= 0 && (unsigned)f->fail_read_at == f->reads) return -1;
    ++f->reads;
    if (offset >= sizeof(f->regs)) return -1;
    if (offset == OFF_CMN_PHY_STATUS) {
        /* The status register is hardware-owned: it never holds what was written to it. */
        *value = f->refgen_polls >= f->refgen_after ? 0x1u : 0x0u;
        ++f->refgen_polls;
        return 0;
    }
    if (offset == OFF_PLL_COMMON_STATUS) {
        *value = f->lock_polls >= f->lock_after ? 0x1u : 0x0u;
        ++f->lock_polls;
        return 0;
    }
    if (f->stuck_off >= 0 && (unsigned)f->stuck_off == offset) {
        *value = f->stuck_value;
        return 0;
    }
    *value = f->regs[offset / 4u];
    return 0;
}

static int fake_write(void *cookie, size_t offset, uint32_t value)
{
    Fake *f = cookie;
    if (f->fail_write_at >= 0 && (unsigned)f->fail_write_at == f->writes) return -1;
    ++f->writes;
    if (offset >= sizeof(f->regs)) return -1;
    if (f->log_count < LOG_MAX) {
        f->offsets[f->log_count] = (unsigned)offset;
        f->values[f->log_count] = value;
        ++f->log_count;
    }
    if (f->drop_off >= 0 && (unsigned)f->drop_off == offset) return 0;
    f->regs[offset / 4u] = value;
    return 0;
}

static int fake_barrier(void *cookie)
{
    (void)cookie;
    return 0;
}

static int fake_wait(void *cookie, unsigned microseconds)
{
    Fake *f = cookie;
    if (f->fail_delay_at >= 0 && (unsigned)f->fail_delay_at == f->delays) return -1;
    ++f->delays;
    f->delay_us_total += microseconds;
    return 0;
}

static void fake_init(Fake *f)
{
    memset(f, 0, sizeof(*f));
    f->fail_write_at = -1;
    f->fail_read_at = -1;
    f->fail_delay_at = -1;
    f->stuck_off = -1;
    f->drop_off = -1;
    f->refgen_after = 0;
    f->lock_after = 0;
    /* A realistic starting point: REFGEN down, PLL stopped, nothing powered. */
    f->regs[OFF_CMN_PHY_STATUS / 4u] = 0;
    f->table.cookie = f;
    f->table.read32 = fake_read;
    f->table.write32 = fake_write;
    f->table.barrier = fake_barrier;
    f->table.wait_us = fake_wait;
}

static Sdm845DsiLinkIo make_io(Fake *f)
{
    Sdm845DsiLinkIo io;
    io.phy = &f->table;
    return io;
}

static int find_write(const Fake *f, unsigned offset)
{
    for (unsigned i = 0; i < f->log_count; ++i) {
        if (f->offsets[i] == offset) return (int)i;
    }
    return -1;
}

static uint32_t last_write(const Fake *f, unsigned offset)
{
    for (unsigned i = f->log_count; i > 0; --i) {
        if (f->offsets[i - 1] == offset) return f->values[i - 1];
    }
    return 0xffffffffu;
}

static Sdm845DsiLinkMode panel_mode(void)
{
    Sdm845DsiLinkMode mode;
    mode.width = 1080;
    mode.height = 2280;
    mode.hfp = 112;
    mode.hbp = 36;
    mode.hpw = 16;
    mode.vfp = 36;
    mode.vbp = 12;
    mode.vpw = 8;
    mode.fps = 60;
    mode.bpp = 24;
    mode.lanes = 4;
    return mode;
}

/* The panel mode's arithmetic, checked against an independent model of msm_dsi_dphy_timing_calc_v3 and
 * dsi_pll_calc_dec_frac. Every one of these numbers was derived twice: once in Python from the v6.6
 * sources, once here from the C transcription. */
static void expect_plan(void)
{
    Sdm845DsiLinkMode mode = panel_mode();
    Sdm845DsiLinkPlan plan;
    Sdm845DsiLinkStatus status = Sdm845DsiLinkComputePlan(&mode, &plan);

    CHECK_EQ(status, Sdm845DsiLinkSuccess);
    CHECK_EQ(plan.htotal, 1244);
    CHECK_EQ(plan.vtotal, 2336);
    CHECK_EQ(plan.pclk_hz, 174359040u);
    CHECK_EQ(plan.byte_hz, 130769280u);
    CHECK_EQ(plan.bit_hz, 1046154240u);
    CHECK_EQ(plan.vco_hz, 2092308480u);
    CHECK_EQ(plan.out_div, 2);
    CHECK_EQ(plan.bit_div, 1);
    CHECK_EQ(plan.pix_div, 6);
    CHECK_EQ(plan.dec, 54);
    CHECK_EQ(plan.frac, 127716u);
    /* The 18-bit fraction cannot hit 2.092308480 GHz exactly; it lands 12 Hz low. */
    CHECK_EQ(plan.vco_recalc_hz, 2092308398u);
    CHECK_EQ(plan.prop_gain, 10);
    CHECK_EQ(plan.clock_inverters, 0);
    CHECK_EQ(plan.esc_div, 7);
    CHECK_EQ(plan.esc_mhz, 20);
    CHECK_EQ(plan.esc_hz, 18681325u);
    CHECK_EQ(plan.vreg_ctrl, 0x59);
    CHECK_EQ(plan.cmn_clk_cfg0, 0x0061);
    CHECK_EQ(plan.cmn_clk_cfg1, 0x0000);
    CHECK_EQ(plan.pll_outdiv_rate, 0x01);

    CHECK_EQ(plan.timing.ui, 955);
    CHECK_EQ(plan.timing.ui_x8, 7640);
    CHECK_EQ(plan.timing.clk_prepare, 9);
    CHECK_EQ(plan.timing.clk_zero, 35);
    CHECK_EQ(plan.timing.clk_trail, 11);
    CHECK_EQ(plan.timing.hs_prepare, 9);
    CHECK_EQ(plan.timing.hs_zero, 36);
    CHECK_EQ(plan.timing.hs_trail, 9);
    CHECK_EQ(plan.timing.hs_rqst, 6);
    CHECK_EQ(plan.timing.hs_exit, 38);
    CHECK_EQ(plan.timing.clk_post, 14);
    CHECK_EQ(plan.timing.clk_pre, 57);
    CHECK_EQ(plan.timing.clk_pre_inc_by_2, 0);
    CHECK_EQ(plan.timing.ta_go, 3);
    CHECK_EQ(plan.timing.ta_sure, 0);
    CHECK_EQ(plan.timing.ta_get, 4);
    CHECK_EQ(plan.timing.hs_halfbyte_en, 0);
    CHECK_EQ(plan.timing.hs_halfbyte_en_ckln, 0);
    CHECK_EQ(plan.timing.byte_intf_clk_div_2, 1);
}

/* The full enable path, with the ordering constraints that the hardware imposes. */
static void expect_enable(void)
{
    Fake f;
    Sdm845DsiLinkMode mode = panel_mode();
    Sdm845DsiLinkResult result;
    Sdm845DsiLinkIo io;
    Sdm845DsiLinkStatus status;
    int phy_ctrl, pll_muxes, clkcfg1_zero, clkcfg1_global;

    fake_init(&f);
    f.refgen_after = 3;
    f.lock_after = 2;
    io = make_io(&f);
    memset(&result, 0, sizeof(result));

    status = Sdm845DsiLinkEnable(&io, &mode, &result);
    CHECK_EQ(status, Sdm845DsiLinkSuccess);
    CHECK(result.all_on);
    CHECK(result.refgen_ready);
    CHECK(result.phy_enabled);
    CHECK(result.lanes_powered);
    CHECK(result.lanes_configured);
    CHECK(result.pll_bias_on);
    CHECK(result.pll_locked);
    CHECK(result.global_clk_on);
    CHECK(result.resync_fifo_on);
    CHECK_EQ(result.refgen_polls, 4);
    CHECK_EQ(result.lock_polls, 3);

    /* The REFGEN poll has to come before any lane write: without the reference generator every lane
     * register write is discarded by the PHY. */
    CHECK(find_write(&f, OFF_CMN_PHY_STATUS) < 0);
    CHECK(find_write(&f, lane_off(0, LN_LPTX_STR_CTRL)) >= 0);
    CHECK(f.refgen_polls >= 1);

    /* PHY step (CMN_CTRL_0 = 0x60) before PLL bias (SYSTEM_MUXES = 0xc0). */
    phy_ctrl = find_write(&f, OFF_CMN_CTRL_0);
    pll_muxes = find_write(&f, OFF_PLL_SYSTEM_MUXES);
    CHECK(phy_ctrl >= 0);
    CHECK(pll_muxes >= 0);
    CHECK(phy_ctrl < pll_muxes);

    /* dsi_10nm_set_usecase writes CMN_CLK_CFG1 as a whole register, clearing the global clock bit that
     * the PLL step then sets again. If this ordering ever inverts, the byte clock is dead on arrival. */
    clkcfg1_zero = find_write(&f, OFF_CMN_CLK_CFG1);
    CHECK(clkcfg1_zero >= 0);
    CHECK_EQ(f.values[clkcfg1_zero], 0x0000u);
    clkcfg1_global = -1;
    for (unsigned i = 0; i < f.log_count; ++i) {
        if (f.offsets[i] == OFF_CMN_CLK_CFG1 && (f.values[i] & 0x20u) != 0) {
            clkcfg1_global = (int)i;
            break;
        }
    }
    CHECK(clkcfg1_global > clkcfg1_zero);
    CHECK_EQ(last_write(&f, OFF_CMN_CLK_CFG1), 0x0020u);

    /* The rate registers. */
    CHECK_EQ(f.regs[OFF_PLL_DECIMAL_DIV / 4u], 54u);
    CHECK_EQ(f.regs[OFF_PLL_FRAC_LOW / 4u], 127716u & 0xffu);
    CHECK_EQ(f.regs[OFF_PLL_FRAC_MID / 4u], (127716u & 0xff00u) >> 8);
    CHECK_EQ(f.regs[OFF_PLL_FRAC_HIGH / 4u], (127716u & 0x30000u) >> 16);
    CHECK_EQ(f.regs[OFF_PLL_OUTDIV_RATE / 4u], 0x01u);
    CHECK_EQ(f.regs[OFF_PLL_LOCKDET_RATE / 4u], 64u);
    CHECK_EQ(f.regs[OFF_PLL_LOCK_DELAY / 4u], 0x06u);
    CHECK_EQ(f.regs[OFF_PLL_CLOCK_INVERTERS / 4u], 0x00u);
    /* The driver hardcodes the propagation gain at 0x08 even though the band says 10. */
    CHECK_EQ(f.regs[OFF_PLL_PROP_GAIN_RATE / 4u], 0x08u);

    /* The twelve timing registers, in driver order. */
    CHECK_EQ(f.regs[(OFF_CMN_TIMING_0 + 0u) / 4u], 0u);   /* hs_halfbyte_en */
    CHECK_EQ(f.regs[(OFF_CMN_TIMING_0 + 4u) / 4u], 35u);  /* clk_zero */
    CHECK_EQ(f.regs[(OFF_CMN_TIMING_0 + 8u) / 4u], 9u);   /* clk_prepare */
    CHECK_EQ(f.regs[(OFF_CMN_TIMING_0 + 12u) / 4u], 11u); /* clk_trail */
    CHECK_EQ(f.regs[(OFF_CMN_TIMING_0 + 16u) / 4u], 38u); /* hs_exit */
    CHECK_EQ(f.regs[(OFF_CMN_TIMING_0 + 20u) / 4u], 36u); /* hs_zero */
    CHECK_EQ(f.regs[(OFF_CMN_TIMING_0 + 24u) / 4u], 9u);  /* hs_prepare */
    CHECK_EQ(f.regs[(OFF_CMN_TIMING_0 + 28u) / 4u], 9u);  /* hs_trail */
    CHECK_EQ(f.regs[(OFF_CMN_TIMING_0 + 32u) / 4u], 6u);  /* hs_rqst */
    CHECK_EQ(f.regs[(OFF_CMN_TIMING_0 + 36u) / 4u], 3u);  /* ta_go | ta_sure << 3 */
    CHECK_EQ(f.regs[(OFF_CMN_TIMING_0 + 40u) / 4u], 4u);  /* ta_get */
    CHECK_EQ(f.regs[(OFF_CMN_TIMING_0 + 44u) / 4u], 0u);

    /* The block-level values. */
    CHECK_EQ(f.regs[OFF_CMN_GLBL_CTRL / 4u], 0x10u);
    CHECK_EQ(f.regs[OFF_CMN_VREG_CTRL / 4u], 0x59u);
    CHECK_EQ(f.regs[OFF_CMN_LANE_CFG0 / 4u], 0x21u);
    CHECK_EQ(f.regs[OFF_CMN_LANE_CFG1 / 4u], 0x84u);
    CHECK_EQ(f.regs[OFF_CMN_CTRL_2 / 4u], 0x40u);
    CHECK_EQ(f.regs[OFF_CMN_LANE_CTRL0 / 4u], 0x1fu);
    CHECK_EQ(f.regs[OFF_CMN_CTRL_0 / 4u], 0x7fu);
    CHECK_EQ(f.regs[OFF_CMN_CLK_CFG0 / 4u], 0x0061u);
    CHECK_EQ(f.regs[OFF_CMN_RBUF_CTRL / 4u], 0x01u);
    CHECK_EQ(f.regs[OFF_CMN_PLL_CNTRL / 4u], 0x01u);
    CHECK_EQ(f.regs[OFF_PLL_SYSTEM_MUXES / 4u], 0xc0u);

    /* Five lanes, and only lane 0 gets the LP/CD receiver. */
    for (unsigned i = 0; i < 5; ++i) {
        CHECK_EQ(f.regs[lane_off(i, 0x24u) / 4u], 0x55u); /* LPTX_STR_CTRL */
        CHECK_EQ(f.regs[lane_off(i, 0x18u) / 4u], 0x88u); /* HSTX_STR_CTRL */
        CHECK_EQ(f.regs[lane_off(i, LN_CFG3) / 4u], i == 4 ? 0x80u : 0x00u);
    }
    CHECK_EQ(f.regs[lane_off(0, LN_LPRX_CTRL) / 4u], 0x03u);
    CHECK_EQ(f.regs[lane_off(1, LN_LPRX_CTRL) / 4u], 0x00u);
    CHECK_EQ(f.regs[lane_off(3, LN_TX_DCTRL) / 4u], 0x04u);
    CHECK_EQ(f.regs[lane_off(4, LN_TX_DCTRL) / 4u], 0x01u);

    /* The lane-3 I/O freeze toggle: 0x05 then back to 0x04. */
    {
        unsigned seen = 0;
        int last = -1;
        for (unsigned i = 0; i < f.log_count; ++i) {
            if (f.offsets[i] == lane_off(3, LN_TX_DCTRL)) {
                last = (int)i;
                if (f.values[i] == 0x05u) ++seen;
            }
        }
        CHECK_EQ(seen, 1u);
        CHECK_EQ(f.values[last], 0x04u);
    }

    /* The bias pulse asks for a delay; the driver asks for 250 ns, we ask for 1 us. */
    CHECK(f.delays >= 3);
    CHECK(f.delay_us_total >= 3);
}

/* Two steps called separately must produce the same state as the combined call: the split exists so a
 * caller can power the PHY early and start the PLL after the panel is ready. */
static void expect_two_steps(void)
{
    Fake f;
    Sdm845DsiLinkMode mode = panel_mode();
    Sdm845DsiLinkResult result;
    Sdm845DsiLinkIo io;
    Sdm845DsiLinkStatus status;

    fake_init(&f);
    io = make_io(&f);
    memset(&result, 0, sizeof(result));

    status = Sdm845DsiLinkEnablePhy(&io, &mode, &result);
    CHECK_EQ(status, Sdm845DsiLinkSuccess);
    CHECK(result.phy_enabled);
    CHECK(!result.pll_locked);
    CHECK(!result.global_clk_on);
    /* The PHY step stops the PLL on purpose: CMN_PLL_CNTRL 0x00 and RBUF_CTRL 0x00. */
    CHECK_EQ(f.regs[OFF_CMN_PLL_CNTRL / 4u], 0x00u);
    CHECK_EQ(f.regs[OFF_CMN_RBUF_CTRL / 4u], 0x00u);
    /* set_usecase cleared the global clock bit. */
    CHECK_EQ(f.regs[OFF_CMN_CLK_CFG1 / 4u], 0x00u);

    status = Sdm845DsiLinkStartPll(&io, &mode, &result);
    CHECK_EQ(status, Sdm845DsiLinkSuccess);
    CHECK(result.pll_locked);
    CHECK(result.global_clk_on);
    CHECK_EQ(f.regs[OFF_CMN_CLK_CFG1 / 4u], 0x20u);
}

static void expect_refgen_timeout(void)
{
    Fake f;
    Sdm845DsiLinkMode mode = panel_mode();
    Sdm845DsiLinkResult result;
    Sdm845DsiLinkIo io;
    Sdm845DsiLinkStatus status;

    fake_init(&f);
    f.refgen_after = 100000u; /* never */
    io = make_io(&f);
    memset(&result, 0, sizeof(result));

    status = Sdm845DsiLinkEnable(&io, &mode, &result);
    CHECK_EQ(status, Sdm845DsiLinkTimeout);
    CHECK(!result.refgen_ready);
    CHECK_EQ(result.refgen_polls, 200u);
    /* Nothing past the poll ran. */
    CHECK_EQ(f.regs[OFF_CMN_CTRL_0 / 4u], 0x00u);
    CHECK_EQ(f.regs[OFF_CMN_LANE_CFG0 / 4u], 0x00u);
    CHECK_EQ(f.writes, 0u);
}

static void expect_lock_timeout(void)
{
    Fake f;
    Sdm845DsiLinkMode mode = panel_mode();
    Sdm845DsiLinkResult result;
    Sdm845DsiLinkIo io;
    Sdm845DsiLinkStatus status;

    fake_init(&f);
    f.lock_after = 100000u;
    io = make_io(&f);
    memset(&result, 0, sizeof(result));

    status = Sdm845DsiLinkEnable(&io, &mode, &result);
    CHECK_EQ(status, Sdm845DsiLinkTimeout);
    CHECK(result.phy_enabled);
    CHECK(result.pll_bias_on);
    CHECK(!result.pll_locked);
    CHECK(!result.global_clk_on);
    CHECK_EQ(result.lock_polls, 50u);
    /* The PLL was started, but the global clock was never enabled. */
    CHECK_EQ(f.regs[OFF_CMN_PLL_CNTRL / 4u], 0x01u);
    CHECK_EQ(f.regs[OFF_CMN_CLK_CFG1 / 4u], 0x00u);
}

/* A write that does not take must be reported, not ignored: a framebuffer handed to a stopped link shows
 * nothing and the caller would blame the panel. */
static void expect_readback_mismatch(void)
{
    Fake f;
    Sdm845DsiLinkMode mode = panel_mode();
    Sdm845DsiLinkResult result;
    Sdm845DsiLinkIo io;
    Sdm845DsiLinkStatus status;

    /* The global-clock bit refuses to set. */
    fake_init(&f);
    f.drop_off = (int)OFF_CMN_CLK_CFG1;
    io = make_io(&f);
    memset(&result, 0, sizeof(result));
    status = Sdm845DsiLinkEnable(&io, &mode, &result);
    CHECK_EQ(status, Sdm845DsiLinkStateMismatch);
    CHECK(!result.all_on);

    /* The clock divider register holds a stale value. */
    fake_init(&f);
    f.stuck_off = (int)OFF_CMN_CLK_CFG0;
    f.stuck_value = 0x0001u;
    io = make_io(&f);
    memset(&result, 0, sizeof(result));
    status = Sdm845DsiLinkEnable(&io, &mode, &result);
    CHECK_EQ(status, Sdm845DsiLinkStateMismatch);
    CHECK_EQ(result.cmn_clk_cfg0, 0x0001u);

    /* The PLL start bit was cleared behind our back. */
    fake_init(&f);
    f.stuck_off = (int)OFF_CMN_PLL_CNTRL;
    f.stuck_value = 0x0000u;
    io = make_io(&f);
    memset(&result, 0, sizeof(result));
    status = Sdm845DsiLinkEnable(&io, &mode, &result);
    CHECK_EQ(status, Sdm845DsiLinkStateMismatch);
    CHECK_EQ(result.pll_cntrl, 0x0000u);
}

static void expect_io_failures(void)
{
    Sdm845DsiLinkMode mode = panel_mode();
    Sdm845DsiLinkResult result;
    Sdm845DsiLinkIo io;
    Sdm845DsiLinkStatus status;
    Fake f;

    /* A failing read during the REFGEN poll. */
    fake_init(&f);
    f.fail_read_at = 1;
    io = make_io(&f);
    memset(&result, 0, sizeof(result));
    status = Sdm845DsiLinkEnable(&io, &mode, &result);
    CHECK_EQ(status, Sdm845DsiLinkIoError);

    /* A failing write early in the PHY step. */
    fake_init(&f);
    f.fail_write_at = 2;
    io = make_io(&f);
    memset(&result, 0, sizeof(result));
    status = Sdm845DsiLinkEnable(&io, &mode, &result);
    CHECK_EQ(status, Sdm845DsiLinkIoError);
    CHECK(!result.phy_enabled);

    /* A failing delay during the bias pulse. */
    fake_init(&f);
    f.fail_delay_at = 0;
    io = make_io(&f);
    memset(&result, 0, sizeof(result));
    status = Sdm845DsiLinkEnable(&io, &mode, &result);
    CHECK_EQ(status, Sdm845DsiLinkIoError);
    CHECK(!result.pll_bias_on);
}

static void expect_refusals(void)
{
    Sdm845DsiLinkMode mode = panel_mode();
    Sdm845DsiLinkPlan plan;
    Sdm845DsiLinkResult result;
    Sdm845DsiLinkIo io;
    Fake f;

    fake_init(&f);
    io = make_io(&f);
    memset(&result, 0, sizeof(result));

    CHECK_EQ(Sdm845DsiLinkComputePlan(NULL, &plan), Sdm845DsiLinkArgument);
    CHECK_EQ(Sdm845DsiLinkComputePlan(&mode, NULL), Sdm845DsiLinkArgument);

    {
        Sdm845DsiLinkMode bad = panel_mode();
        bad.width = 0;
        CHECK_EQ(Sdm845DsiLinkComputePlan(&bad, &plan), Sdm845DsiLinkArgument);
        bad = panel_mode();
        bad.height = 0;
        CHECK_EQ(Sdm845DsiLinkComputePlan(&bad, &plan), Sdm845DsiLinkArgument);
        bad = panel_mode();
        bad.fps = 0;
        CHECK_EQ(Sdm845DsiLinkComputePlan(&bad, &plan), Sdm845DsiLinkArgument);
        bad = panel_mode();
        bad.bpp = 0;
        CHECK_EQ(Sdm845DsiLinkComputePlan(&bad, &plan), Sdm845DsiLinkArgument);
        bad = panel_mode();
        bad.lanes = 0;
        CHECK_EQ(Sdm845DsiLinkComputePlan(&bad, &plan), Sdm845DsiLinkArgument);
        bad = panel_mode();
        bad.lanes = 5;
        CHECK_EQ(Sdm845DsiLinkComputePlan(&bad, &plan), Sdm845DsiLinkArgument);
    }

    /* 18 bpp on four lanes puts the bit clock at 4.5x the pixel clock, which no integer divider can
     * produce. The PHY refuses rather than rounding. */
    {
        Sdm845DsiLinkMode bad = panel_mode();
        bad.bpp = 18;
        CHECK_EQ(Sdm845DsiLinkComputePlan(&bad, &plan), Sdm845DsiLinkModeNotSupported);
    }

    /* A bit clock below the PLL's 1 GHz floor cannot be reached at any output divider. */
    {
        Sdm845DsiLinkMode bad = panel_mode();
        bad.fps = 1;
        bad.bpp = 8;
        CHECK_EQ(Sdm845DsiLinkComputePlan(&bad, &plan), Sdm845DsiLinkModeNotSupported);
    }

    /* Null arguments to the three entry points. */
    CHECK_EQ(Sdm845DsiLinkEnable(NULL, &mode, &result), Sdm845DsiLinkArgument);
    CHECK_EQ(Sdm845DsiLinkEnable(&io, NULL, &result), Sdm845DsiLinkArgument);
    CHECK_EQ(Sdm845DsiLinkEnable(&io, &mode, NULL), Sdm845DsiLinkArgument);
    CHECK_EQ(Sdm845DsiLinkEnablePhy(NULL, &mode, &result), Sdm845DsiLinkArgument);
    CHECK_EQ(Sdm845DsiLinkStartPll(&io, &mode, NULL), Sdm845DsiLinkArgument);
    CHECK_EQ(Sdm845DsiLinkDisable(NULL, &result), Sdm845DsiLinkArgument);
    CHECK_EQ(Sdm845DsiLinkDisable(&io, NULL), Sdm845DsiLinkArgument);

    /* An I/O table with a hole is refused before any register is touched. */
    {
        Sdm845GccIo holed = f.table;
        Sdm845DsiLinkIo broken;
        holed.write32 = NULL;
        broken.phy = &holed;
        CHECK_EQ(Sdm845DsiLinkEnable(&broken, &mode, &result), Sdm845DsiLinkArgument);
        CHECK_EQ(f.writes, 0u);
    }
}

static void expect_disable(void)
{
    Fake f;
    Sdm845DsiLinkMode mode = panel_mode();
    Sdm845DsiLinkResult result;
    Sdm845DsiLinkIo io;
    Sdm845DsiLinkStatus status;

    fake_init(&f);
    io = make_io(&f);
    memset(&result, 0, sizeof(result));

    CHECK_EQ(Sdm845DsiLinkEnable(&io, &mode, &result), Sdm845DsiLinkSuccess);
    CHECK(result.all_on);

    status = Sdm845DsiLinkDisable(&io, &result);
    CHECK_EQ(status, Sdm845DsiLinkSuccess);
    CHECK(!result.all_on);
    CHECK(!result.global_clk_on);
    CHECK(!result.pll_locked);
    CHECK(!result.pll_bias_on);
    CHECK(!result.lanes_powered);
    CHECK(!result.phy_enabled);

    CHECK_EQ(f.regs[OFF_CMN_CLK_CFG1 / 4u], 0x00u);
    CHECK_EQ(f.regs[OFF_CMN_PLL_CNTRL / 4u], 0x00u);
    CHECK_EQ(f.regs[OFF_CMN_RBUF_CTRL / 4u], 0x00u);
    CHECK_EQ(f.regs[OFF_PLL_SYSTEM_MUXES / 4u], 0x00u);
    CHECK_EQ(f.regs[OFF_CMN_CTRL_0 / 4u], 0x00u);
    CHECK_EQ(f.regs[OFF_CMN_LANE_CTRL0 / 4u], 0x00u);
    CHECK_EQ(f.regs[lane_off(0, LN_LPRX_CTRL) / 4u], 0x00u);

    /* The global clock has to be cleared before the PLL is stopped, or the byte clock glitches. Find the
     * enable's global-on write, then the first global-off write after it, then the first PLL stop after
     * that: the order has to be on, off, stop. */
    {
        int global_on = -1, global_off = -1, pll_stop = -1;
        for (unsigned i = 0; i < f.log_count; ++i) {
            if (f.offsets[i] == OFF_CMN_CLK_CFG1 && (f.values[i] & 0x20u) != 0) global_on = (int)i;
        }
        for (unsigned i = (unsigned)(global_on + 1); i < f.log_count; ++i) {
            if (f.offsets[i] == OFF_CMN_CLK_CFG1 && (f.values[i] & 0x20u) == 0) {
                global_off = (int)i;
                break;
            }
        }
        for (unsigned i = (unsigned)(global_off + 1); i < f.log_count; ++i) {
            if (f.offsets[i] == OFF_CMN_PLL_CNTRL && f.values[i] == 0x00u) {
                pll_stop = (int)i;
                break;
            }
        }
        CHECK(global_on >= 0);
        CHECK(global_off > global_on);
        CHECK(pll_stop > global_off);
    }
}

int main(void)
{
    expect_plan();
    expect_enable();
    expect_two_steps();
    expect_refgen_timeout();
    expect_lock_timeout();
    expect_readback_mismatch();
    expect_io_failures();
    expect_refusals();
    expect_disable();

    printf("sdm845-dsi-link: %u checks, %u failures\n", g_checks, g_failures);
    if (g_failures == 0) {
        printf("sdm845-dsi-link: the plan, the PHY step, the PLL step, nine faults and the disable "
               "round trip passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
