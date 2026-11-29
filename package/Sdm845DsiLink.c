/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 DSI0 link bring-up -- see Sdm845DsiLink.h for the register sources and the ordering trap. */
#include "Sdm845DsiLink.h"

#define REF_CLK_HZ 19200000u
#define FRAC_BITS 18u
#define NSEC_PER_MSEC 1000000u
#define TIMING_COEFF 1000u

/* Sub-block addressing. Every offset in the header is relative to its own sub-block; these three
 * helpers are the only place that turns one into a window offset. */
static size_t cmn(size_t offset)
{
    return (size_t)Sdm845DsiLinkCmnBase + offset;
}

static size_t lane(unsigned index, size_t offset)
{
    return (size_t)Sdm845DsiLinkLaneBase + 0x80u * index + offset;
}

static size_t pll(size_t offset)
{
    return (size_t)Sdm845DsiLinkPllBase + offset;
}

static int rd(const Sdm845GccIo *io, size_t off, uint32_t *v)
{
    uint32_t value = 0;
    int ok = io->read32(io->cookie, off, &value);
    *v = value;
    return ok;
}

static int wr(const Sdm845GccIo *io, size_t off, uint32_t v)
{
    return io->write32(io->cookie, off, v);
}

static int valid_io(const Sdm845DsiLinkIo *io)
{
    return io && io->phy && io->phy->read32 && io->phy->write32 && io->phy->barrier && io->phy->wait_us;
}

/* S_DIV_ROUND_UP from dsi_phy.c: the negative branch rounds away from zero, which matters because
 * clk_zero's numerator can go negative on a fast link. */
static long s_div_round_up(long n, long d)
{
    return n >= 0 ? (n + d - 1) / d : (n - d + 1) / d;
}

static long div_round_up(long n, long d)
{
    return (n + d - 1) / d;
}

/* linear_inter(tmax, tmin, percent, min_result, even) from dsi_phy.c. `even` is always false for the v3
 * calculator, so the rounding-down-to-even path is not carried here. */
static long linear_inter(long tmax, long tmin, long percent)
{
    long value = s_div_round_up((tmax - tmin) * percent, 100) + tmin;
    return value < 0 ? 0 : value;
}

static uint32_t mul_div_u32(uint32_t value, uint32_t mul, uint32_t div)
{
    uint64_t wide = (uint64_t)value * mul;
    return (uint32_t)(wide / div);
}

/* msm_dsi_dphy_timing_calc_v3. hb_en and hb_en_ckln are zero: the calculator clears them unconditionally
 * before use, so half-byte mode is never selected for a v3.0 PHY. */
static void calc_timing(uint32_t bit_hz, Sdm845DsiLinkTiming *t)
{
    const long coeff = TIMING_COEFF;
    long ui = (long)mul_div_u32(NSEC_PER_MSEC, coeff, bit_hz / 1000u);
    long ui_x8 = ui << 3;
    long tmin, tmax, temp;
    const long pcnt0 = 50, pcnt1 = 50, pcnt2 = 10, pcnt3 = 30, pcnt4 = 10, pcnt5 = 2;

    t->ui = (unsigned)ui;
    t->ui_x8 = (unsigned)ui_x8;
    t->hs_halfbyte_en = 0;
    t->hs_halfbyte_en_ckln = 0;

    temp = s_div_round_up(38 * coeff, ui_x8);
    tmin = temp > 0 ? temp : 0;
    temp = (95 * coeff) / ui_x8;
    tmax = temp > 0 ? temp : 0;
    t->clk_prepare = (unsigned)linear_inter(tmax, tmin, pcnt0);

    temp = 300 * coeff - ((long)t->clk_prepare << 3) * ui;
    tmin = s_div_round_up(temp, ui_x8) - 1;
    tmax = tmin > 255 ? 511 : 255;
    t->clk_zero = (unsigned)linear_inter(tmax, tmin, pcnt5);

    tmin = div_round_up(60 * coeff + 3 * ui, ui_x8);
    temp = 105 * coeff + 12 * ui - 20 * coeff;
    tmax = (temp + 3 * ui) / ui_x8;
    t->clk_trail = (unsigned)linear_inter(tmax, tmin, pcnt3);

    temp = s_div_round_up(40 * coeff + 4 * ui, ui_x8);
    tmin = temp > 0 ? temp : 0;
    temp = (85 * coeff + 6 * ui) / ui_x8;
    tmax = temp > 0 ? temp : 0;
    t->hs_prepare = (unsigned)linear_inter(tmax, tmin, pcnt1);

    temp = 145 * coeff + 10 * ui - ((long)t->hs_prepare << 3) * ui;
    tmin = s_div_round_up(temp, ui_x8) - 1;
    tmax = 255;
    t->hs_zero = (unsigned)linear_inter(tmax, tmin, pcnt4);

    tmin = div_round_up(60 * coeff + 4 * ui, ui_x8) - 1;
    temp = 105 * coeff + 12 * ui - 20 * coeff;
    tmax = (temp / ui_x8) - 1;
    t->hs_trail = (unsigned)linear_inter(tmax, tmin, pcnt3);

    temp = 50 * coeff + (0 - 8) * ui;
    t->hs_rqst = (unsigned)s_div_round_up(temp, ui_x8);

    tmin = div_round_up(100 * coeff, ui_x8) - 1;
    tmax = 255;
    t->hs_exit = (unsigned)linear_inter(tmax, tmin, pcnt2);

    temp = 60 * coeff + 52 * ui - 43 * ui;
    tmin = div_round_up(temp, ui_x8) - 1;
    tmax = 63;
    t->clk_post = (unsigned)linear_inter(tmax, tmin, pcnt2);

    temp = 8 * ui + ((long)t->clk_prepare << 3) * ui;
    temp += ((((long)t->clk_zero + 3) << 3) + 11) * ui;
    temp += ((long)t->hs_rqst << 3) * ui + 8 * ui;
    tmin = s_div_round_up(temp, ui_x8) - 1;
    tmax = 63;
    if (tmin > tmax) {
        temp = linear_inter(tmax << 1, tmin, pcnt2);
        t->clk_pre = (unsigned)(temp >> 1);
        t->clk_pre_inc_by_2 = 1;
    } else {
        t->clk_pre = (unsigned)linear_inter(tmax, tmin, pcnt2);
        t->clk_pre_inc_by_2 = 0;
    }

    t->ta_go = 3;
    t->ta_sure = 0;
    t->ta_get = 4;
    t->byte_intf_clk_div_2 = 1;
}

