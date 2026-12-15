/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* test_sdm845gpuattach.c -- the adapter join: window checks, the derived RSCC slice, the firmware and poll
 * defaults, the caller's tables and limits, and that the first real stage runs against the caller's window.
 *
 * The hardware here is the caller's windows themselves: each one is a static array of exactly the minimum size
 * with eight guard words on either side, and the module writes into them through its own volatile adapters.
 * That makes two claims checkable that a stubbed probe cannot: a stage failure leaves the later windows
 * untouched, and no register access lands outside its window.
 *
 * The stages are exercised for real (Sdm845GccEnableGpu first, since it is stage one), so this test
 * deliberately carries no model of the GMU's register handshake: package/test_sdm845gmu.c owns that model, and
 * a second copy here would be a second thing to keep in step with the hardware. What is claimed is the order
 * and the bookkeeping, not that the emulated GMU is warm.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "Sdm845Gcc.h"
#include "Sdm845GmuFirmware.h"
#include "Sdm845GpuAttach.h"

#define GUARD_WORDS 8u
#define GUARD_VALUE 0xdeadbeefu

static unsigned g_checks;
static unsigned g_failures;

#define CHECK(condition)                                                                       \
    do {                                                                                       \
        g_checks++;                                                                            \
        if (!(condition)) {                                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                        \
            g_failures++;                                                                      \
        }                                                                                      \
    } while (0)

#define CHECK_EQ(actual, expected)                                                             \
    do {                                                                                       \
        unsigned long long a_ = (unsigned long long)(actual);                                  \
        unsigned long long e_ = (unsigned long long)(expected);                                \
        g_checks++;                                                                            \
        if (a_ != e_) {                                                                        \
            printf("FAIL %s:%d: %s == 0x%llx, expected 0x%llx\n", __FILE__, __LINE__, #actual, \
                   a_, e_);                                                                    \
            g_failures++;                                                                      \
        }                                                                                      \
    } while (0)

/* One window as the driver maps it, at exactly the minimum the module demands, with guards on both sides: the
 * guards then sit precisely where an out-of-window access would land. The sizes are the module's minima, not a
 * convenient round number, because a window declared larger than its array would let a stage walk past the end. */
typedef struct { uint32_t before[GUARD_WORDS]; uint32_t window[SDM845_GPU_ATTACH_MIN_CORE / 4u]; uint32_t after[GUARD_WORDS]; } CoreWindow;
typedef struct { uint32_t before[GUARD_WORDS]; uint32_t window[SDM845_GPU_ATTACH_MIN_PDC / 4u]; uint32_t after[GUARD_WORDS]; } PdcWindow;
typedef struct { uint32_t before[GUARD_WORDS]; uint32_t window[SDM845_GPU_ATTACH_MIN_PDC_SEQ / 4u]; uint32_t after[GUARD_WORDS]; } PdcSeqWindow;
typedef struct { uint32_t before[GUARD_WORDS]; uint32_t window[SDM845_GPU_ATTACH_MIN_GPU / 4u]; uint32_t after[GUARD_WORDS]; } GpuWindow;
typedef struct { uint32_t before[GUARD_WORDS]; uint32_t window[SDM845_GPU_ATTACH_MIN_GCC / 4u]; uint32_t after[GUARD_WORDS]; } GccWindow;
typedef struct { uint32_t before[GUARD_WORDS]; uint32_t window[SDM845_GPU_ATTACH_MIN_GPUCC / 4u]; uint32_t after[GUARD_WORDS]; } GpuccWindow;
typedef struct { uint32_t before[GUARD_WORDS]; uint32_t window[SDM845_GPU_ATTACH_MIN_SMMU / 4u]; uint32_t after[GUARD_WORDS]; } SmmuWindow;

static CoreWindow g_core;
static PdcWindow g_pdc;
static PdcSeqWindow g_pdcseq;
static GpuWindow g_gpu;
static GccWindow g_gcc;
static GpuccWindow g_gpucc;
static SmmuWindow g_smmu;

