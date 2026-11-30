/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Sdm845GpuStart.c -- cold start, then GX, then the first perf vote, in that order. */
#include "Sdm845GpuStart.h"

static Sdm845GpuProbeStatus default_boot(const Sdm845GpuBootPlan *boot, Sdm845GpuProbeResult *result)
{
    return Sdm845GpuBoot(boot, result);
}

static Sdm845GmuStatus default_power_gx(Sdm845GmuDevice *device, unsigned perf_index,
                                        Sdm845GmuGxResult *result)
{
    return Sdm845GmuPowerGx(device, perf_index, result);
}

static Sdm845GmuStatus default_set_freq(Sdm845GmuDevice *device, unsigned perf_index,
                                        Sdm845GmuGxResult *result)
{
    return Sdm845GmuSetFreq(device, perf_index, result);
}

static int ops_complete(const Sdm845GpuStartOps *ops)
{
    return ops->boot != 0 && ops->power_gx != 0 && ops->set_freq != 0;
}

static int ops_empty(const Sdm845GpuStartOps *ops)
{
    return ops->boot == 0 && ops->power_gx == 0 && ops->set_freq == 0;
}

static Sdm845GpuStartStatus finish(Sdm845GpuStartResult *result, Sdm845GpuStartStatus status)
{
    result->status = status;
    return status;
}

Sdm845GpuStartStatus Sdm845GpuStart(const Sdm845GpuStartPlan *plan, const Sdm845GpuStartOps *ops,
                                    Sdm845GpuStartResult *result)
{
    Sdm845GpuStartOps defaults = {default_boot, default_power_gx, default_set_freq};
    Sdm845GpuStartOps steps;
    Sdm845GpuProbeStatus boot_status;
    Sdm845GmuStatus step_status;
    unsigned perf_index;

    if (!result) {
        return Sdm845GpuStartArgument;
    }
    *result = (Sdm845GpuStartResult){0};
    if (!plan || !plan->boot) {
        return finish(result, Sdm845GpuStartArgument);
    }
    if (ops) {
        if (!ops_complete(ops) && !ops_empty(ops)) {
            return finish(result, Sdm845GpuStartArgument);
        }
        steps = ops_complete(ops) ? *ops : defaults;
    } else {
        steps = defaults;
    }
    perf_index = plan->perf_index ? plan->perf_index : SDM845_GPU_START_PERF_INDEX;
    if (perf_index > SDM845_GPU_START_PERF_INDEX) {
        return finish(result, Sdm845GpuStartArgument);
    }

    boot_status = steps.boot(plan->boot, &result->probe);
    if (boot_status != Sdm845GpuProbeSuccess) {
        return finish(result, Sdm845GpuStartBoot);
    }
    step_status = steps.power_gx(&result->probe.device, perf_index, &result->power);
    if (step_status != Sdm845GmuSuccess) {
        return finish(result, Sdm845GpuStartPower);
    }
    if (!result->power.gx_on) {
        return finish(result, Sdm845GpuStartPower);
    }
    step_status = steps.set_freq(&result->probe.device, perf_index, &result->freq);
    if (step_status != Sdm845GmuSuccess) {
        return finish(result, Sdm845GpuStartFreq);
    }
    return finish(result, Sdm845GpuStartSuccess);
}

const char *Sdm845GpuStartStatusName(Sdm845GpuStartStatus status)
{
    switch (status) {
    case Sdm845GpuStartSuccess:
        return "success";
    case Sdm845GpuStartArgument:
        return "argument";
    case Sdm845GpuStartBoot:
        return "boot";
    case Sdm845GpuStartPower:
        return "power";
    case Sdm845GpuStartFreq:
        return "freq";
    }
    return "unknown";
}
