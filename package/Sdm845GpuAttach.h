/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Sdm845GpuAttach.h -- the one call a driver makes with plain addresses.
 *
 * Sdm845GpuProbe takes six prepared things: four register adapters (GCC, GPUCC, the GMU's three windows and the
 * adreno SMMU), a services pair, an arena, a firmware image and the SMMU root table. A kernel driver that owns
 * those addresses does not own them in that shape: it has mapped windows, an IOMalloc arena, a pointer to the
 * image in this archive, and its own clock services. This module is the join, so the driver contains one call
 * and no board policy:
 *
 *     Sdm845GpuAttachRequest request = { ... mapped windows, services, arena, ttbr0, tables ... };
 *     Sdm845GpuAttachResult result;
 *     Sdm845GpuAttach(&request, &result);
 *
 * The windows are the measured ones, and the numbers here are the device tree's, which is why
 * scripts/check-gpu-windows.py holds the two together instead of trusting this comment:
 *
 *     GMU core   0x0506a000 + 0x30000   (dts/sdm845.dtsi gmu reg[0], "gmu")
 *     PDC        0x0b280000 + 0x10000   (gmu reg[1], "gmu_pdc"; reg[2] "gmu_pdc_seq" is the fourth
 *                                        window: the cold start writes the five sequencer microcode
 *                                        words through it at dwords 0x0..0x4, so it IS used)
 *     GPU        0x05000000 + 0x40000   (gpu reg[0], "kgsl_3d0_reg_memory"; reg[1] "cx_mem" is the CX
 *                                        misc window the GMU platform binds as ShengGmuCxMisc, so it
 *                                        is used too)
 *     GCC        0x00100000 + 0x1f0000  (gcc)
 *     GPUCC      0x05090000 + 0x9000    (gpucc)
 *     adreno SMMU 0x05040000 + 0x10000  (adreno_smmu)
 *
 * RSCC has no window of its own: it is a slice of the GMU core window at +0x23000, which is what
 * a6xx_gmu.c's gmu->rscc = gmu->base + 0x23000 means, so the module derives it and the caller does not pass it.
 *
 * Every adapter checks its offset against the window's size and returns non-zero past the end, which the
 * stages report as IoError rather than writing somewhere else. Nothing here allocates, maps or sleeps beyond
 * the caller's own wait_us; the arena, the firmware and the root table stay the caller's.
 *
 * The firmware pair may be left null: then the archive's own image (Sdm845GmuFirmwareImage, generated from
 * firmware/a630_gmu.bin, 32768 bytes) and its size are used, which is the point of carrying it here. A caller
 * that passes one half of the pair has made a mistake and gets Argument rather than a guess.
 */
#ifndef SDM845_GPU_ATTACH_H
#define SDM845_GPU_ATTACH_H

#include <stdint.h>

#include "Sdm845Gmu.h"
#include "Sdm845GmuSmmu.h"
#include "Sdm845GpuProbe.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Anonymous on purpose: an enum type name would collide with the Sdm845GpuAttachWindow status value, and C
 * keeps the two in one namespace. */
enum {
    Sdm845GpuAttachGmuCore = 0, /* the GMU's own 0x30000-byte window, RSCC included at +0x23000 */
    Sdm845GpuAttachPdc,         /* the PDC block the GMU's RPMh start writes its TCS banks through */
    Sdm845GpuAttachPdcSeq,      /* the PDC sequencer block the same start writes its microcode through */
    Sdm845GpuAttachGpu,         /* the KGSL/GPU window the cold start's registers live in */
    Sdm845GpuAttachGcc,         /* the six GPU branch votes */
    Sdm845GpuAttachGpucc,       /* CX power, the FABIA PLL and the GMU clock branch */
    Sdm845GpuAttachSmmu,        /* the adreno SMMU's one context bank */
    Sdm845GpuAttachWindowCount
};

/* What the window has to be at least; a smaller one is refused before any register is touched. */
#define SDM845_GPU_ATTACH_MIN_CORE 0x30000u
#define SDM845_GPU_ATTACH_MIN_PDC 0x10000u
#define SDM845_GPU_ATTACH_MIN_PDC_SEQ 0x10000u
#define SDM845_GPU_ATTACH_MIN_GPU 0x40000u
#define SDM845_GPU_ATTACH_MIN_GCC 0x1f0000u
#define SDM845_GPU_ATTACH_MIN_GPUCC 0x9000u
#define SDM845_GPU_ATTACH_MIN_SMMU 0x10000u
/* RSCC inside the core window, and what the cold start reads from it: the RSC status at +0x004, the
 * sequence busy flag at +0x101 and the sequence memory at +0x180..0x184 -- dword 0x184 is byte 0x610,
 * so a 0x200-byte block is NOT the need and this header said it was. The derived slice (the core window
 * from +0x23000 to its end, 0xd000 bytes here) is what actually covers it. */
#define SDM845_GPU_ATTACH_RSCC_OFFSET 0x23000u
#define SDM845_GPU_ATTACH_RSCC_BYTES 0x1000u   /* the sequence memory reaches byte 0x610 */
/* The cold start's poll budget, which Sdm845Gmu.h owns and derives from its own loop:
 * this header used to carry 512u under the claim that it was "a6xx_gmu_start's own budget
 * at this clock", but a6xx_gmu_start() polls with gmu_poll_timeout(.., 100, 10000) and
 * no such number appears in the driver at all. */
