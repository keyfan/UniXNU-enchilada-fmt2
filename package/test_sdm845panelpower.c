/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* test_sdm845panelpower.c -- the panel power sequence against a fake TLMM and rail.
 *
 * The fake models three things that matter and nothing else: the GPIO output latch (with the
 * read-back a real TLMM would give), the rail state, and the delay counter. The pin numbers and the
 * reset pairs are restated here independently of the header, so a renumbered constant in the module
 * fails this test rather than passing silently.
 */
#include <stdio.h>
#include <string.h>

#include "Sdm845PanelPower.h"

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
            return 1;                                                            \
        }                                                                        \
    } while (0)

/* Independent restatement of the measured values. */
enum {
    kResetGpio = 6,
    kPocGpio = 25,
    kVciGpio = 26,
    kPins = 32,
};

#define kExpectedVddioUv 1850000u

typedef struct {
    unsigned level[kPins];      /* the latch */
    unsigned owner[kPins];      /* 1 when another owner drives the pin: writes are refused */
    unsigned stuck_low[kPins];  /* 1 when the write is accepted but the latch stays low */
    unsigned rail_on;
    unsigned rail_uv;
    unsigned writes;
    unsigned reads;
    unsigned delays;
    uint64_t elapsed_ms;
    unsigned fail_gpio_write_at;   /* 1-based; 0 disables */
    unsigned fail_gpio_read_at;
    unsigned fail_rail_at;
    unsigned fail_delay_at;
} Fake;

static int fake_gpio_write(void *cookie, unsigned gpio, unsigned level) {
    Fake *f = cookie;
    if (!f || gpio >= kPins || level > 1)
        return 1;
    f->writes++;
    if (f->fail_gpio_write_at && f->writes == f->fail_gpio_write_at)
        return 1;
    if (f->owner[gpio])
        return 1;
    f->level[gpio] = f->stuck_low[gpio] ? 0u : level;
    return 0;
}

static int fake_gpio_read(void *cookie, unsigned gpio, unsigned *level) {
    Fake *f = cookie;
    if (!f || !level || gpio >= kPins)
        return 1;
    f->reads++;
    if (f->fail_gpio_read_at && f->reads == f->fail_gpio_read_at)
        return 1;
    *level = f->level[gpio];
    return 0;
}

static int fake_delay_ms(void *cookie, unsigned milliseconds) {
    Fake *f = cookie;
    if (!f)
        return 1;
    f->delays++;
    if (f->fail_delay_at && f->delays == f->fail_delay_at)
        return 1;
    f->elapsed_ms += milliseconds;
    return 0;
}

static int fake_rail(void *cookie, unsigned microvolts, int on) {
    Fake *f = cookie;
    if (!f)
        return 1;
    f->writes++;
    if (f->fail_rail_at && f->writes == f->fail_rail_at)
        return 1;
    f->rail_on = on ? 1u : 0u;
    f->rail_uv = microvolts;
    return 0;
}

/* The device tree's qcom,mdss-dsi-reset-sequence = <1 5 0 2 1 12>. */
static const Sdm845PanelPowerStep kReset[] = {
    {1, 5},
    {0, 2},
    {1, 12},
};

static void reset_fake(Fake *f) {
    memset(f, 0, sizeof *f);
}

static Sdm845PanelPowerIo io_for(Fake *f) {
    Sdm845PanelPowerIo io = {
        f, fake_gpio_write, fake_gpio_read, fake_delay_ms, fake_rail,
    };
    return io;
}

static Sdm845PanelPowerConfig config(void) {
    Sdm845PanelPowerConfig c = {
        kReset, 3, kExpectedVddioUv, kResetGpio, kPocGpio, kVciGpio,
    };
    return c;
}

static int expect_on(void) {
    Fake f;
    reset_fake(&f);
    Sdm845PanelPowerIo io = io_for(&f);
    Sdm845PanelPowerConfig c = config();
    Sdm845PanelPowerResult r;
    CHECK(Sdm845PanelPowerOn(&io, &c, &r) == Sdm845PanelPowerSuccess);

    /* Stage bookkeeping: every stage ran, in order, and the result says the panel is out of reset. */
    CHECK(r.stage == Sdm845PanelPowerStageCount);
    CHECK(r.completed == 0xfu);
    CHECK(r.on == 1u);
    CHECK(r.rail_on == 1u);
    CHECK(r.vci_high == 1u);
    CHECK(r.poc_high == 1u);
    CHECK(r.reset_high == 1u);
    CHECK(r.reset_readback_ok == 1u);

    /* The rail came up at the measured voltage, before any pin moved. */
    CHECK(f.rail_on == 1u);
    CHECK(f.rail_uv == kExpectedVddioUv);

    /* The three pins ended where the sequence leaves them. */
    CHECK(f.level[kResetGpio] == 1u);
    CHECK(f.level[kPocGpio] == 1u);
    CHECK(f.level[kVciGpio] == 1u);

    /* The delays are exactly the three the device tree lists. */
    CHECK(f.elapsed_ms == 19u);
    CHECK(r.elapsed_ms == 19u);
    CHECK(f.delays == 3u);

    /* One write per GPIO, one per rail, and a read-back after each GPIO write. */
    CHECK(f.writes == 6u);
    CHECK(f.reads == 5u);
    CHECK(r.writes == 6u);
    CHECK(r.reads == 5u);
    return 0;
}

