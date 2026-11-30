/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Bind the six GPU address windows to the register I/O tables the board modules take.
 *
 * Every board module in this directory takes a callback table, not raw pointers, so the same code
 * runs against the host fake and against MMIO. A kernel probe, however, owns device-tree windows:
 * one for GCC, one for GPUCC, one for the Adreno SMMU and three for the GMU (core, RSCC inside the
 * core mapping at +0x23000, PDC). This module turns those six mappings into Sdm845GccIo,
 * Sdm845GpuccIo, Sdm845GmuSmmuIo and Sdm845GmuIo, and wraps the caller's clock into
 * Sdm845GmuServices, so the board entry (Sdm845GpuProbe) can be called with windows only.
 *
 * Each window has a pinned minimum size: the largest register the modules touch plus one word. A
 * window shorter than that, a null base, a misaligned base or a byte count that is not a multiple of
 * four counts, so a fault can be attributed to a window. The callbacks follow the board modules'
 * convention: zero means the access happened, non-zero is an I/O error (the GMU family in
 * Sdm845GmuPlatform.c uses the same convention). */
#ifndef SDM845_GPU_WINDOWS_H
#define SDM845_GPU_WINDOWS_H
#include <stddef.h>
#include <stdint.h>
#include "Sdm845Gcc.h"
#include "Sdm845Gmu.h"
#include "Sdm845GmuPlatform.h"
#include "Sdm845GmuSmmu.h"
#include "Sdm845Gpucc.h"
#ifdef __cplusplus
extern "C" {
#endif

enum {
    Sdm845GpuWindowGcc,
    Sdm845GpuWindowGpucc,
    Sdm845GpuWindowAdrenoSmmu,
    Sdm845GpuWindowGmuCore,
    Sdm845GpuWindowGmuRscc,
    Sdm845GpuWindowGmuPdc,
    Sdm845GpuWindowGmuPdcSeq,
    Sdm845GpuWindowCount
};

/* Pinned minimum sizes: GCC up to `gcc_gpu_snoc_dvm_gfx_clk` (0x71018), GPUCC up to the CX status
 * register (0x1540), the SMMU up to CBAR(0) at +0x1000, and the four GMU windows as the cold start
 * pins them. */
#define SDM845_GPU_GCC_MIN_BYTES    0x0007101cu
#define SDM845_GPU_GPUCC_MIN_BYTES  0x00001544u
#define SDM845_GPU_SMMU_MIN_BYTES   0x00002000u

typedef struct {
    volatile unsigned char *base;
    size_t bytes;
} Sdm845GpuAddrWindow;

typedef enum {
    Sdm845GpuWindowsSuccess,
    Sdm845GpuWindowsArgument,
    Sdm845GpuWindowsGmu
} Sdm845GpuWindowsStatus;

struct Sdm845GpuWindowSet;
typedef struct {
    struct Sdm845GpuWindowSet *set;
    unsigned index;
} Sdm845GpuWindowAdapter;

typedef struct Sdm845GpuWindowSet {
    Sdm845GpuAddrWindow window[Sdm845GpuWindowCount];
    unsigned reads[Sdm845GpuWindowCount];
    unsigned writes[Sdm845GpuWindowCount];
    unsigned barriers;
    unsigned waits;
    Sdm845GpuWindowAdapter adapter[3];
    Sdm845GccIo gcc;
    Sdm845GpuccIo gpucc;
    Sdm845GmuSmmuIo smmu;
    Sdm845GmuPlatform gmu_platform;
    Sdm845GmuIo gmu;
    Sdm845GmuServices services;
} Sdm845GpuWindowSet;

/* `clock_cookie`, `now_us` and `wait_us` are the caller's clock: the modules poll with `wait_us`, and
 * the cold start keeps `now_us` for its deadlines. All three are required, because a null cookie gives
 * the clock callbacks no context. */
Sdm845GpuWindowsStatus Sdm845GpuWindowsBind(const Sdm845GpuAddrWindow windows[Sdm845GpuWindowCount],
                                           void *clock_cookie,
                                           int (*now_us)(void *, uint64_t *),
                                           int (*wait_us)(void *, unsigned),
                                           Sdm845GpuWindowSet *set);

#ifdef __cplusplus
}
#endif
#endif