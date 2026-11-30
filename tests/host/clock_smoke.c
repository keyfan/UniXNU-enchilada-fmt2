/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host test for drivers/Adreno650/ShengGmuClock.h -- the join between the GMU cold start and the two
 * clock controllers that have to be running before it writes its first register.
 *
 * Two independent fake register files, because the point of the header is that GCC and GPUCC are two
 * windows, not one:
 *
 *   gcc_regs   0x7101c bytes: 0x52004 holds the two GPLL0 gates, 0x71004 has a hwcg bit, and a branch
 *              reports halt by clearing CBCR_CLK_OFF (or by reporting NOC FSM_STATUS_ON).
 *   gpucc_regs 0x2000 bytes:  CX_GDSCR bit 0 collapses the domain, CxStatus mirrors PWR_ON, the shared
 *              RCG latches CMD_UPDATE, and a branch reports its enable bit back.
 *
 * The fakes are reached through the window's own accessors, which is the second form the header allows:
 * a halt poll reads a register the write path never touches, so a plain array cannot model a clock
 * controller. A third case exercises the base-only form, which is what the driver uses on hardware.
 *
 * What this file is for, beyond "it compiles":
 *   - GCC runs first and GPUCC is NOT touched when a GCC branch never halts (the rule in
 *     package/Sdm845Gcc.h that a timed-out parent must not be programmed on top of);
 *   - the 200 MHz row is programmed without touching a PLL1 register;
 *   - a missing window is refused as Argument, with no register access at all;
 *   - the caller's wait_us is the one used for every poll, and a window with no wait spins instead.
 *
 * Build (host, no kernel headers):
 *   clang -std=c11 -Wall -Wextra -Werror -I package -I drivers/Adreno650 \
 *         package/Sdm845Gcc.c package/Sdm845Gpucc.c work/tmp/clock_smoke.c -o clock_smoke.exe
 */
#include "ShengGmuClock.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

/* ---- GCC fake ------------------------------------------------------------------------------------ */

enum {
    GccGpll0Cfg = 0x52004,
    GccCfgAhb = 0x71004,
    GccMemnoc = 0x7100c,
    GccSnocDvm = 0x71018,
    GccDdrssAxi = 0x44038,
    GccBytes = 0x7101c,
};
enum { GccBitEnable = 1u << 0, GccBitGpll0 = 1u << 15, GccBitGpll0Div = 1u << 16, GccBitHwcg = 1u << 1 };
enum { GccClkOff = 1u << 31 };

typedef struct {
    uint32_t regs[GccBytes / 4];
    unsigned writes;
    unsigned reads;
    int stuck_at;
    int fail_read_at;
} GccFake;

static uint32_t *gcc_slot(GccFake *f, size_t off) { return &f->regs[off / 4]; }

static int gcc_read(void *cookie, size_t off, uint32_t *value)
{
    GccFake *f = (GccFake *)cookie;
    if ((off & 3u) || off + 4u > GccBytes) return -1;
    if (f->fail_read_at >= 0 && (size_t)f->fail_read_at == off) return -1;
    ++f->reads;
    *value = *gcc_slot(f, off);
    return 0;
}

static int gcc_write(void *cookie, size_t off, uint32_t value)
{
    GccFake *f = (GccFake *)cookie;
    if ((off & 3u) || off + 4u > GccBytes) return -1;
    ++f->writes;
    *gcc_slot(f, off) = value;
    if (off != GccGpll0Cfg && (value & GccBitEnable)) {
        if (f->stuck_at >= 0 && (size_t)f->stuck_at == off) return 0; /* CLK_OFF stays asserted */
        *gcc_slot(f, off) &= ~GccClkOff;
    }
    return 0;
}

/* ---- GPUCC fake ---------------------------------------------------------------------------------- */

enum {
    GpuccCxGdscr = 0x106c,
    GpuccCxStatus = 0x1540,
    GpuccCxGmuCbcr = 0x1098,
    GpuccCxoCbcr = 0x109c,
    GpuccGmuRcgCmd = 0x1120,
    GpuccGmuRcgCfg = 0x1124,
    GpuccPll1Mode = 0x100,
    GpuccPll1L = 0x104,
    GpuccPll1Frac = 0x138,
    GpuccBytes = 0x2000,
};
enum { GpuccCxCollapse = 1u << 0, GpuccPwrOn = 1u << 31, GpuccBitEnable = 1u << 0 };
enum { GpuccRcgUpdate = 1u, GpuccRcgRootEn = 2u, GpuccRcgRootOff = 0x80000000u };
#define GpuccCfg200MHz 0x00000602u

