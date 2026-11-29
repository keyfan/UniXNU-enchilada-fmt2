/*
 * Sdm845GmuBoardConfig.c -- translate board memory spans into the cold-start config.
 *
 * Kept separate from Sdm845Gmu.c on purpose: the module owns the hardware sequence, this file owns
 * the board's memory policy and the diagnostics a caller needs when a span is wrong. Both are host
 * tested; the host test of this file pins the arithmetic and every refusal.
 */
#include "Sdm845GmuBoardConfig.h"

#include <stddef.h>

static int aligned(uint64_t value) {
    return (value & 4095u) == 0;
}

static int overlap(uint64_t a, uint64_t a_bytes, uint64_t b, uint64_t b_bytes) {
    return a < b + b_bytes && b < a + a_bytes;
}

Sdm845GmuBoardConfigStatus Sdm845GmuBoardConfigInit(const Sdm845GmuBoardSpan *icache,
                                                    const Sdm845GmuBoardSpan *dummy,
                                                    const Sdm845GmuBoardSpan *log,
                                                    const Sdm845GmuBoardSpan *hfi,
                                                    const void *firmware, uint32_t firmware_bytes,
                                                    uint32_t poll_budget, Sdm845GmuConfig *out) {
    const Sdm845GmuBoardSpan *spans[4] = {icache, dummy, log, hfi};

    if (!out || !icache || !dummy || !log || !hfi)
        return Sdm845GmuBoardConfigArgument;
    if (!firmware || firmware_bytes < 16 || firmware_bytes > 0x100000)
        return Sdm845GmuBoardConfigFirmware;
    if (!poll_budget || poll_budget > 1024)
        return Sdm845GmuBoardConfigPollBudget;

    for (unsigned i = 0; i < 4; ++i) {
        if (!spans[i]->cpu || !spans[i]->bytes)
            return Sdm845GmuBoardConfigArgument;
        if (!aligned((uintptr_t)spans[i]->cpu) || !aligned(spans[i]->bytes) || !aligned(spans[i]->iova))
            return Sdm845GmuBoardConfigAlignment;
        if ((uint64_t)spans[i]->iova + spans[i]->bytes - 1 > 0xffffffffu)
            return Sdm845GmuBoardConfigIovaRange;
    }
    if (icache->iova != SDM845_GMU_BOARD_ICACHE_IOVA || icache->bytes < SDM845_GMU_BOARD_ICACHE_MIN ||
        dummy->iova != SDM845_GMU_BOARD_DUMMY_IOVA || log->bytes != SDM845_GMU_BOARD_LOG_BYTES ||
        hfi->bytes != SDM845_GMU_BOARD_HFI_BYTES)
        return Sdm845GmuBoardConfigWindow;

    /* The firmware is copied by the planner into the icache and both TCMs; it must not live in any
     * span, and the spans must not alias each other in CPU or IOVA space. */
    for (unsigned i = 0; i < 4; ++i) {
        if (overlap((uintptr_t)spans[i]->cpu, spans[i]->bytes, (uintptr_t)firmware, firmware_bytes))
            return Sdm845GmuBoardConfigOverlap;
        for (unsigned j = 0; j < i; ++j) {
            if (overlap((uintptr_t)spans[i]->cpu, spans[i]->bytes, (uintptr_t)spans[j]->cpu, spans[j]->bytes))
                return Sdm845GmuBoardConfigOverlap;
            if (overlap(spans[i]->iova, spans[i]->bytes, spans[j]->iova, spans[j]->bytes))
                return Sdm845GmuBoardConfigOverlap;
        }
    }

    *out = (Sdm845GmuConfig){0};
    out->chip_id = SDM845_GMU_CHIP_ID;
    /* SDM845's GMU is an a630, which a6xx_gmu.c marks legacy ("HFI v1, has sptprac"): its image is copied whole into
     * the TCMs instead of being walked as blocks, and it needs no icache and no dummy page. That is a property of the
     * chip this board carries, so the board states it here rather than leaving it to a caller to guess. */
    out->legacy = 1;
    out->firmware = firmware;
    out->firmware_bytes = firmware_bytes;
    out->poll_budget = poll_budget;
    out->icache = (Sdm845GmuMemory){icache->cpu, icache->bytes, icache->iova};
    out->dummy = (Sdm845GmuMemory){dummy->cpu, dummy->bytes, dummy->iova};
    out->log = (Sdm845GmuMemory){log->cpu, log->bytes, log->iova};
    out->hfi = (Sdm845GmuMemory){hfi->cpu, hfi->bytes, hfi->iova};
    /* An a630 has no dummy page, but it does need a 16 KiB buffer for the firmware's log, and the dummy span is
     * exactly that size and nothing else on this chip uses it: a6xx_gmu.c allocates &gmu->debug with SZ_16K as well.
     * The same allocation therefore serves as the debug buffer, and INIT tells the firmware where it is. */
    out->debug = out->dummy;
    return Sdm845GmuBoardConfigSuccess;
}

Sdm845GmuBoardConfigStatus Sdm845GmuBoardArenaInit(void *arena, uint32_t arena_bytes,
                                                   const void *firmware, uint32_t firmware_bytes,
                                                   uint32_t poll_budget, Sdm845GmuConfig *out) {
    if (!arena || !arena_bytes)
        return Sdm845GmuBoardConfigArgument;
    if (!aligned((uintptr_t)arena) || !aligned(arena_bytes))
        return Sdm845GmuBoardConfigAlignment;
    /* One span per window, the icache taking whatever is left above the fixed-size three. */
    if (arena_bytes < SDM845_GMU_BOARD_ICACHE_MIN + 3u * SDM845_GMU_BOARD_LOG_BYTES)
        return Sdm845GmuBoardConfigWindow;

    uint32_t icache_bytes = arena_bytes - 3u * SDM845_GMU_BOARD_LOG_BYTES;
    uint8_t *base = arena;
    Sdm845GmuBoardSpan icache = {base, icache_bytes, SDM845_GMU_BOARD_ICACHE_IOVA};
    Sdm845GmuBoardSpan hfi = {base + icache_bytes, SDM845_GMU_BOARD_HFI_BYTES, SDM845_GMU_BOARD_HFI_IOVA};
    Sdm845GmuBoardSpan log = {base + icache_bytes + SDM845_GMU_BOARD_HFI_BYTES, SDM845_GMU_BOARD_LOG_BYTES,
                              SDM845_GMU_BOARD_LOG_IOVA};
    Sdm845GmuBoardSpan dummy = {base + icache_bytes + 2u * SDM845_GMU_BOARD_HFI_BYTES,
                                SDM845_GMU_BOARD_DUMMY_BYTES, SDM845_GMU_BOARD_DUMMY_IOVA};
    return Sdm845GmuBoardConfigInit(&icache, &dummy, &log, &hfi, firmware, firmware_bytes, poll_budget, out);
}