#define SDM845_GPU_ATTACH_POLL_BUDGET SDM845_GMU_POLL_BUDGET
/* The HFI acknowledgement budget, which is Linux's and not the SM8550 kit's. a6xx_hfi.c's
 * a6xx_hfi_wait_for_ack() waits on GMU2HOST_INTR_INFO with
 * gmu_poll_timeout(gmu, REG_A6XX_GMU_GMU2HOST_INTR_INFO, val, val & ..._MSGQ, 100, 5000) --
 * a 100 us interval and a 5000 us timeout: a read at 0, 100, ... 5000 us, so up to
 * fifty-one reads for ONE message. The kit
 * this port started from used {4, 100, 1000, 10000}: four polls leave a 300 us window and
 * the command timeout cut a handshake off at 1000 us, which is a fifth of Linux's and is
 * the difference between a firmware that is slow to answer and one that never does.
 *
 * The total covers the five legacy messages (INIT, FW_VERSION, PERF, BW, TEST) at their
 * full per-command budget plus the ACD table when it is enabled. */
#define SDM845_GPU_ATTACH_POLLS_PER_COMMAND 51u
#define SDM845_GPU_ATTACH_WAIT_INTERVAL_US 100u
#define SDM845_GPU_ATTACH_COMMAND_TIMEOUT_US 5000u
#define SDM845_GPU_ATTACH_TOTAL_TIMEOUT_US 100000u

typedef struct {
    volatile void *base; /* the mapped window; null means the caller could not map it */
    size_t bytes;
} Sdm845GpuAttachSpan;

/* The command DB's contribution: the packed level lists. The GMU's startup tables are built from these, so they stay the
 * caller's data rather than this archive's constants. The bandwidth table's BCM addresses are not here on purpose: they are
 * the firmware's own fixed block (a6xx_build_bw_table), the same on every board that runs an a630, so Sdm845GmuBuildStartup
 * carries them. */
typedef struct {
    const uint8_t *gfx;
    size_t gfx_bytes;
    const uint8_t *mx;
    size_t mx_bytes;
    const uint8_t *cx;
    size_t cx_bytes;
} Sdm845GpuAttachTables;

typedef struct {
    Sdm845GpuAttachSpan windows[Sdm845GpuAttachWindowCount];
    /* The caller's clock: the cold start's timeouts are the caller's to measure. */
    void *cookie;
    int (*now_us)(void *cookie, uint64_t *microseconds);
    int (*wait_us)(void *cookie, unsigned microseconds);
    /* Null both: the archive's image is used. */
    const void *firmware;
    uint32_t firmware_bytes;
    void *arena;
    uint32_t arena_bytes;
    uint32_t poll_budget; /* 0: SDM845_GPU_ATTACH_POLL_BUDGET */
    /* The SMMU's root table, or a pool for the board to build one from.  One of the two is
     * required: ttbr0 wins, and a zero ttbr0 with a pool given is built here. */
    uint64_t ttbr0;
    void *smmu_pool;
    uint32_t smmu_pool_bytes;
    uint64_t smmu_pool_physical;
    uint32_t smmu_sid;    /* 0: 5, the stream dts/sdm845.dtsi gives the GMU */
    unsigned smmu_cbndx;  /* 0: context bank 0 */
    const Sdm845GpuAttachTables *tables;
    const Sdm845GmuStartupLimits *limits; /* null: the four defaults above */
    /* A board with no IOKit providers has no adapter objects to pass: it has the GCC, GPUCC and
     * adreno SMMU ranges mapped and nothing else, so it says so here and the probe adapts them.
     * Zero keeps the default shape -- three adapters this function builds over `windows`, which is
     * what a caller with its own manager wants. Non-zero means the GCC, GPUCC and SMMU entries of
     * `windows` are taken as they are, and then those three windows are required: a missing one,
     * one below its module's minimum, or one that is not word aligned is refused before any
     * register is read, exactly as it would be in the adapter path. */
    unsigned flat_windows;
} Sdm845GpuAttachRequest;

typedef struct {
    Sdm845GpuAttachSpan span[Sdm845GpuAttachWindowCount + 1]; /* as passed, plus the derived RSCC last */
    unsigned missing;                                        /* bit mask of Sdm845GpuAttachWindow */
    uint32_t firmware_bytes;
    uint32_t poll_budget;
    unsigned reads;
    unsigned writes;
    unsigned barriers;
    unsigned waits;
} Sdm845GpuAttachIo;

typedef enum {
    Sdm845GpuAttachSuccess = 0,
    Sdm845GpuAttachArgument,  /* null request or result, a half-passed firmware pair, no tables */
    Sdm845GpuAttachWindow,    /* a window is missing, smaller than its minimum, or not word-aligned */
    Sdm845GpuAttachServices,  /* now_us or wait_us is missing */
    Sdm845GpuAttachStartup,   /* Sdm845GmuBuildStartup refused the tables; see startup_status */
    Sdm845GpuAttachProbe      /* the probe ran and failed; see probe.status and probe.bringup */
} Sdm845GpuAttachStatus;

typedef struct {
    Sdm845GpuAttachStatus status;
    Sdm845GpuAttachIo io; /* the windows the probe ran against and how much it touched them */
    AdrenoHfiStartupStatus startup_status; /* the tables' own verdict, before any register is touched */
    Sdm845GmuStartupLimits limits;
    Sdm845GpuProbeResult probe; /* the cold start's own result is probe.bringup.gmu */
} Sdm845GpuAttachResult;

/* Build the four adapters and the startup tables, fill the probe plan and run the probe once. The result is
 * zeroed at entry and its status says which check refused, so a refusal leaves no earlier success behind. */
Sdm845GpuAttachStatus Sdm845GpuAttach(const Sdm845GpuAttachRequest *request, Sdm845GpuAttachResult *result);

const char *Sdm845GpuAttachStatusName(Sdm845GpuAttachStatus status);

#ifdef __cplusplus
}
#endif

#endif