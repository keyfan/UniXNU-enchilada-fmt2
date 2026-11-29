/*
 * Sdm845GmuBoardConfig.h -- fill the GMU cold-start config from board memory spans.
 *
 * Sdm845Gmu.c validates the config it is given and refuses anything unsafe, but its answer is one
 * Sdm845GmuArgument for every wrong field. A board adapter (the driver allocator, or a payload
 * that reserved the regions in the DTS) has four spans and a firmware image; this module turns them
 * into the config and says which rule failed. The rules are the same ones the cold start enforces:
 *
 *   - the icache window is IOVA 0x4000 and at least 16 MiB - 16 KiB bytes (a6xx_gmu.c's
 *     A6XX_GMU_ICACHE_SIZE across this SoC generation: the 16 KiB hole below it is the aperture),
 *   - the dummy window is IOVA 0x60000000 (the firmware writes its scratch word there),
 *   - the log window is exactly 16 KiB because its size is encoded into PWR_COL_CP_MSG,
 *   - the HFI queues are exactly 16 KiB (AdrenoHfiInitializeStopped requires 16384 bytes),
 *   - every window is 4 KiB-aligned in both CPU and IOVA space, non-overlapping with the other
 *     windows, with the firmware image, and with the whole 32-bit IOVA range's top end.
 *
 * Sdm845GmuBoardArenaInit is the convenience form for a payload that reserved one arena: it lays
 * out [icache][hfi][log][dummy] and picks the fixed non-icache IOVAs used by the host tests.
 */
#ifndef SDM845_GMU_BOARD_CONFIG_H
#define SDM845_GMU_BOARD_CONFIG_H

#include <stdint.h>

#include "Sdm845Gmu.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    Sdm845GmuBoardConfigSuccess = 0,
    Sdm845GmuBoardConfigArgument,     /* null pointer or a zero span */
    Sdm845GmuBoardConfigFirmware,     /* image shorter than 16 bytes or longer than 1 MiB */
    Sdm845GmuBoardConfigPollBudget,   /* 0 or above 1024 */
    Sdm845GmuBoardConfigAlignment,    /* CPU or IOVA base not 4 KiB-aligned, or a size not a multiple */
    Sdm845GmuBoardConfigWindow,       /* icache/dummy IOVA or the log/HFI size is not the fixed value */
    Sdm845GmuBoardConfigOverlap,      /* two windows or a window and the firmware share memory */
    Sdm845GmuBoardConfigIovaRange     /* iova + bytes does not fit in 32 bits */
} Sdm845GmuBoardConfigStatus;

typedef struct {
    void *cpu;
    uint32_t bytes;
    uint32_t iova;
} Sdm845GmuBoardSpan;

#define SDM845_GMU_BOARD_ICACHE_IOVA 0x00004000u
#define SDM845_GMU_BOARD_ICACHE_MIN 0x10000u
#define SDM845_GMU_BOARD_DUMMY_IOVA 0x60000000u
#define SDM845_GMU_BOARD_LOG_IOVA 0x10000000u
#define SDM845_GMU_BOARD_HFI_IOVA 0x20000000u
#define SDM845_GMU_BOARD_LOG_BYTES 0x4000u
#define SDM845_GMU_BOARD_HFI_BYTES 0x4000u
#define SDM845_GMU_BOARD_DUMMY_BYTES 0x4000u

/* Fill *out from explicit spans. Nothing is written to *out unless every rule passes. */
Sdm845GmuBoardConfigStatus Sdm845GmuBoardConfigInit(const Sdm845GmuBoardSpan *icache,
                                                    const Sdm845GmuBoardSpan *dummy,
                                                    const Sdm845GmuBoardSpan *log,
                                                    const Sdm845GmuBoardSpan *hfi,
                                                    const void *firmware, uint32_t firmware_bytes,
                                                    uint32_t poll_budget, Sdm845GmuConfig *out);

/* Carve the four spans from one arena (>= icache 64 KiB + dummy + log + HFI = 112 KiB) and fill *out. */
Sdm845GmuBoardConfigStatus Sdm845GmuBoardArenaInit(void *arena, uint32_t arena_bytes,
                                                   const void *firmware, uint32_t firmware_bytes,
                                                   uint32_t poll_budget, Sdm845GmuConfig *out);

#ifdef __cplusplus
}
#endif

#endif