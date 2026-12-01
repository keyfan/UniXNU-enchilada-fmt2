#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the GMU cold start's register sequence, which no test can see.

`package/Sdm845Gmu.c` brings the CM3 out of reset in eight phases.  The host
doubles answer every write with the value just written, so a reordered pair of
registers, a dropped read-back or a boot register written in the wrong order
still passes every C test in this repo -- the fake has no opinion about order,
and the silicon does.  `a6xx_gmu_fw_start()` in Linux is the order this board
has to match:

    CM3_FW_INIT_RESULT = 0, CM3_BOOT_CONFIG = 0x02, HFI_QTBL_ADDR = hfi.iova,
    HFI_QTBL_INFO = 1, AHB_FENCE_RANGE_0 = FENCE_RANGE, CM3_CFG = 0x4052,
    HFI_SFR_ADDR = chipid, PWR_COL_CP_MSG = log, then a6xx_gmu_power_config's
    SYS_BUS_CONFIG/ICACHE_CONFIG/DCACHE_CONFIG = 1 and
    PWR_COL_INTER_FRAME_CTRL = 0x9c40400, then a6xx_gmu_start's reset pulse and
    the FW_INIT_RESULT poll, then a6xx_gmu_hfi_start's HFI_CTRL_INIT.

The check reads the source, not the tests: the phase numbers have to be 1..8 in
order, the twelve boot registers have to be the twelve Linux writes in Linux's
order with Linux's values, the write has to be followed by a read-back of the
same list, the reset pulse has to be release-after-log-index, and the HFI start
has to poll the control status before the fault check.  The last rule pins the
table the boot-slumber vote comes from: `a6xx_gmu_gfx_rail_on()` votes the
HIGHEST level's arc vote, which is the last row of a table whose row 0 is the
off entry.

Usage: python scripts/check-gmu-start-sequence.py
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'package' / 'Sdm845Gmu.c'

# The twelve registers a6xx_gmu_fw_start() writes, in its order (a6xx_gmu.c:757-800).
REGISTERS = (
    'GMU_CM3_FW_INIT_RESULT',
    'GMU_CM3_BOOT_CONFIG',
    'GMU_HFI_QTBL_ADDR',
    'GMU_HFI_QTBL_INFO',
    'GMU_AHB_FENCE_RANGE_0',
    'GMU_CM3_CFG',
    'GMU_HFI_SFR_ADDR',
    'GMU_PWR_COL_CP_MSG',
    'GMU_SYS_BUS_CONFIG',
    'GMU_ICACHE_CONFIG',
    'GMU_DCACHE_CONFIG',
    'GMU_PWR_COL_INTER_FRAME_CTRL',
)

# The same twelve values: the two fixed magic words, the three addresses, the
# fence range, and the four a6xx_gmu_power_config writes.
VALUES = (
    '0',
    '2',
    '(uint32_t)c->hfi.iova',
    '1',
    'FENCE_RANGE',
    '0x4052',
    'chipid',
    '(uint32_t)c->log.iova | (uint32_t)(c->log.bytes / 4096 - 1)',
    '1',
    '1',
    '1',
    '0x9c40400u',
)

# a6xx_gmu_pwrlevels_probe adds the off entry first and the OPP table is read in
# ascending order, so the highest level is the LAST row -- the one
# a6xx_gmu_gfx_rail_on votes with gx_arc_votes[nr_gpu_freqs - 1].
GPU_HZ = 'static const uint64_t gpu_hz[8] = {0, 257000000, 342000000, 414000000, 520000000, 596000000, 675000000, 710000000};'
GPU_LEVEL = 'static const uint32_t gpu_level[8] = {0, 64, 128, 192, 256, 320, 384, 416};'

problems = []


def fail(message):
    problems.append(message)


def squeeze(text):
    """One space between tokens, so a reformat does not change the meaning."""
    return re.sub(r'\s+', ' ', text)


def array_body(text, name):
    match = re.search(r'const uint32_t ' + name + r'\[\]\s*=\s*\{([^}]*)\}', text)
    return squeeze(match.group(1)) if match else None


def entries(body):
    """Split a C initialiser list on the commas that separate its entries."""
    return [part.strip() for part in body.split(',')] if body else []


def check_phases(text):
    found = [int(value) for value in re.findall(r'r->phase\s*=\s*(\d+);', text)]
    if found != list(range(1, 9)):
        fail(f'setup phases are {found}, not 1..8 in order; the phase a failure '
             f'reports is how a cold start is diagnosed')
    if not re.search(r'r->phase = 8; return Sdm845GmuSuccess;', squeeze(text)):
        fail('phase 8 is not the last thing before the success return')
    for earlier, later in (('r->phase = 5;', 'r->phase = 6;'), ('r->phase = 6;', 'r->phase = 7;'),
                           ('r->phase = 7;', 'r->phase = 8;')):
        if text.find(earlier) > text.find(later):
            fail(f'{earlier[:-1]} comes after {later[:-1]}')


