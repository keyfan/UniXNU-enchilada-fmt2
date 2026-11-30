/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the SDM845 GMU window binder: three pinned windows become the
 * Sdm845GmuIo table the cold start takes. The fake here is plain memory, so
 * what is exercised is the binder's bounds, alignment and accounting rules -
 * the cold-start sequence itself is covered by test_sdm845gmu.c. */
#include <stdio.h>
#include <string.h>
#include "Sdm845GmuPlatform.h"

static int failures;

static void check(int condition, const char *what)
{
    if (!condition) {
        printf("fail: %s\n", what);
        ++failures;
    }
}

static _Alignas(4) unsigned char g_core[SDM845_GMU_CORE_BYTES];
static _Alignas(4) unsigned char g_rscc[SDM845_GMU_RSCC_BYTES];
static _Alignas(4) unsigned char g_pdc[SDM845_GMU_PDC_BYTES];
static _Alignas(4) unsigned char g_pdcseq[SDM845_GMU_PDC_SEQ_BYTES];
static _Alignas(4) unsigned char g_short[SDM845_GMU_PDC_BYTES - 4];

static int g_now_calls, g_wait_calls;

static int fake_now(void *cookie, uint64_t *value)
{
    (void)cookie;
    ++g_now_calls;
    *value = 1000u + (uint64_t)g_now_calls;
    return 0;
}

static int fake_wait(void *cookie, unsigned us)
{
    (void)cookie;
    g_wait_calls += (int)us;
    return 0;
}

static void fixture(Sdm845GmuPlatform *platform)
{
    memset(platform, 0, sizeof(*platform));
    memset(g_core, 0, sizeof(g_core));
    memset(g_rscc, 0, sizeof(g_rscc));
    memset(g_pdc, 0, sizeof(g_pdc));
    platform->windows[Sdm845GmuCore] = (Sdm845GmuWindow){g_core, sizeof(g_core)};
    platform->windows[Sdm845GmuRscc] = (Sdm845GmuWindow){g_rscc, sizeof(g_rscc)};
    platform->windows[Sdm845GmuPdc] = (Sdm845GmuWindow){g_pdc, sizeof(g_pdc)};
    platform->windows[Sdm845GmuPdcSeq] = (Sdm845GmuWindow){g_pdcseq, sizeof(g_pdcseq)};
}

static void expect_bind(void)
{
    Sdm845GmuPlatform platform;
    Sdm845GmuIo io;
    fixture(&platform);
    check(Sdm845GmuPlatformBind(&platform, &io) == Sdm845GmuPlatformSuccess, "bind accepts the four windows");
    check(io.cookie == &platform, "cookie is the platform");
    check(io.read32 && io.write32 && io.barrier, "callbacks are set");
    check(io.bytes[Sdm845GmuCore] == SDM845_GMU_CORE_BYTES, "core bytes");
    check(io.bytes[Sdm845GmuRscc] == SDM845_GMU_RSCC_BYTES, "rscc bytes");
    check(io.bytes[Sdm845GmuPdc] == SDM845_GMU_PDC_BYTES, "pdc bytes");
    check(io.bytes[Sdm845GmuPdcSeq] == SDM845_GMU_PDC_SEQ_BYTES, "pdcseq bytes");

    check(io.write32(io.cookie, Sdm845GmuCore, 0x2fffc, 0xdeadbeef) == 0, "write core last word");
    uint32_t value = 0;
    check(io.read32(io.cookie, Sdm845GmuCore, 0x2fffc, &value) == 0, "read core last word");
    check(value == 0xdeadbeef, "readback");
    check(io.write32(io.cookie, Sdm845GmuRscc, 0, 0x11) == 0, "write rscc");
    check(io.write32(io.cookie, Sdm845GmuPdc, 4, 0x22) == 0, "write pdc");
    check(io.barrier(io.cookie) == 0, "barrier");
    check(platform.reads == 1 && platform.writes == 3 && platform.barriers == 1, "counters");
}

