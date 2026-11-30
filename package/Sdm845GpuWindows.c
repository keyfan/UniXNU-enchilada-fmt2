/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Bind the six GPU address windows to the board modules' callback tables. */
#include "Sdm845GpuWindows.h"
#include "Sdm845GmuPlatform.h"
#include <string.h>

static void sync_memory(void)
{
#if defined(__aarch64__)
    __asm__ __volatile__("dsb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static int access_ok(const Sdm845GpuWindowSet *set, unsigned index, size_t at, const void *value)
{
    const Sdm845GpuAddrWindow *window;

    if (set == 0 || index >= 3 || value == 0)
        return 0;
    window = &set->window[index];
    if (window->base == 0 || (at & 3u) != 0)
        return 0;
    if (at > window->bytes || window->bytes - at < 4)
        return 0;
    return 1;
}

static int adapter_read32(void *cookie, size_t at, uint32_t *value)
{
    Sdm845GpuWindowAdapter *adapter = cookie;
    Sdm845GpuWindowSet *set;

    if (adapter == 0 || adapter->set == 0)
        return 1;
    set = adapter->set;
    if (!access_ok(set, adapter->index, at, value))
        return 1;
    *value = *(volatile const uint32_t *)(const void *)(set->window[adapter->index].base + at);
    set->reads[adapter->index]++;
    return 0;
}

static int adapter_write32(void *cookie, size_t at, uint32_t value)
{
    Sdm845GpuWindowAdapter *adapter = cookie;
    Sdm845GpuWindowSet *set;

    if (adapter == 0 || adapter->set == 0)
        return 1;
    set = adapter->set;
    if (!access_ok(set, adapter->index, at, &value))
        return 1;
    *(volatile uint32_t *)(void *)(set->window[adapter->index].base + at) = value;
    set->writes[adapter->index]++;
    return 0;
}

static int adapter_barrier(void *cookie)
{
    Sdm845GpuWindowAdapter *adapter = cookie;

    if (adapter == 0 || adapter->set == 0)
        return 1;
    sync_memory();
    adapter->set->barriers++;
    return 0;
}

static int adapter_wait_us(void *cookie, unsigned microseconds)
{
    Sdm845GpuWindowAdapter *adapter = cookie;
    Sdm845GpuWindowSet *set;

    if (adapter == 0 || adapter->set == 0)
        return 1;
    set = adapter->set;
    if (set->services.wait_us == 0 || set->services.cookie == 0)
        return 1;
    set->waits++;
    return set->services.wait_us(set->services.cookie, microseconds);
}

static int window_ok(const Sdm845GpuAddrWindow *window, size_t minimum)
{
    if (window->base == 0)
        return 0;
    if (((uintptr_t)window->base & 3u) != 0)
        return 0;
    if (window->bytes < minimum)
        return 0;
    if ((window->bytes & 3u) != 0)
        return 0;
    return 1;
}

Sdm845GpuWindowsStatus Sdm845GpuWindowsBind(const Sdm845GpuAddrWindow windows[Sdm845GpuWindowCount],
                                           void *clock_cookie,
                                           int (*now_us)(void *, uint64_t *),
                                           int (*wait_us)(void *, unsigned),
                                           Sdm845GpuWindowSet *set)
{
    /* The three clock/SMMU windows are checked here against their pinned minima; the four GMU
     * windows are checked by Sdm845GmuPlatformBind below, which pins 0x30000/0xd000/0x10000/0x10000. */
    static const size_t minimum[3] = {
        SDM845_GPU_GCC_MIN_BYTES, SDM845_GPU_GPUCC_MIN_BYTES, SDM845_GPU_SMMU_MIN_BYTES
    };
    Sdm845GmuPlatform platform;
    Sdm845GmuIo gmu;
    Sdm845GmuServices services;
    unsigned index;

    if (windows == 0 || set == 0 || clock_cookie == 0 || now_us == 0 || wait_us == 0)
        return Sdm845GpuWindowsArgument;
    for (index = 0; index < 3; index++)
        if (!window_ok(&windows[index], minimum[index]))
            return Sdm845GpuWindowsArgument;

    memset(&platform, 0, sizeof(platform));
    for (index = 0; index < Sdm845GmuWindows; index++) {
        platform.windows[index].base = windows[Sdm845GpuWindowGmuCore + index].base;
        platform.windows[index].bytes = windows[Sdm845GpuWindowGmuCore + index].bytes;
    }
    if (Sdm845GmuPlatformBind(&platform, &gmu) != Sdm845GmuPlatformSuccess)
        return Sdm845GpuWindowsGmu;
    if (Sdm845GmuPlatformServices(&platform, clock_cookie, now_us, wait_us, &services) !=
        Sdm845GmuPlatformSuccess)
        return Sdm845GpuWindowsGmu;

    memset(set, 0, sizeof(*set));
    for (index = 0; index < Sdm845GpuWindowCount; index++)
        set->window[index] = windows[index];
    for (index = 0; index < 3; index++) {
        set->adapter[index].set = set;
        set->adapter[index].index = index;
    }
    set->gcc.cookie = &set->adapter[Sdm845GpuWindowGcc];
    set->gcc.read32 = adapter_read32;
    set->gcc.write32 = adapter_write32;
    set->gcc.barrier = adapter_barrier;
    set->gcc.wait_us = adapter_wait_us;
    set->gpucc.cookie = &set->adapter[Sdm845GpuWindowGpucc];
    set->gpucc.read32 = adapter_read32;
    set->gpucc.write32 = adapter_write32;
    set->gpucc.barrier = adapter_barrier;
    set->gpucc.wait_us = adapter_wait_us;
    set->smmu.cookie = &set->adapter[Sdm845GpuWindowAdrenoSmmu];
    set->smmu.read32 = adapter_read32;
    set->smmu.write32 = adapter_write32;
    set->smmu.barrier = adapter_barrier;
    set->smmu.wait_us = adapter_wait_us;
    set->gmu_platform = platform;
    set->gmu = gmu;
    set->gmu.cookie = &set->gmu_platform;
    set->services = services;
    return Sdm845GpuWindowsSuccess;
}