Sdm845DsiLinkStatus Sdm845DsiLinkComputePlan(const Sdm845DsiLinkMode *mode, Sdm845DsiLinkPlan *plan)
{
    uint64_t pclk, byte_hz, bit_hz, vco, divisor, dec_multiple, frac;
    unsigned out_div, bit_div, pix_div, esc_div, esc_mhz;

    if (!mode || !plan) return Sdm845DsiLinkArgument;
    if (mode->width == 0 || mode->height == 0 || mode->fps == 0) return Sdm845DsiLinkArgument;
    if (mode->bpp == 0 || mode->lanes == 0 || mode->lanes > 4) return Sdm845DsiLinkArgument;

    for (unsigned i = 0; i < sizeof(*plan); ++i) ((unsigned char *)plan)[i] = 0;

    plan->htotal = mode->width + mode->hfp + mode->hbp + mode->hpw;
    plan->vtotal = mode->height + mode->vfp + mode->vbp + mode->vpw;
    pclk = (uint64_t)plan->htotal * plan->vtotal * mode->fps;
    if (pclk == 0 || pclk > 0xffffffffu) return Sdm845DsiLinkModeNotSupported;
    plan->pclk_hz = (uint32_t)pclk;

    /* byte = pclk * bpp / (8 * lanes), then bit = byte * 8. The driver computes the bit clock from the
     * byte clock rather than from pclk, so the two roundings compose; keeping the same order matters. */
    byte_hz = (uint64_t)plan->pclk_hz * mode->bpp / (8u * mode->lanes);
    if (byte_hz == 0 || byte_hz > 0xffffffffu) return Sdm845DsiLinkModeNotSupported;
    plan->byte_hz = (uint32_t)byte_hz;
    bit_hz = byte_hz * 8u;
    if (bit_hz == 0 || bit_hz > 0xffffffffu) return Sdm845DsiLinkModeNotSupported;
    plan->bit_hz = (uint32_t)bit_hz;

    /* Run the VCO as high as the 1.0-3.5 GHz band allows: pick the largest power-of-two output divider
     * that keeps the VCO inside it. A higher VCO is the conventional choice (it divides down to the same
     * bit clock with less jitter), and it is what the clock framework lands on when the divider is asked
     * for the bit clock from an already-high parent. For this panel the VCO is 2.092 GHz, so out_div = 2
     * and the one-based bit divider is 1. */
    out_div = 0;
    for (unsigned code = 0; code < 4; ++code) {
        uint64_t candidate = bit_hz * (1u << code);
        if (candidate >= 1000000000ull && candidate <= 3500000000ull) out_div = 1u << code;
    }
    if (out_div == 0) return Sdm845DsiLinkModeNotSupported;
    vco = bit_hz * out_div;
    bit_div = 1;

    /* The pixel divider is whatever the bit clock needs on top of the pixel clock. A non-integral ratio
     * would mean the PHY cannot feed this mode, which is a refusal and not a rounding. */
    if (plan->pclk_hz == 0) return Sdm845DsiLinkModeNotSupported;
    pix_div = plan->bit_hz / plan->pclk_hz;
    if (pix_div == 0 || pix_div > 15u) return Sdm845DsiLinkModeNotSupported;
    if ((uint64_t)pix_div * plan->pclk_hz != plan->bit_hz) return Sdm845DsiLinkModeNotSupported;

    plan->out_div = out_div;
    plan->bit_div = bit_div;
    plan->pix_div = pix_div;
    plan->vco_hz = (uint32_t)vco;

    /* dsi_pll_calc_dec_frac: divider = fref * 2, dec_multiple = vco * 2^18 / divider. */
    divisor = (uint64_t)REF_CLK_HZ * 2u;
    dec_multiple = (uint64_t)plan->vco_hz << FRAC_BITS;
    dec_multiple /= divisor;
    plan->dec = (uint32_t)(dec_multiple >> FRAC_BITS);
    frac = dec_multiple & ((1ull << FRAC_BITS) - 1ull);
    plan->frac = (uint32_t)frac;
    plan->vco_recalc_hz = (uint32_t)((uint64_t)plan->dec * divisor +
                                     (divisor * frac) / (1ull << FRAC_BITS));

    plan->prop_gain = vco <= 1900000000ull ? 8u : (vco <= 3000000000ull ? 10u : 12u);
    plan->clock_inverters = vco < 1100000000ull ? 8u : 0u;

    /* Escape clock: the first divider in 1..16 that lands the escape clock in the 20..5 MHz window. */
    esc_div = 0;
    esc_mhz = 0;
    for (unsigned cand = 20; cand > 4; --cand) {
        unsigned d = (unsigned)div_round_up((long)(plan->byte_hz / 1000000u), (long)cand);
        if (d >= 1 && d <= 16) {
            esc_div = d;
            esc_mhz = cand;
            break;
        }
    }
    if (esc_div == 0) return Sdm845DsiLinkModeNotSupported;
    plan->esc_div = esc_div;
    plan->esc_mhz = esc_mhz;
    plan->esc_hz = plan->byte_hz / esc_div;

    plan->vreg_ctrl = SDM845_DSI_LINK_VREG_CTRL_LDO_400MV;
    /* One-based dividers packed into CMN_CLK_CFG0: bits 3:0 bit divider, bits 7:4 pixel divider. */
    plan->cmn_clk_cfg0 = ((pix_div & 0xfu) << 4) | (bit_div & 0xfu);
    /* pclk mux = bit clock (index 0), PLL source = internal (bits 3:2 = 0). */
    plan->cmn_clk_cfg1 = 0x0000;
    /* PLL_OUTDIV_RATE takes the divider as a power-of-two code, not the divider itself. */
    plan->pll_outdiv_rate = out_div == 1u ? 0u : (out_div == 2u ? 1u : (out_div == 4u ? 2u : 3u));

    calc_timing(plan->bit_hz, &plan->timing);
    return Sdm845DsiLinkSuccess;
}

