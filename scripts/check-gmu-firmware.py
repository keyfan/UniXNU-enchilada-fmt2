#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check the firmware image the archive carries: one committed blob, one derived C form.

The GPU cold start copies the a630 GMU image into the GMU's memory and reads every word back, so the
bytes have to be right. There are two ways to get them wrong and only one of them is visible in a
diff: editing the generated C by hand, or regenerating it from a blob that changed underneath it.

This check closes both:

  1. firmware/a630_gmu.bin is exactly the pinned size and SHA-256,
  2. scripts/gen-gmu-firmware.py regenerates the C form, and that C form parsed back hashes to the
     same SHA-256 as the blob - a generator that drops the last partial line, or emits `0x` values
     that the parser has to guess about, fails here instead of on the device,
  3. the derived constants in the generated header (bytes, FNV-1a, SHA-256 string) match the blob,
  4. the host test still pins the same image: the SHA-256 literal, the size and the first sixteen
     bytes in package/test_sdm845gmufirmware.c agree with the blob, so the test cannot be relaxed to
     whatever the generator currently emits,
  5. the image and the loader still agree on how the image is loaded: the a630 is legacy
     (a6xx_gmu.c:1640), so the file is copied whole into GMU_CM3_ITCM_START and never walked as a
     stream of {addr, size, type, value} records. A file that starts with Thumb code and a loader that
     tries to read a record header only fail together on the device, so both ends are pinned here.
