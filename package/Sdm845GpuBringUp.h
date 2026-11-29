/*
 * Sdm845GpuBringUp.h -- the board bring-up order the GMU cold start needs, in one place.
 *
 * The four modules cannot be called in any order: the GMU clock's parent is a GCC branch, the GMU
 * register window is only safe once CX is powered and the GPUCC branches run, and the GMU itself
 * needs its SMMU context installed before its firmware executes. MIGRATION.md records the same
 * order; this module is what a board entry point (or the Adreno650 GMU adapter) calls instead of
 * repeating it.
 *
 * The steps are function pointers so a host test can prove the order and the stop-at-first-failure
 * rule without a fake register file for every block. Sdm845GpuBringUpDefaultOps is the production
 * table and names the real functions.
 */
#ifndef SDM845_GPU_BRINGUP_H
#define SDM845_GPU_BRINGUP_H

#include <stdint.h>

#include "Sdm845Gcc.h"
#include "Sdm845Gmu.h"
#include "Sdm845GmuSmmu.h"
#include "Sdm845Gpucc.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    Sdm845GpuBringUpGcc = 0,   /* Sdm845GccEnableGpu: the GPLL0 gates and the GPU interconnect */
    Sdm845GpuBringUpGpucc,     /* Sdm845GpuccBringUp: CX GDSC, gmu_clk_src, CGM/CXO branches */
    Sdm845GpuBringUpSmmu,      /* Sdm845GmuSmmuInstall: the GMU's context bank */
    Sdm845GpuBringUpGmu,       /* Sdm845GmuColdStart: RSC/PDC, firmware, the 4/3/14/10 messages */
    Sdm845GpuBringUpStageCount
} Sdm845GpuBringUpStage;

typedef enum {
    Sdm845GpuBringUpSuccess = 0,
    Sdm845GpuBringUpArgument,
    Sdm845GpuBringUpGccError,
    Sdm845GpuBringUpGpuccError,
    Sdm845GpuBringUpSmmuError,
    Sdm845GpuBringUpGmuError
} Sdm845GpuBringUpStatus;

typedef struct {
    const Sdm845GccIo *gcc;
    const Sdm845GpuccIo *gpucc;
    const Sdm845GmuSmmuIo *smmu;
    Sdm845GmuDevice *gmu;
    const Sdm845GmuConfig *gmu_config;
    const AdrenoHfiStartupConfig *startup;
    const Sdm845GmuStartupLimits *limits;
    const Sdm845GmuSmmuConfig *smmu_config;
} Sdm845GpuBringUpConfig;

typedef struct {
    Sdm845GccStatus (*gcc)(const Sdm845GccIo *, Sdm845GccResult *);
    Sdm845GpuccStatus (*gpucc)(const Sdm845GpuccIo *, Sdm845GpuccResult *);
    int (*smmu)(const Sdm845GmuSmmuIo *, const Sdm845GmuSmmuConfig *, Sdm845GmuSmmuResult *);
    Sdm845GmuStatus (*gmu)(Sdm845GmuDevice *, const Sdm845GmuConfig *, const AdrenoHfiStartupConfig *,
                           const Sdm845GmuStartupLimits *, Sdm845GmuStartupResult *);
} Sdm845GpuBringUpOps;

typedef struct {
    Sdm845GpuBringUpStage stage;   /* the stage that failed, or StageCount when every stage ran */
    unsigned completed;            /* bit per Sdm845GpuBringUpStage that finished */
    Sdm845GccResult gcc;
    Sdm845GpuccResult gpucc;
    Sdm845GmuSmmuResult smmu;
    Sdm845GmuStartupResult gmu;
    Sdm845GccStatus gcc_status;
    Sdm845GpuccStatus gpucc_status;
    int smmu_status;               /* the module's own convention: 1 on success, 0 on failure */
    Sdm845GmuStatus gmu_status;
} Sdm845GpuBringUpResult;

extern const Sdm845GpuBringUpOps Sdm845GpuBringUpDefaultOps;

/* Run the four steps in order and stop at the first failure, leaving the later stages untouched.
 * Nothing is called when an argument, an I/O table or a step is missing: that is Argument. */
Sdm845GpuBringUpStatus Sdm845GpuBringUp(const Sdm845GpuBringUpConfig *config,
                                        const Sdm845GpuBringUpOps *ops,
                                        Sdm845GpuBringUpResult *result);

/* "gcc", "gpucc", "smmu", "gmu", "complete" -- for logs and the host test. */
const char *Sdm845GpuBringUpStageName(Sdm845GpuBringUpStage stage);

#ifdef __cplusplus
}
#endif

#endif