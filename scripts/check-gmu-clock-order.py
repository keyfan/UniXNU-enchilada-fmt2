#!/usr/bin/env python3
"""SPDX-License-Identifier: BSD-2-Clause-Patent

Hold the GPU clock vote to the windows it votes into, and to the order it has to happen in.

The defect this file exists for: `drivers/Adreno650` binds the GMU register window and walks straight
into the SMMU and the cold start. `package/Sdm845Gcc.c` and `package/Sdm845Gpucc.c` both exist and are
host-tested, but nothing called them, so on a cold board the first GMU register write would land on a
clock tree that was never enabled. Nothing in the driver looks wrong at review time -- those writes are
simply the first ones to a block that never came out of reset.

The join is `drivers/Adreno650/ShengGmuClock.h`, the two physical ranges are
`drivers/Adreno650/ShengGmuClockSource.h`, and the call site is
`drivers/Adreno650/NativeAdrenoService.cpp`. This checker holds all three to what they claim:

  1. Windows. The two ranges are the device tree's own (`gcc` 0x00100000+0x1f0000 and `gpucc`
     0x05090000+0x9000, read from the SoC dtsi), and each is large enough for the highest register the
     board module touches -- 0x71018 inside GCC and 0x1540 inside GPUCC. A register that moved past a
     window would fault at the first poll, so the two facts are checked together instead of trusted.
  2. Order. `ShengGmuClockPowerUp` runs `Sdm845GccEnableGpu` before `Sdm845GpuccBringUp`, and returns
     without touching the second window when the first refuses. That is the rule
     `package/Sdm845Gcc.h` states: a branch that never halted is not a warning, and programming GPUCC
     on top of a gated parent produces a clock tree that looks configured and is not.
  3. The 200 MHz row, not the 500 MHz one. The cold start runs off GPLL0_DIV, so the join must never
     call `Sdm845GpuccConfigurePll1` and must never write a PLL1 register: a PLL1 lock that nothing
     waits for is exactly the kind of half-configured clock tree this file is about.
  4. Refusals. A missing window, a null result struct or a null branch/clock struct is refused before
     any register is read, so a half-populated call cannot vote half a clock tree.
  5. Bounds. A base-only window (the hardware form) is bounds-checked: unaligned, one byte short and
     one past the end are all refused, and a window too small for the last GCC register reports IoError
     rather than reading past it.
  6. The call site. `NativeAdrenoService.cpp` maps both ranges, calls the join, and refuses to continue
     when it fails -- the GMU window is not touched on that path.
  7. The accessors exist for a reason. The window carries its own `read32`/`write32`/`wait_us` because a
     halt poll reads a register the write path never touches; a host fake cannot be a plain array. On
     hardware the driver passes a base and nothing else, and the raw pair is what serves that.
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CLOCK = ROOT / 'drivers/Adreno650/ShengGmuClock.h'
SOURCE = ROOT / 'drivers/Adreno650/ShengGmuClockSource.h'
SERVICE = ROOT / 'drivers/Adreno650/NativeAdrenoService.cpp'
SMOKE = ROOT / 'tests/host/clock_smoke.c'
GCC_H = ROOT / 'package/Sdm845Gcc.h'
GPUCC_H = ROOT / 'package/Sdm845Gpucc.h'

# The device tree's two clock-controller windows, as oneplus6-ios/work/UniXNU-sdm845-common/dts/sdm845.dtsi
# describes them. Measured, not inferred.
GCC = (0x00100000, 0x001F0000)
GPUCC = (0x05090000, 0x00009000)

# The highest byte offset each board module touches, and the enumerator that names it. A register that
# moves past the end of its window turns the first halt poll into a fault on an unmapped page.
GCC_TOP = (0x71018, 'Sdm845GccGpuSnocDvmCbcr')
GPUCC_TOP = (0x1540, 'Sdm845GpuccCxStatus')

# The 200 MHz row of the GMU clock mux, off GPLL0_DIV. The 500 MHz row needs PLL1 and is not used.
GMU_CFG_200MHZ = 0x602


def mask_comments(text):
    """Blank comments, keeping every offset, so a rule cannot be satisfied by prose."""
    out = list(text)
    i, n = 0, len(text)
    while i < n:
        two = text[i:i + 2]
        if two == '/*':
            end = text.find('*/', i + 2)
            end = n if end < 0 else end + 2
            for k in range(i, end):
                if out[k] != '\n':
                    out[k] = ' '
            i = end
        elif two == '//':
            end = text.find('\n', i)
            end = n if end < 0 else end
            for k in range(i, end):
                out[k] = ' '
            i = end
        else:
            i += 1
    return ''.join(out)


def defines(text):
    """name -> integer value, for the `#define NAME 0x...u` form."""
    found = {}
    for name, value in re.findall(r'#define\s+([A-Z0-9_]+)\s+(0x[0-9A-Fa-f]+|\d+)[uUlL]*\s*$',
                                  mask_comments(text), re.M):
        found[name] = int(value, 0)
    return found


def numbers(text):
    """name -> integer value, from `#define NAME 0x...u` and from `Name = 0x...,` enum members alike.

    The board's register offsets are enumerators (`Sdm845GccGpuSnocDvmCbcr = 0x71018,`), not macros, so a
    checker that only reads `#define` sees nothing and reports a missing register.
    """
    found = defines(text)
    for name, value in re.findall(r'\b([A-Za-z_]\w*)\s*=\s*(0x[0-9A-Fa-f]+|\d+)\s*,',
                                  mask_comments(text)):
        found.setdefault(name, int(value, 0))
    return found


def body(text, signature):
    """The brace-balanced body of the function whose definition contains `signature`."""
    masked = mask_comments(text)
    at = masked.find(signature)
    if at < 0:
        return None
    start = masked.find('{', at)
    if start < 0:
        return None
    depth = 0
    for index in range(start, len(masked)):
        if masked[index] == '{':
            depth += 1
        elif masked[index] == '}':
            depth -= 1
            if depth == 0:
                return text[start:index + 1]
    return None


def dts_windows(path):
    """The two clock-controller reg windows from the SoC dtsi, by node label."""
    text = path.read_text(encoding='utf-8')
    found = {}
    for label, name in (('gcc', 'clock-controller@100000'), ('gpucc', 'clock-controller@5090000')):
        at = text.find(f'{label}: {name} {{')
        if at < 0:
            continue
        end = text.find('};', at)
        node = text[at:end]
        cells = re.search(r'reg\s*=\s*<([^>]*)>', node)
        if not cells:
            continue
        values = [int(cell, 0) for cell in cells.group(1).split()]
        if len(values) == 4:
            found[label] = (values[1], values[3])
    return found


def check_windows(soc, problems):
    if not SOURCE.is_file():
        problems.append(f'{SOURCE.name}: missing')
        return
    values = defines(SOURCE.read_text(encoding='utf-8'))
    for name, expected in (('SHENG_GMU_GCC_BASE', GCC[0]), ('SHENG_GMU_GCC_BYTES', GCC[1]),
                           ('SHENG_GMU_GPUCC_BASE', GPUCC[0]), ('SHENG_GMU_GPUCC_BYTES', GPUCC[1])):
        if name not in values:
            problems.append(f'{SOURCE.name}: {name} is not defined')
        elif values[name] != expected:
            problems.append(f'{SOURCE.name}: {name} is 0x{values[name]:x}, the measured window is '
                            f'0x{expected:x}')
    # The tree has to agree with the constants, or one of the two is stale.
    for label, window in (('gcc', GCC), ('gpucc', GPUCC)):
        if label not in soc:
            problems.append(f'dts/sdm845.dtsi: no {label} window could be read')
        elif soc[label] != window:
            problems.append(f'dts/sdm845.dtsi: {label} is 0x{soc[label][0]:x}+0x{soc[label][1]:x}, '
                            f'{SOURCE.name} says 0x{window[0]:x}+0x{window[1]:x}')
    # Each window has to cover the highest register its module touches -- and it is the CONSTANT that
    # gets mapped, not the tree's number, so the fit is measured against the constant. The rule above
    # keeps the constant equal to the tree; this rule keeps both large enough for the module.
    for base_name, size_name, top, name in ((('SHENG_GMU_GCC_BASE', 'SHENG_GMU_GCC_BYTES') + GCC_TOP),
                                            (('SHENG_GMU_GPUCC_BASE', 'SHENG_GMU_GPUCC_BYTES')
                                             + GPUCC_TOP)):
        if base_name not in values or size_name not in values:
            continue
        if top + 4 > values[size_name]:
            problems.append(f'{name} at 0x{top:x} does not fit the 0x{values[size_name]:x}-byte window '
                            f'{size_name} maps; the first halt poll would read past it')


def check_board_offsets(problems):
    """The two `*_TOP` numbers are the modules' own; a moved register must not leave them behind."""
    for path, top, name in ((GCC_H, GCC_TOP[0], GCC_TOP[1]), (GPUCC_H, GPUCC_TOP[0], GPUCC_TOP[1])):
        if not path.is_file():
            problems.append(f'package/{path.name}: missing')
            continue
        values = numbers(path.read_text(encoding='utf-8'))
        if name not in values:
            problems.append(f'package/{path.name}: {name} is not defined')
        elif values[name] != top:
            problems.append(f'package/{path.name}: {name} is 0x{values[name]:x}, this checker pins '
                            f'0x{top:x}; a register moved, so re-check the window size')


