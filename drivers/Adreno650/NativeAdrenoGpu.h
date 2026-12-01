/* SPDX-License-Identifier: MIT */
#ifndef NATIVE_ADRENO_GPU_H
#define NATIVE_ADRENO_GPU_H
#include "NativeAdrenoCpInit.h"
#include "NativeAdrenoIrq.h"
#include "NativeAdrenoTimer.h"

/* One GPU lifecycle attempt: board power/GMU/SMMU actions are injected, while
 * ring programming, CP start and interrupt masking are the real components in
 * this repository. The board operations own every resource that must exist
 * before MMIO is touched; this object never powers, clocks or maps anything.
 * Order is fixed: reserve, boot GMU, program the GPU SMMU context, attach the
 * ring, start the CP and program the interrupt mask. A failure after a
 * successful reserve calls quiesce exactly once, never retries and never
 * reports readiness; components keep their own quarantine state. On success
 * the ring, timer and IRQ objects are attached and owned here and may be handed
 * to user clients. This is not a Metal device and does not prove hardware. */
struct NativeAdrenoGpuBoard {
    void *cookie;
    IOReturn (*reserve)(void *);       /* exclusive device, clocks, mappings */
    IOReturn (*bootGmu)(void *);       /* GMU firmware/HFI startup */
    IOReturn (*programSmmu)(void *);   /* streams + native4K context enabled */
    IOReturn (*quiesce)(void *);       /* stop/fault masters after a failure */
};
struct NativeAdrenoGpuConfig {
    NativeAdrenoRingIo mmio;           /* powered GPU register window */
    NativeAdrenoRingCache cache;       /* PoC publication for ring/fence */
    NativeAdrenoTimeIo time;           /* optional GPU counter window */
    /* Optional GMU handle for the counter's bracket. `time` reads the counter,
     * which lives in the GX domain; the request that wakes that domain is in the
     * GMU's own window, so it cannot be reached through `time` -- see
     * NativeAdrenoTimeGmuIo. Left zero, the timestamp is read unbracketed, which is
     * what a GMU that has never been started can still answer. */
    NativeAdrenoTimeGmuIo gmu;
    NativeAdrenoRingClock clock;       /* required: bounds the CP start wait */
    uint32_t start_timeout_us;         /* required: CP start fence timeout. Linux budgets ADRENO_IDLE_TIMEOUT, one
                                        * second (adreno_gpu.h:188), which NativeAdrenoCpStartTimeoutUs carries; a
                                        * budget short enough to lose a cold start's first packet reports a working
                                        * CP as a hang. */
    void *ring;
    size_t ring_bytes;
    uint64_t ring_iova;
    void *fence;
    size_t fence_bytes;
    uint64_t fence_iova;
    uint64_t sqe_iova;                 /* verified SQE microcode IOVA */
    uint64_t pwrup_reglist_iova;
    /* The GPU's chip id (major in bits 31:24, minor in 23:16), or 0 for "the a7xx
     * sequence this driver was written for". It reaches both the ring's prologue
     * (NativeAdrenoRing::setGeneration) and the CP_ME_INIT packet, because the two
     * must agree: an a6xx ring that emitted the a7xx prologue would program thread
     * control on a core that has one thread. ShengGmuGeneration.h answers it. */
    uint32_t chip_id;
};
enum { NativeAdrenoGpuSteps = 6 };
class NativeAdrenoGpu final {
    NativeAdrenoGpuBoard board_{};
    NativeAdrenoRing ring_;
    NativeAdrenoCpInit cp_;
    NativeAdrenoIrq irq_;
    NativeAdrenoTimer timer_;
    uint32_t steps_=0,fence_=0;
    bool reserved_=false,ready_=false,failed_=false,quiesced_=false,started_=false;
    IOReturn fail(IOReturn status);
public:
    NativeAdrenoGpu()=default;
    ~NativeAdrenoGpu()=default;
    NativeAdrenoGpu(const NativeAdrenoGpu &)=delete;
    NativeAdrenoGpu &operator=(const NativeAdrenoGpu &)=delete;
    /* One attempt. Returns the failing step's error; readiness is only true
     * when every step succeeded. Ring ownership transfers to this object. */
    IOReturn start(const NativeAdrenoGpuBoard *,const NativeAdrenoGpuConfig *);
    /* Only a ready GPU may be stopped; requires every submission observed. */
    IOReturn stop();
    bool ready() const {return ready_;}
    bool failed() const {return failed_;}
    bool quiesced() const {return quiesced_;}
    uint32_t stepsCompleted() const {return steps_;}
    uint32_t startFence() const {return fence_;}
    NativeAdrenoRing *ring() {return ready_?&ring_:nullptr;}
    NativeAdrenoTimer *timer() {return ready_&&timerTimeOk_?&timer_:nullptr;}
    NativeAdrenoIrq *interrupts() {return ready_?&irq_:nullptr;}
private:
    bool timerTimeOk_=false;
};
#endif
