/*
 * test_sdm845gpustart.c -- the start order: cold start, then GX, then the first perf vote.  The
 * stubs record the order and the index they saw, so a step that runs out of turn or a vote sent
 * to a collapsed GX is visible here instead of on the device.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "Sdm845GpuStart.h"

#define CHECK(cond) do { if (!(cond)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)
#define CHECK_EQ(got, want) do { unsigned long long g = (unsigned long long)(got), w = (unsigned long long)(want); \
    if (g != w) { printf("%s:%d: %s = %llu (0x%llx), wanted %llu (0x%llx)\n", __FILE__, __LINE__, #got, g, g, w, w); return 1; } } while (0)

static char g_order[8];
static unsigned g_order_count;
static unsigned g_perf;

static void note(char step)
{
    if (g_order_count < sizeof g_order - 1) {
        g_order[g_order_count++] = step;
        g_order[g_order_count] = 0;
    }
}

static Sdm845GpuProbeStatus stub_boot(const Sdm845GpuBootPlan *boot, Sdm845GpuProbeResult *result)
{
    (void)boot;
    note('B');
    memset(result, 0, sizeof *result);
    result->status = Sdm845GpuProbeSuccess;
    return Sdm845GpuProbeSuccess;
}

static Sdm845GmuStatus stub_power_gx(Sdm845GmuDevice *device, unsigned perf_index, Sdm845GmuGxResult *result)
{
    (void)device;
    note('P');
    g_perf = perf_index;
    memset(result, 0, sizeof *result);
    result->gx_on = 1u;
    result->gx_after = 0u;
    return Sdm845GmuSuccess;
}

static Sdm845GmuStatus stub_set_freq(Sdm845GmuDevice *device, unsigned perf_index, Sdm845GmuGxResult *result)
{
    (void)device;
    note('F');
    g_perf = perf_index;
    memset(result, 0, sizeof *result);
    result->vote_status = 1u;
    result->dcvs_return = 0u;
    return Sdm845GmuSuccess;
}

static Sdm845GmuStatus fail_power(Sdm845GmuDevice *device, unsigned perf_index, Sdm845GmuGxResult *result)
{
    (void)device;
    (void)perf_index;
    note('P');
    memset(result, 0, sizeof *result);
    return Sdm845GmuBusy;
}

static Sdm845GmuStatus collapsed_power(Sdm845GmuDevice *device, unsigned perf_index, Sdm845GmuGxResult *result)
{
    (void)device;
    (void)perf_index;
    note('P');
    memset(result, 0, sizeof *result);
    result->gx_on = 0u;
    return Sdm845GmuSuccess;
}

static Sdm845GmuStatus fail_freq(Sdm845GmuDevice *device, unsigned perf_index, Sdm845GmuGxResult *result)
{
    (void)device;
    (void)perf_index;
    note('F');
    memset(result, 0, sizeof *result);
    return Sdm845GmuFault;
}

static const Sdm845GpuStartOps g_stub_ops = {stub_boot, stub_power_gx, stub_set_freq};

static Sdm845GpuBootPlan g_boot;

static Sdm845GpuStartPlan plan(void)
{
    Sdm845GpuStartPlan p;
    memset(&p, 0, sizeof p);
    p.boot = &g_boot;
    return p;
}

static int case_order(void)
{
    Sdm845GpuStartPlan p = plan();
    Sdm845GpuStartResult result;
    memset(&g_order, 0, sizeof g_order);
    g_order_count = 0;
    g_perf = 0;
    CHECK(Sdm845GpuStart(&p, &g_stub_ops, &result) == Sdm845GpuStartSuccess);
    CHECK(strcmp(g_order, "BPF") == 0);
    CHECK_EQ(g_perf, SDM845_GPU_START_PERF_INDEX);
    CHECK_EQ(SDM845_GPU_START_PERF_INDEX, 7u);
    CHECK_EQ(result.status, Sdm845GpuStartSuccess);
    CHECK_EQ(result.power.gx_on, 1u);
    CHECK_EQ(result.freq.vote_status, 1u);
    CHECK(strcmp(Sdm845GpuStartStatusName(Sdm845GpuStartSuccess), "success") == 0);
    return 0;
}

static int case_perf_index(void)
{
    Sdm845GpuStartPlan p = plan();
    Sdm845GpuStartResult result;
    p.perf_index = 2u;
    memset(&g_order, 0, sizeof g_order);
    g_order_count = 0;
    CHECK(Sdm845GpuStart(&p, &g_stub_ops, &result) == Sdm845GpuStartSuccess);
    CHECK_EQ(g_perf, 2u);
    p.perf_index = 8u;
    memset(&result, 0xaa, sizeof result);
    CHECK(Sdm845GpuStart(&p, &g_stub_ops, &result) == Sdm845GpuStartArgument);
    CHECK_EQ(result.status, Sdm845GpuStartArgument);
    CHECK_EQ(result.probe.status, 0u);
    p.perf_index = 0xffffffffu;
    CHECK(Sdm845GpuStart(&p, &g_stub_ops, &result) == Sdm845GpuStartArgument);
    return 0;
}

static int case_boot_refusal(void)
{
    Sdm845GpuStartPlan p = plan();
    Sdm845GpuStartResult result;
    Sdm845GpuStartOps ops = {stub_boot, stub_power_gx, stub_set_freq};
    memset(&g_order, 0, sizeof g_order);
    g_order_count = 0;
    ops.boot = NULL;
    /* A partial table is refused before anything runs. */
    memset(&result, 0xaa, sizeof result);
    CHECK(Sdm845GpuStart(&p, &ops, &result) == Sdm845GpuStartArgument);
    CHECK_EQ(g_order_count, 0u);
    CHECK_EQ(result.status, Sdm845GpuStartArgument);

    /* The real Sdm845GpuBoot with an empty plan refuses before a register is touched: the default
     * ops really are the package functions, and no rail is reached. */
    memset(&result, 0xaa, sizeof result);
    CHECK(Sdm845GpuStart(&p, NULL, &result) == Sdm845GpuStartBoot);
    CHECK_EQ(result.status, Sdm845GpuStartBoot);
    CHECK_EQ(result.probe.status, Sdm845GpuProbeArgument);
    CHECK(strcmp(Sdm845GpuStartStatusName(Sdm845GpuStartBoot), "boot") == 0);
    return 0;
}

