/* SPDX-License-Identifier: MIT */
#include "NativeAdrenoCpInit.h"
#include "AdrenoPM4.h"
#include <IOKit/IOLib.h>

/* Pinned definitions: CP_SQE_INSTR_BASE is the 64-bit register at dword offset
 * 0x0830 for A6XX..A7XX (a6xx.xml), and CP_SQE_CNTL is the dword at 0x0808
 * whose value 1 starts the SQE (a6xx_gpu.c:1417 writes it before a6xx_cp_init;
 * the halt value 3 belongs to the hang path at :1513). CP_THREAD_CONTROL is opcode 0x17 with
 * CONCURRENT_BIN_DISABLE at bit 27, and CP_ME_INIT is opcode 0x48 with seven
 * payload words (adreno_pm4.xml). The payload values are a7xx_cp_init in
 * a6xx_gpu.c: mask BIT(0)|BIT(1)|BIT(3)|BIT(6)|BIT(8), three hardware
 * contexts, 0x20000000 error detection, 0x00000002 operation mode, the
 * power-up register list address and BIT(31) to read it. */
enum : uint32_t {
    CpSqeInstrBase = 0x0830,
    CpSqeCntl = 0x0808,
    CpSqeEnable = 1u,
    /* RBBM_SECVID_TRUST_CNTL (a6xx.xml.h:1677). a6xx_hw_init() clears it when it has no zap shader to
     * run, and the register is what decides whether the CP treats host memory as secure. */
    RbRbbmSecvidTrustCntl = 0x0f400,
    TrustNonSecure = 0u,
    CpThreadControlOpcode = 0x17,
    CpMeInitOpcode = 0x48,
    CpConcurrentBinDisable = 1u << 27,
    CpMeInitWords = 8,
    CpInitWords = 10,
    /* a6xx_cp_init(): OUT_PKT7(CP_ME_INIT, 8) plus its own dword, so the packet is 1 + 8 words. */
    CpA6xxMeInitWords = 8
};
IOReturn NativeAdrenoCpInit::poison()
{
    poisoned_=true;return kIOReturnIOError;
}
uint32_t NativeAdrenoCpInit::meInitMask()
{
    return (1u<<0)|(1u<<1)|(1u<<3)|(1u<<6)|(1u<<8);
}
IOReturn NativeAdrenoCpInit::trustNonSecure(const NativeAdrenoRingIo *io)
{
    /* a6xx_hw_init() prefers the zap shader: a6xx_zap_shader_init() either loads one (and then asks the
     * CP to leave secure mode with CP_SET_SECURE_MODE 0) or returns -ENODEV, in which case the driver
     * warns "Zap shader not enabled - using SECVID_TRUST_CNTL instead" and writes
     * REG_A6XX_RBBM_SECVID_TRUST_CNTL = 0 (a6xx_gpu.c:1438-1448). This port carries no zap shader --
     * firmware/ holds the GMU and SQE images only -- so it takes that second arm, and it must: the ring,
     * the SQE and every context buffer are ordinary non-secure memory, and a CP still in secure mode
     * faults on the first indirect buffer instead of fetching it. That failure has no CP-specific log
     * line; it arrives as a fence that never came. The write is one dword, and the caller must hold
     * exclusive MMIO. */
    if(!io || !io->write32)return kIOReturnBadArgument;
    if(io->write32(io->cookie,RbRbbmSecvidTrustCntl,TrustNonSecure))return poison();
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoCpInit::run(const NativeAdrenoRingIo *io,NativeAdrenoRing *ring,
    const NativeAdrenoCpInitConfig *config,uint32_t *fence,bool fenced)
{
    if(!fence)return kIOReturnBadArgument;*fence=0;
    if(done_ || poisoned_)return kIOReturnNotReady;
    if(!io || !io->write32 || !ring || ring->poisoned())return kIOReturnBadArgument;
    if(!config || (config->generation && config->generation!=6 && config->generation!=7))
        return kIOReturnBadArgument;
    const bool a6xx=config->generation==6;
    /* a6xx_cp_init() takes no power-up register list, so an A6xx core is not asked for one. */
    if(!config->sqe_iova || (config->sqe_iova&4095) ||
        config->sqe_iova>=UINT64_C(1)<<48 || (!a6xx && !config->pwrup_reglist_iova) ||
        (config->pwrup_reglist_iova&3) || config->pwrup_reglist_iova>=UINT64_C(1)<<48)
        return kIOReturnBadArgument;
    if(config->sqe_base_programmed) {
        uint32_t lo=0,hi=0;
        if(!io->read32 || io->read32(io->cookie,CpSqeInstrBase,&lo) || io->read32(io->cookie,CpSqeInstrBase+1,&hi) ||
            (((uint64_t)hi<<32)|lo)!=config->sqe_iova)return poison();
    } else if(io->write32(io->cookie,CpSqeInstrBase,(uint32_t)config->sqe_iova) ||
        io->write32(io->cookie,CpSqeInstrBase+1,(uint32_t)(config->sqe_iova>>32)))
        return poison();
    /* a6xx_hw_init() enables the SQE after it programs the instruction base and before a6xx_cp_init()
     * submits CP_ME_INIT through the ring (a6xx_gpu.c:1417): the SQE is what fetches that packet, so
     * without this write the ring timestamp never advances and the start looks like a hung CP. The
     * a7xx sequence leaves the register to its own hw_init. */
    if(a6xx && io->write32(io->cookie,CpSqeCntl,CpSqeEnable))return poison();
    uint32_t words[CpInitWords]={0};
    if(a6xx) {
        /* a6xx_cp_init(): one CP_ME_INIT of eight words, no CP_THREAD_CONTROL and no register list. Word 1 is Linux's mask
         * 0x2f (multiple hardware contexts, error detection); then three hardware contexts, 0x20000000 no header dump, and
         * zeros for the workarounds and the padding. */
        if(AdrenoPM4Type7(CpMeInitOpcode,CpA6xxMeInitWords,&words[0])!=AdrenoPM4Success)return poison();
        words[1]=0x2f;words[2]=0x00000003;words[3]=0x20000000;
        uint32_t value=0;
        const IOReturn status=fenced?ring->submit(words,1+CpA6xxMeInitWords,&value):ring->submitUnfenced(words,1+CpA6xxMeInitWords);
        if(status)return poison();
        done_=true;*fence=value;
        return kIOReturnSuccess;
    }
    if(AdrenoPM4Type7(CpThreadControlOpcode,1,&words[0])!=AdrenoPM4Success ||
        AdrenoPM4Type7(CpMeInitOpcode,7,&words[2])!=AdrenoPM4Success)return poison();
    words[1]=CpConcurrentBinDisable;
    words[3]=meInitMask();
    words[4]=0x00000003;      /* hardware contexts */
    words[5]=0x20000000;      /* error detection */
    words[6]=0x00000002;      /* operation mode */
    words[7]=(uint32_t)config->pwrup_reglist_iova;
    words[8]=(uint32_t)(config->pwrup_reglist_iova>>32);
    words[9]=1u<<31;          /* read registers from the list */
    uint32_t value=0;
    const IOReturn status=fenced?ring->submit(words,CpInitWords,&value):ring->submitUnfenced(words,CpInitWords);
    if(status)return poison();
    done_=true;*fence=value;
    return kIOReturnSuccess;
}
