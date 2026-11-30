/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Smoke test for ShengGmuPower.h: the two entry points must translate a ShengGmuDevice into the board's device and
 * back, refuse before touching a register, and carry the fastest OPP index. It builds as C and as C++, because the
 * driver file that will call it is C++. The full PowerGx sequence against a fake GMU lives in package/test_sdm845gmu.c;
 * this file proves the join, not the sequence. */
#include "ShengGmuPower.h"

static uint32_t g_words[0x1000];

static int read32(void *cookie, unsigned window, size_t at, uint32_t *out)
{
    (void)cookie; (void)window;
    if (at + 4u > sizeof(g_words)) return 1;
    *out = g_words[at >> 2];
    return 0;
}

static int write32(void *cookie, unsigned window, size_t at, uint32_t value)
{
    (void)cookie; (void)window;
    if (at + 4u > sizeof(g_words)) return 1;
    g_words[at >> 2] = value;
    return 0;
}

static int barrier(void *cookie) { (void)cookie; return 0; }
static int now_us(void *cookie, uint64_t *out) { (void)cookie; *out = 0; return 0; }
static int wait_us(void *cookie, unsigned us) { (void)cookie; (void)us; return 0; }

int main(void)
{
    ShengGmuDevice device = SHENG_GMU_ZERO(ShengGmuDevice);
    Sdm845GmuGxResult gx = SHENG_GMU_ZERO(Sdm845GmuGxResult);
    ShengGmuStatus status;

    /* The index is the fastest OPP, which is what a6xx_gmu_pwrlevels_probe leaves in current_perf_index
     * (nr_gpu_freqs - 1 over a table whose last level is 710 MHz), not a middle one. */
    if (SHENG_GMU_BOOT_PERF_INDEX != 7u) return 1;

    device.io.cookie = 0;
    device.io.bytes[ShengGmuCore] = sizeof(g_words);
    device.io.bytes[ShengGmuRscc] = sizeof(g_words);
    device.io.bytes[ShengGmuPdc] = sizeof(g_words);
    device.io.read32 = read32;
    device.io.write32 = write32;
    device.io.barrier = barrier;
    device.services.cookie = 0;
    device.services.sha256 = 0;
    device.services.now_us = now_us;
    device.services.wait_us = wait_us;

    /* Refusals come before any translation, so a missing argument cannot reach a register. */
    if (ShengGmuPowerGx(0, SHENG_GMU_BOOT_PERF_INDEX, &gx) != ShengGmuArgument) return 1;
    if (ShengGmuPowerGx(&device, SHENG_GMU_BOOT_PERF_INDEX, 0) != ShengGmuArgument) return 1;
    if (ShengGmuSetFreq(0, 4, &gx) != ShengGmuArgument) return 1;
    if (ShengGmuSetFreq(&device, 4, 0) != ShengGmuArgument) return 1;

    /* A device that never completed a cold start is refused by the board with StateMismatch, and the join must pass
     * that through unchanged rather than inventing its own status. */
    status = ShengGmuPowerGx(&device, SHENG_GMU_BOOT_PERF_INDEX, &gx);
    if (status != ShengGmuStateMismatch) return 1;
    if (gx.gx_on || gx.gx_before || gx.gx_after || gx.vote_status || gx.oob_polls) return 1;
    status = ShengGmuSetFreq(&device, 4, &gx);
    if (status != ShengGmuStateMismatch) return 1;

    /* An out-of-range level is the board's Argument, on both paths. */
    if (ShengGmuPowerGx(&device, 0, &gx) != ShengGmuArgument) return 1;
    if (ShengGmuPowerGx(&device, 8, &gx) != ShengGmuArgument) return 1;
    if (ShengGmuSetFreq(&device, 0, &gx) != ShengGmuArgument) return 1;
    if (ShengGmuSetFreq(&device, 8, &gx) != ShengGmuArgument) return 1;

    /* State the board owns has to survive the crossing: a poisoned device stays poisoned, which is what keeps a
     * second attempt from re-entering a sequence the firmware has already seen. */
    device.poisoned = 1;
    if (ShengGmuPowerGx(&device, SHENG_GMU_BOOT_PERF_INDEX, &gx) != ShengGmuPoisoned) return 1;
    if (ShengGmuSetFreq(&device, 4, &gx) != ShengGmuPoisoned) return 1;
    if (!device.poisoned) return 1;
    device.poisoned = 0;

    /* No register was touched by any refusal above. */
    for (unsigned index = 0; index < sizeof(g_words) / sizeof(g_words[0]); ++index)
        if (g_words[index]) return 1;
    return 0;
}