static int case_power_refusals(void)
{
    Sdm845GpuStartPlan p = plan();
    Sdm845GpuStartResult result;
    Sdm845GpuStartOps ops = g_stub_ops;
    memset(&g_order, 0, sizeof g_order);
    g_order_count = 0;
    ops.power_gx = fail_power;
    CHECK(Sdm845GpuStart(&p, &ops, &result) == Sdm845GpuStartPower);
    CHECK(strcmp(g_order, "BP") == 0);
    CHECK_EQ(result.status, Sdm845GpuStartPower);

    memset(&g_order, 0, sizeof g_order);
    g_order_count = 0;
    ops.power_gx = collapsed_power;
    CHECK(Sdm845GpuStart(&p, &ops, &result) == Sdm845GpuStartPower);
    CHECK(strcmp(g_order, "BP") == 0);
    CHECK_EQ(result.power.gx_on, 0u);

    memset(&g_order, 0, sizeof g_order);
    g_order_count = 0;
    ops.power_gx = stub_power_gx;
    ops.set_freq = fail_freq;
    CHECK(Sdm845GpuStart(&p, &ops, &result) == Sdm845GpuStartFreq);
    CHECK(strcmp(g_order, "BPF") == 0);
    CHECK(strcmp(Sdm845GpuStartStatusName(Sdm845GpuStartFreq), "freq") == 0);
    return 0;
}

static int case_arguments(void)
{
    Sdm845GpuStartPlan p = plan();
    Sdm845GpuStartResult result;
    CHECK(Sdm845GpuStart(NULL, &g_stub_ops, &result) == Sdm845GpuStartArgument);
    CHECK(Sdm845GpuStart(&p, &g_stub_ops, NULL) == Sdm845GpuStartArgument);
    p.boot = NULL;
    CHECK(Sdm845GpuStart(&p, &g_stub_ops, &result) == Sdm845GpuStartArgument);
    CHECK(strcmp(Sdm845GpuStartStatusName(Sdm845GpuStartArgument), "argument") == 0);
    return 0;
}

int main(void)
{
    if (case_order() || case_perf_index() || case_boot_refusal() || case_power_refusals() || case_arguments()) {
        return 1;
    }
    printf("sdm845-gpu-start: cold start, then GX, then the 710 MHz vote, and every refusal that keeps the order intact passed\n");
    return 0;
}
