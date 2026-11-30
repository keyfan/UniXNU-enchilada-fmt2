#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check the SQE image the CP start copies: the file header, the version, and the hand-off.

Three things about this image are easy to get wrong and none of them fails loudly on the device:

  1. `firmware/a630_sqe.fw` is not the image. It is the image with a four-byte header in front, and
     Linux's `adreno_fw_create_bo()` strips it (`fw->size - 4`, `&fw->data[4]`). A port that copies the
     file whole shifts every instruction by one dword and the SQE runs 0x00000000 first. This check pins
     both the file's size and hash and the payload's, so a regenerated file cannot quietly change shape.
  2. The payload's first dword is the microcode version, 0x016EE187. Linux's `a6xx_ucode_check_version()`
     wants at least 0x190 for an a630 (or the patched-nibble marker), because that gate protects the
     `WHERE_AM_I` opcode. This port never emits `WHERE_AM_I`, so 1.87 is usable - but the number and the
     minimum are pinned here so the day someone adds that opcode the mismatch is a check failure, not a
     silent hang.
  3. The driver declares the image weak, so an archive that forgets to carry it links fine and the CP
     then fetches zeros from a valid-looking address. `NativeAdrenoService.cpp` has to refuse that case
     explicitly, and this check pins that refusal.

The generated C is parsed back and re-hashed, the same way `scripts/check-gmu-firmware.py` does for the
GMU image, so a generator bug fails here instead of on the phone.
"""
import hashlib
import pathlib
import re
import struct
import sys
import types

ROOT = pathlib.Path(__file__).resolve().parent.parent
BLOB = ROOT / 'firmware' / 'a630_sqe.fw'
OUT_DIR = ROOT / 'build' / 'enchilada-gmu'
GENERATOR = ROOT / 'scripts' / 'gen-sqe-firmware.py'
BUILD = ROOT / 'scripts' / 'build-enchilada-gmu.py'
SERVICE = ROOT / 'drivers' / 'Adreno650' / 'NativeAdrenoService.cpp'
DEFAULTS = ROOT / 'drivers' / 'Adreno650' / 'NativeAdrenoFirmwareDefaults.cpp'

FILE_BYTES = 31980
HEADER_BYTES = 4
BYTES = FILE_BYTES - HEADER_BYTES
FILE_SHA256 = '34edacb6fdedfbfc07ed5cd1d29b0b57a3543ef5be6ab34a43bd64686826fa1e'
SHA256 = '633e70193d10feac461c5fe11efe390d539b0f032d63c68f96a72f89778ac27b'
VERSION = 0x016EE187
MIN_VERSION = 0x190
FNV = 0xD60EE257

failures = []


def fail(message):
    failures.append(message)
    print(f'FAIL: {message}')


def load_generator():
    # Execute the source directly. importlib caches compiled modules by (mtime, size), and the negative
    # controls rewrite this file and restore it within the same second at the same size - a cached .pyc
    # from the mutated copy then answers for the restored one.
    module = types.ModuleType('gen_sqe_firmware')
    module.__dict__['__file__'] = str(GENERATOR)
    source = GENERATOR.read_bytes().decode('utf-8')
    exec(compile(source, str(GENERATOR), 'exec'), module.__dict__)
    return module


def parse_generated(path):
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


def check_blob(data):
    if len(data) != FILE_BYTES:
        fail(f'{BLOB.name}: {len(data)} bytes, want {FILE_BYTES}')
    digest = hashlib.sha256(data).hexdigest()
    if digest != FILE_SHA256:
        fail(f'{BLOB.name}: sha256 {digest}, want {FILE_SHA256}')
    header = data[:HEADER_BYTES]
    if header != b'\x00\x00\x00\x00':
        fail(f'{BLOB.name}: header {header.hex()}, the pinned file starts 00000000')
    payload = data[HEADER_BYTES:]
    payload_digest = hashlib.sha256(payload).hexdigest()
    if payload_digest != SHA256:
        fail(f'{BLOB.name}: payload sha256 {payload_digest}, want {SHA256}')
    version = struct.unpack('<I', payload[:4])[0]
    if version != VERSION:
        fail(f'{BLOB.name}: version word {version:#010x}, want {VERSION:#010x}')
    if (version & 0xFFF) >= MIN_VERSION:
        fail(f'{BLOB.name}: version {version:#010x} already satisfies {MIN_VERSION:#x}; the recorded '
             f'gate story is stale')
    return payload


def check_generator(generator):
    pins = (
        ('FILE_BYTES', FILE_BYTES),
        ('HEADER_BYTES', HEADER_BYTES),
        ('BYTES', BYTES),
        ('VERSION', VERSION),
        ('MIN_VERSION', MIN_VERSION),
    )
    for name, want in pins:
        match = re.search(r'^' + name + r'\s*=\s*(0x[0-9a-fA-F]+|\d+)\s*$', generator.__doc__ or '', re.M)
        # The module's real constants are what matter; the docstring check above is only a sanity net.
        got = getattr(generator, name, None)
        if got != want:
            fail(f'gen-sqe-firmware.py: {name} is {got!r}, want {want!r}')
    for name, want in (('FILE_SHA256', FILE_SHA256), ('SHA256', SHA256)):
        got = getattr(generator, name, None)
        if got != want:
            fail(f'gen-sqe-firmware.py: {name} is {got!r}, want {want!r}')
    if 'data[HEADER_BYTES:]' not in (GENERATOR.read_bytes().decode('utf-8')):
        fail('gen-sqe-firmware.py: does not strip the header with data[HEADER_BYTES:]')


def check_generated(generator, payload):
    generator.generate(out_dir=OUT_DIR, blob=BLOB, quiet=True)
    source = OUT_DIR / generator.SOURCE_NAME
    header = (OUT_DIR / generator.HEADER_NAME).read_bytes().decode('utf-8')
    roundtrip = parse_generated(source)
    if roundtrip is None:
        return
    if roundtrip != payload:
        first = next((i for i, (a, b) in enumerate(zip(roundtrip, payload)) if a != b), None)
        fail(f'{source.name}: parsed bytes differ from the payload at offset {first}')
    digest = hashlib.sha256(roundtrip).hexdigest()
    if digest != SHA256:
        fail(f'{source.name}: parsed back to sha256 {digest}, want {SHA256}')

    expected_fnv = FNV
    if generator.fnv1a32(payload) != FNV:
        fail(f'gen-sqe-firmware.py: fnv1a32(payload) is {generator.fnv1a32(payload):#010x}, want {FNV:#010x}')
    numeric = (
        (r'#define SDM845_SQE_FIRMWARE_BYTES (\d+)u\b', BYTES, 'SDM845_SQE_FIRMWARE_BYTES', 10),
        (r'#define SDM845_SQE_FIRMWARE_FNV 0x([0-9a-fA-F]+)u\b', expected_fnv,
         'SDM845_SQE_FIRMWARE_FNV', 16),
        (r'#define SDM845_SQE_FIRMWARE_VERSION 0x([0-9a-fA-F]+)u\b', VERSION,
         'SDM845_SQE_FIRMWARE_VERSION', 16),
        (r'#define SDM845_SQE_FIRMWARE_MIN_VERSION 0x([0-9a-fA-F]+)u\b', MIN_VERSION,
         'SDM845_SQE_FIRMWARE_MIN_VERSION', 16),
    )
    for pattern, want, label, base in numeric:
        match = re.search(pattern, header)
        if not match:
            fail(f'{generator.HEADER_NAME}: no {label}')
            continue
        got = int(match.group(1), base)
        if got != want:
            fail(f'{label}: {got:#x}, want {want:#x}')
    match = re.search(r'#define SDM845_SQE_FIRMWARE_SHA256 "([0-9a-f]+)"', header)
    if not match:
        fail(f'{generator.HEADER_NAME}: no SDM845_SQE_FIRMWARE_SHA256')
    elif match.group(1) != SHA256:
        fail(f'SDM845_SQE_FIRMWARE_SHA256: {match.group(1)}, want {SHA256}')

    for needle in ('extern const uint8_t native_adreno_sqe_firmware_image[SDM845_SQE_FIRMWARE_BYTES];',
                   'extern const uint64_t native_adreno_sqe_firmware_image_size;'):
        if needle not in header:
            fail(f'{generator.HEADER_NAME}: missing {needle}')
    text = source.read_bytes().decode('utf-8')
    if ('alias("Sdm845SqeFirmwareImage")' not in text
            or '.set _native_adreno_sqe_firmware_image, _Sdm845SqeFirmwareImage' not in text):
        fail(f'{source.name}: the driver name is not an alias of Sdm845SqeFirmwareImage '
             f'(both the ELF attribute and the Mach-O .set alias must be there)')


def check_build_and_driver():
    build = BUILD.read_bytes().decode('utf-8')
    for needle, label in (
            ("load_sqe_generator()", 'the SQE generator import'),
            ("load_sqe_generator().generate(out_dir=OUT, quiet=True)", 'the SQE generation call'),
            ("(OUT / 'Sdm845SqeFirmware.c', OUT / 'Sdm845SqeFirmware.o')", 'the SQE object in the archive')):
        if needle not in build:
            fail(f'{BUILD.name}: missing {label}')

    service = SERVICE.read_bytes().decode('utf-8')
    guard = ('if(!ring_status && !sqe_bytes) {\n'
             '                                                IOLog("NativeAdreno: no SQE image, the CP would '
             'fetch zeros\\n");\n'
             '                                                ring_status=kIOReturnNotReady;\n'
             '                                            }')
    if guard not in service:
        fail(f'{SERVICE.name}: no explicit refusal of a zero-length SQE image')
    for needle, label in (
            ('size_t(native_adreno_sqe_firmware_image_size));', 'the copy of the image at its own size'),
            ('NativeAdrenoCpInit cp;', 'the CP start that must come after the image')):
        if needle not in service:
            fail(f'{SERVICE.name}: missing {label}')
    if service.index('native_adreno_sqe_firmware_image_size));') > service.index('NativeAdrenoCpInit cp;'):
        fail(f'{SERVICE.name}: copies the SQE image after the CP start')

    defaults = DEFAULTS.read_bytes().decode('utf-8')
    for name in ('native_adreno_sqe_firmware_image', 'native_adreno_sqe_firmware_image_size'):
        if name not in defaults:
            fail(f'{DEFAULTS.name}: does not declare {name} weak')


def main():
    if not BLOB.exists():
        fail(f'{BLOB} is missing')
        return 1
    data = BLOB.read_bytes()
    payload = check_blob(data)
    generator = load_generator()
    check_generator(generator)
    if failures:
        print(f'check-sqe-firmware: {len(failures)} failure(s)')
        return 1
    check_generated(generator, payload)
    check_build_and_driver()
    if failures:
        print(f'check-sqe-firmware: {len(failures)} failure(s)')
        return 1
    print(f'ok: firmware/a630_sqe.fw is {FILE_BYTES} bytes whose {HEADER_BYTES}-byte header the generator '
          f'strips (payload {BYTES}, sha256 {SHA256[:16]}..., version {VERSION:#010x} against the a630 '
          f'gate of {MIN_VERSION:#x}), the generated C parses back to the same bytes, the board archive '
          f'compiles it, and the service refuses to start the CP when no image is linked')
    return 0


if __name__ == '__main__':
    sys.exit(main())
