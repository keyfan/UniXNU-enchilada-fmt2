/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Sdm845GpuAttach.c -- the adapter join between a driver's mapped windows and the board's four-stage bring-up.
 * See Sdm845GpuAttach.h for the window table and for what this module deliberately does not do. */
#include "Sdm845GpuAttach.h"

#include <string.h>

#include "Sdm845Gcc.h"
#include "Sdm845GmuFirmware.h"
#include "Sdm845Gpucc.h"

static const char *const kStatusNames[] = {
    "success", "argument", "window", "services", "startup", "probe",
};

/* The caller's clock, shared by the four register adapters and by the GMU's services: a stage that waits is
 * waiting on this board's time, so one place converts microseconds into the caller's wait_us. Both callbacks are
 * required, because the cold start's timeouts are meaningless without them. */
struct ClockCookie {
    void *cookie;
    int (*now_us)(void *cookie, uint64_t *microseconds);
    int (*wait_us)(void *cookie, unsigned microseconds);
    Sdm845GpuAttachIo *io;
};

static int clock_wait_us(const struct ClockCookie *clock, unsigned microseconds)
{
    if (!clock || !clock->wait_us) {
        return -1;
    }
    if (clock->io) {
        clock->io->waits++;
    }
    return clock->wait_us(clock->cookie, microseconds);
}

/* One cookie per adapter. The GMU adapter has four windows (core, the derived RSCC slice, PDC and the
 * PDC sequencer) in one cookie because its read32/write32 take the window index; the other three carry
 * the single window in span[0]. */
typedef struct {
    Sdm845GpuAttachSpan span[Sdm845GmuWindows];
    unsigned count;
    Sdm845GpuAttachIo *io;
    const struct ClockCookie *clock;
} SpanCookie;

/* Offsets are checked before they are used, so a stage that reads past its window reports IoError instead of
 * touching the next one. A misaligned offset is refused for the same reason: a volatile uint32_t access has to be
 * word aligned. */
static int span_in_bounds(const Sdm845GpuAttachSpan *span, size_t byte_offset, size_t bytes)
{
    if (!span->base || !span->bytes || (byte_offset & 3u)) {
        return 0;
    }
    if (byte_offset > span->bytes) {
        return 0;
    }
    return span->bytes - byte_offset >= bytes;
}

static int span_read32(void *cookie, size_t byte_offset, uint32_t *value)
{
    SpanCookie *ref = (SpanCookie *)cookie;
    if (!ref || !value || ref->count < 1 || !span_in_bounds(&ref->span[0], byte_offset, 4)) {
        return -1;
    }
    *value = *(volatile uint32_t *)((volatile uint8_t *)ref->span[0].base + byte_offset);
    if (ref->io) {
        ref->io->reads++;
    }
    return 0;
}

static int span_write32(void *cookie, size_t byte_offset, uint32_t value)
{
    SpanCookie *ref = (SpanCookie *)cookie;
    if (!ref || ref->count < 1 || !span_in_bounds(&ref->span[0], byte_offset, 4)) {
        return -1;
    }
    *(volatile uint32_t *)((volatile uint8_t *)ref->span[0].base + byte_offset) = value;
    if (ref->io) {
        ref->io->writes++;
    }
    return 0;
}

static int gmu_read32(void *cookie, unsigned window, size_t byte_offset, uint32_t *value)
{
    SpanCookie *ref = (SpanCookie *)cookie;
    if (!ref || !value || window >= ref->count || !span_in_bounds(&ref->span[window], byte_offset, 4)) {
        return -1;
    }
    *value = *(volatile uint32_t *)((volatile uint8_t *)ref->span[window].base + byte_offset);
    if (ref->io) {
        ref->io->reads++;
    }
    return 0;
}

static int gmu_write32(void *cookie, unsigned window, size_t byte_offset, uint32_t value)
{
    SpanCookie *ref = (SpanCookie *)cookie;
    if (!ref || window >= ref->count || !span_in_bounds(&ref->span[window], byte_offset, 4)) {
        return -1;
    }
    *(volatile uint32_t *)((volatile uint8_t *)ref->span[window].base + byte_offset) = value;
    if (ref->io) {
        ref->io->writes++;
    }
    return 0;
}

/* The modules' barriers order register writes; a driver-side payload has nothing stronger to offer than a
 * compiler barrier, and the writes themselves are volatile device accesses. */
