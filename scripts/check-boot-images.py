#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compare two boot images the way a boot failure needs to be compared.

Two boot images that both fit the same board can differ in three places: the
Android header, the firmware volume inside the `kernel` field, and the device
tree appended after it.  A "the phone came back to fastboot" report says nothing
about which module changed, and reading the raw file says less -- the volume is a
gzip stream whose first FFS file is an LZMA `FV_IMAGE` section, so the module
names are not even visible before decompression.

This tool decompresses the same way `check-firmware-modules.py` does, then
reports, per module, what actually differs:

  * modules that only one image has;
  * modules whose size changed;
  * modules of equal size whose bytes changed, split into "only the trailing
    build stamp" (a PDB path or a timestamp, which no behaviour depends on) and
    "inside the body" (a real code or data change).

`--selftest` builds two volumes in memory and checks the report on them, so the
comparison itself is testable without any artifact on disk.  Artifacts are never
committed: pass them on the command line.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import lzma
import struct
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
READER = ROOT / 'scripts/check-firmware-modules.py'

# How much of a module's tail is a build stamp rather than code.  The PDB path and the
# build timestamp live in the PE/COFF debug directory or in a trailing data section;
# 512 bytes covers both and is far smaller than any module here.
STAMP_BYTES = 512


def reader():
    """check-firmware-modules.py's parser, compiled from source rather than a stale .pyc."""
    spec = importlib.util.spec_from_file_location('firmware_modules', READER)
    module = importlib.util.module_from_spec(spec)
    exec(compile(READER.read_text(encoding='utf-8'), str(READER), 'exec'), module.__dict__)
    return module


def split_field(field):
    """The decompressed bytes and whatever trails the last gzip member (the device tree)."""
    out = bytearray()
    rest = field
    while rest[:2] == b"\x1f\x8b":
        member = zlib.decompressobj(16 + zlib.MAX_WBITS)
        out += member.decompress(rest) + member.flush()
        rest = member.unused_data
    return bytes(out), rest


def volume_of(image, fw):
    """The uncompressed DXE volume and the device tree appended after the gzip stream."""
    blob, trailer = split_field(fw.kernel_field(image))
    tree = trailer.find(b'\xd0\x0d\xfe\xed')
    return fw.unpack_volume(blob), (trailer[tree:] if tree >= 0 else b"")


def module_map(volume, fw):
    """name -> (size, bytes) for every FFS file with a UI name."""
    at = volume.find(b'_FVH')
    if at < 40:
        raise ValueError('no _FVH in the volume')
    base = at - 40
    length = int.from_bytes(volume[base + 0x20:base + 0x28], 'little')
    out = {}
    for cursor, _kind, size in fw.ffs_files(volume, base, length):
        name = fw.ui_name(volume, cursor, size)
        if name:
            out[name] = (size, volume[cursor:cursor + size])
    return out


def classify(left, right, stamp=STAMP_BYTES):
    """'stamp' when every differing byte sits in the tail, 'body' when one does not."""
    limit = min(len(left), len(right))
    for index in range(limit):
        if left[index] != right[index] and index < limit - stamp:
            return 'body'
    return 'stamp'


def report(left, right, fw):
    """The lines a caller prints, and the counts a caller can assert on."""
    lvol, ldtb = volume_of(left, fw)
    rvol, rdtb = volume_of(right, fw)
    lmap, rmap = module_map(lvol, fw), module_map(rvol, fw)

    lines = [
        f'{left.name}: {left.stat().st_size} B, tree {len(ldtb)} B',
        f'{right.name}: {right.stat().st_size} B, tree {len(rdtb)} B',
    ]
    if ldtb != rdtb:
        lines.append(f'tree: differs ({len(ldtb)} vs {len(rdtb)} B, '
                     f'sha256 {hashlib.sha256(ldtb).hexdigest()[:16]} vs '
                     f'{hashlib.sha256(rdtb).hexdigest()[:16]})')
    else:
        lines.append('tree: identical')

    only_left = sorted(set(lmap) - set(rmap))
    only_right = sorted(set(rmap) - set(lmap))
    sized, body, stamp = [], [], []
    for name in sorted(set(lmap) & set(rmap)):
        lsize, lbytes = lmap[name]
        rsize, rbytes = rmap[name]
        if lsize != rsize:
            sized.append((name, lsize, rsize))
        elif lbytes != rbytes:
            (body if classify(lbytes, rbytes) == 'body' else stamp).append(name)

    lines.append(f'modules: {len(lmap)} vs {len(rmap)}')
    for name in only_left:
        lines.append(f'  only in {left.name}: {name}')
    for name in only_right:
        lines.append(f'  only in {right.name}: {name}')
    pages, odd = [], []
    for name, lsize, rsize in sized:
        delta = rsize - lsize
        note = ('rounding' if delta % 512 == 0 and abs(delta) <= 512
                else 'growth' if delta % 512 == 0
                else 'not a page multiple')
        lines.append(f'  size: {name} {lsize} -> {rsize} ({delta:+d}, {note})')
        (pages if note == 'rounding' else odd).append((name, delta))
    if sized:
        grown = [f'{name} {delta:+d}' for name, delta in odd]
        lines.append(f'  size deltas: {len(pages)} of {len(sized)} within one 512-byte page '
                     '(rounding), the rest are real: ' + (', '.join(grown) or 'none'))
    for name in body:
        lines.append(f'  body: {name}')
    if stamp:
        lines.append(f'  build stamp only: {len(stamp)} module(s): {", ".join(stamp)}')

    counts = {
        'only_left': len(only_left),
        'only_right': len(only_right),
        'size': len(sized),
        'body': len(body),
        'stamp': len(stamp),
        'differ': len(sized) + len(body) + len(stamp) + len(only_left) + len(only_right),
    }
    return lines, counts


