/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 DSI0 link bring-up -- the 10nm PHY and its PLL, the last clock gate before a framebuffer.
 *
 * ARCHIVES.md gates component:GopFramebuffer on a lit panel. Two of the three pieces are in place: the
 * panel powers on (Sdm845PanelPower) and the display clocks are voted (Sdm845Dispcc). What is missing
 * is the DSI link itself -- the byte/pixel clock source the panel's command stream rides on. That
 * source is the DSI0 PLL inside the 10nm PHY, and nothing in this port programs it.
 *
 * The register semantics come from Linux v6.6:
 *   drivers/gpu/drm/msm/dsi/phy/dsi_phy_10nm.c   (the PLL and PHY sequences)
 *   drivers/gpu/drm/msm/dsi/dsi_phy_10nm.xml.h   (every offset below)
 *   drivers/gpu/drm/msm/dsi/phy/dsi_phy.c        (msm_dsi_dphy_timing_calc_v3)
 *   drivers/gpu/drm/msm/dsi/dsi_host.c           (the pixel/byte/bit/escape clock derivation)
 *   drivers/gpu/drm/msm/dsi/dsi_cfg.c            (dsi_phy_10nm_cfgs, sdm845_dsi_cfg)
 *
 * ONE WINDOW, THREE SUB-BLOCKS. Upstream splits the PHY into three reg ranges:
 *   "dsi_phy"       0x0ae94400 + 0x200   CMN registers
 *   "dsi_phy_lane"  0x0ae94600 + 0x280   five lane windows of 0x80
 *   "dsi_pll"       0x0ae94a00 + 0x1e0   the PLL
 * The board device tree (and the SoC dtsi before it) describes dsi0_phy as one window,
 * <0x0ae94400 0x7c0>, so this module takes one callback table and addresses everything relative to
 * that window: CMN at +0x000, lanes at +0x200, PLL at +0x600. The highest PLL register written is
 * COMMON_STATUS_ONE at +0x1a0, i.e. window offset 0x7a0, inside 0x7c0.
 *
 * That overlap is the trap this file exists to avoid: CMN_CTRL_0 and the PLL's SYSTEM_MUXES are BOTH
 * at offset 0x24 in their own sub-block, and CMN_PLL_CNTRL is at 0x38 while the PLL's own control
 * registers start at 0x00. A port that keeps one flat offset table writes the PLL's bias mux over the
 * PHY's lane power-down bits and then reports success. cmn()/lane()/pll() below make the sub-block
 * part of the address, and the host test distinguishes registers by absolute window offset.
 *
 * THE RUNTIME ORDER IS THE REVERSE OF THE FILE ORDER. Reading dsi_phy_10nm.c top to bottom suggests
 * "start the PLL, then enable the PHY". The actual first-enable order in Linux is the other way round,
 * because the two halves are driven by different subsystems:
 *   1. msm_dsi_manager_enable -> dsi_mgr_phy_enable -> msm_dsi_host_reset_phy ->
 *      msm_dsi_phy_enable -> dsi_10nm_phy_enable. That function polls REFGEN, powers the lanes, writes
 *      the twelve timing registers, calls dsi_10nm_set_usecase -- which writes CMN_CLK_CFG1 as a WHOLE
 *      register, clearing the global-clock bit -- and programs the five lanes. It also asserts the PLL
 *      core reset (CMN_PLL_CNTRL = 0).
 *   2. Later, when the DSI host enables its clocks, the clock framework prepares the PLL, which runs
 *      dsi_pll_10nm_vco_prepare: bias on, dec/frac commit, the 18 static PLL registers, start, poll
 *      lock, global clock on, resync FIFO on.
 * So Sdm845DsiLinkEnablePhy() runs first and Sdm845DsiLinkStartPll() second. A port that follows the
 * source order leaves the PLL core held in reset by the PHY step and the global clock cleared by
 * set_usecase, and the link then reports "PHY enabled" with a dead byte clock.
 *
 * WHAT THIS MODULE DELIBERATELY DOES NOT DO: program disp_cc_mdss_pclk0_clk_src. Upstream drives that
 * RCG through clk_rcg_pixel_ops, whose pixel_table is {{1,2},{1,3},{3,16}} and whose set_rate accepts a
 * parent only within 100 kHz of rate*den/num. Fed from the PHY's 174.359 MHz dsiclk it would need a 1:1
 * entry, which the table does not have, so the RCG cannot produce the panel's pixel clock that way. The
 * pixel clock comes from the PHY divider instead (CMN_CLK_CFG0 bits 7:4), and the DISPCC pclk0 branch is
 * left to be enabled as a pass-through. Recorded here so a later reader does not "fix" the omission.
 *
 * The vendor's pre-computed `qcom,mdss-dsi-panel-phy-timings` blob in the DTBO (0x00230909 0x26240909
 * 0x06030400) does NOT match what msm_dsi_dphy_timing_calc_v3 derives from the bit rate (the driver
 * recomputes and ignores the blob). The module follows the driver; the blob is a hint only. */
