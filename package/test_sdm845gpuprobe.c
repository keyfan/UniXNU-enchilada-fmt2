/*
 * test_sdm845gpuprobe.c -- the board entry's joins: arena carve, SMMU defaults, device zeroing and the
 * four stages, with stub ops so the fake register files stay out of this test.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "Sdm845GpuProbe.h"

#define CHECK(cond) do { if (!(cond)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

enum { GccStep, GpuccStep, SmmuStep, GmuStep, StepCount };

static unsigned g_order[StepCount], g_calls;
static int g_fail;
static const void *g_seen_startup, *g_seen_limits, *g_seen_device;
static Sdm845GmuBoardSpan g_spans[4];

static void reset_stubs(void)
{
    memset(g_order, 0, sizeof g_order);
    g_calls = 0;
    g_fail = -1;
    g_seen_startup = g_seen_limits = g_seen_device = NULL;
}

static Sdm845GccStatus stub_gcc(const Sdm845GccIo *io, Sdm845GccResult *r)
{
    (void)io;
    memset(r, 0, sizeof *r);
    g_order[g_calls++] = GccStep;
    return g_fail == GccStep ? Sdm845GccIoError : Sdm845GccSuccess;
}

static Sdm845GpuccStatus stub_gpucc(const Sdm845GpuccIo *io, Sdm845GpuccResult *r)
{
    (void)io;
    memset(r, 0, sizeof *r);
    g_order[g_calls++] = GpuccStep;
    return g_fail == GpuccStep ? Sdm845GpuccIoError : Sdm845GpuccSuccess;
}

static int stub_smmu(const Sdm845GmuSmmuIo *io, const Sdm845GmuSmmuConfig *config, Sdm845GmuSmmuResult *r)
{
    (void)io;
    (void)config;
    memset(r, 0, sizeof *r);
    g_order[g_calls++] = SmmuStep;
    return g_fail == SmmuStep ? 0 : 1;
}

static Sdm845GmuStatus stub_gmu(Sdm845GmuDevice *device, const Sdm845GmuConfig *config,
                                const AdrenoHfiStartupConfig *startup, const Sdm845GmuStartupLimits *limits,
                                Sdm845GmuStartupResult *r)
{
    (void)config;
    (void)startup;
    (void)limits;
    memset(r, 0, sizeof *r);
    r->load.phase = 1;
    g_order[g_calls++] = GmuStep;
    g_seen_startup = startup;
    g_seen_limits = limits;
    g_seen_device = device;
    return g_fail == GmuStep ? Sdm845GmuTimeout : Sdm845GmuSuccess;
}

static const Sdm845GpuBringUpOps g_ops = {stub_gcc, stub_gpucc, stub_smmu, stub_gmu};

static _Alignas(4096) unsigned char g_arena[0x20000];
static const unsigned char g_firmware[64] = {0x5a};
static const Sdm845GmuServices g_services = {NULL, NULL, NULL};
static const Sdm845GmuIo g_gmu_io = {NULL, {0x30000, 0x10000, 0x10000}, NULL, NULL, NULL};

static Sdm845GmuStartupLimits g_limits = {8, 100, 10000, 100000};

static AdrenoHfiStartupConfig new_startup(void)
{
    AdrenoHfiStartupConfig s;
    memset(&s, 0, sizeof s);
    s.gpu_count = 2;
    s.gpu[0] = (AdrenoHfiPerformanceLevel){0, 0};
    s.gpu[1] = (AdrenoHfiPerformanceLevel){257000000, 64};
    s.gmu_count = 2;
    s.gmu[0] = (AdrenoHfiPerformanceLevel){0, 0};
    s.gmu[1] = (AdrenoHfiPerformanceLevel){200000000, 48};
    s.bandwidth_count = 1;
    s.cnoc_count = 1;
    s.ddr_count = 1;
    s.cnoc_wait_mask = 1;
    s.ddr_wait_mask = 1;
    s.cnoc_addresses[0] = 0x40000000;
    s.ddr_addresses[0] = 0x60000000;
    s.cnoc_data[0][0] = 0x40000000;
    s.ddr_data[0][0] = 0x40000000;
    return s;
}

static Sdm845GpuProbePlan new_plan(const AdrenoHfiStartupConfig *startup)
{
    static const Sdm845GccIo gcc;
    static const Sdm845GpuccIo gpucc;
    static const Sdm845GmuSmmuIo smmu;
    Sdm845GpuProbePlan p;
    memset(&p, 0, sizeof p);
    p.gcc = &gcc;
    p.gpucc = &gpucc;
    p.gmu_io = &g_gmu_io;
    p.gmu_services = &g_services;
    p.smmu_io = &smmu;
    p.firmware = g_firmware;
    p.firmware_bytes = sizeof g_firmware;
    p.arena = g_arena;
    p.arena_bytes = sizeof g_arena;
    p.poll_budget = 64;
    p.smmu_sid = 4;
    p.smmu_cbndx = 0;
    p.ttbr0 = 0xa8301000ull;
    p.startup = startup;
    p.limits = &g_limits;
    (void)g_spans;
    return p;
}

static int expect_success(void)
{
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GpuProbePlan plan = new_plan(&startup);
    Sdm845GpuProbeResult result;
    reset_stubs();
    CHECK(Sdm845GpuProbe(&plan, &g_ops, &result) == Sdm845GpuProbeSuccess);
    CHECK(result.status == Sdm845GpuProbeSuccess);
    CHECK(result.board_status == Sdm845GmuBoardConfigSuccess);
    CHECK(g_calls == StepCount);
    for (unsigned i = 0; i < StepCount; ++i) CHECK(g_order[i] == i);
    CHECK(result.bringup.stage == Sdm845GpuBringUpStageCount);
    CHECK(result.config.chip_id == SDM845_GMU_CHIP_ID);
    CHECK(result.config.poll_budget == 64u);
    CHECK(result.config.icache.iova == 0x4000u && result.config.icache.bytes == 0x20000u - 3u * 0x4000u);
    CHECK(result.config.hfi.iova == 0x20000000u && result.config.hfi.bytes == 0x4000u);
    CHECK(result.config.log.iova == 0x10000000u && result.config.log.bytes == 0x4000u);
    CHECK(result.config.dummy.iova == 0x60000000u && result.config.dummy.bytes == 0x4000u);
    CHECK(result.config.icache.cpu != NULL);
    CHECK(result.smmu.sid == 4u && result.smmu.cbndx == 0u && result.smmu.ttbr0 == 0xa8301000ull);
    CHECK(result.smmu.cbar == SDM845_SMMU_CBAR_S1_TRANS_S2_BYPASS);
    CHECK(result.smmu.sctlr == SDM845_SMMU_SCTLR_DEFAULT && result.smmu.tcr == SDM845_SMMU_TCR_DEFAULT);
    CHECK(result.smmu.tcr2 == SDM845_SMMU_TCR2_DEFAULT);
    CHECK(result.smmu.mair0 == 0x0000ff00u && result.smmu.mair1 == 0u);
    CHECK(result.device.io.cookie == g_gmu_io.cookie && result.device.io.bytes[0] == 0x30000u);
    CHECK(result.device.poisoned == 0u && result.device.boot_attempted == 0u);
    CHECK(g_seen_startup == &startup && g_seen_limits == &g_limits);
    CHECK(g_seen_device == &result.device);
    CHECK(result.bringup.smmu_status == 1);
    CHECK(result.bringup.gmu.load.phase == 1u);
    return 0;
}

static int expect_argument(void)
{
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GpuProbePlan plan = new_plan(&startup);
    Sdm845GpuProbeResult result;

    reset_stubs();
    CHECK(Sdm845GpuProbe(NULL, &g_ops, &result) == Sdm845GpuProbeArgument);
    CHECK(result.status == Sdm845GpuProbeArgument && g_calls == 0);

    Sdm845GpuProbePlan p = plan;
    p.gmu_services = NULL;
    CHECK(Sdm845GpuProbe(&p, &g_ops, &result) == Sdm845GpuProbeArgument);
    CHECK(g_calls == 0);

    p = plan;
    p.startup = NULL;
    CHECK(Sdm845GpuProbe(&p, &g_ops, &result) == Sdm845GpuProbeArgument);
    p = plan;
    p.arena = NULL;
    CHECK(Sdm845GpuProbe(&p, &g_ops, &result) == Sdm845GpuProbeArgument);
    p = plan;
    p.poll_budget = 0;
    CHECK(Sdm845GpuProbe(&p, &g_ops, &result) == Sdm845GpuProbeArgument);
    CHECK(g_calls == 0);
    return 0;
}

static int expect_board_config(void)
{
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GpuProbePlan plan = new_plan(&startup);
    Sdm845GpuProbeResult result;

    reset_stubs();
    Sdm845GpuProbePlan p = plan;
    p.arena_bytes = 0x1c000u;
    CHECK(Sdm845GpuProbe(&p, &g_ops, &result) == Sdm845GpuProbeSuccess); /* exactly 112 KiB is accepted */
    CHECK(result.config.icache.bytes == 0x10000u);
    CHECK(result.board_status == Sdm845GmuBoardConfigSuccess);
    reset_stubs();

    p = plan;
    p.arena_bytes = 0x1b000u;
    CHECK(Sdm845GpuProbe(&p, &g_ops, &result) == Sdm845GpuProbeBoardConfig);
    CHECK(result.board_status == Sdm845GmuBoardConfigWindow);
    CHECK(result.status == Sdm845GpuProbeBoardConfig && g_calls == 0);

    p = plan;
    p.firmware_bytes = 8;
    CHECK(Sdm845GpuProbe(&p, &g_ops, &result) == Sdm845GpuProbeBoardConfig);
    CHECK(result.board_status == Sdm845GmuBoardConfigFirmware);

    p = plan;
    p.poll_budget = 2048;
    CHECK(Sdm845GpuProbe(&p, &g_ops, &result) == Sdm845GpuProbeBoardConfig);
    CHECK(result.board_status == Sdm845GmuBoardConfigPollBudget);

    p = plan;
    p.arena = (void *)((uintptr_t)g_arena + 0x800u);
    CHECK(Sdm845GpuProbe(&p, &g_ops, &result) == Sdm845GpuProbeBoardConfig);
    CHECK(result.board_status == Sdm845GmuBoardConfigAlignment);
    CHECK(g_calls == 0);
    return 0;
}

