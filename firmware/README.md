# Firmware carried by this repository

Two images live here, and only because the kernel has no file system to read them from:

| File | Bytes | SHA-256 |
| --- | --- | --- |
| `a630_gmu.bin` | 32,768 | `b07f90299ff2ae33948fcfd6ed67f53fbd287b5bf85ff2d43db11d4d32c1621f` |
| `a630_sqe.fw` | 31,980 | `34edacb6fdedfbfc07ed5cd1d29b0b57a3543ef5be6ab34a43bd64686826fa1e` |

## Where it came from

Extracted from the device itself, not from a ROM download:

- device `27f4f45d` — OnePlus 6 (enchilada), TWRP recovery, `uid=0`
- path `/vendor/firmware/a630_gmu.bin` and `/vendor/firmware/a630_sqe.fw`, read through the read-only
  `vendor_a` mount
- extraction recorded in `work/tmp/a630-device-fw/manifest.json` in the working tree, together with
  the five sibling blobs (`a630_sqe.fw`, `a630_zap.b00`/`.b01`/`.b02`, `a630_zap.elf`, `a630_zap.mdt`)
  and their hashes

The first sixteen bytes are `80 3f 04 00 09 00 00 00 05 48 80 f3 08 88 05 48` and the last sixteen are
zero, i.e. this is a raw image with no container header — which is what `A6XX_GMU_IMAGE_VER` and the
cold start expect.

## Why they are committed

`Sdm845GmuColdStart` needs the GMU bytes in memory: it checks the image against its 16-byte to 1 MiB
window, copies it into the GMU firmware region and reads every word back. `Sdm845Ufs`'s CP start needs
the SQE bytes for the same reason — it copies them into the SQE ring buffer before it programs
`CP_SQE_INSTR_BASE`. A payload has no file system, so the archive has to carry the data.

The SQE file is not the image. Its first four bytes are a header that Linux strips
(`adreno_fw_create_bo()` allocates `fw->size - 4` and copies `&fw->data[4]`), so the generator commits
the payload's own hash for the 31,976 bytes after it. The payload's first dword is microcode version
`0x016EE187` (1.87); Linux refuses an a630 image below `0x190` unless it carries the patched-nibble
marker, because that gate protects the `WHERE_AM_I` opcode, and this port never emits that opcode.

The ZAP blobs remain absent. They are needed when the secure processor is brought up (`a630_zap.*`),
which does not happen yet; adding them now would put unused binary into the archive.

## How it gets into the archive

The binary is the single source of truth; the C form is generated, never hand-edited:

```
python scripts/gen-gmu-firmware.py            # writes build/enchilada-gmu/Sdm845GmuFirmware.{c,h}
python scripts/gen-gmu-firmware.py --check-only
python scripts/gen-sqe-firmware.py            # writes build/enchilada-gmu/Sdm845SqeFirmware.{c,h}
python scripts/check-gmu-firmware.py          # size, hash, and a parse-back of the generated C
python scripts/check-sqe-firmware.py          # the header strip, both hashes, the version gate
python scripts/check-driver-symbols.py        # the globals the driver declares weak
```

`scripts/build-enchilada-gmu.py` runs both generators before it compiles, so the archive always carries
the bytes of the blobs in this directory. The two checkers parse each generated array back and re-hash
it, which is what catches a generator bug rather than a hand-edit.

## The names the driver looks for

`drivers/Adreno650/NativeAdrenoService.cpp` does not include this header. It declares four globals
weak - `native_adreno_firmware_image` and `native_adreno_firmware_image_size`, plus the same pair for
the SQE - and checks their addresses at run time, because the component has to build without a board.

The generated sources therefore define all four: each image as a link-time alias of its own array (one
object under two names - a second array would double what the payload carries and let the copies
drift) and each size as a `uint64_t`, which is the type the driver declares; a 32-bit definition would
leave it reading four bytes nobody wrote. `Sdm845GmuColdStart` and the CP start copy from them
directly.

`scripts/check-driver-symbols.py` classifies every weak `native_adreno_*` global the driver declares
as supplied by the two generated images or absent by decision (none are absent today), then checks the
types and the definitions on this side. Without it a rename on either side still links and only shows
up as "no embedded GMU firmware in this image" on the device.

## Licensing

This is Qualcomm/AMD device firmware extracted from the phone this port runs on. It is redistributed
here for that single purpose, the same way the vendor partition carries it for the Android build on
the same hardware. It is not covered by the BSD-2-Clause-Patent licence of the sources around it.