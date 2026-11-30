/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "Sdm845GmuPlatform.h"

static const size_t pinned_window_bytes[Sdm845GmuWindows] = {
    SDM845_GMU_CORE_BYTES, SDM845_GMU_RSCC_BYTES, SDM845_GMU_PDC_BYTES, SDM845_GMU_PDC_SEQ_BYTES
};

static void sync_memory(void)
{
#if defined(__aarch64__)
    __asm__ __volatile__("dsb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static int extent_ok(const Sdm845GmuWindow *window, size_t pinned)
{
    if (!window->base || !window->bytes) {
        return 0;
    }
    if ((uintptr_t)window->base & 3u) {
        return 0;
    }
    if (window->bytes < pinned || (window->bytes & 3u)) {
        return 0;
    }
    return 1;
}

static int access_ok(const Sdm845GmuPlatform *platform, unsigned window, size_t at)
{
    const Sdm845GmuWindow *slot;
    if (!platform || window >= Sdm845GmuWindows) {
        return 0;
    }
    slot = &platform->windows[window];
    if (!slot->base || (at & 3u)) {
        return 0;
    }
    return at <= slot->bytes && slot->bytes - at >= 4u;
}

static int platform_read32(void *cookie, unsigned window, size_t at, uint32_t *value)
{
    Sdm845GmuPlatform *platform = cookie;
    const volatile uint32_t *word;
    if (!value || !access_ok(platform, window, at)) {
        return 1;
    }
    word = (const volatile uint32_t *)(uintptr_t)(platform->windows[window].base + at);
    *value = *word;
    ++platform->reads;
    return 0;
}

static int platform_write32(void *cookie, unsigned window, size_t at, uint32_t value)
{
    Sdm845GmuPlatform *platform = cookie;
    volatile uint32_t *word;
    if (!access_ok(platform, window, at)) {
        return 1;
    }
    word = (volatile uint32_t *)(uintptr_t)(platform->windows[window].base + at);
    *word = value;
    ++platform->writes;
    return 0;
}

static int platform_barrier(void *cookie)
{
    Sdm845GmuPlatform *platform = cookie;
    if (!platform) {
        return 1;
    }
    sync_memory();
    ++platform->barriers;
    return 0;
}

Sdm845GmuPlatformStatus Sdm845GmuPlatformBind(Sdm845GmuPlatform *platform, Sdm845GmuIo *out)
{
    unsigned window;
    if (!platform || !out) {
        return Sdm845GmuPlatformArgument;
    }
    for (window = 0; window < Sdm845GmuWindows; ++window) {
        if (!extent_ok(&platform->windows[window], pinned_window_bytes[window])) {
            return Sdm845GmuPlatformArgument;
        }
    }
    platform->reads = 0;
    platform->writes = 0;
    platform->barriers = 0;
    out->cookie = platform;
    for (window = 0; window < Sdm845GmuWindows; ++window) {
        out->bytes[window] = platform->windows[window].bytes;
    }
    out->read32 = platform_read32;
    out->write32 = platform_write32;
    out->barrier = platform_barrier;
    return Sdm845GmuPlatformSuccess;
}

Sdm845GmuPlatformStatus Sdm845GmuPlatformServices(
    Sdm845GmuPlatform *platform, void *cookie, int (*now_us)(void *, uint64_t *),
    int (*wait_us)(void *, unsigned), Sdm845GmuServices *out)
{
    if (!platform || !now_us || !wait_us || !out) {
        return Sdm845GmuPlatformArgument;
    }
    out->cookie = cookie;
    out->now_us = now_us;
    out->wait_us = wait_us;
    return Sdm845GmuPlatformSuccess;
}