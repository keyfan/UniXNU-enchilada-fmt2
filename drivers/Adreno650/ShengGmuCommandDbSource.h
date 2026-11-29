/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Where this board's command DB is, for the one place the driver maps it by address.
 *
 * NativeAdrenoService.cpp includes this header inside `#if __has_include("ShengGmuCommandDbSource.h")` and only then
 * defines NATIVE_ADRENO_HAVE_COMMAND_DB, which guards the whole command-DB-to-cold-start block. Without it the driver
 * compiles and boots nothing.
 *
 * BASE is inferred, not measured, and the inference is worth writing down because it is the weakest number in this
 * directory. The live FDT's /soc/qcom,cmd-db@861e0000 declares `reg = <0xc3f000c 0x8>` — one address and eight bytes,
 * where the table's header alone is 144 — so its reg cannot be the window. The node's unit address, 0x861e0000, is the
 * only address it publishes, and it lies inside the board's removed@85fc0000 carve-out (0x85fc0000 + 0x4b40000), the
 * window the vendor kernel hides from itself and leaves to firmware, which is where a firmware-published table
 * belongs. That is consistent, not proven: the first thing to check on hardware is that the eight-byte table magic
 * appears at this address (see the FDT-read procedure in MIGRATION.md).
 *
 * BYTES is upstream's aop-cmd-db-mem extent (sdm845.dtsi:792, `reg = <0x0 0x85fe0000 0 0x20000>`), used here as an
 * upper bound for the same AOP-published table on a vendor firmware that moved it. Nothing on the device states a
 * size. Over-stating it is safe because Sdm845CmdDb refuses every read outside the region it was attached with and
 * every entry whose extent leaves it; under-stating it would truncate the table. */
#ifndef SHENG_GMU_COMMAND_DB_SOURCE_H
#define SHENG_GMU_COMMAND_DB_SOURCE_H

#define SHENG_GMU_COMMAND_DB_BASE  0x861E0000u
#define SHENG_GMU_COMMAND_DB_BYTES 0x00020000u

#endif
