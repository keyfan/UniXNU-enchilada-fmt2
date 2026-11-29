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

    if (!Sdm845GmuSmmuConfiguration(plan->ttbr0, plan->smmu_sid, plan->smmu_cbndx, &result->smmu)) {
        result->status = Sdm845GpuProbeSmmuConfig;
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