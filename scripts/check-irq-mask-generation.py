#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check that the interrupt enable set follows the chip generation, not the driver's default.

`NativeAdrenoIrq` carries two enable sets. The default one is the a7xx set, which enables CP_SW
(preemption), GPC, CP_RB_DONE_TS, TSB and FUSE. The a6xx core has none of those: its ring completion
arrives as CP_IB1/CP_IB2, and the a7xx set leaves exactly those two bits masked. Linux's a6xx
`A6XX_INT_MASK` is 0x03d0e242.

The consequence of getting this wrong is quiet: the CP runs, submissions complete, and nothing ever
raises the interrupt the driver waits on. A hang therefore looks like "the fence never came" rather
than like an interrupt problem, and no register dump points at the mask. Both call sites in this tree
used to ask for the default set on every chip; this check pins that they now pass the generation and
that the two sets still differ in the bits that matter.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DRIVER = ROOT / 'drivers' / 'Adreno650'

A6XX_MASK = 0x03D0E242
IB1 = 1 << 14
IB2 = 1 << 13
A7_ONLY = {
    'CP_SW': 1 << 8,
    'GPC': 1 << 7,
    'CP_RB_DONE_TS': 1 << 17,
    'TSB_WRITE': 1 << 28,
    'FUSE': 1 << 29,
}

failures = []


def fail(message):
    failures.append(message)
    print(f'FAIL: {message}')


def read(name):
    path = DRIVER / name
    if not path.exists():
        fail(f'{name} is missing')
        return ''
    return path.read_bytes().decode('utf-8')


def mask_comments(text):
    out = []
    i = 0
    while i < len(text):
        if text.startswith('/*', i):
            end = text.find('*/', i + 2)
            end = len(text) if end < 0 else end + 2
            out.append(' ' * (end - i))
            i = end
        elif text.startswith('//', i):
            end = text.find('\n', i)
            end = len(text) if end < 0 else end
            out.append(' ' * (end - i))
            i = end
        else:
            out.append(text[i])
            i += 1
    return ''.join(out)


def enum_values(text):
    """Name -> value for the plain `Name = 1u << n` members in NativeAdrenoIrq.cpp."""
    values = {}
    for match in re.finditer(r'^\s*(\w+)\s*=\s*(1u\s*<<\s*\d+|\d+u?)\s*[,;]', text, re.M):
        expression = match.group(2).replace('u', '').strip()
        shift = re.fullmatch(r'1\s*<<\s*(\d+)', expression)
        if shift:
            values[match.group(1)] = 1 << int(shift.group(1))
        elif re.fullmatch(r'\d+', expression):
            values[match.group(1)] = int(expression)
    return values


def constant(text, name, values):
    match = re.search(r'static constexpr uint32_t ' + name + r'\s*=\s*([^;]+);', text, re.S)
    if not match:
        fail(f'{name} is not defined')
        return None
    total = 0
    for term in match.group(1).replace('\n', ' ').split('|'):
        term = term.strip()
        if not term:
            continue
        if term not in values:
            fail(f'{name} mentions {term}, which is not an enumerator in this file')
            return None
        total |= values[term]
    return total


