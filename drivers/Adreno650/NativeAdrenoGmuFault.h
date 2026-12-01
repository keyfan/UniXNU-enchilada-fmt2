/* SPDX-License-Identifier: MIT */
#ifndef NATIVE_ADRENO_GMU_FAULT_H
#define NATIVE_ADRENO_GMU_FAULT_H
#include <stddef.h>
#include <stdint.h>

/* The two words a6xx_gmu_resume() unmasks before it enables the interrupt:
 * A6XX_GMU_IRQ_MASK is WDOG_BITE | FENCE_ERR | HOST_AHB_BUS_ERROR (0x29, the AO
 * host interrupt status) and A6XX_HFI_IRQ_MASK is CM3_FAULT (1 << 23, the
 * GMU2HOST interrupt info). A cold start that fails on the handset has nothing
 * else to say why, so these are turned into the names the masks are written in
 * rather than left as two more numbers in a log line nobody can act on. */
constexpr uint32_t NativeAdrenoGmuAoFatalMask=0x29u;
constexpr uint32_t NativeAdrenoGmuCm3FatalMask=1u<<23;

/* Enough for every name in both tables plus an " other-0x…" tail and the terminator. */
constexpr size_t NativeAdrenoGmuFaultTextBytes=96;

/* Write the fatal bits set in an AO host interrupt status as '+'-joined names
 * ("none" for zero, and " other-0x…" for bits the mask does not name). Returns
 * the number of bytes written without the terminator, or 0 when out is null or
 * bytes is 0; the text is always terminated when it fits, and truncated (still
 * terminated) when it does not. */
size_t NativeAdrenoGmuAoFaultText(uint32_t status,char *out,size_t bytes);

/* The same for a GMU2HOST interrupt info word. */
size_t NativeAdrenoGmuCm3FaultText(uint32_t status,char *out,size_t bytes);
#endif