"""
import hashlib
import pathlib
import re
import struct
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import importlib.util

ROOT = pathlib.Path(__file__).resolve().parent.parent
BLOB = ROOT / 'firmware' / 'a630_gmu.bin'
OUT_DIR = ROOT / 'build' / 'enchilada-gmu'
TEST = ROOT / 'package' / 'test_sdm845gmufirmware.c'
LOADER = ROOT / 'package' / 'Sdm845Gmu.c'
BOARD = ROOT / 'package' / 'Sdm845GmuBoardConfig.c'
LOADER_TEST = ROOT / 'package' / 'test_sdm845gmu.c'
GENERATOR = ROOT / 'scripts' / 'gen-gmu-firmware.py'

BYTES = 32768
SHA256 = 'b07f90299ff2ae33948fcfd6ed67f53fbd287b5bf85ff2d43db11d4d32c1621f'
# The legacy branch refuses anything above this: the 32768 bytes from GMU_CM3_ITCM_START run through DTCM.
LEGACY_LIMIT = 0x8000
# The real file's first two words: an initial stack pointer and a reset entry, not a record header.
FIRST_WORDS = (0x00043F80, 0x00000009)

failures = []


def fail(message):
    failures.append(message)
    print(f'FAIL: {message}')


def load_generator():
    spec = importlib.util.spec_from_file_location('gen_gmu_firmware', GENERATOR)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def parse_generated(path):
    """The bytes as they appear in the generated array, nothing inferred from the source."""
    text = path.read_bytes().decode('utf-8')
    start = text.find('= {')
    end = text.find('};', start)
    if start < 0 or end < 0:
        fail(f'{path.name}: no array initializer')
        return None
    body = text[start + 3:end]
    tokens = re.findall(r'0x([0-9a-fA-F]+)', body)
    values = []
    for token in tokens:
        if len(token) > 2:
            fail(f'{path.name}: token 0x{token} is wider than one byte')
        values.append(int(token, 16))
    if len(values) != BYTES:
        fail(f'{path.name}: initializer holds {len(values)} bytes, want {BYTES}')
    return bytes(values)


def check_pinned_blob(blob_bytes):
    if len(blob_bytes) != BYTES:
        fail(f'{BLOB.name}: {len(blob_bytes)} bytes, want {BYTES}')
    digest = hashlib.sha256(blob_bytes).hexdigest()
    if digest != SHA256:
        fail(f'{BLOB.name}: sha256 {digest}, want {SHA256}')


def check_generated(generator, blob_bytes):
    generator.generate(out_dir=OUT_DIR, blob=BLOB, quiet=True)
    source = OUT_DIR / generator.SOURCE_NAME
    header = (OUT_DIR / generator.HEADER_NAME).read_bytes().decode('utf-8')

    roundtrip = parse_generated(source)
    if roundtrip is None:
        return
    digest = hashlib.sha256(roundtrip).hexdigest()
    if digest != hashlib.sha256(blob_bytes).hexdigest():
        fail(f'{source.name}: parsed back to sha256 {digest}, blob is {SHA256}')
    if roundtrip != blob_bytes:
        first = next((i for i, (a, b) in enumerate(zip(roundtrip, blob_bytes)) if a != b), None)
        fail(f'{source.name}: parsed bytes differ from the blob at offset {first}')

    expected_fnv = generator.fnv1a32(blob_bytes)
    for pattern, want, label in (
            (r'#define SDM845_GMU_FIRMWARE_BYTES (\d+)u\b', BYTES, 'SDM845_GMU_FIRMWARE_BYTES'),
            (r'#define SDM845_GMU_FIRMWARE_FNV 0x([0-9a-fA-F]+)u\b', expected_fnv, 'SDM845_GMU_FIRMWARE_FNV'),
            (r'#define SDM845_GMU_FIRMWARE_SHA256 "([0-9a-f]+)"', SHA256, 'SDM845_GMU_FIRMWARE_SHA256')):
        match = re.search(pattern, header)
        if not match:
            fail(f'{generator.HEADER_NAME}: no {label}')
            continue
        got = match.group(1)
        if label == 'SDM845_GMU_FIRMWARE_SHA256':
            if got != want:
                fail(f'{label}: {got}, want {want}')
        elif int(got, 16 if label.endswith('FNV') else 10) != want:
            fail(f'{label}: {got}, want {want:#x}' if label.endswith('FNV') else f'{label}: {got}, want {want}')


def check_test_pins(blob_bytes):
    text = TEST.read_bytes().decode('utf-8')
    if SHA256 not in text:
        fail(f'{TEST.name}: does not pin sha256 {SHA256[:16]}...')
    if 'SDM845_GMU_FIRMWARE_BYTES, 32768u' not in text:
        fail(f'{TEST.name}: does not assert the image is 32768 bytes')
    if 'Sdm845GmuFirmwareImageSize' not in text:
        fail(f'{TEST.name}: does not read the generated size symbol')

    # kFirst16 is the edge pin; the array may be wrapped, so compare the bytes, not the formatting.
    match = re.search(r'kFirst16\[16\]\s*=\s*\{(.*?)\}', text, re.S)
    if not match:
        fail(f'{TEST.name}: no kFirst16 edge pin')
        return
    pinned = [int(token, 16) for token in re.findall(r'0x([0-9a-fA-F]{2})\b', match.group(1))]
    if pinned != list(blob_bytes[:16]):
        fail(f'{TEST.name}: kFirst16 is {bytes(pinned).hex()}, the blob starts {blob_bytes[:16].hex()}')


def check_loader_path(blob_bytes):
    """The image's form and the code that loads it have to be the same story."""
    words = struct.unpack('<2I', blob_bytes[:8])
    if words != FIRST_WORDS:
        fail(f'{BLOB.name}: starts {words[0]:#010x} {words[1]:#010x}, the a630 image starts '
             f'{FIRST_WORDS[0]:#010x} {FIRST_WORDS[1]:#010x} - a record header there would mean this is not the '
             f'bulk-copy image the loader expects')
    if BYTES > LEGACY_LIMIT:
        fail(f'the image is {BYTES} bytes, the legacy copy holds at most {LEGACY_LIMIT}')

    loader = LOADER.read_bytes().decode('utf-8')
    for needle, label in (
            ('GMU_CM3_ITCM_START + (uint32_t)(at / 4)', 'bulk copy into GMU_CM3_ITCM_START'),
            ('c->firmware_bytes > 0x8000', 'size refusal at 0x8000'),
            ('if (!c->legacy &&', 'a650 geometry gate that a legacy image skips'),
            ('if (c->legacy) {', 'legacy boot tail'),
            ('OOB_GPU_SET_REQUEST_LEGACY', 'legacy out-of-band request bits'),
            ('SPTPRAC_POWER_ON', 'SPTPRAC power-on step'),
            ('if (status == Sdm845GmuTimeout) status = Sdm845GmuSuccess;',
             'rule that a SPTPRAC timeout does not fail the boot')):
        if needle not in loader:
            fail(f'{LOADER.name}: no {label}')

    board = BOARD.read_bytes().decode('utf-8')
    if 'out->legacy = 1;' not in board:
        fail(f'{BOARD.name}: does not declare the a630 image legacy')

    test = LOADER_TEST.read_bytes().decode('utf-8')
    if f'{FIRST_WORDS[0]:#010x}u' not in test:
        fail(f'{LOADER_TEST.name}: does not pin the first word of the real image ({FIRST_WORDS[0]:#010x})')
    if 'result.blocks == 0' not in test:
        fail(f'{LOADER_TEST.name}: does not assert the legacy load plans no blocks')
    if 'expect_power_gx_legacy' not in test:
        fail(f'{LOADER_TEST.name}: does not drive the legacy out-of-band pair through PowerGx')
    if 'fake.sptprac_never_ready = 1;' not in test:
        fail(f'{LOADER_TEST.name}: does not run the SPTPRAC-timeout case the tail has to swallow')


def main():
    generator = load_generator()
    if not BLOB.exists():
        fail(f'{BLOB} is missing')
        return 1
    blob_bytes = BLOB.read_bytes()
    check_pinned_blob(blob_bytes)
    if failures:
        return 1
    check_generated(generator, blob_bytes)
    check_test_pins(blob_bytes)
    check_loader_path(blob_bytes)
    if failures:
        print(f'check-gmu-firmware: {len(failures)} failure(s)')
        return 1
    print(f'ok: {BLOB.name} is {BYTES} bytes with sha256 {SHA256[:16]}..., the generated C parses back '
          f'to the same bytes, the host test pins the same image, and the loader copies it whole into ITCM '
          f'because the a630 is legacy')
    return 0


if __name__ == '__main__':
    sys.exit(main())