def check_order(text, problems):
    if not CLOCK.is_file():
        problems.append(f'{CLOCK.name}: missing')
        return
    masked = mask_comments(text)
    power = body(text, 'int ShengGmuClockPowerUp(')
    if not power:
        problems.append('ShengGmuClockPowerUp is not defined')
        return
    gcc_at = power.find('Sdm845GccEnableGpu(')
    gpucc_at = power.find('Sdm845GpuccBringUp(')
    if gcc_at < 0:
        problems.append('ShengGmuClockPowerUp never calls Sdm845GccEnableGpu')
    if gpucc_at < 0:
        problems.append('ShengGmuClockPowerUp never calls Sdm845GpuccBringUp')
    if gcc_at >= 0 and gpucc_at >= 0 and gcc_at > gpucc_at:
        problems.append('ShengGmuClockPowerUp reaches GPUCC before GCC; the branches have to be voted '
                        'before the domain and the mux, or a gated parent is programmed on top of')
    # The GCC refusal has to return before the GPUCC call is reached.
    between = power[gcc_at:gpucc_at] if 0 <= gcc_at < gpucc_at else ''
    if 'return -1' not in between:
        problems.append('ShengGmuClockPowerUp does not return between a refused GCC vote and GPUCC; '
                        'package/Sdm845Gcc.h says a timed-out branch must not be built on')
    # The 500 MHz row is the PLL1 one: the cold start runs off GPLL0_DIV.
    if 'Sdm845GpuccConfigurePll1' in masked:
        problems.append('ShengGmuClock.h calls Sdm845GpuccConfigurePll1; the cold start runs the 200 MHz '
                        'row off GPLL0_DIV and must not touch PLL1')
    if re.search(r'SDM845_GPUCC_PLL\w*', masked):
        problems.append('ShengGmuClock.h names a PLL1 register; the join must not program PLL1')
    if 'SDM845_GPUCC_GMU_CFG_200MHZ' in masked:
        problems.append('ShengGmuClock.h spells the GMU clock row itself; '
                        'Sdm845GpuccBringUp already programs 200 MHz and a second copy would drift')


