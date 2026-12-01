#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the attach window table against the device tree it came from.

`package/Sdm845GpuAttach.c` does not know where its six windows are: the driver
passes the base and size of each one after mapping it from the device tree.  So
the only record of "which window" is the header's comment plus the caller's
`req->windows[]`, and a stale comment is exactly the kind of mistake that shows up
as a register write landing in the wrong block on a phone.  This check pins the
board's five measured device tree nodes, reads the SoC layer's `reg` values, and
then holds the header's minimum sizes, the RSCC slice and the unused `reg`
entries against them.

The device tree is authoritative here rather than the header, because the caller
gets its windows from the tree; the header only says how much of each window the
modules need.  Two things are checked on top of the addresses:

  * every minimum fits inside the node's own size, so a caller passing exactly the
    node's window is never refused, and
  * the derived RSCC slice (core window from +0x23000 to its end) covers the
    highest RSC register the module writes -- dword 0x184, byte 0x610 -- and is
    taken to the window's end rather than claimed as a block of its own,
  * the GMU node's three entries are the core block, the PDC block and the PDC
    sequencer block, each big enough for what is written through it, and
  * the driver binds all four blocks: core and PDC and PDC sequencer from the
    node's three entries by name, and the RSC slice derived from the core window
    instead of aliasing the PDC entry into the RSC slot.

Usage: python scripts/check-gpu-windows.py [--soc ../UniXNU-sdm845-common]
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / 'package/Sdm845GpuAttach.h'

# The five measured nodes, in the order Sdm845GpuAttach.h documents them.  A tuple is
# (label, expected base, expected reg count, header macro for the minimum the modules need).
NODES = [
    ('gmu', 0x0506A000, 3, 'SDM845_GPU_ATTACH_MIN_CORE'),
    ('gpu', 0x05000000, 2, 'SDM845_GPU_ATTACH_MIN_GPU'),
    ('gcc', 0x00100000, 1, 'SDM845_GPU_ATTACH_MIN_GCC'),
    ('gpucc', 0x05090000, 1, 'SDM845_GPU_ATTACH_MIN_GPUCC'),
    ('adreno_smmu', 0x05040000, 1, 'SDM845_GPU_ATTACH_MIN_SMMU'),
]
# The PDC has no window of the SoC layer's own: it is the GMU node's second entry, and
# the PDC sequencer microcode a third. Linux keeps them apart -- a6xx_gmu_rpmh_init()
# writes the microcode through `seqptr` and the TCS banks through `pdcptr` -- so they
# are two windows here as well.
PDC_INDEX, PDC_BASE, PDC_MIN = 1, 0x0B280000, 'SDM845_GPU_ATTACH_MIN_PDC'
PDC_SEQ_INDEX, PDC_SEQ_BASE, PDC_SEQ_MIN = 2, 0x0B480000, 'SDM845_GPU_ATTACH_MIN_PDC_SEQ'
# Floors derived from the words each block carries, not from the node's size: five microcode
# words at dwords 0..4, and the TCS3 command data at dword 0x15e3 plus its own four bytes.
PDC_SEQ_FLOOR = 5 * 4
PDC_FLOOR = 0x15e3 * 4 + 4

# The driver's binding, in drivers/Adreno650/NativeAdrenoService.cpp.
SERVICE = ROOT / 'drivers/Adreno650/NativeAdrenoService.cpp'

LABEL = re.compile(r'(?m)^[ \t]*([A-Za-z_][\w-]*)[ \t]*:[ \t]*[A-Za-z0-9,_@.-]+[ \t]*\{')
REG = re.compile(r'reg[ \t]*=[ \t]*((?:<[^>]*>\s*,?\s*)+)')
GROUP = re.compile(r'<([^>]*)>')
INTEGER = re.compile(r'0x[0-9a-fA-F]+|\d+')


def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', lambda m: '\n' * m.group(0).count('\n'), text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)


def node_body(text, label):
    """The braced body of `label`, found by counting braces from its opening one."""
    match = None
    for candidate in LABEL.finditer(text):
        if candidate.group(1) == label:
            match = candidate
            break
    if match is None:
        return None
    depth, start = 0, match.end() - 1
    for i in range(start, len(text)):
        if text[i] == '{':
            depth += 1
        elif text[i] == '}':
            depth -= 1
            if depth == 0:
                return text[start + 1:i], text.count('\n', 0, start) + 1
    return None


def reg_entries(body, address_cells=2, size_cells=2):
    """`reg` as (address, size) entries. The SoC layer's root is 2/2 cells, unlike the
    board file, so a pair-per-two-cells reading would take the top address cell as the base."""
    entries = []
    for match in REG.finditer(body):
        numbers = []
        for group in GROUP.finditer(match.group(1)):
            numbers += [int(v, 0) for v in INTEGER.findall(group.group(1))]
        i, stride = 0, address_cells + size_cells
        while i + stride <= len(numbers):
            address = size = 0
            for k in range(address_cells):
                address = (address << 32) | numbers[i + k]
            for k in range(size_cells):
                size = (size << 32) | numbers[i + address_cells + k]
            entries.append((address, size))
            i += stride
    return entries


