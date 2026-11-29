/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for package/Sdm845Gcc.c -- the six GCC GPU branch votes.
 *
 * The register file is a flat byte-addressed array big enough for 0x71018 + 4, and it models exactly
 * the behaviour the module relies on:
 *   - writing a branch's enable bit latches it and clears CBCR_CLK_OFF, unless the branch is marked
 *     stuck (a dead interconnect or a gated parent);
 *   - 0x52004 is shared by the two GPLL0 gates, so a blind write to one clears the other. The test
 *     presets bit 15 and checks that enabling bit 16 keeps it;
 *   - gcc_gpu_cfg_ahb_clk honours its hwcg bit: when the bit is set the clock is hardware gated and the
 *     module must not poll, even though CBCR_CLK_OFF stays set;
 *   - a branch can be put into NOC FSM_STATUS_ON with CBCR_CLK_OFF still set, which is the second
 *     accepted "done" condition of clk_branch2_check_halt().
 *
 * Offsets are restated here independently of Sdm845Gcc.h so that a renumbered constant in the module
 * fails the test instead of being echoed back. Build:
 *   clang -std=c11 -Wall -Wextra -Werror -I package package/Sdm845Gcc.c package/test_sdm845gcc.c \
 *         -o build/host/test_sdm845gcc.exe */
#include "Sdm845Gcc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

/* Independent restatement of the register map. */
enum {
    RegGpll0Cfg = 0x52004,
    RegCfgAhb = 0x71004,
    RegMemnoc = 0x7100c,
    RegSnocDvm = 0x71018,
    RegDdrssAxi = 0x44038,
    RegBytes = 0x7101c,
};

enum { BitEnable = 1u << 0, BitGpll0 = 1u << 15, BitGpll0Div = 1u << 16, BitHwcg = 1u << 1 };
enum { ClkOff = 1u << 31, FsmOn = 2u << 28 };

typedef struct {
    uint32_t regs[RegBytes / 4];
    unsigned writes;
    unsigned polls;
    unsigned now_us;
    int fail_read_at;   /* byte offset, or -1 */
    int fail_write_at;
    int stuck_at;       /* byte offset of a branch whose CLK_OFF never clears, or -1 */
} Fake;

static uint32_t *slot(Fake *f, size_t off) { return &f->regs[off / 4]; }

static int fake_read(void *cookie, size_t off, uint32_t *value)
{
    Fake *f = cookie;
    if ((off & 3) || off + 4 > RegBytes) return -1;
    if (f->fail_read_at >= 0 && (size_t)f->fail_read_at == off) return -1;
    *value = *slot(f, off);
    return 0;
}

static int fake_write(void *cookie, size_t off, uint32_t value)
{
    Fake *f = cookie;
    if ((off & 3) || off + 4 > RegBytes) return -1;
    if (f->fail_write_at >= 0 && (size_t)f->fail_write_at == off) return -1;
    ++f->writes;
    /* The two GPLL0 gates: latched, no status bit, and the register is shared. */
    if (off == RegGpll0Cfg) {
        *slot(f, off) = value;
        return 0;
    }
    *slot(f, off) = value;
    if (value & BitEnable) {
        if (f->stuck_at >= 0 && (size_t)f->stuck_at == off) {
            /* Stuck: leave CLK_OFF asserted (a gated parent or a dead interconnect). */
        } else {
            *slot(f, off) &= ~ClkOff;
        }
    }
    return 0;
}

static int fake_barrier(void *cookie) { (void)cookie; return 0; }

static int fake_wait(void *cookie, unsigned us)
{
    Fake *f = cookie;
    f->now_us += us;
    return 0;
}

static Sdm845GccIo make_io(Fake *f)
{
    Sdm845GccIo io = {f, fake_read, fake_write, fake_barrier, fake_wait};
    return io;
}

static void reset(Fake *f)
{
    memset(f, 0, sizeof(*f));
    f->fail_read_at = -1;
    f->fail_write_at = -1;
    f->stuck_at = -1;
}

/* A cold board: every branch off, so every CBCR has CLK_OFF asserted. */
static void cold_board(Fake *f)
{
    reset(f);
    *slot(f, RegGpll0Cfg) = 0;
    *slot(f, RegCfgAhb) = ClkOff;
    *slot(f, RegMemnoc) = ClkOff;
    *slot(f, RegSnocDvm) = ClkOff;
    *slot(f, RegDdrssAxi) = ClkOff;
}