def check_refusals(text, problems):
    masked = mask_comments(text)
    if 'ShengGmuClockUsable' not in masked:
        problems.append('ShengGmuClock.h has no usability test')
    for needle, why in (
            ('!ShengGmuClockUsable(gcc)', 'a missing GCC window is not refused'),
            ('!ShengGmuClockUsable(gpucc)', 'a missing GPUCC window is not refused'),
            ('!branches', 'a null branch result is not refused'),
            ('!clocks', 'a null clock result is not refused'),
            ('Sdm845GccArgument', 'a missing window does not report Argument'),
            ('Sdm845GpuccArgument', 'a missing window does not report Argument')):
        if needle not in masked:
            problems.append(f'ShengGmuClock.h: {why} ({needle})')
    # Bounds: the raw pair refuses unaligned, short and past-the-end accesses. Both functions are
    # checked by their own body, because a check left in one of them satisfies a whole-file search.
    for name in ('ShengGmuClockRawRead32', 'ShengGmuClockRawWrite32'):
        body_text = body(text, f'int {name}(') or ''
        if 'window->bytes - at < 4u' not in body_text:
            problems.append(f'{name} does not check that four bytes remain; a window one byte short of '
                            f'a register would read into the next one')
        if '(at & 3u) != 0u' not in body_text:
            problems.append(f'{name} does not refuse an unaligned offset')