#ifndef SDM845_DSI_LINK_H
#define SDM845_DSI_LINK_H
#include <stddef.h>
#include <stdint.h>
#include "Sdm845Gcc.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Sub-block bases inside the single 0x0ae94400 + 0x7c0 window. */
enum {
    Sdm845DsiLinkCmnBase = 0x000,
    Sdm845DsiLinkLaneBase = 0x200,
    Sdm845DsiLinkPllBase = 0x600,
};

/* CMN register offsets (relative to CMN base). */
enum {
    Sdm845DsiLinkCmnClkCfg0 = 0x10,
    Sdm845DsiLinkCmnClkCfg1 = 0x14,
    Sdm845DsiLinkCmnGlblCtrl = 0x18,
    Sdm845DsiLinkCmnRbufCtrl = 0x1c,
    Sdm845DsiLinkCmnVregCtrl = 0x20,
    Sdm845DsiLinkCmnCtrl0 = 0x24,
    Sdm845DsiLinkCmnCtrl2 = 0x2c,
    Sdm845DsiLinkCmnLaneCfg0 = 0x30,
    Sdm845DsiLinkCmnLaneCfg1 = 0x34,
    Sdm845DsiLinkCmnPllCntrl = 0x38,
    Sdm845DsiLinkCmnLaneCtrl0 = 0x98,
    Sdm845DsiLinkCmnTimingCtrl0 = 0xac, /* .. 0xd8, twelve registers */
    Sdm845DsiLinkCmnTimingCtrl11 = 0xd8,
    Sdm845DsiLinkCmnPhyStatus = 0xec,
};

/* Lane register offsets (relative to lane i's own 0x80 window). */
enum {
    Sdm845DsiLinkLnCfg0 = 0x00,
    Sdm845DsiLinkLnCfg1 = 0x04,
    Sdm845DsiLinkLnCfg2 = 0x08,
    Sdm845DsiLinkLnCfg3 = 0x0c,
    Sdm845DsiLinkLnPinSwap = 0x14,
    Sdm845DsiLinkLnHstxStrCtrl = 0x18,
    Sdm845DsiLinkLnOffsetTopCtrl = 0x1c,
    Sdm845DsiLinkLnOffsetBotCtrl = 0x20,
    Sdm845DsiLinkLnLptxStrCtrl = 0x24,
    Sdm845DsiLinkLnLprxCtrl = 0x28,
    Sdm845DsiLinkLnTxDctrl = 0x2c,
};

/* PLL register offsets (relative to PLL base). */
enum {
    Sdm845DsiLinkPllAnalogOne = 0x00,
    Sdm845DsiLinkPllAnalogTwo = 0x04,
    Sdm845DsiLinkPllAnalogThree = 0x10,
    Sdm845DsiLinkPllDsmDivider = 0x1c,
    Sdm845DsiLinkPllFeedbackDivider = 0x20,
    Sdm845DsiLinkPllSystemMuxes = 0x24,
    Sdm845DsiLinkPllCmode = 0x2c,
    Sdm845DsiLinkPllCalibration = 0x30,
    Sdm845DsiLinkPllBandSelCalThree = 0x54,
    Sdm845DsiLinkPllFreqDetectOne = 0x64,
    Sdm845DsiLinkPllPfilt = 0x7c,
    Sdm845DsiLinkPllIfilt = 0x80,
    Sdm845DsiLinkPllOutdiv = 0x94,
    Sdm845DsiLinkPllCoreOverride = 0xa4,
    Sdm845DsiLinkPllCoreInputOverride = 0xa8,
    Sdm845DsiLinkPllDigitalTimersTwo = 0xb4,
    Sdm845DsiLinkPllDecimalDiv = 0xcc,
    Sdm845DsiLinkPllFracLow = 0xd0,
    Sdm845DsiLinkPllFracMid = 0xd4,
    Sdm845DsiLinkPllFracHigh = 0xd8,
    Sdm845DsiLinkPllOutdivRate = 0x140,
    Sdm845DsiLinkPllLockdetRate = 0x144,
    Sdm845DsiLinkPllPropGainRate = 0x14c,
    Sdm845DsiLinkPllBandSetRate = 0x154,
    Sdm845DsiLinkPllIntGainIfiltBand = 0x15c,
    Sdm845DsiLinkPllFlIntGainPfiltBand = 0x164,
    Sdm845DsiLinkPllLockOverride = 0x180,
    Sdm845DsiLinkPllLockDelay = 0x184,
    Sdm845DsiLinkPllClockInverters = 0x18c,
    Sdm845DsiLinkPllCommonStatusOne = 0x1a0,
};

