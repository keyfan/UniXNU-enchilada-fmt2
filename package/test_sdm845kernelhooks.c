/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * test_sdm845kernelhooks.c - the six platform answers, and that none of them
 * lies about what the board can do.
 *
 * The values asserted here are the contract the components rely on:
 *   - native_pmap_user_mappings answers 0 ("no user mapping"), which every
 *     caller reads as "nothing to report";
 *   - native_gpu_dcvs starts zeroed (no governor has written it);
 *   - boot_log_export_put answers 0 ("not stored"), never a false success;
 *   - the display hand-off reports kIOReturnUnsupported and no memory;
 *   - arm64_platform_sleep_hook is a defined pointer with a NULL value, so
 *     ArmCpu can install its fallback instead of failing the link.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* The declarations mirror the components' (C linkage, same ABI). */
extern unsigned int native_pmap_user_mappings(unsigned int ppnum, void **pmap,
                                              uint64_t *va, char *name);
extern volatile uint32_t native_gpu_dcvs[15];
extern int boot_log_export_put(uint32_t generation, uint32_t total,
                               uint32_t offset, const void *data, uint32_t size);
extern int native_gop_handoff_call(uint32_t op, void *task, const void *in,
                                   size_t in_size, void *out, size_t out_size);
extern void *native_gop_handoff_memory(void);
extern void (*arm64_platform_sleep_hook)(unsigned int boot_cpu);

static int g_failures;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            g_failures++;                                                      \
        }                                                                      \
    } while (0)

#define CHECK_EQ(got, want)                                                    \
    do {                                                                       \
        unsigned long got_ = (unsigned long)(got);                             \
        unsigned long want_ = (unsigned long)(want);                           \
        if (got_ != want_) {                                                   \
            printf("FAIL %s:%d: %s = %lu (0x%lx), wanted %lu (0x%lx)\n",       \
                   __FILE__, __LINE__, #got, got_, got_, want_, want_);         \
            g_failures++;                                                      \
        }                                                                      \
    } while (0)

static void expect_pmap(void)
{
    void *pmap = (void *)0x1;
    uint64_t va = 0x1234u;
    char name[17] = "x";

    CHECK_EQ(native_pmap_user_mappings(0x42u, &pmap, &va, name), 0u);
}

static void expect_dcvs(void)
{
    unsigned i;
    unsigned nonzero = 0;

    for (i = 0; i < 15u; ++i)
        if (native_gpu_dcvs[i] != 0u)
            nonzero++;
    CHECK_EQ(nonzero, 0u);
    native_gpu_dcvs[1] = 7u;
    CHECK_EQ(native_gpu_dcvs[1], 7u);
    native_gpu_dcvs[1] = 0u;
}

static void expect_export(void)
{
    const char piece[4] = {1, 2, 3, 4};

    CHECK_EQ(boot_log_export_put(1u, 4u, 0u, piece, 4u), 0);
}

static void expect_handoff(void)
{
    char in[4] = {0};
    char out[8] = {0};

    CHECK_EQ((uint32_t)native_gop_handoff_call(0x7000u, NULL, in, sizeof in, out, sizeof out),
             0xE00002C7u);
    CHECK(native_gop_handoff_memory() == NULL);
}

static void expect_sleep_hook(void)
{
    CHECK(arm64_platform_sleep_hook == NULL);
    arm64_platform_sleep_hook = NULL;
    CHECK(arm64_platform_sleep_hook == NULL);
}

int main(void)
{
    expect_pmap();
    expect_dcvs();
    expect_export();
    expect_handoff();
    expect_sleep_hook();

    if (g_failures) {
        printf("sdm845-kernel-hooks: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("sdm845-kernel-hooks: the pmap answer, the DCVS slot, the export no-op, "
           "the closed display hand-off and the NULL sleep hook all answer honestly\n");
    return 0;
}
