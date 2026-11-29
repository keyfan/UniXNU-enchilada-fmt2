# Firmware carried by this repository

Only one image lives here today, and only because the kernel has no file system to read it from:

| File | Bytes | SHA-256 |
| --- | --- | --- |
| `a630_gmu.bin` | 32,768 | `b07f90299ff2ae33948fcfd6ed67f53fbd287b5bf85ff2d43db11d4d32c1621f` |

## Where it came from

Extracted from the device itself, not from a ROM download:

- device `27f4f45d` — OnePlus 6 (enchilada), TWRP recovery, `uid=0`
- path `/vendor/firmware/a630_gmu.bin`, read through the read-only `vendor_a` mount
- extraction recorded in `work/tmp/a630-device-fw/manifest.json` in the working tree, together with
  the five sibling blobs (`a630_sqe.fw`, `a630_zap.b00`/`.b01`/`.b02`, `a630_zap.elf`, `a630_zap.mdt`)
  and their hashes

The first sixteen bytes are `80 3f 04 00 09 00 00 00 05 48 80 f3 08 88 05 48` and the last sixteen are
zero, i.e. this is a raw image with no container header — which is what `A6XX_GMU_IMAGE_VER` and the
cold start expect.

## Why it is committed and why it is only the one image

`Sdm845GmuColdStart` needs the bytes in memory: it checks the image against its 16-byte to 1 MiB
window, copies it into the GMU firmware region and reads every word back. A payload has no file system,
so the archive has to carry the data.

The SQE and ZAP blobs are deliberately absent. They are only needed once the GPU ring is submitted
(`a630_sqe.fw`) or the secure processor is brought up (`a630_zap.*`), and neither happens yet. Adding
them now would put 40 KiB of unused binary into the archive and make the diff look bigger than the
work.

## How it gets into the archive

The binary is the single source of truth; the C form is generated, never hand-edited:

```
python scripts/gen-gmu-firmware.py            # writes build/enchilada-gmu/Sdm845GmuFirmware.{c,h}
python scripts/gen-gmu-firmware.py --check-only
python scripts/check-gmu-firmware.py          # size, hash, and a parse-back of the generated C
python scripts/check-driver-symbols.py        # the globals the driver declares weak
```

`scripts/build-enchilada-gmu.py` runs the generator before it compiles, so the archive always carries
the bytes of the blob in this directory. `scripts/check-gmu-firmware.py` parses the generated array
back and re-hashes it, which is what catches a generator bug rather than a hand-edit.

## The names the driver looks for

`drivers/Adreno650/NativeAdrenoService.cpp` does not include this header. It declares four globals
weak - `native_adreno_firmware_image` and `native_adreno_firmware_image_size`, plus the same pair for
the SQE - and checks their addresses at run time, because the component has to build without a board.

The generated source therefore defines the first two: the image as a link-time alias of
`Sdm845GmuFirmwareImage` (one 32 KiB object under two names - a second array would double what the
payload carries and let the copies drift) and the size as a `uint64_t`, which is the type the driver
declares; a 32-bit definition would leave it reading four bytes nobody wrote. The SQE pair stays
undefined on purpose: the driver's `sqe_bytes` guard is zero when the symbols are absent, so nothing
tries to copy an image that is not there.

`scripts/check-driver-symbols.py` classifies every weak `native_adreno_*` global the driver declares
as supplied or absent, then checks the types and the definitions on this side. Without it a rename on
either side still links and only shows up as "no embedded GMU firmware in this image" on the device.

## Licensing

This is Qualcomm/AMD device firmware extracted from the phone this port runs on. It is redistributed
here for that single purpose, the same way the vendor partition carries it for the Android build on
the same hardware. It is not covered by the BSD-2-Clause-Patent licence of the sources around it.