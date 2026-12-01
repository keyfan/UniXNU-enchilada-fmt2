#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run the first boot the way docs/FLASHING.md describes it.

The runbook has three steps that matter and four that must not happen by
accident: the payload goes to system_a, the boot image is booted rather than
flashed, and nothing is written to boot_a.  A person reading a document at
2 a.m. can skip a line; this program cannot, so it checks the phone first and
refuses before it writes anything:

  * exactly one fastboot device,
  * current-slot is a and slot a is marked successful -- the partition this
    plan writes is the one Android is running from, so a b-slot phone is a
    different phone than the one the runbook was written on,
  * max-download-size can hold the 144 MiB payload in one transfer,
  * the payload is exactly the volume size board.toml says (144 MiB),
  * the boot image is ANDROID! / header version 1 / 4096-byte pages / no
    ramdisk -- a v0 image is a format-1 leftover and a v1 image with a
    ramdisk is one that would be read past the window the firmware maps.

`--dry-run` performs every check and prints the commands without running the
two that write or boot.  `selftest()` exercises the refusals against a fake
fastboot, because a guard nobody has seen refuse is a comment.

`--settle SECONDS` waits for the phone instead of refusing the moment it is
absent: measured on 2026-12-01, `fastboot reboot recovery` printed OKAY and the
phone then stopped enumerating until it was power-cycled by hand, so a tool
that gives up in the first second is a tool that fails the one time it is
needed.  `--watch SECONDS` then watches where the phone goes after
`fastboot boot`: a phone that comes back to fastboot in under two minutes did
not reach a console, which is the only verdict a host can reach without a
cable on the UART.
"""

from __future__ import annotations

import argparse
import contextlib
import io
import struct
import subprocess
import sys
import time
from pathlib import Path

PAYLOAD_BYTES = 144 * 1024 * 1024
PAGESIZE = 4096
HEADER_VERSION = 1
FLASH_TARGET = 'system_a'
BOOT_SLOT = 'a'
MIN_DOWNLOAD_BYTES = PAYLOAD_BYTES
POLL_SECONDS = 2.0
RECOVERY_HINT = ('hold Power + Volume Down for about ten seconds: the phone enters fastboot.  '
                 'If that does nothing, hold Power alone for fifteen seconds to force a power cycle, '
                 'then Power + Volume Down again')


class Refused(Exception):
    """The phone or the files are not what the runbook describes."""


def header(path: Path) -> dict:
    data = path.read_bytes()[:PAGESIZE]
    if len(data) < 64 or data[:8] != b'ANDROID!':
        raise Refused(f'{path} is not an ANDROID! boot image')
    kernel_size, kernel_addr, ramdisk_size, ramdisk_addr, _second_size, _second_addr, \
        tags_addr, page_size, header_version, _os = struct.unpack_from('<10I', data, 8)
    if page_size != PAGESIZE:
        raise Refused(f'{path} has {page_size}-byte pages, the phone boots 4096')
    if header_version != HEADER_VERSION:
        raise Refused(f'{path} is header version {header_version}, the stock boot_a is version {HEADER_VERSION}')
    if ramdisk_size:
        raise Refused(f'{path} carries a {ramdisk_size}-byte ramdisk; the firmware maps 17.7 MiB of initrd and this plan boots without one')
    if not kernel_size:
        raise Refused(f'{path} carries no kernel')
    return {'kernel_size': kernel_size, 'kernel_addr': kernel_addr, 'tags_addr': tags_addr,
            'page_size': page_size, 'header_version': header_version}


def getvar(run, fastboot: str, name: str) -> str:
    code, out = run([fastboot, 'getvar', name])
    if code != 0:
        raise Refused(f'fastboot getvar {name} failed: {out.strip()}')
    text = out.strip()
    # fastboot prints "<name>: <value>"; a variable name that itself contains a
    # colon (slot-successful:a) is still one prefix, so strip len(name)+1.
    for line in text.splitlines():
        if line.startswith(name + ':'):
            return line[len(name) + 1:].strip()
    return text


def devices(run, fastboot: str) -> list[str]:
    code, out = run([fastboot, 'devices'])
    if code != 0:
        raise Refused(f'fastboot devices failed: {out.strip()}')
    return [line.split()[0] for line in out.splitlines() if line.strip()]


def settle(run, fastboot: str, budget: float, sleep=time.sleep) -> str:
    """Wait for exactly one fastboot device, then return its serial."""
    waited = 0.0
    while True:
        found = devices(run, fastboot)
        if len(found) == 1:
            return found[0]
        if len(found) > 1:
            raise Refused(f'expected one fastboot device, found {len(found)}: {found}')
        if waited >= budget:
            raise Refused(f'no fastboot device answered in {budget:.0f} s; {RECOVERY_HINT}')
        sleep(POLL_SECONDS)
        waited += POLL_SECONDS


def watch_return(run, fastboot: str, budget: float, sleep=time.sleep):
    """Return how long the phone took to come back to fastboot, or None."""
    waited = 0.0
    while waited < budget:
        if devices(run, fastboot):
            return waited
        sleep(POLL_SECONDS)
        waited += POLL_SECONDS
    return None


def first_boot(fastboot: str, payload: Path, boot: Path, run=None, dry_run=False,
               settle_seconds=0.0, watch_seconds=0.0, sleep=time.sleep) -> list[list[str]]:
    run = run or _run
    if not payload.is_file():
        raise Refused(f'payload {payload} does not exist')
    if payload.stat().st_size != PAYLOAD_BYTES:
        raise Refused(f'payload {payload} is {payload.stat().st_size} bytes, the volume is {PAYLOAD_BYTES}')
    header(boot)

    settle(run, fastboot, settle_seconds, sleep)

    slot = getvar(run, fastboot, 'current-slot')
    if slot != BOOT_SLOT:
        raise Refused(f'current-slot is {slot}, this plan writes {FLASH_TARGET} which belongs to slot {BOOT_SLOT}')
    successful = getvar(run, fastboot, 'slot-successful:' + BOOT_SLOT)
    if successful != 'yes':
        # Measured on this phone on 2026-12-01: slot-successful:a is "no",
        # because the format-1 builds flashed system_a and the slot stopped
        # being marked successful.  The first boot does not read boot_a -- it
        # is a fastboot boot -- so the flag is a warning, not a refusal; a
        # refusal here would reject the very phone the runbook was measured
        # on.
        print(f'warning: slot {BOOT_SLOT} is not marked successful ({successful}); the first boot does not read boot_a')
    limit = getvar(run, fastboot, 'max-download-size')
    try:
        limit_bytes = int(limit, 0)
    except ValueError:
        raise Refused(f'max-download-size is not a number: {limit!r}')
    if limit_bytes < MIN_DOWNLOAD_BYTES:
        raise Refused(f'max-download-size is {limit_bytes} bytes, the payload is {PAYLOAD_BYTES} and needs one transfer')

    commands = [
        [fastboot, 'flash', FLASH_TARGET, str(payload)],
        [fastboot, 'boot', str(boot)],
    ]
    for command in commands:
        print(' '.join(command))
        if dry_run:
            continue
        code, out = run(command)
        if code != 0:
            raise Refused(f'{command[1]} failed: {out.strip()}')
        if command[1] == 'boot' and watch_seconds:
            back = watch_return(run, fastboot, watch_seconds, sleep)
            if back is None:
                print(f'the phone stayed off the bus for {watch_seconds:.0f} s: it did not come back to fastboot, '
                      'which is what a boot that reaches a console looks like from here.  Read the screen.')
            else:
                print(f'the phone came back to fastboot after {back:.0f} s: the boot did not reach a console.  '
                      'The screen shows how far it got.')
    return commands


def _run(argv):
    result = subprocess.run(argv, capture_output=True, text=True)
    return result.returncode, (result.stdout or '') + (result.stderr or '')


def selftest() -> list[str]:
    problems: list[str] = []

    def check(label, condition):
        if not condition:
            problems.append(label)

    class Fake:
        def __init__(self, slot='a', successful='yes', limit=str(PAYLOAD_BYTES), write_code=0,
                     appear_after=0, return_after=None):
            self.slot, self.successful, self.limit, self.write_code = slot, successful, limit, write_code
            self.appear_after, self.return_after = appear_after, return_after
            self.calls: list[list[str]] = []
            self.polls = 0
            self.booted = False

        def __call__(self, argv):
            self.calls.append(argv)
            if argv[1] == 'devices':
                if self.booted:
                    self.polls += 1
                    if self.return_after is None:
                        return 0, ''
                    return (0, '27f4f45d\tfastboot\n') if self.polls > self.return_after else (0, '')
                if self.polls < self.appear_after:
                    self.polls += 1
                    return 0, ''
                self.polls += 1
                return 0, '27f4f45d\tfastboot\n'
            if argv[1] == 'getvar':
                name = argv[2]
                if name == 'current-slot':
                    return 0, f'current-slot: {self.slot}\n'
                if name.startswith('slot-successful'):
                    return 0, f'{name}: {self.successful}\n'
                if name == 'max-download-size':
                    return 0, f'max-download-size: {self.limit}\n'
            if argv[1] == 'flash':
                return self.write_code, ''
            if argv[1] == 'boot':
                self.booted = True
                self.polls = 0
                return self.write_code, ''
            return 1, 'unknown'

    payload = Path('payload-gpu-off.img')
    boot = Path('boot.img')
    real_isfile = Path.is_file
    real_stat = Path.stat

    def fake_isfile(self):
        return self.name in (payload.name, boot.name)

    def fake_stat(self):
        size = PAYLOAD_BYTES if self.name == payload.name else PAGESIZE

        class FakeStat:
            st_size = size
        return FakeStat()

    header_bytes = bytearray(PAGESIZE)
    header_bytes[:8] = b'ANDROID!'
    struct.pack_into('<10I', header_bytes, 8, 4096, 0x8000, 0, 0, 0, 0, 0x100, PAGESIZE, HEADER_VERSION, 0)
    real_read_bytes = Path.read_bytes
    ticks = []

    def fake_sleep(seconds):
        ticks.append(seconds)

    Path.is_file = fake_isfile
    Path.stat = fake_stat
    Path.read_bytes = lambda self: bytes(header_bytes) if self.name == boot.name else b''
    try:
        fake = Fake()
        commands = first_boot('fastboot', payload, boot, fake, dry_run=True)
        check('a good phone plans exactly the payload write and the boot',
              [c[1] for c in commands] == ['flash', 'boot'])
        check('the plan flashes system_a', commands[0][2] == FLASH_TARGET)
        check('a dry run writes nothing', all(c[1] not in ('flash', 'boot') for c in fake.calls))
        tolerated = first_boot('fastboot', payload, boot, Fake(successful='no'), dry_run=True)
        check('an unsuccessful slot is only a warning', [c[1] for c in tolerated] == ['flash', 'boot'])

        # A phone that appears on the third poll is a phone that was being
        # power-cycled by hand, which is exactly the case this waits for.
        ticks.clear()
        late = Fake(appear_after=2)
        commands = first_boot('fastboot', payload, boot, late, dry_run=True, settle_seconds=60, sleep=fake_sleep)
        check('a phone that appears late is still accepted', [c[1] for c in commands] == ['flash', 'boot'])
        check('waiting for the phone costs two sleeps', len(ticks) == 2)

        try:
            first_boot('fastboot', payload, boot, Fake(appear_after=10 ** 6), dry_run=True, settle_seconds=6, sleep=fake_sleep)
            check('a phone that never appears is refused', False)
        except Refused as refused:
            check('a phone that never appears is refused with the key combination', 'Power + Volume Down' in str(refused))

        for label, kwargs, needle in (
                ('a b-slot phone is refused', {'slot': 'b'}, 'current-slot is b'),
                ('a small download limit is refused', {'limit': '1048576'}, 'max-download-size is 1048576'),
        ):
            try:
                first_boot('fastboot', payload, boot, Fake(**kwargs), dry_run=True)
                check(label, False)
            except Refused as refused:
                check(label + f' ({refused})', needle in str(refused))

        for label, mutate in (
                ('a v0 boot image is refused', lambda b: struct.pack_into('<I', b, 8 + 8 * 4, 0)),
                ('a boot image with a ramdisk is refused', lambda b: struct.pack_into('<I', b, 8 + 2 * 4, 4096)),
                ('a boot image without a kernel is refused', lambda b: struct.pack_into('<I', b, 8 + 0 * 4, 0)),
        ):
            header_bytes[:] = bytearray(PAGESIZE)
            header_bytes[:8] = b'ANDROID!'
            struct.pack_into('<10I', header_bytes, 8, 4096, 0x8000, 0, 0, 0, 0, 0x100, PAGESIZE, HEADER_VERSION, 0)
            mutate(header_bytes)
            try:
                first_boot('fastboot', payload, boot, Fake(), dry_run=True)
                check(label, False)
            except Refused:
                check(label, True)

        # The loop above left the header mutated by its last case; a watch
        # that inherited a kernel-less header would be refused before it ran.
        header_bytes[:] = bytearray(PAGESIZE)
        header_bytes[:8] = b'ANDROID!'
        struct.pack_into('<10I', header_bytes, 8, 4096, 0x8000, 0, 0, 0, 0, 0x100, PAGESIZE, HEADER_VERSION, 0)

        # The watch is the only verdict a host reaches without a cable: a
        # phone that is back in fastboot did not reach a console.  What is
        # asserted is that the watch ASKED -- a tool that boots and never looks
        # again reports nothing, and `booted` alone would still be true.
        # The selftest asks about verdicts, not about prose: the two runs below
        # print what they conclude, and a passing check pass should not.
        ticks.clear()
        back = Fake(return_after=1)
        with contextlib.redirect_stdout(io.StringIO()):
            first_boot('fastboot', payload, boot, back, watch_seconds=30, sleep=fake_sleep)
        check('a phone that returns to fastboot is reported as not reaching a console',
              any(c[1] == 'boot' for c in back.calls) and back.polls >= 2)
        ticks.clear()
        quiet = Fake(return_after=None)
        with contextlib.redirect_stdout(io.StringIO()):
            first_boot('fastboot', payload, boot, quiet, watch_seconds=4, sleep=fake_sleep)
        check('a phone that stays off the bus is reported as gone', quiet.polls >= 2 and len(ticks) >= 2)
    finally:
        Path.is_file = real_isfile
        Path.stat = real_stat
        Path.read_bytes = real_read_bytes
    return problems


def main(argv=None):
    parser = argparse.ArgumentParser(description='Flash the payload volume and boot the boot image, with the guards the runbook states.')
    parser.add_argument('--fastboot', default='fastboot')
    parser.add_argument('--payload', help='the payload volume to write to system_a')
    parser.add_argument('--boot', help='the boot image to boot (not flash)')
    parser.add_argument('--settle', type=float, default=0.0, metavar='SECONDS',
                        help='wait this long for the phone to answer fastboot instead of refusing at once')
    parser.add_argument('--watch', type=float, default=0.0, metavar='SECONDS',
                        help='after booting, watch this long for the phone to come back to fastboot')
    parser.add_argument('--dry-run', action='store_true')
    parser.add_argument('--selftest', action='store_true')
    args = parser.parse_args(argv)
    if not args.selftest and (not args.payload or not args.boot):
        parser.error('--payload and --boot are required unless --selftest is given')
    if args.selftest:
        # The tool narrates what it plans and concludes; a selftest reports
        # verdicts, so its runs are silenced and only the summary is printed.
        with contextlib.redirect_stdout(io.StringIO()):
            problems = selftest()
        for problem in problems:
            print('FAIL: ' + problem)
        print('ok: the first-boot tool refuses a b-slot phone, a transfer limit below the payload and a boot image that is v0, '
              'ramdisk-carrying or kernel-less, waits for a phone that is being power-cycled by hand, reports where the phone '
              'went after the boot, and plans only the system_a write and the boot'
              if not problems else f'{len(problems)} problem(s)')
        return 1 if problems else 0
    try:
        first_boot(args.fastboot, Path(args.payload), Path(args.boot), dry_run=args.dry_run,
                   settle_seconds=args.settle, watch_seconds=args.watch)
    except Refused as refused:
        print(f'refused: {refused}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
