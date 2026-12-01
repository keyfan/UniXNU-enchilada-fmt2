/* SPDX-License-Identifier: MIT */
/* Real CP init sequence over a software CP register peer. No GPU start. */
#include "XnuMemoryFixture.h"
#include "NativeAdrenoCpInit.h"
#include <cstdio>
#include <cstring>
#include <vector>
#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
struct Peer {
    uint32_t regs[0x10000]{};
    std::vector<uint32_t> writes;
    unsigned publish=0,acquire=0,barriers=0,fail_write=0,fail_publish=0;
};
static Peer peer;
static uint32_t ringmem[8192],fencemem[1024];
static int write32(void *c,uint32_t reg,uint32_t v)
{
    CHECK(c==&peer && reg<0x10000);
    if(peer.writes.size()+1==peer.fail_write)return 1;
    peer.regs[reg]=v;peer.writes.push_back(reg);return 0;
}
static int read32(void *c,uint32_t reg,uint32_t *v)
{CHECK(c==&peer && v);*v=peer.regs[reg];return 0;}
static int barrier(void *c){CHECK(c==&peer);++peer.barriers;return 0;}
static int publish(void *c,const volatile uint32_t *w,size_t bytes)
{CHECK(c==&peer && w && (bytes==32768 || bytes==4096));++peer.publish;return peer.publish==peer.fail_publish;}
static int acquire(void *c,volatile uint32_t *w,size_t bytes)
{CHECK(c==&peer && w && bytes==4096);++peer.acquire;return 0;}
/* The GMU core window, addressed by BYTE offset: GPU_GMU_GX_SPTPRAC_CLOCK_CONTROL is dword 0x80, and the
 * adapter NativeAdrenoCpInitGmu takes a byte offset because the GMU window is not the GPU window. */