static void expect_access_refusals(void)
{
    Sdm845GmuPlatform platform;
    Sdm845GmuIo io;
    uint32_t value;
    fixture(&platform);
    check(Sdm845GmuPlatformBind(&platform, &io) == Sdm845GmuPlatformSuccess, "bind for refusals");
    value = 0x5555;
    check(io.read32(io.cookie, Sdm845GmuWindows, 0, &value) == 1, "window past the table");
    check(io.read32(io.cookie, Sdm845GmuCore, 0x30000, &value) == 1, "offset at end");
    check(io.read32(io.cookie, Sdm845GmuCore, 0x2fffd, &value) == 1, "unaligned offset");
    check(io.read32(io.cookie, Sdm845GmuCore, 0, NULL) == 1, "null value");
    check(io.write32(io.cookie, Sdm845GmuRscc, SDM845_GMU_RSCC_BYTES - 2, 0) == 1, "straddling write");
    check(io.write32(io.cookie, Sdm845GmuPdc, 1, 0) == 1, "unaligned write");
    check(io.read32(NULL, Sdm845GmuCore, 0, &value) == 1, "null cookie");
    check(value == 0x5555, "refused read leaves the value alone");
    check(platform.reads == 0 && platform.writes == 0, "refusals do not count");
}

static void expect_bind_refusals(void)
{
    Sdm845GmuPlatform platform;
    Sdm845GmuIo io;
    fixture(&platform);
    check(Sdm845GmuPlatformBind(NULL, &io) == Sdm845GmuPlatformArgument, "null platform");
    check(Sdm845GmuPlatformBind(&platform, NULL) == Sdm845GmuPlatformArgument, "null out");
    platform.windows[Sdm845GmuCore].base = NULL;
    check(Sdm845GmuPlatformBind(&platform, &io) == Sdm845GmuPlatformArgument, "null core base");
    fixture(&platform);
    platform.windows[Sdm845GmuRscc].bytes = SDM845_GMU_RSCC_BYTES - 4;
    check(Sdm845GmuPlatformBind(&platform, &io) == Sdm845GmuPlatformArgument, "short rscc");
    fixture(&platform);
    platform.windows[Sdm845GmuPdc] = (Sdm845GmuWindow){g_short, sizeof(g_short)};
    check(Sdm845GmuPlatformBind(&platform, &io) == Sdm845GmuPlatformArgument, "pdc under its pinned size");
    fixture(&platform);
    platform.windows[Sdm845GmuCore].base = g_core + 1;
    check(Sdm845GmuPlatformBind(&platform, &io) == Sdm845GmuPlatformArgument, "misaligned core base");
    fixture(&platform);
    platform.windows[Sdm845GmuRscc].bytes = SDM845_GMU_RSCC_BYTES + 2;
    check(Sdm845GmuPlatformBind(&platform, &io) == Sdm845GmuPlatformArgument, "rscc bytes not a multiple of four");
    fixture(&platform);
    platform.windows[Sdm845GmuPdc].bytes = 0;
    check(Sdm845GmuPlatformBind(&platform, &io) == Sdm845GmuPlatformArgument, "zero pdc size");
}

static void expect_services(void)
{
    Sdm845GmuPlatform platform;
    Sdm845GmuServices services;
    fixture(&platform);
    check(Sdm845GmuPlatformServices(&platform, &platform, fake_now, fake_wait, &services) == Sdm845GmuPlatformSuccess,
        "services accept two real clocks");
    check(services.cookie == &platform && services.now_us && services.wait_us, "services fields");
    uint64_t now = 0;
    check(services.now_us(services.cookie, &now) == 0 && now == 1001u, "now callback");
    check(services.wait_us(services.cookie, 100) == 0 && g_wait_calls == 100, "wait callback");
    check(Sdm845GmuPlatformServices(NULL, &platform, fake_now, fake_wait, &services) == Sdm845GmuPlatformArgument,
        "null platform");
    check(Sdm845GmuPlatformServices(&platform, &platform, NULL, fake_wait, &services) == Sdm845GmuPlatformArgument,
        "null now");
    check(Sdm845GmuPlatformServices(&platform, &platform, fake_now, NULL, &services) == Sdm845GmuPlatformArgument,
        "null wait");
    check(Sdm845GmuPlatformServices(&platform, &platform, fake_now, fake_wait, NULL) == Sdm845GmuPlatformArgument,
        "null out");
}

int main(void)
{
    expect_bind();
    expect_access_refusals();
    expect_bind_refusals();
    expect_services();
    if (failures) {
        printf("sdm845-gmu-platform: %d check(s) failed\n", failures);
        return 1;
    }
    puts("sdm845-gmu-platform: bind, window bounds, alignment and the clock wrapper passed");
    return 0;
}