#define SDM845_DSI_LINK_LANE_COUNT 5u

#define SDM845_DSI_LINK_REFGEN_POLLS      200u
#define SDM845_DSI_LINK_REFGEN_DELAY_US   5u
#define SDM845_DSI_LINK_LOCK_POLLS        50u
#define SDM845_DSI_LINK_LOCK_DELAY_US     100u
#define SDM845_DSI_LINK_BIAS_DELAY_US     1u  /* the reference asks for 250 ns; 1 us is the floor here */

/* PLL field values that are constants in the driver, restated so the test can pin them. */
#define SDM845_DSI_LINK_PLL_FEEDBACK_DIVIDER 0x4e
#define SDM845_DSI_LINK_PLL_ANALOG_ONE       0x80
#define SDM845_DSI_LINK_PLL_ANALOG_TWO       0x03
#define SDM845_DSI_LINK_PLL_CALIBRATION      0x40
#define SDM845_DSI_LINK_PLL_BAND_SEL_THREE   0xba
#define SDM845_DSI_LINK_PLL_FREQ_DETECT_ONE  0x0c
#define SDM845_DSI_LINK_PLL_PFILT            0x29
#define SDM845_DSI_LINK_PLL_IFILT            0x3f
#define SDM845_DSI_LINK_PLL_DIGITAL_TIMERS   0x08
#define SDM845_DSI_LINK_PLL_PROP_GAIN        0x08
#define SDM845_DSI_LINK_PLL_BAND_SET_RATE    0xc0
#define SDM845_DSI_LINK_PLL_INT_GAIN         0xfa
#define SDM845_DSI_LINK_PLL_FL_INT_GAIN      0x4c
#define SDM845_DSI_LINK_PLL_LOCK_OVERRIDE    0x80
#define SDM845_DSI_LINK_PLL_LOCK_DELAY       0x06
#define SDM845_DSI_LINK_PLL_LOCKDET_RATE     64
#define SDM845_DSI_LINK_PLL_CORE_INPUT       0x12
#define SDM845_DSI_LINK_PLL_CMODE            0x10
#define SDM845_DSI_LINK_PLL_SYSTEM_MUXES_ON  0xc0

#define SDM845_DSI_LINK_VREG_CTRL_LDO_400MV  0x59  /* 0x58 | (level = 1) */
#define SDM845_DSI_LINK_CTRL0_REFGEN_BIAS    0x60  /* BIT(6) de-assert power down | BIT(5) PLL bias */
#define SDM845_DSI_LINK_CTRL0_ALL_ON         0x7f
#define SDM845_DSI_LINK_CTRL0_LANE_MASK      0x1f
#define SDM845_DSI_LINK_GLBL_CTRL_MS1        0x10
#define SDM845_DSI_LINK_LANE_CFG0            0x21
#define SDM845_DSI_LINK_LANE_CFG1            0x84
#define SDM845_DSI_LINK_LANE_CTRL0_ALL       0x1f
#define SDM845_DSI_LINK_CTRL2_FULL_RATE      0x40
#define SDM845_DSI_LINK_CLK_CFG1_GLOBAL      0x20  /* BIT(5) */

/* The panel mode this module derives the link clock from. Values come from the board device tree
 * (1080x2280, porches 112/36/16 and 36/12/8, 60 Hz, 24 bpp, four lanes). */
typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t hfp;
    uint32_t hbp;
    uint32_t hpw;
    uint32_t vfp;
    uint32_t vbp;
    uint32_t vpw;
    uint32_t fps;
    uint32_t bpp;
    uint32_t lanes;
} Sdm845DsiLinkMode;

