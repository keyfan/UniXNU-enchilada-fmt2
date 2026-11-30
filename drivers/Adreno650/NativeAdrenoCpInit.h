/* SPDX-License-Identifier: MIT */
#ifndef NATIVE_ADRENO_CPINIT_H
#define NATIVE_ADRENO_CPINIT_H
#include "NativeAdrenoRing.h"
struct NativeAdrenoCpInitConfig {
    uint64_t sqe_iova;             /* CP_SQE_INSTR_BASE, 4 KiB aligned, nonzero */
    uint64_t pwrup_reglist_iova;   /* Power-up register list, 4-byte aligned; 0 on an A6xx core, whose a6xx_cp_init reads none */
    /* Nonzero when the caller already wrote CP_SQE_INSTR_BASE before CP_SQE_CNTL, as a6xx hw_init does: the base is
     * then read back and compared instead of rewritten after the SQE started. */
    uint32_t sqe_base_programmed;
    /* 0 or 7: the pinned a7xx_cp_init sequence, which takes a power-up register list. 6: a6xx_cp_init(), one CP_ME_INIT of
     * eight words with no CP_THREAD_CONTROL and no list. */
    uint32_t generation;
};
/* How long a caller gives the start to become visible, in microseconds. Linux bounds the same two
 * observations with ADRENO_IDLE_TIMEOUT = msecs_to_jiffies(1000) through spin_until()
 * (adreno_gpu.h:188-200): a6xx_cp_init() ends with a6xx_flush() and a6xx_idle(), and a6xx_idle()
 * waits for adreno_idle() (the CP read every ring word) and then for RBBM_STATUS to drop
 * GPU_BUSY_IGN_AHB (a6xx_gpu.c:18-50, 1048-1049). A second, not two milliseconds: the first
 * packet after a cold start runs with every cache cold, and a budget short enough to lose it
 * reports a working CP as a hang. */
enum : uint32_t {NativeAdrenoCpStartTimeoutUs = 1000000u};
/* One-shot A7XX command-processor start sequence, not a GPU power or reset
 * driver. The caller must have completed GMU boot, powered GX/core clocks,
 * released the CP reset, loaded and hash-verified the SQE microcode into the
 * real IOVA given here, and hold exclusive MMIO. This programs
 * CP_SQE_INSTR_BASE, then — on an A6xx core, where the SQE is what fetches the
 * packet — starts the SQE with CP_SQE_CNTL = 1 as a6xx_hw_init does, and then
 * submits the pinned a7xx_cp_init sequence directly
 * through the ring: CP_THREAD_CONTROL with concurrent binning disabled and
 * CP_ME_INIT with the Linux mask, hardware-context count, operation mode and
 * power-up register list. Completion is the ring timestamp fence, so a hung
 * CP is reported as a timeout instead of a fabricated success. A second call
 * cannot re-initialize the same object. */
/* The GMU core window, as the clock-gating sequence needs it: two reads and two writes at byte offsets into
 * that window (GMU core 0x0506a000). Separate from NativeAdrenoRingIo because it is a different window of a
 * different block, and this port runs exactly one family, whose SP-clock register lives there. */