/* The six windows as the module sees them, in Sdm845GpuAttachWindow order. */
typedef struct {
    uint32_t *before;
    uint32_t *window;
    uint32_t *after;
    size_t bytes;
} Span;

static Span g_spans[Sdm845GpuAttachWindowCount];

static uint32_t g_arena[0x1c000u / 4u] __attribute__((aligned(4096)));

/* A caller's table pool: the attach passes it to the probe, which owns the build. */
static uint32_t g_pool[0x8000u / 4u] __attribute__((aligned(4096)));

static uint64_t g_now_us;
static unsigned g_waits;

static int clock_now(void *cookie, uint64_t *microseconds)
{
    (void)cookie;
    *microseconds = g_now_us;
    return 0;
}

static int clock_wait(void *cookie, unsigned microseconds)
{
    (void)cookie;
    g_now_us += microseconds;
    g_waits++;
    return 0;
}

/* Two rails shaped like the command DB's packed level lists: a zero entry, then the RPMh levels in ascending
 * order, which is what AdrenoHfiArcVotes' rail() accepts. The GPU levels are the board's 64..416. */
static const uint8_t kGfx[] = {0x00, 0x00, 0x40, 0x00, 0x80, 0x00, 0xc0, 0x00,
                               0x00, 0x01, 0x40, 0x01, 0x80, 0x01, 0xa0, 0x01};
static const uint8_t kMx[] = {0x00, 0x00, 0x40, 0x00, 0x80, 0x00, 0xc0, 0x00,
                              0x00, 0x01, 0x40, 0x01, 0x80, 0x01, 0xa0, 0x01};
static const uint8_t kCx[] = {0x00, 0x00, 0x30, 0x00};

static const Sdm845GpuAttachTables g_tables = {
    kGfx, sizeof(kGfx), kMx, sizeof(kMx), kCx, sizeof(kCx),
};

static const uint8_t kOwnFirmware[64] = {0x5a};

static void seed(Span *span, uint32_t *before, uint32_t *window, uint32_t *after, size_t bytes)
{
    unsigned i;
    for (i = 0; i < GUARD_WORDS; ++i) {
        before[i] = GUARD_VALUE;
        after[i] = GUARD_VALUE;
    }
    memset(window, 0, bytes);
    span->before = before;
    span->window = window;
    span->after = after;
    span->bytes = bytes;
}

static void reset_windows(void)
{
    seed(&g_spans[Sdm845GpuAttachGmuCore], g_core.before, g_core.window, g_core.after, sizeof(g_core.window));
    seed(&g_spans[Sdm845GpuAttachPdc], g_pdc.before, g_pdc.window, g_pdc.after, sizeof(g_pdc.window));
    seed(&g_spans[Sdm845GpuAttachPdcSeq], g_pdcseq.before, g_pdcseq.window, g_pdcseq.after,
         sizeof(g_pdcseq.window));
    seed(&g_spans[Sdm845GpuAttachGpu], g_gpu.before, g_gpu.window, g_gpu.after, sizeof(g_gpu.window));
    seed(&g_spans[Sdm845GpuAttachGcc], g_gcc.before, g_gcc.window, g_gcc.after, sizeof(g_gcc.window));
    seed(&g_spans[Sdm845GpuAttachGpucc], g_gpucc.before, g_gpucc.window, g_gpucc.after, sizeof(g_gpucc.window));
    seed(&g_spans[Sdm845GpuAttachSmmu], g_smmu.before, g_smmu.window, g_smmu.after, sizeof(g_smmu.window));
    memset(g_arena, 0, sizeof(g_arena));
    g_now_us = 0;
    g_waits = 0;
}

static int guards_intact(void)
{
    unsigned w, i;
    for (w = 0; w < Sdm845GpuAttachWindowCount; ++w) {
        for (i = 0; i < GUARD_WORDS; ++i) {
            if (g_spans[w].before[i] != GUARD_VALUE || g_spans[w].after[i] != GUARD_VALUE) {
                return 0;
            }
        }
    }
    return 1;
}

