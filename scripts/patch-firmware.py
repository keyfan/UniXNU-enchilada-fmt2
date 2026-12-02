#!/usr/bin/env python3
"""Patch the pinned Mu-Silicium checkout so its firmware volume carries this board's boot path.

The pinned checkout ships `Platforms/OnePlus/enchiladaPkg` (display, UFS, USB), but it does not
ship the three things UniXNU boots through:

  * `UniXNUPkg/Application/UniXNU` and `UniXNUPkg/Driver/UniXNUDxe` — the boot manager and the
    driver that publishes its boot option, so BDS has something to run without a disk;
  * `DarwinBootPkg/Driver/DarwinBoot` — the XNU loader. It installs
    `gUniXNULoaderProtocolGuid`, which is what UniXNU asks BDS for before it touches the
    payload (`[payload] loader = "firmware"` in board.toml says exactly that);
  * `enchiladaPkg/Drivers/EnchiladaBootMemoryDxe` — the boot image ramdisk as a block device,
    so a FAT image appended to the boot image shows up as a normal volume.

The framework's `scripts/unixnu/firmware.py` runs the `[firmware].preflight` entries with
`UNIXNU_UEFI` pointing at the checkout, before EDK II is invoked; this script is that entry.
It is idempotent: a checkout that was patched before picks up only the edits it lacks.

Usage: patch-firmware.py [MU_SILICIUM_DIR]   (defaults to $UNIXNU_UEFI)
       patch-firmware.py --selftest
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]

# Marker of a patched checkout: the line only this script introduces.
MARKER = 'enchiladaPkg/Drivers/EnchiladaBootMemoryDxe/EnchiladaBootMemoryDxe.inf'

# (file relative to enchiladaPkg, original, replacement, marker). `original` must appear exactly
# once when the edit has not been applied, so an upstream change stops the script instead of
# silently producing a firmware without a boot manager or without an XNU loader.
EDITS = [
    ('enchilada.dsc', '  enchilada/AcpiTables.inf\n',
     '  enchilada/AcpiTables.inf\n\n'
     '  #\n  # UniXNU: the boot manager application and the driver that creates its boot option.\n'
     '  #\n'
     '  UniXNUPkg/Application/UniXNU/UniXNU.inf\n'
     '  UniXNUPkg/Driver/UniXNUDxe/UniXNUDxe.inf\n\n'
     '  #\n  # The boot image ramdisk as a block device: the payload FAT volume.\n'
     '  #\n'
     '  enchiladaPkg/Drivers/EnchiladaBootMemoryDxe/EnchiladaBootMemoryDxe.inf\n\n'
     '[LibraryClasses]\n'
     '  UniXNULib|UniXNUPkg/Library/UniXNULib/UniXNULib.inf\n'
     '  FdtLib|MdePkg/Library/BaseFdtLib/BaseFdtLib.inf\n',
     'enchiladaPkg/Drivers/EnchiladaBootMemoryDxe/EnchiladaBootMemoryDxe.inf'),
    # Separate edit, because this line can be missing from a checkout patched before it existed.
    ('enchilada.dsc', '  UniXNUPkg/Driver/UniXNUDxe/UniXNUDxe.inf\n',
     '  UniXNUPkg/Driver/UniXNUDxe/UniXNUDxe.inf\n\n'
     '  #\n  # The XNU loader. It installs gUniXNULoaderProtocolGuid, which is what UniXNU asks BDS\n'
     '  # for before it touches the payload; [payload] loader = "firmware" says it lives here.\n'
     '  #\n'
     '  DarwinBootPkg/Driver/DarwinBoot.inf\n',
     '  DarwinBootPkg/Driver/DarwinBoot.inf\n'),
    ('enchilada.fdf', '  INF SiliciumPkg/Drivers/SmBiosTableDxe/SmBiosTableDxe.inf\n',
     '  INF SiliciumPkg/Drivers/SmBiosTableDxe/SmBiosTableDxe.inf\n\n'
     '  # UniXNU\n'
     '  INF UniXNUPkg/Application/UniXNU/UniXNU.inf\n'
     '  INF UniXNUPkg/Driver/UniXNUDxe/UniXNUDxe.inf\n',
     '  INF UniXNUPkg/Driver/UniXNUDxe/UniXNUDxe.inf\n'),
    ('enchilada.fdf', '  INF UniXNUPkg/Driver/UniXNUDxe/UniXNUDxe.inf\n',
     '  INF UniXNUPkg/Driver/UniXNUDxe/UniXNUDxe.inf\n'
     '  # The XNU loader: it produces gUniXNULoaderProtocolGuid (loader = "firmware").\n'
     '  INF DarwinBootPkg/Driver/DarwinBoot.inf\n',
     '  INF DarwinBootPkg/Driver/DarwinBoot.inf\n'),
    # Loaded where uefi-sheng loads ShengBootMemoryDxe: after the device path protocol exists,
    # because a FAT volume needs it.
    ('Include/DXE.inc', '  INF MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf\n',
     '  INF MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf\n'
     '  INF enchiladaPkg/Drivers/EnchiladaBootMemoryDxe/EnchiladaBootMemoryDxe.inf\n',
     '  INF enchiladaPkg/Drivers/EnchiladaBootMemoryDxe/EnchiladaBootMemoryDxe.inf\n'),
]

# The four modules the firmware volume has to contain, by the UI name that ends up in the FFS.
MODULES = ('UniXNU', 'UniXNUDxe', 'DarwinBoot', 'EnchiladaBootMemoryDxe')


def read(path: Path):
    """Text of a file and its line ending; the checkout mixes LF and CRLF."""
    text = path.read_bytes().decode('utf-8')
    return text, '\r\n' if '\r\n' in text else '\n'


def replace_once(path: Path, original: str, replacement: str) -> None:
    text, eol = read(path)
    original, replacement = original.replace('\n', eol), replacement.replace('\n', eol)
    count = text.count(original)
    if count != 1:
        raise SystemExit(f'{path}: expected one match of {original!r}, found {count}')
    path.write_bytes(text.replace(original, replacement).encode('utf-8'))


def patch(uefi: Path, root: Path = ROOT) -> int:
    """Apply every edit the checkout lacks; return how many were added."""
    target = uefi / 'Platforms/OnePlus/enchiladaPkg'
    if not (target / 'enchilada.dsc').is_file():
        raise SystemExit(f'not a Mu-Silicium checkout with the OnePlus 6 port: {target}')
    if MARKER not in read(target / 'enchilada.dsc')[0]:
        memory = target / 'Drivers/EnchiladaBootMemoryDxe'
        if memory.exists():
            shutil.rmtree(memory)
        shutil.copytree(root / 'uefi/EnchiladaBootMemoryDxe', memory)
    added = 0
    for name, original, replacement, marker in EDITS:
        path = target / name
        text, eol = read(path)
        # The marker is written with '\n'; the checkout may store '\r\n', so compare in its ending.
        if marker.replace('\n', eol) in text:
            continue
        replace_once(path, original, replacement)
        added += 1
    return added


def selftest() -> int:
    """Patch a fixture built from the four anchor lines and check what changed."""
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        target = root / 'uefi/Platforms/OnePlus/enchiladaPkg'
        (target / 'Include').mkdir(parents=True)
        # The unpatched state of the pinned checkout: the two anchors, and neither UniXNU line.
        (target / 'enchilada.dsc').write_text(
            '  enchilada/AcpiTables.inf\n'
            '[LibraryClasses]\n', encoding='utf-8')
        (target / 'enchilada.fdf').write_text(
            '  INF SiliciumPkg/Drivers/SmBiosTableDxe/SmBiosTableDxe.inf\n', encoding='utf-8')
        (target / 'Include/DXE.inc').write_text(
            '  INF MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf\n', encoding='utf-8')
        (root / 'uefi/EnchiladaBootMemoryDxe').mkdir(parents=True)
        (root / 'uefi/EnchiladaBootMemoryDxe/EnchiladaBootMemoryDxe.inf').write_text('[Defines]\n', encoding='utf-8')

        assert patch(root / 'uefi', root) == len(EDITS), 'the first run applies every edit'
        text = (target / 'enchilada.dsc').read_text(encoding='utf-8')
        for name in MODULES:
            assert name in text or name in (target / 'enchilada.fdf').read_text(encoding='utf-8'), name
        assert (target / 'Drivers/EnchiladaBootMemoryDxe/EnchiladaBootMemoryDxe.inf').is_file()
        assert patch(root / 'uefi', root) == 0, 'a patched checkout is left alone'

        (target / 'Include/DXE.inc').write_text('  INF SomethingElse.inf\n', encoding='utf-8')
        try:
            patch(root / 'uefi', root)
        except SystemExit as error:
            assert 'expected one match' in str(error), error
        else:
            raise AssertionError('a checkout without the anchor must stop the script')

    print('patch-firmware selftest: three files patched, the second run is a no-op, '
          'and a missing anchor stops the script')
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('uefi', nargs='?', type=Path, help='Mu-Silicium checkout')
    parser.add_argument('--selftest', action='store_true')
    args = parser.parse_args()
    if args.selftest:
        return selftest()
    uefi = args.uefi or os.environ.get('UNIXNU_UEFI')
    if not uefi:
        raise SystemExit('no Mu-Silicium checkout: pass one, or set UNIXNU_UEFI')
    added = patch(Path(uefi).resolve())
    print(f'firmware port: {Path(uefi).resolve()} ' + ('already patched' if not added else f'{added} edit(s) applied'))
    return 0


if __name__ == '__main__':
    sys.exit(main())
