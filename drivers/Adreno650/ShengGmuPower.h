/*
 * ShengGmuPower.h -- the GX power-on the driver owes the chip after a cold start.
 *
 * Why this file exists at all: a cold start brings SPTPRAC up and leaves the GX domain collapsed. On this
 * chip that is not an oversight in the board code, it is the sequence a6xx_gmu_fw_start runs -- the boot
 * slumber vote at the tail of the legacy path asks the firmware to keep GX off until someone powers it.
 * The someone is hw_init(), which opens with "Make sure the GMU keeps the GPU on while we set it up" and
 * calls a6xx_gmu_set_oob(&a6xx_gpu->gmu, GMU_OOB_GPU_SET), refusing the rest of the bring-up when that
 * returns an error.
 *
 * The frequency that power-on votes is the fastest OPP, not a middle one: a6xx_gmu_pwrlevels_probe()
 * ends with
 *
 *     gmu->current_perf_index = gmu->nr_gpu_freqs - 1;
 *
 * after a6xx_gmu_build_freq_table() has laid out {0, 257, 342, 414, 520, 596, 675, 710} MHz, so the index
 * is 7 and the level is 710 MHz. That is the value SHENG_GMU_BOOT_PERF_INDEX below carries.
 *
 * The translation is the same shape as the rest of the shim: the driver holds a ShengGmuDevice, the board
 * speaks Sdm845GmuDevice, and ShengGmuBoardDevice/ShengGmuCopyDevice already carry the state that must
 * survive the crossing (the HFI queues, poisoned, boot_attempted, and the startup record PowerGx checks
 * before it sends anything).
 */
#ifndef SHENG_GMU_POWER_H
#define SHENG_GMU_POWER_H

#include "ShengGmu.h"

/* a6xx_gmu_pwrlevels_probe(): current_perf_index = nr_gpu_freqs - 1. The startup table Sdm845GmuBuildStartup
 * hands the firmware has eight entries -- the "off" level plus seven GPU levels from 257 to 710 MHz -- so the
 * fastest level is index 7. A port that powered GX at, say, level 4 would come up at 520 MHz and look healthy
 * while rendering at three quarters of the rate the OPP table promises. */
#define SHENG_GMU_BOOT_PERF_INDEX 7u

/* The board's PowerGx, reached from the driver's device. Returns the board status as-is: the caller logs it and
 * refuses to start the CP on anything but ShengGmuSuccess, which is what a6xx_gpu.c does with the OOB failure. */
static inline ShengGmuStatus ShengGmuPowerGx(ShengGmuDevice *device, unsigned perf_index,
    Sdm845GmuGxResult *result)
{
    Sdm845GmuDevice board;
    ShengGmuStatus status;

    if (!device || !result) return ShengGmuArgument;
    board = ShengGmuBoardDevice(device);
    status = Sdm845GmuPowerGx(&board, perf_index, result);
    /* A failed vote can still have poisoned the queues or consumed an attempt; the driver must not forget
     * either, or a retry would re-enter a sequence the firmware has already seen. */
    ShengGmuCopyDevice(device, &board);
    return status;
}

/* A later frequency change with GX already up. The a630 is legacy, so the board drives it through the DCVS
 * registers and the GMU_OOB_DCVS_SET handshake rather than an HFI vote; the two entry points are kept apart
 * because they are different mechanisms, not two spellings of one. */
static inline ShengGmuStatus ShengGmuSetFreq(ShengGmuDevice *device, unsigned perf_index,
    Sdm845GmuGxResult *result)
{
    Sdm845GmuDevice board;
    ShengGmuStatus status;

    if (!device || !result) return ShengGmuArgument;
    board = ShengGmuBoardDevice(device);
    status = Sdm845GmuSetFreq(&board, perf_index, result);
    ShengGmuCopyDevice(device, &board);
    return status;
}

/* The hand-back at the end of a6xx_hw_init(): a6xx_gmu_clear_oob(GMU_OOB_GPU_SET) and, on a legacy GMU, the
 * same for GMU_OOB_BOOT_SLUMBER (a6xx_gpu.c:1460-1465). The board owns the clear offsets and the register
 * write; the driver owns the device record, so the same translation the other board entry points use is what
 * keeps a poisoned GMU (or a consumed startup attempt) from being forgotten across the call. */
static inline ShengGmuStatus ShengGmuReleaseGpu(ShengGmuDevice *device)
{
    Sdm845GmuDevice board;
    Sdm845GmuResult result;
    ShengGmuStatus status;

    if (!device) return ShengGmuArgument;
    board = ShengGmuBoardDevice(device);
    result = SHENG_GMU_ZERO(Sdm845GmuResult);
    status = Sdm845GmuReleaseGpu(&board, &result);
    ShengGmuCopyDevice(device, &board);
    return status;
}

#endif
