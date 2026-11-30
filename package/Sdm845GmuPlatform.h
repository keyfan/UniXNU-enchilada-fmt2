/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 GMU window binder: turn the three device-tree windows the board GMU
 * code needs into the Sdm845GmuIo callback table.
 *
 * Why this exists: Sdm845Gmu.c deliberately takes an io table instead of raw
 * pointers, so the same code runs against the host fake and against MMIO. A
 * kernel caller that owns the device-tree mappings (GMU core 0x0506a000,
 * RSCC at +0x23000 inside it on SDM845, PDC 0x0b280000) should not have to
 * write its own accessors: this file does it, with the same bounds and
 * alignment rules the Adreno650 platform layer uses for ShengGmuIo.
 *
 * The windows are the ones SDM845-GMU-PORT.md pins: core/RSCC/PDC only. The
 * GPU and CX windows belong to the GPU driver, not to the cold start.
 */
#ifndef SDM845_GMU_PLATFORM_H
#define SDM845_GMU_PLATFORM_H
#include "Sdm845Gmu.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    volatile unsigned char *base;
    size_t bytes;
} Sdm845GmuWindow;

typedef struct {
    Sdm845GmuWindow windows[Sdm845GmuWindows];
    unsigned reads, writes, barriers;
} Sdm845GmuPlatform;

typedef enum {
    Sdm845GmuPlatformSuccess, Sdm845GmuPlatformArgument, Sdm845GmuPlatformIoError
} Sdm845GmuPlatformStatus;

/* Validates the four windows and writes the io callbacks into out. Each window
 * must be non-null, 4-byte aligned, at least the pinned size (0x30000 for the
 * core, 0xd000 for the RSCC tail inside it, 0x10000 for the PDC and 0x10000 for
 * the PDC sequencer), a multiple of 4 and small enough that a byte offset still
 * fits in the size_t the callbacks take. Bare 32-bit accesses use volatile
 * loads, then a barrier, because the GMU reads the same words in the other
 * direction. */
Sdm845GmuPlatformStatus Sdm845GmuPlatformBind(Sdm845GmuPlatform *, Sdm845GmuIo *);

/* Wraps the caller's clock into Sdm845GmuServices; both callbacks are required
 * to be real operations, because the cold start measures 100 us waits and a
 * 10 ms ceiling against them. */
Sdm845GmuPlatformStatus Sdm845GmuPlatformServices(
    Sdm845GmuPlatform *, void *cookie, int (*now_us)(void *, uint64_t *),
    int (*wait_us)(void *, unsigned), Sdm845GmuServices *);

#ifdef __cplusplus
}
#endif
#endif