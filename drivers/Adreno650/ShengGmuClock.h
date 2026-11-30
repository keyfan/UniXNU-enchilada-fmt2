/*
 * ShengGmuClock.h -- the two clock windows the GMU cold start runs behind, and the order it needs them in.
 *
 * The GPU's register window is not enough to start the GMU. Before any GMU register is written, the
 * kernel clock controller has to vote the six GPU branches on (gcc 0x52004 / 0x71004 / 0x7100c /
 * 0x71018 / 0x44038) and the GPU clock controller has to bring CX out of collapse, program
 * gmu_clk_src to 200 MHz and enable the two GPUCC branches. package/Sdm845Gcc.c and
 * package/Sdm845Gpucc.c do exactly that and are host-tested, but the driver never calls them:
 * NativeAdrenoService.cpp binds the GMU window and then walks into the SMMU and the cold start, so on
 * a real machine the first GMU write would land on a clock that is still gated. Nothing in the driver
 * looks wrong -- those writes are simply the first ones to a block that was never enabled.
 *
 * This header is the join. It owns no register and no policy: it adapts one caller-supplied window
 * into the two I/O shapes the board modules expect and runs them in the only order that is honest:
 *
 *   1. GCC: six branches, parent before child. A branch that never reports halt-clear is a Timeout, and
 *      package/Sdm845Gcc.h says the caller must not program GPUCC on top of it, so this returns
 *      without touching the second window.
 *   2. GPUCC: CX GDSC, gmu_clk_src = 200 MHz, gpu_cc_cx_gmu_clk, gpu_cc_cxo_clk, then a read-back.
 *
 * The 500 MHz row is not used: it needs gpu_cc_pll1 programmed and the cold start does not
 * (SDM845_GPUCC_GMU_CFG_200MHZ off GPLL0_DIV is the row the GMU boots at), so this never calls
 * Sdm845GpuccConfigurePll1 and never writes a PLL1 register.
 *
 * Neither window is a GMU window: GCC is 0x100000+0x1f0000 and GPUCC is 0x5090000+0x9000, both
 * measured, and neither is one of the five ShengGmuIo windows the driver binds. That is why the caller
 * passes them explicitly instead of this header deriving them.
 *
 * A window carries either a CPU base (this header then does the bounds-checked raw access) or its own
 * accessors. The second form exists because a host test cannot make a plain array behave like a clock
 * controller: a halt poll reads a register the write path never touches, so the fakes have to be
 * reachable. On hardware the driver passes a base and nothing else.
 *
 * The wait is the caller's too: `wait_us`/`wait_cookie` serve every halt poll, and a caller with no
 * timer passes both as null, in which case a poll spins. Every wait here is bounded by the module's own
 * budget (200 x 10 us for the GCC branches, up to 100000 x 10 us for the CX domain), so a spin is a
 * boot-time stall, not a hang -- but pass the GMU services' wait_us whenever there is one.
 *
 * The board modules own their own result structs: this takes pointers to them rather than embedding
 * copies, because zero-initialising a copy is not expressible in both C and C++ under -Werror
 * (`{0}` is a missing-field-initializer error in C++, `(T){0}` is a GNU extension there).
 */
#ifndef SHENG_GMU_CLOCK_H
#define SHENG_GMU_CLOCK_H

#include <stddef.h>
#include <stdint.h>

#include "Sdm845Gcc.h"
#include "Sdm845Gpucc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One clock-controller window. Either `base` (+ `bytes`) or both accessors must be set; the accessors
 * win when present. The cookie passed to them is `io_cookie`, which is the window itself when the
 * caller leaves it null, so nothing is allocated and nothing outlives the call. */
typedef struct {
    volatile uint8_t *base;
    size_t bytes;
    void *io_cookie;
    int (*read32)(void *cookie, size_t byte_offset, uint32_t *value);
    int (*write32)(void *cookie, size_t byte_offset, uint32_t value);
    void *wait_cookie;
    int (*wait_us)(void *cookie, unsigned microseconds);
} ShengGmuClockWindow;

/* Which steps ran and what each reported, so a caller can log one line per boot and name the step that
 * refused. */
typedef struct {
    Sdm845GccStatus gcc;
    Sdm845GpuccStatus gpucc;
    unsigned gcc_ran : 1;
    unsigned gpucc_ran : 1;
    unsigned ready : 1; /* both steps returned Success */
} ShengGmuPowerResult;

/* Bounds-checked 32-bit access on a window that carries a base; non-zero on a refusal, like every
 * other callback in this port. */
static inline int ShengGmuClockRawRead32(void *cookie, size_t at, uint32_t *value)
{
    const ShengGmuClockWindow *window = (const ShengGmuClockWindow *)cookie;
    if (!window || !value || !window->base) return -1;
    if ((at & 3u) != 0u || at > window->bytes || window->bytes - at < 4u) return -1;
    *value = *(volatile const uint32_t *)(window->base + at);
    return 0;
}