static int untouched(unsigned window)
{
    const Span *span = &g_spans[window];
    size_t i;
    for (i = 0; i < span->bytes / 4; ++i) {
        if (span->window[i]) {
            return 0;
        }
    }
    return 1;
}

static Sdm845GpuAttachRequest make_request(void)
{
    Sdm845GpuAttachRequest request;
    unsigned w;

    memset(&request, 0, sizeof(request));
    for (w = 0; w < Sdm845GpuAttachWindowCount; ++w) {
        request.windows[w].base = (volatile void *)g_spans[w].window;
        request.windows[w].bytes = g_spans[w].bytes;
    }
    request.cookie = NULL;
    request.now_us = clock_now;
    request.wait_us = clock_wait;
    request.arena = g_arena;
    request.arena_bytes = sizeof(g_arena);
    request.ttbr0 = 0x81000000u;
    request.tables = &g_tables;
    return request;
}

static void expect_refusals(void)
{
    static const size_t minima[Sdm845GpuAttachWindowCount] = {
        SDM845_GPU_ATTACH_MIN_CORE, SDM845_GPU_ATTACH_MIN_PDC, SDM845_GPU_ATTACH_MIN_PDC_SEQ,
        SDM845_GPU_ATTACH_MIN_GPU, SDM845_GPU_ATTACH_MIN_GCC, SDM845_GPU_ATTACH_MIN_GPUCC,
        SDM845_GPU_ATTACH_MIN_SMMU,
    };
    Sdm845GpuAttachRequest request;
    Sdm845GpuAttachResult result;
    unsigned i;

    reset_windows();
    request = make_request();
    CHECK_EQ(Sdm845GpuAttach(NULL, &result), Sdm845GpuAttachArgument);
    CHECK_EQ(Sdm845GpuAttach(&request, NULL), Sdm845GpuAttachArgument);

    /* Every window is required, and the mask names the one that was not mapped. Nothing is touched. */
    for (i = 0; i < Sdm845GpuAttachWindowCount; ++i) {
        reset_windows();
        request = make_request();
        request.windows[i].base = NULL;
        CHECK_EQ(Sdm845GpuAttach(&request, &result), Sdm845GpuAttachWindow);
        CHECK_EQ(result.status, Sdm845GpuAttachWindow);
        CHECK_EQ(result.io.missing, 1u << i);
        CHECK_EQ(g_now_us, 0);
        CHECK_EQ(result.io.reads, 0u);
        CHECK_EQ(result.io.writes, 0u);
        CHECK_EQ(result.io.waits, 0u);
        CHECK_EQ(g_waits, 0u);
        CHECK(guards_intact());
    }

    /* A window smaller than its minimum never gets a register access either. */
    for (i = 0; i < Sdm845GpuAttachWindowCount; ++i) {
        reset_windows();
        request = make_request();
        request.windows[i].bytes = minima[i] - 4;
        CHECK_EQ(Sdm845GpuAttach(&request, &result), Sdm845GpuAttachWindow);
        CHECK_EQ(result.io.missing, 0u);
        CHECK_EQ(result.io.writes, 0u);
        CHECK(guards_intact());
    }

    /* A window that is not word aligned is refused for the same reason: a word access would be misaligned. */
    reset_windows();
    request = make_request();
    request.windows[Sdm845GpuAttachSmmu].base = (volatile void *)((uintptr_t)g_smmu.window + 1u);
    CHECK_EQ(Sdm845GpuAttach(&request, &result), Sdm845GpuAttachWindow);
    CHECK_EQ(result.io.writes, 0u);
    CHECK(guards_intact());

    /* The cold start measures time through the caller, so both services are required. */
    reset_windows();
    request = make_request();
    request.now_us = NULL;
    CHECK_EQ(Sdm845GpuAttach(&request, &result), Sdm845GpuAttachServices);
    request = make_request();
    request.wait_us = NULL;
    CHECK_EQ(Sdm845GpuAttach(&request, &result), Sdm845GpuAttachServices);
    CHECK_EQ(result.io.writes, 0u);

    /* The startup tables stay the caller's data: no tables, no probe. */
    reset_windows();
    request = make_request();
    request.tables = NULL;
    CHECK_EQ(Sdm845GpuAttach(&request, &result), Sdm845GpuAttachArgument);

    /* Half a firmware pair is a mistake, not a reason to guess which half was meant. */
    reset_windows();
    request = make_request();
    request.firmware = kOwnFirmware;
    CHECK_EQ(Sdm845GpuAttach(&request, &result), Sdm845GpuAttachArgument);
    request = make_request();
    request.firmware_bytes = sizeof(kOwnFirmware);
    CHECK_EQ(Sdm845GpuAttach(&request, &result), Sdm845GpuAttachArgument);

    /* The board config owns the arena and the poll budget rules, so their refusals arrive as a probe failure. */
    reset_windows();
    request = make_request();
    request.arena = NULL;
    CHECK_EQ(Sdm845GpuAttach(&request, &result), Sdm845GpuAttachProbe);
    CHECK_EQ(result.probe.status, Sdm845GpuProbeArgument);
    request = make_request();
    request.arena_bytes = sizeof(g_arena) - 4;
    CHECK_EQ(Sdm845GpuAttach(&request, &result), Sdm845GpuAttachProbe);
    CHECK_EQ(result.probe.status, Sdm845GpuProbeBoardConfig);
    CHECK_EQ(result.probe.board_status, Sdm845GmuBoardConfigAlignment);
    request = make_request();
    request.ttbr0 = 0;
    CHECK_EQ(Sdm845GpuAttach(&request, &result), Sdm845GpuAttachArgument);
    CHECK_EQ(result.io.writes, 0u);

    /* A root or a pool, one of the two: a caller that names a pool instead is not refused at the door
     * but reaches the probe, which builds the root it will install. */
    reset_windows();
    request = make_request();
    request.ttbr0 = 0;
    request.smmu_pool = g_pool;
    request.smmu_pool_bytes = sizeof g_pool;
    request.smmu_pool_physical = 0x90000000u;
    CHECK(Sdm845GpuAttach(&request, &result) != Sdm845GpuAttachArgument);
    CHECK_EQ(result.io.writes, 0u);
    /* This host's arena sits above the forty-bit output window, so the identity builder refuses there
     * before the first stage runs; package/test_sdm845gmusmmutable.c proves the build itself. */
    CHECK_EQ(result.probe.status, Sdm845GpuProbeSmmuTable);
    CHECK_EQ(result.probe.table_built, 0u);
    CHECK(guards_intact());
}

