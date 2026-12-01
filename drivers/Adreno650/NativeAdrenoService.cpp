/* SPDX-License-Identifier: MIT */
/* IOKit surface for the native Adreno backend. This file is compiled against
 * the real source-kernel headers; it does not run on any host. start() parses
 * the provider's device-tree reg windows through NativeAdrenoBoard, maps the GPU
 * and CX windows, binds the five GMU windows, runs the GMU cold start and the
 * HFI startup handshake, powers the GX rail, brings up the ring, the SQE and the
 * CP, and publishes only when all of that succeeded; on any failure it refuses
 * to publish rather than expose a device that cannot execute, and the failure
 * line names the cold start's phase and both fatal words in the bits' own names.
 * No IOKit personality matches this service (see configs/enchilada_defconfig):
 * the board probe is the only caller. newUserClient and the external method
 * table are present because they are fixed by the core ABI; no client can be
 * created while the GPU is not ready. clientMemoryForType has no descriptor to
 * return until a client owns a leased BO, so it refuses. */
#include <IOKit/IODeviceMemory.h>
#include <string.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include "NativeAdrenoBoard.h"
#include "NativeAdrenoCompatible.h"
#include "NativeAdrenoFirmware.h"
#include "NativeAdrenoGmuConfig.h"
#include "NativeAdrenoGmuFault.h"
#include "NativeAdrenoGmuContext.h"
#include "NativeAdrenoGmuPlatform.h"
#include "NativeAdrenoGmuService.h"
#include "NativeAdrenoSmmuContext.h"
#include "NativeAdrenoIrq.h"
#include "NativeAdrenoKernelTime.h"
#include "NativeAdrenoCpInit.h"
#include "NativeAdrenoPwrup.h"
#include "NativeAdrenoRing.h"
#include "ShengGmuCommandDb.h"
#include "Sdm845GmuSmmu.h"
#include "Sdm845GpuAttach.h"
#include "ShengGmuClock.h"
#include "ShengGmuClockSource.h"
#include "ShengGmuPower.h"
#include "ShengGmuGeneration.h"
#include "NativeAdrenoGpuContext.h"
#include "NativeAdrenoSmmuService.h"
#include <pexpert/pexpert.h>
#if __has_include("ShengGmuSource.h")
#include "ShengGmuSource.h"
#define NATIVE_ADRENO_HAVE_GMU_RULES 1
#endif
#if __has_include("ShengGmuVotesSource.h")
#include "ShengGmuVotesSource.h"
#define NATIVE_ADRENO_HAVE_GMU_VOTES 1
#endif
#if __has_include("ShengGmuCommandDbSource.h")
#include "ShengGmuCommandDbSource.h"
#define NATIVE_ADRENO_HAVE_COMMAND_DB 1
#endif
extern "C" const uint8_t native_adreno_firmware_image[] __attribute__((weak));
extern "C" const uint64_t native_adreno_firmware_image_size __attribute__((weak));
extern "C" const uint8_t native_adreno_sqe_firmware_image[] __attribute__((weak));
extern "C" const uint64_t native_adreno_sqe_firmware_image_size __attribute__((weak));
#include "NativeAdrenoUserClient.h"
/* Physical address of the fence page (the CP writes its timestamps there): the board log reads it from DRAM and through the CPU cache. */
extern "C" {volatile uint64_t native_adreno_fence_phys=0;}
extern "C" volatile uint32_t native_adreno_diag;   /* NativeAdrenoSubmit.cpp */

class NativeAdrenoGpuClient;
static IOUserClient *createGpuClient(task_t,void *,UInt32,OSDictionary *,NativeAdrenoUserClient *);