typedef struct {
    uint32_t regs[GpuccBytes / 4];
    unsigned writes;
    unsigned reads;
    int pll_touched;
    int cx_never_on;
} GpuccFake;

static uint32_t *gpucc_slot(GpuccFake *f, size_t off) { return &f->regs[off / 4]; }

static int gpucc_read(void *cookie, size_t off, uint32_t *value)
{
    GpuccFake *f = (GpuccFake *)cookie;
    if ((off & 3u) || off + 4u > GpuccBytes) return -1;
    ++f->reads;
    *value = *gpucc_slot(f, off);
    return 0;
}

static int gpucc_write(void *cookie, size_t off, uint32_t value)
{
    GpuccFake *f = (GpuccFake *)cookie;
    if ((off & 3u) || off + 4u > GpuccBytes) return -1;
    ++f->writes;
    if (off == GpuccCxGdscr) {
        if (f->cx_never_on) {
            *gpucc_slot(f, off) = value & ~GpuccPwrOn;
            *gpucc_slot(f, GpuccCxStatus) = 0u;
            return 0;
        }
        if (value & GpuccCxCollapse) {
            *gpucc_slot(f, off) = value & ~GpuccPwrOn;
            *gpucc_slot(f, GpuccCxStatus) = 0u;
        } else {
            *gpucc_slot(f, off) = value | GpuccPwrOn;
            *gpucc_slot(f, GpuccCxStatus) = GpuccPwrOn;
        }
        return 0;
    }
    if (off == GpuccGmuRcgCmd) {
        uint32_t stored = value;
        if (stored & GpuccRcgRootEn) stored &= ~GpuccRcgRootOff;
        else stored |= GpuccRcgRootOff;
        stored &= ~GpuccRcgUpdate;
        *gpucc_slot(f, off) = stored;
        return 0;
    }
    if (off == GpuccPll1Mode || off == GpuccPll1L || off == GpuccPll1Frac) f->pll_touched = 1;
    *gpucc_slot(f, off) = value;
    return 0;
}

/* ---- the window pair and the waits --------------------------------------------------------------- */

typedef struct {
    GccFake gcc;
    GpuccFake gpucc;
    ShengGmuClockWindow gcc_window;
    ShengGmuClockWindow gpucc_window;
    unsigned waits;
    unsigned waited_us;
} Board;

static int board_wait(void *cookie, unsigned microseconds)
{
    Board *board = (Board *)cookie;
    ++board->waits;
    board->waited_us += microseconds;
    return 0;
}

static void board_init(Board *board)
{
    memset(board, 0, sizeof(*board));
    board->gcc.fail_read_at = -1;
    board->gcc.stuck_at = -1;

    board->gcc_window.base = 0;
    board->gcc_window.bytes = 0;
    board->gcc_window.io_cookie = &board->gcc;
    board->gcc_window.read32 = gcc_read;
    board->gcc_window.write32 = gcc_write;
    board->gcc_window.wait_cookie = board;
    board->gcc_window.wait_us = board_wait;

    board->gpucc_window.base = 0;
    board->gpucc_window.bytes = 0;
    board->gpucc_window.io_cookie = &board->gpucc;
    board->gpucc_window.read32 = gpucc_read;
    board->gpucc_window.write32 = gpucc_write;
    board->gpucc_window.wait_cookie = board;
    board->gpucc_window.wait_us = board_wait;
}

/* A cold board: every GCC branch off with CLK_OFF set, CX collapsed, GMU clock parked on TCXO. */
static void board_cold(Board *board)
{
    board_init(board);
    *gcc_slot(&board->gcc, GccCfgAhb) = GccClkOff;
    *gcc_slot(&board->gcc, GccMemnoc) = GccClkOff;
    *gcc_slot(&board->gcc, GccSnocDvm) = GccClkOff;
    *gcc_slot(&board->gcc, GccDdrssAxi) = GccClkOff;
    *gpucc_slot(&board->gpucc, GpuccCxGdscr) = 0x00222001u; /* SW_COLLAPSE */
    *gpucc_slot(&board->gpucc, GpuccCxGmuCbcr) = 0x00004220u;
    *gpucc_slot(&board->gpucc, GpuccGmuRcgCmd) = GpuccRcgRootOff;
}

/* ---- cases --------------------------------------------------------------------------------------- */

