/*
 * Sdm845GpuStart.h -- the board's GPU start sequence: cold start, then the rail, then the vote.
 *
 * Sdm845GpuBoot stops when the HFI handshake is complete.  That is not yet a GPU the CP can use:
 * on an a630 the GX domain stays collapsed until GMU_OOB_GPU_SET, and the GPU clock stays at
 * whatever the firmware booted with until the first GX_BW_PERF_VOTE.  Linux does this in
 * hw_init(): a6xx_gmu_init(), then a6xx_gmu_set_oob(GMU_OOB_GPU_SET), then
 * a6xx_gmu_set_initial_freq(), which leaves current_perf_index at nr_gpu_freqs - 1 (level 7 of
 * the seven-row OPP table, 710 MHz).
 *
 * This module owns that order, and only the order: each step is a tested package module, and the
 * caller may pass its own ops (a host test or a board with a different clock policy), while the
 * defaults are the three real functions.  A failing step stops the sequence: a vote sent to a
 * collapsed GX would be accepted by the mailbox and change nothing, which is exactly the kind of
 * silent half-start this port keeps finding.
 */
#ifndef SDM845_GPU_START_H
#define SDM845_GPU_START_H

#include <stdint.h>

#include "Sdm845GpuBoot.h"
#include "Sdm845Gmu.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The perf index a6xx_gmu_pwrlevels_probe() leaves behind: nr_gpu_freqs - 1, the 710 MHz row. */
#define SDM845_GPU_START_PERF_INDEX 7u

typedef enum {
    Sdm845GpuStartSuccess = 0,
    Sdm845GpuStartArgument, /* null plan/result, a perf index above the table, a half-filled plan */
    Sdm845GpuStartBoot,     /* Sdm845GpuBoot refused; see probe.status and probe.bringup */
    Sdm845GpuStartPower,    /* GMU_OOB_GPU_SET did not bring GX up; see power.gx_on */
    Sdm845GpuStartFreq      /* the first perf vote was refused after GX came up */
} Sdm845GpuStartStatus;

typedef struct {
    const Sdm845GpuBootPlan *boot;
    uint32_t perf_index; /* zero means SDM845_GPU_START_PERF_INDEX */
} Sdm845GpuStartPlan;

typedef struct {
    Sdm845GpuStartStatus status;
    Sdm845GpuProbeResult probe;
    Sdm845GmuGxResult power;
    Sdm845GmuGxResult freq;
} Sdm845GpuStartResult;

/* The three steps, injectable so the order can be tested without a GMU.  A null entry means the
 * real one; a caller that fills one must fill all three (a partial table is an Argument refusal,
 * because mixing a stub with a real step is how a test proves the wrong thing). */
typedef struct {
    Sdm845GpuProbeStatus (*boot)(const Sdm845GpuBootPlan *, Sdm845GpuProbeResult *);
    Sdm845GmuStatus (*power_gx)(Sdm845GmuDevice *, unsigned, Sdm845GmuGxResult *);
    Sdm845GmuStatus (*set_freq)(Sdm845GmuDevice *, unsigned, Sdm845GmuGxResult *);
} Sdm845GpuStartOps;

/* Run the sequence once.  *result is zeroed at entry, so a refusal leaves no earlier success. */
Sdm845GpuStartStatus Sdm845GpuStart(const Sdm845GpuStartPlan *plan, const Sdm845GpuStartOps *ops,
                                    Sdm845GpuStartResult *result);

const char *Sdm845GpuStartStatusName(Sdm845GpuStartStatus status);

#ifdef __cplusplus
}
#endif

#endif
