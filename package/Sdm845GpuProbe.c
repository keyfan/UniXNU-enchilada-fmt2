/*
 * Sdm845GpuProbe.c -- assemble the four configs and run the bring-up once.
 */
#include "Sdm845GpuProbe.h"

#include <string.h>

/* The module minimums a flat window has to meet before the probe writes through it. They are the
 * Sdm845GpuAttach.h numbers (GCC 0x1f0000, GPUCC 0x9000, SMMU 0x10000), restated here because this
 * module takes the windows directly and must refuse a short one before the first stage runs. */
#define SDM845_GPU_PROBE_MIN_GCC   0x1f0000u
#define SDM845_GPU_PROBE_MIN_GPUCC 0x9000u
#define SDM845_GPU_PROBE_MIN_SMMU  0x10000u

static int plan_complete(const Sdm845GpuProbePlan *p)
{
    if (!p || !p->gmu_io || !p->gmu_services || !p->firmware || !p->arena || !p->startup || !p->limits ||
        !p->poll_budget) {
        return 0;
    }
    if (p->windows) {
        /* One call cannot mean two different windows: a plan that names the windows and an adapter
         * for the same device would leave the probe choosing which one the stages run against. */
        return !p->gcc && !p->gpucc && !p->smmu_io;
    }
    return p->gcc && p->gpucc && p->smmu_io;
}

/* One flat window per device: the address the board mapped and its size. Every access is checked
 * against that size first, so a stage that walks past its window reports an I/O error instead of
 * touching the next device, and a misaligned offset is refused because a volatile uint32_t access
 * has to be word aligned. */
typedef struct {
    volatile uint8_t *base;
    size_t bytes;
} FlatWindow;

/* Sdm845GccIo and friends carry one cookie, used by read32, write32, barrier and wait_us alike.
 * A flat adapter therefore cannot hand the register window to the accesses and the clock to
 * wait_us through the cookie: it has to reach the clock through the call, not the cookie. This is
 * the per-adapter context that makes that possible -- the window it reads and writes, plus the
 * caller's clock the modules delay through. */
typedef struct {
    FlatWindow window;
    void *clock_cookie;
    int (*clock_wait_us)(void *cookie, unsigned microseconds);
} FlatAdapter;

static int flat_in_bounds(const FlatWindow *window, size_t byte_offset)
{
    if (!window->base || (byte_offset & 3u) || byte_offset > window->bytes) {
        return 0;
    }
    return window->bytes - byte_offset >= 4u;
}

static int flat_read32(void *cookie, size_t byte_offset, uint32_t *value)
{
    const FlatAdapter *adapter = (const FlatAdapter *)cookie;
    if (!adapter || !value || !flat_in_bounds(&adapter->window, byte_offset)) {
        return -1;
    }
    *value = *(volatile uint32_t *)(adapter->window.base + byte_offset);
    return 0;
}

static int flat_write32(void *cookie, size_t byte_offset, uint32_t value)
{
    const FlatAdapter *adapter = (const FlatAdapter *)cookie;
    if (!adapter || !flat_in_bounds(&adapter->window, byte_offset)) {
        return -1;
    }
    *(volatile uint32_t *)(adapter->window.base + byte_offset) = value;
    return 0;
}

/* The modules' barriers order register writes; a flat window has nothing stronger to offer than a
 * compiler barrier, and the writes themselves are volatile device accesses. */
static int flat_barrier(void *cookie)
{
    (void)cookie;
    __asm__ __volatile__("" ::: "memory");
    return 0;
}

static int flat_wait_us(void *cookie, unsigned microseconds)
{
    const FlatAdapter *adapter = (const FlatAdapter *)cookie;
    if (!adapter || !adapter->clock_wait_us) {
        return -1;
    }
    return adapter->clock_wait_us(adapter->clock_cookie, microseconds);
}

/* Build the three adapters over the caller's windows. A window that is missing, smaller than its
 * module's minimum or not word aligned is refused here, which is the same check Sdm845GpuAttach
 * makes; the difference is only that this module has no driver to have made it first. */
static int build_windows(const Sdm845GpuProbeWindows *windows, Sdm845GccIo *gcc, FlatAdapter *gcc_adapter,
                         Sdm845GpuccIo *gpucc, FlatAdapter *gpucc_adapter, Sdm845GmuSmmuIo *smmu,
                         FlatAdapter *smmu_adapter)
{
    if (!windows || !windows->gcc || !windows->gpucc || !windows->smmu) {
        return 0;
    }
    if (!windows->now_us || !windows->wait_us) {
        return 0;
    }
    if (windows->gcc_bytes < SDM845_GPU_PROBE_MIN_GCC || ((uintptr_t)windows->gcc & 3u)) {
        return 0;
    }
    if (windows->gpucc_bytes < SDM845_GPU_PROBE_MIN_GPUCC || ((uintptr_t)windows->gpucc & 3u)) {
        return 0;
    }
    if (windows->smmu_bytes < SDM845_GPU_PROBE_MIN_SMMU || ((uintptr_t)windows->smmu & 3u)) {
        return 0;
    }

    gcc_adapter->window.base = (volatile uint8_t *)windows->gcc;
    gcc_adapter->window.bytes = windows->gcc_bytes;
    gpucc_adapter->window.base = (volatile uint8_t *)windows->gpucc;
    gpucc_adapter->window.bytes = windows->gpucc_bytes;
    smmu_adapter->window.base = (volatile uint8_t *)windows->smmu;
    smmu_adapter->window.bytes = windows->smmu_bytes;
    gcc_adapter->clock_cookie = windows->cookie;
    gcc_adapter->clock_wait_us = windows->wait_us;
    gpucc_adapter->clock_cookie = windows->cookie;
    gpucc_adapter->clock_wait_us = windows->wait_us;
    smmu_adapter->clock_cookie = windows->cookie;
    smmu_adapter->clock_wait_us = windows->wait_us;

    gcc->cookie = gcc_adapter;
    gcc->read32 = flat_read32;
    gcc->write32 = flat_write32;
    gcc->barrier = flat_barrier;
    gcc->wait_us = flat_wait_us;
    gpucc->cookie = gpucc_adapter;
    gpucc->read32 = flat_read32;
    gpucc->write32 = flat_write32;
    gpucc->barrier = flat_barrier;
    gpucc->wait_us = flat_wait_us;
    smmu->cookie = smmu_adapter;
    smmu->read32 = flat_read32;
    smmu->write32 = flat_write32;
    smmu->barrier = flat_barrier;
    smmu->wait_us = flat_wait_us;
    return 1;
}

