/* SPDX-License-Identifier: MIT */
/* Real timestamp reader over a software counter peer. No device access. */
#include "XnuMemoryFixture.h"
#include "NativeAdrenoTimer.h"
#include <cstdio>
#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
struct Peer {
    uint32_t low=0,high=0;
    unsigned reads=0,fail_read=0,unstable=0;
    uint32_t last_low_address=0,last_high_address=0;
};
static Peer peer;
static int read32(void *cookie,uint32_t address,uint32_t *value)
{
    CHECK(cookie==&peer && value);++peer.reads;
    if(peer.reads==peer.fail_read)return 1;
    if(address==NativeAdrenoTimer::gmuLowOffset() || address==NativeAdrenoTimer::cpLowRegister()) {
        peer.last_low_address=address;*value=peer.low;return 0;
    }
    if(address==NativeAdrenoTimer::gmuHighOffset() || address==NativeAdrenoTimer::cpHighRegister()) {
        peer.last_high_address=address;
        /* Emulate a high-word change between the bracketing reads. */
        *value=peer.high;
        if(peer.unstable && peer.reads%3==1) {++peer.high;--peer.unstable;}
        return 0;
    }
    CHECK(0);return 1;
}
static NativeAdrenoTimeIo io{&peer,read32};
static unsigned unsettled_reads=0;
static int unsettled(void *cookie,uint32_t address,uint32_t *value)
{(void)cookie;(void)address;*value=++unsettled_reads;return 0;}
/* The GMU side of the bracket: the request register, the answer register and the wait.
 * A request bit sets its answer bit; the clear bit drops it again, which is what the GMU
 * does when it leaves out-of-band mode. */