typedef struct {
    unsigned clk_prepare;
    unsigned clk_zero;
    unsigned clk_trail;
    unsigned hs_prepare;
    unsigned hs_zero;
    unsigned hs_trail;
    unsigned hs_rqst;
    unsigned hs_exit;
    unsigned ta_go;
    unsigned ta_sure;
    unsigned ta_get;
    unsigned clk_post;
    unsigned clk_pre;
    unsigned clk_pre_inc_by_2;
    unsigned hs_halfbyte_en;
    unsigned hs_halfbyte_en_ckln;
    unsigned byte_intf_clk_div_2;
    unsigned ui;     /* unit interval in picoseconds, for the record */
    unsigned ui_x8;
} Sdm845DsiLinkTiming;

typedef struct {
    uint32_t htotal;
    uint32_t vtotal;
    uint32_t pclk_hz;
    uint32_t byte_hz;
    uint32_t bit_hz;
    uint32_t vco_hz;
    uint32_t vco_recalc_hz;  /* what the dec/frac pair actually produces */
    uint32_t esc_hz;
    unsigned out_div;
    unsigned bit_div;
    unsigned pix_div;
    unsigned esc_div;
    unsigned esc_mhz;
    uint32_t dec;
    uint32_t frac;
    unsigned prop_gain;
    unsigned clock_inverters;
    uint32_t vreg_ctrl;
    uint32_t cmn_clk_cfg0;
    uint32_t cmn_clk_cfg1;
    uint32_t pll_outdiv_rate;
    Sdm845DsiLinkTiming timing;
} Sdm845DsiLinkPlan;

typedef enum {
    Sdm845DsiLinkSuccess,
    Sdm845DsiLinkArgument,
    Sdm845DsiLinkIoError,
    Sdm845DsiLinkTimeout,
    Sdm845DsiLinkStateMismatch,
    Sdm845DsiLinkModeNotSupported
} Sdm845DsiLinkStatus;

/* One callback table: the PHY window holds the CMN, lane and PLL sub-blocks. */
typedef struct {
    const Sdm845GccIo *phy;
} Sdm845DsiLinkIo;

typedef struct {
    Sdm845DsiLinkPlan plan;
    unsigned writes;
    unsigned polls;
    unsigned refgen_polls;
    unsigned lock_polls;
    uint32_t phy_status;
    uint32_t pll_status;
    uint32_t cmn_ctrl0;
    uint32_t cmn_clk_cfg0;
    uint32_t cmn_clk_cfg1;
    uint32_t pll_cntrl;
    unsigned refgen_ready : 1;
    unsigned phy_enabled : 1;
    unsigned lanes_powered : 1;
    unsigned lanes_configured : 1;
    unsigned pll_bias_on : 1;
    unsigned pll_locked : 1;
    unsigned global_clk_on : 1;
    unsigned resync_fifo_on : 1;
    unsigned all_on : 1;
} Sdm845DsiLinkResult;

/* Pure arithmetic: porches -> pixel/byte/bit/VCO rates, the dec/frac pair, the divider fields and the
 * twelve D-PHY timing registers. No I/O, so the numbers can be checked against an independent model. */
Sdm845DsiLinkStatus Sdm845DsiLinkComputePlan(const Sdm845DsiLinkMode *mode, Sdm845DsiLinkPlan *plan);

/* Step 1: poll REFGEN, power the PHY, write the twelve timing registers, select the use case and program
 * the five lanes. Asserts the PLL core reset and leaves the PLL stopped, exactly as the driver does. */
Sdm845DsiLinkStatus Sdm845DsiLinkEnablePhy(const Sdm845DsiLinkIo *io, const Sdm845DsiLinkMode *mode,
                                           Sdm845DsiLinkResult *result);

/* Step 2: bias on, commit dec/frac and the static PLL registers, start, poll lock, global clock on,
 * resync FIFO on. Requires the PHY to have been enabled first. */
Sdm845DsiLinkStatus Sdm845DsiLinkStartPll(const Sdm845DsiLinkIo *io, const Sdm845DsiLinkMode *mode,
                                          Sdm845DsiLinkResult *result);

/* Both steps in the order the hardware needs them, then a read-back that the global clock and the PLL
 * start bit are still set. */
Sdm845DsiLinkStatus Sdm845DsiLinkEnable(const Sdm845DsiLinkIo *io, const Sdm845DsiLinkMode *mode,
                                        Sdm845DsiLinkResult *result);

/* The reverse: global clock off, PLL stop, resync FIFO off, bias off, then the PHY lane power-down. */
Sdm845DsiLinkStatus Sdm845DsiLinkDisable(const Sdm845DsiLinkIo *io, Sdm845DsiLinkResult *result);

#ifdef __cplusplus
}
#endif
#endif