static int needs_plan(const Sdm845DsiLinkResult *result)
{
    return result->plan.bit_hz != 0;
}

/* Poll a register until (value & mask) != 0. */
static Sdm845DsiLinkStatus wait_set(const Sdm845GccIo *io, size_t off, uint32_t mask, unsigned budget,
                                    unsigned delay_us, uint32_t *last, unsigned *polls)
{
    for (unsigned i = 0; i < budget; ++i) {
        if (rd(io, off, last)) return Sdm845DsiLinkIoError;
        ++*polls;
        if ((*last & mask) != 0) return Sdm845DsiLinkSuccess;
        if (io->wait_us(io->cookie, delay_us)) return Sdm845DsiLinkIoError;
    }
    return Sdm845DsiLinkTimeout;
}

/* dsi_pll_commit: the nine rate-dependent PLL registers. */
static Sdm845DsiLinkStatus pll_commit(const Sdm845GccIo *io, const Sdm845DsiLinkPlan *plan,
                                      unsigned *writes)
{
    static const struct {
        size_t offset;
        uint32_t value;
    } kRate[] = {
        {Sdm845DsiLinkPllCoreInputOverride, SDM845_DSI_LINK_PLL_CORE_INPUT},
        {Sdm845DsiLinkPllLockdetRate, SDM845_DSI_LINK_PLL_LOCKDET_RATE},
        {Sdm845DsiLinkPllLockDelay, SDM845_DSI_LINK_PLL_LOCK_DELAY},
        {Sdm845DsiLinkPllCmode, SDM845_DSI_LINK_PLL_CMODE},
    };

    /* dec and frac first: they are the pair the lock loop needs before the start bit. */
    if (wr(io, pll(Sdm845DsiLinkPllDecimalDiv), plan->dec)) return Sdm845DsiLinkIoError;
    if (wr(io, pll(Sdm845DsiLinkPllFracLow), plan->frac & 0xffu)) return Sdm845DsiLinkIoError;
    if (wr(io, pll(Sdm845DsiLinkPllFracMid), (plan->frac & 0xff00u) >> 8)) return Sdm845DsiLinkIoError;
    if (wr(io, pll(Sdm845DsiLinkPllFracHigh), (plan->frac & 0x30000u) >> 16)) return Sdm845DsiLinkIoError;
    for (unsigned i = 0; i < sizeof(kRate) / sizeof(kRate[0]); ++i) {
        if (wr(io, pll(kRate[i].offset), kRate[i].value)) return Sdm845DsiLinkIoError;
        *writes += 1;
    }
    if (wr(io, pll(Sdm845DsiLinkPllClockInverters), plan->clock_inverters)) return Sdm845DsiLinkIoError;
    *writes += 5;
    return Sdm845DsiLinkSuccess;
}