static void expect_cold_board(void)
{
    Fake f;
    Sdm845GccResult r;
    cold_board(&f);
    Sdm845GccIo io = make_io(&f);

    CHECK(Sdm845GccProbeGpu(&io, &r) == Sdm845GccSuccess);
    CHECK(!r.all_on && !r.gpll0_on && !r.cfg_ahb_on);
    CHECK(f.writes == 0);
    CHECK(r.before[Sdm845GccCfgAhb] == ClkOff);

    CHECK(Sdm845GccEnableGpu(&io, &r) == Sdm845GccSuccess);
    /* Six enable bits, but only five distinct registers: 0x52004 is written twice. */
    CHECK(f.writes == 6);
    CHECK(r.all_on && r.gpll0_on && r.gpll0_div_on && r.cfg_ahb_on && r.snoc_dvm_on && r.memnoc_on &&
          r.ddrss_axi_on);
    CHECK((*slot(&f, RegGpll0Cfg) & (BitGpll0 | BitGpll0Div)) == (BitGpll0 | BitGpll0Div));
    CHECK((*slot(&f, RegCfgAhb) & ClkOff) == 0);
    /* BRANCH_HALT_DELAY branches poll nothing; the other four do. Each polling branch reports
     * halt-clear on the first read here, so the only delays are the two 10 us HALT_DELAY waits. */
    CHECK(r.polls == 4);
    CHECK(f.now_us == 2 * 10);
    CHECK(r.writes == 6);
}

static void expect_warm_board(void)
{
    Fake f;
    Sdm845GccResult r;
    cold_board(&f);
    *slot(&f, RegGpll0Cfg) = BitGpll0 | BitGpll0Div;
    *slot(&f, RegCfgAhb) = BitEnable | BitHwcg;
    *slot(&f, RegMemnoc) = BitEnable;
    *slot(&f, RegSnocDvm) = BitEnable;
    *slot(&f, RegDdrssAxi) = BitEnable;
    Sdm845GccIo io = make_io(&f);

    CHECK(Sdm845GccProbeGpu(&io, &r) == Sdm845GccSuccess);
    CHECK(r.all_on);
    CHECK(r.cfg_ahb_in_hwcg);

    CHECK(Sdm845GccEnableGpu(&io, &r) == Sdm845GccSuccess);
    CHECK(f.writes == 0);
    CHECK(r.polls == 0);
    CHECK(r.all_on);
}

static void expect_hwcg_skips_poll(void)
{
    Fake f;
    Sdm845GccResult r;
    cold_board(&f);
    /* Hardware gated: the enable bit is set but the hardware owns the gate, so CLK_OFF stays set and
     * the module must not poll it. Everything else is off. */
    *slot(&f, RegCfgAhb) = ClkOff | BitHwcg;
    Sdm845GccIo io = make_io(&f);

    CHECK(Sdm845GccEnableGpu(&io, &r) == Sdm845GccSuccess);
    CHECK(f.writes == 6);
    CHECK(r.cfg_ahb_in_hwcg);
    CHECK(r.cfg_ahb_on);
    CHECK(r.all_on);
    /* Only snoc_dvm, memnoc and ddrss_axi polled. */
    CHECK(r.polls == 3);
}

static void expect_fsm_status_counts_as_on(void)
{
    Fake f;
    Sdm845GccResult r;
    cold_board(&f);
    /* memnoc reports NOC FSM_STATUS_ON with CLK_OFF still set: clk_branch2_check_halt() accepts it. */
    *slot(&f, RegMemnoc) = ClkOff | FsmOn;
    Sdm845GccIo io = make_io(&f);

    CHECK(Sdm845GccEnableGpu(&io, &r) == Sdm845GccSuccess);
    CHECK(r.memnoc_on);
    CHECK(r.all_on);
}

