/*
 * test_sdm845gpuhoot.c -- the board entry's policy: the 32 KiB image, the measured SMMU context
 * and the poll budget, then a refusal that proves the probe is really the thing being called.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "Sdm845GpuBoot.h"

#define CHECK(cond) do { if (!(cond)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static _Alignas(4096) unsigned char g_arena[0x20000];
static unsigned char g_firmware[SDM845_GPU_BOOT_FIRMWARE_BYTES];
static const Sdm845GmuServices g_services = {NULL, NULL, NULL};
static const Sdm845GmuIo g_gmu_io = {NULL, {0x30000, 0x10000, 0x10000}, NULL, NULL, NULL};
static Sdm845GmuStartupLimits g_limits = {8, 100, 10000, 100000};
static const Sdm845GccIo g_gcc = {NULL, NULL, NULL, NULL, NULL};
static const Sdm845GpuccIo g_gpucc = {NULL, NULL, NULL, NULL, NULL};
static const Sdm845GmuSmmuIo g_smmu = {NULL, NULL, NULL, NULL, NULL};
static AdrenoHfiStartupConfig g_startup;

static Sdm845GpuBootPlan valid_plan(void)
{
    Sdm845GpuBootPlan plan;
    memset(&plan, 0, sizeof plan);
    memset(&g_startup, 0, sizeof g_startup);
    g_startup.legacy = 1;
    plan.gcc = &g_gcc;
    plan.gpucc = &g_gpucc;
    plan.gmu_io = &g_gmu_io;
    plan.gmu_services = &g_services;
    plan.smmu_io = &g_smmu;
    plan.firmware = g_firmware;
    plan.firmware_bytes = SDM845_GPU_BOOT_FIRMWARE_BYTES;
    plan.arena = g_arena;
    plan.arena_bytes = sizeof g_arena;
    plan.ttbr0 = 0x00000000C0000000ull;
    plan.startup = &g_startup;
    plan.limits = &g_limits;
    return plan;
}

static int case_defaults(void)
{
    CHECK(SDM845_GPU_BOOT_FIRMWARE_BYTES == 32768u);
    CHECK(SDM845_GPU_BOOT_SMMU_SID == 4u);
    CHECK(SDM845_GPU_BOOT_CBNDX == 0u);
    Sdm845GpuBootPlan boot = valid_plan();
    Sdm845GpuProbePlan probe;
    memset(&probe, 0xaa, sizeof probe);
    CHECK(Sdm845GpuBootPlanInit(&boot, &probe) == Sdm845GpuProbeSuccess);
    CHECK(probe.gcc == &g_gcc);
    CHECK(probe.gpucc == &g_gpucc);
    CHECK(probe.gmu_io == &g_gmu_io);
    CHECK(probe.gmu_services == &g_services);
    CHECK(probe.smmu_io == &g_smmu);
    CHECK(probe.firmware == g_firmware);
    CHECK(probe.firmware_bytes == 32768u);
    CHECK(probe.arena == g_arena);
    CHECK(probe.arena_bytes == sizeof g_arena);
    CHECK(probe.ttbr0 == 0x00000000C0000000ull);
    CHECK(probe.startup == &g_startup);
    CHECK(probe.limits == &g_limits);
    CHECK(probe.poll_budget == SDM845_GPU_BOOT_POLL_BUDGET);
    CHECK(probe.smmu_sid == 4u);
    CHECK(probe.smmu_cbndx == 0u);
    return 0;
}

static int case_poll_budget(void)
{
    Sdm845GpuBootPlan boot = valid_plan();
    Sdm845GpuProbePlan probe;
    Sdm845GmuConfig config;
    memset(&config, 0, sizeof config);
    boot.poll_budget = 512;
    CHECK(Sdm845GpuBootPlanInit(&boot, &probe) == Sdm845GpuProbeSuccess);
    CHECK(probe.poll_budget == 512u);
    /* The default is not just recorded, it is handed to the gate that consumes it.  The old
     * 200000 was refused here with Sdm845GmuBoardConfigPollBudget, and no test noticed because
     * every case either stopped at the initialiser or failed on the arena before this check. */
    boot = valid_plan();
    CHECK(Sdm845GpuBootPlanInit(&boot, &probe) == Sdm845GpuProbeSuccess);
    CHECK(probe.poll_budget == SDM845_GPU_BOOT_POLL_BUDGET);
    CHECK(probe.poll_budget == 101u);
    CHECK(Sdm845GmuBoardArenaInit(g_arena, (uint32_t)sizeof g_arena, g_firmware,
                                  SDM845_GPU_BOOT_FIRMWARE_BYTES, probe.poll_budget,
                                  &config) == Sdm845GmuBoardConfigSuccess);
    CHECK(config.poll_budget == 101u);
    /* And the count the 10 ms wall clock can reach is exactly the default, so nothing above it
     * is reachable: 101 reads at 100 us is 10 ms of reads. */
    CHECK((probe.poll_budget - 1u) * 100u >= 10000u);
    CHECK((probe.poll_budget - 2u) * 100u < 10000u);
    return 0;
}