/* dsi_pll_config_hzindep_reg: the eighteen registers that do not depend on the rate. Note that
 * PLL_PROP_GAIN_RATE_1 is written as 0x08 here even though dsi_pll_calc_dec_frac computes a gain from the
 * VCO band (10 for this panel). That is what the driver does; the computed value is dead code. */
static Sdm845DsiLinkStatus pll_config_static(const Sdm845GccIo *io, unsigned *writes)
{
    static const struct {
        size_t offset;
        uint32_t value;
    } kStatic[] = {
        {Sdm845DsiLinkPllAnalogOne, SDM845_DSI_LINK_PLL_ANALOG_ONE},
        {Sdm845DsiLinkPllAnalogTwo, SDM845_DSI_LINK_PLL_ANALOG_TWO},
        {Sdm845DsiLinkPllAnalogThree, 0x00},
        {Sdm845DsiLinkPllDsmDivider, 0x00},
        {Sdm845DsiLinkPllFeedbackDivider, SDM845_DSI_LINK_PLL_FEEDBACK_DIVIDER},
        {Sdm845DsiLinkPllCalibration, SDM845_DSI_LINK_PLL_CALIBRATION},
        {Sdm845DsiLinkPllBandSelCalThree, SDM845_DSI_LINK_PLL_BAND_SEL_THREE},
        {Sdm845DsiLinkPllFreqDetectOne, SDM845_DSI_LINK_PLL_FREQ_DETECT_ONE},
        {Sdm845DsiLinkPllOutdiv, 0x00},
        {Sdm845DsiLinkPllCoreOverride, 0x00},
        {Sdm845DsiLinkPllDigitalTimersTwo, SDM845_DSI_LINK_PLL_DIGITAL_TIMERS},
        {Sdm845DsiLinkPllPropGainRate, SDM845_DSI_LINK_PLL_PROP_GAIN},
        {Sdm845DsiLinkPllBandSetRate, SDM845_DSI_LINK_PLL_BAND_SET_RATE},
        {Sdm845DsiLinkPllIntGainIfiltBand, SDM845_DSI_LINK_PLL_INT_GAIN},
        {Sdm845DsiLinkPllFlIntGainPfiltBand, SDM845_DSI_LINK_PLL_FL_INT_GAIN},
        {Sdm845DsiLinkPllLockOverride, SDM845_DSI_LINK_PLL_LOCK_OVERRIDE},
        {Sdm845DsiLinkPllPfilt, SDM845_DSI_LINK_PLL_PFILT},
        {Sdm845DsiLinkPllIfilt, SDM845_DSI_LINK_PLL_IFILT},
    };

    for (unsigned i = 0; i < sizeof(kStatic) / sizeof(kStatic[0]); ++i) {
        if (wr(io, pll(kStatic[i].offset), kStatic[i].value)) return Sdm845DsiLinkIoError;
    }
    *writes += (unsigned)(sizeof(kStatic) / sizeof(kStatic[0]));
    return Sdm845DsiLinkSuccess;
}

/* dsi_phy_hw_v3_0_lane_settings, including the LP/CD receiver enable on physical lane 0 and the I/O
 * freeze toggle on lane 3. The SDM845 PHY does not set DSI_PHY_10NM_QUIRK_OLD_TIMINGS, so tx_dctrl[3]
 * stays 0x04 and the freeze toggle runs. */
