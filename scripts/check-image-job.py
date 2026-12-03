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
import os
import re
import struct
import sys
import tempfile
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WORKFLOW = ROOT / '.github' / 'workflows' / 'format2.yml'
BOARD = ROOT / 'board.toml'
FRAMEWORK = ROOT.parent / 'UniXNU-fmt2'

MAGIC = b'ANDROID!'
BOOTIMG = {'pagesize': 4096, 'kernel_offset': 0x8000, 'ramdisk_offset': 0x1000000, 'tags_offset': 0x100}
IMAGE = {'header_version': 1, 'base': 0}
PAYLOAD = {'size_mib': 144, 'volume': 'ENCHILADAESP', 'in_boot_image': False}
FIRMWARE_PATCHES = [
    'Resources/MuPatches/Auth-Service.patch',
    'Resources/MuPatches/Boot-Manager.patch',
    'Resources/MuPatches/Timer.patch',
    'Resources/MuPatches/Usb-Bus.patch',
]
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
        ('builds the firmware volume', 'unixnu build firmware --uefi ../uefi --edk2 ../uefi/Mu_Basecore --target "$target"'),
        # The boot image is assembled from the firmware volume and the shim the
    # Mu-Silicium checkout builds, so the bootimg step needs the checkout by
    # name exactly as the firmware step does: measured, the first run reached
    # the payload and the firmware and then stopped at "the firmware needs a
    # Mu-Silicium checkout: --uefi DIR (or UNIXNU_UEFI)".
    ('makes the boot image without a ramdisk from the checkout', 'unixnu bootimg --fd "$fd" --uefi ../uefi --dtb ../uefi/Resources/DTBs/enchilada.dtb --ramdisk none'),
        ('downloads the kernel the kernel job built', 'name: kernel-macho'),
        ('uploads the images', 'name: boot-images'),
        ('treats a missing image as an error', 'if-no-files-found: error'),
        ('names the GPU-off volume for the first boot', 'payload-gpu-off.img'),
        ('builds the GPU-off volume with the switch off', '--kernel-arg gpu-bringup=0'),
        ('names the GPU-on volume for the second boot', 'payload-gpu-on.img'),
        ('uploads the GPU-off volume', 'UniXNU-fmt2/out/**/payload/payload-gpu-off.img'),
        ('uploads the GPU-on volume', 'UniXNU-fmt2/out/**/payload/payload-gpu-on.img'),
        ('uploads the boot image', 'UniXNU-fmt2/out/**/boot/boot.img'),
        ('reads the boot image back with this checker', 'run-checks.py --stage image'),
        ('passes the payload the platform seed it needs', 'UNIXNU_UNIQUE_CHIP_ID'),
    ]
    for what, needle in required:
        if needle not in job:
            problems.append(f'the image job {what} (missing {needle!r})')

    # The build target is a measured property of the phone, so it lives in
    # board.toml and the job reads it there.  The job used to pin the literal
    # RELEASE; measured 2026-12-02, the 2026-12-01 image that reaches the
    # UniXNU menu is DEBUG and a RELEASE build of the same patched sources
    # returns to fastboot in 4.4 s, so a literal here is a belief that can
    # drift away from the board without anything failing.
    target = board.get('firmware', {}).get('target')
    if target not in ('DEBUG', 'RELEASE'):
        problems.append(f'board.toml [firmware] target is {target!r}, not DEBUG or RELEASE')
    elif '--target "$target"' not in job:
        problems.append('the image job does not pass the board\'s firmware target (--target "$target")')
    elif 'print(tomllib.load(open("board.toml", "rb"))["firmware"]["target"])' not in job:
        problems.append('the image job does not read the firmware target out of board.toml')

    # The GPU-off volume has to be the one built with the switch, and it has to
    # be copied before the second build overwrites payload.img: a job that built
    # the GPU-on volume first would ship two copies of the same image and the
    # "first boot" would carry the GPU this order exists to keep out of it.
    off = job.find('--kernel-arg gpu-bringup=0')
    on = job.find('cp "$work/payload.img" "$work/payload-gpu-on.img"')
    if off >= 0 and on >= 0 and off > on:
        problems.append('the image job builds the GPU-on volume before the GPU-off one')

    pin = re.search(r'repository: Project-Silicium/Mu-Silicium\s*\n\s*path: uefi\s*\n\s*ref: ([0-9a-f]{40})', job)
    if not pin:
        problems.append('the image job does not check out Project-Silicium/Mu-Silicium at a full commit')
    elif pin.group(1) != board.get('firmware', {}).get('revision'):
        problems.append(f'the image job builds Mu-Silicium {pin.group(1)}, board.toml pins {board.get("firmware", {}).get("revision")}')

    # The board's patch list is applied inside the Mu-Silicium checkout, so a
    # name that is not one of that checkout's own files fails at `git apply`
    # before anything is built.  The format-1 scaffold inherited a fifth entry
    # for a diagnostic that had already answered and was never in
    # Resources/MuPatches/; the list is now exactly the four that exist.
    patches = board.get('firmware', {}).get('patches')
    if patches != FIRMWARE_PATCHES:
        problems.append(f'board.toml [firmware] patches is {patches!r}, the checkout carries {FIRMWARE_PATCHES!r}')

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