def check_call_site(problems):
    if not SERVICE.is_file():
        problems.append(f'{SERVICE.name}: missing')
        return
    text = SERVICE.read_text(encoding='utf-8')
    masked = mask_comments(text)
    if '#include "ShengGmuClock.h"' not in masked:
        problems.append('NativeAdrenoService.cpp does not include ShengGmuClock.h')
    if '#include "ShengGmuClockSource.h"' not in masked:
        problems.append('NativeAdrenoService.cpp does not include ShengGmuClockSource.h')
    if 'ShengGmuClockPowerUp(' not in masked:
        problems.append('NativeAdrenoService.cpp never calls ShengGmuClockPowerUp; the clock tree is '
                        'still never voted, which is the defect this file exists for')
    vote_at = masked.find('ShengGmuClockPowerUp(')
    start_at = masked.find('ShengGmuColdStart(')
    if start_at >= 0 and vote_at > start_at:
        problems.append('NativeAdrenoService.cpp starts the GMU before it votes the clocks')
    # The failure path must not fall through to the GMU window.
    after = masked[vote_at:vote_at + 1200] if vote_at >= 0 else ''
    if 'clock tree refused' not in text:
        problems.append('NativeAdrenoService.cpp does not say what happened when the vote failed')
    if re.search(r'if\(voted\)\s*\{[^}]*return false;', after) is None:
        problems.append('NativeAdrenoService.cpp continues to the GMU after a refused clock vote')
    # Both ranges are mapped from the DTS constants, not re-typed here.
    for name in ('SHENG_GMU_GCC_BASE', 'SHENG_GMU_GCC_BYTES', 'SHENG_GMU_GPUCC_BASE',
                 'SHENG_GMU_GPUCC_BYTES'):
        if name not in masked:
            problems.append(f'NativeAdrenoService.cpp does not map {name}')
    # The clock windows are mapped from the two constants, not re-typed here -- and the rule has to
    # name kClockRanges, because the command DB below maps its own range with the same call.
    if re.search(r'IODeviceMemory::withRange\(\s*kClockRanges\[index\]\.base', masked) is None:
        problems.append('NativeAdrenoService.cpp does not map the clock windows with '
                        'IODeviceMemory::withRange(kClockRanges[index].base, ...)')
    # A real wait, not a spin, on the kernel path -- and it has to be the wait these windows carry,
    # because the same helper is installed elsewhere in this file for other callers.
    for index in (0, 1):
        if f'clock_windows_[{index}].wait_us=NativeAdrenoKernelTime::wait_us;' not in masked:
            problems.append(f'NativeAdrenoService.cpp gives clock_windows_[{index}] no real wait; every '
                            f'halt poll would spin')


def check_smoke(problems):
    if not SMOKE.is_file():
        problems.append(f'{SMOKE.name}: missing (the join has no host test)')
        return
    text = SMOKE.read_text(encoding='utf-8')
    masked = mask_comments(text)
    for needle, why in (
            ('expect_gcc_failure_stops_before_gpucc', 'the gated-parent case is missing'),
            ('expect_gpucc_failure_is_reported_apart', 'the two-step reporting case is missing'),
            ('expect_io_error_propagates', 'the I/O error case is missing'),
            ('expect_missing_windows_are_argument', 'the refusal case is missing'),
            ('expect_base_only_window_is_bounds_checked', 'the bounds case is missing'),
            ('expect_no_wait_spins', 'the no-timer case is missing'),
            ('expect_cold_board', 'the cold-board case is missing')):
        if needle not in masked:
            problems.append(f'tests/host/clock_smoke.c: {why}')
    # The two assertions that carry the rule are scoped to the case that carries the rule: the same
    # `gpucc.writes == 0` line appears in three cases, so a whole-file search would accept a deleted one.
    gated = body(text, 'static void expect_gcc_failure_stops_before_gpucc(') or ''
    if 'CHECK(board.gpucc.writes == 0)' not in gated:
        problems.append('tests/host/clock_smoke.c does not assert that a refused GCC vote leaves the GPUCC '
                        'window untouched')
    cold = body(text, 'static void expect_cold_board(') or ''
    if 'CHECK(!board.gpucc.pll_touched)' not in cold:
        problems.append('tests/host/clock_smoke.c does not assert that PLL1 is never touched')
    if f'GpuccCfg200MHz 0x{GMU_CFG_200MHZ:08x}u' not in masked:
        problems.append(f'tests/host/clock_smoke.c does not pin the 200 MHz row (0x{GMU_CFG_200MHZ:x})')