static Sdm845DsiLinkStatus lane_settings(const Sdm845GccIo *io, unsigned *writes)
{
    static const uint32_t kTxDctrl[SDM845_DSI_LINK_LANE_COUNT] = {0x00, 0x00, 0x00, 0x04, 0x01};

    for (unsigned i = 0; i < SDM845_DSI_LINK_LANE_COUNT; ++i) {
        if (wr(io, lane(i, Sdm845DsiLinkLnLptxStrCtrl), 0x55)) return Sdm845DsiLinkIoError;
        if (wr(io, lane(i, Sdm845DsiLinkLnLprxCtrl), 0x0)) return Sdm845DsiLinkIoError;
        if (wr(io, lane(i, Sdm845DsiLinkLnPinSwap), 0x0)) return Sdm845DsiLinkIoError;
        if (wr(io, lane(i, Sdm845DsiLinkLnHstxStrCtrl), 0x88)) return Sdm845DsiLinkIoError;
    }
    *writes += SDM845_DSI_LINK_LANE_COUNT * 4u;

    /* Only physical lane 0 gets LPRX/CDRX, and only after every lane was cleared. */
    if (wr(io, lane(0, Sdm845DsiLinkLnLprxCtrl), 0x3)) return Sdm845DsiLinkIoError;
    *writes += 1;

    for (unsigned i = 0; i < SDM845_DSI_LINK_LANE_COUNT; ++i) {
        if (wr(io, lane(i, Sdm845DsiLinkLnCfg0), 0x0)) return Sdm845DsiLinkIoError;
        if (wr(io, lane(i, Sdm845DsiLinkLnCfg1), 0x0)) return Sdm845DsiLinkIoError;
        if (wr(io, lane(i, Sdm845DsiLinkLnCfg2), 0x0)) return Sdm845DsiLinkIoError;
        if (wr(io, lane(i, Sdm845DsiLinkLnCfg3), i == 4 ? 0x80u : 0x0u)) return Sdm845DsiLinkIoError;
        if (wr(io, lane(i, Sdm845DsiLinkLnOffsetTopCtrl), 0x0)) return Sdm845DsiLinkIoError;
        if (wr(io, lane(i, Sdm845DsiLinkLnOffsetBotCtrl), 0x0)) return Sdm845DsiLinkIoError;
        if (wr(io, lane(i, Sdm845DsiLinkLnTxDctrl), kTxDctrl[i])) return Sdm845DsiLinkIoError;
    }
    *writes += SDM845_DSI_LINK_LANE_COUNT * 7u;

    /* Release the I/O freeze on lane 3: toggle bit 0. */
    if (wr(io, lane(3, Sdm845DsiLinkLnTxDctrl), 0x05)) return Sdm845DsiLinkIoError;
    if (wr(io, lane(3, Sdm845DsiLinkLnTxDctrl), 0x04)) return Sdm845DsiLinkIoError;
    *writes += 2;
    return Sdm845DsiLinkSuccess;
}