struct GmuPeer {
    uint32_t regs[0x10000]{};
    std::vector<size_t> writes;
    unsigned fail_write=0;
};
static GmuPeer gmu;
static int gmu_write32(void *c,size_t at,uint32_t v)
{
    CHECK(c==&gmu && at<sizeof(gmu.regs));
    if(gmu.writes.size()+1==gmu.fail_write)return 1;
    gmu.regs[at/4]=v;gmu.writes.push_back(at);return 0;
}
static int gmu_read32(void *c,size_t at,uint32_t *v)
{CHECK(c==&gmu && v && at<sizeof(gmu.regs));*v=gmu.regs[at/4];return 0;}
static NativeAdrenoRingIo io{&peer,write32,read32,barrier,nullptr,nullptr};
static NativeAdrenoRingCache cache{&peer,publish,acquire};
static NativeAdrenoRingClock clock_{&peer,nullptr,nullptr};
static void reset(void)
{
    peer=Peer{};
    gmu=GmuPeer{};
    std::memset(ringmem,0xee,sizeof(ringmem));std::memset(fencemem,0,sizeof(fencemem));
}
int main()
{
    /* Exact SQE base and CP_ME_INIT sequence through the ring. */
    {
        reset();NativeAdrenoRing ring;CHECK(ring.attach(&io,&cache,ringmem,sizeof(ringmem),0x100000,fencemem,sizeof(fencemem),0x108000)==kIOReturnSuccess);
        NativeAdrenoCpInit init;
        NativeAdrenoCpInitConfig config{0x200000,0x300000,0,0};
        uint32_t fence=0;
        CHECK(init.run(&io,&ring,&config,&fence)==kIOReturnSuccess && fence==1 && init.completed());
        bool paired=false;
        for(size_t i=0;i+1<peer.writes.size();++i)
            if(peer.writes[i]==0x0830 && peer.writes[i+1]==0x0831)paired=true;
        CHECK(paired && peer.regs[0x0830]==0x200000 && peer.regs[0x0831]==0);
        CHECK((ringmem[0]>>16&0x7fu)==0x17 && (ringmem[0]&0x3fffu)==1);
        CHECK(ringmem[1]==(1u<<27));
        CHECK((ringmem[2]>>16&0x7fu)==0x48 && (ringmem[2]&0x3fffu)==7);
        CHECK(ringmem[3]==NativeAdrenoCpInit::meInitMask() && ringmem[3]==0x14b);
        CHECK(ringmem[4]==3 && ringmem[5]==0x20000000 && ringmem[6]==2);
        CHECK(ringmem[7]==0x300000 && ringmem[8]==0 && ringmem[9]==(1u<<31));
        CHECK(peer.regs[0x0807]==17); /* ten init words plus the seven-word fence */
        /* The a7xx sequence leaves CP_SQE_CNTL to its own hw_init; only an a6xx start enables the SQE. */
        for(uint32_t reg:peer.writes)CHECK(reg!=0x0808);
        CHECK(init.run(&io,&ring,&config,&fence)==kIOReturnNotReady);
        fencemem[1]=1;
        CHECK(ring.wait(1,&clock_,1000,nullptr)==NativeAdrenoRingFenceComplete);
        CHECK(ring.detach()==kIOReturnSuccess);
    }
    /* Refusals precede MMIO and ring writes. */
    {
        reset();NativeAdrenoRing ring;CHECK(ring.attach(&io,&cache,ringmem,sizeof(ringmem),0x100000,fencemem,sizeof(fencemem),0x108000)==kIOReturnSuccess);
        NativeAdrenoCpInit init;uint32_t fence=0;
        const size_t attached_writes=peer.writes.size();
        NativeAdrenoCpInitConfig good{0x200000,0x300000,0,0},zero{0,0x300000,0,0},
            unaligned{0x200001,0x300000,0,0},high{1ull<<48,0x300000,0,0},list{0x200000,0x300002,0,0};
        CHECK(init.run(nullptr,&ring,&good,&fence)==kIOReturnBadArgument);
        CHECK(init.run(&io,nullptr,&good,&fence)==kIOReturnBadArgument);
        CHECK(init.run(&io,&ring,nullptr,&fence)==kIOReturnBadArgument);
        CHECK(init.run(&io,&ring,&good,nullptr)==kIOReturnBadArgument);
        CHECK(init.run(&io,&ring,&zero,&fence)==kIOReturnBadArgument);
        CHECK(init.run(&io,&ring,&unaligned,&fence)==kIOReturnBadArgument);
        CHECK(init.run(&io,&ring,&high,&fence)==kIOReturnBadArgument);
        CHECK(init.run(&io,&ring,&list,&fence)==kIOReturnBadArgument);
        CHECK(peer.writes.size()==attached_writes && peer.regs[0x0807]==0 && !init.completed());
        /* A failed SQE write poisons without submitting the ring. */
        peer.fail_write=peer.writes.size()+2; /* second SQE write */
        CHECK(init.run(&io,&ring,&good,&fence)==kIOReturnIOError && init.poisoned() && !fence);
        /* Seven successful writes, not eight: attach() makes six, the first half of CP_SQE_INSTR_BASE is the
         * seventh, and the eighth -- the second half -- is the one the fake refused, so it never reaches the
         * log. The register itself keeps its reset value, which is the other half of this assertion. */
        CHECK(peer.regs[0x0807]==0 && peer.writes.size()==7);
        CHECK(init.run(&io,&ring,&good,&fence)==kIOReturnNotReady);
        CHECK(ring.detach()==kIOReturnSuccess); /* no submission was committed */
    }
    /* A ring commit failure poisons the initializer instead of claiming start. */
    {
        reset();NativeAdrenoRing ring;CHECK(ring.attach(&io,&cache,ringmem,sizeof(ringmem),0x100000,fencemem,sizeof(fencemem),0x108000)==kIOReturnSuccess);
        NativeAdrenoCpInit init;NativeAdrenoCpInitConfig config{0x200000,0x300000,0,0};uint32_t fence=0;
        peer.fail_publish=peer.publish+1;   /* attach() publishes the fence page, so fail the ring commit's publish */
        CHECK(init.run(&io,&ring,&config,&fence)==kIOReturnIOError && init.poisoned());
        CHECK(ring.poisoned() && ring.detach()==kIOReturnBusy);
    }
    /* An A6xx core runs a6xx_cp_init(): one CP_ME_INIT of eight dwords, no CP_THREAD_CONTROL, no power-up register list. */
    {
        reset();NativeAdrenoRing ring;
        CHECK(ring.setGeneration(6)==kIOReturnSuccess);
        CHECK(ring.attach(&io,&cache,ringmem,sizeof(ringmem),0x100000,fencemem,sizeof(fencemem),0x108000)==kIOReturnSuccess);
        NativeAdrenoCpInit init;
        /* No list: a6xx_cp_init() reads none, so pwrup_reglist_iova is 0 and still accepted. */
        NativeAdrenoCpInitConfig config{0x200000,0,0,6};
        uint32_t fence=0;
        CHECK(init.run(&io,&ring,&config,&fence)==kIOReturnSuccess && fence==1 && init.completed());
        /* The ring's attach() programmed six registers first (CP_RB_BASE twice, CP_RB_CNTL, CP_RB_RPTR_ADDR
         * twice, CP_SCRATCH(2)); run() then writes CP_SQE_INSTR_BASE (0x0830/0x0831), enables the SQE
         * (CP_SQE_CNTL 0x0808 = 1) and only then submits the packet, as a6xx hw_init does. */
        CHECK(peer.writes.size()>=9 && peer.writes[6]==0x0830 && peer.writes[7]==0x0831);
        CHECK(peer.writes[8]==0x0808 && peer.regs[0x0808]==1);
        /* CP_ME_INIT (0x48) with eight dwords is 0x70480008; the words are Linux's 0x2f, 3, 0x20000000, then zeros. */
        /* Type7 header for opcode 0x48 with eight dwords: count 8, opcode in bits 22:16, and the odd-opcode bit 23
         * set because 0x48 is even, so 0x70c80008. */
        CHECK(ringmem[0]==0x70c80008u);
        CHECK(ringmem[1]==0x0000002fu);   /* Linux's mask: multiple hardware contexts, error detection */
        CHECK(ringmem[2]==0x00000003u);   /* three hardware contexts */
        CHECK(ringmem[3]==0x20000000u);   /* error detection, no header dump */
        CHECK(ringmem[4]==0u && ringmem[5]==0u && ringmem[6]==0u && ringmem[7]==0u && ringmem[8]==0u);
        /* No CP_THREAD_CONTROL (0x17) anywhere: an A6xx core has one thread. */
        for(unsigned i=0;i<16;++i)CHECK(!(ringmem[i]&0x70000000u) || ((ringmem[i]>>16)&0x7f)!=0x17u);
        /* The CP init submission is still outstanding, so detach refuses (kIOReturnBusy), as for any committed job. */
        CHECK(ring.detach()==kIOReturnBusy);
    }
    /* An A6xx core without a power-up list is accepted; a 7th generation one without it is refused. */
    {
        reset();NativeAdrenoRing ring;CHECK(ring.attach(&io,&cache,ringmem,sizeof(ringmem),0x100000,fencemem,sizeof(fencemem),0x108000)==kIOReturnSuccess);
        NativeAdrenoCpInit init;uint32_t fence=0;
        NativeAdrenoCpInitConfig no_list{0x200000,0,0,0};
        CHECK(init.run(&io,&ring,&no_list,&fence)==kIOReturnBadArgument);
        /* And a generation outside {0,6,7} is refused before any register is touched. */
        reset();NativeAdrenoRing ring2;CHECK(ring2.attach(&io,&cache,ringmem,sizeof(ringmem),0x100000,fencemem,sizeof(fencemem),0x108000)==kIOReturnSuccess);
        const size_t writes_before=peer.writes.size();
        NativeAdrenoCpInit init2;NativeAdrenoCpInitConfig bad{0x200000,0x300000,0,5};
        CHECK(init2.run(&io,&ring2,&bad,&fence)==kIOReturnBadArgument && peer.writes.size()==writes_before);
    }
    /* Leaving secure mode: a6xx_hw_init()'s SECVID_TRUST_CNTL = 0 arm, the one this port takes because it ships no zap
     * shader. The write is a single dword and every refusal precedes MMIO. */
    {
        reset();NativeAdrenoCpInit init;
        CHECK(init.trustNonSecure(&io)==kIOReturnSuccess);
        CHECK(peer.writes.size()==1 && peer.writes[0]==0x0f400 && peer.regs[0x0f400]==0);
        CHECK(init.trustNonSecure(nullptr)==kIOReturnBadArgument);
        NativeAdrenoRingIo no_write{&peer,nullptr,read32,barrier,nullptr,nullptr};
        CHECK(init.trustNonSecure(&no_write)==kIOReturnBadArgument);
        CHECK(peer.writes.size()==1);
        peer.fail_write=peer.writes.size()+1;
        CHECK(init.trustNonSecure(&io)==kIOReturnIOError && init.poisoned());
    }
    /* The a630 subset of hw_init()'s preamble (a6xx_gpu.c:1209-1343): the trusted range and the TSB are
     * zeroed, all twelve blocks take 64-bit addressing, UCHE's L2 bypass is turned off around the GMEM
     * window, and the chip's own defaults follow. The GBIF halt pair is absent because an a630 has no GBIF. */
    {
        reset();NativeAdrenoCpInit init;
        CHECK(init.preamble(&io,0x00100000u)==kIOReturnSuccess);
        /* The TSB and the trusted range: five dwords, all zero. */
        CHECK(peer.writes[0]==0x0f803 && peer.regs[0x0f803]==0);
        CHECK(peer.writes[1]==0x0f800 && peer.regs[0x0f800]==0);
        CHECK(peer.writes[2]==0x0f801 && peer.regs[0x0f801]==0);
        CHECK(peer.writes[3]==0x0f802 && peer.regs[0x0f802]==0);
        /* Twelve address-mode dwords, each 1: CP, VSC, GRAS, RB, PC, HLSQ, VFD, VPC, UCHE, SP, TPL1, TSB. */
        static const uint32_t addr_mode[12]={0x0842,0x0c01,0x8601,0x8e05,0x9e01,0xbe05,
            0xa601,0x9601,0x0e00,0xae01,0xb601,0x0f810};
        for(unsigned i=0;i<12;++i){
            CHECK(peer.writes[5+i]==addr_mode[i] && peer.regs[addr_mode[i]]==1);
        }
        /* The a630 takes VBIF's QoS register, not the GBIF one, and the GBIF halt pair is never written. */
        CHECK(peer.writes[17]==0x0010 && peer.regs[0x0010]==3);
        CHECK(peer.writes[18]==0x302a && peer.regs[0x302a]==9);
        for(uint32_t reg:peer.writes)CHECK(reg!=0x3c45 && reg!=0x0016);
        CHECK(peer.writes[19]==0x050b && peer.regs[0x050b]==0xffffffffu);
        /* UCHE: L2 bypass off, so the three 64-bit ranges are the ones below the GMEM window. */
        CHECK(peer.writes[20]==0x0e05 && peer.regs[0x0e05]==0xffffffc0u);
        CHECK(peer.writes[21]==0x0e06 && peer.regs[0x0e06]==0x0001ffffu);
        CHECK(peer.writes[22]==0x0e09 && peer.regs[0x0e09]==0xfffff000u);
        CHECK(peer.writes[23]==0x0e0a && peer.regs[0x0e0a]==0x0001ffffu);
        CHECK(peer.writes[24]==0x0e07 && peer.regs[0x0e07]==0xfffff000u);
        CHECK(peer.writes[25]==0x0e08 && peer.regs[0x0e08]==0x0001ffffu);
        /* The GMEM window [0x100000, 0x100000 + gmem - 1]: 1 MiB of GMEM on an a630, so 0x1fffff. */
        CHECK(peer.writes[26]==0x0e0b && peer.regs[0x0e0b]==0x00100000u && peer.regs[0x0e0c]==0);
        CHECK(peer.writes[28]==0x0e0d && peer.regs[0x0e0d]==0x001fffffu && peer.regs[0x0e0e]==0);
        CHECK(peer.regs[0x0e18]==0x804 && peer.regs[0x0e17]==0x4);
        /* The a630 arm of the ROQ and PC_DBG_ECO_CNTL choices, then the mem pool and the AHB default. */
        CHECK(peer.regs[0x08c2]==0x010000c0u && peer.regs[0x08c1]==0x8040362cu);
        CHECK(peer.regs[0x08c3]==128 && peer.regs[0x9e00]==0x00180000u && peer.regs[0x098d]==1);
        CHECK(peer.regs[0x0500]==1 && peer.regs[0x001f]==0x401fffffu && peer.regs[0x0e19]==1);
        /* The window follows gmem: 2 MiB moves the top to 0x2fffff. */
        reset();
        CHECK(init.preamble(&io,0x00200000u)==kIOReturnSuccess && peer.regs[0x0e0d]==0x002fffffu);
        /* Refusals precede MMIO. */
        reset();
        CHECK(init.preamble(nullptr,0x100000)==kIOReturnBadArgument);
        NativeAdrenoRingIo no_write{&peer,nullptr,read32,barrier,nullptr,nullptr};
        CHECK(init.preamble(&no_write,0x100000)==kIOReturnBadArgument);
        CHECK(init.preamble(&io,0)==kIOReturnBadArgument);
        CHECK(peer.writes.empty());
        peer.fail_write=peer.writes.size()+7;
        CHECK(init.preamble(&io,0x100000)==kIOReturnIOError && init.poisoned() && peer.writes.size()==6);
    }
    /* a6xx_set_cp_protect() (a6xx_gpu.c:900-945): CP_PROTECT_CNTL carries ACCESS_PROT_EN,
     * ACCESS_FAULT_ON_VIOL_EN and LAST_SPAN_INF_RANGE, then the thirty-two encoded a630 ranges follow in
     * order, and the open-ended last range is written into slot 31 by hand rather than by the loop. */
    {
        reset();NativeAdrenoCpInit init;
        CHECK(init.protect(&io)==kIOReturnSuccess);
        CHECK(peer.writes.size()==33);
        CHECK(peer.writes[0]==0x084f && peer.regs[0x084f]==0xbu);
        static const uint32_t ranges[32]={
            0x13fc0000u,0x00140501u,0x0bd0050bu,0x8000050eu,0x80000510u,0x80000534u,
            0x82080800u,0x802008a0u,0x809008abu,0x02b808deu,0x81340900u,0x89c8098du,
            0x80040e00u,0x80300e03u,0x830c3c00u,0x7ffc3cc4u,0x873c8630u,0x80008e00u,
            0x80008e08u,0x807c8e50u,0x876c9624u,0x80049e70u,0x861c9e78u,0x873ca630u,
            0x8000ae02u,0x8cbcae50u,0x8000b604u,0x8004be02u,0xdf7cbe20u,0xaffcf000u,
            0x7ffcfc00u,0x80011c00u};
        for(uint32_t slot=0;slot<32;++slot){
            CHECK(peer.writes[1+slot]==0x0850+slot && peer.regs[0x0850+slot]==ranges[slot]);
        }
        /* The last span's length field is zero and it runs to the end of the space, which is why it must
         * be the entry in the last slot: 0x80011c00 encodes base 0x11c00 with no length. The length field is
         * bits 18..31, so it shares bit 31 with the NORDWR flag; that bit has to come off before the length is
         * read, or every no-read-write entry would look as if it carried a length of 0x2000. */
        CHECK((ranges[31]&0x3ffffu)==0x11c00u && (((ranges[31]&0x7fffffffu)>>18)&0x3fffu)==0);
        /* Refusals precede MMIO. */
        reset();
        CHECK(init.protect(nullptr)==kIOReturnBadArgument);
        NativeAdrenoRingIo no_write{&peer,nullptr,read32,barrier,nullptr,nullptr};
        CHECK(init.protect(&no_write)==kIOReturnBadArgument && peer.writes.empty());
        peer.fail_write=peer.writes.size()+1;
        CHECK(init.protect(&io)==kIOReturnIOError && init.poisoned() && peer.writes.empty());
    }
    /* a6xx_set_ubwc_config() (a6xx_gpu.c:947-1021) for an a630: every arm that changes a parameter belongs to
     * another family, so the four registers get hbb_lo = 2 and nothing else. Three of them carry it at bit 1,
     * UCHE at bit 21 -- the a650 family would have written 0x1e, 0x16, 0x3e and 0x400000 here. */
    {
        reset();NativeAdrenoCpInit init;
        CHECK(init.ubwc(&io)==kIOReturnSuccess);
        CHECK(peer.writes.size()==4);
        CHECK(peer.writes[0]==0x8e08 && peer.regs[0x8e08]==0x4);
        CHECK(peer.writes[1]==0xb604 && peer.regs[0xb604]==0x4);
        CHECK(peer.writes[2]==0xae02 && peer.regs[0xae02]==0x4);
        CHECK(peer.writes[3]==0x0e01 && peer.regs[0x0e01]==0x400000);
        /* Refusals precede MMIO. */
        reset();
        CHECK(init.ubwc(nullptr)==kIOReturnBadArgument);
        NativeAdrenoRingIo no_write{&peer,nullptr,read32,barrier,nullptr,nullptr};
        CHECK(init.ubwc(&no_write)==kIOReturnBadArgument && peer.writes.empty());
        peer.fail_write=peer.writes.size()+2;
        CHECK(init.ubwc(&io)==kIOReturnIOError && init.poisoned() && peer.writes.size()==1);
    }
    /* a6xx_set_hwcg(gpu, true) (a6xx_gpu.c:698-735) for an a630: 105 registers, the SP clock dropped and raised
     * around them through the GMU core window, and RBBM_CLOCK_CNTL = 0x8aa8aa02 last. The table is the a630's,
     * not the generic a6xx_hwcg[]: the generic one carries four GPU_GMU_AO_GMU_CGC_* writes this core does not
     * have and a different RBBM_CLOCK_CNTL_RAC. */
    {
        reset();NativeAdrenoCpInit init;
        NativeAdrenoCpInitGmu gmu_io{&gmu,gmu_read32,gmu_write32};
        CHECK(init.hwcg(&io,&gmu_io)==kIOReturnSuccess);
        CHECK(peer.writes.size()==106);          /* 105 table rows + RBBM_CLOCK_CNTL */
        CHECK(gmu.writes.size()==2);             /* drop, then raise */
        CHECK(gmu.writes[0]==0x200 && (gmu.regs[0x80]&1u)==1);
        CHECK(gmu.writes[1]==0x200 && (gmu.regs[0x80]&1u)==1);
        /* Both writes land on the same dword and both END with the clock raised: hwcg() drops SPTPRAC's
         * clock before the table and raises it after, so the register's final value is the raised one. The
         * order is what the two identical addresses record; the bit itself cannot tell them apart. */
        static const struct {uint32_t offset,value;} table[105]= {
            {0x00b0,0x22222222u},
            {0x00b1,0x22222222u},
            {0x00b2,0x22222222u},
            {0x00b3,0x22222222u},
            {0x00b4,0x02022220u},
            {0x00b5,0x02022220u},
            {0x00b6,0x02022220u},
            {0x00b7,0x02022220u},
            {0x00b8,0x00000080u},
            {0x00b9,0x00000080u},
            {0x00ba,0x00000080u},
            {0x00bb,0x00000080u},
            {0x00bc,0x0000f3cfu},
            {0x00bd,0x0000f3cfu},
            {0x00be,0x0000f3cfu},
            {0x00bf,0x0000f3cfu},
            {0x00c0,0x02222222u},
            {0x00c1,0x02222222u},
            {0x00c2,0x02222222u},
            {0x00c3,0x02222222u},
            {0x00c4,0x22222222u},
            {0x00c5,0x22222222u},
            {0x00c6,0x22222222u},
            {0x00c7,0x22222222u},
            {0x00c8,0x22222222u},
            {0x00c9,0x22222222u},
            {0x00ca,0x22222222u},
            {0x00cb,0x22222222u},
            {0x00cc,0x00022222u},
            {0x00cd,0x00022222u},
            {0x00ce,0x00022222u},
            {0x00cf,0x00022222u},
            {0x00e0,0x77777777u},
            {0x00e1,0x77777777u},
            {0x00e2,0x77777777u},
            {0x00e3,0x77777777u},
            {0x00e4,0x77777777u},
            {0x00e5,0x77777777u},
            {0x00e6,0x77777777u},
            {0x00e7,0x77777777u},
            {0x00e8,0x77777777u},
            {0x00e9,0x77777777u},
            {0x00ea,0x77777777u},
            {0x00eb,0x77777777u},
            {0x00ec,0x00077777u},
            {0x00ed,0x00077777u},
            {0x00ee,0x00077777u},
            {0x00ef,0x00077777u},
            {0x00d0,0x11111111u},
            {0x00d1,0x11111111u},
            {0x00d2,0x11111111u},
            {0x00d3,0x11111111u},
            {0x00d4,0x11111111u},
            {0x00d5,0x11111111u},
            {0x00d6,0x11111111u},
            {0x00d7,0x11111111u},
            {0x00d8,0x11111111u},
            {0x00d9,0x11111111u},
            {0x00da,0x11111111u},
            {0x00db,0x11111111u},
            {0x00dc,0x00011111u},
            {0x00dd,0x00011111u},
            {0x00de,0x00011111u},
            {0x00df,0x00011111u},
            {0x010b,0x22222222u},
            {0x010c,0x22222222u},
            {0x010d,0x22222222u},
            {0x010e,0x00222222u},
            {0x0110,0x00000004u},
            {0x010f,0x00000002u},
            {0x00f0,0x22222222u},
            {0x00f1,0x22222222u},
            {0x00f2,0x22222222u},
            {0x00f3,0x22222222u},
            {0x00f4,0x00002222u},
            {0x00f5,0x00002222u},
            {0x00f6,0x00002222u},
            {0x00f7,0x00002222u},
            {0x00f8,0x00002220u},
            {0x00f9,0x00002220u},
            {0x00fa,0x00002220u},
            {0x00fb,0x00002220u},
            {0x0100,0x00040f00u},
            {0x0101,0x00040f00u},
            {0x0102,0x00040f00u},
            {0x0103,0x00040f00u},
            {0x0104,0x05022022u},
            {0x0105,0x00005555u},
            {0x0106,0x00000011u},
            {0x0107,0x00445044u},
            {0x0108,0x04222222u},
            {0x0114,0x00222222u},
            {0x0111,0x00002222u},
            {0x010a,0x00000000u},
            {0x0116,0x04104004u},
            {0x0113,0x00000000u},
            {0x011c,0x00000000u},
            {0x0109,0x00004000u},
            {0x0115,0x00000200u},
            {0x0112,0x00002222u},
            {0x0117,0x00000002u},
            {0x011b,0x00002222u},
            {0x0118,0x00000222u},
            {0x0119,0x00000111u},
            {0x011a,0x00000555u},
        };
        for(uint32_t row=0;row<105;++row){
            CHECK(peer.writes[row]==table[row].offset);
            CHECK(peer.regs[table[row].offset]==table[row].value);
        }
        CHECK(peer.writes[105]==0xae && peer.regs[0xae]==0x8aa8aa02u);
        /* A second call finds the gates already on and writes nothing at all -- Linux returns at :720. */
        reset();
        peer.regs[0xae]=0x8aa8aa02u;
        CHECK(init.hwcg(&io,&gmu_io)==kIOReturnSuccess);
        CHECK(peer.writes.empty() && gmu.writes.empty());
        /* Refusals precede MMIO, including a missing GMU window: skipping the drop would program 105 registers
         * with the SP clock still running. */
        reset();
        CHECK(init.hwcg(nullptr,&gmu_io)==kIOReturnBadArgument);
        NativeAdrenoRingIo no_read{&peer,write32,nullptr,barrier,nullptr,nullptr};
        CHECK(init.hwcg(&no_read,&gmu_io)==kIOReturnBadArgument);
        CHECK(init.hwcg(&io,nullptr)==kIOReturnBadArgument);
        NativeAdrenoCpInitGmu no_gmu{&gmu,nullptr,nullptr};
        CHECK(init.hwcg(&io,&no_gmu)==kIOReturnBadArgument);
        CHECK(peer.writes.empty() && gmu.writes.empty());
        /* The GMU window failing on the DROP stops the sequence before a single table write: skipping it would
         * program 105 registers with the SP clock still running. */
        peer.fail_write=0;gmu.fail_write=1;
        CHECK(init.hwcg(&io,&gmu_io)==kIOReturnIOError && init.poisoned());
        CHECK(peer.writes.empty() && gmu.writes.empty());
        /* The window failing on the RAISE is the opposite case, and it is worth its own assertion: hwcg()
         * writes the whole table before it raises the clock again, so by then the 105 registers are already
         * programmed and only the last GMU write is missing. A reader who assumes the two failures behave the
         * same way would be wrong in the direction that matters -- the second one leaves the gates programmed. */
        reset();peer.fail_write=0;gmu.fail_write=2;
        CHECK(init.hwcg(&io,&gmu_io)==kIOReturnIOError && init.poisoned());
        CHECK(peer.writes.size()==105 && gmu.writes.size()==1 && (gmu.regs[0x80]&1u)==0);
    }
    /* hw_init()'s counter writes (a6xx_gpu.c:1330-1331, 1358-1363): CP0 counts every cycle and the GMU's CX
     * power counter 0 is pointed at the busy mask and enabled. The three GMU registers are dwords in the GMU
     * core window, so the peer sees byte offsets: 0x930e * 4, 0x5041 * 4 and 0x5040 * 4. The select register
     * is a read-modify-write with an 0xff mask, so the high bits survive. */
    {
        reset();NativeAdrenoCpInit init;
        NativeAdrenoCpInitGmu gmu_io{&gmu,gmu_read32,gmu_write32};
        gmu.regs[0x5041]=0x0000ff00u;
        CHECK(init.counters(&io,&gmu_io)==kIOReturnSuccess);
        CHECK(peer.writes.size()==1);
        CHECK(peer.writes[0]==0x08d0 && peer.regs[0x08d0]==0);
        CHECK(gmu.writes.size()==3);
        CHECK(gmu.writes[0]==0x24c38 && gmu.regs[0x930e]==0xff000000u);
        CHECK(gmu.writes[1]==0x14104 && gmu.regs[0x5041]==0x0000ff20u);
        CHECK(gmu.writes[2]==0x14100 && gmu.regs[0x5040]==1u);
        /* Refusals precede MMIO, including a missing GMU window: the trio is GMU-window state. */
        reset();
        CHECK(init.counters(nullptr,&gmu_io)==kIOReturnBadArgument);
        NativeAdrenoRingIo no_write{&peer,nullptr,read32,barrier,nullptr,nullptr};
        CHECK(init.counters(&no_write,&gmu_io)==kIOReturnBadArgument);
        CHECK(init.counters(&io,nullptr)==kIOReturnBadArgument);
        NativeAdrenoCpInitGmu no_gmu{&gmu,nullptr,nullptr};
        CHECK(init.counters(&io,&no_gmu)==kIOReturnBadArgument);
        CHECK(peer.writes.empty() && gmu.writes.empty());
        /* The GMU window failing on the second access stops before the select and the enable. */
        reset();gmu.fail_write=2;
        CHECK(init.counters(&io,&gmu_io)==kIOReturnIOError && init.poisoned());
        CHECK(peer.writes.size()==1 && gmu.writes.size()==1);
    }
    std::printf("PASS: 1 exact CP_ME_INIT sequence with SQE base, 8 pre-MMIO refusals, 1 SQE write failure and 1 ring commit failure over a software CP register peer\n");
    std::printf("PASS: A6xx CP init sends one 8-dword CP_ME_INIT with no thread control and no power-up list\n");
    std::printf("PASS: the SECVID_TRUST_CNTL write that leaves secure mode hits 0x0f400 exactly once and refuses without MMIO\n");
    std::printf("PASS: the a630 hw_init preamble zeroes the trusted range, turns on 64-bit addressing for twelve blocks and skips the GBIF halt an a630 does not have\n");
    std::printf("PASS: a6xx_set_cp_protect's control word and all thirty-two a630 ranges land in CP_PROTECT in order, with the open-ended span in the last slot\n");
    std::printf("PASS: a6xx_set_ubwc_config leaves an a630 at hbb_lo 2, so RB, TPL1 and SP take 0x4 and UCHE takes 0x400000\n");
    std::printf("PASS: a6xx_set_hwcg programs the a630's 105 clock-gating registers between a SP-clock drop and raise on the GMU window and leaves them alone when the gates are already on\n");
    std::printf("PASS: hw_init()'s counters select CP0's always-count and enable the GMU's CX busy counter through the GMU window\n");
}
