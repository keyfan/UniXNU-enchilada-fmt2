/* SPDX-License-Identifier: MIT */
#include "NativeAdrenoGpu.h"
#include "ShengGmuGeneration.h"
#include <IOKit/IOLib.h>
IOReturn NativeAdrenoGpu::fail(IOReturn status)
{
    failed_=true;ready_=false;
    if(reserved_ && !quiesced_) {
        quiesced_=board_.quiesce(board_.cookie)==kIOReturnSuccess;
    }
    return status;
}
IOReturn NativeAdrenoGpu::start(const NativeAdrenoGpuBoard *board,
    const NativeAdrenoGpuConfig *config)
{
    if(started_)return kIOReturnBusy;
    if(!board || !config || !board->reserve || !board->bootGmu ||
        !board->programSmmu || !board->quiesce)return kIOReturnBadArgument;
    /* The generation decides whether a power-up register list is part of the
     * sequence: a6xx_cp_init() reads none, so an a6xx config is not asked for one
     * (NativeAdrenoCpInit::run applies the same rule). */
    const unsigned generation=ShengGmuCoreGeneration(config->chip_id);
    if(!config->mmio.write32 || !config->mmio.read32 || !config->mmio.barrier ||
        !config->cache.publish || !config->cache.acquire || !config->ring ||
        !config->fence || !config->sqe_iova ||
        (generation!=6 && !config->pwrup_reglist_iova) ||
        !config->clock.now_us || !config->start_timeout_us)
        return kIOReturnBadArgument;
    /* A GMU handle is the bracket's second window: both directions or neither. Half a
     * handle would leave the timestamp read unbracketed while the caller believed the
     * domain had been woken, which is the one outcome the bracket exists to prevent. */
    if(!config->gmu.write32 && (config->gmu.read32 || config->gmu.wait_us || config->gmu.cookie))
        return kIOReturnBadArgument;
    started_=true;board_=*board;
    IOReturn status=board_.reserve(board_.cookie);
    if(status) {failed_=true;return status;}
    reserved_=true;steps_=1;
    if((status=board_.bootGmu(board_.cookie)))return fail(status);
    steps_=2;
    if((status=board_.programSmmu(board_.cookie)))return fail(status);
    steps_=3;
    /* The prologue the ring emits is the family's as well: setGeneration() refuses
     * anything but 6 or 7 and only takes effect before attach(). */
    if((status=ring_.setGeneration(generation)))return fail(status);
    if((status=ring_.attach(&config->mmio,&config->cache,config->ring,config->ring_bytes,
        config->ring_iova,config->fence,config->fence_bytes,config->fence_iova)))return fail(status);
    steps_=4;
    NativeAdrenoCpInitConfig cp{config->sqe_iova,config->pwrup_reglist_iova,0,generation};
    if((status=cp_.run(&config->mmio,&ring_,&cp,&fence_)))return fail(status);
    /* A started CP is not ready until its init fence is actually observed. The budget is the
     * caller's, and Linux's own is ADRENO_IDLE_TIMEOUT, one second (adreno_gpu.h:188); this class
     * has no production caller yet, so the service's own start is where the constant is applied. */
    const NativeAdrenoRingFence started=ring_.wait(fence_,&config->clock,
        config->start_timeout_us,nullptr);
    if(started!=NativeAdrenoRingFenceComplete)
        return fail(started==NativeAdrenoRingFenceTimeout?kIOReturnTimeout:kIOReturnIOError);
    steps_=5;
    if((status=irq_.attach(&config->mmio)))return fail(status);
    /* The enable set is the family's too: the a7xx set leaves CP_IB1/CP_IB2 masked on an a6xx
     * core, so a submission that completes through an IB interrupt never reports one.  Nothing
     * services the line yet, so it is programmed as zero: a mask nobody clears leaves the
     * level-triggered line high from the first IB onward. */
    if((status=irq_.programMask(nullptr,generation==6,false)))return fail(status);
    steps_=6;
    if(config->time.read32) {
        if((status=timer_.attach(&config->time,NativeAdrenoTimeGmu)))return fail(status);
        /* The bracket is a second window and stays optional: a config that carries no
         * GMU handle still reads the counter, it just cannot wake the domain first. A
         * handle that is half filled was refused before reserve, so anything reaching
         * here either names both directions or names nothing. */
        if(config->gmu.write32) {
            if((status=timer_.attachGmu(&config->gmu)))return fail(status);
        }
        timerTimeOk_=true;
    }
    ready_=true;
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoGpu::stop()
{
    if(!ready_)return kIOReturnNotReady;
    if(ring_.poisoned() || irq_.poisoned() || cp_.poisoned())return kIOReturnBusy;
    if(ring_.outstanding())return kIOReturnBusy;
    IOReturn status=board_.quiesce(board_.cookie);
    quiesced_=status==kIOReturnSuccess;
    if(status) {failed_=true;ready_=false;return status;}
    if(irq_.detach())return fail(kIOReturnIOError);
    if(timerTimeOk_ && timer_.detach())return fail(kIOReturnIOError);
    timerTimeOk_=false;
    if(ring_.detach())return fail(kIOReturnIOError);
    ready_=false;
    return kIOReturnSuccess;
}