static void expect_defaults(void)
{
    Sdm845GpuAttachRequest request;
    Sdm845GpuAttachResult result;

    reset_windows();
    request = make_request();
    CHECK_EQ(Sdm845GpuAttach(&request, &result), Sdm845GpuAttachProbe);

    /* The joins: the archive's image, the cold start's budget, the driver's limits, the measured SID. */
    CHECK_EQ(result.startup_status, AdrenoHfiStartupSuccess);
    CHECK_EQ(result.io.firmware_bytes, SDM845_GMU_FIRMWARE_BYTES);
    CHECK_EQ(result.io.poll_budget, SDM845_GPU_ATTACH_POLL_BUDGET);
    CHECK_EQ(result.limits.polls_per_command, SDM845_GPU_ATTACH_POLLS_PER_COMMAND);
    CHECK_EQ(result.limits.wait_interval_us, SDM845_GPU_ATTACH_WAIT_INTERVAL_US);
    CHECK_EQ(result.limits.command_timeout_us, SDM845_GPU_ATTACH_COMMAND_TIMEOUT_US);
    CHECK_EQ(result.limits.total_timeout_us, SDM845_GPU_ATTACH_TOTAL_TIMEOUT_US);
    CHECK_EQ(result.probe.smmu.sid, 5u);
    CHECK_EQ(result.probe.smmu.cbndx, 0u);
    CHECK_EQ(result.probe.board_status, Sdm845GmuBoardConfigSuccess);
    CHECK(result.probe.config.firmware == Sdm845GmuFirmwareImage);
    CHECK_EQ(result.probe.config.firmware_bytes, SDM845_GMU_FIRMWARE_BYTES);
    CHECK_EQ(result.probe.config.chip_id, SDM845_GMU_CHIP_ID);
    CHECK_EQ(result.probe.config.poll_budget, SDM845_GPU_ATTACH_POLL_BUDGET);

    /* RSCC has no window of its own: it is the core window's slice at +0x23000, and its size stops at the
     * window's end rather than claiming a 0x10000 block that would run past it. */
    CHECK(result.io.span[Sdm845GpuAttachWindowCount].base ==
          (volatile uint8_t *)g_core.window + SDM845_GPU_ATTACH_RSCC_OFFSET);
    CHECK_EQ(result.io.span[Sdm845GpuAttachWindowCount].bytes,
             SDM845_GPU_ATTACH_MIN_CORE - SDM845_GPU_ATTACH_RSCC_OFFSET);

    /* Stage one ran the real GCC module against this window to the end: seven writes, which is the measured
     * answer to a window that already reads as powered up. The stage lands in the completed mask. Stage two
     * then stopped before writing anything, because a clock domain it cannot see up is not one it pretends
     * to power, and the failure is reported with the stage rather than swallowed. */
    CHECK_EQ(result.probe.status, Sdm845GpuProbeBringUp);
    CHECK_EQ(result.probe.bringup.stage, Sdm845GpuBringUpGpucc);
    CHECK_EQ(result.probe.bringup.completed, 0x1u);
    CHECK_EQ(result.probe.bringup.gcc_status, Sdm845GccSuccess);
    CHECK_EQ(result.probe.bringup.gpucc_status, Sdm845GpuccTimeout);
    CHECK_EQ(result.io.writes, 7u);
    CHECK(result.io.reads > 0);
    /* The stage's polls delay through the caller's clock, which is the only clock the cold start has. */
    CHECK(result.io.waits > 0);
    CHECK(g_waits == result.io.waits);
    CHECK(guards_intact());

    /* Every later window is untouched, which is the bring-up contract: stop at the first failure. */
    CHECK(untouched(Sdm845GpuAttachGpucc));
    CHECK(untouched(Sdm845GpuAttachPdc));
    CHECK(untouched(Sdm845GpuAttachPdcSeq));
    CHECK(untouched(Sdm845GpuAttachGpu));
    CHECK(untouched(Sdm845GpuAttachSmmu));
    CHECK(untouched(Sdm845GpuAttachGmuCore));
}

