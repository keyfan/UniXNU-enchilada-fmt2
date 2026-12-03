#!/usr/bin/env python3
"""Hold the linked kernel to the Mach-O the board's loader expects.

`unixnu build kernel --skip-prelink` leaves a native Mach-O under the framework
checkout's `out/<os>/<config>/<device>/kernel/kernel.macho`.  The board hands that
file to DarwinBoot, which reads its load commands: the image has to be a 64-bit
arm64 executable whose `__TEXT` segment sits at the kernel's fixed KASLR base
(0xFFFFFFF007004000), and the entry point in its `LC_UNIXTHREAD` command has to
fall inside an executable segment.  A build that links but produces a dylib, a
host-arch image, or an entry outside the text is a payload that cannot start.

The checker reads the file itself rather than trusting a toolchain, so it runs
anywhere Python runs: there is no Mach-O parser on this host and CI's `llvm-objdump`
spelling is not worth pinning.

It also reports the two prelink segments, because they are the difference between
a kernel that starts and one that does not.  The kernel that booted this phone on
2026-11-03 (`work/tmp/kernel-probe-r24.macho`, 51,822,592 bytes) carried
`__PRELINK_TEXT` 0x6a4000 and `__PRELINK_INFO` 0x76000 -- 6.6 MiB of prelinked
kexts and the plist that describes them.  Every kernel this repository builds does
so with `--skip-prelink`, because prelink needs the iPadOS kernelcache, which is
not in the repository; the result is 18,673,240 bytes with both segments at 0x0.
`--require-prelink` turns that fact into a gate, and the flash runbook uses it:
a probe flashed with an unprelinked kernel draws the menu and dies at the
hand-off, which is exactly what the 2026-12-03 probe measured.
"""
import argparse
import glob
import os
import re
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / 'board.toml'
WORKFLOW = ROOT / '.github/workflows/format2.yml'

MAGIC_64 = 0xFEEDFACF
CPU_TYPE_ARM64 = 0x0100000C
CPU_SUBTYPE_ARM64_ALL = 0x0
MH_EXECUTE = 0x2
LC_SEGMENT_64 = 0x19
LC_UNIXTHREAD = 0x5
ARM_THREAD_STATE64 = 6
VM_PROT_EXECUTE = 0x4
TEXT_VMADDR = 0xFFFFFFF007004000
TEXT_FILEOFF = 0
PRELINK_SEGMENTS = ('__PRELINK_TEXT', '__PRELINK_INFO')
# Measured on the only kernel that has started XNU on this phone (2026-11-03).
BASELINE_PRELINK = {'__PRELINK_TEXT': 0x6A4000, '__PRELINK_INFO': 0x76000}

IMAGE_STEP = '- name: Check the kernel image'
DEFAULT_PATTERNS = (
    '../UniXNU-fmt2/out/*/*/*/kernel/kernel.macho',
    'build/kernel/kernel.macho',
)


def find_kernel(explicit):
    if explicit:
        return [Path(item) for item in explicit if Path(item).is_file()]
    found = []
    for pattern in DEFAULT_PATTERNS:
        found.extend(Path(item) for item in glob.glob(str(ROOT / pattern)))
    return found


def cstring(raw):
    return raw.split(b'\x00', 1)[0].decode('ascii', 'replace')


def parse(path):
    """Return the header facts and segments of one Mach-O, or (None, error)."""
    data = path.read_bytes()
    if len(data) < 32:
        return None, f'{path}: only {len(data)} bytes, shorter than a Mach-O header'
    magic, cpu_type, cpu_subtype, file_type, ncmds, sizeofcmds, flags, _ = struct.unpack_from(
        '<IiiIIIII', data, 0)
    if magic != MAGIC_64:
        return None, f'{path}: magic 0x{magic:08x}, not MH_MAGIC_64'
    facts = {'cpu_type': cpu_type, 'cpu_subtype': cpu_subtype, 'file_type': file_type,
             'ncmds': ncmds, 'sizeofcmds': sizeofcmds, 'flags': flags, 'segments': [],
             'entry': None, 'bytes': len(data)}
    offset = 32
    for _ in range(ncmds):
        if offset + 8 > len(data):
            return None, f'{path}: load commands run past the end of the file'
        cmd, cmdsize = struct.unpack_from('<II', data, offset)
        if cmdsize < 8 or offset + cmdsize > len(data):
            return None, f'{path}: load command at {offset} has size {cmdsize}'
        if cmd == LC_SEGMENT_64:
            segname = cstring(data[offset + 8:offset + 24])
            vmaddr, vmsize, fileoff, filesize, maxprot, _initprot, nsects, _flags = \
                struct.unpack_from('<QQQQiiII', data, offset + 24)
            facts['segments'].append({'name': segname, 'vmaddr': vmaddr, 'vmsize': vmsize,
                                      'fileoff': fileoff, 'filesize': filesize,
                                      'maxprot': maxprot, 'sects': nsects})
        elif cmd == LC_UNIXTHREAD:
            flavor, count = struct.unpack_from('<II', data, offset + 8)
            if flavor == ARM_THREAD_STATE64 and count * 4 >= 272:
                facts['entry'] = struct.unpack_from('<Q', data, offset + 16 + 32 * 8)[0]
        offset += cmdsize
    return facts, None


