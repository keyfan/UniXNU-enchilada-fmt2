/* SPDX-License-Identifier: MIT */
/* Real ring/CP/IRQ/timer sequencing over software register peers; the board
 * power/GMU/SMMU steps are fakes that only record their own calls. */
#include "XnuMemoryFixture.h"
#include "NativeAdrenoGpu.h"
#include <cstdio>
#include <cstring>
#include <vector>
#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
struct Board {
    std::vector<const char *> order;
    unsigned fail_call=0,quiesce_fail=0,quiesce_calls=0;
    unsigned calls=0;
};
static Board board;
static int step(const char *name)
{
    ++board.calls;board.order.push_back(name);
    return board.calls==board.fail_call?kIOReturnIOError:0;
}
static int reserve(void *c){CHECK(c==&board);return step("reserve");}
static int bootGmu(void *c){CHECK(c==&board);return step("gmu");}
static int programSmmu(void *c){CHECK(c==&board);return step("smmu");}
static int quiesce(void *c)
{
    CHECK(c==&board);++board.quiesce_calls;board.order.push_back("quiesce");
    return board.quiesce_fail;
}
static NativeAdrenoGpuBoard ops{&board,reserve,bootGmu,programSmmu,quiesce};
struct Registers {
    std::vector<uint32_t> values;
    std::vector<uint32_t> writes;
    unsigned publish=0,acquire=0,barriers=0;
    /* The GPU window is 0x40000 bytes (dts/enchilada.dts: gpu@5000000 +0x40000), and the
     * always-on counter the timer reads sits at byte 0x14220 of it. The table used to be
     * 0x10000 entries, so the very first timestamp read indexed past its end; the test
     * never caught that because it was only ever built on the macOS side. One entry per
     * byte offset is wasteful but keeps every pin below readable as an address. */
    Registers():values(0x40000,0){}
};
static Registers regs;
static uint32_t ringmem[8192],fencemem[1024];
static int write32(void *c,uint32_t reg,uint32_t value)
{CHECK(c==&regs && reg<regs.values.size());regs.values[reg]=value;regs.writes.push_back(reg);return 0;}
static int read32(void *c,uint32_t reg,uint32_t *value)
{CHECK(c==&regs && value && reg<regs.values.size());*value=regs.values[reg];return 0;}
static int barrier(void *c){CHECK(c==&regs);++regs.barriers;return 0;}
static int publish(void *c,const volatile uint32_t *words,size_t bytes)
{CHECK(c==&regs && words && (bytes==sizeof(ringmem) || bytes==sizeof(fencemem)));++regs.publish;return 0;}
static int acquire(void *c,volatile uint32_t *words,size_t bytes)
{CHECK(c==&regs && words && bytes==sizeof(fencemem));++regs.acquire;return 0;}
static int timeRead(void *c,uint32_t address,uint32_t *value)
{CHECK(c==&regs && value && address<regs.values.size());*value=regs.values[address];return 0;}
/* The bracket's two windows: the counter (GX domain, reachable through the GPU
 * window only while the domain is up) and the request/answer pair (the GMU core
 * window, always reachable). They are separate peers because they are separate
 * windows on the device, which is the whole reason the handle is a second one. */
