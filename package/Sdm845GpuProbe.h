/*
 * Sdm845GpuProbe.h -- the board entry that assembles the GPU bring-up and runs it once.
 *
 * Sdm845GmuBoardConfig turns an arena into the GMU config, Sdm845GmuSmmuConfiguration fills the one
 * context bank, Sdm845GpuBringUp orders the four stages. A probe (the driver's allocator at attach,
 * or a payload) has four register windows, one services pair, an arena, a firmware image and the
 * root table address; this module owns the joins between them so the caller does not repeat the
 * board policy:
 *
 *   - the arena is carved by Sdm845GmuBoardArenaInit (>= 112 KiB, four fixed non-icache IOVAs),
 *   - the SMMU context is the board's measured one (SID 4, CBNDX 0, MAIR Normal non-cacheable),
 *   - the device starts zeroed, with the caller's io and services, so a second probe on the same
 *     memory is rejected by the cold start as Busy rather than silently reused,
 *   - nothing is written to *result unless the plan itself is complete; a board-config refusal is
 *     reported before the first stage runs.
 *
 * The config left in *result carries the four Sdm845GmuMemory spans (CPU view, bytes, IOVA), which is
 * what the driver maps: icache, dummy, log and the HFI queues, in Sdm845GmuConfig order.
 */
#ifndef SDM845_GPU_PROBE_H
#define SDM845_GPU_PROBE_H

#include <stdint.h>

#include "Sdm845Gcc.h"
#include "Sdm845GpuBringUp.h"
#include "Sdm845Gmu.h"
#include "Sdm845GmuBoardConfig.h"
#include "Sdm845GmuSmmu.h"
#include "Sdm845Gpucc.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    Sdm845GpuProbeSuccess = 0,
    Sdm845GpuProbeArgument,    /* null plan/result/ops, a missing config member, a bad SMMU input */
    Sdm845GpuProbeBoardConfig, /* the arena, firmware or poll budget is not what the cold start needs */
    Sdm845GpuProbeSmmuConfig,  /* the root table address, SID or CBNDX is not what the install needs */
    Sdm845GpuProbeBringUp      /* one of the four stages failed; see bringup.stage and its status */
} Sdm845GpuProbeStatus;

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
    uint32_t poll_budget;
    uint32_t smmu_sid;
    unsigned smmu_cbndx;
    uint64_t ttbr0;
    const AdrenoHfiStartupConfig *startup;
    const Sdm845GmuStartupLimits *limits;
} Sdm845GpuProbePlan;

typedef struct {
    Sdm845GpuProbeStatus status;
    Sdm845GmuBoardConfigStatus board_status;
    Sdm845GmuConfig config;
    Sdm845GmuSmmuConfig smmu;
    Sdm845GmuDevice device;
    Sdm845GpuBringUpResult bringup;
} Sdm845GpuProbeResult;

/* Assemble the config from the plan and run the four stages in order. `ops` may be null to use
 * Sdm845GpuBringUpDefaultOps. */
Sdm845GpuProbeStatus Sdm845GpuProbe(const Sdm845GpuProbePlan *plan, const Sdm845GpuBringUpOps *ops,
                                    Sdm845GpuProbeResult *result);

#ifdef __cplusplus
}
#endif

#endif