def prelink_sizes(facts):
    """The vmsize of each prelink segment, zero when the segment is absent."""
    sizes = {name: 0 for name in PRELINK_SEGMENTS}
    for segment in facts['segments']:
        if segment['name'] in sizes:
            sizes[segment['name']] = segment['vmsize']
    return sizes


def check_macho(facts, label, require_prelink=False):
    problems = []
    if facts['cpu_type'] != CPU_TYPE_ARM64:
        problems.append(f'{label}: cputype 0x{facts["cpu_type"]:08x}, not arm64 (0x0100000c)')
    if facts['cpu_subtype'] != CPU_SUBTYPE_ARM64_ALL:
        problems.append(f'{label}: cpusubtype 0x{facts["cpu_subtype"]:08x}, not ARM64_ALL')
    if facts['file_type'] != MH_EXECUTE:
        problems.append(f'{label}: filetype {facts["file_type"]}, not MH_EXECUTE (2)')
    text = [s for s in facts['segments'] if s['name'] == '__TEXT']
    if not text:
        problems.append(f'{label}: no __TEXT segment')
    else:
        if len(text) != 1:
            problems.append(f'{label}: {len(text)} __TEXT segments, expected one')
        first = text[0]
        if first['vmaddr'] != TEXT_VMADDR:
            problems.append(f'{label}: __TEXT vmaddr 0x{first["vmaddr"]:016x}, '
                            f'not the kernel base 0x{TEXT_VMADDR:016x}')
        if first['fileoff'] != TEXT_FILEOFF:
            problems.append(f'{label}: __TEXT fileoff {first["fileoff"]}, expected 0')
    if facts['entry'] is None:
        problems.append(f'{label}: no LC_UNIXTHREAD with ARM_THREAD_STATE64 entry')
    else:
        holders = [s for s in facts['segments']
                   if s['vmaddr'] <= facts['entry'] < s['vmaddr'] + s['vmsize']
                   and s['maxprot'] & VM_PROT_EXECUTE]
        if not holders:
            problems.append(f'{label}: entry 0x{facts["entry"]:016x} is not inside an '
                            'executable segment')
    if not any(s['name'] == '__LINKEDIT' for s in facts['segments']):
        problems.append(f'{label}: no __LINKEDIT segment')
    sizes = prelink_sizes(facts)
    if require_prelink and not all(sizes.values()):
        empty = ', '.join(f'{name} 0x{size:x}' for name, size in sizes.items())
        baseline = ', '.join(f'{name} 0x{size:x}' for name, size in BASELINE_PRELINK.items())
        problems.append(
            f'{label}: no prelinked kexts ({empty}), so XNU has nothing to start from; '
            f'the kernel that booted this phone on 2026-11-03 carried {baseline}')
    covered = max((s['fileoff'] + s['filesize']) for s in facts['segments'])
    if covered > facts['bytes']:
        problems.append(f'{label}: segments claim {covered} bytes, the file has {facts["bytes"]}')
    return problems


def check_workflow():
    problems = []
    if not WORKFLOW.is_file():
        return ['format2.yml is missing']
    text = WORKFLOW.read_text(encoding='utf-8')
    if not re.search(r'^\s*-\s*name: Check the kernel image\s*$', text, re.M):
        problems.append('format2.yml: no "Check the kernel image" step')
    elif not re.search(r'^\s*run: python scripts/check-kernel-image\.py\s*$', text, re.M):
        problems.append('format2.yml: the kernel image step does not call '
                        'scripts/check-kernel-image.py')
    return problems