static void expect_explicit(void)
{
    Sdm845GpuAttachRequest request;
    Sdm845GpuAttachResult result;
    Sdm845GmuStartupLimits limits;

    limits.polls_per_command = 8;
    limits.wait_interval_us = 50;
    limits.command_timeout_us = 2000;
    limits.total_timeout_us = 20000;
    reset_windows();
    request = make_request();
    request.firmware = kOwnFirmware;
    request.firmware_bytes = sizeof(kOwnFirmware);
    request.poll_budget = 100;
    request.smmu_sid = 5;
    request.smmu_cbndx = 1;
    request.limits = &limits;
    CHECK_EQ(Sdm845GpuAttach(&request, &result), Sdm845GpuAttachProbe);
    CHECK_EQ(result.io.firmware_bytes, sizeof(kOwnFirmware));
    CHECK(result.probe.config.firmware == kOwnFirmware);
    CHECK_EQ(result.probe.config.firmware_bytes, sizeof(kOwnFirmware));
    CHECK_EQ(result.io.poll_budget, 100u);
    CHECK_EQ(result.probe.config.poll_budget, 100u);
    CHECK_EQ(result.limits.polls_per_command, 8u);
    CHECK_EQ(result.limits.wait_interval_us, 50u);
    CHECK_EQ(result.probe.smmu.sid, 5u);
    CHECK_EQ(result.probe.smmu.cbndx, 1u);
    CHECK(guards_intact());
}

