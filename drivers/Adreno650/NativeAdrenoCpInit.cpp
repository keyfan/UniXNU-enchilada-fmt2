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
    /* The a630 subset of hw_init()'s register preamble (a6xx_gpu.c:1209-1343). Every offset is from
     * a6xx.xml.h; a 64-bit register is two dwords written low first, the way gpu_write64 does. */
    RbRbbmSecvidTsbCntl = 0x0f803,
    RbRbbmSecvidTsbTrustedBase = 0x0f800,
    RbRbbmSecvidTsbTrustedSize = 0x0f802,
    CpAddrModeCntl = 0x0842,
    VscAddrModeCntl = 0x0c01,
    GrasAddrModeCntl = 0x8601,
    RbAddrModeCntl = 0x8e05,
    PcAddrModeCntl = 0x9e01,
    HlsqAddrModeCntl = 0xbe05,
    VfdAddrModeCntl = 0xa601,
    VpcAddrModeCntl = 0x9601,
    UcheAddrModeCntl = 0x0e00,
    SpAddrModeCntl = 0xae01,
    Tpl1AddrModeCntl = 0xb601,
    RbRbbmSecvidTsbAddrModeCntl = 0x0f810,
    UcheWriteRangeMax = 0x0e05,
    UcheTrapBase = 0x0e09,
    UcheWriteThruBase = 0x0e07,
    UcheGmemRangeMin = 0x0e0b,
    UcheGmemRangeMax = 0x0e0d,
    UcheFilterCntl = 0x0e18,
    UcheCacheWays = 0x0e17,
    UcheClientPf = 0x0e19,
    CpRoqThresholds1 = 0x08c1,
    CpRoqThresholds2 = 0x08c2,
    CpMemPoolSize = 0x08c3,
    PcDbgEcoCntl = 0x9e00,
    CpAhbCntl = 0x098d,
    RbRbbmPerfctrCntl = 0x0500,
    RbRbbmPerfctrGpuBusyMasked = 0x050b,
    RbRbbmInterfaceHangIntCntl = 0x001f,
    RbRbbmVbifClientQosCntl = 0x0010,
    VbifGateOffWrreqEn = 0x302a,
    /* a6xx_set_cp_protect() (a6xx_gpu.c:900-945): the control word at 0x084f turns the ranges on, makes a
     * violation a fault instead of a silent write, and lets the last span run to the end of the register
     * space; the thirty-two encoded ranges follow it at 0x0850. */
    CpProtectCntl = 0x084f,
    CpProtect0 = 0x0850,
    CpProtectSlots = 32,
    CpProtectWord = 0xbu,
    /* a6xx_set_ubwc_config() (a6xx_gpu.c:947-1021): the four registers that carry the compressed-surface
     * parameters, and the two bits of hbb_lo an a630 keeps (the function's own default). */
    RbNcModeCntl = 0x8e08,
    Tpl1NcModeCntl = 0xb604,
    SpNcModeCntl = 0xae02,
    UcheModeCntl = 0x0e01,
    UbwcHbbLoA630 = 2u,
    UbwcHbbLoShift = 1u,
    UbwcUcheHbbLoShift = 21u,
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
IOReturn NativeAdrenoCpInit::preamble(const NativeAdrenoRingIo *io,uint32_t gmem_bytes)
{
    /* hw_init() sets up the chip before a6xx_hw_init() touches the ring (a6xx_gpu.c:1209-1343), and
     * this port performed none of it. Three of those writes decide whether the CP can fetch anything
     * at all: the trusted range must be zeroed or the top of the GPU address space is carved out for
     * memory this port never has, every block needs 64-bit addressing or the ring and the context
     * buffers are read as 32-bit, and UCHE's L2 bypass has to be off or indirect buffers are served
     * from a cache that was never filled. The rest are the chip's own defaults. What is deliberately
     * NOT here: the GBIF halt pair, because a6xx_has_gbif() answers false for an a630
     * (a6xx_gpu.h:1-8) and this chip has no GBIF; and hardware clockgating, UBWC and the CP protect
     * ranges, which belong with the blocks they configure and are written by protect(). */
    if(!io || !io->write32 || !gmem_bytes)return kIOReturnBadArgument;
    static const uint32_t addr_mode[]={
        CpAddrModeCntl,VscAddrModeCntl,GrasAddrModeCntl,RbAddrModeCntl,PcAddrModeCntl,
        HlsqAddrModeCntl,VfdAddrModeCntl,VpcAddrModeCntl,UcheAddrModeCntl,SpAddrModeCntl,
        Tpl1AddrModeCntl,RbRbbmSecvidTsbAddrModeCntl
    };
    const uint64_t gmem_end=UINT64_C(0x00100000)+gmem_bytes-1u;
    /* RBBM_SECVID_TSB_CNTL: 0 keeps the TSB out of the way; the trusted range that follows is what
     * the chip would otherwise hand to secure rendering (a6xx_gpu.c:1227-1233). */
    if(io->write32(io->cookie,RbRbbmSecvidTsbCntl,0u))return poison();
    if(io->write32(io->cookie,RbRbbmSecvidTsbTrustedBase,0u))return poison();
    if(io->write32(io->cookie,RbRbbmSecvidTsbTrustedBase+1u,0u))return poison();
    if(io->write32(io->cookie,RbRbbmSecvidTsbTrustedSize,0u))return poison();
    if(io->write32(io->cookie,RbRbbmSecvidTsbTrustedSize+1u,0u))return poison();
    for(size_t index=0;index<sizeof addr_mode/sizeof addr_mode[0];++index)
        if(io->write32(io->cookie,addr_mode[index],1u))return poison();
    /* a630 takes the VBIF arm of the QOS choice, not the GBIF one (a6xx_gpu.c:1261-1266). */
    if(io->write32(io->cookie,RbRbbmVbifClientQosCntl,0x3u))return poison();
    if(io->write32(io->cookie,VbifGateOffWrreqEn,0x00000009u))return poison();
    if(io->write32(io->cookie,RbRbbmPerfctrGpuBusyMasked,0xffffffffu))return poison();
    /* "Disable L2 bypass in the UCHE" (a6xx_gpu.c:1271-1281): three 64-bit ranges below the GMEM
     * window, then the window itself at [0x100000, 0x100000 + gmem - 1]. */
    static const struct { uint32_t reg; uint64_t value; } uche_ranges[]={
        {UcheWriteRangeMax,UINT64_C(0x0001ffffffffffc0)},
        {UcheTrapBase,UINT64_C(0x0001fffffffff000)},
        {UcheWriteThruBase,UINT64_C(0x0001fffffffff000)},
    };
    for(size_t index=0;index<sizeof uche_ranges/sizeof uche_ranges[0];++index){
        if(io->write32(io->cookie,uche_ranges[index].reg,
            uint32_t(uche_ranges[index].value&0xffffffffu)))return poison();
        if(io->write32(io->cookie,uche_ranges[index].reg+1u,
            uint32_t(uche_ranges[index].value>>32)))return poison();
    }
    if(io->write32(io->cookie,UcheGmemRangeMin,0x00100000u))return poison();
    if(io->write32(io->cookie,UcheGmemRangeMin+1u,0u))return poison();
    if(io->write32(io->cookie,UcheGmemRangeMax,uint32_t(gmem_end&0xffffffffu)))return poison();
    if(io->write32(io->cookie,UcheGmemRangeMax+1u,uint32_t(gmem_end>>32)))return poison();
    if(io->write32(io->cookie,UcheFilterCntl,0x804u))return poison();
    if(io->write32(io->cookie,UcheCacheWays,0x4u))return poison();
    /* The a630 arm of both ROQ and PC_DBG_ECO_CNTL: a640/a650/a660 and a610 have their own values,
     * and the else-arm of each is the a630's (a6xx_gpu.c:1287-1296, 1311-1322). */
    if(io->write32(io->cookie,CpRoqThresholds2,0x010000c0u))return poison();
    if(io->write32(io->cookie,CpRoqThresholds1,0x8040362cu))return poison();
    if(io->write32(io->cookie,CpMemPoolSize,128u))return poison();
    if(io->write32(io->cookie,PcDbgEcoCntl,0x00180000u))return poison();
    if(io->write32(io->cookie,CpAhbCntl,0x1u))return poison();
    if(io->write32(io->cookie,RbRbbmPerfctrCntl,0x1u))return poison();
    if(io->write32(io->cookie,RbRbbmInterfaceHangIntCntl,(1u<<30)|0x1fffffu))return poison();
    if(io->write32(io->cookie,UcheClientPf,1u))return poison();
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoCpInit::protect(const NativeAdrenoRingIo *io)
{
    /* a6xx_set_cp_protect() (a6xx_gpu.c:900-945) is the one write group in hw_init() that decides what
     * happens when the command stream is wrong. Without it the CP may write any register in the space:
     * a malformed packet then corrupts the block it names and the failure surfaces somewhere else, as a
     * hang in an unrelated engine. With it a violation raises ACCESS_FAULT_ON_VIOL_EN instead, so the
     * same bug arrives at the register it named.
     *
     * The table is the a630's -- a615/a616/a618/a619/a630/a640/a680 share it (a6xx_gpu.c:738-771); the
     * a650, a660 and a690 families each have their own and this port does not run on them. Encoding is
     * A6XX_PROTECT_NORDWR (bit 31 set: no read, no write) or A6XX_PROTECT_RDONLY (read allowed):
     * length in bits 18..31, base register in bits 0..17.
     *
     * The loop stops one entry short and the last range goes to slot 31 by hand, because
     * LAST_SPAN_INF_RANGE means that final span is not bounded by its length field but runs to the end
     * of the register space (a6xx_gpu.c:938-941). Entries that encode to zero are skipped rather than
     * written: a zero word protects nothing and the skip keeps the table readable against Linux's. */
    if(!io || !io->write32)return kIOReturnBadArgument;
    static const uint32_t ranges[CpProtectSlots]={
        0x13fc0000u, /* 0x00000 len 0x04ff read-only */
        0x00140501u, /* 0x00501 len 0x0005 read-only */
        0x0bd0050bu, /* 0x0050b len 0x02f4 read-only */
        0x8000050eu, /* 0x0050e */
        0x80000510u, /* 0x00510 */
        0x80000534u, /* 0x00534 */
        0x82080800u, /* 0x00800 len 0x0082 */
        0x802008a0u, /* 0x008a0 len 0x0008 */
        0x809008abu, /* 0x008ab len 0x0024 */
        0x02b808deu, /* 0x008de len 0x00ae read-only */
        0x81340900u, /* 0x00900 len 0x004d */
        0x89c8098du, /* 0x0098d len 0x0272 */
        0x80040e00u, /* 0x00e00 len 0x0001 */
        0x80300e03u, /* 0x00e03 len 0x000c */
        0x830c3c00u, /* 0x03c00 len 0x00c3 */
        0x7ffc3cc4u, /* 0x03cc4 len 0x1fff read-only */
        0x873c8630u, /* 0x08630 len 0x01cf */
        0x80008e00u, /* 0x08e00 */
        0x80008e08u, /* 0x08e08 */
        0x807c8e50u, /* 0x08e50 len 0x001f */
        0x876c9624u, /* 0x09624 len 0x01db */
        0x80049e70u, /* 0x09e70 len 0x0001 */
        0x861c9e78u, /* 0x09e78 len 0x0187 */
        0x873ca630u, /* 0x0a630 len 0x01cf */
        0x8000ae02u, /* 0x0ae02 */
        0x8cbcae50u, /* 0x0ae50 len 0x032f */
        0x8000b604u, /* 0x0b604 */
        0x8004be02u, /* 0x0be02 len 0x0001 */
        0xdf7cbe20u, /* 0x0be20 len 0x17df */
        0xaffcf000u, /* 0x0f000 len 0x0bff */
        0x7ffcfc00u, /* 0x0fc00 len 0x1fff read-only */
        0x80011c00u, /* 0x11c00 -- the infinite span, written to the last slot */
    };
    if(io->write32(io->cookie,CpProtectCntl,CpProtectWord))return poison();
    for(uint32_t slot=0;slot+1u<CpProtectSlots;++slot){
        if(!ranges[slot])continue;
        if(io->write32(io->cookie,CpProtect0+slot,ranges[slot]))return poison();
    }
    if(io->write32(io->cookie,CpProtect0+(CpProtectSlots-1u),ranges[CpProtectSlots-1u]))return poison();
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoCpInit::ubwc(const NativeAdrenoRingIo *io)
{
    /* a6xx_set_ubwc_config() (a6xx_gpu.c:947-1021) is called from hw_init() between the perf-counter
     * enable and the hang-detect window (:1333). Its defaults are the a630's: hbb_lo = 2, and hbb_hi,
     * min_acc_len, ubwc_mode, amsbc, rgb565_predicator and uavflagprd_inv all zero, because the only
     * arms that set any of them belong to a610, a619_holi, a640, a650/a660, a690 and 7c3. So three of
     * the four registers receive the same word -- hbb_lo << 1 -- and the fourth receives
     * hbb_lo << 21, which is where UCHE keeps the same two bits. A UBWC surface decoded under another
     * family's hbb_lo is read from the wrong bank and shows up as a tiled image, not as a fault, so
     * getting this from the a650 row would look like success until something was drawn. */
    if(!io || !io->write32)return kIOReturnBadArgument;
    const uint32_t nc_mode=UbwcHbbLoA630<<UbwcHbbLoShift;
    if(io->write32(io->cookie,RbNcModeCntl,nc_mode))return poison();
    if(io->write32(io->cookie,Tpl1NcModeCntl,nc_mode))return poison();
    if(io->write32(io->cookie,SpNcModeCntl,nc_mode))return poison();
    if(io->write32(io->cookie,UcheModeCntl,UbwcHbbLoA630<<UbwcUcheHbbLoShift))return poison();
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