static void expect_cold_board(void)
{
    Board board;
    Sdm845GccResult branches;
    Sdm845GpuccResult clocks;
    ShengGmuPowerResult power;
    board_cold(&board);

    CHECK(ShengGmuClockPowerUp(&board.gcc_window, &board.gpucc_window, &branches, &clocks, &power) == 0);
    CHECK(power.gcc == Sdm845GccSuccess && power.gpucc == Sdm845GpuccSuccess);
    CHECK(power.gcc_ran && power.gpucc_ran && power.ready);

    /* Six branch votes across five registers: 0x52004 is written twice. */
    CHECK(board.gcc.writes == 6);
    CHECK(branches.all_on && branches.gpll0_on && branches.gpll0_div_on && branches.cfg_ahb_on &&
          branches.snoc_dvm_on && branches.memnoc_on && branches.ddrss_axi_on);

    /* CX out of collapse, 200 MHz row, both branches, and a read-back of the tree. */
    CHECK(clocks.cx_on && clocks.gmu_branch_on && clocks.cxo_branch_on);
    CHECK(clocks.rcg_programmed && clocks.rcg_on_known_source);
    CHECK(clocks.rcg_cfg_after == GpuccCfg200MHz);
    CHECK((*gpucc_slot(&board.gpucc, GpuccCxGdscr) & GpuccCxCollapse) == 0);
    CHECK((*gpucc_slot(&board.gpucc, GpuccCxGmuCbcr) & GpuccBitEnable) != 0);
    /* The cold start runs off GPLL0_DIV: PLL1 must not be touched at all. */
    CHECK(!board.gpucc.pll_touched);
    CHECK(!clocks.pll1_configured && !clocks.pll1_locked);
    /* Every poll went through the caller's wait. */
    CHECK(board.waits > 0u);
    CHECK(board.waited_us > 0u);
}

static void expect_gcc_failure_stops_before_gpucc(void)
{
    Board board;
    Sdm845GccResult branches;
    Sdm845GpuccResult clocks;
    ShengGmuPowerResult power;
    board_cold(&board);
    board.gcc.stuck_at = GccSnocDvm; /* the write latches, CLK_OFF never clears */

    CHECK(ShengGmuClockPowerUp(&board.gcc_window, &board.gpucc_window, &branches, &clocks, &power) != 0);
    CHECK(power.gcc == Sdm845GccTimeout);
    CHECK(power.gcc_ran && !power.gpucc_ran && !power.ready);
    /* The rule from package/Sdm845Gcc.h: nothing is programmed on top of a gated parent. */
    CHECK(board.gpucc.writes == 0);
    CHECK(board.gpucc.reads == 0);
    CHECK(*gpucc_slot(&board.gpucc, GpuccCxGdscr) == 0x00222001u);
    CHECK(!branches.all_on);
}

static void expect_gpucc_failure_is_reported_apart(void)
{
    Board board;
    Sdm845GccResult branches;
    Sdm845GpuccResult clocks;
    ShengGmuPowerResult power;
    board_cold(&board);
    board.gpucc.cx_never_on = 1; /* CX never reports PWR_ON: the domain wait runs out */

    CHECK(ShengGmuClockPowerUp(&board.gcc_window, &board.gpucc_window, &branches, &clocks, &power) != 0);
    CHECK(power.gcc == Sdm845GccSuccess);
    CHECK(power.gcc_ran && power.gpucc_ran && !power.ready);
    CHECK(power.gpucc != Sdm845GpuccSuccess);
    CHECK(!clocks.cx_on);
    /* The GCC votes still stand: they were not rolled back, and a caller can log both steps. */
    CHECK(branches.all_on);
}

static void expect_io_error_propagates(void)
{
    Board board;
    Sdm845GccResult branches;
    Sdm845GpuccResult clocks;
    ShengGmuPowerResult power;
    board_cold(&board);
    board.gcc.fail_read_at = GccMemnoc;

    CHECK(ShengGmuClockPowerUp(&board.gcc_window, &board.gpucc_window, &branches, &clocks, &power) != 0);
    CHECK(power.gcc == Sdm845GccIoError);
    CHECK(!power.gpucc_ran);
    CHECK(board.gpucc.writes == 0);
}

