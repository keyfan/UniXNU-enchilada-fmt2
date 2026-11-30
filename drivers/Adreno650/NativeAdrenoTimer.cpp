/* SPDX-License-Identifier: MIT */
#include "NativeAdrenoTimer.h"
#include <IOKit/IOLib.h>

/* Derivation, not a guess:
 *   pinned a6xx_gmu.xml  GMU_ALWAYS_ON_COUNTER_L 0x1f888, _H 0x1f889
 *                        (dword offsets, variants A6XX-A7XX)
 *   pinned sm8550.dtsi   gpu@3d00000, gmu@3d6a000
 *   byte offset = (offset << 2) - (gmu_base - gpu_base)
 *               = (0x1f888 << 2) - 0x6a000 = 0x14220
 *   pinned a6xx.xml      CP_ALWAYS_ON_COUNTER 0x0980 (64-bit, A6XX-A7XX)
 *     read as low at 0x0980 and high at 0x0981, as Linux gpu_read64 does. */
enum : uint32_t {
    TimerGmuLow = 0x14220,
    TimerGmuHigh = 0x14224,
    TimerCpLow = 0x0980,
    TimerCpHigh = 0x0981,
    TimerRetries = 8
};
/* a6xx_gmu.c:270 a6xx_gmu_oob_bits[GMU_OOB_PERFCOUNTER_SET]: .set/.ack/.clear for a legacy
 * GMU and .set_new/.ack_new/.clear_new otherwise. The two registers are GMU core dwords
 * (a6xx_gmu.xml.h): GMU_HOST2GMU_INTR_SET 0x5194 and GMU_GMU2HOST_INTR_INFO 0x5192, whose
 * byte offsets are four times the dword. */
enum : uint32_t {
    TimerHost2GmuIntrSet = 0x5194u * 4u,
    TimerGmu2HostIntrInfo = 0x5192u * 4u,
    TimerPerfRequestLegacy = 17u,
    TimerPerfAckLegacy = 25u,
    TimerPerfClearLegacy = 25u,
    TimerPerfRequest = 28u,
    TimerPerfAck = 30u,
    TimerPerfClear = 29u,
    TimerAckPolls = 100u,
    TimerAckIntervalUs = 100u
};
uint32_t NativeAdrenoTimer::gmuLowOffset(){return TimerGmuLow;}
uint32_t NativeAdrenoTimer::gmuHighOffset(){return TimerGmuHigh;}
uint32_t NativeAdrenoTimer::cpLowRegister(){return TimerCpLow;}
uint32_t NativeAdrenoTimer::cpHighRegister(){return TimerCpHigh;}
uint32_t NativeAdrenoTimer::perfcounterRequest(uint32_t legacy){return legacy?TimerPerfRequestLegacy:TimerPerfRequest;}
uint32_t NativeAdrenoTimer::perfcounterAck(uint32_t legacy){return legacy?TimerPerfAckLegacy:TimerPerfAck;}
uint32_t NativeAdrenoTimer::perfcounterClear(uint32_t legacy){return legacy?TimerPerfClearLegacy:TimerPerfClear;}
IOReturn NativeAdrenoTimer::attach(const NativeAdrenoTimeIo *io,uint32_t source)
{
    if(attached_)return kIOReturnBusy;
    if(!io || !io->read32)return kIOReturnBadArgument;
    if(source!=NativeAdrenoTimeGmu && source!=NativeAdrenoTimeCp)return kIOReturnBadArgument;
    io_=*io;source_=source;attached_=true;
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoTimer::attachGmu(const NativeAdrenoTimeGmuIo *gmu)
{
    if(!attached_)return kIOReturnNotReady;
    if(!gmu)return kIOReturnBadArgument;
    /* A GMU handle needs the two directions and nothing else: the wait is how long the
     * request is given, and without one the answer is read once rather than awaited. */
    if(!gmu->read32 || !gmu->write32)return kIOReturnBadArgument;
    gmu_=*gmu;
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoTimer::detach()
{
    if(!attached_)return kIOReturnNotReady;
    attached_=false;io_={};gmu_={};
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoTimer::read(uint64_t *ticks) const
{
    if(!ticks)return kIOReturnBadArgument;*ticks=0;
    if(!attached_)return kIOReturnNotReady;
    const uint32_t low=source_==NativeAdrenoTimeGmu?TimerGmuLow:TimerCpLow;
    const uint32_t high=source_==NativeAdrenoTimeGmu?TimerGmuHigh:TimerCpHigh;
    /* The bracket exists only for the GMU source, and only when a GMU handle was bound: the
     * CP counter is not behind a switchable domain, so asking the GMU about it would be a
     * request that changes nothing. */
    const bool bracket=source_==NativeAdrenoTimeGmu && gmu_.write32!=nullptr;
    const uint32_t request=bracket?perfcounterRequest(gmu_.legacy):0u;
    const uint32_t ack=bracket?perfcounterAck(gmu_.legacy):0u;
    const uint32_t clear=bracket?perfcounterClear(gmu_.legacy):0u;
    if(bracket) {
        /* a6xx_gmu_set_oob: write the request, wait for the answer, then always clear the
         * answer back. The wait is gmu_poll_timeout(.., 100, 10000) in the driver, which is
         * this loop: one hundred polls a hundred microseconds apart. */
        if(gmu_.write32(gmu_.cookie,TimerHost2GmuIntrSet,1u<<request))return kIOReturnIOError;
        if(gmu_.wait_us) {
            bool answered=false;
            for(uint32_t poll=0;poll<TimerAckPolls;++poll) {
                uint32_t info=0;
                if(gmu_.read32(gmu_.cookie,TimerGmu2HostIntrInfo,&info))return kIOReturnIOError;
                if(info&(1u<<ack)){answered=true;break;}
                gmu_.wait_us(gmu_.cookie,TimerAckIntervalUs);
            }
            /* A GMU that never answers is not in the state the driver thought, and the
             * counter is behind the domain the request was supposed to wake: reading it
             * anyway would return a number with no measurement behind it, which is exactly
             * what the bracket exists to prevent. So the clear goes out and the caller is
             * told the read did not happen. */
            if(!answered) {
                if(gmu_.write32(gmu_.cookie,TimerHost2GmuIntrSet,1u<<clear))return kIOReturnIOError;
                return kIOReturnTimeout;
            }
        }
    }
    IOReturn status=kIOReturnTimeout;
    for(unsigned attempt=0;attempt<TimerRetries;++attempt) {
        uint32_t first=0,low_word=0,second=0;
        if(io_.read32(io_.cookie,high,&first) ||
            io_.read32(io_.cookie,low,&low_word) ||
            io_.read32(io_.cookie,high,&second)){status=kIOReturnIOError;break;}
        if(first==second) {
            *ticks=(uint64_t(first)<<32)|low_word;
            status=kIOReturnSuccess;
            break;
        }
    }
    if(bracket) {
        /* The clear goes out whatever the read returned: leaving the GMU out of band would
         * cost more than the read it was asked for. */
        if(gmu_.write32(gmu_.cookie,TimerHost2GmuIntrSet,1u<<clear))return kIOReturnIOError;
    }
    return status;
}