struct NativeAdrenoGpuWindow {
    volatile uint8_t *base;
    size_t bytes;
};
class NativeAdrenoGpuService : public IOService {
    OSDeclareDefaultStructors(NativeAdrenoGpuService)
    OSSharedPtr<IOMemoryMap> maps_[2];
    NativeAdrenoGmuContext gmu_ctx_;
    NativeAdrenoGmuPlatform gmu_platform_;
    ShengGmuIo gmu_io_{};
    ShengGmuDevice gmu_device_{};
    ShengGmuStartupResult gmu_startup_{};
    /* What the GX power-on learned, kept so the first submission and a later diagnostic can see the level
     * the rail came up at and the two SPTPRAC words around it. */
    Sdm845GmuGxResult gx_result_{};
    unsigned gx_perf_index_=0;
    NativeAdrenoFirmwareView firmware_{};
    /* The two clock windows, mapped for the life of the service: ShengGmuClockPowerUp runs against
     * them and every halt poll in the board modules goes through their accessors. */
    OSSharedPtr<IOMemoryMap> clock_maps_[2];
    ShengGmuClockWindow clock_windows_[2]{};
    bool clock_ready_=false;
    /* The GMU node's own iommus, read once from the device tree: the tree names the stream the firmware's
     * traffic carries (iommus = <&adreno_smmu 5>), so the bring-up below does not ask the payload to repeat
     * it. tree_sid_valid_ stays false when the property is missing or unusable, and then only a boot
     * argument can supply the stream. */
    uint16_t tree_sid_=0;
    bool tree_sid_valid_=false;
    bool gmu_io_bound_=false,firmware_valid_=false,ready_=false;
    /* Set only once a separate GPU-stream context exists; until then the CP path below is refused. */
    bool gpu_context_ready_=false;
    NativeAdrenoMemory ring_mem_,fence_mem_,sqe_mem_,pwrup_mem_;
    NativeAdrenoRing ring_;
    uint64_t ring_map_=0,fence_map_=0,sqe_map_=0,pwrup_map_=0;
    NativeAdrenoIrq irq_;
    NativeAdrenoSubmit *execbuf_=nullptr;
    NativeAdrenoUserClient *core_=nullptr;
    bool core_ready_=false;
    struct RingCache {NativeAdrenoMemory *ring;NativeAdrenoMemory *fence;};
    RingCache ring_cache_{};
    NativeAdrenoGpuWindow ring_window_{};   /* the ring keeps a pointer to it: it must outlive start() */
    static int gpu_read32(void *,uint32_t,uint32_t *);
    static int gmu_fence_status(void *,int clear,uint32_t *status);
    static int gpu_write32(void *,uint32_t,uint32_t);
    static int gpu_barrier(void *);
    static int ring_publish(void *,const volatile uint32_t *,size_t);
    static int fence_acquire(void *,volatile uint32_t *,size_t);
    static uint64_t ring_now(void *);
public:
    IOService *probe(IOService *provider,SInt32 *score) APPLE_KEXT_OVERRIDE;
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    IOReturn newUserClient(task_t owningTask,void *securityID,UInt32 type,
        OSDictionary *properties,IOUserClient **handler) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(NativeAdrenoGpuService,IOService)

static bool advertisesAdreno(IOService *provider)
{
    return adrenoCompatibleIs(provider,"qcom,adreno-630.2") ||
        adrenoCompatibleIs(provider,"qcom,adreno");
}
struct NativeAdrenoSmmuWindow {
    volatile uint8_t *base;
    size_t bytes;
};
static int smmu_read32(void *cookie,size_t at,uint32_t *value)
{
    NativeAdrenoSmmuWindow *window=static_cast<NativeAdrenoSmmuWindow *>(cookie);
    if(!window || !value || !window->base || (at&3) || at+4>window->bytes)return 1;
    *value=*reinterpret_cast<volatile uint32_t *>(window->base+at);
    return 0;
}
static int smmu_read64(void *cookie,size_t at,uint64_t *value)
{
    NativeAdrenoSmmuWindow *window=static_cast<NativeAdrenoSmmuWindow *>(cookie);
    if(!window || !value || !window->base || (at&7) || at+8>window->bytes)return 1;
    *value=*reinterpret_cast<volatile uint64_t *>(window->base+at);
    return 0;
}
static int smmu_write32(void *cookie,size_t at,uint32_t value)
{
    NativeAdrenoSmmuWindow *window=static_cast<NativeAdrenoSmmuWindow *>(cookie);
    if(!window || !window->base || (at&3) || at+4>window->bytes)return 1;
    *reinterpret_cast<volatile uint32_t *>(window->base+at)=value;
    return 0;
}
static int smmu_write64(void *cookie,size_t at,uint64_t value)
{
    NativeAdrenoSmmuWindow *window=static_cast<NativeAdrenoSmmuWindow *>(cookie);
    if(!window || !window->base || (at&7) || at+8>window->bytes)return 1;
    *reinterpret_cast<volatile uint64_t *>(window->base+at)=value;
    return 0;
}
static int smmu_barrier(void *cookie)
{
    if(!cookie)return 1;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return 0;
}
int NativeAdrenoGpuService::gpu_read32(void *cookie,uint32_t reg,uint32_t *value)
{
    NativeAdrenoGpuWindow *window=static_cast<NativeAdrenoGpuWindow *>(cookie);
    const size_t at=size_t(reg)*4;
    if(!window || !value || !window->base || at+4>window->bytes)return 1;
    *value=*reinterpret_cast<volatile uint32_t *>(window->base+at);
    return 0;
}
int NativeAdrenoGpuService::gpu_write32(void *cookie,uint32_t reg,uint32_t value)
{
    NativeAdrenoGpuWindow *window=static_cast<NativeAdrenoGpuWindow *>(cookie);
    const size_t at=size_t(reg)*4;
    if(!window || !window->base || at+4>window->bytes)return 1;
    *reinterpret_cast<volatile uint32_t *>(window->base+at)=value;
    return 0;
}
/* GMU_AHB_FENCE_STATUS (0x23b13) and GMU_AHB_FENCE_STATUS_CLR (0x23b14) in the GMU core window, whose byte offset is the GPU word
 * offset times 4 minus SHENG_GMU_CORE_GPU_DELTA (0x6a000). */
int NativeAdrenoGpuService::gmu_fence_status(void *cookie,int clear,uint32_t *status)
{
    const ShengGmuIo *io=static_cast<const ShengGmuIo *>(cookie);
    if(!io || !io->read32 || !status)return 1;
    if(clear)return io->write32(io->cookie,ShengGmuCore,0x23b14u*4u-0x6a000u,0x7u);
    return io->read32(io->cookie,ShengGmuCore,0x23b13u*4u-0x6a000u,status);
}
int NativeAdrenoGpuService::gpu_barrier(void *cookie)
{
    if(!cookie)return 1;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return 0;
}
int NativeAdrenoGpuService::ring_publish(void *cookie,const volatile uint32_t *words,size_t bytes)
{
    NativeAdrenoGpuService::RingCache *cache=static_cast<RingCache *>(cookie);
    return cache && cache->ring && cache->ring->publishForDevice(0,bytes,false)==kIOReturnSuccess?0:1;
}
int NativeAdrenoGpuService::fence_acquire(void *cookie,volatile uint32_t *words,size_t bytes)
{
    NativeAdrenoGpuService::RingCache *cache=static_cast<RingCache *>(cookie);
    return cache && cache->fence && cache->fence->acquireDeviceWrites(0,bytes)==kIOReturnSuccess?0:1;
}
uint64_t NativeAdrenoGpuService::ring_now(void *)
{
    uint64_t microseconds=0;
    NativeAdrenoKernelTime::now_us(nullptr,&microseconds);
    return microseconds;
}
extern "C" uint64_t (*native_adreno_vm_now_us)(void);
static uint64_t vm_clock_us(void) {uint64_t microseconds=0;NativeAdrenoKernelTime::now_us(nullptr,&microseconds);return microseconds;}
IOService *NativeAdrenoGpuService::probe(IOService *provider,SInt32 *score)
{
    native_adreno_vm_now_us=vm_clock_us;
    if(!advertisesAdreno(provider))return nullptr;
    if(score)*score=1000;
    return this;
}
bool NativeAdrenoGpuService::start(IOService *provider)
{
    if(!IOService::start(provider))return false;
    OSData *reg=OSDynamicCast(OSData,provider->getProperty("reg"));
    OSData *address=OSDynamicCast(OSData,provider->getProperty("#address-cells"));
    OSData *size=OSDynamicCast(OSData,provider->getProperty("#size-cells"));
    NativeAdrenoWindow windows[NativeAdrenoMaxWindows]{};
    size_t count=0;
    uint32_t address_cells=2,size_cells=2;
    if(address && address->getLength()>=4)
        address_cells=*static_cast<const uint32_t *>(address->getBytesNoCopy());
    if(size && size->getLength()>=4)
        size_cells=*static_cast<const uint32_t *>(size->getBytesNoCopy());
    if(!reg || NativeAdrenoBoard::parseReg(
        static_cast<const uint8_t *>(reg->getBytesNoCopy()),reg->getLength(),
        address_cells,size_cells,windows,NativeAdrenoMaxWindows,&count)!=kIOReturnSuccess) {
        IOLog("NativeAdreno: provider reg windows are not usable\n");
        IOService::stop(provider);
        return false;
    }
    if(count<2) {
        IOLog("NativeAdreno: GPU node needs the register and CX windows\n");
        IOService::stop(provider);
        return false;
    }
    for(unsigned index=0;index<2;++index) {
        IODeviceMemory *memory=getDeviceMemoryWithIndex(index);
        if(!memory) {
            IOLog("NativeAdreno: provider window %u has no device memory\n",index);
            stop(provider);
            return false;
        }
        maps_[index]=OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere|kIOMapInhibitCache),
            OSNoRetain);
        if(!maps_[index]) {
            IOLog("NativeAdreno: GPU window %u did not map\n",index);
            stop(provider);
            return false;
        }
    }
    IOLog("NativeAdreno: %lu windows, GPU window at 0x%llx/0x%llx mapped\n",
        static_cast<unsigned long>(count),
        static_cast<unsigned long long>(windows[0].base),
        static_cast<unsigned long long>(windows[0].bytes));
    /* The GMU node publishes its bases so no DT phandle resolution is needed.
     * Discovery does not imply readiness: bring-up still needs board power,
     * firmware and the SMMU context before any register may be touched. */
    OSDictionary *matching=IOService::serviceMatching("NativeAdrenoGmuService");
    IOService *gmu=matching?IOService::copyMatchingService(matching):nullptr;
    if(matching)matching->release();
    if(gmu) {
        NativeAdrenoGmuService *node=OSDynamicCast(NativeAdrenoGmuService,gmu);
        const unsigned published=node?static_cast<unsigned>(node->windowCount()):0;
        IOLog("NativeAdreno: GMU node present with %u windows\n",published);
        if(node && published>=3) {
            /* The node's reg entries are `gmu`, `gmu_pdc` and `gmu_pdc_seq` (dts/sdm845.dtsi,
             * reg-names), i.e. the core window, the PDC block and the PDC sequencer block. The
             * RSC is NOT a fourth entry: it is the tail of the core window from +0x23000, which
             * is how a6xx_gmu.c derives it when the tree has no `rscc` resource (a6xx_gmu.c:1668).
             * Copying index 0/1/2 into Core/Rscc/Pdc put the PDC block in the RSCC slot and the
             * sequencer in the PDC slot, so every RSC write landed in the wrong block. */
            NativeAdrenoGmuWindow gmu_windows[ShengGmuWindows]{};
            gmu_windows[ShengGmuCore].base=node->windowAddress(0);
            gmu_windows[ShengGmuCore].bytes=static_cast<size_t>(node->windowBytes(0));
            gmu_windows[ShengGmuPdc].base=node->windowAddress(1);
            gmu_windows[ShengGmuPdc].bytes=static_cast<size_t>(node->windowBytes(1));
            gmu_windows[ShengGmuPdcSeq].base=node->windowAddress(2);
            gmu_windows[ShengGmuPdcSeq].bytes=static_cast<size_t>(node->windowBytes(2));
            if(gmu_windows[ShengGmuCore].bytes>SDM845_GPU_ATTACH_RSCC_OFFSET) {
                gmu_windows[ShengGmuRscc].base=
                    reinterpret_cast<volatile uint8_t *>(gmu_windows[ShengGmuCore].base)+
                    SDM845_GPU_ATTACH_RSCC_OFFSET;
                gmu_windows[ShengGmuRscc].bytes=
                    gmu_windows[ShengGmuCore].bytes-SDM845_GPU_ATTACH_RSCC_OFFSET;
            }
            gmu_windows[ShengGmuGpu].base=
                reinterpret_cast<volatile uint8_t *>(maps_[0]->getVirtualAddress());
            gmu_windows[ShengGmuGpu].bytes=static_cast<size_t>(windows[0].bytes);
            gmu_windows[ShengGmuCxMisc].base=
                reinterpret_cast<volatile uint8_t *>(maps_[1]->getVirtualAddress());
            gmu_windows[ShengGmuCxMisc].bytes=static_cast<size_t>(windows[1].bytes);
            if(gmu_platform_.bind(gmu_windows,&gmu_io_)==kIOReturnSuccess) {
                gmu_io_bound_=true;
                IOLog("NativeAdreno: GMU five-window I/O adapter bound\n");
            } else
                IOLog("NativeAdreno: GMU windows are not usable\n");
        }
        gmu->release();
    } else {
        IOLog("NativeAdreno: GMU node not published yet\n");
    }
    /* Stream IDs are this node's iommus; the specifier width is published by
     * the SMMU node. Nothing is assumed when either is missing. */
    OSDictionary *smmu_match=IOService::serviceMatching("NativeAdrenoSmmuService");
    IOService *smmu=smmu_match?IOService::copyMatchingService(smmu_match):nullptr;
    if(smmu_match)smmu_match->release();
    if(smmu) {
        OSNumber *cells=OSDynamicCast(OSNumber,smmu->getProperty("iommu-cells"));
        OSData *iommus=OSDynamicCast(OSData,provider->getProperty("iommus"));
        uint16_t sids[8]{};
        size_t sid_count=0;
        if(cells && iommus && NativeAdrenoBoard::parseIommus(
            static_cast<const uint8_t *>(iommus->getBytesNoCopy()),iommus->getLength(),
            cells->unsigned32BitValue(),sids,8,&sid_count)==kIOReturnSuccess) {
            IOLog("NativeAdreno: %lu stream IDs from iommus, first %u\n",
                static_cast<unsigned long>(sid_count),sid_count?sids[0]:0);
            /* Remembered, not just logged: this is the stream the GMU node owns, and the bring-up below
             * prefers it to a boot argument the payload would have to copy out of the same tree. */
            if(sid_count){tree_sid_=sids[0];tree_sid_valid_=true;}
        } else
            IOLog("NativeAdreno: iommus are not usable\n");
        smmu->release();
    } else {
        IOLog("NativeAdreno: SMMU node not published yet\n");
    }
    /* Explicit opt-in (gpu-bringup=1). Two of the four numbers the sequence needs are not the payload's to
     * state: the stream is the node's own iommus (read above) and the stream-match slot is whatever the SMMU
     * table says is free (Sdm845GmuSmmuSelectSlot, which writes nothing). A boot argument may still override
     * either one -- gpu-sid and gpu-slot -- but their absence is no longer a refusal. What remains the
     * payload's policy is the context bank and the address space id. Without those two the SMMU window is
     * only read (identity and fault registers). With them the sequence below PROGRAMS the SMMU: it prepares
     * a context bank, attaches the stream and maps the GMU payloads. Do not run it before the read-only
     * power/clock observation (gpu-power, docs/gpu-hardware-plan.md) shows the GPU SMMU powered and
     * writable: the apps SMMU on this board is hypervisor-managed (docs/native-ufs.md) and the adreno SMMU
     * has not been shown to differ. */
    uint32_t bringup=0;
    if(PE_parse_boot_argn("gpu-bringup",&bringup,sizeof(bringup)) && bringup) {
        /* The clock tree first. The GMU window is mapped and its bases published, but not one GMU
         * register may be written until the six GCC branches are voted and GPUCC has brought CX out of
         * collapse and parked gmu_clk_src on the 200 MHz row: on a cold board the GPU register window
         * does not answer at all, so the first write would be the last thing that happens. Both ranges
         * are the device tree's own (ShengGmuClockSource.h) and both modules are host-tested, but until
         * this call nothing joined them, which is why the cold start below could never have worked. */
        if(!clock_ready_) {
            static const struct {uint32_t base;uint32_t bytes;} kClockRanges[2]={
                {SHENG_GMU_GCC_BASE,SHENG_GMU_GCC_BYTES},
                {SHENG_GMU_GPUCC_BASE,SHENG_GMU_GPUCC_BYTES}};
            bool mapped=true;
            for(unsigned index=0;index<2;++index) {
                IODeviceMemory *memory=IODeviceMemory::withRange(
                    kClockRanges[index].base,kClockRanges[index].bytes);
                if(!memory) {mapped=false;break;}
                clock_maps_[index]=OSSharedPtr<IOMemoryMap>(
                    memory->map(kIOMapAnywhere|kIOMapInhibitCache),OSNoRetain);
                memory->release();
                if(!clock_maps_[index]) {mapped=false;break;}
                clock_windows_[index].base=reinterpret_cast<volatile uint8_t *>(
                    clock_maps_[index]->getVirtualAddress());
                clock_windows_[index].bytes=kClockRanges[index].bytes;
            }
            if(!mapped) {
                IOLog("NativeAdreno: clock windows did not map (gcc 0x%x, gpucc 0x%x)\n",
                    SHENG_GMU_GCC_BASE,SHENG_GMU_GPUCC_BASE);
            } else {
                clock_ready_=true;
                IOLog("NativeAdreno: clock windows mapped, gcc 0x%x/0x%x gpucc 0x%x/0x%x\n",
                    SHENG_GMU_GCC_BASE,SHENG_GMU_GCC_BYTES,
                    SHENG_GMU_GPUCC_BASE,SHENG_GMU_GPUCC_BYTES);
            }
        }
        if(clock_ready_) {
            Sdm845GccResult branches{};
            Sdm845GpuccResult clocks{};
            ShengGmuPowerResult power{};
            /* The kernel's own timebase gives every halt poll a real wait; without one each poll spins,
             * which is bounded (200 x 10 us for GCC, up to 100000 x 10 us for CX) but wasteful. */
            clock_windows_[0].wait_cookie=nullptr;
            clock_windows_[0].wait_us=NativeAdrenoKernelTime::wait_us;
            clock_windows_[1].wait_cookie=nullptr;
            clock_windows_[1].wait_us=NativeAdrenoKernelTime::wait_us;
            const int voted=ShengGmuClockPowerUp(&clock_windows_[0],&clock_windows_[1],
                &branches,&clocks,&power);
            /* Numeric statuses on purpose: both enums are the board modules' own and neither publishes
             * a name table, so printing the number keeps this file from becoming a third copy of them. */
            /* The GPUCC result has no write counter; it counts polls. */
            IOLog("NativeAdreno: clocks gcc=%d gpucc=%d ready=%u gcc_writes=%u gpucc_polls=%u rcg=0x%x\n",
                static_cast<int>(power.gcc),static_cast<int>(power.gpucc),power.ready,
                branches.writes,clocks.polls,clocks.rcg_cfg_after);
            if(voted) {
                IOLog("NativeAdreno: clock tree refused, GMU registers stay untouched\n");
                return false;
            }
        } else {
            IOLog("NativeAdreno: no clock windows, GMU registers stay untouched\n");
            return false;
        }
        NativeAdrenoSmmuService *node=OSDynamicCast(NativeAdrenoSmmuService,smmu);
        if(node && node->windowCount() && node->windowAddress(0)) {
            volatile uint8_t *smmu_base=node->windowAddress(0);
            const size_t smmu_bytes=static_cast<size_t>(node->windowBytes(0));
            const uint32_t id0=*reinterpret_cast<volatile uint32_t *>(smmu_base+0x20);
            const uint32_t id1=*reinterpret_cast<volatile uint32_t *>(smmu_base+0x24);
            const uint32_t id2=*reinterpret_cast<volatile uint32_t *>(smmu_base+0x28);
            const uint32_t scr0=*reinterpret_cast<volatile uint32_t *>(smmu_base+0x0);
            const uint32_t fault=*reinterpret_cast<volatile uint32_t *>(smmu_base+0x48);
            IOLog("NativeAdreno: SMMU id0=%08x id1=%08x id2=%08x scr0=%08x fault=%08x window=%lu\n",
                id0,id1,id2,scr0,fault,static_cast<unsigned long>(smmu_bytes));
            uint32_t bank=0,asid=0,sid=0,slot=0;
            /* Only the address space is the payload's to state. The stream is the node's own iommus, the
             * slot is what the live stream-match table says is free, and the bank is the one no live entry
             * routes to: the machine was found with SMR0/S2CR0 routing stream 4 into bank 0, so a default of
             * 0 would replace a translation this board did not install. gpu-bank and gpu-asid stay as
             * overrides for a caller that knows better. */
            bool configured=PE_parse_boot_argn("gpu-asid",&asid,sizeof(asid));
            /* The stream is the node's own iommus, read above; gpu-sid is an override, not a requirement. */
            if(!PE_parse_boot_argn("gpu-sid",&sid,sizeof(sid))) sid=tree_sid_valid_?tree_sid_:0u;
            NativeAdrenoSmmuWindow window{smmu_base,smmu_bytes};
            Sdm845GmuSmmuIo pick_io{&window,smmu_read32,smmu_write32,smmu_barrier,
                NativeAdrenoKernelTime::wait_us};
            unsigned bank_scanned=0;
            const bool bank_known=PE_parse_boot_argn("gpu-bank",&bank,sizeof(bank)) ||
                Sdm845GmuSmmuSelectBank(&pick_io,sid,&bank,&bank_scanned);
            /* The slot is whatever the live stream-match table says is free, chosen by the same selector
             * the board install uses; gpu-slot is an override for a slot already known to be right. */
            unsigned scanned=0;
            const bool slot_known=PE_parse_boot_argn("gpu-slot",&slot,sizeof(slot)) ||
                Sdm845GmuSmmuSelectSlot(&pick_io,sid,&slot,&scanned);
            if(!configured || !bank_known || bank>63 || !asid || asid>0xffff || sid>0xffff || !slot_known || slot>127) {
                IOLog("NativeAdreno: bring-up needs an asid, a stream to route (iommus or gpu-sid), "
                    "a free context bank and a free stream-match slot; bank=%u asid=%u sid=%u slot=%u\n",
                    bank,asid,sid,slot);
            } else {
                /* The GMU context at its fixed a6xx_gmu.c addresses (NativeAdrenoGmuContext). The ring, fence,
                 * SQE and power-up list are read by the CP through the GPU's own streams (iommus 0/1) and need
                 * the GPU context, which is not built yet; they are never placed in the GMU context. */
                [[maybe_unused]] const size_t ring_bytes=0x8000,fence_bytes=0x1000;
                /* The GPU context's fixed addresses (NativeAdrenoGpuContext.h), not zeros: a zero SQE base is
                 * refused by NativeAdrenoCpInit::run before it touches a register, so the CP could never start.
                 * They are filled from NativeAdrenoGpuContextBuffers() once the GPU context is ready; before
                 * that they stay zero and the ring branch below is not reached. */
                [[maybe_unused]] uint64_t ring_iova=0,fence_iova=0,sqe_iova=0,pwrup_iova=0;
                [[maybe_unused]] const uint64_t sqe_bytes=(reinterpret_cast<uintptr_t>(&native_adreno_sqe_firmware_image_size)&&
                    reinterpret_cast<uintptr_t>(native_adreno_sqe_firmware_image))?
                    ((native_adreno_sqe_firmware_image_size+0xfff)&~UINT64_C(0xfff)):0;
                ArmSmmu4KIo smmu_io{&window,smmu_bytes,smmu_read32,smmu_read64,
                    smmu_write32,smmu_write64,smmu_barrier};
                NativeAdrenoGmuContextReport report{};
                /* The chip id goes in, not a zero: it is what tells the allocator whether to reserve the
                 * a650's 28 KiB debug span at 0x60400000 or an a630's 16 KiB one after the dummy. Without
                 * it this board would map a layout its own cold start refuses. */
                IOReturn status=gmu_ctx_.bringUp(&smmu_io,bank,asid,slot,uint16_t(sid),
                    SHENG_GMU_VOTES_CHIP_ID,nullptr,&report);
                [[maybe_unused]] NativeAdrenoGmuAllocator &gmu_=gmu_ctx_.allocator();
                [[maybe_unused]] NativeAdrenoVm &vm_=gmu_ctx_.vm();
                if(status) {
                    IOLog("NativeAdreno: GMU context stopped at step %u status 0x%x; resources retained\n",
                        report.step,status);
                } else {
                    IOLog("NativeAdreno: GMU payloads mapped, bank=%u asid=%u sid=%u slot=%u ttbr0=0x%llx\n",
                        bank,asid,sid,slot,static_cast<unsigned long long>(report.ttbr0));
                    /* The GPU's own context, and the reason it is a second one: the GMU's streams
                     * (iommus = <&adreno_smmu 5> in the tree) carry the firmware's traffic, while the ring,
                     * the SQE and the power-up list are read by the CP through the GPU's streams
                     * (iommus = <&adreno_smmu 0>). The GPU stream id is therefore 0, not the gpu-sid the
                     * GMU context took -- the boot argument names the GMU's stream, and reusing it here
                     * would route the CP's reads to the firmware's context. */
                    {
                        NativeAdrenoGmuContextReport gpu_report{};
                        /* One stream-match entry routes one stream id, so the GPU context cannot borrow
                         * the GMU's slot: the attach would find a valid SMR for a different SID and
                         * refuse with Busy. The selector built above (pick_io) answers where stream 0
                         * can live; it reads the table and writes nothing. */
                        uint32_t gpu_slot=0,gpu_bank=0;
                        unsigned gpu_scanned=0,gpu_bank_scanned=0;
                        const bool gpu_slot_known=Sdm845GmuSmmuSelectSlot(&pick_io,0u,&gpu_slot,&gpu_scanned);
                        /* The GPU context programs its bank's TTBR0/TCR/SCTLR (ArmSmmu4K prepare, then
                         * program), so handing it the GMU's bank would replace the firmware's page tables
                         * with the ring's and the HFI queues would stop translating. The selector reads the
                         * live table -- which now also carries the GMU's own entry -- and answers the lowest
                         * bank no live entry names, so the two contexts cannot land on one bank. */
                        const bool gpu_bank_known=Sdm845GmuSmmuSelectBank(&pick_io,0u,&gpu_bank,&gpu_bank_scanned);
                        if(!gpu_slot_known || !gpu_bank_known) {
                            IOLog("NativeAdreno: no free %s for the GPU stream; ring stays unbuilt\n",
                                gpu_slot_known?"context bank":"stream-match slot");
                        } else {
                        const unsigned gpu_slots[1]={static_cast<unsigned>(gpu_slot)};
                        const unsigned gpu_sids[1]={0u};
                        const unsigned gpu_bank_index=static_cast<unsigned>(gpu_bank);
                        const IOReturn gpu_status=NativeAdrenoGpuContextBringupRoutes(
                            smmu_base,smmu_bytes,gpu_bank_index,asid,gpu_slots,gpu_sids,1,nullptr,&gpu_report);
                        if(gpu_status) {
                            IOLog("NativeAdreno: GPU context stopped at step %u status 0x%x; ring stays unbuilt\n",
                                gpu_report.step,gpu_status);
                        } else {
                            NativeAdrenoGpuBuffer buffers[GpuBufferCount]{};
                            if(NativeAdrenoGpuContextBuffers(buffers)) {
                                IOLog("NativeAdreno: GPU context buffers refused after a successful bring-up\n");
                            } else {
                                /* The buffer order is the header's: sqe, ring, memptrs, pwrup, scratch. The
                                 * ring's fence word lives in memptrs (+4), which is why fence_iova is the
                                 * memptrs buffer and not a fourth allocation. */
                                sqe_iova=buffers[0].iova;
                                ring_iova=buffers[1].iova;
                                fence_iova=buffers[2].iova;
                                pwrup_iova=buffers[3].iova;
                                gpu_context_ready_=true;
                                IOLog("NativeAdreno: GPU context ready bank=%u ttbr0=0x%llx sqe=0x%llx "
                                    "ring=0x%llx memptrs=0x%llx pwrup=0x%llx\n",
                                    gpu_bank_index,
                                    static_cast<unsigned long long>(gpu_report.ttbr0),
                                    static_cast<unsigned long long>(sqe_iova),
                                    static_cast<unsigned long long>(ring_iova),
                                    static_cast<unsigned long long>(fence_iova),
                                    static_cast<unsigned long long>(pwrup_iova));
                            }
                        }
                        }
                    }
#ifdef NATIVE_ADRENO_HAVE_GMU_RULES
                    if(reinterpret_cast<uintptr_t>(native_adreno_firmware_image) &&
                        reinterpret_cast<uintptr_t>(&native_adreno_firmware_image_size)) {
                        NativeAdrenoFirmwareRules rules{};
                        rules.bytes=SHENG_GMU_FIRMWARE_BYTES;
                        for(unsigned i=0;i<32;++i)rules.sha256[i]=sheng_gmu_firmware_sha256[i];
                        const IOReturn checked=NativeAdrenoFirmware::validate(
                            native_adreno_firmware_image,native_adreno_firmware_image_size,
                            &rules,&firmware_);
                        if(checked)
                            IOLog("NativeAdreno: embedded GMU firmware failed validation 0x%x\n",
                                checked);
                        else {
                            firmware_valid_=true;
                            IOLog("NativeAdreno: embedded GMU firmware validated (%lu bytes)\n",
                                static_cast<unsigned long>(firmware_.length));
                        }
                    } else {
                        IOLog("NativeAdreno: no embedded GMU firmware in this image\n");
                    }
#else
                    IOLog("NativeAdreno: GMU rules not generated for this build\n");
#endif
#ifdef NATIVE_ADRENO_HAVE_COMMAND_DB
                    /* The table's version is read, not demanded: its address is a firmware value this board
                     * cannot read before the boot (ShengGmuCommandDb.h), so a gpu-cmddb-version argument could
                     * only be a guess. The reader validates what it can -- magic, the bounded slave walk, and
                     * the presence of all three level lists -- and reports the header's le32 below. */
                    if(!firmware_valid_ || !gmu_io_bound_) {
                        IOLog("NativeAdreno: GMU boot needs firmware and bound windows\n");
                    } else {
                        IODeviceMemory *db=IODeviceMemory::withRange(
                            SHENG_GMU_COMMAND_DB_BASE,SHENG_GMU_COMMAND_DB_BYTES);
                        if(!db) {
                            IOLog("NativeAdreno: command-db reservation did not map\n");
                        } else {
                            OSSharedPtr<IOMemoryMap> db_map(db->map(
                                kIOMapAnywhere|kIOMapInhibitCache),OSNoRetain);
                            db->release();
                            if(!db_map) {
                                IOLog("NativeAdreno: command-db mapping failed\n");
                            } else {
                                ShengGmuVoteInputs inputs{};
                                const ShengGmuDbStatus parsed=ShengGmuCommandDbInputs(
                                    reinterpret_cast<const uint8_t *>(static_cast<uintptr_t>(db_map->getVirtualAddress())),
                                    SHENG_GMU_COMMAND_DB_BYTES,&inputs);
                                if(parsed!=ShengGmuDbSuccess) {
                                    IOLog("NativeAdreno: command-db refused (%d)\n",parsed);
                                } else {
                                    IOLog("NativeAdreno: command-db version 0x%x, gfx=%u mx=%u cx=%u bytes\n",
                                        inputs.version,static_cast<unsigned>(inputs.gfx.length),
                                        static_cast<unsigned>(inputs.mx.length),
                                        static_cast<unsigned>(inputs.cx.length));
#ifdef NATIVE_ADRENO_HAVE_GMU_VOTES
                                    inputs.chip_id=SHENG_GMU_VOTES_CHIP_ID;
                                    inputs.enable_acd=1;
                                    /* IFPC stays off: the power-up list carries no IFPC restore registers and
                                     * WPTR writes are not fenced, so a collapse between frames loses CP state. */
                                    inputs.enable_ifpc=0;
                                    AdrenoHfiStartupConfig startup{};
                                    ShengGmuConfig config{};
                                    NativeAdrenoGmuTime time{nullptr,
                                        NativeAdrenoKernelTime::now_us,
                                        NativeAdrenoKernelTime::wait_us};
                                    ShengGmuServices services{};
                                    if(ShengGmuBuildStartup(&inputs,&startup)!=AdrenoHfiStartupSuccess)
                                        IOLog("NativeAdreno: startup config refused\n");
                                    else if(NativeAdrenoAssembleGmuConfig(&firmware_,&gmu_,
                                        SHENG_GMU_VOTES_CHIP_ID,SDM845_GMU_POLL_BUDGET,&config)!=kIOReturnSuccess)
                                        IOLog("NativeAdreno: GMU config assembly refused\n");
                                    else if(NativeAdrenoGmuPlatform::services(&time,&services))
                                        IOLog("NativeAdreno: GMU services refused\n");
                                    else {
                                        /* bind() filled gmu_io_ and services(), but neither reaches the device on its
                                         * own: ShengGmuColdStart reads d->io and d->services, so a device left empty is
                                         * refused with Argument before a single register is touched. */
                                        gmu_device_.io=gmu_io_;
                                        gmu_device_.services=services;
                                        /* The budget is the board's, not a second copy of it:
                                         * Sdm845GpuAttach.h holds Linux's ack wait (51 reads of 100 us,
                                         * 5000 us per command) next to the numbers the SM8550 kit shipped,
                                         * and this is the path that runs on the machine. */
                                        ShengGmuStartupLimits limits{SDM845_GPU_ATTACH_POLLS_PER_COMMAND,
                                            SDM845_GPU_ATTACH_WAIT_INTERVAL_US,
                                            SDM845_GPU_ATTACH_COMMAND_TIMEOUT_US,
                                            SDM845_GPU_ATTACH_TOTAL_TIMEOUT_US};
                                        const ShengGmuStatus started=ShengGmuColdStart(
                                            &gmu_device_,&config,&startup,&limits,&gmu_startup_);
                                        IOLog("NativeAdreno: ColdStart status=%d fw_ready=%u hfi_ready=%u stage=%u\n",
                                        started,gmu_startup_.load.firmware_ready_observed,
                                        gmu_startup_.load.hfi_ready_observed,
                                        gmu_startup_.protocol.stage);
                                        if(started!=ShengGmuSuccess) {
                                            /* One line, and every number on it is one a
                                             * reader can act on: which phase of the load
                                             * stopped, what the firmware wrote into its
                                             * init result and the HFI control status, and
                                             * the two fatal words decoded into the names
                                             * the masks are written in. */
                                            char ao_text[NativeAdrenoGmuFaultTextBytes];
                                            char cm3_text[NativeAdrenoGmuFaultTextBytes];
                                            NativeAdrenoGmuAoFaultText(
                                                gmu_startup_.load.ao_fault_status,ao_text,sizeof(ao_text));
                                            NativeAdrenoGmuCm3FaultText(
                                                gmu_startup_.load.cm3_fault_status,cm3_text,sizeof(cm3_text));
                                            IOLog("NativeAdreno: GMU cold start stopped at phase %u "
                                                "fw_init=%08x hfi=%08x reset=%u sptprac=%u "
                                                "ao=%08x [%s] cm3=%08x [%s]\n",
                                                gmu_startup_.load.phase,gmu_startup_.load.firmware_init_result,
                                                gmu_startup_.load.hfi_status,gmu_startup_.load.reset_verified,
                                                gmu_startup_.load.sptprac_status,
                                                gmu_startup_.load.ao_fault_status,ao_text,
                                                gmu_startup_.load.cm3_fault_status,cm3_text);
                                        }
                                        /* The cold start brings SPTPRAC up and leaves GX collapsed on purpose: the
                                         * boot slumber vote at the tail of the legacy path asks the firmware to keep
                                         * the rail off until someone turns it on. a6xx_gpu.c's hw_init() is that
                                         * someone, through GMU_OOB_GPU_SET, at the fastest OPP -- and everything below
                                         * this line (the ring, the SQE, the CP start) touches GPU registers the GX
                                         * domain owns, so a CP started with GX off hangs on its first indirect write
                                         * instead of failing. */
                                        bool gx_on=false;
                                        if(started==ShengGmuSuccess) {
                                            const ShengGmuStatus powered=ShengGmuPowerGx(
                                                &gmu_device_,SHENG_GMU_BOOT_PERF_INDEX,&gx_result_);
                                            gx_perf_index_=SHENG_GMU_BOOT_PERF_INDEX;
                                            gx_on=powered==ShengGmuSuccess && gx_result_.gx_on;
                                            IOLog("NativeAdreno: GX power status=%d level=%u gx=%u before=%08x after=%08x "
                                                "vote=%d oob_polls=%u\n",
                                                powered,gx_perf_index_,gx_result_.gx_on,gx_result_.gx_before,
                                                gx_result_.gx_after,gx_result_.vote_status,gx_result_.oob_polls);
                                            if(!gx_on)
                                                IOLog("NativeAdreno: GX rail did not come up; the CP stays stopped\n");
                                        }
                                    if(started==ShengGmuSuccess && !gx_on) {
                                        /* Deliberately nothing: the ring, SQE and CP are all GX-domain registers. */
                                    } else if(started==ShengGmuSuccess && !gpu_context_ready_) {
                                        IOLog("NativeAdreno: ring/SQE refused: the GPU context (iommus 0/1) is not built\n");
                                    } else if(started==ShengGmuSuccess) {
                                        /* The CP's buffers belong in the GPU context's address space, not the
                                         * GMU's: the firmware never reads the ring, and the CP resolves these
                                         * IOVAs through the GPU's streams. NativeAdrenoGpuContextVm() is null
                                         * before Ready, which is exactly the state the branch above reports. */
                                        NativeAdrenoVm *gpu_vm=NativeAdrenoGpuContextVm();
                                        const unsigned generation=ShengGmuCoreGeneration(SHENG_GMU_VOTES_CHIP_ID);
                                        IOReturn ring_status=gpu_vm?kIOReturnSuccess:kIOReturnNotReady;
                                        if(!ring_status)ring_status=ring_mem_.allocate(ring_bytes,40,true,ring_bytes);
                                        if(!ring_status)ring_status=fence_mem_.allocate(fence_bytes,40,true,fence_bytes);
                                        if(!ring_status && sqe_bytes)
                                            ring_status=sqe_mem_.allocate(size_t(sqe_bytes),40,true,size_t(sqe_bytes));
                                        if(!ring_status)ring_status=gpu_vm->map(&ring_mem_,1,ring_iova,3,0,2,&ring_map_);
                                        if(!ring_status)ring_status=gpu_vm->map(&fence_mem_,1,fence_iova,3,0,2,&fence_map_);
                                        if(!ring_status && fence_mem_.spanCount())native_adreno_fence_phys=fence_mem_.spans()[0].physical;
                                        if(!ring_status)ring_status=gpu_vm->map(&sqe_mem_,1,sqe_iova,3,0,2,&sqe_map_);
                                        if(ring_status) {
                                            IOLog("NativeAdreno: ring/SQE setup stopped at 0x%x\n",ring_status);
                                        } else {
                                            ring_window_={
                                                reinterpret_cast<volatile uint8_t *>(maps_[0]->getVirtualAddress()),
                                                static_cast<size_t>(windows[0].bytes)};
                                            NativeAdrenoRingIo ring_io{&ring_window_,gpu_write32,gpu_read32,gpu_barrier,
                                                gmu_io_bound_?&gmu_io_:nullptr,gmu_io_bound_?gmu_fence_status:nullptr};
                                            ring_cache_={&ring_mem_,&fence_mem_};
                                            NativeAdrenoRingCache cache{&ring_cache_,ring_publish,fence_acquire};
                                            /* The generation decides the prologue, the fence form and CP_RB_CNTL's
                                             * NO_UPDATE, and it can only be set before attach(). A zero here is not
                                             * "unset": NativeAdrenoCpInit reads generation 0 as the a7xx sequence. */
                                            ring_status=ring_.setGeneration(generation);
                                            if(!ring_status)ring_status=ring_.attach(&ring_io,&cache,ring_mem_.mapping(),
                                                ring_bytes,ring_iova,fence_mem_.mapping(),fence_bytes,fence_iova);
                                            /* With the diagnostics (diag=1) framed submissions stamp the CP's always-on counter before and after their
                                             * buffers; gpu-timeline=0 or 1 overrides that. */
                                            {unsigned timeline=0,diag=0;PE_parse_boot_argn("diag",&diag,sizeof(diag));
                                             native_adreno_diag=diag==1;
                                             if(!PE_parse_boot_argn("gpu-timeline",&timeline,sizeof(timeline)))timeline=diag==1;
                                             ring_.setTimeline(timeline!=0);}
                                            /* A zero-length SQE image is not a missing option: NativeAdrenoCpInit
                                             * writes CP_SQE_INSTR_BASE next, and the CP would fetch zeros from a
                                             * buffer whose address looks perfectly valid. Refuse here with the
                                             * reason in the log instead of timing out on a CP that never runs. */
                                            if(!ring_status && !sqe_bytes) {
                                                IOLog("NativeAdreno: no SQE image, the CP would fetch zeros\n");
                                                ring_status=kIOReturnNotReady;
                                            }
                                            if(!ring_status && sqe_bytes) {
                                                memcpy(sqe_mem_.mapping(),native_adreno_sqe_firmware_image,
                                                    size_t(native_adreno_sqe_firmware_image_size));
                                                ring_status=sqe_mem_.publishForDevice(0,size_t(sqe_bytes),false);
                                                if(!ring_status)
                                                    IOLog("NativeAdreno: SQE image %llu bytes copied to 0x%llx\n",
                                                        static_cast<unsigned long long>(native_adreno_sqe_firmware_image_size),
                                                        static_cast<unsigned long long>(sqe_iova));
                                            }
                                            if(ring_status)
                                                IOLog("NativeAdreno: ring attach stopped at 0x%x\n",ring_status);
                                            else
                                                IOLog("NativeAdreno: ring attached ring_iova=0x%llx fence_iova=0x%llx sqe_iova=0x%llx\n",
                                                    static_cast<unsigned long long>(ring_iova),
                                                    static_cast<unsigned long long>(fence_iova),
                                                    static_cast<unsigned long long>(sqe_iova));
                                            }
                                            if(!ring_status) {
                                                NativeAdrenoGpuWindow cp_window={
                                                    reinterpret_cast<volatile uint8_t *>(maps_[0]->getVirtualAddress()),
                                                    static_cast<size_t>(windows[0].bytes)};
                                                NativeAdrenoRingIo cp_io{&cp_window,gpu_write32,gpu_read32,gpu_barrier,nullptr,nullptr};
                                                ring_status=pwrup_mem_.allocate(0x1000,40,true,0x1000);
                                                if(!ring_status)ring_status=gpu_vm->map(&pwrup_mem_,1,
                                                    pwrup_iova,3,0,2,&pwrup_map_);
                                                size_t list_bytes=0;
                                                /* An a630 takes no power-up register list: a6xx_cp_init()
                                                 * sends one 8-word CP_ME_INIT and nothing else, while the list
                                                 * and the CP_THREAD_CONTROL that precedes it are the a7xx
                                                 * sequence. Building it here would leave a page of a740
                                                 * register addresses the CP never reads, and worse, would make
                                                 * the packet stream say a7xx. */
                                                if(!ring_status && generation!=6)
                                                    ring_status=NativeAdrenoPwrupList::buildA740(
                                                        gpu_read32,&cp_window,
                                                        static_cast<uint8_t *>(pwrup_mem_.mapping()),
                                                        0x1000,&list_bytes);
                                                if(!ring_status && generation!=6)
                                                    ring_status=pwrup_mem_.publishForDevice(0,0x1000,false);
                                                if(!ring_status) {
                                                    NativeAdrenoCpInit cp;
                                                    NativeAdrenoCpInitConfig cfg{sqe_iova,pwrup_iova,0,generation};
                                                    uint32_t start_fence=0;
                                                    /* hw_init() programs the chip's own defaults before a6xx_hw_init()
                                                     * touches the ring (a6xx_gpu.c:1209-1343). Without them the trusted
                                                     * range still carves out the top of the GPU address space, the
                                                     * blocks still read 32-bit addresses, and UCHE still bypasses L2 --
                                                     * each of which turns a working CP into a fault or a stale fetch.
                                                     * An a630 has 1 MiB of GMEM (adreno_device.c's a630_info). */
                                                    ring_status=cp.preamble(&cp_io,0x00100000u);
                                                    /* a6xx_set_cp_protect() is the other half of the same setup
                                                     * (a6xx_gpu.c:1366): it confines the CP to the register ranges
                                                     * the chip actually has and turns a violation into a fault, so a
                                                     * malformed packet is reported where it happened instead of
                                                     * corrupting an unrelated block. */
                                                    /* a6xx_set_hwcg() runs in hw_init() at :1250, between the
                                                     * address-mode writes and the VBIF/GBIF choice -- before the CP
                                                     * ranges and the UBWC parameters, because it is about the blocks'
                                                     * clocks rather than about the command stream. Its SP-clock
                                                     * register (GPU_GMU_GX_SPTPRAC_CLOCK_CONTROL, GMU dword 0x80) is
                                                     * in the GMU core window, not the GPU one, so this step needs a
                                                     * second window; the cold start already bound it, and a missing
                                                     * binding is refused rather than skipped, because skipping the
                                                     * drop programs 105 registers with the SP clock still running. */
                                                    NativeAdrenoCpInitGmu cp_gmu{};
                                                    cp_gmu.cookie=gmu_io_bound_?static_cast<void *>(&gmu_io_):nullptr;
                                                    cp_gmu.read32=[](void *c,size_t at,uint32_t *v){
                                                        const ShengGmuIo *io=static_cast<const ShengGmuIo *>(c);
                                                        return io&&io->read32?io->read32(io->cookie,ShengGmuCore,at,v):1;};
                                                    cp_gmu.write32=[](void *c,size_t at,uint32_t v){
                                                        const ShengGmuIo *io=static_cast<const ShengGmuIo *>(c);
                                                        return io&&io->write32?io->write32(io->cookie,ShengGmuCore,at,v):1;};
                                                    if(!ring_status)
                                                        ring_status=cp.hwcg(&cp_io,&cp_gmu);
                                                    if(!ring_status)
                                                        ring_status=cp.protect(&cp_io);
                                                    /* a6xx_set_ubwc_config() (a6xx_gpu.c:1333) is the
                                                     * last of hw_init()'s decode parameters: an a630 takes
                                                     * hbb_lo = 2, so a compressed surface is decoded from
                                                     * the bank it was written to. Wrong here is not a
                                                     * fault -- it is a tiled picture. */
                                                    if(!ring_status)
                                                        ring_status=cp.ubwc(&cp_io);
                                                    /* hw_init()'s counter writes (a6xx_gpu.c:1330-1331,
                                                     * 1358-1363): CP0 counts every cycle and the GMU's CX
                                                     * power counter 0 counts busy ticks. They are the two
                                                     * numbers a hang or a clock diagnosis reads, and they are
                                                     * the last thing hw_init() does before a6xx_cp_init(). */
                                                    if(!ring_status)
                                                        ring_status=cp.counters(&cp_io,&cp_gmu);
                                                    if(!ring_status)
                                                        ring_status=cp.run(&cp_io,&ring_,&cfg,&start_fence);
                                                    if(!ring_status) {
                                                        NativeAdrenoRingClock clock{nullptr,ring_now,nullptr};
                                                        /* The budget Linux gives the same observation: ADRENO_IDLE_TIMEOUT
                                                         * is one second (adreno_gpu.h:188), and a6xx_cp_init() spends it
                                                         * twice, once draining the ring and once waiting for the core to
                                                         * report idle (a6xx_gpu.c:1048-1049). Two milliseconds was the
                                                         * whole start's budget here, which is shorter than a cold cache's
                                                         * first packet: a working CP came back as a timeout. */
                                                        ring_status=ring_.wait(start_fence,&clock,
                                                            NativeAdrenoCpStartTimeoutUs,nullptr)
                                                            ==NativeAdrenoRingFenceComplete?
                                                            kIOReturnSuccess:kIOReturnTimeout;
                                                        /* a6xx_idle() is the second half: the fence says the packet ran,
                                                         * the idle word says the core finished with it. A CP that wrote its
                                                         * timestamp but left RBBM_STATUS busy is not ready for the next
                                                         * packet, and the ring's idle() is that same pair. The GMU's own
                                                         * CX-busy bit is part of it (a6xx_gpu.c:24), and that register is
                                                         * in the GMU window, so the check needs the adapter hwcg() and
                                                         * counters() already use. */
                                                        NativeAdrenoRingGmu ring_gmu{};
                                                        ring_gmu.cookie=gmu_io_bound_?static_cast<void *>(&gmu_io_):nullptr;
                                                        ring_gmu.read32=[](void *c,size_t at,uint32_t *v){
                                                            const ShengGmuIo *io=static_cast<const ShengGmuIo *>(c);
                                                            return io&&io->read32?io->read32(io->cookie,ShengGmuCore,at,v):1;};
                                                        if(!ring_status)
                                                            ring_status=ring_.idle(&clock,
                                                                gmu_io_bound_?&ring_gmu:nullptr,
                                                                NativeAdrenoCpStartTimeoutUs);
                                                        if(ring_status)
                                                            IOLog("NativeAdreno: CP start never became visible (0x%x)\n",
                                                                ring_status);
                                                    }
                                                    if(!ring_status) {
                                                        /* a6xx_hw_init() runs the zap shader after a6xx_cp_init() and,
                                                         * when there is none, writes RBBM_SECVID_TRUST_CNTL = 0 instead
                                                         * (a6xx_gpu.c:1438-1448). This port ships no zap image, so the CP
                                                         * would otherwise stay in secure mode and fault on the first
                                                         * non-secure indirect buffer -- reported as a fence that never
                                                         * came, with nothing in the log naming secure mode. */
                                                        ring_status=cp.trustNonSecure(&cp_io);
                                                        if(ring_status)
                                                            IOLog("NativeAdreno: could not take the GPU out of secure mode (0x%x)\n",
                                                                ring_status);
                                                    }
                                                    if(!ring_status) {
                                                        ring_status=irq_.attach(&cp_io);
                                                        /* An a630 gets the a6xx enable set: the a7xx default
                                                         * leaves CP_IB1/CP_IB2 masked, which is how a hang
                                                         * shows up as "the fence never came".  But nothing
                                                         * reads and clears this line yet, and a mask nobody
                                                         * clears stays asserted from the first IB onward, so
                                                         * the unserviced form programs zero. */
                                                        if(!ring_status)ring_status=irq_.programMask(nullptr,generation==6,false);
                                                    }
                                                    if(ring_status)
                                                        IOLog("NativeAdreno: CP start stopped at 0x%x\n",ring_status);
                                                    else
                                                    {
                                                        /* a6xx_hw_init ends by handing the GPU back to the GMU:
                                                         * a6xx_gmu_clear_oob(GMU_OOB_GPU_SET) and, on a legacy
                                                         * GMU, the same for GMU_OOB_BOOT_SLUMBER (a6xx_gpu.c:1460-1465).
                                                         * Both are level requests in HOST2GMU_INTR_SET, so they stay
                                                         * set until the clear is written and the GMU would never resume
                                                         * its own power management. */
                                                        const ShengGmuStatus handback=ShengGmuReleaseGpu(&gmu_device_);
                                                        if(handback!=ShengGmuSuccess)
                                                            IOLog("NativeAdreno: GMU did not take the GPU back (%d)\n",
                                                                int(handback));
                                                        execbuf_=new NativeAdrenoSubmit;
                                                        core_=new NativeAdrenoUserClient;
                                                        if(execbuf_ && core_ &&
                                                            execbuf_->attach(gpu_vm,&ring_)==kIOReturnSuccess &&
                                                            core_->open(NativeAdrenoAbiVersion,gpu_vm,execbuf_,
                                                                &ring_,32,40)==kIOReturnSuccess)
                                                            core_ready_=true;
                                                        ready_=true;
                                                        IOLog("NativeAdreno: CP started, fence=%u, interrupt mask=%08x (no source installed; polling)\n",
                                                            start_fence,irq_.enabled());
                                                    }
                                                }
                                            }
                                    }
                                    }
#else
                                    IOLog("NativeAdreno: vote rules not generated for this build\n");
#endif
                                }
                            }
                        }
                    }
#else
                    IOLog("NativeAdreno: command-db reservation not generated for this build\n");
#endif
                }
            }
        }
    }
    if(ready_) {
        IOLog("NativeAdreno: GPU ready, publishing service\n");
        registerService();
        return true;
    }
    IOLog("NativeAdreno: refusing to publish without a started CP\n");
    IOService::stop(provider);
    return false;
}
void NativeAdrenoGpuService::stop(IOService *provider)
{
    for(auto &map:maps_)map.reset();
    IOService::stop(provider);
}
IOReturn NativeAdrenoGpuService::newUserClient(task_t owningTask,void *securityID,
    UInt32 type,OSDictionary *properties,IOUserClient **handler)
{
    if(handler)*handler=nullptr;
    if(!core_ready_)return kIOReturnNotReady;
    IOUserClient *client=createGpuClient(owningTask,securityID,type,properties,core_);
    if(!client)return kIOReturnNoResources;
    if(handler)*handler=client;
    return kIOReturnSuccess;
}