static Sdm845DsiLinkStatus enable_phy(const Sdm845GccIo *io, const Sdm845DsiLinkPlan *plan,
                                      Sdm845DsiLinkResult *result)
{
    const Sdm845DsiLinkTiming *t = &plan->timing;
    uint32_t data = 0;
    Sdm845DsiLinkStatus status;

    /* REFGEN must be up before anything else is touched; without it every lane write is lost. */
    status = wait_set(io, cmn(Sdm845DsiLinkCmnPhyStatus), 0x1u, SDM845_DSI_LINK_REFGEN_POLLS,
                      SDM845_DSI_LINK_REFGEN_DELAY_US, &result->phy_status, &result->polls);
    result->refgen_polls = result->polls;
    if (status != Sdm845DsiLinkSuccess) return status;
    result->refgen_ready = 1;

    /* De-assert the digital and PLL power-down, and hold the PLL in reset while the PHY comes up. */
    if (wr(io, cmn(Sdm845DsiLinkCmnCtrl0), SDM845_DSI_LINK_CTRL0_REFGEN_BIAS)) return Sdm845DsiLinkIoError;
    if (wr(io, cmn(Sdm845DsiLinkCmnPllCntrl), 0x00)) return Sdm845DsiLinkIoError;
    if (wr(io, cmn(Sdm845DsiLinkCmnRbufCtrl), 0x00)) return Sdm845DsiLinkIoError;
    if (wr(io, cmn(Sdm845DsiLinkCmnGlblCtrl), SDM845_DSI_LINK_GLBL_CTRL_MS1)) return Sdm845DsiLinkIoError;
    if (wr(io, cmn(Sdm845DsiLinkCmnVregCtrl), plan->vreg_ctrl)) return Sdm845DsiLinkIoError;
    if (wr(io, cmn(Sdm845DsiLinkCmnLaneCfg0), SDM845_DSI_LINK_LANE_CFG0)) return Sdm845DsiLinkIoError;
    if (wr(io, cmn(Sdm845DsiLinkCmnLaneCfg1), SDM845_DSI_LINK_LANE_CFG1)) return Sdm845DsiLinkIoError;
    result->writes += 7;

    /* The twelve timing registers, in the order the driver writes them: halfbyte, clk_zero, clk_prepare,
     * clk_trail, hs_exit, hs_zero, hs_prepare, hs_trail, hs_rqst, ta_go|ta_sure<<3, ta_get, 0. */
    {
        uint32_t values[12];
        values[0] = t->hs_halfbyte_en;
        values[1] = t->clk_zero;
        values[2] = t->clk_prepare;
        values[3] = t->clk_trail;
        values[4] = t->hs_exit;
        values[5] = t->hs_zero;
        values[6] = t->hs_prepare;
        values[7] = t->hs_trail;
        values[8] = t->hs_rqst;
        values[9] = t->ta_go | (t->ta_sure << 3);
        values[10] = t->ta_get;
        values[11] = 0x00;
        for (unsigned i = 0; i < 12; ++i) {
            if (wr(io, cmn((size_t)Sdm845DsiLinkCmnTimingCtrl0 + 4u * i), values[i])) {
                return Sdm845DsiLinkIoError;
            }
        }
        result->writes += 12;
    }

    /* Remove power down from all blocks, then power the lanes: read-modify-write, because 0x7f already
     * carries the PLL bias bit this function set above. */
    if (wr(io, cmn(Sdm845DsiLinkCmnCtrl0), SDM845_DSI_LINK_CTRL0_ALL_ON)) return Sdm845DsiLinkIoError;
    if (rd(io, cmn(Sdm845DsiLinkCmnCtrl0), &data)) return Sdm845DsiLinkIoError;
    data |= SDM845_DSI_LINK_CTRL0_LANE_MASK;
    if (wr(io, cmn(Sdm845DsiLinkCmnCtrl0), data)) return Sdm845DsiLinkIoError;
    if (wr(io, cmn(Sdm845DsiLinkCmnLaneCtrl0), SDM845_DSI_LINK_LANE_CTRL0_ALL)) return Sdm845DsiLinkIoError;
    result->writes += 3;
    result->lanes_powered = 1;

    /* Full-rate mode. */
    if (wr(io, cmn(Sdm845DsiLinkCmnCtrl2), SDM845_DSI_LINK_CTRL2_FULL_RATE)) return Sdm845DsiLinkIoError;
    result->writes += 1;

    /* dsi_10nm_set_usecase: a whole-register write of CMN_CLK_CFG1. For a standalone PHY (DSI0 here is
     * not bonded) the value is 0x0000, which clears the global-clock bit. That is why StartPll has to run
     * after this function and re-enable the global clock. */
    if (wr(io, cmn(Sdm845DsiLinkCmnClkCfg1), plan->cmn_clk_cfg1)) return Sdm845DsiLinkIoError;
    result->writes += 1;

    status = lane_settings(io, &result->writes);
    if (status != Sdm845DsiLinkSuccess) return status;
    result->lanes_configured = 1;

    if (io->barrier(io->cookie)) return Sdm845DsiLinkIoError;
    result->phy_enabled = 1;
    return Sdm845DsiLinkSuccess;
}