static inline int ShengGmuClockRawWrite32(void *cookie, size_t at, uint32_t value)
{
    const ShengGmuClockWindow *window = (const ShengGmuClockWindow *)cookie;
    if (!window || !window->base) return -1;
    if ((at & 3u) != 0u || at > window->bytes || window->bytes - at < 4u) return -1;
    *(volatile uint32_t *)(window->base + at) = value;
    return 0;
}

static inline int ShengGmuClockRead32(void *cookie, size_t at, uint32_t *value)
{
    const ShengGmuClockWindow *window = (const ShengGmuClockWindow *)cookie;
    if (window && window->read32) return window->read32(window->io_cookie ? window->io_cookie : cookie, at, value);
    return ShengGmuClockRawRead32(cookie, at, value);
}

static inline int ShengGmuClockWrite32(void *cookie, size_t at, uint32_t value)
{
    const ShengGmuClockWindow *window = (const ShengGmuClockWindow *)cookie;
    if (window && window->write32)
        return window->write32(window->io_cookie ? window->io_cookie : cookie, at, value);
    return ShengGmuClockRawWrite32(cookie, at, value);
}

static inline int ShengGmuClockBarrier(void *cookie)
{
    (void)cookie;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return 0;
}

static inline int ShengGmuClockWait(void *cookie, unsigned microseconds)
{
    const ShengGmuClockWindow *window = (const ShengGmuClockWindow *)cookie;
    if (window && window->wait_us) return window->wait_us(window->wait_cookie, microseconds);
    /* A volatile loop counter is deprecated in C++20 and rejected by clang 18's
     * -Wdeprecated-volatile; the fence inside the loop is what keeps it from
     * being folded away. */
    for (unsigned spin = 0; spin < microseconds; ++spin) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }
    return 0;
}

/* A window is usable when it has a base or both accessors. */
static inline int ShengGmuClockUsable(const ShengGmuClockWindow *window)
{
    if (!window) return 0;
    if (window->base) return 1;
    return window->read32 && window->write32 ? 1 : 0;
}

/* The two adapter shapes. An unusable window yields an I/O whose callbacks are null, which both modules
 * refuse with Argument before any register is read. */
static inline Sdm845GccIo ShengGmuGccIo(const ShengGmuClockWindow *window)
{
    Sdm845GccIo built;
    const int usable = ShengGmuClockUsable(window);
    built.cookie = (void *)window;
    built.read32 = usable ? ShengGmuClockRead32 : 0;
    built.write32 = usable ? ShengGmuClockWrite32 : 0;
    built.barrier = usable ? ShengGmuClockBarrier : 0;
    built.wait_us = usable ? ShengGmuClockWait : 0;
    return built;
}

static inline Sdm845GpuccIo ShengGmuGpuccIo(const ShengGmuClockWindow *window)
{
    Sdm845GpuccIo built;
    const int usable = ShengGmuClockUsable(window);
    built.cookie = (void *)window;
    built.read32 = usable ? ShengGmuClockRead32 : 0;
    built.write32 = usable ? ShengGmuClockWrite32 : 0;
    built.barrier = usable ? ShengGmuClockBarrier : 0;
    built.wait_us = usable ? ShengGmuClockWait : 0;
    return built;
}

/* GCC first, then GPUCC, and GPUCC only if GCC finished. `branches` and `clocks` are the board
 * modules' own result structs, filled by them; they are required because this header cannot know how
 * to zero them in both languages. Returns 0 only when both steps succeeded. */
static inline int ShengGmuClockPowerUp(const ShengGmuClockWindow *gcc, const ShengGmuClockWindow *gpucc,
                                      Sdm845GccResult *branches, Sdm845GpuccResult *clocks,
                                      ShengGmuPowerResult *result)
{
    if (!result) return -1;
    result->gcc = Sdm845GccSuccess;
    result->gpucc = Sdm845GpuccSuccess;
    result->gcc_ran = 0u;
    result->gpucc_ran = 0u;
    result->ready = 0u;
    if (!ShengGmuClockUsable(gcc) || !ShengGmuClockUsable(gpucc) || !branches || !clocks) {
        result->gcc = Sdm845GccArgument;
        result->gpucc = Sdm845GpuccArgument;
        return -1;
    }
    const Sdm845GccIo gcc_io = ShengGmuGccIo(gcc);
    result->gcc_ran = 1u;
    result->gcc = Sdm845GccEnableGpu(&gcc_io, branches);
    if (result->gcc != Sdm845GccSuccess) {
        /* package/Sdm845Gcc.h: a branch that never halted is not a warning. Programming GPUCC on top
         * of a gated parent is how a port ends up with a clock tree that looks configured and is not. */
        return -1;
    }
    const Sdm845GpuccIo gpucc_io = ShengGmuGpuccIo(gpucc);
    result->gpucc_ran = 1u;
    result->gpucc = Sdm845GpuccBringUp(&gpucc_io, clocks);
    if (result->gpucc != Sdm845GpuccSuccess) return -1;
    result->ready = 1u;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif
