#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check the workflow job that produces a flashable boot image.

The kernel job compiles a Mach-O and stops; nothing in this repository used to
turn that kernel into the two files a phone needs -- the payload volume and the
boot image.  This checker holds the job that does it to the board's own
numbers:

  * the job depends on the kernel job and only runs when dispatched;
  * it checks out Mu-Silicium at the revision board.toml pins, builds the
    payload from the downloaded kernel, builds the firmware volume and then
    the boot image with an empty ramdisk (the firmware maps 17.7 MiB of initrd
    and the payload is 144 MiB);
  * the boot image header it asks for is the one the stock boot_a has:
    4096-byte pages, kernel at 0x8000, tags at 0x100, header version 1;
  * the artifact it uploads carries both images, and a missing one is an
    error rather than a warning.

With --image it also reads a produced boot.img and checks the header fields
that matter, so a job that uploaded the wrong file cannot pass silently.
"""

import argparse
import re
import struct
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WORKFLOW = ROOT / '.github' / 'workflows' / 'format2.yml'
BOARD = ROOT / 'board.toml'

MAGIC = b'ANDROID!'
BOOTIMG = {'pagesize': 4096, 'kernel_offset': 0x8000, 'ramdisk_offset': 0x1000000, 'tags_offset': 0x100}
IMAGE = {'header_version': 1, 'base': 0}
PAYLOAD = {'size_mib': 144, 'volume': 'ENCHILADAESP', 'in_boot_image': False}
MU_SILICIUM = '8471e47f5248ebbffc2e6196b683204163efe155'


def read(path, label, problems):
    try:
        return path.read_text(encoding='utf-8')
    except OSError as error:
        problems.append(f'{label}: {error}')
        return ''


def job_block(text):
    """The image job's own lines, from its header to the next job at the same level."""
    start = re.search(r'^  image:\s*$', text, re.M)
    if not start:
        return None
    rest = text[start.end():]
    end = re.search(r'^  [a-z][\w-]*:\s*$', rest, re.M)
    return rest[:end.start()] if end else rest


def check_job(text, board, problems):
    job = job_block(text)
    if job is None:
        problems.append('the workflow has no image job')
        return
    required = [
        ('depends on the kernel job', 'needs: kernel'),
        ('only runs when dispatched', "if: github.event_name == 'workflow_dispatch'"),
        ('builds the payload from the kernel artifact', 'unixnu build payload --kernel "$kernel"'),
        ('builds the firmware volume', 'unixnu build firmware --uefi ../uefi'),
        ('makes the boot image without a ramdisk', 'unixnu bootimg --fd "$fd" --ramdisk none'),
        ('downloads the kernel the kernel job built', 'name: kernel-macho'),
        ('uploads the images', 'name: boot-images'),
        ('treats a missing image as an error', 'if-no-files-found: error'),
        ('uploads the payload volume', 'UniXNU-fmt2/out/**/payload/payload.img'),
        ('uploads the boot image', 'UniXNU-fmt2/out/**/boot/boot.img'),
    ]
    for what, needle in required:
        if needle not in job:
            problems.append(f'the image job {what} (missing {needle!r})')

    pin = re.search(r'repository: Project-Silicium/Mu-Silicium\s*\n\s*path: uefi\s*\n\s*ref: ([0-9a-f]{40})', job)
    if not pin:
        problems.append('the image job does not check out Project-Silicium/Mu-Silicium at a full commit')
    elif pin.group(1) != board.get('firmware', {}).get('revision'):
        problems.append(f'the image job builds Mu-Silicium {pin.group(1)}, board.toml pins {board.get("firmware", {}).get("revision")}')

    boot = board.get('bootimg', {})
    for key, value in BOOTIMG.items():
        if boot.get(key) != value:
            problems.append(f'board.toml [bootimg] {key} is {boot.get(key)!r}, the stock header says {value!r}')
    image = boot.get('image', {})
    for key, value in IMAGE.items():
        if image.get(key) != value:
            problems.append(f'board.toml [bootimg.image] {key} is {image.get(key)!r}, the stock header says {value!r}')
    payload = board.get('payload', {})
    if payload.get('in_boot_image') is not False:
        problems.append('board.toml [payload] does not set in_boot_image = false; the firmware maps 17.7 MiB of initrd')
    if payload.get('size_mib') != PAYLOAD['size_mib']:
        problems.append(f'board.toml [payload] size_mib is {payload.get("size_mib")!r}, the measured volume is {PAYLOAD["size_mib"]}')
    if payload.get('volume') != PAYLOAD['volume']:
        problems.append(f'board.toml [payload] volume is {payload.get("volume")!r}, the measured label is {PAYLOAD["volume"]}')
    return job


def check_image(path, problems):
    """Read a boot image and check the header fields the phone reads."""
    data = path.read_bytes()
    if len(data) < 4096:
        problems.append(f'{path}: {len(data)} bytes is smaller than one page')
        return
    if data[:8] != MAGIC:
        problems.append(f'{path}: no ANDROID! magic')
        return
    fields = struct.unpack_from('<10I', data, 8)
    kernel_size, kernel_addr, ramdisk_size, ramdisk_addr, _second, tags_addr, page_size, header_version = fields[:8]
    if page_size != BOOTIMG['pagesize']:
        problems.append(f'{path}: page size {page_size} is not {BOOTIMG["pagesize"]}')
    if header_version != IMAGE['header_version']:
        problems.append(f'{path}: header version {header_version} is not {IMAGE["header_version"]}')
    base = IMAGE['base']
    if kernel_addr != base + BOOTIMG['kernel_offset']:
        problems.append(f'{path}: kernel loads at {kernel_addr:#x}, not {base + BOOTIMG["kernel_offset"]:#x}')
    if tags_addr != base + BOOTIMG['tags_offset']:
        problems.append(f'{path}: tags at {tags_addr:#x}, not {base + BOOTIMG["tags_offset"]:#x}')
    if ramdisk_size != 0:
        problems.append(f'{path}: carries a {ramdisk_size}-byte ramdisk, but the firmware maps only 17.7 MiB of initrd')
    if kernel_size == 0:
        problems.append(f'{path}: carries no kernel')
    if kernel_size and len(data) < 4096 + kernel_size:
        problems.append(f'{path}: {len(data)} bytes cannot hold the {kernel_size}-byte kernel')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--workflow', type=Path, default=WORKFLOW)
    parser.add_argument('--board', type=Path, default=BOARD)
    parser.add_argument('--image', type=Path, help='a produced boot.img to read as well')
    args = parser.parse_args()

    problems = []
    text = read(args.workflow, 'workflow', problems)
    try:
        board = tomllib.loads(read(args.board, 'board.toml', problems))
    except tomllib.TOMLDecodeError as error:
        problems.append(f'board.toml: {error}')
        board = {}
    if text:
        check_job(text, board, problems)
    if args.image:
        check_image(args.image, problems)
    for problem in problems:
        print(f'FAIL: {problem}')
    if problems:
        return 1
    print('ok: the image job builds the payload from the kernel artifact, builds the firmware from the '
          f'Mu-Silicium checkout board.toml pins ({MU_SILICIUM[:12]}), and makes a boot image with no ramdisk '
          'whose header is the one the stock boot_a has: 4096-byte pages, kernel at 0x8000, tags at 0x100, header version 1')
    if args.image:
        print(f'ok: {args.image} is an ANDROID! image with header version 1, 4096-byte pages, no ramdisk and a kernel')
    return 0


if __name__ == '__main__':
    sys.exit(main())