def header_macros(path):
    macros = {}
    for line in path.read_text(encoding='utf-8').splitlines():
        match = re.match(r'#define[ \t]+(SDM845_GPU_ATTACH_\w+)[ \t]+(0x[0-9a-fA-F]+|\d+)u?\b', line)
        if match:
            macros[match.group(1)] = int(match.group(2), 0)
    return macros


def check_driver(problems):
    """The four blocks, bound by name, with the RSC slice derived rather than aliased."""
    if not SERVICE.is_file():
        problems.append(f'{SERVICE.name} is missing; the driver binding cannot be checked')
        return 0
    text = strip_comments(SERVICE.read_text(encoding='utf-8'))
    checked = 0
    # Each block is filled from the tree entry it belongs to. The old code looped
    # `gmu_windows[index] = node->windowAddress(index)`, which put the PDC block in the
    # RSC slot and the sequencer in the PDC slot; nothing named the mistake because the
    # PDC's own size satisfied the RSC pin by accident.
    for block, index in (('ShengGmuCore', 0), ('ShengGmuPdc', PDC_INDEX), ('ShengGmuPdcSeq', PDC_SEQ_INDEX)):
        want = f'gmu_windows[{block}].base=node->windowAddress({index})'
        if want.replace(' ', '') not in text.replace(' ', ''):
            problems.append(f'the driver does not bind {block} from the tree entry {index}')
        else:
            checked += 1
    # The two assignments span lines and carry a cast, so match the shape rather than a
    # literal: `... [ShengGmuRscc].base = <cast> ... [ShengGmuCore].base ... OFFSET` and the
    # same for the size. What matters is that the slice comes from the CORE window.
    flat = re.sub(r'\s+', ' ', text)
    base = re.search(r'gmu_windows\[ShengGmuRscc\]\.base\s*=([^;]*);', flat)
    if base is None or 'ShengGmuCore' not in base.group(1) or 'SDM845_GPU_ATTACH_RSCC_OFFSET' not in base.group(1):
        problems.append('the driver does not derive the RSC slice from the core window')
    else:
        checked += 1
    size = re.search(r'gmu_windows\[ShengGmuRscc\]\.bytes\s*=([^;]*);', flat)
    if size is None or 'ShengGmuCore' not in size.group(1) or 'SDM845_GPU_ATTACH_RSCC_OFFSET' not in size.group(1):
        problems.append('the driver does not size the RSC slice from the core window')
    else:
        checked += 1
    if 'gmu_windows[index]' in text.replace(' ', ''):
        problems.append('the driver loops its windows by index again')
    return checked


# MIGRATION.md is a changelog that quotes the old sentence on purpose, so it is not scanned.
DOCS = [ROOT / 'package/Sdm845GpuAttach.h', ROOT / 'package/README.md']
DENIAL = re.compile(r'(gmu_pdc_seq|cx_mem)[^\n]{0,120}(is not used|not used by|unused)', re.I)
USED_NAMES = ('gmu_pdc_seq', 'cx_mem')
USED = {
    'gmu_pdc_seq': re.compile(r'gmu_pdc_seq[^\n]{0,200}(fourth|sequencer microcode|five sequencer|IS used)', re.I),
    'cx_mem': re.compile(r'cx_mem[\s\S]{0,240}(CX\s+misc window|ShengGmuCxMisc|is used too)', re.I),
}