static Sdm845DsiLinkStatus start_pll(const Sdm845GccIo *io, const Sdm845DsiLinkPlan *plan,
                                     Sdm845DsiLinkResult *result)
{
    uint32_t data = 0;
    Sdm845DsiLinkStatus status;

    /* dsi_pll_enable_pll_bias: set BIT(5) of CMN_CTRL_0, then mux the PLL onto its bias. */
    if (rd(io, cmn(Sdm845DsiLinkCmnCtrl0), &data)) return Sdm845DsiLinkIoError;
    if (wr(io, cmn(Sdm845DsiLinkCmnCtrl0), data | 0x20u)) return Sdm845DsiLinkIoError;
    if (wr(io, pll(Sdm845DsiLinkPllSystemMuxes), SDM845_DSI_LINK_PLL_SYSTEM_MUXES_ON)) {
        return Sdm845DsiLinkIoError;
    }
    result->writes += 2;
    if (io->wait_us(io->cookie, SDM845_DSI_LINK_BIAS_DELAY_US)) return Sdm845DsiLinkIoError;
    result->pll_bias_on = 1;

    /* vco_set_rate: commit, then the rate-independent registers, then a write barrier. */
    status = pll_commit(io, plan, &result->writes);
    if (status != Sdm845DsiLinkSuccess) return status;
    status = pll_config_static(io, &result->writes);
    if (status != Sdm845DsiLinkSuccess) return status;
    /* SSC stays disabled (enable_ssc = false in dsi_pll_setup_config), so the SSC block is not written. */
    if (io->barrier(io->cookie)) return Sdm845DsiLinkIoError;

    /* The output divider and the two one-based dividers. In the driver these are clock-framework objects
     * (PLL_OUTDIV_RATE is pll_out_div, CMN_CLK_CFG0 holds pll_bit and the pixel divider) programmed when
     * the byte clock rate is set. There is no clock framework here, so the module writes them itself, and
     * it must do so before the PLL is started: the dividers gate the output that the lock loop drives. */
    if (wr(io, pll(Sdm845DsiLinkPllOutdivRate), plan->pll_outdiv_rate)) return Sdm845DsiLinkIoError;
    if (wr(io, cmn(Sdm845DsiLinkCmnClkCfg0), plan->cmn_clk_cfg0)) return Sdm845DsiLinkIoError;
    result->writes += 2;

    /* Start, then wait for the lock bit. */
    if (wr(io, cmn(Sdm845DsiLinkCmnPllCntrl), 0x01)) return Sdm845DsiLinkIoError;
    result->writes += 1;
    if (io->barrier(io->cookie)) return Sdm845DsiLinkIoError;
    status = wait_set(io, pll(Sdm845DsiLinkPllCommonStatusOne), 0x1u, SDM845_DSI_LINK_LOCK_POLLS,
                      SDM845_DSI_LINK_LOCK_DELAY_US, &result->pll_status, &result->polls);
    result->lock_polls = result->polls - result->refgen_polls;
    if (status != Sdm845DsiLinkSuccess) return status;
    result->pll_locked = 1;

    /* Global clock on, then the resync FIFO. The PHY step cleared both on purpose. */
    if (rd(io, cmn(Sdm845DsiLinkCmnClkCfg1), &data)) return Sdm845DsiLinkIoError;
    data |= SDM845_DSI_LINK_CLK_CFG1_GLOBAL;
    if (wr(io, cmn(Sdm845DsiLinkCmnClkCfg1), data)) return Sdm845DsiLinkIoError;
    if (wr(io, cmn(Sdm845DsiLinkCmnRbufCtrl), 0x01)) return Sdm845DsiLinkIoError;
    result->writes += 2;
    result->global_clk_on = 1;
    result->resync_fifo_on = 1;
    return Sdm845DsiLinkSuccess;
}

Sdm845DsiLinkStatus Sdm845DsiLinkEnablePhy(const Sdm845DsiLinkIo *io, const Sdm845DsiLinkMode *mode,
                                           Sdm845DsiLinkResult *result)
{
    Sdm845DsiLinkStatus status;
    if (!valid_io(io) || !result || !mode) return Sdm845DsiLinkArgument;
    status = Sdm845DsiLinkComputePlan(mode, &result->plan);
    if (status != Sdm845DsiLinkSuccess) return status;
    return enable_phy(io->phy, &result->plan, result);
}

Sdm845DsiLinkStatus Sdm845DsiLinkStartPll(const Sdm845DsiLinkIo *io, const Sdm845DsiLinkMode *mode,
                                          Sdm845DsiLinkResult *result)
{
    Sdm845DsiLinkStatus status;
    if (!valid_io(io) || !result || !mode) return Sdm845DsiLinkArgument;
    if (!needs_plan(result)) {
        status = Sdm845DsiLinkComputePlan(mode, &result->plan);
        if (status != Sdm845DsiLinkSuccess) return status;
    }
    return start_pll(io->phy, &result->plan, result);
}