static int expect_smmu_config(void)
{    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GpuProbePlan plan = new_plan(&startup);
    Sdm845GpuProbeResult result;

    reset_stubs();
    Sdm845GpuProbePlan p = plan;
    p.ttbr0 = 0xa8301802ull;
    CHECK(Sdm845GpuProbe(&p, &g_ops, &result) == Sdm845GpuProbeSmmuConfig);
    CHECK(result.smmu.sid == 0u && result.smmu.ttbr0 == 0ull);
    CHECK(g_calls == 0);

    p = plan;
    p.smmu_sid = 0x10000u;
    CHECK(Sdm845GpuProbe(&p, &g_ops, &result) == Sdm845GpuProbeSmmuConfig);
    p = plan;
    p.smmu_cbndx = 64u;
    CHECK(Sdm845GpuProbe(&p, &g_ops, &result) == Sdm845GpuProbeSmmuConfig);
    CHECK(g_calls == 0);
    return 0;
}

static int expect_smmu_table(void)
{
    /* No root, but a pool: the probe builds the root the caller does not have. This host's arena sits
     * above the forty-bit output window the context uses, so the identity builder refuses here before
     * the first stage runs; package/test_sdm845gmusmmutable.c proves the build itself, and the phone's
     * payload is where the arena's addresses are its physical ones. */
    static uint32_t pool[0x8000u / 4u] __attribute__((aligned(4096)));
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GpuProbePlan plan = new_plan(&startup);
    Sdm845GpuProbeResult result;

    reset_stubs();
    Sdm845GpuProbePlan p = plan;
    p.ttbr0 = 0;
    p.smmu_pool = pool;
    p.smmu_pool_bytes = sizeof pool;
    p.smmu_pool_physical = 0x90000000u;
    CHECK(Sdm845GpuProbe(&p, &g_ops, &result) == Sdm845GpuProbeSmmuTable);
    CHECK(result.table_built == 0u);
    CHECK(result.smmu.ttbr0 == 0ull);
    CHECK(g_calls == 0);

    /* A pool below the page floor is still a pool: the table build refuses it by name, not the door. */
    p = plan;
    p.ttbr0 = 0;
    p.smmu_pool = pool;
    p.smmu_pool_bytes = 0x1000u;
    CHECK(Sdm845GpuProbe(&p, &g_ops, &result) == Sdm845GpuProbeSmmuTable);
    CHECK(result.table_built == 0u);
    CHECK(g_calls == 0);

    /* Neither a root nor a pool is the context's own refusal, and it comes first. */
    p = plan;
    p.ttbr0 = 0;
    CHECK(Sdm845GpuProbe(&p, &g_ops, &result) == Sdm845GpuProbeSmmuConfig);
    CHECK(g_calls == 0);
    return 0;
}