def check_docs(problems):
    """The attach header used to deny the fourth window while the code wrote through it."""
    seen = 0
    for path in DOCS:
        if not path.is_file():
            continue
        text = path.read_text(encoding='utf-8', errors='replace')
        for match in DENIAL.finditer(text):
            line = text.count('\n', 0, match.start()) + 1
            problems.append(f'{path.name}:{line}: it says {match.group(1)} is not used, but the kernel binds that window '
                                    f'(the sequencer carries the five microcode words; cx_mem is ShengGmuCxMisc)')
        if path.name == 'Sdm845GpuAttach.h':
            for name in USED_NAMES:
                if not USED[name].search(text):
                    problems.append(f'package/Sdm845GpuAttach.h: it no longer says the {name} window is used, so the window is undocumented')
                else:
                    seen += 1
    return seen


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--soc', type=Path, default=ROOT.parent / 'UniXNU-sdm845-common',
                        help='SoC layer checkout that holds dts/sdm845.dtsi')
    args = parser.parse_args()

    dtsi = args.soc / 'dts/sdm845.dtsi'
    for path in (dtsi, HEADER):
        if not path.is_file():
            raise SystemExit(f'{path}: no such file; pass --soc <path to UniXNU-sdm845-common>')

    text = strip_comments(dtsi.read_text(encoding='utf-8'))
    macros = header_macros(HEADER)
    problems = []
    checked = 0

    for label, base, count, macro in NODES:
        found = node_body(text, label)
        if found is None:
            problems.append(f'{label}: no node in {dtsi.name}')
            continue
        body, line = found
        pairs = reg_entries(body)
        if len(pairs) != count:
            problems.append(f'{label}: {len(pairs)} reg entries, the attach expects {count}')
        if not pairs:
            continue
        got_base, got_size = pairs[0]
        if got_base != base:
            problems.append(f'{label}: base 0x{got_base:08x}, the attach documents 0x{base:08x}')
        need = macros.get(macro)
        if need is None:
            problems.append(f'{label}: {macro} is not defined in {HEADER.name}')
        elif got_size < need:
            problems.append(f'{label}: node is 0x{got_size:x} bytes, {macro} asks for 0x{need:x}')
        else:
            checked += 1
        if label == 'gmu':
            if len(pairs) > PDC_INDEX:
                pdc_base, pdc_size = pairs[PDC_INDEX]
                if pdc_base != PDC_BASE:
                    problems.append(f'gmu reg[{PDC_INDEX}]: base 0x{pdc_base:08x}, the attach documents 0x{PDC_BASE:08x}')
                need = macros.get(PDC_MIN)
                if need is None:
                    problems.append(f'gmu reg[{PDC_INDEX}]: {PDC_MIN} is not defined')
                elif pdc_size < need:
                    problems.append(f'gmu reg[{PDC_INDEX}]: entry is 0x{pdc_size:x} bytes, {PDC_MIN} asks for 0x{need:x}')
                else:
                    checked += 1
            if len(pairs) > PDC_SEQ_INDEX:
                seq_base, seq_size = pairs[PDC_SEQ_INDEX]
                if seq_base != PDC_SEQ_BASE:
                    problems.append(f'gmu reg[{PDC_SEQ_INDEX}]: base 0x{seq_base:08x}, the attach '
                                    f'documents 0x{PDC_SEQ_BASE:08x}')
                seq_need = macros.get(PDC_SEQ_MIN)
                if seq_need is None:
                    problems.append(f'gmu reg[{PDC_SEQ_INDEX}]: {PDC_SEQ_MIN} is not defined')
                elif seq_size < seq_need:
                    problems.append(f'gmu reg[{PDC_SEQ_INDEX}]: entry is 0x{seq_size:x} bytes, '
                                    f'{PDC_SEQ_MIN} asks for 0x{seq_need:x}')
                else:
                    checked += 1
            # A minimum that fits inside the node can still be smaller than the words written
            # through it. The sequencer block holds the microcode at dwords 0..4 (20 bytes) and
            # the TCS block's highest write is dword 0x15e3, so both have a floor the node size
            # does not imply.
            for minimum, floor, why in (
                (PDC_SEQ_MIN, PDC_SEQ_FLOOR, 'the five sequencer microcode words at dwords 0x0..0x4'),
                (PDC_MIN, PDC_FLOOR, 'the TCS3 data at dword 0x15e3'),
            ):
                need = macros.get(minimum)
                if need is None:
                    continue
                if need < floor:
                    problems.append(f'{minimum} is 0x{need:x}, and {why} need 0x{floor:x}')
                else:
                    checked += 1
            # RSCC is derived, not passed: core window minus the offset must cover the RSC registers.
            offset = macros.get('SDM845_GPU_ATTACH_RSCC_OFFSET')
            rscc_bytes = macros.get('SDM845_GPU_ATTACH_RSCC_BYTES')
            if offset is None or rscc_bytes is None:
                problems.append('RSCC offset or size macros missing from the header')
            elif offset >= got_size:
                problems.append(f'RSCC offset 0x{offset:x} is past the core window (0x{got_size:x})')
            elif got_size - offset < rscc_bytes:
                problems.append(f'RSCC slice is 0x{got_size - offset:x} bytes, the RSC registers need 0x{rscc_bytes:x}')
            else:
                checked += 1

    checked += check_driver(problems)
    checked += check_docs(problems)

    if problems:
        for problem in problems:
            print(f'FAIL {problem}')
        print(f'{len(problems)} window problem(s) between {HEADER.name}, {SERVICE.name} and {dtsi.name}')
        return 1
    print(f'ok: {checked} window facts agree with {dtsi.name} and {SERVICE.name}: the GMU node\'s three entries '
          'are the core block, the PDC block and the PDC sequencer, each at least what is written through it, the '
          'RSC slice is derived from the core window rather than aliased from the PDC entry, the driver binds all '
          'four by name (the sequencer window documented as the fourth rather than denied), and every minimum '
          'fits inside the node it comes from')
    return 0


if __name__ == '__main__':
    sys.exit(main())