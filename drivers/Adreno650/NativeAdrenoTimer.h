/* SPDX-License-Identifier: MIT */
#ifndef NATIVE_ADRENO_TIMER_H
#define NATIVE_ADRENO_TIMER_H
#include <IOKit/IOTypes.h>
#include <stdint.h>

/* GPU always-on counter reader for the user-visible timestamp. Two sources are
 * distinguished because their address spaces differ:
 *  - GMU window: byte offsets inside the already bound GMU window. The A740
 *    offset is derived from the pinned a6xx_gmu.xml dword offset 0x1f888 and
 *    the SM8550 DT layout: (0x1f888 << 2) - (gmu 0x03d6a000 - gpu 0x03d00000)
 *    = 0x14220 for the low word and 0x14224 for the high word.
 *  - CP window: dword register indices in the GPU register window, from
 *    a6xx.xml CP_ALWAYS_ON_COUNTER at 0x0980 for A6XX..A7XX.
 * The caller binds exactly one already powered window; this object performs no
 * power, reset or window discovery. Reads retry while the high word changes,
 * so a counter rollover cannot return a torn value; exceeding the retry bound
 * is an error. A failed read reports an I/O error and never fabricates ticks. */
enum NativeAdrenoTimeSource { NativeAdrenoTimeGmu = 0, NativeAdrenoTimeCp = 1 };
struct NativeAdrenoTimeIo {
    void *cookie;
    int (*read32)(void *,uint32_t address,uint32_t *value);
};
/* The bracket around the counter, for the GMU source only.
 *
 * a6xx_gmu_get_timestamp() (a6xx_gpu.c:2042-2059) is not just a read: it runs
 * a6xx_gmu_set_oob(GMU_OOB_PERFCOUNTER_SET), reads the counter, then clears the
 * request, under the comment "Force the GPU power on so we can read this register".
 * The counter lives in the GX domain, so a read taken while that domain is collapsed
 * returns whatever the register last held rather than a number the GPU produced.
 *
 * The request register is GMU_HOST2GMU_INTR_SET and the answer arrives in
 * GMU_GMU2HOST_INTR_INFO, both in the GMU core window -- a different window from the
 * counter itself, which is why this is a second handle rather than a field of the
 * first. a6xx_gmu_oob_bits (a6xx_gmu.c:270) gives the pair per family; this driver
 * only ever runs on an a630, so the legacy 17/25/25 is the one it sends, and the
 * newer 28/30/29 is here so the same code is correct on a chip that answers 28.
 *
 * wait_us may be null, in which case the request is sent and the answer is not
 * awaited: the counter read then happens anyway, which is what the driver does when
 * the firmware is slow -- but it is never the default, because an unawaited request
 * is indistinguishable from a request the GMU ignored. */
struct NativeAdrenoTimeGmuIo {
    void *cookie;
    int (*read32)(void *,uint32_t address,uint32_t *value);
    int (*write32)(void *,uint32_t address,uint32_t value);
    void (*wait_us)(void *,uint32_t microseconds);
    uint32_t legacy;
};
class NativeAdrenoTimer final {
    NativeAdrenoTimeIo io_{};
    NativeAdrenoTimeGmuIo gmu_{};
    uint32_t source_=NativeAdrenoTimeGmu;
    bool attached_=false;
public:
    NativeAdrenoTimer()=default;
    ~NativeAdrenoTimer()=default;
    NativeAdrenoTimer(const NativeAdrenoTimer &)=delete;
    NativeAdrenoTimer &operator=(const NativeAdrenoTimer &)=delete;
    /* Source is a numeric ABI boundary value and is range-checked. */
    IOReturn attach(const NativeAdrenoTimeIo *,uint32_t source);
    /* The GMU bracket. Optional, and only meaningful for the GMU source; the CP source
     * needs no request because CP_ALWAYS_ON_COUNTER is not in a switchable domain. */
    IOReturn attachGmu(const NativeAdrenoTimeGmuIo *gmu);
    IOReturn detach();
    IOReturn read(uint64_t *ticks) const;
    static uint32_t gmuLowOffset();
    static uint32_t gmuHighOffset();
    static uint32_t cpLowRegister();
    static uint32_t cpHighRegister();
    static uint32_t perfcounterRequest(uint32_t legacy);
    static uint32_t perfcounterAck(uint32_t legacy);
    static uint32_t perfcounterClear(uint32_t legacy);
};
#endif
