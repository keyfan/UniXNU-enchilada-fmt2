/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the GPU window binder. */
#include "Sdm845GpuWindows.h"
#include "Sdm845GmuPlatform.h"
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { printf("fail at line %d: %s\n", __LINE__, #expr); return 1; } } while (0)

_Alignas(4096) static unsigned char g_gcc[0x71020];
_Alignas(4096) static unsigned char g_gpucc[0x1548];
_Alignas(4096) static unsigned char g_smmu[0x2000];
_Alignas(4096) static unsigned char g_core[0x30000];
_Alignas(4096) static unsigned char g_rscc[0x10000];
_Alignas(4096) static unsigned char g_pdc[0x10000];
_Alignas(4096) static unsigned char g_pdcseq[0x10000];

static uint64_t g_now;
static unsigned g_wait_calls;
static uint64_t g_clock_cookie = 0x1234;
static void *g_seen_clock_cookie;

static int fake_now(void *cookie, uint64_t *us)
{
    g_seen_clock_cookie = cookie;
    *us = g_now;
    return 0;
}

static int fake_wait(void *cookie, unsigned us)
{
    g_seen_clock_cookie = cookie;
    g_now += us;
    g_wait_calls++;
    return 0;
}

static void fixture(Sdm845GpuAddrWindow windows[Sdm845GpuWindowCount])
{
    memset(g_gcc, 0, sizeof(g_gcc));
    memset(g_gpucc, 0, sizeof(g_gpucc));
    memset(g_smmu, 0, sizeof(g_smmu));
    memset(g_core, 0, sizeof(g_core));
    memset(g_rscc, 0, sizeof(g_rscc));
    memset(g_pdc, 0, sizeof(g_pdc));
    memset(g_pdcseq, 0, sizeof(g_pdcseq));
    g_now = 1000;
    g_wait_calls = 0;
    windows[0] = (Sdm845GpuAddrWindow){g_gcc, sizeof(g_gcc)};
    windows[1] = (Sdm845GpuAddrWindow){g_gpucc, sizeof(g_gpucc)};
    windows[2] = (Sdm845GpuAddrWindow){g_smmu, sizeof(g_smmu)};
    windows[3] = (Sdm845GpuAddrWindow){g_core, sizeof(g_core)};
    windows[4] = (Sdm845GpuAddrWindow){g_rscc, sizeof(g_rscc)};
    windows[5] = (Sdm845GpuAddrWindow){g_pdc, sizeof(g_pdc)};
    windows[6] = (Sdm845GpuAddrWindow){g_pdcseq, sizeof(g_pdcseq)};
}

static int expect_bind(void)
{
    Sdm845GpuAddrWindow windows[Sdm845GpuWindowCount];
    Sdm845GpuWindowSet set;
    uint32_t value = 0, gmu_value = 0;
    unsigned reads;

    fixture(windows);
    CHECK(Sdm845GpuWindowsBind(windows, &g_clock_cookie, fake_now, fake_wait, &set) ==
          Sdm845GpuWindowsSuccess);
    CHECK(set.window[Sdm845GpuWindowGcc].base == g_gcc);
    CHECK(set.window[Sdm845GpuWindowGmuPdc].bytes == sizeof(g_pdc));
    CHECK(set.gcc.read32 != 0 && set.gcc.write32 != 0 && set.gcc.barrier != 0 && set.gcc.wait_us != 0);
    CHECK(set.gpucc.read32 != 0 && set.smmu.read32 != 0);

    CHECK(set.gcc.write32(set.gcc.cookie, 0x71018, 0xdeadbeef) == 0);
    CHECK(set.gcc.read32(set.gcc.cookie, 0x71018, &value) == 0);
    CHECK(value == 0xdeadbeef);
    CHECK(set.writes[Sdm845GpuWindowGcc] == 1 && set.reads[Sdm845GpuWindowGcc] == 1);

    CHECK(set.gpucc.write32(set.gpucc.cookie, 0x1540, 0x60000001) == 0);
    CHECK(set.smmu.write32(set.smmu.cookie, 0x1000, 0x0001f300) == 0);
    CHECK(set.gpucc.write32(set.gpucc.cookie, sizeof(g_gpucc), 0) == 1);

    CHECK(set.gcc.barrier(set.gcc.cookie) == 0);
    CHECK(set.barriers == 1);
    CHECK(set.gcc.wait_us(set.gcc.cookie, 10) == 0);
    CHECK(set.waits == 1 && g_wait_calls == 1 && g_now == 1010);
    CHECK(g_seen_clock_cookie == &g_clock_cookie);
    {
        uint64_t now = 0;
        CHECK(set.services.now_us(set.services.cookie, &now) == 0);
        CHECK(now == g_now);
    }
    CHECK(set.services.wait_us(set.services.cookie, 5) == 0 && g_now == 1015);

    reads = set.gmu_platform.reads;
    CHECK(set.gmu.read32(set.gmu.cookie, Sdm845GmuCore, 0x100, &gmu_value) == 0);
    CHECK(set.gmu_platform.reads == reads + 1);
    CHECK(set.gmu.read32(set.gmu.cookie, Sdm845GmuCore, 0x30000, &gmu_value) == 1);
    CHECK(set.gmu.read32(set.gmu.cookie, Sdm845GmuWindows, 0, &gmu_value) == 1);
    CHECK(set.gmu.write32(set.gmu.cookie, Sdm845GmuPdc, 0xfffc, 1) == 0);
    CHECK(set.gmu.write32(set.gmu.cookie, Sdm845GmuPdc, 0x10000, 1) == 1);
    /* The sequencer is its own block, so a write past the PDC's end lands there and not in it. */
    CHECK(set.gmu.write32(set.gmu.cookie, Sdm845GmuPdcSeq, 0, 0x002081fc) == 0);
    CHECK(set.gmu.write32(set.gmu.cookie, Sdm845GmuPdcSeq, 0x10000, 1) == 1);
    return 0;
}

static int expect_refusals(void)
{
    Sdm845GpuAddrWindow windows[Sdm845GpuWindowCount];
    Sdm845GpuWindowSet set;
    Sdm845GpuAddrWindow good[Sdm845GpuWindowCount];
    Sdm845GpuWindowSet sentinel;

    fixture(windows);
    CHECK(Sdm845GpuWindowsBind(0, &g_clock_cookie, fake_now, fake_wait, &set) ==
          Sdm845GpuWindowsArgument);
    CHECK(Sdm845GpuWindowsBind(windows, &g_clock_cookie, fake_now, fake_wait, 0) ==
          Sdm845GpuWindowsArgument);
    CHECK(Sdm845GpuWindowsBind(windows, &g_clock_cookie, 0, fake_wait, &set) ==
          Sdm845GpuWindowsArgument);
    CHECK(Sdm845GpuWindowsBind(windows, &g_clock_cookie, fake_now, 0, &set) ==
          Sdm845GpuWindowsArgument);

    memset(&set, 0xa5, sizeof(set));
    memcpy(&sentinel, &set, sizeof(sentinel));
    fixture(good);
    good[Sdm845GpuWindowGcc].bytes = 0x7101e; /* not a multiple of four */
    CHECK(Sdm845GpuWindowsBind(good, &g_clock_cookie, fake_now, fake_wait, &set) ==
          Sdm845GpuWindowsArgument);
    good[Sdm845GpuWindowGcc].bytes = 0x7101c; /* exactly the minimum is accepted below */
    good[Sdm845GpuWindowGcc].base = g_gcc + 2; /* misaligned */
    CHECK(Sdm845GpuWindowsBind(good, &g_clock_cookie, fake_now, fake_wait, &set) ==
          Sdm845GpuWindowsArgument);
    good[Sdm845GpuWindowGcc].base = 0;
    CHECK(Sdm845GpuWindowsBind(good, &g_clock_cookie, fake_now, fake_wait, &set) ==
          Sdm845GpuWindowsArgument);
    CHECK(memcmp(&set, &sentinel, sizeof(set)) == 0); /* untouched after a refusal */

    fixture(good);
    good[Sdm845GpuWindowGpucc].bytes = SDM845_GPU_GPUCC_MIN_BYTES - 4;
    CHECK(Sdm845GpuWindowsBind(good, &g_clock_cookie, fake_now, fake_wait, &set) ==
          Sdm845GpuWindowsArgument);
    good[Sdm845GpuWindowGpucc].bytes = SDM845_GPU_GPUCC_MIN_BYTES;
    good[Sdm845GpuWindowAdrenoSmmu].bytes = SDM845_GPU_SMMU_MIN_BYTES - 4;
    CHECK(Sdm845GpuWindowsBind(good, &g_clock_cookie, fake_now, fake_wait, &set) ==
          Sdm845GpuWindowsArgument);

    fixture(good); /* the minimum sizes exactly are accepted */
    good[Sdm845GpuWindowGcc].bytes = SDM845_GPU_GCC_MIN_BYTES;
    good[Sdm845GpuWindowGpucc].bytes = SDM845_GPU_GPUCC_MIN_BYTES;
    good[Sdm845GpuWindowAdrenoSmmu].bytes = SDM845_GPU_SMMU_MIN_BYTES;
    CHECK(Sdm845GpuWindowsBind(good, &g_clock_cookie, fake_now, fake_wait, &set) ==
          Sdm845GpuWindowsSuccess);

    fixture(good); /* the GMU windows are pinned by the platform binder */
    good[Sdm845GpuWindowGmuRscc].bytes = SDM845_GMU_RSCC_BYTES - 4;
    CHECK(Sdm845GpuWindowsBind(good, &g_clock_cookie, fake_now, fake_wait, &set) ==
          Sdm845GpuWindowsGmu);
    fixture(good);
    good[Sdm845GpuWindowGmuCore].base = g_core + 2;
    CHECK(Sdm845GpuWindowsBind(good, &g_clock_cookie, fake_now, fake_wait, &set) ==
          Sdm845GpuWindowsGmu);
    return 0;
}

static int expect_bounds(void)
{
    Sdm845GpuAddrWindow windows[Sdm845GpuWindowCount];
    Sdm845GpuWindowSet set;
    uint32_t value = 0;
    unsigned reads;

    fixture(windows);
    CHECK(Sdm845GpuWindowsBind(windows, &g_clock_cookie, fake_now, fake_wait, &set) ==
          Sdm845GpuWindowsSuccess);
    reads = set.reads[Sdm845GpuWindowGcc];
    CHECK(set.gcc.read32(set.gcc.cookie, sizeof(g_gcc) - 4, &value) == 0);
    CHECK(set.reads[Sdm845GpuWindowGcc] == reads + 1);
    CHECK(set.gcc.read32(set.gcc.cookie, sizeof(g_gcc) - 2, &value) == 1);
    CHECK(set.gcc.read32(set.gcc.cookie, sizeof(g_gcc) + 4, &value) == 1);
    CHECK(set.reads[Sdm845GpuWindowGcc] == reads + 1);
    CHECK(set.gcc.read32(set.gcc.cookie, 1, &value) == 1);
    CHECK(set.gcc.read32(set.gcc.cookie, 0, 0) == 1);
    CHECK(set.gcc.write32(0, 0, 1) == 1);
    CHECK(set.gcc.barrier(0) == 1);
    CHECK(set.gcc.wait_us(0, 1) == 1);
    CHECK(set.smmu.read32(set.smmu.cookie, sizeof(g_smmu) - 4, &value) == 0);
    CHECK(set.gpucc.read32(set.gpucc.cookie, sizeof(g_gpucc) - 4, &value) == 0);
    return 0;
}

static int expect_services_refusal(void)
{
    Sdm845GpuAddrWindow windows[Sdm845GpuWindowCount];
    Sdm845GpuWindowSet set;

    fixture(windows);
    CHECK(Sdm845GpuWindowsBind(windows, 0, fake_now, fake_wait, &set) == Sdm845GpuWindowsArgument);
    CHECK(Sdm845GpuWindowsBind(windows, &g_clock_cookie, 0, fake_wait, &set) ==
          Sdm845GpuWindowsArgument);
    CHECK(Sdm845GpuWindowsBind(windows, &g_clock_cookie, fake_now, 0, &set) ==
          Sdm845GpuWindowsArgument);
    return 0;
}

int main(void)
{
    if (expect_bind() || expect_refusals() || expect_bounds() || expect_services_refusal())
        return 1;
    puts("sdm845-gpu-windows: six windows, three adapters, bounds, refusals and the clock wrapper passed");
    return 0;
}