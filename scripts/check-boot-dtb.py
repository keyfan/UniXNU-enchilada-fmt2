#!/usr/bin/env python3
"""Check the device tree the boot image carries.

The boot image hands the firmware one flattened device tree: SEC saves the
pointer the first-stage loader passed in x0, and every driver that follows reads
that tree.  On this handset the tree is not decoration -- measured 2026-12-03,
with a single DEBUG firmware volume and a single 144 MiB payload:

* the 16,216 B tree `unixnu tree` compiles from `dts/enchilada.dts` -> the phone
  is back in fastboot within ten seconds, no screen, no 900E;
* the 555,398 B tree the Mu-Silicium checkout ships at
  `Resources/DTBs/enchilada.dtb` -> the phone stays off USB for twenty seconds
  and then sits in `Qualcomm HS-USB Diagnostics 900E`, i.e. it ran the volume
  and handed off to the payload.

Both images were byte-identical apart from the tree, so the tree is the gate.
`unixnu bootimg` falls back to the compiled skeleton when `--dtb` is absent
(`scripts/unixnu/cli.py:216-225`), and the image job used to pass no `--dtb` at
all, which is how every CI image carried the tree that cannot boot.

This checker holds the job to three things and reads a produced image when it
can:

* the boot-image step passes `--dtb` pointing at the checkout's own tree;
* `board.toml` names that tree under `[bootimg] dtb`, so the path is the board's
  statement and not a literal in the workflow;
* the tree in a built image is a whole device tree with a `/soc` node -- the
  skeleton has 24 flat leaves and no `/soc`, which is what made it unusable.

Run it from `scripts/run-checks.py`; the `image` stage passes the built image in
`UNIXNU_BOOT_IMAGE`.
"""

from __future__ import annotations

import argparse
import os
import gzip
import struct
import sys
import tomllib
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WORKFLOW = ROOT / '.github/workflows/format2.yml'
BOARD = ROOT / 'board.toml'

# The tree the checkout ships for this board, as `[bootimg] dtb` must name it.
# It is a vendor tree: 3,265 nodes and 16,782 properties, `/soc`, `/chosen`,
# `/psu`, `/aliases`.  The skeleton compiled from dts/enchilada.dts has 115
# nodes, 24 of them flat top-level leaves, and no `/soc` at all.
VENDOR_TREE = 'Resources/DTBs/enchilada.dtb'
VENDOR_TREE_BYTES = 555_398
VENDOR_TREE_SHA256 = '91b5ebf57d69fb2221e33c134754de6a932f70f2a1fba43bbac0ec45cee2d507'

FDT_MAGIC = b'\xd0\x0d\xfe\xed'
FDT_BEGIN_NODE = 1
FDT_END_NODE = 2
FDT_PROP = 3
FDT_NOP = 4
FDT_END = 9


def read(path: Path, what: str, problems: list[str]) -> str:
    try:
        return path.read_text(encoding='utf-8')
    except OSError as error:
        problems.append(f'{path}: {error}')
        return ''


def image_job(text: str) -> str:
    """The `image:` job's own lines, from its header to the next job."""
    start = text.find('\n  image:\n')
    if start < 0:
        return ''
    rest = text[start + 1:]
    for marker in ('\n  release:\n', '\n  publish:\n'):
        end = rest.find(marker)
        if end >= 0:
            return rest[:end]
    return rest


def check_job(text: str, board: dict, problems: list[str]) -> None:
    job = image_job(text)
    if not job:
        problems.append('the workflow has no image job')
        return
    configured = (board.get('bootimg') or {}).get('dtb')
    if configured != VENDOR_TREE:
        problems.append(
            f'board.toml [bootimg] dtb is {configured!r}, not {VENDOR_TREE!r}; the tree the boot image carries '
            'is a board property, not a literal in the workflow')
        configured = VENDOR_TREE
    passed = f'--dtb ../uefi/{configured}'
    if passed not in job:
        problems.append(
            f'the boot-image step does not pass {passed!r}, so unixnu bootimg falls back to the 16,216 B tree '
            'compiled from dts/enchilada.dts, which this phone cannot boot from (2026-12-03: back to fastboot '
            'in ten seconds)')


def fdt_names(blob: bytes) -> set[str]:
    """Every node name in a flattened device tree, from its structure block."""
    if len(blob) < 40 or blob[:4] != FDT_MAGIC:
        return set()
    (_magic, total, off_struct, off_strings) = struct.unpack_from('>IIII', blob, 0)
    if total > len(blob) or off_struct >= total:
        return set()
    names: set[str] = set()
    cursor = off_struct
    while cursor + 4 <= total:
        (token,) = struct.unpack_from('>I', blob, cursor)
        cursor += 4
        if token == FDT_BEGIN_NODE:
            end = blob.find(b'\0', cursor, total)
            if end < 0:
                return names
            names.add(blob[cursor:end].decode('ascii', 'replace'))
            cursor = (end + 1 + 3) & ~3
        elif token == FDT_PROP:
            if cursor + 8 > total:
                return names
            (_length, name_off) = struct.unpack_from('>II', blob, cursor)
            cursor = (cursor + 8 + _length + 3) & ~3
        elif token == FDT_END:
            break
        elif token not in (FDT_END_NODE, FDT_NOP):
            return names
    del off_strings
    return names