def check_sets():
    text = read('NativeAdrenoIrq.cpp')
    masked = mask_comments(text)
    values = enum_values(masked)
    a6xx = constant(masked, 'kEnableA6xx', values)
    a7xx = constant(masked, 'kEnable', values)
    if a6xx is None or a7xx is None:
        return
    if a6xx != A6XX_MASK:
        fail(f'kEnableA6xx is {a6xx:#010x}, Linux A6XX_INT_MASK is {A6XX_MASK:#010x}')
    if a6xx == a7xx:
        fail('kEnable and kEnableA6xx are the same set; the generation would not matter')
    for bit, name in ((IB1, 'CP_IB1'), (IB2, 'CP_IB2')):
        if not a6xx & bit:
            fail(f'kEnableA6xx does not enable {name} ({bit:#x}); a6xx completions ride those bits')
        if a7xx & bit:
            fail(f'kEnable enables {name} ({bit:#x}), which the a7xx set does not')
    for name, bit in A7_ONLY.items():
        if not a7xx & bit:
            fail(f'kEnable does not enable {name} ({bit:#x})')
        if a6xx & bit:
            fail(f'kEnableA6xx enables {name} ({bit:#x}), which an a6xx core does not raise')
    if 'maskA6xx()' not in read('NativeAdrenoIrq.h'):
        fail('NativeAdrenoIrq.h does not declare maskA6xx()')
    header = mask_comments(read('NativeAdrenoIrq.h'))
    if 'programMask(uint32_t *programmed,bool a6xx)' not in mask_comments(read('NativeAdrenoIrq.h')):
        fail('NativeAdrenoIrq.h does not declare the generation-aware programMask overload')
    if 'a7xx' not in read('NativeAdrenoIrq.h').lower():
        fail('NativeAdrenoIrq.h no longer explains that programMask() defaults to the a7xx set')
    if 'programMask(uint32_t *programmed,bool a6xx,bool serviced)' not in mask_comments(read('NativeAdrenoIrq.h')):
        fail('NativeAdrenoIrq.h does not declare the serviced-aware programMask overload')
    impl_match = re.search(r'IOReturn NativeAdrenoIrq::programMask\(uint32_t \*programmed,bool a6xx,bool serviced\)\s*\{(.*?)\n\}', masked, re.S)
    impl = impl_match.group(1) if impl_match else ''
    if 'serviced?(a6xx?kEnableA6xx:kEnable):0u' not in impl:
        fail('the serviced-aware programMask does not program zero when nothing services the line')


def check_call_sites():
    service = read('NativeAdrenoService.cpp')
    if 'programMask(nullptr,generation==6,false)' not in service:
        fail('NativeAdrenoService.cpp does not program an unserviced mask with generation==6')
    if 'interrupt mask=' not in service:
        fail('NativeAdrenoService.cpp does not report the interrupt mask it left programmed')
    if 'ShengGmuCoreGeneration(SHENG_GMU_VOTES_CHIP_ID)' not in service:
        fail('NativeAdrenoService.cpp does not derive the generation from the chip id')
    if 'irq_.enabled()' not in service:
        fail('NativeAdrenoService.cpp does not report the enabled set it read back')
    if 'interrupts masked=' in service:
        fail('NativeAdrenoService.cpp still calls the enable set "masked"')

    gpu = read('NativeAdrenoGpu.cpp')
    if 'programMask(nullptr,generation==6,false)' not in gpu:
        fail('NativeAdrenoGpu.cpp does not program an unserviced mask with generation==6')
    if 'ShengGmuCoreGeneration(config->chip_id)' not in gpu:
        fail('NativeAdrenoGpu.cpp does not derive the generation from the chip id')

    for name in ('NativeAdrenoService.cpp', 'NativeAdrenoGpu.cpp'):
        text = mask_comments(read(name))
        for match in re.finditer(r'programMask\(\s*nullptr\s*\)', text):
            fail(f'{name}: programMask(nullptr) without a generation at offset {match.start()}')
        for match in re.finditer(r'programMask\([^;]*generation==6\)', text):
            fail(f'{name}: programMask takes the default serviced=true at offset {match.start()}')
    # No interrupt source exists in the driver yet, so no line may be enabled.
    for path in sorted((ROOT / 'drivers' / 'Adreno650').glob('*.cpp')):
        if 'registerInterrupt' in read(path.name) or 'getInterruptHandler' in read(path.name):
            fail(f'{path.name}: an interrupt source appeared; the unserviced mask policy must be revisited')


def main():
    check_sets()
    check_call_sites()
    if failures:
        print(f'check-irq-mask-generation: {len(failures)} failure(s)')
        return 1
    print(f'ok: the a630 selects the a6xx interrupt set (0x{A6XX_MASK:08x}) but programs it as zero '
          f'because nothing installs an interrupt source yet, so no level line is left asserted; both '
          f'call sites pass the chip generation and serviced=false')
    return 0


if __name__ == '__main__':
    sys.exit(main())