def check_registers(text):
    names = entries(array_body(text, 'regs'))
    if tuple(names) != REGISTERS:
        fail(f'the boot registers are {names}, not a6xx_gmu_fw_start\'s order '
             f'{list(REGISTERS)}')
    values = entries(array_body(text, 'values'))
    if tuple(values) != VALUES:
        fail(f'the boot register values are {values}, not a6xx_gmu_fw_start\'s '
             f'{list(VALUES)}')
    if len(names) != len(values):
        fail(f'{len(names)} registers and {len(values)} values; the write loop '
             f'indexes both arrays together')
    writes = len(re.findall(r'core_write\(d, regs\[i\], values\[i\], r\)', text))
    reads = len(re.findall(r'core_read\(d, regs\[i\], &value, r\)', text))
    if writes != 1 or reads != 1:
        fail(f'{writes} write loop(s) and {reads} read-back loop(s); every boot '
             f'register is written and then read back')
    if 'if (value != values[i]) {status = Sdm845GmuStateMismatch' not in squeeze(text):
        fail('the read-back does not compare against the value it wrote')
    if 'const uint32_t chipid = (c->chip_id & 0xffff0000u) | ((c->chip_id << 4) & 0xf000u) | ((c->chip_id << 8) & 0x0f00u);' not in squeeze(text):
        fail('the chip id is not repacked the way a6xx_gmu_fw_start repacks it '
             '(upper 16 bits, then minor and patch in four bits each)')


def slice_between(text, start, end):
    """The text from `start` to the first `end` after it, or '' when either is missing."""
    first = text.find(start)
    if first < 0:
        return ''
    last = text.find(end, first) if end else len(text)
    return text[first:last] if last > first else ''


def check_order(text):
    """The three sequences whose order is the whole point."""
    # Sealed to phase 6 so reset_after_failure's own writes cannot satisfy it.
    phase6 = slice_between(text, 'r->phase = 6;', 'r->phase = 7;')
    sysreset = phase6.find('core_write(d, GMU_CM3_SYSRESET, 1, r)')
    log_index = phase6.find('core_write(d, GMU_PWR_COL_CP_RESP, 0, r)')
    release = phase6.find('core_write(d, GMU_CM3_SYSRESET, 0, r)')
    if not 0 <= sysreset < log_index < release:
        fail('the reset pulse is not assert -> log index -> release; a6xx_gmu_start '
             'writes PWR_COL_CP_RESP 0 between the two SYSRESET writes')
    # Sealed to phase 7 so an earlier phase's comment or mask cannot satisfy it.
    phase7 = slice_between(text, 'r->phase = 7;', 'r->phase = 8;')
    hfi = phase7.find('core_write(d, GMU_HFI_CTRL_INIT, 1, r)')
    poll = phase7.find('GMU_HFI_CTRL_STATUS, 1, 1,')
    health = phase7.find('check_faults(d, r)')
    if not 0 <= hfi < poll < health:
        fail('phase 7 is not INIT -> poll the control status -> check the faults; '
             'a6xx_gmu_hfi_start polls and a6xx_gmu_resume checks faults')
    # The pair after a successful handshake, sealed to the cold start's tail.
    tail = slice_between(text, 'AdrenoHfiStartupRun(&d->startup', 'return Sdm845GmuSuccess;')
    clear = tail.find('GMU_GMU2HOST_INTR_CLR, ~0u')
    mask = tail.find('GMU_GMU2HOST_INTR_MASK, ~CM3_FATAL')
    if not 0 <= clear < mask:
        fail('after a successful handshake the GMU2HOST interrupt is not cleared '
             'and then masked with ~CM3_FATAL; only the CM3 fault stays unmasked')
    rail = text.find('gfx_rail_on(d, r)')
    sptprac = text.find('sptprac_enable(d, r)')
    if not 0 <= rail < sptprac:
        fail('the legacy tail runs SPTPRAC before the GX rail request; '
             'a6xx_gmu_fw_start does the rail first')
    if 'if (status == Sdm845GmuTimeout) status = Sdm845GmuSuccess;' not in squeeze(text):
        fail('the SPTPRAC timeout is no longer swallowed; upstream logs it and '
             'carries on to the HFI start, so a hard failure here is a divergence')


def check_boot_vote(text):
    if 'd->boot_vote = config->gpu_count ? config->gpu[config->gpu_count - 1].vote : 0;' not in squeeze(text):
        fail('the boot-slumber vote is not the last row of the startup table; '
             'a6xx_gmu_gfx_rail_on votes gx_arc_votes[nr_gpu_freqs - 1]')
    if GPU_HZ not in squeeze(text):
        fail('the GPU OPP table is not the ascending one the vote\'s last row '
             'assumes (off, 257, 342, 414, 520, 596, 675, 710 MHz)')
    if GPU_LEVEL not in squeeze(text):
        fail('the GPU RPMh level table is not the ascending one the vote index '
             'refers to (0, 64, 128, 192, 256, 320, 384, 416)')
    if 'AdrenoHfiArcVotes(gpu_level, 8, gfx, gfx_bytes, mx, mx_bytes, votes, 16)' not in squeeze(text):
        fail('the votes are not built from gpu_level against the gfx and mx level '
             'lists; a table built from a different list would vote a level the '
             'RPMh does not have')
    if 'FENCE_RANGE ((1u << 31) | (0xau << 18) | 0xa0u)' not in squeeze(text):
        fail('FENCE_RANGE is not (1 << 31) | (0xa << 18) | 0xa0, the value '
             'a6xx_gmu_fw_start writes to AHB_FENCE_RANGE_0')


def main() -> int:
    if not SOURCE.is_file():
        print(f'error: {SOURCE} does not exist')
        return 1
    text = SOURCE.read_text(encoding='utf-8')
    check_phases(text)
    check_registers(text)
    check_order(text)
    check_boot_vote(text)
    if problems:
        for problem in problems:
            print(f'fail: {problem}')
        return 1
    print('ok: the cold start runs phases 1..8 in order, writes a6xx_gmu_fw_start\'s '
          'twelve boot registers and values and reads them back, pulses the reset '
          'around the log index, starts the HFI before checking the faults, clears '
          'and masks GMU2HOST after a successful handshake, and votes the highest '
          'row of an ascending OPP table')
    return 0


if __name__ == '__main__':
    sys.exit(main())
