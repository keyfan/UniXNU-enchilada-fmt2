/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 panel power sequencing -- the rails and the reset pulse the DSI panel needs.
 *
 * The board device tree already describes the panel (timings, the two command blobs, the three DSI
 * pins) and `Sdm845Dispcc.c` votes the display clocks, but nothing turns the panel on. That is the
 * last board-side precondition `ARCHIVES.md` names before `component:GopFramebuffer` can be added,
 * and it is board policy, not a component: the pins and the rail voltage are properties of this
 * phone, not of SDM845.
 *
 * Measured values, all from the active overlay entry (`androidboot.dtbo_idx=9`, entry 9 of the
 * `dtbo_a` table) rather than from a datasheet:
 *   - The panel's `qcom,panel-supply-entries` phandle resolves to `dsi_panel_pwr_supply_no_labibb_2`,
 *     which declares exactly one entry: `vddio` at 1,850,000 uV (0x1c3a90) fixed, enable load
 *     62,000 uA, `qcom,supply-post-on-sleep` 0. The 1.8 V / 4.6-6.0 V `lab`/`ibb` table
 *     (`dsi_panel_pwr_supply`) is NOT the one this panel selects, so no lab/ibb rail is modelled.
 *   - `qcom,platform-vci-gpio` is TLMM 26, `qcom,platform-poc-gpio` is TLMM 25, and
 *     `qcom,platform-reset-gpio` is TLMM 6 -- the same three pins the `pmx_sde` pin states drive.
 *   - `qcom,mdss-dsi-reset-sequence = <1 5 0 2 1 12>`: assert, 5 ms, deassert, 2 ms, assert, 12 ms.
 *     The pairs are (level, delay) and are applied in order, which is the semantics the vendor
 *     display driver uses.
 *
 * Ordering, and why it is not arbitrary: the rail comes up first (the supply table lists `vddio`
 * as entry 0), then the two enable GPIOs the panel gates its own boost on, then the reset pulse.
 * Driving reset before the rail would leave the panel's internal regulator unpowered while its
 * reset line toggles, which is the one sequence the vendor driver never performs.
 *
 * The module is deliberately callback-driven: the TLMM register layout belongs to the SoC layer and
 * the rail is an RPMh regulator, so this code decides *what* happens in *which* order and leaves the
 * two mechanisms to their owners. That also makes the sequence host-testable, which is the only way
 * it can be verified on this host. */
#ifndef SDM845_PANEL_POWER_H
#define SDM845_PANEL_POWER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The measured rail voltage. Kept as a named constant because the device tree and this module have
 * to agree, and a silent drift here would under- or over-drive the panel. */
#define SDM845_PANEL_VDDIO_UV 1850000u

/* TLMM pins, from the panel node's platform-*-gpio properties. */
#define SDM845_PANEL_RESET_GPIO 6u
#define SDM845_PANEL_POC_GPIO   25u
#define SDM845_PANEL_VCI_GPIO   26u

typedef enum {
    Sdm845PanelPowerRail = 0,  /* the vddio regulator */
    Sdm845PanelPowerVci,       /* TLMM 26 */
    Sdm845PanelPowerPoc,       /* TLMM 25 */
    Sdm845PanelPowerReset,     /* TLMM 6, the (level, delay) sequence */
    Sdm845PanelPowerStageCount
} Sdm845PanelPowerStage;

typedef enum {
    Sdm845PanelPowerSuccess = 0,
    Sdm845PanelPowerArgument,
    Sdm845PanelPowerIoError,
    Sdm845PanelPowerTimeout,
    Sdm845PanelPowerStateMismatch
} Sdm845PanelPowerStatus;

/* One (level, delay) pair of qcom,mdss-dsi-reset-sequence. */
typedef struct {
    uint32_t level;   /* 0 or 1 */
    uint32_t delay_ms;
} Sdm845PanelPowerStep;

typedef struct {
    void *cookie;
    /* Set one GPIO output level. Returns 0 on success, non-zero on I/O failure. */
    int (*gpio_write)(void *cookie, unsigned gpio, unsigned level);
    /* Read one GPIO's output level back, for the read-back check. 0 on success. */
    int (*gpio_read)(void *cookie, unsigned gpio, unsigned *level);
    /* Sleep. 0 on success. */
    int (*delay_ms)(void *cookie, unsigned milliseconds);
    /* Enable or disable the vddio rail. 0 on success. */
    int (*rail)(void *cookie, unsigned microvolts, int on);
} Sdm845PanelPowerIo;

typedef struct {
    const Sdm845PanelPowerStep *reset_sequence;
    unsigned reset_steps;
    unsigned vddio_uv;         /* normally SDM845_PANEL_VDDIO_UV */
    unsigned reset_gpio;       /* normally SDM845_PANEL_RESET_GPIO */
    unsigned poc_gpio;         /* normally SDM845_PANEL_POC_GPIO */
    unsigned vci_gpio;         /* normally SDM845_PANEL_VCI_GPIO */
} Sdm845PanelPowerConfig;

typedef struct {
    Sdm845PanelPowerStage stage;   /* the stage that failed, or StageCount when every stage ran */
    unsigned completed;            /* bit per Sdm845PanelPowerStage that finished */
    unsigned writes;               /* GPIO and rail writes issued */
    unsigned reads;                /* read-backs issued */
    uint64_t elapsed_ms;           /* sum of the delays the reset sequence asked for */
    unsigned rail_on : 1;
    unsigned vci_high : 1;
    unsigned poc_high : 1;
    unsigned reset_high : 1;       /* the level the sequence left the pin at */
    unsigned reset_readback_ok : 1;
    unsigned on : 1;               /* every stage finished and the panel is out of reset */
} Sdm845PanelPowerResult;

/* The sequence the device tree describes: rail, VCI, POC, then the reset pairs. Idempotent in the
 * sense that it always drives the same levels; a GPIO that cannot be read back at the level just
 * written is a StateMismatch, because the panel would be held in an unknown state. */
Sdm845PanelPowerStatus Sdm845PanelPowerOn(const Sdm845PanelPowerIo *io,
                                          const Sdm845PanelPowerConfig *config,
                                          Sdm845PanelPowerResult *result);

/* The reverse: reset asserted, POC and VCI low, rail off. Used before a re-program and at shutdown.
 * A failure here is still reported stage by stage rather than swallowed. */
Sdm845PanelPowerStatus Sdm845PanelPowerOff(const Sdm845PanelPowerIo *io,
                                           const Sdm845PanelPowerConfig *config,
                                           Sdm845PanelPowerResult *result);

/* "rail", "vci", "poc", "reset", "complete" -- for logs and the host test. */
const char *Sdm845PanelPowerStageName(Sdm845PanelPowerStage stage);

#ifdef __cplusplus
}
#endif

#endif
