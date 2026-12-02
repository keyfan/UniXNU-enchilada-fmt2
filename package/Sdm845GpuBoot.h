/*
 * Sdm845GpuBoot.h -- the board's one named GPU entry, and the two numbers nobody else may guess.
 *
 * Sdm845GpuProbe joins the four stages, but its caller still has to know the firmware image's
 * exact length and which SMMU context the board measured for the GMU.  Both are board facts, and
 * both have already been written down twice in this repository (the generated image is
 * 32768 bytes, the context is SID 4 / CBNDX 0).  This module is the single place that says them:
 *
 *   - the firmware image is exactly SDM845_GPU_BOOT_FIRMWARE_BYTES; a caller that passes anything
 *     else gets an Argument refusal before a single register is touched,
 *   - the SMMU context is the board's measured one, the same pair Sdm845GpuProbe documents,
 *   - a caller that leaves poll_budget zero gets SDM845_GPU_BOOT_POLL_BUDGET, which is the cold
 *     start's own budget expressed once instead of at every call site, and which the board
 *     config gate accepts.
 *
 * The entry does not own the register windows: they come from the caller's Sdm845Gcc/Sdm845Gpucc/
 * Sdm845Gmu/Sdm845GmuSmmuIo, because only the kernel knows what it mapped.  It owns the policy.
 */
#ifndef SDM845_GPU_BOOT_H
#define SDM845_GPU_BOOT_H

#include <stdint.h>

#include "Sdm845Gcc.h"
#include "Sdm845GpuProbe.h"
#include "Sdm845Gmu.h"
#include "Sdm845GmuBoardConfig.h"
#include "Sdm845GmuSmmu.h"
#include "Sdm845Gpucc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* firmware/a630_gmu.bin, the image the GMU loads before its first HFI command. */
#define SDM845_GPU_BOOT_FIRMWARE_BYTES 32768u
/* The context Sdm845GpuSmmuConfiguration installs: the GMU's stream id and the first CBNDX. */
#define SDM845_GPU_BOOT_SMMU_SID 4u
#define SDM845_GPU_BOOT_CBNDX 0u
/* Sdm845GmuColdStart's poll budget for the ten startup messages.  The budget is a READ
 * COUNT at Sdm845Gmu's 100 us interval, and its own 10000 us wall clock caps the useful
 * count at 10000/100 + 1 = 101, which is also what Linux's gmu_poll_timeout(.., 100, 10000)
 * reaches.  200000 was a number that meant "no limit" written where a count was expected:
 * Sdm845GmuBoardConfigInit refuses anything above 1024, so a caller that left the field
 * zero got a PollBudget refusal before a single register was touched.  The number itself
 * is Sdm845Gmu.h's, so this header cannot drift from the cold start it feeds. */
#define SDM845_GPU_BOOT_POLL_BUDGET SDM845_GMU_POLL_BUDGET

typedef struct {
    const Sdm845GccIo *gcc;
    const Sdm845GpuccIo *gpucc;
    const Sdm845GmuIo *gmu_io;
    const Sdm845GmuServices *gmu_services;
    const Sdm845GmuSmmuIo *smmu_io;
    const void *firmware;
    uint32_t firmware_bytes;
    void *arena;
    uint32_t arena_bytes;
    uint64_t ttbr0;
    void *smmu_pool; /* with ttbr0 zero: the probe builds the root from these */
    uint32_t smmu_pool_bytes;
    uint64_t smmu_pool_physical;
    const AdrenoHfiStartupConfig *startup;
    const Sdm845GmuStartupLimits *limits;
    uint32_t poll_budget; /* zero means SDM845_GPU_BOOT_POLL_BUDGET */
} Sdm845GpuBootPlan;

/* Fill a probe plan from the board policy.  Returns Sdm845GpuProbeArgument for a null plan, a
 * firmware length that is not SDM845_GPU_BOOT_FIRMWARE_BYTES, or a missing required member; *probe
 * is zeroed first so a refusal cannot leave a half-filled plan behind. */
Sdm845GpuProbeStatus Sdm845GpuBootPlanInit(const Sdm845GpuBootPlan *boot, Sdm845GpuProbePlan *probe);

/* The board entry: fill the plan, then run the probe's four stages. */
Sdm845GpuProbeStatus Sdm845GpuBoot(const Sdm845GpuBootPlan *boot, Sdm845GpuProbeResult *result);

#ifdef __cplusplus
}
#endif

#endif
