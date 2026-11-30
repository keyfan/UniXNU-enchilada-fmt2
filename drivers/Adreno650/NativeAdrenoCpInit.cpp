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
    /* a6xx_set_hwcg() (a6xx_gpu.c:698-735): the clock-gating table. RBBM_CLOCK_CNTL names the enabled state
     * and is written last; the SP clock register lives in the GMU core window, so its offset is a byte offset
     * into that window (dword 0x80) rather than a GPU register index. */
    RbRbbmClockCntl = 0xae,
    GpuGmuGxSptpracClockControlBytes = 0x80 * 4u,
    ClockCntlOnA630 = 0x8aa8aa02,
    SptpracClockMask = 1u,
    HwcgRows = 105,
    /* hw_init()'s counter writes (a6xx_gpu.c:1330-1331, 1358-1363). CP0 counts every cycle; the GMU's CX
     * power counter 0 counts busy ticks. The three GMU registers are dwords in the GMU core window, so their
     * offsets here are byte offsets (gmu_write adds 4 * offset to gmu->mmio). */
    CpPerfctrCpSel0 = 0x08d0,
    PerfCpAlwaysCount = 0u,
    GpuGmuAoGpuCxBusyMaskBytes = 0x930e * 4u,
    GpuGmuCxBusyMask = 0xff000000u,
    GmuCxPowerCounterSelect0Bytes = 0x5041 * 4u,
    GmuCxPowerCounterSelectMask = 0xffu,
    GmuCxPowerCounterBusyBit = 1u << 5,
    GmuCxPowerCounterEnableBytes = 0x5040 * 4u,
    GmuCxPowerCounterEnable = 1u,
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
/* a630_hwcg[] (a6xx_catalog.c): 105 registers, and NOT the generic a6xx_hwcg[] -- that table carries four
 * GPU_GMU_AO_GMU_CGC_* writes an a630 does not have and a different RBBM_CLOCK_CNTL_RAC. Offsets are the
 * chip's; the values are the ones the catalog pins for this core. */