static int expect_stage_failure(void)
{
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GpuProbePlan plan = new_plan(&startup);
    Sdm845GpuProbeResult result;

    for (int stage = GccStep; stage < StepCount; ++stage) {
        reset_stubs();
        g_fail = stage;
        CHECK(Sdm845GpuProbe(&plan, &g_ops, &result) == Sdm845GpuProbeBringUp);
        CHECK(result.status == Sdm845GpuProbeBringUp);
        CHECK(result.bringup.stage == (Sdm845GpuBringUpStage)stage);
        CHECK(g_calls == (unsigned)(stage + 1));
        if (stage == GmuStep) CHECK(result.bringup.gmu.load.phase == 1u);
    }
    return 0;
}

static int expect_default_ops(void)
{
    /* No ops: the default set runs, and the first stage fails on this null-function I/O, which is
     * enough to show the fallback happened. */
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GpuProbePlan plan = new_plan(&startup);
    Sdm845GpuProbeResult result;
    reset_stubs();
    CHECK(Sdm845GpuProbe(&plan, NULL, &result) == Sdm845GpuProbeBringUp);
    CHECK(result.bringup.stage == Sdm845GpuBringUpGcc);
    CHECK(result.bringup.gcc_status == Sdm845GccArgument);
    return 0;
}

int main(void)
{
    if (expect_success()) return 1;
    if (expect_argument()) return 1;
    if (expect_board_config()) return 1;
    if (expect_smmu_config()) return 1;
    if (expect_smmu_table()) return 1;
    if (expect_stage_failure()) return 1;
    if (expect_default_ops()) return 1;
    puts("sdm845-gpu-probe: the plan joins, the SMMU defaults, the stop-at-first-failure order and nine "
         "refusal controls passed");
    return 0;
}