Sdm845DsiLinkStatus Sdm845DsiLinkEnable(const Sdm845DsiLinkIo *io, const Sdm845DsiLinkMode *mode,
                                        Sdm845DsiLinkResult *result)
{
    Sdm845DsiLinkStatus status;
    uint32_t data = 0;

    if (!valid_io(io) || !result || !mode) return Sdm845DsiLinkArgument;
    status = Sdm845DsiLinkComputePlan(mode, &result->plan);
    if (status != Sdm845DsiLinkSuccess) return status;

    status = enable_phy(io->phy, &result->plan, result);
    if (status != Sdm845DsiLinkSuccess) return status;
    status = start_pll(io->phy, &result->plan, result);
    if (status != Sdm845DsiLinkSuccess) return status;

    /* Read back the three bits that mean "the link is live". A write that did not take is a
     * StateMismatch, not a warning: a framebuffer handed to a stopped link shows nothing and the caller
     * would blame the panel. */
    if (rd(io->phy, cmn(Sdm845DsiLinkCmnClkCfg1), &data)) return Sdm845DsiLinkIoError;
    result->cmn_clk_cfg1 = data;
    if ((data & SDM845_DSI_LINK_CLK_CFG1_GLOBAL) == 0) return Sdm845DsiLinkStateMismatch;
    if (rd(io->phy, cmn(Sdm845DsiLinkCmnPllCntrl), &data)) return Sdm845DsiLinkIoError;
    result->pll_cntrl = data;
    if ((data & 0x1u) == 0) return Sdm845DsiLinkStateMismatch;
    if (rd(io->phy, pll(Sdm845DsiLinkPllCommonStatusOne), &data)) return Sdm845DsiLinkIoError;
    result->pll_status = data;
    if ((data & 0x1u) == 0) return Sdm845DsiLinkStateMismatch;
    if (rd(io->phy, cmn(Sdm845DsiLinkCmnCtrl0), &data)) return Sdm845DsiLinkIoError;
    result->cmn_ctrl0 = data;
    if (rd(io->phy, cmn(Sdm845DsiLinkCmnClkCfg0), &data)) return Sdm845DsiLinkIoError;
    result->cmn_clk_cfg0 = data;
    if (data != result->plan.cmn_clk_cfg0) return Sdm845DsiLinkStateMismatch;

    result->all_on = result->refgen_ready && result->phy_enabled && result->lanes_powered &&
                     result->lanes_configured && result->pll_bias_on && result->pll_locked &&
                     result->global_clk_on && result->resync_fifo_on;
    return result->all_on ? Sdm845DsiLinkSuccess : Sdm845DsiLinkStateMismatch;
}

Sdm845DsiLinkStatus Sdm845DsiLinkDisable(const Sdm845DsiLinkIo *io, Sdm845DsiLinkResult *result)
{
    const Sdm845GccIo *phy;
    uint32_t data = 0;

    if (!valid_io(io) || !result) return Sdm845DsiLinkArgument;
    phy = io->phy;

    /* Global clock off first: leaving it running while the PLL stops produces a glitched byte clock. */
    if (rd(phy, cmn(Sdm845DsiLinkCmnClkCfg1), &data)) return Sdm845DsiLinkIoError;
    if (wr(phy, cmn(Sdm845DsiLinkCmnClkCfg1), data & ~SDM845_DSI_LINK_CLK_CFG1_GLOBAL)) {
        return Sdm845DsiLinkIoError;
    }
    if (wr(phy, cmn(Sdm845DsiLinkCmnPllCntrl), 0x00)) return Sdm845DsiLinkIoError;
    if (wr(phy, cmn(Sdm845DsiLinkCmnRbufCtrl), 0x00)) return Sdm845DsiLinkIoError;
    if (wr(phy, pll(Sdm845DsiLinkPllSystemMuxes), 0x00)) return Sdm845DsiLinkIoError;
    if (rd(phy, cmn(Sdm845DsiLinkCmnCtrl0), &data)) return Sdm845DsiLinkIoError;
    if (wr(phy, cmn(Sdm845DsiLinkCmnCtrl0), data & ~0x20u)) return Sdm845DsiLinkIoError;
    if (phy->wait_us(phy->cookie, SDM845_DSI_LINK_BIAS_DELAY_US)) return Sdm845DsiLinkIoError;

    /* PHY side: drop LP/CDRX on lane 0, then the lanes and the block itself. */
    if (wr(phy, lane(0, Sdm845DsiLinkLnLprxCtrl), 0x0)) return Sdm845DsiLinkIoError;
    if (rd(phy, cmn(Sdm845DsiLinkCmnCtrl0), &data)) return Sdm845DsiLinkIoError;
    if (wr(phy, cmn(Sdm845DsiLinkCmnCtrl0), data & ~SDM845_DSI_LINK_CTRL0_LANE_MASK)) {
        return Sdm845DsiLinkIoError;
    }
    if (wr(phy, cmn(Sdm845DsiLinkCmnLaneCtrl0), 0x00)) return Sdm845DsiLinkIoError;
    if (wr(phy, cmn(Sdm845DsiLinkCmnCtrl0), 0x00)) return Sdm845DsiLinkIoError;
    if (phy->barrier(phy->cookie)) return Sdm845DsiLinkIoError;

    result->pll_locked = 0;
    result->global_clk_on = 0;
    result->resync_fifo_on = 0;
    result->pll_bias_on = 0;
    result->lanes_powered = 0;
    result->phy_enabled = 0;
    result->all_on = 0;
    return Sdm845DsiLinkSuccess;
}
