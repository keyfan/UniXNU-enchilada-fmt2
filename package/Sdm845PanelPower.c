/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Sdm845PanelPower.c -- the panel rail, the two enable pins and the reset pulse, in that order. */
#include "Sdm845PanelPower.h"

#include <stddef.h>

static const char *const kStageNames[Sdm845PanelPowerStageCount + 1] = {
    "rail", "vci", "poc", "reset", "complete",
};

const char *Sdm845PanelPowerStageName(Sdm845PanelPowerStage stage) {
    if (stage > Sdm845PanelPowerStageCount)
        return "unknown";
    return kStageNames[stage];
}

static int config_complete(const Sdm845PanelPowerConfig *c) {
    if (!c || !c->reset_sequence || !c->reset_steps || !c->vddio_uv)
        return 0;
    /* Two GPIOs may not share a pin, and neither may be the reset pin: a shared pin would mean the
     * device tree and this table disagree about what drives what. */
    if (c->vci_gpio == c->poc_gpio || c->vci_gpio == c->reset_gpio || c->poc_gpio == c->reset_gpio)
        return 0;
    for (unsigned i = 0; i < c->reset_steps; i++)
        if (c->reset_sequence[i].level > 1)
            return 0;
    return 1;
}

static int io_complete(const Sdm845PanelPowerIo *io) {
    return io && io->gpio_write && io->gpio_read && io->delay_ms && io->rail;
}

/* Drive one GPIO and read it back. The read-back is not paranoia: the TLMM owns the pin mux, and a
 * pin that another owner has taken reports the level that owner drives, not the one just written.
 * The observed level comes back through `seen` because the result's flags are bit-fields and cannot
 * have their address taken. */
static Sdm845PanelPowerStatus drive(Sdm845PanelPowerIo const *io, Sdm845PanelPowerResult *result,
                                    unsigned gpio, unsigned level, unsigned *seen) {
    if (io->gpio_write(io->cookie, gpio, level))
        return Sdm845PanelPowerIoError;
    result->writes++;
    unsigned readback = 0;
    if (io->gpio_read(io->cookie, gpio, &readback))
        return Sdm845PanelPowerIoError;
    result->reads++;
    if (readback != level)
        return Sdm845PanelPowerStateMismatch;
    if (seen)
        *seen = readback;
    return Sdm845PanelPowerSuccess;
}

static Sdm845PanelPowerStatus sleep_ms(Sdm845PanelPowerIo const *io, Sdm845PanelPowerResult *result,
                                       unsigned milliseconds) {
    if (!milliseconds)
        return Sdm845PanelPowerSuccess;
    if (io->delay_ms(io->cookie, milliseconds))
        return Sdm845PanelPowerTimeout;
    result->elapsed_ms += milliseconds;
    return Sdm845PanelPowerSuccess;
}

Sdm845PanelPowerStatus Sdm845PanelPowerOn(const Sdm845PanelPowerIo *io,
                                          const Sdm845PanelPowerConfig *config,
                                          Sdm845PanelPowerResult *result) {
    if (!result || !config_complete(config) || !io_complete(io)) {
        if (result) {
            *result = (Sdm845PanelPowerResult){0};
            result->stage = Sdm845PanelPowerRail;
        }
        return Sdm845PanelPowerArgument;
    }

    *result = (Sdm845PanelPowerResult){0};
    Sdm845PanelPowerStatus status;
    unsigned seen = 0;

    /* The supply table lists vddio as entry 0, so the rail is first. */
    result->stage = Sdm845PanelPowerRail;
    if (io->rail(io->cookie, config->vddio_uv, 1))
        return Sdm845PanelPowerIoError;
    result->writes++;
    result->rail_on = 1;
    result->completed |= 1u << Sdm845PanelPowerRail;

    result->stage = Sdm845PanelPowerVci;
    status = drive(io, result, config->vci_gpio, 1, &seen);
    if (status != Sdm845PanelPowerSuccess)
        return status;
    result->vci_high = seen ? 1u : 0u;
    result->completed |= 1u << Sdm845PanelPowerVci;

    result->stage = Sdm845PanelPowerPoc;
    status = drive(io, result, config->poc_gpio, 1, &seen);
    if (status != Sdm845PanelPowerSuccess)
        return status;
    result->poc_high = seen ? 1u : 0u;
    result->completed |= 1u << Sdm845PanelPowerPoc;

    /* The reset pairs are applied in the order the device tree lists them, delay after each level. */
    result->stage = Sdm845PanelPowerReset;
    for (unsigned i = 0; i < config->reset_steps; i++) {
        const Sdm845PanelPowerStep *step = &config->reset_sequence[i];
        status = drive(io, result, config->reset_gpio, step->level, &seen);
        if (status != Sdm845PanelPowerSuccess)
            return status;
        result->reset_high = seen ? 1u : 0u;
        result->reset_readback_ok = 1u;
        status = sleep_ms(io, result, step->delay_ms);
        if (status != Sdm845PanelPowerSuccess)
            return status;
    }
    result->completed |= 1u << Sdm845PanelPowerReset;

    result->stage = Sdm845PanelPowerStageCount;
    result->on = 1;
    return Sdm845PanelPowerSuccess;
}

Sdm845PanelPowerStatus Sdm845PanelPowerOff(const Sdm845PanelPowerIo *io,
                                           const Sdm845PanelPowerConfig *config,
                                           Sdm845PanelPowerResult *result) {
    if (!result || !config_complete(config) || !io_complete(io)) {
        if (result) {
            *result = (Sdm845PanelPowerResult){0};
            result->stage = Sdm845PanelPowerReset;
        }
        return Sdm845PanelPowerArgument;
    }

    *result = (Sdm845PanelPowerResult){0};
    Sdm845PanelPowerStatus status;
    unsigned seen = 0;

    /* Reset first, and the delay that follows it is the last pair's: the panel needs to be in reset
     * before its rails fall, otherwise the shutdown order is the power-up order reversed and the
     * panel can latch a partial frame. */
    result->stage = Sdm845PanelPowerReset;
    unsigned last_delay = config->reset_sequence[config->reset_steps - 1].delay_ms;
    status = drive(io, result, config->reset_gpio, 0, &seen);
    if (status != Sdm845PanelPowerSuccess)
        return status;
    result->reset_high = seen ? 1u : 0u;
    status = sleep_ms(io, result, last_delay);
    if (status != Sdm845PanelPowerSuccess)
        return status;
    result->completed |= 1u << Sdm845PanelPowerReset;

    result->stage = Sdm845PanelPowerPoc;
    status = drive(io, result, config->poc_gpio, 0, &seen);
    if (status != Sdm845PanelPowerSuccess)
        return status;
    result->poc_high = seen ? 1u : 0u;
    result->completed |= 1u << Sdm845PanelPowerPoc;

    result->stage = Sdm845PanelPowerVci;
    status = drive(io, result, config->vci_gpio, 0, &seen);
    if (status != Sdm845PanelPowerSuccess)
        return status;
    result->vci_high = seen ? 1u : 0u;
    result->completed |= 1u << Sdm845PanelPowerVci;

    result->stage = Sdm845PanelPowerRail;
    if (io->rail(io->cookie, config->vddio_uv, 0))
        return Sdm845PanelPowerIoError;
    result->writes++;
    result->rail_on = 0;
    result->completed |= 1u << Sdm845PanelPowerRail;

    result->stage = Sdm845PanelPowerStageCount;
    return Sdm845PanelPowerSuccess;
}
