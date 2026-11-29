/*
 * test_sdm845gmuboardconfig.c -- host test for the board memory spans to GMU config translation.
 *
 * Pins the layout arithmetic and every refusal: a board adapter must fail loudly with the field that
 * is wrong, not hand the cold start a config it will reject with one generic Argument.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Sdm845GmuBoardConfig.h"

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition); \
        exit(1); \
    } \
} while (0)

#define PAGE 0x1000u

static _Alignas(4096) unsigned char arena[0x40000];
static const unsigned char image[0x1000];

typedef struct {
    Sdm845GmuBoardSpan icache, dummy, log, hfi;
} Spans;

static Spans valid_spans(void) {
    Spans s;
    s.icache = (Sdm845GmuBoardSpan){arena + 0x00000, 0x20000, SDM845_GMU_BOARD_ICACHE_IOVA};
    s.dummy = (Sdm845GmuBoardSpan){arena + 0x20000, 0x4000, SDM845_GMU_BOARD_DUMMY_IOVA};
    s.log = (Sdm845GmuBoardSpan){arena + 0x24000, 0x4000, SDM845_GMU_BOARD_LOG_IOVA};
    s.hfi = (Sdm845GmuBoardSpan){arena + 0x28000, 0x4000, SDM845_GMU_BOARD_HFI_IOVA};
    return s;
}

static Sdm845GmuBoardConfigStatus init(const Spans *s, const void *firmware, uint32_t firmware_bytes,
                                       uint32_t poll_budget, Sdm845GmuConfig *out) {
    return Sdm845GmuBoardConfigInit(&s->icache, &s->dummy, &s->log, &s->hfi, firmware, firmware_bytes,
                                    poll_budget, out);
}

static void expect_success(void) {
    Spans s = valid_spans();
    Sdm845GmuConfig config;
    memset(&config, 0xa5, sizeof config);
    CHECK(init(&s, image, sizeof image, 64, &config) == Sdm845GmuBoardConfigSuccess);
    CHECK(config.chip_id == SDM845_GMU_CHIP_ID);
    CHECK(config.firmware == image);
    CHECK(config.firmware_bytes == sizeof image);
    CHECK(config.poll_budget == 64);
    /* SDM845 carries an a630 GMU, which a6xx_gmu.c marks legacy: the board states it so no caller has to guess. */
    CHECK(config.legacy == 1);
    CHECK(config.icache.cpu == s.icache.cpu && config.icache.bytes == 0x20000 &&
          config.icache.iova == SDM845_GMU_BOARD_ICACHE_IOVA);
    CHECK(config.dummy.cpu == s.dummy.cpu && config.dummy.bytes == 0x4000 &&
          config.dummy.iova == SDM845_GMU_BOARD_DUMMY_IOVA);
    CHECK(config.log.cpu == s.log.cpu && config.log.bytes == 0x4000 &&
          config.log.iova == SDM845_GMU_BOARD_LOG_IOVA);
    CHECK(config.hfi.cpu == s.hfi.cpu && config.hfi.bytes == 0x4000 &&
          config.hfi.iova == SDM845_GMU_BOARD_HFI_IOVA);

    /* A config the check rejects leaves the output untouched. */
    Sdm845GmuConfig untouched;
    memset(&untouched, 0x5a, sizeof untouched);
    s.icache.bytes = 0x2000;
    CHECK(init(&s, image, sizeof image, 64, &untouched) == Sdm845GmuBoardConfigWindow);
    CHECK(untouched.chip_id == 0x5a5a5a5a);
}