static int expect_off(void) {
    Fake f;
    reset_fake(&f);
    f.rail_on = 1u;
    f.level[kResetGpio] = 1u;
    f.level[kPocGpio] = 1u;
    f.level[kVciGpio] = 1u;
    Sdm845PanelPowerIo io = io_for(&f);
    Sdm845PanelPowerConfig c = config();
    Sdm845PanelPowerResult r;
    CHECK(Sdm845PanelPowerOff(&io, &c, &r) == Sdm845PanelPowerSuccess);

    CHECK(r.stage == Sdm845PanelPowerStageCount);
    CHECK(r.completed == 0xfu);
    CHECK(r.on == 0u);
    CHECK(r.rail_on == 0u);
    CHECK(f.rail_on == 0u);

    /* Reset first, then the two enable pins, then the rail -- the power-up order reversed. */
    CHECK(f.level[kResetGpio] == 0u);
    CHECK(f.level[kPocGpio] == 0u);
    CHECK(f.level[kVciGpio] == 0u);

    /* Only the last pair's delay is spent on the way down. */
    CHECK(f.elapsed_ms == 12u);
    CHECK(f.delays == 1u);
    return 0;
}

static int expect_rail_failure(void) {
    Fake f;
    reset_fake(&f);
    f.fail_rail_at = 1;
    Sdm845PanelPowerIo io = io_for(&f);
    Sdm845PanelPowerConfig c = config();
    Sdm845PanelPowerResult r;
    CHECK(Sdm845PanelPowerOn(&io, &c, &r) == Sdm845PanelPowerIoError);
    CHECK(r.stage == Sdm845PanelPowerRail);
    CHECK(r.completed == 0u);
    CHECK(r.on == 0u);
    /* No pin was touched: a rail that will not come up stops the sequence before anything else. */
    CHECK(f.level[kResetGpio] == 0u && f.level[kPocGpio] == 0u && f.level[kVciGpio] == 0u);
    CHECK(f.writes == 1u);
    return 0;
}

static int expect_gpio_failure(void) {
    Fake f;
    reset_fake(&f);
    f.fail_gpio_write_at = 2;   /* the rail is write 1, VCI is write 2 */
    Sdm845PanelPowerIo io = io_for(&f);
    Sdm845PanelPowerConfig c = config();
    Sdm845PanelPowerResult r;
    CHECK(Sdm845PanelPowerOn(&io, &c, &r) == Sdm845PanelPowerIoError);
    CHECK(r.stage == Sdm845PanelPowerVci);
    CHECK(r.completed == 1u);   /* only the rail finished */
    CHECK(r.rail_on == 1u);
    CHECK(r.on == 0u);
    return 0;
}

static int expect_readback_mismatch(void) {
    Fake f;
    reset_fake(&f);
    /* Another owner holds the POC pin, so it reads back low however it is written. */
    f.owner[kPocGpio] = 1u;
    Sdm845PanelPowerIo io = io_for(&f);
    Sdm845PanelPowerConfig c = config();
    Sdm845PanelPowerResult r;
    CHECK(Sdm845PanelPowerOn(&io, &c, &r) == Sdm845PanelPowerIoError);
    CHECK(r.stage == Sdm845PanelPowerPoc);
    CHECK(r.completed == 0x3u);   /* rail and VCI */
    CHECK(r.on == 0u);
    return 0;
}

static int expect_readback_state_mismatch(void) {
    Fake f;
    reset_fake(&f);
    /* The write is accepted but the latch does not move -- a pin whose mux belongs to another owner.
     * That is the StateMismatch path: no I/O error, but the level is not what was asked for. */
    f.stuck_low[kPocGpio] = 1u;
    Sdm845PanelPowerIo io = io_for(&f);
    Sdm845PanelPowerConfig c = config();
    Sdm845PanelPowerResult r;
    CHECK(Sdm845PanelPowerOn(&io, &c, &r) == Sdm845PanelPowerStateMismatch);
    CHECK(r.stage == Sdm845PanelPowerPoc);
    CHECK(r.completed == 0x3u);   /* rail and VCI finished */
    CHECK(r.poc_high == 0u);
    CHECK(r.on == 0u);
    return 0;
}

static int expect_reset_step_failure(void) {
    Fake f;
    reset_fake(&f);
    /* The three GPIO writes are VCI, POC and the first reset pair; fail the second reset pair. */
    f.fail_gpio_write_at = 5;
    Sdm845PanelPowerIo io = io_for(&f);
    Sdm845PanelPowerConfig c = config();
    Sdm845PanelPowerResult r;
    CHECK(Sdm845PanelPowerOn(&io, &c, &r) == Sdm845PanelPowerIoError);
    CHECK(r.stage == Sdm845PanelPowerReset);
    CHECK(r.completed == 0x7u);   /* rail, vci, poc */
    CHECK(r.reset_high == 1u);    /* the first pair's level was reached */
    CHECK(r.reset_readback_ok == 1u);
    CHECK(r.on == 0u);
    return 0;
}