def struct_fields(path, name):
    if not path.is_file():
        return set()
    text = mask_comments(path.read_text(encoding='utf-8'))
    body_at = text.find(f'}} {name};')
    if body_at < 0:
        return set()
    start = text.rfind('typedef struct', 0, body_at)
    if start < 0:
        return set()
    inner = text[text.find('{', start) + 1:body_at]
    fields = set()
    for statement in inner.split(';'):
        statement = re.sub(r':\s*\d+\s*$', '', statement.strip())
        if not statement:
            continue
        for part in statement.split(','):
            names = re.findall(r'\b([A-Za-z_]\w*)\b', part)
            if names:
                fields.add(names[-1])
    return fields


def check_compiled_fields(problems):
    """The two things the first real driver compile found: a volatile loop counter and a log that
    names a field the result struct does not have. Both are invisible to this host's parse check."""
    clock = ROOT / 'drivers/Adreno650/ShengGmuClock.h'
    if clock.is_file() and re.search(r'for\s*\(\s*volatile\b', clock.read_text(encoding='utf-8')):
        problems.append('ShengGmuClock.h spins on a volatile counter; clang 18 rejects '
                        'increment of a volatile-qualified type under -Werror')
    if not SERVICE.is_file():
        return
    text = mask_comments(SERVICE.read_text(encoding='utf-8'))
    at = text.find('clocks gcc=')
    if at < 0:
        return
    call = text[at:text.find(');', at) + 2] if text.find(');', at) > 0 else ''
    gcc_fields = struct_fields(ROOT / 'package/Sdm845Gcc.h', 'Sdm845GccResult')
    gpucc_fields = struct_fields(ROOT / 'package/Sdm845Gpucc.h', 'Sdm845GpuccResult')
    for prefix, known in (('branches', gcc_fields), ('clocks', gpucc_fields)):
        for field in sorted(set(re.findall(rf'\b{prefix}\.([A-Za-z_]\w*)', call))):
            if field not in known:
                problems.append(f'NativeAdrenoService.cpp\'s clock log reads {prefix}.{field}, and '
                                f'{prefix}.{field} is not a member of {"Sdm845GccResult" if prefix == "branches" else "Sdm845GpuccResult"}')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--soc', default=str(ROOT.parent / 'UniXNU-sdm845-common'))
    args = parser.parse_args()
    soc_path = Path(args.soc) / 'dts/sdm845.dtsi'
    if not soc_path.is_file():
        sys.exit(f'missing {soc_path}')

    problems = []
    soc = dts_windows(soc_path)
    check_windows(soc, problems)
    check_board_offsets(problems)
    if CLOCK.is_file():
        text = CLOCK.read_text(encoding='utf-8')
        check_order(text, problems)
        check_refusals(text, problems)
    check_call_site(problems)
    check_smoke(problems)
    check_compiled_fields(problems)

    if problems:
        for problem in problems:
            print('FAIL: ' + problem)
        return 1
    print(f'ok: the GPU clock vote uses the tree\'s two windows (gcc 0x{GCC[0]:x}+0x{GCC[1]:x} covering '
          f'{GCC_TOP[1]} at 0x{GCC_TOP[0]:x}, gpucc 0x{GPUCC[0]:x}+0x{GPUCC[1]:x} covering '
          f'{GPUCC_TOP[1]} at 0x{GPUCC_TOP[0]:x}), runs GCC before GPUCC and stops at a gated parent, '
          f'never touches PLL1 (the 200 MHz row off GPLL0_DIV is '
          f'Sdm845GpuccBringUp\'s), refuses a missing window before any register, bounds-checks a '
          f'base-only window, and NativeAdrenoService.cpp maps both ranges and refuses to start the GMU '
          f'when the vote fails')
    return 0


if __name__ == '__main__':
    sys.exit(main())