def selftest(problems):
    """The prelink rule has to pass a kernel that has kexts and fail one that does not."""
    def build(with_prelink):
        segments = [('__TEXT', 0xFFFFFFF007004000, 0x1000, 0, 0x1000, 0x5),
                    ('__LINKEDIT', 0xFFFFFFF008000000, 0x100, 0x1200, 0x100, 0x1)]
        if with_prelink:
            segments.insert(1, ('__PRELINK_TEXT', 0xFFFFFFF004004000, 0x100, 0x1000, 0x100, 0x5))
            segments.insert(2, ('__PRELINK_INFO', 0xFFFFFFF008100000, 0x100, 0x1100, 0x100, 0x1))
        commands = bytearray()
        for name, vmaddr, vmsize, fileoff, filesize, maxprot in segments:
            commands += struct.pack('<II', LC_SEGMENT_64, 72)
            commands += name.encode('ascii').ljust(16, b'\x00')
            commands += struct.pack('<QQQQiiII', vmaddr, vmsize, fileoff, filesize,
                                    maxprot, maxprot, 0, 0)
        entry = 0xFFFFFFF007004800
        commands += struct.pack('<II', LC_UNIXTHREAD, 288)
        commands += struct.pack('<II', ARM_THREAD_STATE64, 68)
        state = bytearray(272)
        struct.pack_into('<Q', state, 32 * 8, entry)
        commands += bytes(state)
        header = struct.pack('<IiiIIIII', MAGIC_64, CPU_TYPE_ARM64, CPU_SUBTYPE_ARM64_ALL,
                             MH_EXECUTE, len(segments) + 1, len(commands), 0, 0)
        return header + bytes(commands)

    for with_prelink, want_failure in ((True, False), (False, True)):
        blob = build(with_prelink)
        handle, name = tempfile.mkstemp(suffix='.macho')
        os.close(handle)
        path = Path(name)
        try:
            path.write_bytes(blob + bytes(max(0, 0x1400 - len(blob))))
            facts, error = parse(path)
            if error:
                problems.append(f'selftest: parse rejected the fixture: {error}')
                continue
            found = check_macho(facts, 'fixture', require_prelink=True)
            if want_failure and not any('no prelinked kexts' in item for item in found):
                problems.append('selftest: a kernel with no prelink segments passed the gate')
            if not want_failure and found:
                problems.append(f'selftest: a prelinked kernel failed the gate: {found[0]}')
        finally:
            path.unlink()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--kernel', action='append', default=[],
                        help='a kernel.macho (repeatable); default: the framework out/ tree')
    parser.add_argument('--require-prelink', action='store_true',
                        help='refuse a kernel with no __PRELINK_TEXT/__PRELINK_INFO: '
                             'it will draw the menu and die at the hand-off')
    args = parser.parse_args()
    images = find_kernel(args.kernel)
    problems = []
    selftest(problems)
    if not images:
        print('skip: no kernel image here (run unixnu build kernel first)')
    for image in images:
        facts, error = parse(image)
        if error:
            problems.append(error)
            continue
        before = len(problems)
        problems.extend(check_macho(facts, str(image), require_prelink=args.require_prelink))
        if len(images) == 1 and not problems:
            text = [s for s in facts['segments'] if s['name'] == '__TEXT'][0]
            sizes = prelink_sizes(facts)
            prelink = ', '.join(f'{name} 0x{size:x}' for name, size in sizes.items())
            print(f'ok: {image.name} is a 64-bit arm64 MH_EXECUTE ({facts["bytes"]} bytes, '
                  f'{facts["ncmds"]} load commands), its __TEXT is at '
                  f'0x{text["vmaddr"]:016x}+0x{text["vmsize"]:x}, and the entry '
                  f'0x{facts["entry"]:016x} falls inside an executable segment ({prelink})')
        if len(problems) == before and not all(prelink_sizes(facts).values()):
            print('note: this kernel is unprelinked, so a payload built from it reaches the '
                  'UniXNU menu and dies at the hand-off; pass --require-prelink to make that '
                  'a failure, and supply the iPadOS kernelcache to unixnu build kernel to fix it')
    problems.extend(check_workflow())
    if problems:
        for problem in problems:
            print(f'FAIL: {problem}')
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