def settings_from_framework(board, problems):
    """The header the framework will actually ask mkbootimg for.

    This checker used to compare board.toml against its own copy of the
    numbers, which is why it passed while the image job failed: the framework's
    settings() read only [bootimg.image], so the four scalars this board spells
    in [bootimg] never reached the command line and the produced image carried
    the default tags address 0x1e00000.  The merge is asked of the framework
    itself now, so a board table the framework stops reading fails here.
    """
    scripts = FRAMEWORK / 'scripts'
    if not (scripts / 'unixnu' / 'bootimg.py').is_file():
        problems.append(f'the framework checkout is missing at {FRAMEWORK}; run from a tree whose sibling is UniXNU-fmt2')
        return None
    if str(scripts) not in sys.path:
        sys.path.insert(0, str(scripts))
    from unixnu import bootimg  # noqa: E402 - imported here so --help works without the sibling

    class Ctx:
        pass

    ctx = Ctx()
    ctx.board = board

    # settings() reads the Mu-Silicium device config when board.toml names one.
    # That file supplies the FD base/size and a [boot_image] table; the values
    # this board spells out win over both, so the config contributes nothing
    # this check measures.  It still has to EXIST, because settings() raises
    # when it is missing, so the checkout is looked for next to the framework
    # and a stand-in config is written when there is none.
    uefi = FRAMEWORK / '..' / 'uefi'
    name = board.get('firmware', {}).get('config', '')
    if not name or not (uefi / 'Resources' / 'Configs' / f'{name}.toml').is_file():
        uefi = Path(tempfile.mkdtemp(prefix='unixnu-image-job-uefi-'))
        (uefi / 'Resources' / 'Configs').mkdir(parents=True)
        (uefi / 'Resources' / 'Configs' / f'{name or "stand-in"}.toml').write_text('[boot_image]\n', encoding='utf-8')
    values, _base, _size, _requires, _config = bootimg.settings(ctx, uefi)
    return values


def check_header(board, problems):
    """board.toml's header agrees with what the framework resolves."""
    values = settings_from_framework(board, problems)
    if values is None:
        return
    for key, wanted in BOOTIMG.items():
        got = values.get(key)
        if got != wanted:
            problems.append(f'the framework resolves [bootimg] {key} to {got!r}, the stock header says {wanted!r}')
    for key, wanted in IMAGE.items():
        got = values.get(key)
        if got != wanted:
            problems.append(f'the framework resolves [bootimg.image] {key} to {got!r}, the stock header says {wanted!r}')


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
    (kernel_size, kernel_addr, ramdisk_size, ramdisk_addr, _second_size,
     _second_addr, tags_addr, page_size, header_version, _os_version) = fields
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
    if ramdisk_addr != 0:
        problems.append(f'{path}: ramdisk address {ramdisk_addr:#x} is set on an image that carries no ramdisk')
    if kernel_size == 0:
        problems.append(f'{path}: carries no kernel')
    if kernel_size and len(data) < 4096 + kernel_size:
        problems.append(f'{path}: {len(data)} bytes cannot hold the {kernel_size}-byte kernel')


