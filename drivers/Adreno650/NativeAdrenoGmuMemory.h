/* SPDX-License-Identifier: MIT */
#ifndef NATIVE_ADRENO_GMU_MEMORY_H
#define NATIVE_ADRENO_GMU_MEMORY_H
#include "NativeAdrenoMemory.h"
#include "NativeAdrenoVm.h"

#include "NativeAdrenoSmmuMemory.h"
/* Backing objects for the GMU cold start, laid out at the fixed IOVAs of the
 * GMU's own address space (0..2 GiB, the lower/TTBR0 region of its context
 * bank, as a6xx_gmu_memory_probe creates it): instruction cache payload, dummy,
 * debug and log buffers, HFI queues, plus the native4K table pages that will
 * translate them (taken on demand, no IOVA). Sizes are the ones the qualified GMU startup uses. All
 * objects are physically contiguous and page aligned; the allocator only
 * assigns addresses and never maps them or touches the SMMU. Any failure
 * releases what it allocated and leaves no layout. */
enum : uint64_t {
    GmuIcacheIova=0x4000, GmuUncachedBase=0x60000000, GmuDebugIova=0x60400000,
    GmuLegacyDebugIova=0x6000c000, GmuApertureBytes=0x80000000
};
struct NativeAdrenoGmuSizes {
    uint64_t icache,dummy,debug,log,hfi;
    /* Where the debug buffer starts. A fixed address is a property of the family, not of the caller:
     * the a650 family puts 28 KiB at 0x60400000, an a630 allocates 16 KiB at the first free page after
     * the dummy, log and HFI spans. */
    uint64_t debug_iova;
};
/* The two profiles a6xx_gmu_memory_probe allocates, by family.
 *
 * a650/a660 (NativeAdrenoGmuDefaultSizes): icache SZ_16M-SZ_16K at 0x04000, dummy SZ_4K at
 * 0x60000000, debug SZ_4K*7 at 0x60400000, log and HFI SZ_16K each. Sizes here are the 16 KiB
 * this port uses for log and HFI rather than SZ_16K's exact value, which is the same number.
 *
 * a630 (NativeAdrenoGmuLegacySizes): a6xx_gmu.c:1644-1645 allocates only the debug buffer for the
 * legacy family, SZ_16K at no fixed address, so drm_mm hands it the first free page of the
 * 0x60000000+0x1000..0x80000000 range; :1651 and :1656 still allocate the log and the HFI queues,
 * and :1624-1629 notes the icache and dcache "may not actually be necessary" for a legacy port.
 *
 * This port keeps all five spans, because Sdm845Gmu.c's validate() requires four page-aligned,
 * non-overlapping spans with nonzero IOVAs and rejects a legacy boot whose debug span is not exactly
 * 16 KiB. It also allocates them in a different order than a6xx_gmu_memory_probe does (dummy, log,
 * HFI, debug rather than icache, dummy, debug, log, HFI), so the legacy debug span lands at
 * GmuLegacyDebugIova = 0x6000c000 where Linux would place it at 0x60004000. The difference is only
 * the address; every span is still inside the aperture, page aligned and disjoint, which is all the
 * firmware is told. */
NativeAdrenoGmuSizes NativeAdrenoGmuDefaultSizes();
NativeAdrenoGmuSizes NativeAdrenoGmuLegacySizes();
/* The profile for a chip id, so a caller that has the id does not have to know the families. The
 * a630 test is adreno_is_a630_family's: major 6, minor 3. */
NativeAdrenoGmuSizes NativeAdrenoGmuSizesForChip(uint32_t chip_id);
struct NativeAdrenoGmuMemoryLayout {
    uint64_t icache_iova,dummy_iova,debug_iova,log_iova,hfi_iova;
    uint64_t end_iova;            /* first address after the whole reservation */
    /* The sizes that produced the layout, so a consumer can verify the objects it is handed
     * against the allocation instead of against a second copy of the numbers. */
    uint64_t icache_bytes,dummy_bytes,debug_bytes,log_bytes,hfi_bytes;
};
class NativeAdrenoGmuAllocator final {
    NativeAdrenoMemory icache_,dummy_,debug_,log_,hfi_;
    NativeAdrenoTablePages tables_;
    NativeAdrenoGmuMemoryLayout layout_{};
    uint64_t handles_[5]{};
    bool ready_=false;
    IOReturn releaseAll();
public:
    NativeAdrenoGmuAllocator()=default;
    ~NativeAdrenoGmuAllocator()=default;
    NativeAdrenoGmuAllocator(const NativeAdrenoGmuAllocator &)=delete;
    NativeAdrenoGmuAllocator &operator=(const NativeAdrenoGmuAllocator &)=delete;
    /* Every size must be a nonzero 4KiB multiple and fit its fixed range. Every page lies below
     * 2^address_bits: the SMMU output size (ID2.OAS) the context will use. */
    IOReturn allocate(const NativeAdrenoGmuSizes &sizes,unsigned address_bits=40);
    /* Map every payload into the VM's lower region at its assigned IOVA with
     * read/write access (icache also privileged and executable). The VM must already be attached with a lower arena
     * covering the reservation. Handles are retained for unmapFrom. */
    IOReturn mapInto(NativeAdrenoVm *vm);
    /* Reverse order unmap; refuses while a mapping has outstanding jobs. */
    IOReturn unmapFrom(NativeAdrenoVm *vm);
    /* Only when every object has been released; on any refusal nothing is
     * destroyed and the caller keeps the quarantined objects alive. */
    IOReturn release();
    bool ready() const {return ready_;}
    const NativeAdrenoGmuMemoryLayout &layout() const {return layout_;}
    NativeAdrenoMemory &icache() {return icache_;}
    NativeAdrenoMemory &dummy() {return dummy_;}
    NativeAdrenoMemory &debug() {return debug_;}
    NativeAdrenoMemory &log() {return log_;}
    NativeAdrenoMemory &hfi() {return hfi_;}
    NativeAdrenoTablePages &tables() {return tables_;}
    const NativeAdrenoMemory &icache() const {return icache_;}
    const NativeAdrenoMemory &dummy() const {return dummy_;}
    const NativeAdrenoMemory &debug() const {return debug_;}
    const NativeAdrenoMemory &log() const {return log_;}
    const NativeAdrenoMemory &hfi() const {return hfi_;}
    const NativeAdrenoTablePages &tables() const {return tables_;}
};
#endif