struct NativeAdrenoCpInitGmu {
    void *cookie;
    int (*read32)(void *,size_t,uint32_t *);
    int (*write32)(void *,size_t,uint32_t);
};
class NativeAdrenoCpInit final {
    bool done_=false,poisoned_=false;
    IOReturn poison();
public:
    NativeAdrenoCpInit()=default;
    ~NativeAdrenoCpInit()=default;
    NativeAdrenoCpInit(const NativeAdrenoCpInit &)=delete;
    NativeAdrenoCpInit &operator=(const NativeAdrenoCpInit &)=delete;
    /* fenced false: the words go without a timestamp fence (*fence 0) and the caller waits with NativeAdrenoRing::idle, as a7xx_cp_init
     * does with a6xx_idle; the restart after a hang uses it so the replayed submissions keep their fence numbers. */
    IOReturn run(const NativeAdrenoRingIo *,NativeAdrenoRing *,
        const NativeAdrenoCpInitConfig *,uint32_t *fence,bool fenced=true);
    /* Takes the GPU out of secure mode the way a6xx_hw_init does when no zap shader is available:
     * gpu_write(gpu, REG_A6XX_RBBM_SECVID_TRUST_CNTL, 0) (a6xx_gpu.c:1438-1448, the -ENODEV arm, whose
     * comment warns that a wrong guess here is followed by a permissions violation). The CP holds the
     * ring, the SQE and the context buffers as non-secure memory, so a CP left in secure mode faults on
     * the first indirect buffer instead of fetching it -- which reads as "the fence never came". */
    IOReturn trustNonSecure(const NativeAdrenoRingIo *);
    /* The a630 subset of the register preamble hw_init() performs before a6xx_hw_init() touches the
     * ring (a6xx_gpu.c:1209-1343): RBBM_SECVID_TSB_CNTL and the trusted range zeroed so the top of the
     * GPU address space is not carved out for secure memory this port never has, 64-bit addressing on
     * for all twelve blocks, the UCHE L2-bypass ranges and the GMEM window, and the chip's own ROQ,
     * mem-pool, AHB, perf-counter and hang-detect defaults. The GBIF halt pair is absent on purpose:
     * a6xx_has_gbif() answers false for an a630. gmem_bytes is the chip's GMEM size (1 MiB on an
     * a630); the window Linux programs is [0x100000, 0x100000 + gmem_bytes - 1]. */
    IOReturn preamble(const NativeAdrenoRingIo *,uint32_t gmem_bytes);
    /* a6xx_set_cp_protect() (a6xx_gpu.c:900-945): enables the chip's register ranges in CP_PROTECT_CNTL
     * with ACCESS_FAULT_ON_VIOL_EN, then writes the a630 table into the thirty-two CP_PROTECT slots,
     * skipping the entries that encode to zero and putting the last range -- the one
     * LAST_SPAN_INF_RANGE leaves open-ended -- in slot 31. Without it a malformed command stream can
     * write any register in the space and the damage surfaces in an unrelated block. */
    IOReturn protect(const NativeAdrenoRingIo *);
    /* a6xx_set_ubwc_config() (a6xx_gpu.c:947-1021): the compressed-surface decode parameters. An a630
     * takes every default the function starts with -- hbb_lo = 2 ("HBB = 15", the comment above it), and
     * zero for hbb_hi, min_acc_len, ubwc_mode, amsbc, rgb565_predicator and uavflagprd_inv -- so the four
     * registers come out as 0x4, 0x4, 0x4 and 0x400000 rather than as the a650 family's 0x1e, 0x16, 0x3e
     * and 0x400000. A texture allocated with UBWC and decoded under the wrong hbb_lo is read out of the
     * wrong bank, which shows up as a tiled image, not as a fault. a618 is the one family that returns
     * before writing anything; an a630 is not it. */
    IOReturn ubwc(const NativeAdrenoRingIo *);

    /* a6xx_set_hwcg() (a6xx_gpu.c:698-735): the a630's 105-entry clock-gating table, written between a
     * SP-clock drop and raise on the GMU core window, with RBBM_CLOCK_CNTL = 0x8aa8aa02 last. A call that
     * finds RBBM_CLOCK_CNTL already at that value writes nothing, as Linux does. */
    IOReturn hwcg(const NativeAdrenoRingIo *,const NativeAdrenoCpInitGmu *);

    /* hw_init()'s counter writes (a6xx_gpu.c:1330-1331, 1358-1363): CP0 counts every cycle, and the GMU's
     * CX power counter 0 is pointed at the busy mask (0xff000000) and enabled. The three GMU registers are
     * dwords in the GMU core window, so this step needs the same second window hwcg() does. */
    IOReturn counters(const NativeAdrenoRingIo *,const NativeAdrenoCpInitGmu *);

    bool completed() const {return done_;}
    /* A GPU restart puts the CP back at reset, so CP_ME_INIT must be sent again: a6xx_recover() runs
     * a6xx_hw_init() and a6xx_cp_init() exactly as the first bring-up did. done_ was one-shot, which
     * made every restart fail at CP_ME_INIT with kIOReturnNotReady ([gpu restart step] 3). */
    void reopen() {done_=false;poisoned_=false;}
    bool poisoned() const {return poisoned_;}
    static uint32_t meInitMask();
};
#endif
