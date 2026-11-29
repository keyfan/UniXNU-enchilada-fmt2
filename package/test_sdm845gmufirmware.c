/*
 * test_sdm845gmufirmware.c -- the archive carries the image the cold start copies.
 *
 * Sdm845GmuColdStart only sees a (pointer, bytes) pair. Until now nothing in the archive provided
 * one: an adapter could pass a bootloader-loaded image or a payload could pass its own copy, but the
 * board had no image of its own, so there was no answer to "what exactly was copied?".
 *
 * Sdm845GmuFirmware.c is generated from firmware/a630_gmu.bin by scripts/gen-gmu-firmware.py. This
 * test pins what the generated file must contain - the size, the SHA-256 string, the 32-bit FNV-1a
 * check, the first and the last bytes - and then hands the image to the real board config so the
 * arena carve and the image are exercised together, not in isolation.
 *
 * A generator bug shows up here as a checksum mismatch, and scripts/check-gmu-firmware.py catches the
 * other direction: the generated C parsed back and re-hashed must equal the blob's SHA-256.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "Sdm845GmuBoardConfig.h"
#include "Sdm845GmuFirmware.h"

static unsigned g_checks;
static unsigned g_failures;

#define CHECK(condition)                                                                   \
    do {                                                                                   \
        g_checks++;                                                                        \
        if (!(condition)) {                                                                \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #condition);                     \
            g_failures++;                                                                  \
        }                                                                                  \
    } while (0)

#define CHECK_EQ(actual, expected)                                                         \
    do {                                                                                   \
        unsigned long long a_ = (unsigned long long)(actual);                              \
        unsigned long long b_ = (unsigned long long)(expected);                            \
        g_checks++;                                                                        \
        if (a_ != b_) {                                                                    \
            printf("FAIL %s:%d %s == %s (%llu != %llu)\n", __FILE__, __LINE__, #actual,    \
                   #expected, a_, b_);                                                     \
            g_failures++;                                                                  \
        }                                                                                  \
    } while (0)

/* The same check the generator computes, so a byte flipped in transit is caught here. */
static uint32_t fnv1a32(const uint8_t *data, size_t bytes) {
    uint32_t value = 2166136261u;
    for (size_t i = 0; i < bytes; ++i)
        value = (value ^ data[i]) * 16777619u;
    return value;
}

static const char kSha256[] = "b07f90299ff2ae33948fcfd6ed67f53fbd287b5bf85ff2d43db11d4d32c1621f";

/* A raw image with no container header: the sixteen bytes A6XX_GMU_IMAGE_VER sits in front of. */
static const uint8_t kFirst16[16] = {0x80, 0x3f, 0x04, 0x00, 0x09, 0x00, 0x00, 0x00,
                                     0x05, 0x48, 0x80, 0xf3, 0x08, 0x88, 0x05, 0x48};

static void expect_image(void) {
    CHECK_EQ(SDM845_GMU_FIRMWARE_BYTES, 32768u);
    CHECK_EQ(Sdm845GmuFirmwareImageSize, SDM845_GMU_FIRMWARE_BYTES);
    CHECK_EQ(Sdm845GmuFirmwareImageSize, 32768u);
    CHECK_EQ(strlen(SDM845_GMU_FIRMWARE_SHA256), 64u);
    CHECK_EQ(strcmp(SDM845_GMU_FIRMWARE_SHA256, kSha256), 0);

    /* The 32-bit check covers all 32 KiB; the edge pin makes a shuffle at either end visible even if
     * someone regenerates both the array and the constant from a different blob. */
    CHECK_EQ(fnv1a32(Sdm845GmuFirmwareImage, Sdm845GmuFirmwareImageSize), (uint32_t)SDM845_GMU_FIRMWARE_FNV);
    CHECK_EQ(memcmp(Sdm845GmuFirmwareImage, kFirst16, sizeof kFirst16), 0);
    for (unsigned i = 0; i < 16; ++i)
        CHECK_EQ(Sdm845GmuFirmwareImage[Sdm845GmuFirmwareImageSize - 1u - i], 0u);

    /* The image is copied word by word by the cold start, so a two-byte-aligned array would fault. */
    CHECK_EQ(((uintptr_t)Sdm845GmuFirmwareImage) % 4u, 0u);
    CHECK_EQ(((uintptr_t)&Sdm845GmuFirmwareImage[0]) % 4u, 0u);
}