static void expect_refusals(void) {
    Spans s = valid_spans();
    Sdm845GmuConfig config;

    CHECK(Sdm845GmuBoardConfigInit(NULL, &s.dummy, &s.log, &s.hfi, image, sizeof image, 64, &config) ==
          Sdm845GmuBoardConfigArgument);
    CHECK(Sdm845GmuBoardConfigInit(&s.icache, &s.dummy, &s.log, &s.hfi, image, sizeof image, 64, NULL) ==
          Sdm845GmuBoardConfigArgument);

    s = valid_spans();
    s.log.cpu = NULL;
    CHECK(init(&s, image, sizeof image, 64, &config) == Sdm845GmuBoardConfigArgument);
    s = valid_spans();
    s.hfi.bytes = 0;
    CHECK(init(&s, image, sizeof image, 64, &config) == Sdm845GmuBoardConfigArgument);

    s = valid_spans();
    s.log.cpu = arena + 0x24001;
    CHECK(init(&s, image, sizeof image, 64, &config) == Sdm845GmuBoardConfigAlignment);
    s = valid_spans();
    s.hfi.iova = SDM845_GMU_BOARD_HFI_IOVA + 4;
    CHECK(init(&s, image, sizeof image, 64, &config) == Sdm845GmuBoardConfigAlignment);
    s = valid_spans();
    s.icache.bytes = 0x20004;
    CHECK(init(&s, image, sizeof image, 64, &config) == Sdm845GmuBoardConfigAlignment);

    s = valid_spans();
    CHECK(init(&s, image, 8, 64, &config) == Sdm845GmuBoardConfigFirmware);
    CHECK(init(&s, NULL, 0x100, 64, &config) == Sdm845GmuBoardConfigFirmware);
    CHECK(init(&s, image, 0x100001, 64, &config) == Sdm845GmuBoardConfigFirmware);

    CHECK(init(&s, image, sizeof image, 0, &config) == Sdm845GmuBoardConfigPollBudget);
    CHECK(init(&s, image, sizeof image, 1025, &config) == Sdm845GmuBoardConfigPollBudget);

    s = valid_spans();
    s.icache.iova = 0x8000;
    CHECK(init(&s, image, sizeof image, 64, &config) == Sdm845GmuBoardConfigWindow);
    s = valid_spans();
    s.icache.bytes = 0x8000;
    CHECK(init(&s, image, sizeof image, 64, &config) == Sdm845GmuBoardConfigWindow);
    s = valid_spans();
    s.dummy.iova = 0x60001000;
    CHECK(init(&s, image, sizeof image, 64, &config) == Sdm845GmuBoardConfigWindow);
    s = valid_spans();
    s.log.bytes = 0x8000;
    CHECK(init(&s, image, sizeof image, 64, &config) == Sdm845GmuBoardConfigWindow);
    s = valid_spans();
    s.hfi.bytes = 0x2000;
    CHECK(init(&s, image, sizeof image, 64, &config) == Sdm845GmuBoardConfigWindow);

    /* iova + bytes must stay inside the 32-bit IOVA space. */
    s = valid_spans();
    s.hfi.iova = 0xfffff000u;
    s.hfi.bytes = 0x2000;
    CHECK(init(&s, image, sizeof image, 64, &config) == Sdm845GmuBoardConfigIovaRange);

    /* CPU aliasing, IOVA aliasing, and firmware sharing the icache. */
    s = valid_spans();
    s.hfi.cpu = arena + 0x24000;
    CHECK(init(&s, image, sizeof image, 64, &config) == Sdm845GmuBoardConfigOverlap);
    s = valid_spans();
    s.hfi.iova = SDM845_GMU_BOARD_LOG_IOVA;
    CHECK(init(&s, image, sizeof image, 64, &config) == Sdm845GmuBoardConfigOverlap);
    s = valid_spans();
    CHECK(init(&s, arena + 0x1000, sizeof image, 64, &config) == Sdm845GmuBoardConfigOverlap);

    /* Order of precedence: the span checks run before the fixed-window check. */
    s = valid_spans();
    s.dummy.bytes = 0x1000;
    s.dummy.iova = 0;
    CHECK(init(&s, image, sizeof image, 64, &config) == Sdm845GmuBoardConfigWindow);
}

static void expect_arena(void) {
    Sdm845GmuConfig config;

    CHECK(Sdm845GmuBoardArenaInit(arena, 0x40000, image, sizeof image, 64, &config) ==
          Sdm845GmuBoardConfigSuccess);
    CHECK(config.chip_id == SDM845_GMU_CHIP_ID);
    CHECK((uintptr_t)config.icache.cpu == (uintptr_t)arena);
    CHECK(config.icache.bytes == 0x40000 - 0xc000);
    CHECK(config.icache.iova == SDM845_GMU_BOARD_ICACHE_IOVA);
    CHECK((uintptr_t)config.hfi.cpu == (uintptr_t)arena + config.icache.bytes);
    CHECK(config.hfi.bytes == SDM845_GMU_BOARD_HFI_BYTES);
    CHECK(config.hfi.iova == SDM845_GMU_BOARD_HFI_IOVA);
    CHECK((uintptr_t)config.log.cpu == (uintptr_t)arena + config.icache.bytes + SDM845_GMU_BOARD_HFI_BYTES);
    CHECK(config.log.iova == SDM845_GMU_BOARD_LOG_IOVA);
    CHECK((uintptr_t)config.dummy.cpu == (uintptr_t)arena + config.icache.bytes + 2u * SDM845_GMU_BOARD_HFI_BYTES);
    CHECK(config.dummy.iova == SDM845_GMU_BOARD_DUMMY_IOVA);

    /* The smallest arena still leaves the icache its 64 KiB minimum. */
    CHECK(Sdm845GmuBoardArenaInit(arena, SDM845_GMU_BOARD_ICACHE_MIN + 3u * 0x4000u, image, sizeof image, 1,
                                  &config) == Sdm845GmuBoardConfigSuccess);
    CHECK(config.icache.bytes == SDM845_GMU_BOARD_ICACHE_MIN);

    CHECK(Sdm845GmuBoardArenaInit(arena, SDM845_GMU_BOARD_ICACHE_MIN + 3u * 0x4000u - 0x1000, image,
                                  sizeof image, 64, &config) == Sdm845GmuBoardConfigWindow);
    CHECK(Sdm845GmuBoardArenaInit(arena, 0x40001, image, sizeof image, 64, &config) ==
          Sdm845GmuBoardConfigAlignment);
    CHECK(Sdm845GmuBoardArenaInit(arena + 0x10, 0x40000, image, sizeof image, 64, &config) ==
          Sdm845GmuBoardConfigAlignment);
    CHECK(Sdm845GmuBoardArenaInit(NULL, 0x40000, image, sizeof image, 64, &config) ==
          Sdm845GmuBoardConfigArgument);
}

int main(void) {
    expect_success();
    expect_refusals();
    expect_arena();
    puts("sdm845-gmu-board-config: the four-window layout, the arena carve and fifteen refusals passed");
    return 0;
}