static int case_firmware_length(void)
{
    Sdm845GpuProbePlan probe;
    Sdm845GpuBootPlan boot = valid_plan();
    boot.firmware_bytes = SDM845_GPU_BOOT_FIRMWARE_BYTES - 1u;
    CHECK(Sdm845GpuBootPlanInit(&boot, &probe) == Sdm845GpuProbeArgument);
    CHECK(probe.gcc == NULL && probe.smmu_sid == 0u);
    boot = valid_plan();
    boot.firmware_bytes = 0u;
    CHECK(Sdm845GpuBootPlanInit(&boot, &probe) == Sdm845GpuProbeArgument);
    return 0;
}

static int case_refusals(void)
{
    Sdm845GpuProbePlan probe;
    Sdm845GpuBootPlan boot = valid_plan();
    CHECK(Sdm845GpuBootPlanInit(NULL, &probe) == Sdm845GpuProbeArgument);
    CHECK(Sdm845GpuBootPlanInit(&boot, NULL) == Sdm845GpuProbeArgument);
    struct { const void *gcc, *gpucc, *gmu_io, *gmu_services, *smmu_io, *firmware, *arena, *startup, *limits; } missing[] = {
        {NULL, &g_gpucc, &g_gmu_io, &g_services, &g_smmu, g_firmware, g_arena, &g_startup, &g_limits},
        {&g_gcc, NULL, &g_gmu_io, &g_services, &g_smmu, g_firmware, g_arena, &g_startup, &g_limits},
        {&g_gcc, &g_gpucc, NULL, &g_services, &g_smmu, g_firmware, g_arena, &g_startup, &g_limits},
        {&g_gcc, &g_gpucc, &g_gmu_io, NULL, &g_smmu, g_firmware, g_arena, &g_startup, &g_limits},
        {&g_gcc, &g_gpucc, &g_gmu_io, &g_services, NULL, g_firmware, g_arena, &g_startup, &g_limits},
        {&g_gcc, &g_gpucc, &g_gmu_io, &g_services, &g_smmu, NULL, g_arena, &g_startup, &g_limits},
        {&g_gcc, &g_gpucc, &g_gmu_io, &g_services, &g_smmu, g_firmware, NULL, &g_startup, &g_limits},
        {&g_gcc, &g_gpucc, &g_gmu_io, &g_services, &g_smmu, g_firmware, g_arena, NULL, &g_limits},
        {&g_gcc, &g_gpucc, &g_gmu_io, &g_services, &g_smmu, g_firmware, g_arena, &g_startup, NULL},
    };
    for (unsigned i = 0; i < sizeof missing / sizeof missing[0]; ++i) {
        boot = valid_plan();
        boot.gcc = missing[i].gcc;
        boot.gpucc = missing[i].gpucc;
        boot.gmu_io = missing[i].gmu_io;
        boot.gmu_services = missing[i].gmu_services;
        boot.smmu_io = missing[i].smmu_io;
        boot.firmware = missing[i].firmware;
        boot.arena = (void *)missing[i].arena;
        boot.startup = missing[i].startup;
        boot.limits = missing[i].limits;
        CHECK(Sdm845GpuBootPlanInit(&boot, &probe) == Sdm845GpuProbeArgument);
    }
    return 0;
}

static int case_forwarding(void)
{
    Sdm845GpuBootPlan boot = valid_plan();
    Sdm845GpuProbeResult result;
    CHECK(Sdm845GpuBoot(NULL, &result) == Sdm845GpuProbeArgument);
    memset(&result, 0xaa, sizeof result);
    boot.arena_bytes = 0x1000; /* below the arena minimum: the probe's own board-config refusal */
    CHECK(Sdm845GpuBoot(&boot, &result) == Sdm845GpuProbeBoardConfig);
    CHECK(result.status == Sdm845GpuProbeBoardConfig);
    CHECK(result.board_status == Sdm845GmuBoardConfigWindow);
    CHECK(Sdm845GpuBoot(&boot, NULL) == Sdm845GpuProbeArgument);
    return 0;
}

int main(void)
{
    if (case_defaults() || case_poll_budget() || case_firmware_length() || case_refusals() || case_forwarding())
        return 1;
    printf("sdm845-gpu-boot: the 32 KiB image, the measured SMMU context, the default poll budget and every refusal around them passed\n");
    return 0;
}