/* The whole point of the image living in the archive: the board config accepts it as it arrives. */
static void expect_arena(void) {
    static uint8_t arena[0x1c000] __attribute__((aligned(4096)));
    Sdm845GmuConfig config;
    memset(&config, 0xff, sizeof config);

    Sdm845GmuBoardConfigStatus status = Sdm845GmuBoardArenaInit(arena, sizeof arena, Sdm845GmuFirmwareImage,
                                                               Sdm845GmuFirmwareImageSize, 512, &config);
    CHECK_EQ(status, Sdm845GmuBoardConfigSuccess);
    CHECK(config.firmware == Sdm845GmuFirmwareImage);
    CHECK_EQ(config.firmware_bytes, 32768u);
    CHECK_EQ(config.chip_id, SDM845_GMU_CHIP_ID);
    CHECK_EQ(config.poll_budget, 512u);

    /* The carve is [icache][hfi][log][dummy]; the firmware is not part of it and must not land in it. */
    CHECK(config.icache.cpu == (volatile uint32_t *)arena);
    CHECK_EQ(config.icache.bytes, sizeof arena - 3u * SDM845_GMU_BOARD_LOG_BYTES);
    CHECK_EQ(config.icache.iova, SDM845_GMU_BOARD_ICACHE_IOVA);
    CHECK(config.hfi.cpu == (volatile uint32_t *)(arena + config.icache.bytes));
    CHECK_EQ(config.hfi.iova, SDM845_GMU_BOARD_HFI_IOVA);
    CHECK(config.log.cpu == (volatile uint32_t *)(arena + config.icache.bytes + SDM845_GMU_BOARD_HFI_BYTES));
    CHECK_EQ(config.log.iova, SDM845_GMU_BOARD_LOG_IOVA);
    CHECK(config.dummy.cpu == (volatile uint32_t *)(arena + config.icache.bytes +
                                                   2u * SDM845_GMU_BOARD_HFI_BYTES));
    CHECK_EQ(config.dummy.iova, SDM845_GMU_BOARD_DUMMY_IOVA);

    /* Every window must sit outside the image, which is what the overlap rule is asked to prove. */
    const Sdm845GmuMemory *windows[4] = {&config.icache, &config.dummy, &config.log, &config.hfi};
    for (unsigned i = 0; i < 4; ++i) {
        const Sdm845GmuMemory *memory = windows[i];
        uintptr_t start = (uintptr_t)memory->cpu;
        uintptr_t end = start + memory->bytes;
        CHECK(end <= (uintptr_t)Sdm845GmuFirmwareImage || start >= (uintptr_t)Sdm845GmuFirmwareImage + Sdm845GmuFirmwareImageSize);
    }
}

/* The driver's own names for this image. drivers/Adreno650/NativeAdrenoService.cpp declares both weak
 * and checks their addresses at run time, so a rename on the board side does not fail a build - it
 * silently turns into "no embedded GMU firmware in this image" on the device. That is why the test
 * asserts the link-time facts rather than the names alone: one object under two names, and a 64-bit
 * size, because a 32-bit definition would leave the driver reading four bytes nobody wrote. */
static void expect_driver_names(void) {
    /* Through volatile pointers on purpose: a direct `a == b` of two distinct declared arrays is folded
     * to false by the C rule that distinct objects have distinct addresses, which is exactly the fact the
     * alias breaks. The addresses have to be read at run time for the assertion to mean anything. */
    const uint8_t *volatile aliased = native_adreno_firmware_image;
    const uint8_t *volatile canonical = Sdm845GmuFirmwareImage;
    CHECK_EQ((uintptr_t)aliased, (uintptr_t)canonical);
    CHECK_EQ((uintptr_t)&native_adreno_firmware_image[0], (uintptr_t)&Sdm845GmuFirmwareImage[0]);
    CHECK_EQ(memcmp(native_adreno_firmware_image, Sdm845GmuFirmwareImage, SDM845_GMU_FIRMWARE_BYTES), 0);
    CHECK_EQ(sizeof native_adreno_firmware_image_size, 8u);
    CHECK_EQ(native_adreno_firmware_image_size, (unsigned long long)SDM845_GMU_FIRMWARE_BYTES);
    CHECK_EQ(((uintptr_t)&native_adreno_firmware_image_size) % 8u, 0u);
}

/* The image is 32 KiB; the refusal boundaries are the cold start's own window, not arbitrary. */
static void expect_refusals(void) {
    static uint8_t small[16];
    static uint8_t arena[0x1c000] __attribute__((aligned(4096)));
    Sdm845GmuConfig config;

    /* A missing image is reported by the image rule, not as a null argument: the config checks the
     * pointer and the size in one place, and a caller that mixes up the two gets one answer. */
    CHECK_EQ(Sdm845GmuBoardArenaInit(arena, sizeof arena, 0, Sdm845GmuFirmwareImageSize, 512, &config),
             Sdm845GmuBoardConfigFirmware);
    CHECK_EQ(Sdm845GmuBoardArenaInit(arena, sizeof arena, Sdm845GmuFirmwareImage, 15, 512, &config),
             Sdm845GmuBoardConfigFirmware);
    /* A size past 1 MiB is refused before any overlap test reads the memory it names. */
    CHECK_EQ(Sdm845GmuBoardArenaInit(arena, sizeof arena, small, 0x100001u, 512, &config),
             Sdm845GmuBoardConfigFirmware);
    CHECK_EQ(Sdm845GmuBoardArenaInit(arena, sizeof arena, small, 16, 512, &config),
             Sdm845GmuBoardConfigSuccess);
    CHECK_EQ(Sdm845GmuBoardArenaInit(arena, sizeof arena + 4u, Sdm845GmuFirmwareImage, Sdm845GmuFirmwareImageSize,
                                     512, &config),
             Sdm845GmuBoardConfigAlignment);
}

int main(void) {
    expect_image();
    expect_driver_names();
    expect_arena();
    expect_refusals();

    printf("sdm845-gmu-firmware: %u checks, %u failures\n", g_checks, g_failures);
    if (g_failures)
        return 1;
    printf("sdm845-gmu-firmware: the 32 KiB image, its size, its hash, its edges, the driver's two names "
           "and the arena carve passed\n");
    return 0;
}