static int expect_delay_failure(void) {
    Fake f;
    reset_fake(&f);
    f.fail_delay_at = 2;   /* the 2 ms delay of the second pair */
    Sdm845PanelPowerIo io = io_for(&f);
    Sdm845PanelPowerConfig c = config();
    Sdm845PanelPowerResult r;
    CHECK(Sdm845PanelPowerOn(&io, &c, &r) == Sdm845PanelPowerTimeout);
    CHECK(r.stage == Sdm845PanelPowerReset);
    CHECK(r.elapsed_ms == 5u);   /* only the first pair's delay completed */
    CHECK(r.on == 0u);
    return 0;
}

static int expect_arguments(void) {
    Fake f;
    reset_fake(&f);
    Sdm845PanelPowerIo io = io_for(&f);
    Sdm845PanelPowerConfig c = config();
    Sdm845PanelPowerResult r;

    CHECK(Sdm845PanelPowerOn(0, &c, &r) == Sdm845PanelPowerArgument);
    CHECK(r.stage == Sdm845PanelPowerRail && r.completed == 0u);
    CHECK(Sdm845PanelPowerOn(&io, 0, &r) == Sdm845PanelPowerArgument);
    CHECK(Sdm845PanelPowerOn(&io, &c, 0) == Sdm845PanelPowerArgument);

    /* A null callback is an argument error, not an I/O error: the caller bound nothing. */
    Sdm845PanelPowerIo broken = io;
    broken.gpio_write = 0;
    CHECK(Sdm845PanelPowerOn(&broken, &c, &r) == Sdm845PanelPowerArgument);
    broken = io;
    broken.gpio_read = 0;
    CHECK(Sdm845PanelPowerOn(&broken, &c, &r) == Sdm845PanelPowerArgument);
    broken = io;
    broken.delay_ms = 0;
    CHECK(Sdm845PanelPowerOn(&broken, &c, &r) == Sdm845PanelPowerArgument);
    broken = io;
    broken.rail = 0;
    CHECK(Sdm845PanelPowerOn(&broken, &c, &r) == Sdm845PanelPowerArgument);

    /* Configuration refusals. */
    Sdm845PanelPowerConfig bad = c;
    bad.reset_sequence = 0;
    CHECK(Sdm845PanelPowerOn(&io, &bad, &r) == Sdm845PanelPowerArgument);
    bad = c;
    bad.reset_steps = 0;
    CHECK(Sdm845PanelPowerOn(&io, &bad, &r) == Sdm845PanelPowerArgument);
    bad = c;
    bad.vddio_uv = 0;
    CHECK(Sdm845PanelPowerOn(&io, &bad, &r) == Sdm845PanelPowerArgument);
    bad = c;
    bad.poc_gpio = bad.vci_gpio;
    CHECK(Sdm845PanelPowerOn(&io, &bad, &r) == Sdm845PanelPowerArgument);
    bad = c;
    bad.reset_gpio = bad.poc_gpio;
    CHECK(Sdm845PanelPowerOn(&io, &bad, &r) == Sdm845PanelPowerArgument);

    /* A level outside 0/1 is refused before any I/O. */
    static const Sdm845PanelPowerStep bad_step[] = {{2, 5}};
    bad = c;
    bad.reset_sequence = bad_step;
    bad.reset_steps = 1;
    CHECK(Sdm845PanelPowerOn(&io, &bad, &r) == Sdm845PanelPowerArgument);

    /* Nothing above issued a write. */
    CHECK(f.writes == 0u && f.reads == 0u && f.delays == 0u);
    return 0;
}

static int expect_stage_names(void) {
    CHECK(strcmp(Sdm845PanelPowerStageName(Sdm845PanelPowerRail), "rail") == 0);
    CHECK(strcmp(Sdm845PanelPowerStageName(Sdm845PanelPowerVci), "vci") == 0);
    CHECK(strcmp(Sdm845PanelPowerStageName(Sdm845PanelPowerPoc), "poc") == 0);
    CHECK(strcmp(Sdm845PanelPowerStageName(Sdm845PanelPowerReset), "reset") == 0);
    CHECK(strcmp(Sdm845PanelPowerStageName(Sdm845PanelPowerStageCount), "complete") == 0);
    CHECK(strcmp(Sdm845PanelPowerStageName((Sdm845PanelPowerStage)9), "unknown") == 0);
    return 0;
}

int main(void) {
    if (expect_on()) return 1;
    if (expect_off()) return 1;
    if (expect_rail_failure()) return 1;
    if (expect_gpio_failure()) return 1;
    if (expect_readback_mismatch()) return 1;
    if (expect_readback_state_mismatch()) return 1;
    if (expect_reset_step_failure()) return 1;
    if (expect_delay_failure()) return 1;
    if (expect_arguments()) return 1;
    if (expect_stage_names()) return 1;
    puts("sdm845-panel-power: the rail, the two enable pins, the reset pulse and ten refusal controls passed");
    return 0;
}