def fixture(fw, files):
    """A minimal volume: `_FVH` at 40, the file list from 0x38, one UI-named FFS file each."""
    body = bytearray(b'\x00' * 0x38)
    body[0x28:0x2c] = b'_FVH'
    for name, payload in files:
        text = name.encode('utf-16-le') + b'\x00\x00'
        section = struct.pack('<I', 4 + len(text))[:3] + bytes([0x15]) + text
        inner = section + payload
        header = bytes(16) + b'\x00\x00' + bytes([0x07]) + b'\x00' + \
            struct.pack('<I', 24 + len(inner))[:3] + b'\x00'
        body += header + inner
        body += b'\x00' * ((8 - len(body) % 8) % 8)
    body[0x20:0x28] = struct.pack('<Q', len(body))
    return bytes(body)


def selftest():
    """Two volumes, four modules: one identical, one resized, one body, one tail."""
    fw = reader()
    left = fixture(fw, [
        ('Same', b'A' * 64),
        ('Resized', b'B' * 64),
        ('BodyEdit', b'C' * 64),
        ('StampEdit', b'D' * 64),
    ])
    right = fixture(fw, [
        ('Same', b'A' * 64),
        ('Resized', b'B' * 96),
        ('BodyEdit', b'C' * 30 + b'Z' + b'C' * 33),
        ('StampEdit', b'D' * 63 + b'E'),
    ])
    lmap, rmap = module_map(left, fw), module_map(right, fw)
    if sorted(lmap) != ['BodyEdit', 'Resized', 'Same', 'StampEdit']:
        return [f'selftest: names read as {sorted(lmap)}']
    problems = []
    if lmap['Same'][1] != rmap['Same'][1]:
        problems.append('selftest: the identical module differs')
    if classify(lmap['BodyEdit'][1], rmap['BodyEdit'][1], stamp=8) != 'body':
        problems.append('selftest: a body edit was read as a build stamp')
    if classify(lmap['StampEdit'][1], rmap['StampEdit'][1], stamp=8) != 'stamp':
        problems.append('selftest: a tail edit was read as a body edit')
    if lmap['Resized'][0] == rmap['Resized'][0]:
        problems.append('selftest: the resized module kept its size')
    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('left', nargs='?', type=Path)
    parser.add_argument('right', nargs='?', type=Path)
    parser.add_argument('--selftest', action='store_true')
    args = parser.parse_args()

    if args.selftest:
        problems = selftest()
        for problem in problems:
            print(f'FAIL: {problem}')
        if problems:
            return 1
        print('ok: the comparison reads four modules, keeps the identical one, and tells a body '
              'edit from a build stamp')
        return 0

    if not args.left or not args.right:
        parser.error('two boot images are required, or --selftest')

    try:
        lines, counts = report(args.left, args.right, reader())
    except (ValueError, OSError, lzma.LZMAError) as error:
        print(f'FAIL: {error}')
        return 1
    for line in lines:
        print(line)
    print(f'summary: {counts["differ"]} module(s) differ '
          f'({counts["size"]} resized, {counts["body"]} in the body, '
          f'{counts["stamp"]} build stamp only)')
    return 0


if __name__ == '__main__':
    sys.exit(main())



