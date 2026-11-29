/*
 * Sdm845GpuBringUp.c -- run the four board steps the GMU cold start depends on, in order.
 *
 * Deliberately small: the module owns the order, the stop-at-first-failure rule and the record of
 * which step failed. It does not reinterpret the modules' statuses beyond mapping them to its own,
 * because each module documents why its failure is what it is.
 */
#include "Sdm845GpuBringUp.h"

#include <stddef.h>

static const char *const kStageNames[Sdm845GpuBringUpStageCount + 1] = {
    "gcc", "gpucc", "smmu", "gmu", "complete",
};

const Sdm845GpuBringUpOps Sdm845GpuBringUpDefaultOps = {
    Sdm845GccEnableGpu,
    Sdm845GpuccBringUp,
    Sdm845GmuSmmuInstall,
    Sdm845GmuColdStart,
};

const char *Sdm845GpuBringUpStageName(Sdm845GpuBringUpStage stage) {
    if (stage > Sdm845GpuBringUpStageCount)
        return "unknown";
    return kStageNames[stage];
}

static int config_complete(const Sdm845GpuBringUpConfig *c) {
    return c && c->gcc && c->gpucc && c->smmu && c->gmu && c->gmu_config && c->startup &&
           c->limits && c->smmu_config;
}

static int ops_complete(const Sdm845GpuBringUpOps *ops) {
    return ops && ops->gcc && ops->gpucc && ops->smmu && ops->gmu;
}

Sdm845GpuBringUpStatus Sdm845GpuBringUp(const Sdm845GpuBringUpConfig *config,
                                        const Sdm845GpuBringUpOps *ops,
                                        Sdm845GpuBringUpResult *result) {
    if (!result || !config_complete(config) || !ops_complete(ops)) {
        if (result) {
            *result = (Sdm845GpuBringUpResult){0};
            result->stage = Sdm845GpuBringUpGcc;
        }
        return Sdm845GpuBringUpArgument;
    }

    *result = (Sdm845GpuBringUpResult){0};

    result->gcc_status = ops->gcc(config->gcc, &result->gcc);
    if (result->gcc_status != Sdm845GccSuccess) {
        result->stage = Sdm845GpuBringUpGcc;
        return Sdm845GpuBringUpGccError;
    }
    result->completed |= 1u << Sdm845GpuBringUpGcc;

    result->gpucc_status = ops->gpucc(config->gpucc, &result->gpucc);
    if (result->gpucc_status != Sdm845GpuccSuccess) {
        result->stage = Sdm845GpuBringUpGpucc;
        return Sdm845GpuBringUpGpuccError;
    }
    result->completed |= 1u << Sdm845GpuBringUpGpucc;

    result->smmu_status = ops->smmu(config->smmu, config->smmu_config, &result->smmu);
    if (!result->smmu_status) {
        result->stage = Sdm845GpuBringUpSmmu;
        return Sdm845GpuBringUpSmmuError;
    }
    result->completed |= 1u << Sdm845GpuBringUpSmmu;

    result->gmu_status = ops->gmu(config->gmu, config->gmu_config, config->startup,
                                  config->limits, &result->gmu);
    if (result->gmu_status != Sdm845GmuSuccess) {
        result->stage = Sdm845GpuBringUpGmu;
        return Sdm845GpuBringUpGmuError;
    }
    result->completed |= 1u << Sdm845GpuBringUpGmu;

    result->stage = Sdm845GpuBringUpStageCount;
    return Sdm845GpuBringUpSuccess;
}