struct GmuPeer {
    uint32_t info=0;
    unsigned requests=0,clears=0,waits=0;
    uint32_t last_value=0;
    bool never_ack=false,fail_write=false;
};
static GmuPeer gmu_peer;
static int gmu_write32(void *cookie,uint32_t address,uint32_t value)
{
    CHECK(cookie==&gmu_peer && address==0x5194u*4u);
    if(gmu_peer.fail_write)return 1;
    gmu_peer.last_value=value;
    if(value&(1u<<17)){++gmu_peer.requests;if(!gmu_peer.never_ack)gmu_peer.info|=1u<<25;}
    else if(value&(1u<<28)){++gmu_peer.requests;if(!gmu_peer.never_ack)gmu_peer.info|=1u<<30;}
    else if(value&(1u<<25)){++gmu_peer.clears;gmu_peer.info&=~(1u<<25);}
    else if(value&(1u<<29)){++gmu_peer.clears;gmu_peer.info&=~(1u<<30);}
    return 0;
}
static int gmu_read32(void *cookie,uint32_t address,uint32_t *value)
{
    CHECK(cookie==&gmu_peer && address==0x5192u*4u && value);
    *value=gmu_peer.info;return 0;
}
static void gmu_wait_us(void *cookie,uint32_t microseconds)
{CHECK(cookie==&gmu_peer && microseconds==100u);++gmu_peer.waits;}
int main()
{
    /* The derived A740 GMU offsets are the pinned values. */
    {
        CHECK(NativeAdrenoTimer::gmuLowOffset()==0x14220);
        CHECK(NativeAdrenoTimer::gmuHighOffset()==0x14224);
        CHECK(NativeAdrenoTimer::cpLowRegister()==0x0980);
        CHECK(NativeAdrenoTimer::cpHighRegister()==0x0981);
        CHECK(NativeAdrenoTimer::gmuHighOffset()==NativeAdrenoTimer::gmuLowOffset()+4);
    }
    /* A stable 64-bit counter reads exactly, through both address spaces. */
    {
        peer=Peer{};peer.low=0x89abcdefu;peer.high=0x01234567u;
        NativeAdrenoTimer timer;
        CHECK(timer.attach(&io,NativeAdrenoTimeGmu)==kIOReturnSuccess);
        uint64_t ticks=0;
        CHECK(timer.read(&ticks)==kIOReturnSuccess);
        CHECK(ticks==UINT64_C(0x0123456789abcdef));
        CHECK(peer.last_low_address==0x14220 && peer.last_high_address==0x14224);
        CHECK(timer.detach()==kIOReturnSuccess && timer.detach()==kIOReturnNotReady);
        peer.reads=0;
        NativeAdrenoTimer cp;
        CHECK(cp.attach(&io,NativeAdrenoTimeCp)==kIOReturnSuccess);
        CHECK(cp.read(&ticks)==kIOReturnSuccess && ticks==UINT64_C(0x0123456789abcdef));
        CHECK(peer.last_low_address==0x0980 && peer.last_high_address==0x0981);
    }
    /* A high-word change is retried, then read consistently. */
    {
        peer=Peer{};peer.low=0xfffffff0u;peer.high=7;peer.unstable=1;
        NativeAdrenoTimer timer;CHECK(timer.attach(&io,NativeAdrenoTimeGmu)==kIOReturnSuccess);
        uint64_t ticks=0;
        CHECK(timer.read(&ticks)==kIOReturnSuccess);
        CHECK(peer.high==8 && ticks==UINT64_C(0x00000008fffffff0));
        CHECK(peer.reads==6); /* two bracketing triples */
    }
    /* Persistent instability and I/O failure are errors, not fabricated ticks. */
    {
        peer=Peer{};peer.low=1;peer.high=0;
        NativeAdrenoTimeIo missing{nullptr,nullptr};
        NativeAdrenoTimer unbound;
        CHECK(unbound.attach(nullptr,NativeAdrenoTimeCp)==kIOReturnBadArgument);
        CHECK(unbound.attach(&missing,NativeAdrenoTimeCp)==kIOReturnBadArgument);
        CHECK(unbound.attach(&io,7)==kIOReturnBadArgument);
        CHECK(unbound.attach(&io,0xffffffffu)==kIOReturnBadArgument);
        CHECK(unbound.read(nullptr)==kIOReturnBadArgument);
        NativeAdrenoTimer timer;CHECK(timer.attach(&io,NativeAdrenoTimeCp)==kIOReturnSuccess);
        uint64_t ticks=0;
        peer.fail_read=2;
        CHECK(timer.read(&ticks)==kIOReturnIOError && !ticks);
        peer.fail_read=0;peer.unstable=0;
        CHECK(timer.read(&ticks)==kIOReturnSuccess);
        CHECK(timer.read(nullptr)==kIOReturnBadArgument);
        CHECK(timer.attach(&io,NativeAdrenoTimeCp)==kIOReturnBusy);
        CHECK(timer.detach()==kIOReturnSuccess && timer.read(&ticks)==kIOReturnNotReady);
    }
    /* A torn loop that never settles is bounded and reported as a timeout. */
    {
        NativeAdrenoTimeIo never{nullptr,unsettled};
        unsettled_reads=0;
        NativeAdrenoTimer timer;CHECK(timer.attach(&never,NativeAdrenoTimeGmu)==kIOReturnSuccess);
        uint64_t ticks=0;
        CHECK(timer.read(&ticks)==kIOReturnTimeout && !ticks);
        CHECK(unsettled_reads==3*8);
    }
    /* The bracket: an a630 asks with 17, waits for 25, reads the counter, then clears 25. */
    {
        peer=Peer{};peer.low=0x89abcdefu;peer.high=0x01234567u;gmu_peer=GmuPeer{};
        NativeAdrenoTimeGmuIo gmu{&gmu_peer,gmu_read32,gmu_write32,gmu_wait_us,1u};
        NativeAdrenoTimer timer;
        CHECK(timer.attachGmu(&gmu)==kIOReturnNotReady);
        CHECK(timer.attach(&io,NativeAdrenoTimeGmu)==kIOReturnSuccess);
        CHECK(timer.attachGmu(nullptr)==kIOReturnBadArgument);
        NativeAdrenoTimeGmuIo no_write{&gmu_peer,gmu_read32,nullptr,gmu_wait_us,1u};
        CHECK(timer.attachGmu(&no_write)==kIOReturnBadArgument);
        CHECK(timer.attachGmu(&gmu)==kIOReturnSuccess);
        uint64_t ticks=0;
        CHECK(timer.read(&ticks)==kIOReturnSuccess);
        CHECK(ticks==UINT64_C(0x0123456789abcdef));
        CHECK(gmu_peer.requests==1 && gmu_peer.clears==1 && gmu_peer.waits==0);
        CHECK(gmu_peer.last_value==(1u<<25));
        /* A GMU that never answers costs the whole wait, writes the clear anyway and
         * reports a timeout rather than a value nobody vouched for. */
        gmu_peer=GmuPeer{};gmu_peer.never_ack=true;peer.reads=0;
        CHECK(timer.read(&ticks)==kIOReturnTimeout && !ticks);
        CHECK(gmu_peer.waits==100 && gmu_peer.clears==1);
        CHECK(gmu_peer.last_value==(1u<<25) && peer.reads==0);
        /* The CP counter is not behind the GMU's domain, so it is never bracketed even
         * with a GMU bound. */
        gmu_peer=GmuPeer{};peer=Peer{};peer.low=1;peer.high=2;
        NativeAdrenoTimer cp;CHECK(cp.attach(&io,NativeAdrenoTimeCp)==kIOReturnSuccess);
        CHECK(cp.attachGmu(&gmu)==kIOReturnSuccess);
        CHECK(cp.read(&ticks)==kIOReturnSuccess && ticks==UINT64_C(0x0000000200000001));
        CHECK(gmu_peer.requests==0 && gmu_peer.clears==0);
        /* A newer GMU asks with 28 and clears 29. */
        gmu_peer=GmuPeer{};peer=Peer{};
        NativeAdrenoTimeGmuIo newer{&gmu_peer,gmu_read32,gmu_write32,gmu_wait_us,0u};
        CHECK(timer.attachGmu(&newer)==kIOReturnSuccess);
        CHECK(timer.read(&ticks)==kIOReturnSuccess);
        CHECK(gmu_peer.requests==1 && gmu_peer.clears==1 && gmu_peer.last_value==(1u<<29));
        /* A failed request or clear is an I/O error, and detach drops the GMU handle. */
        gmu_peer=GmuPeer{};gmu_peer.fail_write=true;
        CHECK(timer.read(&ticks)==kIOReturnIOError && !ticks);
        CHECK(timer.detach()==kIOReturnSuccess);
        gmu_peer=GmuPeer{};
        CHECK(timer.attach(&io,NativeAdrenoTimeGmu)==kIOReturnSuccess);
        CHECK(timer.read(&ticks)==kIOReturnSuccess); /* no GMU bound: unbracketed again */
        CHECK(gmu_peer.requests==0 && gmu_peer.clears==0);
    }
    std::printf("PASS: 1 derived-offset check, 2 stable reads, 1 rollover retry, 1 I/O failure, 1 bounded torn-loop timeout and the perfcounter bracket (request, wait, read, clear) over a software counter peer\n");
}