def selftest(problems):
    """Read back an image this checker builds itself from the board's numbers.

    The first version of check_image() unpacked ten header words into eight
    names, so it read the page size out of tags_addr and the header version out
    of page_size; nothing noticed until it was pointed at a real 1,732,608-byte
    format-1 image (which reported "page size 256").  Building the header here
    means every run of this checker exercises that arithmetic.
    """
    import tempfile

    words = [0] * 10
    words[0] = 4096 + 64          # kernel_size
    words[1] = BOOTIMG['kernel_offset']
    words[2] = 0                  # ramdisk_size
    words[3] = 0                  # ramdisk_addr
    words[4] = 0                  # second_size
    words[5] = 0                  # second_addr
    words[6] = BOOTIMG['tags_offset']
    words[7] = BOOTIMG['pagesize']
    words[8] = IMAGE['header_version']
    words[9] = 0                  # os_version
    header = b'ANDROID!' + struct.pack('<10I', *words)
    image = bytearray(header + b'\0' * (4096 - len(header)) + b'\0' * (4096 + 64))
    with tempfile.TemporaryDirectory(prefix='unixnu-image-selftest-') as scratch:
        good = Path(scratch) / 'good.img'
        good.write_bytes(bytes(image))
        found = []
        check_image(good, found)
        problems.extend(f'selftest: {item}' for item in found)
        broken = bytearray(image)
        struct.pack_into('<I', broken, 8 + 8 * 4, IMAGE['header_version'] + 1)
        bad = Path(scratch) / 'bad.img'
        bad.write_bytes(bytes(broken))
        found = []
        check_image(bad, found)
        if not any('header version' in item for item in found):
            problems.append('selftest: a wrong header version was not reported')


def default_image(problems):
    """The boot image a build produced, if this checkout has one.

    The image job runs `run-checks.py --stage image` after `unixnu bootimg`, and
    that stage must point this checker at the file that was just built without
    the workflow naming this script (the workflow only ever calls run-checks.py).
    The job passes the path in UNIXNU_BOOT_IMAGE; a developer checkout that has
    never built an image simply has none, and the check then covers the workflow
    text and the header arithmetic alone.
    """
    explicit = os.environ.get('UNIXNU_BOOT_IMAGE')
    if explicit:
        path = Path(explicit)
        if not path.is_file():
            problems.append(f'UNIXNU_BOOT_IMAGE points at {path}, which does not exist')
            return None
        return path
    out = Path(os.environ.get('UNIXNU_OUT') or (ROOT / 'out'))
    found = sorted(out.glob('**/boot/boot.img'))
    return found[0] if len(found) == 1 else None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--workflow', type=Path, default=WORKFLOW)
    parser.add_argument('--board', type=Path, default=BOARD)
    parser.add_argument('--image', type=Path, help='a produced boot.img to read as well (default: the one in out/)')
    args = parser.parse_args()

    problems = []
    selftest(problems)
    text = read(args.workflow, 'workflow', problems)
    try:
        board = tomllib.loads(read(args.board, 'board.toml', problems))
    except tomllib.TOMLDecodeError as error:
        problems.append(f'board.toml: {error}')
        board = {}
    if text:
        check_job(text, board, problems)
    check_header(board, problems)
    image = args.image or default_image(problems)
    if image:
        check_image(image, problems)
    for problem in problems:
        print(f'FAIL: {problem}')
    if problems:
        return 1
    print('ok: the image job builds the payload from the kernel artifact, builds the firmware from the '
          f'Mu-Silicium checkout board.toml pins ({MU_SILICIUM[:12]}), and makes a boot image with no ramdisk '
          'whose header is the one the stock boot_a has: 4096-byte pages, kernel at 0x8000, tags at 0x100, header version 1')
    if image:
        print(f'ok: {image} is an ANDROID! image with header version 1, 4096-byte pages, no ramdisk and a kernel')
    return 0


if __name__ == '__main__':
    sys.exit(main())
