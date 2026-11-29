/* SPDX-License-Identifier: MIT */
#include "NativeAdrenoGmuConfig.h"
#include <IOKit/IOLib.h>
/* The sizes come from the layout the allocator recorded, not from a second copy of the numbers here.
 *
 * That copy is what made the a650 profile invisible: this file used to demand DebugBytes=0x7000 and
 * icache 0xffc000 no matter which family had been allocated, so an a630 profile would have been
 * refused here before the board ever saw it. The allocator now owns the profile and the layout
 * reports what it actually reserved. */
static bool matches(const NativeAdrenoMemory &memory,uint64_t bytes,uint64_t iova,
    ShengGmuMemory *out)
{
    if(!memory.mapping() || memory.bytes()!=size_t(bytes) || memory.spanCount()!=1)
        return false;
    out->cpu=static_cast<volatile uint32_t *>(memory.mapping());
    out->bytes=size_t(bytes);
    out->iova=iova;
    return true;
}
IOReturn NativeAdrenoAssembleGmuConfig(const NativeAdrenoFirmwareView *firmware,
    const NativeAdrenoGmuAllocator *allocator,uint32_t chip_id,unsigned poll_budget,
    ShengGmuConfig *config)
{
    if(!config)return kIOReturnBadArgument;
    *config={};
    if(!firmware || !firmware->bytes || !firmware->length || !allocator ||
        !allocator->ready() || !chip_id || !poll_budget || poll_budget>1024)
        return kIOReturnBadArgument;
    const NativeAdrenoGmuMemoryLayout &layout=allocator->layout();
    ShengGmuConfig built{};
    if(!matches(allocator->icache(),layout.icache_bytes,layout.icache_iova,&built.icache) ||
        !matches(allocator->dummy(),layout.dummy_bytes,layout.dummy_iova,&built.dummy) ||
        !matches(allocator->debug(),layout.debug_bytes,layout.debug_iova,&built.debug) ||
        !matches(allocator->log(),layout.log_bytes,layout.log_iova,&built.log) ||
        !matches(allocator->hfi(),layout.hfi_bytes,layout.hfi_iova,&built.hfi))
        return kIOReturnBadArgument;
    built.chip_id=chip_id;
    built.firmware=firmware->bytes;
    built.firmware_bytes=firmware->length;
    built.poll_budget=poll_budget;
    *config=built;
    return kIOReturnSuccess;
}
