/*
 * Sdm845GpuProbe.c -- assemble the four configs and run the bring-up once.
 */
#include "Sdm845GpuProbe.h"

#include <string.h>

static int plan_complete(const Sdm845GpuProbePlan *p)
{
    return p && p->gcc && p->gpucc && p->gmu_io && p->gmu_services && p->smmu_io && p->firmware &&
           p->arena && p->startup && p->limits && p->poll_budget;
}

Sdm845GpuProbeStatus Sdm845GpuProbe(const Sdm845GpuProbePlan *plan, const Sdm845GpuBringUpOps *ops,
                                    Sdm845GpuProbeResult *result)
{
    if (!result) return Sdm845GpuProbeArgument;
    memset(result, 0, sizeof *result);
    if (!plan_complete(plan)) {
        result->status = Sdm845GpuProbeArgument;
        return result->status;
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
        plan->gcc, plan->gpucc, plan->smmu_io, &result->device, &result->config,
        plan->startup, plan->limits, &result->smmu
    };
    Sdm845GpuBringUpStatus status = Sdm845GpuBringUp(&config, ops ? ops : &Sdm845GpuBringUpDefaultOps,
                                                    &result->bringup);
    result->status = status == Sdm845GpuBringUpSuccess ? Sdm845GpuProbeSuccess : Sdm845GpuProbeBringUp;
    return result->status;
}