struct TimePeer { uint32_t low=0,high=0; unsigned reads=0; };
static TimePeer tpeer;
static int timeGmuRead32(void *c,uint32_t address,uint32_t *value)
{
    CHECK(c==&tpeer && value);++tpeer.reads;
    if(address==NativeAdrenoTimer::gmuLowOffset()){*value=tpeer.low;return 0;}
    if(address==NativeAdrenoTimer::gmuHighOffset()){*value=tpeer.high;return 0;}
    CHECK(0);return 1;
}
struct BracketPeer {
    uint32_t info=0,last=0;
    unsigned requests=0,clears=0,waits=0;
    bool never_ack=false;
};
static BracketPeer bracket;
static int bracket_write32(void *c,uint32_t address,uint32_t value)
{
    CHECK(c==&bracket && address==0x5194u*4u);
    bracket.last=value;
    if(value&(1u<<17)){++bracket.requests;if(!bracket.never_ack)bracket.info|=1u<<25;}
    else if(value&(1u<<28)){++bracket.requests;if(!bracket.never_ack)bracket.info|=1u<<30;}
    else if(value&(1u<<25)){++bracket.clears;bracket.info&=~(1u<<25);}
    else if(value&(1u<<29)){++bracket.clears;bracket.info&=~(1u<<30);}
    return 0;
}
static int bracket_read32(void *c,uint32_t address,uint32_t *value)
{CHECK(c==&bracket && address==0x5192u*4u && value);*value=bracket.info;return 0;}
static void bracket_wait_us(void *c,uint32_t microseconds)
{CHECK(c==&bracket && microseconds==100u);++bracket.waits;}
static unsigned start_pending=0;
static uint64_t clock_us=0;
static uint64_t now(void *c){CHECK(c==&board);return clock_us;}
static int idle(void *c)
{
    CHECK(c==&board);clock_us+=1000;
    if(start_pending) {fencemem[1]=start_pending;start_pending=0;}
    return 0;
}
static NativeAdrenoGpuConfig config()
{
    NativeAdrenoGpuConfig c{};
    c.mmio={&regs,write32,read32,barrier,nullptr,nullptr};
    c.cache={&regs,publish,acquire};
    c.time={&regs,timeRead};
    c.clock={&board,now,idle};
    c.start_timeout_us=5000;
    c.ring=ringmem;c.ring_bytes=sizeof(ringmem);c.ring_iova=0x200000;
    c.fence=fencemem;c.fence_bytes=sizeof(fencemem);c.fence_iova=0x208000;
    c.sqe_iova=0x300000;c.pwrup_reglist_iova=0x400000;
    return c;
}
static void reset(void)
{
    board=Board{};regs=Registers{};
    std::memset(ringmem,0xee,sizeof(ringmem));std::memset(fencemem,0,sizeof(fencemem));
    start_pending=1;clock_us=0;
    tpeer=TimePeer{};bracket=BracketPeer{};
}
int main()
{
    /* Happy path: fixed order, real ring/CP/IRQ programming, ready. */
    {
        reset();NativeAdrenoGpu gpu;const NativeAdrenoGpuConfig c=config();
        CHECK(gpu.start(&ops,&c)==kIOReturnSuccess);
        CHECK(gpu.ready() && gpu.stepsCompleted()==NativeAdrenoGpuSteps);
        CHECK(gpu.startFence()==1 && !gpu.quiesced());
        CHECK(fencemem[1]==1); /* the CP init fence was observed */
        CHECK(board.order.size()==3 && !std::strcmp(board.order[0],"reserve") &&
            !std::strcmp(board.order[1],"gmu") && !std::strcmp(board.order[2],"smmu"));
        CHECK(gpu.ring() && gpu.interrupts() && gpu.timer());
        CHECK(regs.values[0x0800]==0x200000 && regs.values[0x0804]==0x208000);
        CHECK(regs.values[0x0802]==((12u)|(2u<<8)));
        CHECK((ringmem[2]>>16&0x7fu)==0x48 && ringmem[3]==0x14b);
        /* The enable set is the family's, but nothing services the line yet, so the driver
         * programs it as ZERO (NativeAdrenoGpu.cpp: "a mask nobody clears leaves the
         * level-triggered line high from the first IB onward"). This assertion used to
         * expect NativeAdrenoIrq::mask(), which is the A7XX set the driver deliberately
         * does not write here; it went unnoticed because this file was never built on the
         * host. The two families are pinned instead of the one value. */
        CHECK(regs.values[0x0830]==0x300000 && regs.values[0x0038]==0u);
        CHECK(NativeAdrenoIrq::mask()!=NativeAdrenoIrq::maskA6xx());
        CHECK(regs.values[0x0807]==17);
        CHECK(gpu.start(&ops,&c)==kIOReturnBusy);
        CHECK(gpu.stop()==kIOReturnSuccess && !gpu.ready());
        CHECK(board.quiesce_calls==1); /* only the explicit stop */
        CHECK(gpu.stop()==kIOReturnNotReady);
    }
    /* Each board step failure stops the sequence and quiesces exactly once. */
    {
        for(unsigned failure=1;failure<=3;++failure) {
            reset();board.fail_call=failure;
            NativeAdrenoGpu gpu;const NativeAdrenoGpuConfig c=config();
            CHECK(gpu.start(&ops,&c)==kIOReturnIOError);
            CHECK(gpu.failed() && !gpu.ready() && gpu.stepsCompleted()==failure-1);
            CHECK(board.quiesce_calls==(failure==1?0:1));
            CHECK(board.order.size()==(failure==1?1:failure+1));
            CHECK(!gpu.ring() && !gpu.interrupts() && gpu.stop()==kIOReturnNotReady);
            if(failure>1)CHECK(!std::strcmp(board.order.back(),"quiesce"));
            CHECK(regs.writes.empty());
        }
    }
    /* Real component failures quarantine and never retry. */
    {
        reset();board.fail_call=0;NativeAdrenoGpu gpu;NativeAdrenoGpuConfig c=config();
        c.ring_iova=0x201000; /* not ring-aligned */
        CHECK(gpu.start(&ops,&c)==kIOReturnBadArgument);
        CHECK(gpu.failed() && gpu.quiesced() && board.quiesce_calls==1);
        CHECK(!gpu.ready() && board.order.size()==4 && !std::strcmp(board.order[3],"quiesce"));
        const NativeAdrenoGpuConfig again=config();
        CHECK(gpu.start(&ops,&again)==kIOReturnBusy);
    }
    {
        reset();NativeAdrenoGpu gpu;NativeAdrenoGpuConfig c=config();
        c.sqe_iova=0x300001; /* CP init refuses an unaligned SQE base */
        CHECK(gpu.start(&ops,&c)==kIOReturnBadArgument);
        CHECK(gpu.failed() && gpu.quiesced() && board.order.size()==4);
        CHECK(regs.values[0x0800]==0x200000); /* ring was attached before failing */
    }
    {
        reset();board.quiesce_fail=1;NativeAdrenoGpu gpu;NativeAdrenoGpuConfig c=config();
        c.ring_bytes=4096; /* refused by the ring before CP start */
        CHECK(gpu.start(&ops,&c)==kIOReturnBadArgument);
        CHECK(gpu.failed() && !gpu.quiesced() && board.quiesce_calls==1);
        CHECK(!gpu.ready());
        CHECK(board.order.size()==4 && !std::strcmp(board.order[3],"quiesce"));
    }
    /* A CP start fence that never completes is a timeout, not readiness. */
    {
        reset();start_pending=0;board.fail_call=0;
        NativeAdrenoGpu gpu;const NativeAdrenoGpuConfig c=config();
        CHECK(gpu.start(&ops,&c)==kIOReturnTimeout);
        CHECK(gpu.failed() && gpu.quiesced() && board.quiesce_calls==1);
        CHECK(!gpu.ready() && gpu.startFence()==1); /* issued but never observed */
        CHECK(regs.values[0x0807]==17); /* ME_INIT was submitted */
    }
    /* Argument refusals precede reserve and never touch the board. */
    {
        reset();NativeAdrenoGpu gpu;const NativeAdrenoGpuConfig c=config();
        CHECK(gpu.start(nullptr,&c)==kIOReturnBadArgument);
        CHECK(gpu.start(&ops,nullptr)==kIOReturnBadArgument);
        NativeAdrenoGpuBoard broken=ops;broken.quiesce=nullptr;
        CHECK(gpu.start(&broken,&c)==kIOReturnBadArgument);
        NativeAdrenoGpuConfig bad=c;bad.cache.publish=nullptr;
        CHECK(gpu.start(&ops,&bad)==kIOReturnBadArgument);
        bad=c;bad.ring=nullptr;
        CHECK(gpu.start(&ops,&bad)==kIOReturnBadArgument);
        CHECK(board.calls==0 && board.quiesce_calls==0 && !gpu.failed());
        /* Validation failures do not consume the one attempt. */
        CHECK(gpu.start(&ops,&c)==kIOReturnSuccess && gpu.ready());
    }
    /* Optional timer absent, stop refuses while a submission is outstanding. */
    {
        reset();NativeAdrenoGpu gpu;NativeAdrenoGpuConfig c=config();c.time.read32=nullptr;
        CHECK(gpu.start(&ops,&c)==kIOReturnSuccess && gpu.timer()==nullptr);
        const uint32_t one=1;uint32_t fence=0;
        CHECK(gpu.ring()->submit(&one,1,&fence)==kIOReturnSuccess);
        CHECK(gpu.stop()==kIOReturnBusy);
        fencemem[1]=fence;
        CHECK(gpu.ring()->wait(fence,nullptr,0,nullptr)==NativeAdrenoRingFenceComplete);
        CHECK(gpu.stop()==kIOReturnSuccess);
    }
    /* The timer carries the GMU handle when one is configured: the bracket then runs on
     * every read, which is what a6xx_gmu_get_timestamp() does around its counter. */
    {
        reset();tpeer.low=0x9abcdef0u;tpeer.high=0x00000007u;
        NativeAdrenoGpu gpu;NativeAdrenoGpuConfig c=config();
        c.time={&tpeer,timeGmuRead32};
        c.gmu={&bracket,bracket_read32,bracket_write32,bracket_wait_us,1u};
        CHECK(gpu.start(&ops,&c)==kIOReturnSuccess && gpu.timer());
        uint64_t ticks=0;
        CHECK(gpu.timer()->read(&ticks)==kIOReturnSuccess);
        CHECK(ticks==UINT64_C(0x000000079abcdef0));
        CHECK(bracket.requests==1 && bracket.clears==1 && bracket.waits==0);
        CHECK(bracket.last==(1u<<25)); /* the clear, and the legacy bit at that */
        /* A GMU that never answers is a timeout and the counter is not read. The handle has
         * to be bound here too: without it there is no bracket to time out on, and the read
         * would succeed against a counter the domain never woke — the exact mistake the
         * bracket exists to prevent, made by the test that is supposed to catch it. */
        reset();bracket.never_ack=true;tpeer.low=0x9abcdef0u;tpeer.high=0x00000007u;
        NativeAdrenoGpu unanswered;
        NativeAdrenoGpuConfig u=config();
        u.time={&tpeer,timeGmuRead32};
        u.gmu={&bracket,bracket_read32,bracket_write32,bracket_wait_us,1u};
        CHECK(unanswered.start(&ops,&u)==kIOReturnSuccess && unanswered.timer());
        const unsigned before=tpeer.reads;
        CHECK(unanswered.timer()->read(&ticks)==kIOReturnTimeout);
        CHECK(tpeer.reads==before && bracket.clears==1 && bracket.waits==100);
    }
    /* Half a GMU handle is refused before the board is touched: a bracket the caller
     * believes is running but which cannot be sent is worse than none. */
    {
        reset();NativeAdrenoGpu gpu;const NativeAdrenoGpuConfig c=config();
        NativeAdrenoGpuConfig half=c;
        half.gmu={&bracket,bracket_read32,nullptr,nullptr,1u}; /* reads, cannot write */
        CHECK(gpu.start(&ops,&half)==kIOReturnBadArgument);
        CHECK(!gpu.failed() && board.calls==0 && bracket.requests==0);
        NativeAdrenoGpuConfig reader=c;
        reader.gmu={&bracket,bracket_read32,nullptr,nullptr,1u};
        reader.time.read32=nullptr; /* no counter at all: the handle is still half */
        CHECK(gpu.start(&ops,&reader)==kIOReturnBadArgument);
        /* A full handle with no counter window is not a refusal: the bracket only exists
         * to protect a read, and there is no read. */
        NativeAdrenoGpuConfig both=c;both.time.read32=nullptr;
        both.gmu={&bracket,bracket_read32,bracket_write32,bracket_wait_us,1u};
        CHECK(gpu.start(&ops,&both)==kIOReturnSuccess && gpu.timer()==nullptr);
        CHECK(bracket.requests==0); /* nothing read, so nothing requested */
    }
    std::printf("PASS: 1 full lifecycle start/stop, 3 board-step failures, 3 real component failures, 6 argument refusals and the GMU timestamp bracket (bound, unanswered, half-filled) over software GPU registers and fake board power\n");
}