Sdm845GpuProbeStatus Sdm845GpuProbe(const Sdm845GpuProbePlan *plan, const Sdm845GpuBringUpOps *ops,
                                    Sdm845GpuProbeResult *result)
{
    Sdm845GccIo flat_gcc;
    Sdm845GpuccIo flat_gpucc;
    Sdm845GmuSmmuIo flat_smmu;
    FlatAdapter flat_gcc_adapter, flat_gpucc_adapter, flat_smmu_adapter;
    const Sdm845GccIo *gcc_io;
    const Sdm845GpuccIo *gpucc_io;
    const Sdm845GmuSmmuIo *smmu_io;

    if (!result) return Sdm845GpuProbeArgument;
    memset(result, 0, sizeof *result);
    if (!plan_complete(plan)) {
        result->status = Sdm845GpuProbeArgument;
        return result->status;
    }

    if (plan->windows) {
        if (!build_windows(plan->windows, &flat_gcc, &flat_gcc_adapter, &flat_gpucc, &flat_gpucc_adapter,
                           &flat_smmu, &flat_smmu_adapter)) {
            result->status = Sdm845GpuProbeArgument;
            return result->status;
        }
        gcc_io = &flat_gcc;
        gpucc_io = &flat_gpucc;
        smmu_io = &flat_smmu;
    } else {
        gcc_io = plan->gcc;
        gpucc_io = plan->gpucc;
        smmu_io = plan->smmu_io;
    }

    result->board_status = Sdm845GmuBoardArenaInit(plan->arena, plan->arena_bytes, plan->firmware,
                                                   plan->firmware_bytes, plan->poll_budget, &result->config);
    if (result->board_status != Sdm845GmuBoardConfigSuccess) {
        result->status = Sdm845GpuProbeBoardConfig;
        return result->status;
    }

    /* A caller with an arena but no walker names a pool instead of a root: build the tables from
     * the config the board just assembled, so the context and the leaves come from one arena rather
     * than from two ideas of it.  The MAIR index the leaves select has to be the one MAIR0 describes,
     * or the CPU would write back through an attribute the translation unit does not name. */
    uint64_t ttbr0 = plan->ttbr0;
    if (!ttbr0 && plan->smmu_pool) {
        Sdm845GmuSmmuTableArena pool;
        size_t mapped = 0;

        pool.pool = plan->smmu_pool;
        pool.pool_bytes = plan->smmu_pool_bytes;
        pool.pool_physical = plan->smmu_pool_physical ? plan->smmu_pool_physical
                                                     : (uint64_t)(uintptr_t)plan->smmu_pool;
        if (Sdm845GmuSmmuTableFromConfig(&pool, &result->config, &mapped, &result->table) !=
                Sdm845GmuSmmuTableSuccess || !mapped) {
            result->status = Sdm845GpuProbeSmmuTable;
            return result->status;
        }
        result->table_built = 1u;
        ttbr0 = result->table.root_physical;
    }

    /* Neither a root nor a pool: a context installed with a zero TTBR0 translates nothing, so the
     * probe refuses it here instead of programming a bank the firmware would fault through. */
    if (!ttbr0) {
        result->status = Sdm845GpuProbeSmmuConfig;
        return result->status;
    }

    if (!Sdm845GmuSmmuConfiguration(ttbr0, plan->smmu_sid, plan->smmu_cbndx, &result->smmu)) {
        result->status = Sdm845GpuProbeSmmuConfig;
        return result->status;
    }

    if (result->table_built &&
        (result->table.mair0 & 0x0000ff00u) != (result->smmu.mair0 & 0x0000ff00u)) {
        result->status = Sdm845GpuProbeSmmuTable;
        return result->status;
    }

    /* [LOCAL] the device is ours: the cold start's Busy check reads the reset and queue state, so a
     * second probe on the same structure has to look busy, not freshly zeroed. */
    result->device.io = *plan->gmu_io;
    result->device.services = *plan->gmu_services;

    Sdm845GpuBringUpConfig config = {
        gcc_io, gpucc_io, smmu_io, &result->device, &result->config,
        plan->startup, plan->limits, &result->smmu
    };
    Sdm845GpuBringUpStatus status = Sdm845GpuBringUp(&config, ops ? ops : &Sdm845GpuBringUpDefaultOps,
                                                    &result->bringup);
    result->status = status == Sdm845GpuBringUpSuccess ? Sdm845GpuProbeSuccess : Sdm845GpuProbeBringUp;
    return result->status;
}