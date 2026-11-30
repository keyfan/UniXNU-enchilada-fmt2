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
"""
import argparse
import glob
import re
import struct
import sys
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


def check_macho(facts, label):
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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--kernel', action='append', default=[],
                        help='a kernel.macho (repeatable); default: the framework out/ tree')
    args = parser.parse_args()
    images = find_kernel(args.kernel)
    problems = []
    if not images:
        print('skip: no kernel image here (run unixnu build kernel first)')
    for image in images:
        facts, error = parse(image)
        if error:
            problems.append(error)
            continue
        problems.extend(check_macho(facts, str(image)))
        if len(images) == 1 and not problems:
            text = [s for s in facts['segments'] if s['name'] == '__TEXT'][0]
            print(f'ok: {image.name} is a 64-bit arm64 MH_EXECUTE ({facts["bytes"]} bytes, '
                  f'{facts["ncmds"]} load commands), its __TEXT is at '
                  f'0x{text["vmaddr"]:016x}+0x{text["vmsize"]:x}, and the entry '
                  f'0x{facts["entry"]:016x} falls inside an executable segment')
    problems.extend(check_workflow())
    if problems:
        for problem in problems:
            print(f'FAIL: {problem}')
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
