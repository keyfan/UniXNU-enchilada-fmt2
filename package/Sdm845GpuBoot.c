/*
 * Sdm845GpuBoot.c -- the board's GPU entry: the policy Sdm845GpuProbe refuses to guess.
 */
#include "Sdm845GpuBoot.h"

#include <string.h>

Sdm845GpuProbeStatus Sdm845GpuBootPlanInit(const Sdm845GpuBootPlan *boot, Sdm845GpuProbePlan *probe)
{
    if (!probe) return Sdm845GpuProbeArgument;
    memset(probe, 0, sizeof *probe);
    if (!boot) return Sdm845GpuProbeArgument;
    if (!boot->firmware || boot->firmware_bytes != SDM845_GPU_BOOT_FIRMWARE_BYTES)
        return Sdm845GpuProbeArgument;
    if (!boot->gcc || !boot->gpucc || !boot->gmu_io || !boot->gmu_services || !boot->smmu_io)
        return Sdm845GpuProbeArgument;
    if (!boot->arena || !boot->arena_bytes || !boot->startup || !boot->limits)
        return Sdm845GpuProbeArgument;

    probe->gcc = boot->gcc;
    probe->gpucc = boot->gpucc;
    probe->gmu_io = boot->gmu_io;
    probe->gmu_services = boot->gmu_services;
    probe->smmu_io = boot->smmu_io;
    probe->firmware = boot->firmware;
    probe->firmware_bytes = boot->firmware_bytes;
    probe->arena = boot->arena;
    probe->arena_bytes = boot->arena_bytes;
    probe->ttbr0 = boot->ttbr0;
    probe->smmu_pool = boot->smmu_pool;
    probe->smmu_pool_bytes = boot->smmu_pool_bytes;
    probe->smmu_pool_physical = boot->smmu_pool_physical;
    probe->startup = boot->startup;
    probe->limits = boot->limits;
    probe->poll_budget = boot->poll_budget ? boot->poll_budget : SDM845_GPU_BOOT_POLL_BUDGET;
    probe->smmu_sid = SDM845_GPU_BOOT_SMMU_SID;
    probe->smmu_cbndx = SDM845_GPU_BOOT_CBNDX;
    return Sdm845GpuProbeSuccess;
}

Sdm845GpuProbeStatus Sdm845GpuBoot(const Sdm845GpuBootPlan *boot, Sdm845GpuProbeResult *result)
{
    if (!result) return Sdm845GpuProbeArgument;

    Sdm845GpuProbePlan probe;
    Sdm845GpuProbeStatus status = Sdm845GpuBootPlanInit(boot, &probe);
    if (status != Sdm845GpuProbeSuccess) {
        memset(result, 0, sizeof *result);
        result->status = status;
        return status;
    }
    return Sdm845GpuProbe(&probe, 0, result);
}
