#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the HFI acknowledgement budget against the driver it has to survive.

`package/Sdm845GpuAttach.h` used to carry the SM8550 kit's four numbers --
{4, 100, 1000, 10000}: four polls of 100 us, a command timeout of 1000 us and a total
of 10000 us.  That is a 300 us window between the first read and the last for one
message, and a handshake cut off at one millisecond.

Linux waits differently.  `a6xx_hfi_wait_for_ack()` in `a6xx_hfi.c` is

    gmu_poll_timeout(gmu, REG_A6XX_GMU_GMU2HOST_INTR_INFO, val,
                     val & A6XX_GMU_GMU2HOST_INTR_INFO_MSGQ, 100, 5000);

and `gmu_poll_timeout(gmu, addr, val, cond, interval, timeout)` is
`readl_poll_timeout(mmio + (addr << 2), val, cond, interval, timeout)` -- so a 100 us
interval with a 5000 us timeout, up to fifty-one reads, for ONE message.

The failure this check exists to prevent is not a crash.  A firmware that takes longer
than 300 us to answer its first INIT produces `AdrenoHfiStartupTimeout` at stage INIT,
the cold start poisons the device, and the log says the firmware never answered -- which
is indistinguishable from a firmware that is not loaded.  The budget is the difference
between "slow" and "dead", so it is pinned rather than remembered.

Usage: python scripts/check-gmu-hfi-budget.py
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ATTACH = ROOT / 'package' / 'Sdm845GpuAttach.h'
SERVICE = ROOT / 'drivers' / 'Adreno650' / 'NativeAdrenoService.cpp'
KIT = ROOT / 'kits' / 'AdrenoFirmware' / 'AdrenoHfiStartup.c'

# Linux's own ack wait: interval 100 us, timeout 5000 us (a6xx_hfi.c:108-109).
# readl_poll_timeout() reads at 0, 100, ... 5000 us before it gives up, so the number of
# reads that can succeed is 5000/100 + 1 = 51; the command timeout is the same 5000.
POLLS = 51
INTERVAL_US = 100
COMMAND_US = 5000
# Five legacy messages at their full per-command budget, plus the ACD table when enabled.
TOTAL_US = 100000

# The numbers this port started from.  None of them may appear in the header again.
FOREIGN = ('4u', '1000u', '10000u')

problems = []


def fail(message):
    problems.append(message)


def define(text, name):
    match = re.search(r'^#define\s+' + name + r'\s+(\d+)u\s*$', text, re.M)
    return int(match.group(1)) if match else None


def check_header(text):
    for name, wanted in (
        ('SDM845_GPU_ATTACH_POLLS_PER_COMMAND', POLLS),
        ('SDM845_GPU_ATTACH_WAIT_INTERVAL_US', INTERVAL_US),
        ('SDM845_GPU_ATTACH_COMMAND_TIMEOUT_US', COMMAND_US),
        ('SDM845_GPU_ATTACH_TOTAL_TIMEOUT_US', TOTAL_US),
    ):
        got = define(text, name)
        if got is None:
            fail(f'{name} is not defined in Sdm845GpuAttach.h')
        elif got != wanted:
            fail(f'{name} is {got}, Linux gives the same wait {wanted}')

    # The window between the first poll and the last has to cover Linux's command
    # timeout, or a firmware that answers inside Linux's budget still times out here.
    polls = define(text, 'SDM845_GPU_ATTACH_POLLS_PER_COMMAND')
    interval = define(text, 'SDM845_GPU_ATTACH_WAIT_INTERVAL_US')
    command = define(text, 'SDM845_GPU_ATTACH_COMMAND_TIMEOUT_US')
    if polls and interval and command:
        window = (polls - 1) * interval
        if window < command:
            fail(f'the polls cover {window} us of a {command} us command timeout, '
                 f'so the last {command - window} us are unreachable')

    # The total has to be able to hold the messages the legacy path sends.
    total = define(text, 'SDM845_GPU_ATTACH_TOTAL_TIMEOUT_US')
    if total and command and total < 5 * command:
        fail(f'the total budget {total} us cannot hold five messages of {command} us')

    # The kit's numbers may not come back through this header.
    body = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    for value in FOREIGN:
        if re.search(r'^#define\s+SDM845_GPU_ATTACH_\w+\s+' + re.escape(value) + r'\s*$', body, re.M):
            fail(f'Sdm845GpuAttach.h hands out the SM8550 kit value {value} again')


def check_service(text):
    # The service runs on the machine; a second copy of the four numbers there would
    # drift from the header silently, which is how the budget was wrong to begin with.
    if re.search(r'ShengGmuStartupLimits\s+limits\s*\{\s*4\s*,\s*100\s*,', text):
        fail('NativeAdrenoService.cpp builds its own {4, 100, ...} limits instead of '
             'the board header')
    for name in ('SDM845_GPU_ATTACH_POLLS_PER_COMMAND', 'SDM845_GPU_ATTACH_WAIT_INTERVAL_US',
                 'SDM845_GPU_ATTACH_COMMAND_TIMEOUT_US', 'SDM845_GPU_ATTACH_TOTAL_TIMEOUT_US'):
        if name not in text:
            fail(f'NativeAdrenoService.cpp does not read {name} from the board header')
    if '#include "Sdm845GpuAttach.h"' not in text:
        fail('NativeAdrenoService.cpp uses the budget macros without including Sdm845GpuAttach.h')


def check_kit(text):
    # The kit validates what it is handed, so a budget outside its own range is refused
    # as Invalid before the firmware is ever addressed.  The numbers above must pass.
    match = re.search(r'!s->polls_per_command \|\| s->polls_per_command>(\d+)', text)
    if not match:
        fail('AdrenoHfiStartup.c no longer bounds polls_per_command')
    elif POLLS > int(match.group(1)):
        fail(f'{POLLS} polls is past the kit limit {match.group(1)}')
    match = re.search(r'!s->command_timeout_us \|\| s->command_timeout_us>(\d+)', text)
    if not match:
        fail('AdrenoHfiStartup.c no longer bounds command_timeout_us')
    elif COMMAND_US > int(match.group(1)):
        fail(f'{COMMAND_US} us is past the kit limit {match.group(1)}')
    match = re.search(r's->total_timeout_us>(\d+)', text)
    if not match:
        fail('AdrenoHfiStartup.c no longer bounds total_timeout_us')
    elif TOTAL_US > int(match.group(1)):
        fail(f'{TOTAL_US} us is past the kit limit {match.group(1)}')


def main() -> int:
    for path in (ATTACH, SERVICE, KIT):
        if not path.is_file():
            print(f'error: {path} does not exist')
            return 1
    check_header(ATTACH.read_text(encoding='utf-8'))
    check_service(SERVICE.read_text(encoding='utf-8'))
    check_kit(KIT.read_text(encoding='utf-8'))
    if problems:
        for problem in problems:
            print(f'fail: {problem}')
        return 1
    print('ok: the HFI acknowledgement budget is Linux\'s, not the SM8550 kit\'s -- '
          f'{POLLS} polls of {INTERVAL_US} us, a {COMMAND_US} us command timeout and a '
          f'{TOTAL_US} us total for the five legacy messages, the driver reads the four '
          'numbers from the board header instead of carrying a copy, and the kit\'s own '
          'limits still accept them')
    return 0


if __name__ == '__main__':
    sys.exit(main())