static void expect_missing_windows_are_argument(void)
{
    Board board;
    Sdm845GccResult branches;
    Sdm845GpuccResult clocks;
    ShengGmuPowerResult power;
    board_cold(&board);

    /* A null GPUCC window: refused before the GCC votes, so nothing is written anywhere. */
    CHECK(ShengGmuClockPowerUp(&board.gcc_window, 0, &branches, &clocks, &power) != 0);
    CHECK(power.gcc == Sdm845GccArgument && power.gpucc == Sdm845GpuccArgument);
    CHECK(!power.gcc_ran && !power.gpucc_ran);
    CHECK(board.gcc.writes == 0 && board.gpucc.writes == 0);

    /* An empty window (no base, no accessors) is refused the same way. */
    {
        ShengGmuClockWindow empty;
        memset(&empty, 0, sizeof(empty));
        CHECK(ShengGmuClockPowerUp(&empty, &board.gpucc_window, &branches, &clocks, &power) != 0);
        CHECK(power.gcc == Sdm845GccArgument);
        CHECK(board.gcc.writes == 0);
    }

    /* A missing result pointer is refused, and a missing branch/clock struct too. */
    CHECK(ShengGmuClockPowerUp(&board.gcc_window, &board.gpucc_window, &branches, &clocks, 0) != 0);
    CHECK(ShengGmuClockPowerUp(&board.gcc_window, &board.gpucc_window, 0, &clocks, &power) != 0);
    CHECK(ShengGmuClockPowerUp(&board.gcc_window, &board.gpucc_window, &branches, 0, &power) != 0);
    CHECK(!power.ready);
}

static void expect_base_only_window_is_bounds_checked(void)
{
    /* The hardware form: a base and a size, no accessors. The adapter's own accessors are used, and a
     * window that is too small for the last GCC register refuses instead of reading past it. */
    static uint32_t gcc_regs[GccBytes / 4];
    static uint32_t gpucc_regs[GpuccBytes / 4];
    ShengGmuClockWindow gcc;
    ShengGmuClockWindow gpucc;
    uint32_t value = 0;

    memset(gcc_regs, 0, sizeof(gcc_regs));
    memset(gpucc_regs, 0, sizeof(gpucc_regs));
    memset(&gcc, 0, sizeof(gcc));
    memset(&gpucc, 0, sizeof(gpucc));
    gcc.base = (volatile uint8_t *)gcc_regs;
    gcc.bytes = GccBytes;
    gpucc.base = (volatile uint8_t *)gpucc_regs;
    gpucc.bytes = GpuccBytes;

    CHECK(ShengGmuClockRead32(&gcc, GccCfgAhb, &value) == 0);
    CHECK(ShengGmuClockWrite32(&gcc, GccCfgAhb, GccClkOff) == 0);
    CHECK(ShengGmuClockRead32(&gcc, GccCfgAhb, &value) == 0 && value == GccClkOff);
    /* Unaligned, one byte short, and exactly at the end are all refused. */
    CHECK(ShengGmuClockRead32(&gcc, 2, &value) != 0);
    CHECK(ShengGmuClockRead32(&gcc, GccBytes - 2, &value) != 0);
    CHECK(ShengGmuClockWrite32(&gcc, GccBytes, 1) != 0);
    CHECK(ShengGmuClockRead32(&gcc, GccBytes - 4, &value) == 0);
    CHECK(ShengGmuClockRead32(0, 0, &value) != 0);
    CHECK(ShengGmuClockRead32(&gcc, 0, 0) != 0);

    /* A window whose size stops short of 0x71004 cannot vote the GCC branches: IoError, not Success. */
    gcc.bytes = 0x71000;
    {
        Sdm845GccResult branches;
        Sdm845GpuccResult clocks;
        ShengGmuPowerResult power;
        CHECK(ShengGmuClockPowerUp(&gcc, &gpucc, &branches, &clocks, &power) != 0);
        CHECK(power.gcc == Sdm845GccIoError);
        CHECK(!power.gpucc_ran);
    }
}

static void expect_no_wait_spins(void)
{
    Board board;
    Sdm845GccResult branches;
    Sdm845GpuccResult clocks;
    ShengGmuPowerResult power;
    board_cold(&board);
    /* A caller with no timer: the polls spin instead of waiting, and the run still completes. */
    board.gcc_window.wait_us = 0;
    board.gcc_window.wait_cookie = 0;
    board.gpucc_window.wait_us = 0;
    board.gpucc_window.wait_cookie = 0;

    CHECK(ShengGmuClockPowerUp(&board.gcc_window, &board.gpucc_window, &branches, &clocks, &power) == 0);
    CHECK(power.ready);
    CHECK(board.waits == 0);
    CHECK(branches.all_on && clocks.cx_on);
}

int main(void)
{
    expect_cold_board();
    expect_gcc_failure_stops_before_gpucc();
    expect_gpucc_failure_is_reported_apart();
    expect_io_error_propagates();
    expect_missing_windows_are_argument();
    expect_base_only_window_is_bounds_checked();
    expect_no_wait_spins();
    puts("sheng-gmu-clock: GCC before GPUCC, a gated parent stops the second window, the 200 MHz row "
         "without PLL1, and every refusal around them passed");
    return 0;
}
