#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check that the firmware this board builds carries the five modules it boots through.

The pinned Mu-Silicium checkout ships `Platforms/OnePlus/enchiladaPkg` -- display, UFS, USB --
but not the boot path: no boot manager application, no driver that publishes its boot option, no
XNU loader, and no block device for the boot image ramdisk.  The format-1 repository patched the
checkout at build time; this repository inherited the `preflight` hook and never ported the patch,
so every CI-built boot image reached BDS with nothing to run and came back to fastboot in four
seconds with no menu and no kernel execution.

This checker holds both halves of the fix:

  * the source: board.toml runs `scripts/patch-firmware.py` before EDK II, and that script names
    all five modules and can prove itself with `--selftest`;
  * the artifact: with `UNIXNU_BOOT_IMAGE` (or --image), the firmware volume inside a produced
    boot image contains those five modules by their FFS UI names -- `UniXNU`, `UniXNUDxe`,
    `DarwinBoot`, `EnchiladaBootMemoryDxe`.

The image half is what the old check could not do: a comparison of the working 2026-12-01 image
with the broken one found the four modules missing from the latter and nothing else that mattered.
"""
from __future__ import annotations

import argparse
import importlib.util
import lzma
import os
import re
import struct
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path
import zlib

ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / 'board.toml'
PATCHER = ROOT / 'scripts/patch-firmware.py'
MODULES = ('UniXNU', 'UniXNUDxe', 'DarwinBoot', 'EnchiladaBootMemoryDxe', 'EnchiladaPanicRelayDxe')
# The INF path that has to appear in a patcher edit for each UI name.  Checking the path rather
# than the bare name is the difference between "the word is somewhere in the file" and "this
# module is added to a package or a flash map".
MODULE_INF = {
    'UniXNU': 'UniXNUPkg/Application/UniXNU/UniXNU.inf',
    'UniXNUDxe': 'UniXNUPkg/Driver/UniXNUDxe/UniXNUDxe.inf',
    'DarwinBoot': 'DarwinBootPkg/Driver/DarwinBoot.inf',
    'EnchiladaBootMemoryDxe': 'enchiladaPkg/Drivers/EnchiladaBootMemoryDxe/EnchiladaBootMemoryDxe.inf',
    'EnchiladaPanicRelayDxe': 'enchiladaPkg/Drivers/EnchiladaPanicRelayDxe/EnchiladaPanicRelayDxe.inf',
}
PATCH_ENTRY = 'scripts/patch-firmware.py'

FFS_TYPES = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F}
SECTION_UI = 0x15
FV_IMAGE = 0x0B


def read(path, label, problems):
    try:
        return path.read_text(encoding='utf-8')
    except OSError as error:
        problems.append(f'{label}: {error}')
        return ''


def inflate(field: bytes) -> bytes:
    """Every concatenated gzip member of the kernel field, ignoring trailing padding."""
    out = bytearray()
    rest = field
    while rest[:2] == b"\x1f\x8b":
        member = zlib.decompressobj(16 + zlib.MAX_WBITS)
        out += member.decompress(rest) + member.flush()
        rest = member.unused_data
    return bytes(out)


def kernel_field(image):
    """The bytes Android stores as `kernel`: a gzip stream of the firmware volume."""
    data = image.read_bytes()
    if data[:8] != b'ANDROID!':
        raise ValueError(f'{image}: no ANDROID! magic')
    kernel_size = struct.unpack_from('<I', data, 8)[0]
    page = struct.unpack_from('<I', data, 8 + 7 * 4)[0]
    return data[page:page + kernel_size]


def ffs_files(blob, base, length):
    """(offset, type, size) of every FFS file, stopping at the first non-file."""
    files = []
    cursor = base + 0x38
    while cursor < base + 0x200 and blob[cursor + 18] not in FFS_TYPES:
        cursor += 8
    while cursor + 24 <= base + length:
        kind = blob[cursor + 18]
        size = int.from_bytes(blob[cursor + 20:cursor + 23], 'little')
        if kind not in FFS_TYPES or size < 24 or cursor + size > base + length:
            break
        files.append((cursor, kind, size))
        cursor = (cursor + size + 7) & ~7
    return files


def ui_name(blob, start, size):
    """The UTF-16 UI name from the first UI section of an FFS file, or None."""
    cursor, end = start + 24, start + size
    while cursor + 4 <= end:
        at = start + (cursor - start)
        section_size = int.from_bytes(blob[at:at + 3], 'little')
        section_type = blob[at + 3]
        if section_size < 4 or at + section_size > end:
            return None
        if section_type == SECTION_UI:
            body = blob[at + 4:at + section_size]
            return body.decode('utf-16-le').rstrip('\x00')
        # Alignment: the next section starts at the next 4-byte boundary inside the file.
        cursor = (at + section_size + 3) & ~3
    return None


def unpack_volume(blob):
    """Decompress the FV_IMAGE section the boot firmware volume starts with."""
    at = blob.find(b'_FVH')
    if at < 40:
        raise ValueError('no _FVH in the kernel field')
    base = at - 40
    length = int.from_bytes(blob[base + 0x20:base + 0x28], 'little')
    for cursor, kind, size in ffs_files(blob, base, length):
        if kind != FV_IMAGE:
            continue
        section = cursor + 24
        section_size = int.from_bytes(blob[section:section + 3], 'little')
        payload = blob[section + 4:section + section_size]
        data_offset = int.from_bytes(payload[16:18], 'little')
        body = payload[data_offset - 4:]
        props, dict_size = body[0], int.from_bytes(body[1:5], 'little')
        filters = [{'id': lzma.FILTER_LZMA1, 'lc': props % 9, 'lp': (props // 9) % 5,
                    'pb': props // 45, 'dict_size': dict_size}]
        return lzma.LZMADecompressor(format=lzma.FORMAT_RAW, filters=filters).decompress(body[13:])
    raise ValueError('the firmware volume has no FV_IMAGE section')


def module_names(data: bytes):
    """UI names of every FFS file in the uncompressed DXE volume."""
    at = data.find(b'_FVH')
    if at < 40:
        raise ValueError('no _FVH in the decompressed volume')
    base = at - 40
    length = int.from_bytes(data[base + 0x20:base + 0x28], 'little')
    names = []
    for cursor, _kind, size in ffs_files(data, base, length):
        name = ui_name(data, cursor, size)
        if name:
            names.append(name)
    return names


def check_source(board, problems):
    firmware = board.get('firmware', {})
    preflight = firmware.get('preflight', [])
    if PATCH_ENTRY not in preflight:
        problems.append(f'board.toml [firmware] preflight is {preflight!r}, not [{PATCH_ENTRY!r}]: '
                        'nothing patches the five boot-path modules into the checkout')
    if not PATCHER.is_file():
        problems.append(f'{PATCH_ENTRY} is missing')
        return
    text = read(PATCHER, PATCH_ENTRY, problems)
    # The names have to be in the EDITS, not just somewhere in the file: a module named only in
    # a comment is a module that never reaches the checkout.  The patcher is imported and its
    # table is read, so renaming the text of one edit is visible here.
    try:
        spec = importlib.util.spec_from_file_location('patch_firmware', PATCHER)
        patcher = importlib.util.module_from_spec(spec)
        # Compile the source here rather than letting the loader consult __pycache__: a stale .pyc
        # whose size and timestamp happen to match (a rename of equal length) otherwise hides the
        # edit this check exists to see.
        exec(compile(PATCHER.read_text(encoding='utf-8'), str(PATCHER), 'exec'), patcher.__dict__)
        edited = {}
        for name, _original, replacement, _marker in patcher.EDITS:
            for module, inf in MODULE_INF.items():
                if inf in replacement:
                    edited.setdefault(module, set()).add(name)
    except Exception as error:  # noqa: BLE001 - any import failure is a broken patcher
        problems.append(f'{PATCH_ENTRY} cannot be read: {error}')
        edited = {}
    # A module named in only one file is a module the firmware either builds and never loads or
    # loads and never builds: the package has to list it AND the flash map has to carry it.
    for module in MODULES:
        files = edited.get(module, set())
        if len(files) < 2:
            problems.append(f'{PATCH_ENTRY} adds {MODULE_INF[module]} to {sorted(files) or "no file"}, '
                            'but a module needs a package entry and a flash-map entry')
    # EnchiladaBootMemoryDxe consumes gSiliciumEntryArgHobGuid. EDK II refuses to build an INF whose
    # GUID no package declares (`error 4000: Value of Guid ... is not found under [Guids]`), and the
    # SEC has to create the HOB the driver reads, so the declaration and the SEC edit are both
    # load-bearing -- the first CI build with the driver stopped exactly here.
    sec = getattr(patcher, 'SEC_EDITS', ())
    # A *definition* (`name = { ... }`), not any mention: a renamed GUID still contains the old name
    # as a prefix, and the first version of this rule accepted exactly that.
    definition = re.compile(r'^\s*gSiliciumEntryArgHobGuid\s*=\s*\{', re.M)
    declared = {name for name, _original, replacement in sec if definition.search(replacement)}
    for needed in ('SiliciumPkg.dec',):
        if needed not in declared:
            problems.append(f'{PATCH_ENTRY} does not define gSiliciumEntryArgHobGuid in {needed}, '
                            'so EnchiladaBootMemoryDxe cannot build')
    consumed = {name for name, _original, replacement in sec
                if re.search(r'^\s*gSiliciumEntryArgHobGuid\s*$', replacement, re.M)}
    if 'Sec/Sec.inf' not in consumed:
        problems.append(f'{PATCH_ENTRY} does not list gSiliciumEntryArgHobGuid in Sec/Sec.inf [Guids], '
                        'so the HOB the driver reads is never built')
    if 'def selftest' not in text:
        problems.append(f'{PATCH_ENTRY} has no selftest')
    else:
        result = subprocess.run([sys.executable, str(PATCHER), '--selftest'],
                                cwd=ROOT, capture_output=True, text=True, timeout=120)
        if result.returncode != 0:
            problems.append(f'{PATCH_ENTRY} --selftest failed: {(result.stderr or result.stdout).strip()}')


def check_image(path, problems):
    try:
        names = module_names(unpack_volume(inflate(kernel_field(path))))
    except (ValueError, OSError, lzma.LZMAError) as error:
        problems.append(f'{path}: {error}')
        return
    for name in MODULES:
        if name not in names:
            problems.append(f'{path}: the firmware volume has no {name} module '
                            f'({len(names)} files, none named {name})')


def selftest(problems):
    """The parser must read a UI name out of a file this checker builds itself."""
    body = 'UniXNU'.encode('utf-16-le') + b'\x00\x00'
    section = struct.pack('<I', 4 + len(body))[:3] + bytes([SECTION_UI]) + body
    file_size = 24 + len(section)
    header = bytes(16) + bytes([0, 0, 0x07, 0]) + struct.pack('<I', file_size)[:3] + b'\x00'
    blob = b'\x00' * 0x38 + header + section
    blob = blob + b'\x00' * ((8 - len(blob) % 8) % 8)
    found = ui_name(blob, 0x38, file_size)
    if found != 'UniXNU':
        problems.append(f'selftest: ui_name read {found!r}, not "UniXNU"')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--board', type=Path, default=BOARD)
    parser.add_argument('--image', type=Path, help='a produced boot.img (default: $UNIXNU_BOOT_IMAGE)')
    args = parser.parse_args()

    problems = []
    selftest(problems)
    try:
        board = tomllib.loads(read(args.board, 'board.toml', problems))
    except tomllib.TOMLDecodeError as error:
        problems.append(f'board.toml: {error}')
        board = {}
    check_source(board, problems)
    image = args.image or (Path(os.environ['UNIXNU_BOOT_IMAGE']) if os.environ.get('UNIXNU_BOOT_IMAGE') else None)
    if image:
        check_image(image, problems)
    for problem in problems:
        print(f'FAIL: {problem}')
    if problems:
        return 1
    print('ok: board.toml runs scripts/patch-firmware.py before EDK II, the patch names the five '
          f'boot-path modules ({", ".join(MODULES)}), and its selftest patches a fixture and is idempotent')
    if image:
        print(f'ok: {image} carries the five modules the boot needs in its firmware volume')
    return 0


if __name__ == '__main__':
    sys.exit(main())