static const struct {uint32_t offset,value;} hwcg_a630[HwcgRows]= {
    {0x00b0,0x22222222u}, /* RBBM_CLOCK_CNTL_SP0 */
    {0x00b1,0x22222222u}, /* RBBM_CLOCK_CNTL_SP1 */
    {0x00b2,0x22222222u}, /* RBBM_CLOCK_CNTL_SP2 */
    {0x00b3,0x22222222u}, /* RBBM_CLOCK_CNTL_SP3 */
    {0x00b4,0x02022220u}, /* RBBM_CLOCK_CNTL2_SP0 */
    {0x00b5,0x02022220u}, /* RBBM_CLOCK_CNTL2_SP1 */
    {0x00b6,0x02022220u}, /* RBBM_CLOCK_CNTL2_SP2 */
    {0x00b7,0x02022220u}, /* RBBM_CLOCK_CNTL2_SP3 */
    {0x00b8,0x00000080u}, /* RBBM_CLOCK_DELAY_SP0 */
    {0x00b9,0x00000080u}, /* RBBM_CLOCK_DELAY_SP1 */
    {0x00ba,0x00000080u}, /* RBBM_CLOCK_DELAY_SP2 */
    {0x00bb,0x00000080u}, /* RBBM_CLOCK_DELAY_SP3 */
    {0x00bc,0x0000f3cfu}, /* RBBM_CLOCK_HYST_SP0 */
    {0x00bd,0x0000f3cfu}, /* RBBM_CLOCK_HYST_SP1 */
    {0x00be,0x0000f3cfu}, /* RBBM_CLOCK_HYST_SP2 */
    {0x00bf,0x0000f3cfu}, /* RBBM_CLOCK_HYST_SP3 */
    {0x00c0,0x02222222u}, /* RBBM_CLOCK_CNTL_TP0 */
    {0x00c1,0x02222222u}, /* RBBM_CLOCK_CNTL_TP1 */
    {0x00c2,0x02222222u}, /* RBBM_CLOCK_CNTL_TP2 */
    {0x00c3,0x02222222u}, /* RBBM_CLOCK_CNTL_TP3 */
    {0x00c4,0x22222222u}, /* RBBM_CLOCK_CNTL2_TP0 */
    {0x00c5,0x22222222u}, /* RBBM_CLOCK_CNTL2_TP1 */
    {0x00c6,0x22222222u}, /* RBBM_CLOCK_CNTL2_TP2 */
    {0x00c7,0x22222222u}, /* RBBM_CLOCK_CNTL2_TP3 */
    {0x00c8,0x22222222u}, /* RBBM_CLOCK_CNTL3_TP0 */
    {0x00c9,0x22222222u}, /* RBBM_CLOCK_CNTL3_TP1 */
    {0x00ca,0x22222222u}, /* RBBM_CLOCK_CNTL3_TP2 */
    {0x00cb,0x22222222u}, /* RBBM_CLOCK_CNTL3_TP3 */
    {0x00cc,0x00022222u}, /* RBBM_CLOCK_CNTL4_TP0 */
    {0x00cd,0x00022222u}, /* RBBM_CLOCK_CNTL4_TP1 */
    {0x00ce,0x00022222u}, /* RBBM_CLOCK_CNTL4_TP2 */
    {0x00cf,0x00022222u}, /* RBBM_CLOCK_CNTL4_TP3 */
    {0x00e0,0x77777777u}, /* RBBM_CLOCK_HYST_TP0 */
    {0x00e1,0x77777777u}, /* RBBM_CLOCK_HYST_TP1 */
    {0x00e2,0x77777777u}, /* RBBM_CLOCK_HYST_TP2 */
    {0x00e3,0x77777777u}, /* RBBM_CLOCK_HYST_TP3 */
    {0x00e4,0x77777777u}, /* RBBM_CLOCK_HYST2_TP0 */
    {0x00e5,0x77777777u}, /* RBBM_CLOCK_HYST2_TP1 */
    {0x00e6,0x77777777u}, /* RBBM_CLOCK_HYST2_TP2 */
    {0x00e7,0x77777777u}, /* RBBM_CLOCK_HYST2_TP3 */
    {0x00e8,0x77777777u}, /* RBBM_CLOCK_HYST3_TP0 */
    {0x00e9,0x77777777u}, /* RBBM_CLOCK_HYST3_TP1 */
    {0x00ea,0x77777777u}, /* RBBM_CLOCK_HYST3_TP2 */
    {0x00eb,0x77777777u}, /* RBBM_CLOCK_HYST3_TP3 */
    {0x00ec,0x00077777u}, /* RBBM_CLOCK_HYST4_TP0 */
    {0x00ed,0x00077777u}, /* RBBM_CLOCK_HYST4_TP1 */
    {0x00ee,0x00077777u}, /* RBBM_CLOCK_HYST4_TP2 */
    {0x00ef,0x00077777u}, /* RBBM_CLOCK_HYST4_TP3 */
    {0x00d0,0x11111111u}, /* RBBM_CLOCK_DELAY_TP0 */
    {0x00d1,0x11111111u}, /* RBBM_CLOCK_DELAY_TP1 */
    {0x00d2,0x11111111u}, /* RBBM_CLOCK_DELAY_TP2 */
    {0x00d3,0x11111111u}, /* RBBM_CLOCK_DELAY_TP3 */
    {0x00d4,0x11111111u}, /* RBBM_CLOCK_DELAY2_TP0 */
    {0x00d5,0x11111111u}, /* RBBM_CLOCK_DELAY2_TP1 */
    {0x00d6,0x11111111u}, /* RBBM_CLOCK_DELAY2_TP2 */
    {0x00d7,0x11111111u}, /* RBBM_CLOCK_DELAY2_TP3 */
    {0x00d8,0x11111111u}, /* RBBM_CLOCK_DELAY3_TP0 */
    {0x00d9,0x11111111u}, /* RBBM_CLOCK_DELAY3_TP1 */
    {0x00da,0x11111111u}, /* RBBM_CLOCK_DELAY3_TP2 */
    {0x00db,0x11111111u}, /* RBBM_CLOCK_DELAY3_TP3 */
    {0x00dc,0x00011111u}, /* RBBM_CLOCK_DELAY4_TP0 */
    {0x00dd,0x00011111u}, /* RBBM_CLOCK_DELAY4_TP1 */
    {0x00de,0x00011111u}, /* RBBM_CLOCK_DELAY4_TP2 */
    {0x00df,0x00011111u}, /* RBBM_CLOCK_DELAY4_TP3 */
    {0x010b,0x22222222u}, /* RBBM_CLOCK_CNTL_UCHE */
    {0x010c,0x22222222u}, /* RBBM_CLOCK_CNTL2_UCHE */
    {0x010d,0x22222222u}, /* RBBM_CLOCK_CNTL3_UCHE */
    {0x010e,0x00222222u}, /* RBBM_CLOCK_CNTL4_UCHE */
    {0x0110,0x00000004u}, /* RBBM_CLOCK_HYST_UCHE */
    {0x010f,0x00000002u}, /* RBBM_CLOCK_DELAY_UCHE */
    {0x00f0,0x22222222u}, /* RBBM_CLOCK_CNTL_RB0 */
    {0x00f1,0x22222222u}, /* RBBM_CLOCK_CNTL_RB1 */
    {0x00f2,0x22222222u}, /* RBBM_CLOCK_CNTL_RB2 */
    {0x00f3,0x22222222u}, /* RBBM_CLOCK_CNTL_RB3 */
    {0x00f4,0x00002222u}, /* RBBM_CLOCK_CNTL2_RB0 */
    {0x00f5,0x00002222u}, /* RBBM_CLOCK_CNTL2_RB1 */
    {0x00f6,0x00002222u}, /* RBBM_CLOCK_CNTL2_RB2 */
    {0x00f7,0x00002222u}, /* RBBM_CLOCK_CNTL2_RB3 */
    {0x00f8,0x00002220u}, /* RBBM_CLOCK_CNTL_CCU0 */
    {0x00f9,0x00002220u}, /* RBBM_CLOCK_CNTL_CCU1 */
    {0x00fa,0x00002220u}, /* RBBM_CLOCK_CNTL_CCU2 */
    {0x00fb,0x00002220u}, /* RBBM_CLOCK_CNTL_CCU3 */
    {0x0100,0x00040f00u}, /* RBBM_CLOCK_HYST_RB_CCU0 */
    {0x0101,0x00040f00u}, /* RBBM_CLOCK_HYST_RB_CCU1 */
    {0x0102,0x00040f00u}, /* RBBM_CLOCK_HYST_RB_CCU2 */
    {0x0103,0x00040f00u}, /* RBBM_CLOCK_HYST_RB_CCU3 */
    {0x0104,0x05022022u}, /* RBBM_CLOCK_CNTL_RAC */
    {0x0105,0x00005555u}, /* RBBM_CLOCK_CNTL2_RAC */
    {0x0106,0x00000011u}, /* RBBM_CLOCK_DELAY_RAC */
    {0x0107,0x00445044u}, /* RBBM_CLOCK_HYST_RAC */
    {0x0108,0x04222222u}, /* RBBM_CLOCK_CNTL_TSE_RAS_RBBM */
    {0x0114,0x00222222u}, /* RBBM_CLOCK_MODE_GPC */
    {0x0111,0x00002222u}, /* RBBM_CLOCK_MODE_VFD */
    {0x010a,0x00000000u}, /* RBBM_CLOCK_HYST_TSE_RAS_RBBM */
    {0x0116,0x04104004u}, /* RBBM_CLOCK_HYST_GPC */
    {0x0113,0x00000000u}, /* RBBM_CLOCK_HYST_VFD */
    {0x011c,0x00000000u}, /* RBBM_CLOCK_DELAY_HLSQ */
    {0x0109,0x00004000u}, /* RBBM_CLOCK_DELAY_TSE_RAS_RBBM */
    {0x0115,0x00000200u}, /* RBBM_CLOCK_DELAY_GPC */
    {0x0112,0x00002222u}, /* RBBM_CLOCK_DELAY_VFD */
    {0x0117,0x00000002u}, /* RBBM_CLOCK_DELAY_HLSQ_2 */
    {0x011b,0x00002222u}, /* RBBM_CLOCK_MODE_HLSQ */
    {0x0118,0x00000222u}, /* RBBM_CLOCK_CNTL_GMU_GX */
    {0x0119,0x00000111u}, /* RBBM_CLOCK_DELAY_GMU_GX */
    {0x011a,0x00000555u}, /* RBBM_CLOCK_HYST_GMU_GX */
};
IOReturn NativeAdrenoCpInit::hwcg(const NativeAdrenoRingIo *io,const NativeAdrenoCpInitGmu *gmu)
{
    /* a6xx_set_hwcg(gpu, true) (a6xx_gpu.c:698-735), called from hw_init() at :1250 -- right after the twelve
     * address-mode writes and before the VBIF/GBIF QoS choice. Three things in it are easy to get wrong:
     *
     *   - the table is the family's, and an a630's is the 105 rows above;
     *   - the SP clock is dropped before the table and raised after it, through a GMU-window register rather
     *     than a GPU one, so the sequence needs both windows;
     *   - RBBM_CLOCK_CNTL is written last: it is the register that says the gates are on.
     *
     * The read-and-compare at the top is Linux's, and it is not an optimisation -- a second call after a warm
     * reset finds the gates already enabled and must leave the 105 registers alone. Only the enable direction
     * exists here, because that is the only direction hw_init() takes; the disable path belongs to recovery,
     * which this port does not have yet. */
    if(!io || !io->read32 || !io->write32 || !gmu || !gmu->read32 || !gmu->write32)return kIOReturnBadArgument;
    uint32_t cntl=0,sptprac=0;
    if(io->read32(io->cookie,RbRbbmClockCntl,&cntl))return poison();
    if(cntl==ClockCntlOnA630)return kIOReturnSuccess;
    if(gmu->read32(gmu->cookie,GpuGmuGxSptpracClockControlBytes,&sptprac))return poison();
    if(gmu->write32(gmu->cookie,GpuGmuGxSptpracClockControlBytes,sptprac&~SptpracClockMask))return poison();
    for(uint32_t row=0;row<HwcgRows;++row)
        if(io->write32(io->cookie,hwcg_a630[row].offset,hwcg_a630[row].value))return poison();
    if(gmu->read32(gmu->cookie,GpuGmuGxSptpracClockControlBytes,&sptprac))return poison();
    if(gmu->write32(gmu->cookie,GpuGmuGxSptpracClockControlBytes,sptprac|SptpracClockMask))return poison();
    if(io->write32(io->cookie,RbRbbmClockCntl,ClockCntlOnA630))return poison();
    return kIOReturnSuccess;
}