static void expect_stuck_branch_times_out(void)
{
    Fake f;
    Sdm845GccResult r;
    cold_board(&f);
    /* snoc_dvm is dead: the write latches the enable bit but CLK_OFF never clears. */
    *slot(&f, RegSnocDvm) = ClkOff;
    f.stuck_at = RegSnocDvm;
    Sdm845GccIo io = make_io(&f);

    CHECK(Sdm845GccEnableGpu(&io, &r) == Sdm845GccTimeout);
    CHECK(r.polls == 1 + 200);   /* cfg_ahb cleared on its first read, then the whole budget on snoc_dvm */
    CHECK(f.writes == 4);        /* gpll0, gpll0_div, cfg_ahb, snoc_dvm -- and nothing after */
    CHECK(!r.snoc_dvm_on && !r.memnoc_on && !r.ddrss_axi_on);
    CHECK(!r.all_on);
    CHECK(*slot(&f, RegMemnoc) == ClkOff);   /* later branches were not touched */
    CHECK(*slot(&f, RegDdrssAxi) == ClkOff);
}

static void expect_shared_gpll0_register(void)
{
    Fake f;
    Sdm845GccResult r;
    cold_board(&f);
    /* Only the divider gate is on; enabling the plain gate must not clear it. */
    *slot(&f, RegGpll0Cfg) = BitGpll0;
    *slot(&f, RegCfgAhb) = BitEnable;
    *slot(&f, RegMemnoc) = BitEnable;
    *slot(&f, RegSnocDvm) = BitEnable;
    *slot(&f, RegDdrssAxi) = BitEnable;
    Sdm845GccIo io = make_io(&f);

    CHECK(Sdm845GccProbeGpu(&io, &r) == Sdm845GccSuccess);
    CHECK(r.gpll0_on && !r.gpll0_div_on);
    CHECK(Sdm845GccEnableGpu(&io, &r) == Sdm845GccSuccess);
    CHECK(f.writes == 1);
    CHECK((*slot(&f, RegGpll0Cfg) & (BitGpll0 | BitGpll0Div)) == (BitGpll0 | BitGpll0Div));
    CHECK(r.gpll0_on && r.gpll0_div_on && r.all_on);
}

static void expect_io_errors(void)
{
    Fake f;
    Sdm845GccResult r;
    Sdm845GccIo io;

    cold_board(&f);
    io = make_io(&f);
    f.fail_read_at = RegSnocDvm;
    CHECK(Sdm845GccProbeGpu(&io, &r) == Sdm845GccIoError);

    cold_board(&f);
    io = make_io(&f);
    f.fail_write_at = RegCfgAhb;
    CHECK(Sdm845GccEnableGpu(&io, &r) == Sdm845GccIoError);
    CHECK(f.writes == 2);       /* the two GPLL0 gates went through first */
    CHECK(!r.all_on);

    cold_board(&f);
    io = make_io(&f);
    f.fail_read_at = RegMemnoc;
    CHECK(Sdm845GccEnableGpu(&io, &r) == Sdm845GccIoError);
}

static void expect_arguments(void)
{
    Fake f;
    Sdm845GccResult r;
    Sdm845GccIo io;
    cold_board(&f);
    io = make_io(&f);

    CHECK(Sdm845GccProbeGpu(&io, NULL) == Sdm845GccArgument);
    CHECK(Sdm845GccEnableGpu(&io, NULL) == Sdm845GccArgument);
    CHECK(Sdm845GccProbeGpu(NULL, &r) == Sdm845GccArgument);

    io.read32 = NULL;
    CHECK(Sdm845GccProbeGpu(&io, &r) == Sdm845GccArgument);
    CHECK(Sdm845GccEnableGpu(&io, &r) == Sdm845GccArgument);
    io = make_io(&f);
    io.wait_us = NULL;
    CHECK(Sdm845GccEnableGpu(&io, &r) == Sdm845GccArgument);
    io = make_io(&f);
    io.barrier = NULL;
    CHECK(Sdm845GccEnableGpu(&io, &r) == Sdm845GccArgument);
    CHECK(f.writes == 0);
}

int main(void)
{
    expect_cold_board();
    expect_warm_board();
    expect_hwcg_skips_poll();
    expect_fsm_status_counts_as_on();
    expect_stuck_branch_times_out();
    expect_shared_gpll0_register();
    expect_io_errors();
    expect_arguments();
    puts("sdm845-gcc: six GPU branch votes, halt and hwcg rules, and seven refusal controls passed");
    return 0;
}
