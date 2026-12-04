#!/usr/bin/env python3
"""Patch the pinned Mu-Silicium checkout so its firmware volume carries this board's boot path.

The pinned checkout ships `Platforms/OnePlus/enchiladaPkg` (display, UFS, USB), but it does not
ship the things UniXNU boots through:

  * `UniXNUPkg/Application/UniXNU` and `UniXNUPkg/Driver/UniXNUDxe` — the boot manager and the
    driver that publishes its boot option, so BDS has something to run without a disk;
  * `DarwinBootPkg/Driver/DarwinBoot` — the XNU loader. It installs
    `gUniXNULoaderProtocolGuid`, which is what UniXNU asks BDS for before it touches the
    payload (`[payload] loader = "firmware"` in board.toml says exactly that);
  * `enchiladaPkg/Drivers/EnchiladaBootMemoryDxe` — the boot image ramdisk as a block device,
    so a FAT image appended to the boot image shows up as a normal volume;
  * the uefi-sheng SEC fixes the boot-memory driver depends on: the first argument (x0) the
    previous stage entered SEC with is kept in a HOB, and the data caches the previous stage left
    behind are cleaned and invalidated before this stage's first store. Without the HOB
    declaration in `SiliciumPkg.dec` the driver does not even build (`error 4000: Value of Guid
    [gSiliciumEntryArgHobGuid] is not found under [Guids]`);
  * the uefi-sheng BootShim fixes: the ARM64 header describes shim + firmware volume, and the
    copied volume is cleaned to the point of coherency and the I-cache invalidated before the
    jump.

The framework's `scripts/unixnu/firmware.py` runs the `[firmware].preflight` entries with
`UNIXNU_UEFI` pointing at the checkout, before ED II is invoked; this script is that entry.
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
    # The panel relay: XNU's early panic has no console and no mapped panic log, so the panic
    # screen hook leaves the text in DRAM and this driver puts it on the screen before the
    # hand-off banner can paint over it. Separate edits, in the same shape as the two above, so a
    # checkout patched before this driver existed picks it up.
    ('enchilada.dsc', '  enchiladaPkg/Drivers/EnchiladaBootMemoryDxe/EnchiladaBootMemoryDxe.inf\n',
     '  enchiladaPkg/Drivers/EnchiladaBootMemoryDxe/EnchiladaBootMemoryDxe.inf\n'
     '  enchiladaPkg/Drivers/EnchiladaPanicRelayDxe/EnchiladaPanicRelayDxe.inf\n',
     'enchiladaPkg/Drivers/EnchiladaPanicRelayDxe/EnchiladaPanicRelayDxe.inf\n'),
    ('Include/DXE.inc', '  INF enchiladaPkg/Drivers/EnchiladaBootMemoryDxe/EnchiladaBootMemoryDxe.inf\n',
     '  INF enchiladaPkg/Drivers/EnchiladaBootMemoryDxe/EnchiladaBootMemoryDxe.inf\n'
     '  INF enchiladaPkg/Drivers/EnchiladaPanicRelayDxe/EnchiladaPanicRelayDxe.inf\n',
     '  INF enchiladaPkg/Drivers/EnchiladaPanicRelayDxe/EnchiladaPanicRelayDxe.inf\n'),
]

# SEC of SiliciumPkg, shared by every device of the checkout; the uefi-sheng fixes, unchanged for
# this board (they are SoC independent). The .dec entry is not optional: EnchiladaBootMemoryDxe
# consumes gSiliciumEntryArgHobGuid, and EDK II refuses to build an INF whose GUID no package
# declares.
SEC = 'Silicon/Silicium/SiliciumPkg'
SEC_MARK = 'gSiliciumEntryArgHobGuid'
SEC_EDITS = [
    ('SiliciumPkg.dec', '[Guids]\n  gSiliciumPkgTokenSpaceGuid          = { 0x055720A6, 0xA739, 0x0047, { 0xBE, 0xC1, 0x67, 0xFC, 0x38, 0x34, 0x54, 0x53 } }\n',
     '[Guids]\n  gSiliciumPkgTokenSpaceGuid          = { 0x055720A6, 0xA739, 0x0047, { 0xBE, 0xC1, 0x67, 0xFC, 0x38, 0x34, 0x54, 0x53 } }\n\n'
     '  # HOB holding the first argument (x0) the previous stage entered SEC with.\n'
     '  # A Linux-style boot loader passes the physical address of a flattened DT.\n'
     '  gSiliciumEntryArgHobGuid            = { 0xDAEE82E6, 0x8090, 0x4E72, { 0xBF, 0xB9, 0x78, 0xC1, 0x3C, 0xD4, 0xE3, 0x59 } }\n'),
    ('Sec/Sec.inf', '[Guids]\n  gArmMpCoreInfoGuid\n', '[Guids]\n  gArmMpCoreInfoGuid\n  gSiliciumEntryArgHobGuid\n'),
    ('Sec/Sec.c', '#include "Sec.h"\n',
     '#include "Sec.h"\n\n'
     '// First argument (x0) of the previous stage, saved by ModuleEntryPoint.S\n'
     'extern UINT64  gSecEntryArg0;\n\n'
     'VOID\nSecCleanInvalidateDataCacheAll (\n  VOID\n  );\n'),
    ('Sec/Sec.c', '  // Build CPU HOB\n',
     '  // Pass on what the previous stage handed over in x0 (a DT address for a\n'
     '  // Linux-style boot loader), so a DXE driver can use it.\n'
     '  {\n    UINT64  EntryArg = gSecEntryArg0;\n\n'
     '    BuildGuidDataHob (&gSiliciumEntryArgHobGuid, &EntryArg, sizeof (EntryArg));\n  }\n\n'
     '  // Build CPU HOB\n'),
    ('Sec/Sec.c', 'SecEntry (VOID)\n{\n  // Disable Data Cache\n',
     'SecEntry (VOID)\n{\n'
     '  // The previous stage ran with its caches on. Clean and invalidate them before anything else: the UEFI writes its HOB tables and heap with\n'
     '  // the MMU and caches off, and lines the previous stage left would hide those writes (or be written back over them) once the caches are on.\n'
     '  SecCleanInvalidateDataCacheAll ();\n\n'
     '  // Disable Data Cache\n'),
    ('Sec/AArch64/ModuleEntryPoint.S', 'ASM_FUNC (_ModuleEntryPoint)\n  // Do Platform Specific Initialization\n',
     'ASM_FUNC (_ModuleEntryPoint)\n'
     '  // Before the first store of this stage: clean and invalidate the data caches the previous stage filled (x0 is kept in x20).\n'
     '  mov   x20, x0\n  bl    ASM_PFX (SecCleanInvalidateDataCacheAll)\n  mov   x0, x20\n\n'
     '  // Keep x0 for the platform. It is the address of the DT a Linux-style boot\n'
     '  // loader hands over. The slot is in this section, which is in RAM here.\n'
     '  adr   x1, ASM_PFX (gSecEntryArg0)\n  str   x0, [x1]\n\n'
     '  // Do Platform Specific Initialization\n'),
]
SEC_APPEND = {
    'Sec/AArch64/ModuleEntryPoint.S': '''
  // First argument of the previous stage, written once at entry
  .align 3
  .global ASM_PFX (gSecEntryArg0)
ASM_PFX (gSecEntryArg0):
  .quad 0
''',
}
SEC_HELPER = '''//
// Cleans and invalidates every data cache level up to the Level of Coherence by set/way (the standard sequence: CLIDR_EL1 levels,
// CSSELR_EL1 to select, CCSIDR_EL1 geometry, DC CISW). The previous stage ran with its caches on and leaves lines behind that the UEFI,
// running with the MMU and caches off until ArmConfigureMmu, never wrote: once the caches are on, those stale lines would hide the
// DRAM contents (HOB tables, heap) written in between, or be written back over them. Cleaning keeps what the previous stage wrote.
// Corrupts x0-x11; callable with the MMU on or off.
//
ASM_FUNC (SecCleanInvalidateDataCacheAll)
  dmb   sy
  mrs   x0, clidr_el1
  and   x3, x0, #0x7000000          // LoC, shifted
  lsr   x3, x3, #23                 // LoC * 2
  cbz   x3, 5f
  mrs   x1, id_aa64mmfr2_el1
  ubfx  x8, x1, #20, #4             // CCIDX
  mov   x10, #0                     // level * 2
1:
  add   x2, x10, x10, lsr #1
  lsr   x1, x0, x2
  and   x1, x1, #7                  // cache type of this level
  cmp   x1, #2
  b.lt  4f                          // no data cache here
  msr   csselr_el1, x10
  isb
  mrs   x1, ccsidr_el1
  and   x2, x1, #7
  add   x2, x2, #4                  // log2 (line bytes)
  cbz   x8, 6f
  ubfx  x4, x1, #3, #21             // CCIDX: associativity - 1
  ubfx  x7, x1, #32, #24            // CCIDX: sets - 1
  b     7f
6:
  ubfx  x4, x1, #3, #10             // associativity - 1
  ubfx  x7, x1, #13, #15            // sets - 1
7:
  clz   w5, w4                      // bit position of the way field
2:
  mov   x9, x4
3:
  lsl   x6, x9, x5
  orr   x11, x10, x6                // way and level
  lsl   x6, x7, x2
  orr   x11, x11, x6                // set
  dc    cisw, x11
  subs  x9, x9, #1
  b.ge  3b
  subs  x7, x7, #1
  b.ge  2b
4:
  add   x10, x10, #2
  cmp   x3, x10
  b.gt  1b
5:
  mov   x10, #0
  msr   csselr_el1, x10
  dsb   sy
  isb
  ret

'''

# BootShim, shared by every device of the checkout; the ARM64 header describes the shim plus the
# firmware volume, which unixnu bootimg checks, and the copied firmware volume is cleaned to the
# point of coherency and the instruction cache invalidated before the jump into it.
SHIM = 'BootShim/BootShim.S'
SHIM_MARK = '/* Complete shim and payload */'
SHIM_EDITS = [
    ('  .quad FD_SIZE         /* Image Size */', '  .quad FD_SIZE + (_Payload - _Head) ' + SHIM_MARK),
    ('  b.ne  _CopyLoop\n  ldr   x5, =FD_BASE\n',
     '  b.ne  _CopyLoop\n  ldr   x5, =FD_BASE\n\n'
     '  /* Publish the copied instructions before executing them. */\n'
     '  dsb   sy\n  mrs   x9, ctr_el0\n  ubfx  x9, x9, #16, #4\n  mov   x10, #4\n  lsl   x9, x10, x9\n'
     '  sub   x10, x9, #1\n  bic   x8, x5, x10\n  ldr   x7, =FD_SIZE\n  add   x7, x5, x7\n\n'
     '_CleanLoop:\n  dc    cvac, x8\n  add   x8, x8, x9\n  cmp   x8, x7\n  b.lo  _CleanLoop\n'
     '  dsb   sy\n  ic    iallu\n  dsb   sy\n  isb\n'),
    ('  b     _Dead\n', '  b     _Dead\n.ltorg\n'),
]

# Every edit this script can apply, for the selftest's expected count.
TOTAL = len(EDITS) + len(SEC_EDITS) + len(SEC_APPEND) + 1 + len(SHIM_EDITS)

# The five modules the firmware volume has to contain, by the UI name that ends up in the FFS.
MODULES = ('UniXNU', 'UniXNUDxe', 'DarwinBoot', 'EnchiladaBootMemoryDxe', 'EnchiladaPanicRelayDxe')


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


def append(path: Path, addition: str) -> None:
    text, eol = read(path)
    path.write_bytes((text + addition.replace('\n', eol)).encode('utf-8'))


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
    relay = target / 'Drivers/EnchiladaPanicRelayDxe'
    if not (relay / 'EnchiladaPanicRelayDxe.inf').is_file():
        if relay.exists():
            shutil.rmtree(relay)
        shutil.copytree(root / 'uefi/EnchiladaPanicRelayDxe', relay)
    added = 0
    for name, original, replacement, marker in EDITS:
        path = target / name
        text, eol = read(path)
        # The marker is written with '\n'; the checkout may store '\r\n', so compare in its ending.
        if marker.replace('\n', eol) in text:
            continue
        replace_once(path, original, replacement)
        added += 1

    sec = uefi / SEC
    if SEC_MARK in read(sec / 'SiliciumPkg.dec')[0]:
        pass
    else:
        for name, original, replacement in SEC_EDITS:
            replace_once(sec / name, original, replacement)
        for name, text in SEC_APPEND.items():
            append(sec / name, text)
        replace_once(sec / 'Sec/AArch64/Helper.S', 'ASM_FUNCTION_REMOVE_IF_UNREFERENCED',
                     SEC_HELPER + 'ASM_FUNCTION_REMOVE_IF_UNREFERENCED')
        added += len(SEC_EDITS) + len(SEC_APPEND) + 1

    shim = uefi / SHIM
    if SHIM_MARK in read(shim)[0]:
        pass
    else:
        for original, replacement in SHIM_EDITS:
            replace_once(shim, original, replacement)
        added += len(SHIM_EDITS)
    return added


def _write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding='utf-8')


def selftest() -> int:
    """Patch a fixture built from the anchor lines and check what changed."""
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        target = root / 'uefi/Platforms/OnePlus/enchiladaPkg'
        # The unpatched state of the pinned checkout: the anchors, and none of the added lines.
        _write(target / 'enchilada.dsc', '  enchilada/AcpiTables.inf\n[LibraryClasses]\n')
        _write(target / 'enchilada.fdf', '  INF SiliciumPkg/Drivers/SmBiosTableDxe/SmBiosTableDxe.inf\n')
        _write(target / 'Include/DXE.inc', '  INF MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf\n')
        _write(root / 'uefi/EnchiladaBootMemoryDxe/EnchiladaBootMemoryDxe.inf', '[Defines]\n')
        _write(root / 'uefi/EnchiladaPanicRelayDxe/EnchiladaPanicRelayDxe.inf', '[Defines]\n')
        sec = root / 'uefi/Silicon/Silicium/SiliciumPkg'
        _write(sec / 'SiliciumPkg.dec',
               '[Guids]\n  gSiliciumPkgTokenSpaceGuid          = { 0x055720A6, 0xA739, 0x0047, { 0xBE, 0xC1, 0x67, 0xFC, 0x38, 0x34, 0x54, 0x53 } }\n')
        _write(sec / 'Sec/Sec.inf', '[Guids]\n  gArmMpCoreInfoGuid\n')
        _write(sec / 'Sec/Sec.c', '#include "Sec.h"\n  // Build CPU HOB\nSecEntry (VOID)\n{\n  // Disable Data Cache\n')
        _write(sec / 'Sec/AArch64/ModuleEntryPoint.S', 'ASM_FUNC (_ModuleEntryPoint)\n  // Do Platform Specific Initialization\n')
        _write(sec / 'Sec/AArch64/Helper.S', 'ASM_FUNCTION_REMOVE_IF_UNREFERENCED\n')
        _write(root / 'uefi/BootShim/BootShim.S',
               '  .quad FD_SIZE         /* Image Size */\n  b.ne  _CopyLoop\n  ldr   x5, =FD_BASE\n  b     _Dead\n')

        assert patch(root / 'uefi', root) == TOTAL, 'the first run applies every edit'
        text = (target / 'enchilada.dsc').read_text(encoding='utf-8')
        for name in MODULES:
            assert name in text or name in (target / 'enchilada.fdf').read_text(encoding='utf-8'), name
        assert (target / 'Drivers/EnchiladaBootMemoryDxe/EnchiladaBootMemoryDxe.inf').is_file()
        assert (target / 'Drivers/EnchiladaPanicRelayDxe/EnchiladaPanicRelayDxe.inf').is_file()
        assert 'gSiliciumEntryArgHobGuid' in (sec / 'SiliciumPkg.dec').read_text(encoding='utf-8')
        assert patch(root / 'uefi', root) == 0, 'a patched checkout is left alone'

        _write(target / 'Include/DXE.inc', '  INF SomethingElse.inf\n')
        try:
            patch(root / 'uefi', root)
        except SystemExit as error:
            assert 'expected one match' in str(error), error
        else:
            raise AssertionError('a checkout without the anchor must stop the script')

    print('patch-firmware selftest: three files patched, the SEC keeps the entry argument, '
          'the second run is a no-op, and a missing anchor stops the script')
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