IOReturn NativeAdrenoCpInit::counters(const NativeAdrenoRingIo *io,const NativeAdrenoCpInitGmu *gmu)
{
    /* hw_init() ends with two counter groups, and they are what makes a hang measurable rather than
     * merely visible: CP0 is told to count every cycle (a6xx_gpu.c:1330-1331), and the GMU's CX power
     * counter 0 is pointed at the busy mask and enabled (:1358-1363). Without the first, the CP's own
     * perfcounter reads zero whatever the ring did; without the second, the GMU reports no busy ticks,
     * which is the number a clock or power diagnosis starts from.
     *
     * Linux writes CP_PERFCTR_CP_SEL before the UBWC parameters and the GMU trio after the CP protect
     * ranges. The two groups are independent -- nothing reads either until someone is diagnosing -- and
     * this port writes them together after the decode parameters, so one failure line names both.
     *
     * The trio lives in the GMU core window and is addressed by byte offset, because that window is a
     * different block: gmu_write()/gmu_rmw() add 4 * offset to gmu->mmio, so 0x930e and 0x5041/0x5040
     * become 0x24c38 and 0x14104/0x14100. The select register is a read-modify-write with an 0xff mask:
     * bits 0-7 name the counter source and BIT(5) is the busy-tick source this port wants. */
    if(!io || !io->write32 || !gmu || !gmu->read32 || !gmu->write32)return kIOReturnBadArgument;
    if(io->write32(io->cookie,CpPerfctrCpSel0,PerfCpAlwaysCount))return poison();
    if(gmu->write32(gmu->cookie,GpuGmuAoGpuCxBusyMaskBytes,GpuGmuCxBusyMask))return poison();
    uint32_t select=0;
    if(gmu->read32(gmu->cookie,GmuCxPowerCounterSelect0Bytes,&select))return poison();
    if(gmu->write32(gmu->cookie,GmuCxPowerCounterSelect0Bytes,
        (select&~GmuCxPowerCounterSelectMask)|GmuCxPowerCounterBusyBit))return poison();
    if(gmu->write32(gmu->cookie,GmuCxPowerCounterEnableBytes,GmuCxPowerCounterEnable))return poison();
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