class NativeAdrenoGpuClient : public IOUserClient {
    OSDeclareDefaultStructors(NativeAdrenoGpuClient)
    NativeAdrenoUserClient *core_=nullptr;
    task_t task_=TASK_NULL;
    static IOReturn action(OSObject *target,void *reference,
        IOExternalMethodArguments *arguments);
public:
    void setCore(NativeAdrenoUserClient *core) {core_=core;}
    bool initWithTask(task_t owningTask,void *securityID,UInt32 type,
        OSDictionary *properties) APPLE_KEXT_OVERRIDE;
    IOReturn clientClose() APPLE_KEXT_OVERRIDE;
    IOReturn clientMemoryForType(UInt32 type,IOOptionBits *options,
        IOMemoryDescriptor **memory) APPLE_KEXT_OVERRIDE;
    IOReturn externalMethod(uint32_t selector,IOExternalMethodArguments *arguments,
        IOExternalMethodDispatch *dispatch,OSObject *target,
        void *reference) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(NativeAdrenoGpuClient,IOUserClient)

bool NativeAdrenoGpuClient::initWithTask(task_t owningTask,void *securityID,
    UInt32 type,OSDictionary *properties)
{
    if(!IOUserClient::initWithTask(owningTask,securityID,type,properties))return false;
    task_=owningTask;
    return true;
}
IOReturn NativeAdrenoGpuClient::clientClose()
{
    core_=nullptr;task_=TASK_NULL;
    terminate();
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoGpuClient::clientMemoryForType(UInt32 type,IOOptionBits *options,
    IOMemoryDescriptor **memory)
{
    if(memory)*memory=nullptr;
    if(options)*options=kIOMapAnywhere;
    /* The type is a BO mapping token; no client can hold one before the GPU
     * and its core client exist, and the descriptor handoff is not written. */
    return kIOReturnUnsupported;
}
IOReturn NativeAdrenoGpuClient::action(OSObject *target,void *reference,
    IOExternalMethodArguments *arguments)
{
    NativeAdrenoGpuClient *client=OSDynamicCast(NativeAdrenoGpuClient,target);
    if(!client || !arguments)return kIOReturnBadArgument;
    if(!client->core_)return kIOReturnNotReady;
    (void)reference;
    /* Waits need a real time base, supplied by the service once bring-up exists. */
    return client->core_->dispatch(arguments->selector,arguments->structureInput,
        arguments->structureInputSize,arguments->structureOutput,
        arguments->structureOutputSize,nullptr);
}
IOReturn NativeAdrenoGpuClient::externalMethod(uint32_t selector,
    IOExternalMethodArguments *arguments,IOExternalMethodDispatch *dispatch,
    OSObject *target,void *reference)
{
    /* One entry per ABI method; sizes are the exact wire records. */
    static const IOExternalMethodDispatch table[]={
        {&action,0,0,0,sizeof(NativeAdrenoAbiParams)},                    /* Query */
        {&action,0,sizeof(NativeAdrenoAbiBoAlloc),0,sizeof(NativeAdrenoAbiBoAllocReply)},
        {&action,0,sizeof(NativeAdrenoAbiBoMap),0,sizeof(NativeAdrenoAbiBoMapReply)},
        {&action,0,sizeof(NativeAdrenoAbiBoFree),0,0},
        {&action,0,sizeof(NativeAdrenoAbiSubmit),0,sizeof(NativeAdrenoAbiSubmitReply)},
        {&action,0,sizeof(NativeAdrenoAbiWaitFence),0,0},
        {&action,0,0,0,sizeof(NativeAdrenoAbiTimestamp)},
        {&action,0,0,0,sizeof(NativeAdrenoAbiStatus)},
        {&action,0,sizeof(NativeAdrenoAbiMetadata),0,0},
        {&action,0,sizeof(NativeAdrenoAbiMetadata),0,sizeof(NativeAdrenoAbiMetadata)},
        {&action,0,sizeof(NativeAdrenoAbiQueue),0,sizeof(NativeAdrenoAbiQueueReply)},
        {&action,0,sizeof(NativeAdrenoAbiQueue),0,0},
        {&action,0,sizeof(NativeAdrenoAbiBoCpuMap),0,sizeof(NativeAdrenoAbiBoCpuMapReply)},
        {&action,0,sizeof(NativeAdrenoAbiBoCpuUnmap),0,0}};
    if(selector<1 || selector>sizeof(table)/sizeof(table[0]))return kIOReturnUnsupported;
    return IOUserClient::externalMethod(selector,arguments,
        const_cast<IOExternalMethodDispatch *>(&table[selector-1]),target?target:this,reference);
}

static IOUserClient *createGpuClient(task_t owningTask,void *securityID,UInt32 type,
    OSDictionary *properties,NativeAdrenoUserClient *core)
{
    NativeAdrenoGpuClient *client=new NativeAdrenoGpuClient;
    if(!client)return nullptr;
    if(!client->initWithTask(owningTask,securityID,type,properties)) {
        client->release();
        return nullptr;
    }
    client->setCore(core);
    return client;
}