static void expect_names(void)
{
    CHECK(strcmp(Sdm845GpuAttachStatusName(Sdm845GpuAttachSuccess), "success") == 0);
    CHECK(strcmp(Sdm845GpuAttachStatusName(Sdm845GpuAttachArgument), "argument") == 0);
    CHECK(strcmp(Sdm845GpuAttachStatusName(Sdm845GpuAttachWindow), "window") == 0);
    CHECK(strcmp(Sdm845GpuAttachStatusName(Sdm845GpuAttachServices), "services") == 0);
    CHECK(strcmp(Sdm845GpuAttachStatusName(Sdm845GpuAttachStartup), "startup") == 0);
    CHECK(strcmp(Sdm845GpuAttachStatusName(Sdm845GpuAttachProbe), "probe") == 0);
    CHECK(strcmp(Sdm845GpuAttachStatusName((Sdm845GpuAttachStatus)99), "unknown") == 0);
}

/* The flat path: a board with no IOKit providers hands over three mapped ranges and nothing else.
 * It has to reach the same stages over the same registers as the adapter path, and it has to refuse
 * the same three things that path refuses -- a missing window, a short one and a misaligned one --
 * because the point of the second path is that it is the same bring-up with a simpler caller, not a
 * second implementation with its own opinions. */
static void expect_windows(void)
{
    Sdm845GpuAttachRequest request;
    Sdm845GpuAttachRequest adapter;
    Sdm845GpuAttachResult flat_result;
    Sdm845GpuAttachResult adapter_result;
    unsigned w;

    /* The same board, twice. Stage one runs the real GCC module and succeeds; stage two stops on the
     * zeroed CX registers, which is what the adapter path found there too. Only the shape of the
     * caller differs, so the two results have to agree stage for stage. */
    reset_windows();
    adapter = make_request();
    CHECK_EQ(Sdm845GpuAttach(&adapter, &adapter_result), Sdm845GpuAttachProbe);

    reset_windows();
    request = make_request();
    request.flat_windows = 1u;
    CHECK_EQ(Sdm845GpuAttach(&request, &flat_result), Sdm845GpuAttachProbe);

    CHECK_EQ(flat_result.probe.status, adapter_result.probe.status);
    CHECK_EQ(flat_result.probe.bringup.stage, adapter_result.probe.bringup.stage);
    CHECK_EQ(flat_result.probe.bringup.completed, adapter_result.probe.bringup.completed);
    CHECK_EQ(flat_result.probe.bringup.gcc_status, Sdm845GccSuccess);
    CHECK_EQ(flat_result.probe.bringup.gpucc_status, Sdm845GpuccTimeout);
    CHECK_EQ(flat_result.probe.bringup.completed, 0x1u);
    /* The counters live in this module's span adapters, not in the flat ones the probe builds, so a
     * caller that took the flat path gets the stages' verdict and not this call's traffic. What the
     * two paths have to agree on is the verdict, which the checks above already hold. */
    CHECK_EQ(flat_result.io.reads, 0u);
    CHECK_EQ(flat_result.io.writes, 0u);
    /* Nothing past the stage that failed was written, on either path. */
    CHECK(guards_intact());
    CHECK(untouched(Sdm845GpuAttachGmuCore));
    CHECK(untouched(Sdm845GpuAttachSmmu));
    CHECK(untouched(Sdm845GpuAttachGpu));

    /* A missing window is the window refusal, and it happens before a single read: the caller said
     * which board it is and left a range out of it. */
    for (w = 0; w < Sdm845GpuAttachWindowCount; ++w) {
        reset_windows();
        request = make_request();
        request.flat_windows = 1u;
        request.windows[w] = (Sdm845GpuAttachSpan){NULL, 0u};
        /* The span a window is missing from is refused here, before any adapter sees it: which board
         * this is was answered, and a range asked for and not named has no window to probe. */
        CHECK_EQ(Sdm845GpuAttach(&request, &flat_result), Sdm845GpuAttachWindow);
        CHECK_EQ(flat_result.io.writes, 0u);
        CHECK(guards_intact());
    }

    /* A short or misaligned window is refused for the same reason: a register access would land
     * outside it or be misaligned. The sizes are the module minimums, so "short" means one word
     * under the smallest sound declaration. */
    {
        static const size_t minima[Sdm845GpuAttachWindowCount] = {
            SDM845_GPU_ATTACH_MIN_CORE, SDM845_GPU_ATTACH_MIN_PDC, SDM845_GPU_ATTACH_MIN_PDC_SEQ,
            SDM845_GPU_ATTACH_MIN_GPU, SDM845_GPU_ATTACH_MIN_GCC, SDM845_GPU_ATTACH_MIN_GPUCC,
            SDM845_GPU_ATTACH_MIN_SMMU,
        };
        static const unsigned flat[3] = {Sdm845GpuAttachGcc, Sdm845GpuAttachGpucc, Sdm845GpuAttachSmmu};
        unsigned i;

        for (i = 0; i < 3u; ++i) {
            reset_windows();
            request = make_request();
            request.flat_windows = 1u;
            request.windows[flat[i]] =
                (Sdm845GpuAttachSpan){request.windows[flat[i]].base, minima[flat[i]] - 4u};
            /* A short window is caught by the same check a missing one is: the three flat windows are
             * about to drive stages that write registers, and this module refuses to hand them one it
             * cannot bound. Sdm845GpuAttach's own window rules run first and answer for it here. */
            CHECK_EQ(Sdm845GpuAttach(&request, &flat_result), Sdm845GpuAttachWindow);
            CHECK_EQ(flat_result.io.writes, 0u);
            CHECK(guards_intact());

            reset_windows();
            request = make_request();
            request.flat_windows = 1u;
            request.windows[flat[i]] = (Sdm845GpuAttachSpan){
                (volatile void *)((uintptr_t)request.windows[flat[i]].base + 1u),
                request.windows[flat[i]].bytes};
            /* A misaligned base is a window a volatile uint32_t access cannot address either. */
            CHECK_EQ(Sdm845GpuAttach(&request, &flat_result), Sdm845GpuAttachWindow);
            CHECK_EQ(flat_result.io.writes, 0u);
            CHECK(guards_intact());
        }
    }

    /* The flat request is the same board described a second way, so it reaches the same stages and
     * stops at the same one: nothing about the shape of the caller changes what the hardware does. */
    reset_windows();
    request = make_request();
    request.flat_windows = 1u;
    CHECK_EQ(Sdm845GpuAttach(&request, &flat_result), Sdm845GpuAttachProbe);
    CHECK_EQ(flat_result.probe.status, adapter_result.probe.status);
    CHECK_EQ(flat_result.probe.bringup.stage, adapter_result.probe.bringup.stage);
    CHECK_EQ(flat_result.probe.bringup.completed, adapter_result.probe.bringup.completed);
    CHECK_EQ(flat_result.probe.bringup.gcc_status, adapter_result.probe.bringup.gcc_status);
    CHECK_EQ(flat_result.probe.bringup.gpucc_status, adapter_result.probe.bringup.gpucc_status);
    CHECK(guards_intact());
}

int main(void)
{
    expect_refusals();
    expect_defaults();
    expect_explicit();
    expect_names();
    expect_windows();

    printf("sdm845-gpu-attach: %u checks, %u failures\n", g_checks, g_failures);
    if (!g_failures) {
        printf("sdm845-gpu-attach: the six window refusals, the derived RSCC slice, the firmware and poll "
               "defaults, the caller's tables and limits, and the first real stage against the caller's "
               "window passed\n");
    }
    return g_failures ? 1 : 0;
}