static int span_barrier(void *cookie)
{
    SpanCookie *ref = (SpanCookie *)cookie;
    __asm__ __volatile__("" ::: "memory");
    if (ref && ref->io) {
        ref->io->barriers++;
    }
    return 0;
}

static int span_wait_us(void *cookie, unsigned microseconds)
{
    SpanCookie *ref = (SpanCookie *)cookie;
    return clock_wait_us(ref ? ref->clock : 0, microseconds);
}

static int service_now(void *cookie, uint64_t *microseconds)
{
    struct ClockCookie *clock = (struct ClockCookie *)cookie;
    if (!clock || !clock->now_us) {
        return -1;
    }
    return clock->now_us(clock->cookie, microseconds);
}

static int service_wait(void *cookie, unsigned microseconds)
{
    return clock_wait_us((const struct ClockCookie *)cookie, microseconds);
}

static Sdm845GpuAttachStatus finish(Sdm845GpuAttachResult *result, Sdm845GpuAttachStatus status)
{
    result->status = status;
    return status;
}

Sdm845GpuAttachStatus Sdm845GpuAttach(const Sdm845GpuAttachRequest *request, Sdm845GpuAttachResult *result)
{
    static const size_t kMinima[Sdm845GpuAttachWindowCount] = {
        SDM845_GPU_ATTACH_MIN_CORE, SDM845_GPU_ATTACH_MIN_PDC, SDM845_GPU_ATTACH_MIN_PDC_SEQ,
        SDM845_GPU_ATTACH_MIN_GPU, SDM845_GPU_ATTACH_MIN_GCC, SDM845_GPU_ATTACH_MIN_GPUCC,
        SDM845_GPU_ATTACH_MIN_SMMU,
    };
    SpanCookie gcc_cookie, gpucc_cookie, smmu_cookie, gmu_cookie;
    struct ClockCookie clock_cookie;
    Sdm845GccIo gcc_io;
    Sdm845GpuccIo gpucc_io;
    Sdm845GmuSmmuIo smmu_io;
    Sdm845GmuIo gmu_io;
    Sdm845GmuServices services;
    /* The probe has two ways in: the four adapters this function builds, or the three flat windows
     * over the same ranges. Both describe one set of registers, so only one of them may be named. */
    const Sdm845GccIo *gcc_in;
    const Sdm845GpuccIo *gpucc_in;
    const Sdm845GmuSmmuIo *smmu_in;
    Sdm845GpuProbeWindows windows;
    Sdm845GpuProbePlan plan;
    Sdm845GpuAttachSpan rscc;
    Sdm845GpuProbeStatus probe_status;
    AdrenoHfiStartupStatus startup_status;
    AdrenoHfiStartupConfig startup;
    const void *firmware;
    uint32_t firmware_bytes;
    uint32_t sid;
    unsigned cbndx;
    unsigned i;

    if (!result) {
        return Sdm845GpuAttachArgument;
    }
    memset(result, 0, sizeof(*result));
    if (!request) {
        return finish(result, Sdm845GpuAttachArgument);
    }

    for (i = 0; i < Sdm845GpuAttachWindowCount; ++i) {
        result->io.span[i] = request->windows[i];
        if (!request->windows[i].base) {
            result->io.missing |= 1u << i;
        }
    }
    if (result->io.missing) {
        return finish(result, Sdm845GpuAttachWindow);
    }
    for (i = 0; i < Sdm845GpuAttachWindowCount; ++i) {
        if (request->windows[i].bytes < kMinima[i] || ((uintptr_t)request->windows[i].base & 3u)) {
            return finish(result, Sdm845GpuAttachWindow);
        }
    }
    rscc.base = (volatile uint8_t *)request->windows[Sdm845GpuAttachGmuCore].base +
                SDM845_GPU_ATTACH_RSCC_OFFSET;
    rscc.bytes = request->windows[Sdm845GpuAttachGmuCore].bytes - SDM845_GPU_ATTACH_RSCC_OFFSET;
    result->io.span[Sdm845GpuAttachWindowCount] = rscc;
    if (rscc.bytes < SDM845_GPU_ATTACH_RSCC_BYTES) {
        return finish(result, Sdm845GpuAttachWindow);
    }

    if (!request->now_us || !request->wait_us) {
        return finish(result, Sdm845GpuAttachServices);
    }
    /* The root table has no sensible default: it is the address of a table the driver mapped, and a zero
     * here would make every later stage translate through nothing. Refused where the SID and CbNDX are
     * defaulted, because those have measured values and this one does not. */
    if (!request->ttbr0 && !request->smmu_pool) {
        return finish(result, Sdm845GpuAttachArgument);
    }
    if (!request->tables) {
        return finish(result, Sdm845GpuAttachArgument);
    }
    if (!request->firmware && !request->firmware_bytes) {
        firmware = Sdm845GmuFirmwareImage;
        firmware_bytes = Sdm845GmuFirmwareImageSize;
    } else if (request->firmware && request->firmware_bytes) {
        firmware = request->firmware;
        firmware_bytes = request->firmware_bytes;
    } else {
        return finish(result, Sdm845GpuAttachArgument);
    }
    result->io.firmware_bytes = firmware_bytes;

    memset(&startup, 0, sizeof(startup));
    startup_status = Sdm845GmuBuildStartup(request->tables->gfx, request->tables->gfx_bytes,
        request->tables->mx, request->tables->mx_bytes, request->tables->cx, request->tables->cx_bytes, &startup);
    result->startup_status = startup_status;
    if (startup_status != AdrenoHfiStartupSuccess) {
        return finish(result, Sdm845GpuAttachStartup);
    }
    if (request->limits) {
        result->limits = *request->limits;
    } else {
        result->limits.polls_per_command = SDM845_GPU_ATTACH_POLLS_PER_COMMAND;
        result->limits.wait_interval_us = SDM845_GPU_ATTACH_WAIT_INTERVAL_US;
        result->limits.command_timeout_us = SDM845_GPU_ATTACH_COMMAND_TIMEOUT_US;
        result->limits.total_timeout_us = SDM845_GPU_ATTACH_TOTAL_TIMEOUT_US;
    }
    result->io.poll_budget = request->poll_budget ? request->poll_budget : SDM845_GPU_ATTACH_POLL_BUDGET;

    memset(&gcc_cookie, 0, sizeof(gcc_cookie));
    memset(&gpucc_cookie, 0, sizeof(gpucc_cookie));
    memset(&smmu_cookie, 0, sizeof(smmu_cookie));
    memset(&gmu_cookie, 0, sizeof(gmu_cookie));
    memset(&clock_cookie, 0, sizeof(clock_cookie));
    clock_cookie.cookie = request->cookie;
    clock_cookie.now_us = request->now_us;
    clock_cookie.wait_us = request->wait_us;
    clock_cookie.io = &result->io;
    gcc_cookie.span[0] = request->windows[Sdm845GpuAttachGcc];
    gcc_cookie.count = 1;
    gcc_cookie.io = &result->io;
    gcc_cookie.clock = &clock_cookie;
    gpucc_cookie.span[0] = request->windows[Sdm845GpuAttachGpucc];
    gpucc_cookie.count = 1;
    gpucc_cookie.io = &result->io;
    gpucc_cookie.clock = &clock_cookie;
    smmu_cookie.span[0] = request->windows[Sdm845GpuAttachSmmu];
    smmu_cookie.count = 1;
    smmu_cookie.io = &result->io;
    smmu_cookie.clock = &clock_cookie;
    gmu_cookie.span[Sdm845GmuCore] = request->windows[Sdm845GpuAttachGmuCore];
    gmu_cookie.span[Sdm845GmuRscc] = rscc;
    gmu_cookie.span[Sdm845GmuPdc] = request->windows[Sdm845GpuAttachPdc];
    gmu_cookie.span[Sdm845GmuPdcSeq] = request->windows[Sdm845GpuAttachPdcSeq];
    gmu_cookie.count = Sdm845GmuWindows;
    gmu_cookie.io = &result->io;
    gmu_cookie.clock = &clock_cookie;

    gcc_io.cookie = &gcc_cookie;
    gcc_io.read32 = span_read32;
    gcc_io.write32 = span_write32;
    gcc_io.barrier = span_barrier;
    gcc_io.wait_us = span_wait_us;
    gpucc_io.cookie = &gpucc_cookie;
    gpucc_io.read32 = span_read32;
    gpucc_io.write32 = span_write32;
    gpucc_io.barrier = span_barrier;
    gpucc_io.wait_us = span_wait_us;
    smmu_io.cookie = &smmu_cookie;
    smmu_io.read32 = span_read32;
    smmu_io.write32 = span_write32;
    smmu_io.barrier = span_barrier;
    smmu_io.wait_us = span_wait_us;
    gmu_io.cookie = &gmu_cookie;
    gmu_io.bytes[Sdm845GmuCore] = request->windows[Sdm845GpuAttachGmuCore].bytes;
    gmu_io.bytes[Sdm845GmuRscc] = rscc.bytes;
    gmu_io.bytes[Sdm845GmuPdc] = request->windows[Sdm845GpuAttachPdc].bytes;
    gmu_io.bytes[Sdm845GmuPdcSeq] = request->windows[Sdm845GpuAttachPdcSeq].bytes;
    gmu_io.read32 = gmu_read32;
    gmu_io.write32 = gmu_write32;
    gmu_io.barrier = span_barrier;
    services.cookie = &clock_cookie;
    services.now_us = service_now;
    services.wait_us = service_wait;

    /* SID 5 is the stream the board device tree gives the GMU (dts/sdm845.dtsi,
     * iommus = <&adreno_smmu 5>, upstream's cell), and the default here is that number so the
     * code and the tree it ships with cannot disagree. Two other numbers exist and the caller may
     * override with either: the vendor's own GMU node (qcom,gpu-gmu, phandle 0x9d) declares
     * iommus = <&adreno_smmu 2>, <&adreno_smmu 1>, and SMR0 was read as 0x80000004 on this
     * machine (package/Sdm845GmuSmmu.h), i.e. the previous programmer left stream 4 in the first
     * stream-match register. Neither is what a Linux-faithful tree describes, so neither is the
     * default. */
    sid = request->smmu_sid ? request->smmu_sid : 5u;
    cbndx = request->smmu_cbndx ? request->smmu_cbndx : 0u;

    /* A request that names its three windows hands them to the probe as they are, which is the
     * board with no IOKit providers: it has mapped ranges, not adapters. A request that does not,
     * gets the adapters built over the spans above -- the driver's own mapping, a second volatile
     * view of the same registers for a caller that already had one. */
    if (request->flat_windows) {
        gcc_in = NULL;
        gpucc_in = NULL;
        smmu_in = NULL;
        memset(&windows, 0, sizeof(windows));
        windows.gcc = request->windows[Sdm845GpuAttachGcc].base;
        windows.gcc_bytes = request->windows[Sdm845GpuAttachGcc].bytes;
        windows.gpucc = request->windows[Sdm845GpuAttachGpucc].base;
        windows.gpucc_bytes = request->windows[Sdm845GpuAttachGpucc].bytes;
        windows.smmu = request->windows[Sdm845GpuAttachSmmu].base;
        windows.smmu_bytes = request->windows[Sdm845GpuAttachSmmu].bytes;
        windows.cookie = request->cookie;
        windows.now_us = request->now_us;
        windows.wait_us = request->wait_us;
    } else {
        gcc_in = &gcc_io;
        gpucc_in = &gpucc_io;
        smmu_in = &smmu_io;
    }

    memset(&plan, 0, sizeof(plan));
    plan.gcc = gcc_in;
    plan.gpucc = gpucc_in;
    plan.gmu_io = &gmu_io;
    plan.gmu_services = &services;
    plan.smmu_io = smmu_in;
    plan.windows = request->flat_windows ? &windows : NULL;
    plan.firmware = firmware;
    plan.firmware_bytes = firmware_bytes;
    plan.arena = request->arena;
    plan.arena_bytes = request->arena_bytes;
    plan.poll_budget = result->io.poll_budget;
    plan.smmu_sid = sid;
    plan.smmu_cbndx = cbndx;
    plan.ttbr0 = request->ttbr0;
    plan.smmu_pool = request->smmu_pool;
    plan.smmu_pool_bytes = request->smmu_pool_bytes;
    plan.smmu_pool_physical = request->smmu_pool_physical;
    plan.startup = &startup;
    plan.limits = &result->limits;

    probe_status = Sdm845GpuProbe(&plan, 0, &result->probe);
    if (probe_status != Sdm845GpuProbeSuccess) {
        return finish(result, Sdm845GpuAttachProbe);
    }
    return finish(result, Sdm845GpuAttachSuccess);
}

const char *Sdm845GpuAttachStatusName(Sdm845GpuAttachStatus status)
{
    if ((unsigned)status >= sizeof(kStatusNames) / sizeof(kStatusNames[0])) {
        return "unknown";
    }
    return kStatusNames[(unsigned)status];
}