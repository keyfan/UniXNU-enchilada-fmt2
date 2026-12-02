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
#include "Sdm845GmuSmmuTable.h"
#include "Sdm845Gpucc.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    Sdm845GpuProbeSuccess = 0,
    Sdm845GpuProbeArgument,    /* null plan/result/ops, a missing config member, a bad SMMU input */
    Sdm845GpuProbeBoardConfig, /* the arena, firmware or poll budget is not what the cold start needs */
    Sdm845GpuProbeSmmuConfig,  /* the root table address, SID or CBNDX is not what the install needs */
    Sdm845GpuProbeBringUp,     /* one of the four stages failed; see bringup.stage and its status */
    Sdm845GpuProbeSmmuTable    /* the pool is too small for the spans, or its MAIR index disagrees */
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
    /* When ttbr0 is zero and this pool is given, the probe builds the root itself from the arena
     * (Sdm845GmuSmmuTableFromConfig) and installs that, so a caller with an arena but no walker
     * still gets a context.  A pool smaller than SDM845_GMU_SMMU_TABLE_MIN_POOL_BYTES, or whose
     * spans do not fit the 40-bit output profile, is refused before the first stage runs. */
    void *smmu_pool;
    uint32_t smmu_pool_bytes;
    uint64_t smmu_pool_physical; /* zero: the pool's own address, the payload's identity */
    const AdrenoHfiStartupConfig *startup;
    const Sdm845GmuStartupLimits *limits;
} Sdm845GpuProbePlan;

typedef struct {
    Sdm845GpuProbeStatus status;
    Sdm845GmuBoardConfigStatus board_status;
    Sdm845GmuConfig config;
    Sdm845GmuSmmuConfig smmu;
    /* The tables the probe built, and whether it built them: a caller that supplied ttbr0 keeps
     * table_built zero and these zeroed. */
    Sdm845GmuSmmuTable table;
    uint32_t table_built;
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