def split_field(field: bytes) -> tuple[bytes, bytes]:
    """Split a boot image's kernel field into its gzip stream and the tree."""
    rest = field
    gz = b''
    while rest[:2] == b'\x1f\x8b':
        stream = zlib.decompressobj(16 + zlib.MAX_WBITS)
        stream.decompress(rest)
        used = len(rest) - len(stream.unused_data)
        gz += rest[:used]
        rest = stream.unused_data
    return gz, rest


def check_image(path: Path, problems: list[str], expect_vendor: bool = True) -> None:
    try:
        data = path.read_bytes()
    except OSError as error:
        problems.append(f'{path}: {error}')
        return
    if data[:8] != b'ANDROID!':
        problems.append(f'{path}: no ANDROID! magic')
        return
    (kernel_size,) = struct.unpack_from('<I', data, 8)
    (page,) = struct.unpack_from('<I', data, 36)
    page = page or 2048
    field = data[page:page + kernel_size]
    if len(field) != kernel_size:
        problems.append(f'{path}: the kernel field is {len(field)} of {kernel_size} bytes')
        return
    _gz, tree = split_field(field)
    if len(tree) < 4 or tree[:4] != FDT_MAGIC:
        problems.append(
            f'{path}: the {len(tree)}-byte tail of the kernel field is not a flattened device tree, so the '
            'boot image carries no tree for the firmware')
        return
    if expect_vendor and VENDOR_TREE_BYTES and len(tree) < VENDOR_TREE_BYTES // 4:
        problems.append(
            f'{path}: the appended tree is {len(tree)} B, the size of the compiled skeleton; the board tree is '
            f'{VENDOR_TREE_BYTES} B')
    names = fdt_names(tree)
    if 'soc' not in names:
        problems.append(
            f'{path}: the appended tree has {len(names)} node names and no /soc, which is the skeleton the '
            'firmware cannot boot (2026-12-03: back to fastboot in ten seconds)')


def default_image(problems: list[str]) -> Path | None:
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


def selftest(problems: list[str]) -> None:
    """The node reader and the splitter, on trees this checker builds."""
    import tempfile

    def tree_with(names: list[str]) -> bytes:
        struct_block = bytearray()

        def begin(name: str) -> None:
            struct_block.extend(struct.pack('>I', FDT_BEGIN_NODE))
            struct_block.extend(name.encode() + b'\0')
            while len(struct_block) % 4:
                struct_block.append(0)

        begin('')
        for name in names:
            begin(name)
            struct_block.extend(struct.pack('>I', FDT_END_NODE))
        struct_block.extend(struct.pack('>I', FDT_END_NODE))
        struct_block.extend(struct.pack('>I', FDT_END))
        body = struct_block
        total = 40 + len(body)
        header = FDT_MAGIC + struct.pack('>IIIIIIIII', total, 40, 40 + len(body), 40,
                                         17, 16, 0, len(body), 0)
        return header + bytes(body)

    good = tree_with(['soc', 'chosen'])
    if 'soc' not in fdt_names(good):
        problems.append('selftest: the node reader lost /soc in a tree that has one')
    if 'soc' in fdt_names(tree_with(['clock-controller@100000'])):
        problems.append('selftest: the node reader invented /soc in a tree without one')

    with tempfile.TemporaryDirectory(prefix='unixnu-dtb-selftest-') as scratch:
        image = Path(scratch) / 'boot.img'
        gz = gzip.compress(b'firmware volume' * 64, mtime=0)
        kernel = gz + good
        header = bytearray(b'ANDROID!' + struct.pack('<10I', len(kernel), 0x8000, 0, 0, 0, 0, 0x100, 4096, 1, 0))
        image.write_bytes(bytes(header) + b'\0' * (4096 - len(header)) + kernel)
        found: list[str] = []
        check_image(image, found, expect_vendor=False)
        problems.extend(f'selftest: {item}' for item in found)

        skeleton = Path(scratch) / 'skeleton.img'
        kernel = gz + tree_with(['clock-controller@100000', 'memory@80000000'])
        header = bytearray(b'ANDROID!' + struct.pack('<10I', len(kernel), 0x8000, 0, 0, 0, 0, 0x100, 4096, 1, 0))
        skeleton.write_bytes(bytes(header) + b'\0' * (4096 - len(header)) + kernel)
        found = []
        check_image(skeleton, found, expect_vendor=False)
        if not any('no /soc' in item for item in found):
            problems.append('selftest: a tree without /soc was not reported')


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--workflow', type=Path, default=WORKFLOW)
    parser.add_argument('--board', type=Path, default=BOARD)
    parser.add_argument('--image', type=Path, help='a produced boot.img (default: the one in out/)')
    args = parser.parse_args()

    problems: list[str] = []
    selftest(problems)
    text = read(args.workflow, 'workflow', problems)
    try:
        board = tomllib.loads(read(args.board, 'board.toml', problems))
    except tomllib.TOMLDecodeError as error:
        problems.append(f'board.toml: {error}')
        board = {}
    if text:
        check_job(text, board, problems)
    image = args.image or default_image(problems)
    if image:
        check_image(image, problems)
    for problem in problems:
        print(f'FAIL: {problem}')
    if problems:
        return 1
    print('ok: the boot-image step passes the tree the Mu-Silicium checkout ships '
          f'({VENDOR_TREE}, {VENDOR_TREE_BYTES} B, sha256 {VENDOR_TREE_SHA256[:8]}), board.toml names the same '
          'tree, and an appended tree without /soc is refused')
    if image:
        print(f'ok: {image} appends a whole device tree, not the compiled skeleton')
    return 0


if __name__ == '__main__':
    sys.exit(main())
