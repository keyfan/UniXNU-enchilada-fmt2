/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The GMU firmware rules for this board: how many bytes the image is, and which image it is.
 *
 * NativeAdrenoService.cpp includes this header inside `#if __has_include("ShengGmuSource.h")` and only then defines
 * NATIVE_ADRENO_HAVE_GMU_RULES. That guard is the reason this file matters more than its three constants suggest:
 * with no header present the driver's whole GMU block is compiled out, and a build that looks complete boots nothing
 * and logs nothing. Before this file existed, that is exactly what the Adreno650 half did here.
 *
 * The values are this board's, measured rather than copied from the SM8550 kit: firmware/a630_gmu.bin is 32768 bytes
 * with the SHA-256 below, and the GMU answers a630_gmu's chip id at GENERAL_10 (0x06030001). The SM8550's numbers
 * (a 0xffc000-byte block stream and a different hash) would make NativeAdrenoFirmware::validate() refuse every image,
 * which is the other half of the same silent failure. */
#ifndef SHENG_GMU_SOURCE_H
#define SHENG_GMU_SOURCE_H

/* firmware/a630_gmu.bin, the a630 GMU image scripts/gen-gmu-firmware.py embeds as Sdm845GmuFirmwareImage. */
#define SHENG_GMU_FIRMWARE_BYTES 32768u

/* The same digest the generator pins, so a truncated or substituted image is refused by name rather than by a
 * mysterious HFI timeout. */
static const unsigned char sheng_gmu_firmware_sha256[32] = {
    0xb0, 0x7f, 0x90, 0x29, 0x9f, 0xf2, 0xae, 0x33,
    0x94, 0x8f, 0xcf, 0xd6, 0xed, 0x67, 0xf5, 0x3f,
    0xbd, 0x28, 0x7b, 0x5b, 0xf8, 0x5f, 0xf2, 0xd4,
    0x3d, 0xb1, 0x1d, 0x4d, 0x32, 0xc1, 0x62, 0x1f,
};

#endif
