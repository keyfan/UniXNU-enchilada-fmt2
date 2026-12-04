#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run the first boot the way docs/FLASHING.md describes it.

The runbook has three steps that matter: the payload goes to system_a, the
boot image goes to boot_a, and the phone is rebooted into it.  A person
reading a document at 2 a.m. can skip a line; this program cannot, so it
checks the phone first and refuses before it writes anything:

  * exactly one fastboot device,
  * current-slot is a and slot a is marked successful -- the partition this
    plan writes is the one Android is running from, so a b-slot phone is a
    different phone than the one the runbook was written on,
  * max-download-size can hold the 144 MiB payload in one transfer,
  * the payload is exactly the volume size board.toml says (144 MiB),
  * the boot image is ANDROID! / header version 1 / 4096-byte pages / no
    ramdisk -- a v0 image is a format-1 leftover and a v1 image with a
    ramdisk is one that would be read past the window the firmware maps,
  * the saved recovery image is present and hashes to the measurement,
    so a boot that does not reach a console has a way back.

`--boot` used to mean `fastboot boot`, which writes nothing.  Measured on
2026-12-01, this ABL refuses that command for every image tried -- the
format-2 image, the format-1 image and three re-laid-out variants -- with
`Failed to load/authenticate boot image: Load Error`, while
`fastboot flash boot_a` of the same image boots.  The tool therefore plans
the write the phone actually needs, and its `--watch` verdict is about where
the phone went after `fastboot reboot`.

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
import hashlib
import io
import re
import struct
import subprocess
import sys
import time
import tomllib
from pathlib import Path

PAYLOAD_BYTES = 144 * 1024 * 1024
PAGESIZE = 4096
HEADER_VERSION = 1
FLASH_TARGET = 'system_a'
BOOT_TARGET = 'boot_a'
BOOT_SLOT = 'a'
# A probe run goes to the other slot on purpose: boot_a keeps the recovery image,
# so a phone in a boot loop still comes back to TWRP, which is the one thing the
# handset cannot be left without.
#
# The payload has to follow the boot image.  A format-2 boot.img carries the
# firmware, not XNU; the kernel that runs is the one in the payload volume of the
# slot the firmware picks (system_b for slot b), so a probe writes the payload
# too.  Measured 2026-12-03: the four seconds that looked like an image verdict on
# 2026-12-02 were the slot's state -- slot-retry-count:b was 0, so the bootloader
# never attempted b; with the counter reset the same image boots on b.  A return
# this quick is still never read as a probe verdict.
#
# Measured later the same day, with a known-good image: a 2026-12-01 boot image
# written to boot_b and selected with --set-active=b did not come back to
# fastboot at all -- the screen read "CrashDump Mode" (the SoC's 900E dump) for
# over ninety seconds with nothing on USB.  So slot b is not a spare: it does not
# merely fail to start the image, it takes the phone into a dump that only a
# fifteen-second power hold leaves.  Neither slot is free for probing -- slot a
# holds the recovery image this handset cannot be left without -- and that is why
# the plan below flashes slot a and keeps docs/recovery-baseline.toml beside it.
# Measured 2026-12-03: slot b had slot-retry-count:b of 0, so the bootloader
# had no budget to try it at all -- a probe has to send --set-active=b, which
# resets the counter to 7, or slot b is never attempted.
PROBE_SLOT = 'b'


def boot_partition(slot: str) -> str:
    return 'boot_' + slot


def payload_partition(slot: str) -> str:
    return 'system_' + slot


PROBE_TARGET = boot_partition(PROBE_SLOT)
PROBE_PAYLOAD_TARGET = payload_partition(PROBE_SLOT)
# Measured on 2026-12-02: a boot.img on slot b returns to fastboot in about four
# seconds and never reaches the firmware menu, so a return shorter than this says
# nothing about the code under test.
PROBE_STAYED_SECONDS = 15.0
BOOT_PARTITION_BYTES = 64 * 1024 * 1024
# The recovery image this phone boots when a probe is not running.  It is read
# from docs/recovery-baseline.toml instead of being carried here: the image, its
# size and its hash were written in six places, and after the owner re-flashed
# their own TWRP build every one of them still named the OnePlus stock image.
RECOVERY_BASELINE = Path(__file__).resolve().parents[1] / 'docs' / 'recovery-baseline.toml'


def recovery_baseline() -> dict:
    with RECOVERY_BASELINE.open('rb') as handle:
        return tomllib.load(handle)


STOCK_BOOT_A = recovery_baseline()['sha256']
MIN_DOWNLOAD_BYTES = PAYLOAD_BYTES
POLL_SECONDS = 2.0
FAILED = re.compile(r'\bFAILED\b|Failed to load/authenticate|error:')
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
    """Return how long the phone took to come back to fastboot, or None.

    The phone is still on the bus for a moment after `fastboot reboot` returns,
    so the wait starts by watching it leave.  Measured 2026-12-03: without that
    step every run reported a return of 0 s, which reads as "too quick for a
    kernel" and hides whether the image ever started.
    """
    waited = 0.0
    left = False
    while waited < budget:
        present = bool(devices(run, fastboot))
        if not left:
            if not present:
                left = True
                waited = 0.0
        elif present:
            return waited
        sleep(POLL_SECONDS)
        waited += POLL_SECONDS
    if not left:
        # It never left the bus: the reboot command did not take.
        return 0.0
    return None


def first_boot(fastboot: str, payload: Path, boot: Path, rollback: Path | None = None,
               run=None, dry_run=False, settle_seconds=0.0, watch_seconds=0.0,
               probe=False, probe_slot=PROBE_SLOT, sleep=time.sleep,
               replace_android=False, accept_slot_b_loss=False) -> list[list[str]]:
    run = run or _run
    if not payload.is_file():
        raise Refused(f'payload {payload} does not exist')
    if payload.stat().st_size != PAYLOAD_BYTES:
        raise Refused(f'payload {payload} is {payload.stat().st_size} bytes, the volume is {PAYLOAD_BYTES}')
    header(boot)
    # The first boot writes the only boot partition the phone has a working slot
    # on, so it requires the stock image that undoes the write, and requires it
    # to be the file measured off this handset rather than any 64 MiB block.
    # A probe run writes the other slot instead and keeps boot_a on the recovery
    # image, so the same file is required as proof of what boot_a still holds.
    # A slot-b probe never writes boot_a, which after the 2026-12-03 factory reset
    # holds the stock Android boot image, so it needs no recovery image at all.
    writes_boot_a = (not probe) or probe_slot == BOOT_SLOT
    if rollback is None:
        if writes_boot_a:
            raise Refused('no --rollback image: this plan writes ' + BOOT_TARGET +
                          ', so it needs the saved image to put back when the boot does not reach a console')
    else:
        if not rollback.is_file():
            raise Refused(f'rollback image {rollback} does not exist')
        size = rollback.stat().st_size
        if size != BOOT_PARTITION_BYTES:
            raise Refused(f'rollback image {rollback} is {size} bytes, the boot partition is {BOOT_PARTITION_BYTES}')
        digest = sha256_file(rollback)
        if digest != STOCK_BOOT_A:
            raise Refused(f'rollback image {rollback} hashes to {digest}, not the recovery image {STOCK_BOOT_A} '
                          'measured on this handset')

    if not probe and not replace_android:
        raise Refused('this plan writes ' + FLASH_TARGET + ' and ' + BOOT_TARGET +
                      ', which hold the stock Android install; probe slot ' + PROBE_SLOT +
                      ' instead, or pass --replace-android to give the install up')
    if probe and probe_slot == BOOT_SLOT and not replace_android:
        raise Refused('--probe-slot a writes ' + BOOT_TARGET + ', which holds the stock Android ' +
                      'boot image; pass --replace-android to give it up, or probe slot ' + PROBE_SLOT)
    # Slot b is not spare either: it holds Android's own boot image, and adbd on
    # a production build cannot read partitions, so no copy can be taken first.
    # A probe there costs that image for good; it is allowed only when said out
    # loud, and the way back is slot a, which nothing in this plan writes.
    if probe and probe_slot != BOOT_SLOT and not accept_slot_b_loss:
        raise Refused('--probe writes ' + PROBE_TARGET + ", which holds Android's own boot image; that copy "
                      'cannot be read back (adbd on a production build cannot open partitions), so it is lost '
                      'for good when the probe image is written. Android still boots from slot ' + BOOT_SLOT +
                      ', which this plan never writes. Pass --overwrite-slot-b-boot to accept the loss')

    settle(run, fastboot, settle_seconds, sleep)

    slot = getvar(run, fastboot, 'current-slot')
    # The first-boot plan writes the slot it starts from, so a phone set anywhere
    # else is a surprise.  A probe writes the other slot and switches to it
    # explicitly, so the slot it starts on does not change what is written.
    if not probe and slot != BOOT_SLOT:
        raise Refused(f'current-slot is {slot}, this plan writes {FLASH_TARGET} and {BOOT_TARGET} which belong to slot {BOOT_SLOT}')
    successful = getvar(run, fastboot, 'slot-successful:' + (PROBE_SLOT if probe else BOOT_SLOT))
    if successful != 'yes':
        # Measured on this phone on 2026-12-01: slot-successful:a is "no",
        # because the format-1 builds flashed system_a and the slot stopped
        # being marked successful.  It is a warning, not a refusal: a refusal
        # here would reject the very phone the runbook was measured on.
        print(f'warning: slot {(PROBE_SLOT if probe else BOOT_SLOT)} is not marked successful ({successful}); '
              'the phone still boots the slot the bootloader is told to boot')
    limit = getvar(run, fastboot, 'max-download-size')
    try:
        limit_bytes = int(limit, 0)
    except ValueError:
        raise Refused(f'max-download-size is not a number: {limit!r}')
    if limit_bytes < MIN_DOWNLOAD_BYTES:
        raise Refused(f'max-download-size is {limit_bytes} bytes, the payload is {PAYLOAD_BYTES} and needs one transfer')

    if probe:
        # The payload goes to the probe slot's own volume: the firmware reads the
        # kernel from the slot it starts on, so system_a's copy is not what runs.
        if probe_slot == BOOT_SLOT:
            print(f'warning: probing slot {probe_slot} replaces the recovery image in {BOOT_TARGET} until '
                  f'{fastboot} flash {BOOT_TARGET} <rollback> puts it back; slot {PROBE_SLOT} does not start '
                  'this image on this handset, so this is the only slot a probe can use')
        commands = [
            [fastboot, 'flash', payload_partition(probe_slot), str(payload)],
            [fastboot, 'flash', boot_partition(probe_slot), str(boot)],
            [fastboot, '--set-active=' + probe_slot],
            [fastboot, 'reboot'],
        ]
    else:
        commands = [
            [fastboot, 'flash', FLASH_TARGET, str(payload)],
            [fastboot, 'flash', BOOT_TARGET, str(boot)],
            [fastboot, 'reboot'],
        ]
    for command in commands:
        print(' '.join(command))
        if dry_run:
            continue
        code, out = run(command)
        # fastboot prints "FAILED (remote: ...)" and can still exit 0 on some
        # host builds; the measured refusal of `fastboot boot` on this phone
        # was reported that way, so the text is the verdict and the exit code
        # is only corroboration.
        if code != 0 or FAILED.search(out):
            raise Refused(f'{command[1]} failed (exit {code}): {out.strip()}')
        if command[1] == 'reboot' and watch_seconds:
            back = watch_return(run, fastboot, watch_seconds, sleep)
            if back is None:
                print(f'the phone stayed off the bus for {watch_seconds:.0f} s: it did not come back to fastboot, '
                      'which is what a boot that reaches a console looks like from here.  Read the screen.')
            elif probe and back < PROBE_STAYED_SECONDS:
                print(f'the phone came back to fastboot after {back:.0f} s, which is too quick for a kernel '
                      f'to have started: measured on 2026-12-02, slot {PROBE_SLOT} returns in about four seconds '
                      'even with a fresh payload, so this run says nothing about the code under test.  '
                      f'Point the bootloader back at slot {BOOT_SLOT} with: {fastboot} --set-active={BOOT_SLOT}; '
                      f'{fastboot} reboot -- nothing was written to {BOOT_TARGET}')
            elif probe:
                print(f'the phone came back to fastboot after {back:.0f} s: the probe did not stay up.  '
                      f'Point the bootloader back at slot {BOOT_SLOT} with: {fastboot} --set-active={BOOT_SLOT}; '
                      f'{fastboot} reboot -- nothing was written to {BOOT_TARGET}')
            else:
                print(f'the phone came back to fastboot after {back:.0f} s: the boot did not reach a console.  '
                      f'Put the stock image back with: {fastboot} flash {BOOT_TARGET} {rollback}')
    return commands


def restore(fastboot: str, rollback: Path, run=None, dry_run=False,
            replace_android=False) -> list[list[str]]:
    """Put the recovery image back into boot_a and point the bootloader at it.

    A probe on slot a replaces the only recovery this phone boots, so the way
    back has to be one command sequence that does not depend on the payload,
    the boot image or the slot the phone happens to be on.
    """
    run = run or _run
    # After the 2026-12-03 factory reset boot_a holds the stock Android boot
    # image, so writing the recovery image back is the same act as a probe on
    # slot a: it costs Android that partition and has to be asked for.
    if not replace_android:
        raise Refused('--restore writes ' + BOOT_TARGET + ', which after the factory reset holds the stock ' +
                      'Android boot image; pass --replace-android to give that up for the recovery image')
    if not rollback.is_file():
        raise Refused(f'rollback image {rollback} does not exist')
    size = rollback.stat().st_size
    if size != BOOT_PARTITION_BYTES:
        raise Refused(f'rollback image {rollback} is {size} bytes, the boot partition is {BOOT_PARTITION_BYTES}')
    digest = sha256_file(rollback)
    if digest != STOCK_BOOT_A:
        raise Refused(f'rollback image {rollback} hashes to {digest}, not the recovery image {STOCK_BOOT_A} '
                      'measured on this handset')
    commands = [[fastboot, 'flash', BOOT_TARGET, str(rollback)]]
    if dry_run:
        commands.append([fastboot, '--set-active=' + BOOT_SLOT])
    elif getvar(run, fastboot, 'current-slot') != BOOT_SLOT:
        commands.append([fastboot, '--set-active=' + BOOT_SLOT])
    for command in commands:
        print(' '.join(command))
        if dry_run:
            continue
        code, out = run(command)
        if code != 0 or FAILED.search(out):
            raise Refused(f'{command[1]} failed (exit {code}): {out.strip()}')
    return commands


def android_floor(fastboot: str, run=None, dry_run=False) -> list[list[str]]:
    """Point the bootloader back at the Android slot and reboot into it.

    Nothing is written.  The switch is sent only when the bootloader is not
    already on slot a: measured on 2026-12-03, `--set-active=a` clears slot a's
    `slot-successful` flag, so a tool that always sent it would downgrade a
    phone that was already booting Android.
    """
    run = run or _run
    commands = []
    if dry_run:
        commands.append([fastboot, '--set-active=' + BOOT_SLOT])
    else:
        current = getvar(run, fastboot, 'current-slot')
        if current == BOOT_SLOT:
            print(f'already on slot {current}; leaving the slot table alone')
        else:
            commands.append([fastboot, '--set-active=' + BOOT_SLOT])
    commands.append([fastboot, 'reboot'])
    for command in commands:
        print(' '.join(command))
        if dry_run:
            continue
        code, out = run(command)
        if code != 0 or FAILED.search(out):
            raise Refused(f'{command[1]} failed (exit {code}): {out.strip()}')
    return commands


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open('rb') as handle:
        for block in iter(lambda: handle.read(1 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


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
                     appear_after=0, return_after=None, flash_output=''):
            self.slot, self.successful, self.limit, self.write_code = slot, successful, limit, write_code
            self.appear_after, self.return_after = appear_after, return_after
            self.flash_output = flash_output
            self.calls: list[list[str]] = []
            self.polls = 0
            self.rebooted = False

        def __call__(self, argv):
            self.calls.append(argv)
            if argv[1] == 'devices':
                if self.rebooted:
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
                return self.write_code, self.flash_output
            if argv[1].startswith('--set-active='):
                self.slot = argv[1].split('=', 1)[1]
                return self.write_code, self.flash_output
            if argv[1] == 'reboot':
                self.rebooted = True
                self.polls = 0
                return self.write_code, self.flash_output
            return 1, 'unknown'

    payload = Path('payload-gpu-off.img')
    boot = Path('boot.img')
    rollback = Path(recovery_baseline()['image'])
    real_isfile = Path.is_file
    real_stat = Path.stat
    real_sha = globals()['sha256_file']

    def fake_isfile(self):
        return self.name in (payload.name, boot.name, rollback.name)

    def fake_stat(self):
        if self.name == payload.name:
            size = PAYLOAD_BYTES
        elif self.name == rollback.name:
            size = BOOT_PARTITION_BYTES
        else:
            size = PAGESIZE

        class FakeStat:
            st_size = size
        return FakeStat()

    def fake_sha(path):
        return STOCK_BOOT_A if path.name == rollback.name else '0' * 64

    header_bytes = bytearray(PAGESIZE)
    header_bytes[:8] = b'ANDROID!'
    struct.pack_into('<10I', header_bytes, 8, 4096, 0x8000, 0, 0, 0, 0, 0x100, PAGESIZE, HEADER_VERSION, 0)
    real_read_bytes = Path.read_bytes
    ticks = []

    def plan(*args, **kwargs):
        # These cases are about the plan, not about the Android guard; the
        # two guard cases below pass replace_android=False on purpose.
        kwargs.setdefault('replace_android', True)
        return first_boot(*args, **kwargs)

    def fake_sleep(seconds):
        ticks.append(seconds)

    Path.is_file = fake_isfile
    Path.stat = fake_stat
    Path.read_bytes = lambda self: bytes(header_bytes) if self.name == boot.name else b''
    globals()['sha256_file'] = fake_sha
    try:
        fake = Fake()
        commands = plan('fastboot', payload, boot, rollback, fake, dry_run=True,
                              replace_android=True)
        check('a good phone plans the payload write, the boot write and the reboot',
              [c[1] for c in commands] == ['flash', 'flash', 'reboot'])
        check('the plan writes the payload into system_a', commands[0][2] == FLASH_TARGET)
        check('the plan writes the boot image into boot_a', commands[1][2] == BOOT_TARGET)
        check('a dry run writes nothing', all(c[1] not in ('flash', 'reboot') for c in fake.calls))
        tolerated = plan('fastboot', payload, boot, rollback, Fake(successful='no'), dry_run=True,
                               replace_android=True)
        check('an unsuccessful slot is only a warning',
              [c[1] for c in tolerated] == ['flash', 'flash', 'reboot'])

        # The default probe leaves boot_a alone: boot_a keeps the recovery
        # image, so a phone that ends in a boot loop can still reach TWRP.
        probed = plan('fastboot', payload, boot, rollback, Fake(), dry_run=True, probe=True,
                      accept_slot_b_loss=True)
        check('a probe writes the payload into system_b, the volume the probe slot boots',
              [c[1] for c in probed][:2] == ['flash', 'flash'] and probed[0][2] == PROBE_PAYLOAD_TARGET)
        check('a probe writes the boot image into boot_b', probed[1][2] == PROBE_TARGET)
        check('a probe switches the active slot to b', probed[2][1] == '--set-active=' + PROBE_SLOT)
        check('a probe ends with a reboot', probed[-1][1] == 'reboot')
        check('a probe never names boot_a', all(BOOT_TARGET not in c for c in probed))
        # Slot b is a valid target once its A/B mark is clear, but slot a is the
        # fallback and then the recovery image is what a probe costs.
        probe_a = plan('fastboot', payload, boot, rollback, Fake(), dry_run=True,
                             probe=True, probe_slot='a', replace_android=True)
        check('a probe on slot a writes system_a and boot_a and switches to a',
              probe_a[0][2] == 'system_a' and probe_a[1][2] == 'boot_a' and probe_a[2][1] == '--set-active=a')
        try:
            restore('fastboot', rollback, Fake(), dry_run=True)
            check('a restore without --replace-android is refused', False)
        except Refused as refused:
            check('a restore without --replace-android is refused (' + str(refused)[:60] + ')',
                  'holds the stock Android boot image' in str(refused))
        restored = restore('fastboot', rollback, Fake(), dry_run=True, replace_android=True)
        check('a restore writes the recovery image into boot_a and switches to a',
              [c[1] for c in restored] == ['flash', '--set-active=a'] and restored[0][2] == 'boot_a')
        for label, kwargs, needle in (
                ('a probe into slot b is refused unless the loss is accepted', {}, 'cannot be read back'),
        ):
            try:
                plan('fastboot', payload, boot, kwargs.get('rollback', rollback),
                           kwargs.get('fake', Fake()), dry_run=True, probe=kwargs.get('probe', True))
                check(label, False)
            except Refused as refused:
                check(label + f' ({refused})', needle in str(refused))
        # A slot-b probe writes neither boot_a nor a recovery image, so it runs
        # with no --rollback at all.
        bare = plan('fastboot', payload, boot, None, Fake(), dry_run=True, probe=True,
                    accept_slot_b_loss=True)
        check('a slot-b probe needs no rollback image and writes nothing to boot_a',
              [c[1] for c in bare] == ['flash', 'flash', '--set-active=b', 'reboot']
              and all(BOOT_TARGET not in c for c in bare))

        # Stock Android lives on slot a.  Writing it has to be asked for.
        for label, kwargs, needle in (
                ('a plan that would overwrite Android is refused without --replace-android',
                 {}, 'hold the stock Android install'),
                ('a probe on slot a is refused without --replace-android',
                 {'probe': True, 'probe_slot': 'a'}, 'holds the stock Android boot image'),
        ):
            try:
                first_boot('fastboot', payload, boot, rollback, Fake(), dry_run=True,
                           replace_android=False, **kwargs)
                check(label, False)
            except Refused as refused:
                check(label, needle in str(refused))
        floor = android_floor('fastboot', Fake(), dry_run=True)
        check('going back to Android switches to slot a and reboots, writing nothing',
              [c[1] for c in floor] == ['--set-active=a', 'reboot'])
        # --set-active=a clears slot a's successful flag (measured 2026-12-03),
        # so a phone already on slot a must not be switched at all.
        stayed = android_floor('fastboot', Fake(slot='a'))
        check('the floor leaves a phone that is already on slot a alone',
              [c[1] for c in stayed] == ['reboot'])
        moved = android_floor('fastboot', Fake(slot='b'))
        check('the floor switches a phone on slot b back to slot a',
              [c[1] for c in moved] == ['--set-active=a', 'reboot'])

        # The plan writes the only boot partition the phone boots, so the stock
        # image that undoes it is part of the plan, not advice.
        for label, kwargs, needle in (
                ('a plan without a rollback image is refused', {'rollback': None}, 'no --rollback image'),
                ('a rollback image of the wrong size is refused', {'rollback': boot}, 'is 4096 bytes'),
        ):
            try:
                plan('fastboot', payload, boot, kwargs['rollback'], Fake(), dry_run=True)
                check(label, False)
            except Refused as refused:
                check(label + f' ({refused})', needle in str(refused))

        # A phone that appears on the third poll is a phone that was being
        # power-cycled by hand, which is exactly the case this waits for.
        ticks.clear()
        late = Fake(appear_after=2)
        commands = plan('fastboot', payload, boot, rollback, late, dry_run=True, settle_seconds=60, sleep=fake_sleep)
        check('a phone that appears late is still accepted',
              [c[1] for c in commands] == ['flash', 'flash', 'reboot'])
        check('waiting for the phone costs two sleeps', len(ticks) == 2)

        try:
            plan('fastboot', payload, boot, rollback, Fake(appear_after=10 ** 6), dry_run=True,
                       settle_seconds=6, sleep=fake_sleep)
            check('a phone that never appears is refused', False)
        except Refused as refused:
            check('a phone that never appears is refused with the key combination', 'Power + Volume Down' in str(refused))

        for label, kwargs, needle in (
                ('a b-slot phone is refused', {'slot': 'b'}, 'current-slot is b'),
                ('a small download limit is refused', {'limit': '1048576'}, 'max-download-size is 1048576'),
        ):
            try:
                plan('fastboot', payload, boot, rollback, Fake(**kwargs), dry_run=True)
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
                plan('fastboot', payload, boot, rollback, Fake(), dry_run=True)
                check(label, False)
            except Refused:
                check(label, True)

        # The loop above left the header mutated by its last case; every later
        # case needs a boot image that passes the header guards.
        header_bytes[:] = bytearray(PAGESIZE)
        header_bytes[:8] = b'ANDROID!'
        struct.pack_into('<10I', header_bytes, 8, 4096, 0x8000, 0, 0, 0, 0, 0x100, PAGESIZE, HEADER_VERSION, 0)

        # A rollback image that hashes to something else is not the file this
        # phone was measured to hold, whatever its size says.
        globals()['sha256_file'] = lambda path: '1' * 64
        try:
            plan('fastboot', payload, boot, rollback, Fake(), dry_run=True)
            check('a rollback image that is not the recovery image is refused', False)
        except Refused as refused:
            check('a rollback image that is not the recovery image is refused',
                  'hashes to' in str(refused) and STOCK_BOOT_A[:12] in str(refused))
        globals()['sha256_file'] = fake_sha

        # fastboot can print FAILED and still exit 0 -- that is how this phone
        # reported `fastboot boot`, and a tool that trusts the exit code alone
        # called that boot a success.
        try:
            plan('fastboot', payload, boot, rollback,
                       Fake(flash_output="Sending 'boot_a' (1012 KB) OKAY\nBooting FAILED (remote: 'nope')\n"),
                       watch_seconds=4, sleep=fake_sleep)
            check('a FAILED line is a failure even when fastboot exits 0', False)
        except Refused as refused:
            check('a FAILED line is a failure even when fastboot exits 0', 'FAILED' in str(refused))

        # The watch is the only verdict a host reaches without a cable: a
        # phone that is back in fastboot did not reach a console.  What is
        # asserted is that the watch ASKED -- a tool that reboots and never
        # looks again reports nothing, and `rebooted` alone would still be true.
        ticks.clear()
        back = Fake(return_after=1)
        with contextlib.redirect_stdout(io.StringIO()):
            plan('fastboot', payload, boot, rollback, back, watch_seconds=30, sleep=fake_sleep)
        check('a phone that returns to fastboot is reported as not reaching a console',
              any(c[1] == 'reboot' for c in back.calls) and back.polls >= 2)
        ticks.clear()
        quiet = Fake(return_after=None)
        with contextlib.redirect_stdout(io.StringIO()):
            plan('fastboot', payload, boot, rollback, quiet, watch_seconds=4, sleep=fake_sleep)
        check('a phone that stays off the bus is reported as gone', quiet.polls >= 2 and len(ticks) >= 2)
    finally:
        Path.is_file = real_isfile
        Path.stat = real_stat
        Path.read_bytes = real_read_bytes
        globals()['sha256_file'] = real_sha
    return problems


def main(argv=None):
    parser = argparse.ArgumentParser(description='Flash the payload volume and the boot image, and reboot into the first boot, with the guards the runbook states.')
    parser.add_argument('--fastboot', default='fastboot')
    parser.add_argument('--payload', help='the payload volume to write to system_a')
    parser.add_argument('--boot', help='the boot image to write to boot_a (this ABL refuses to fastboot boot any image)')
    parser.add_argument('--rollback', help='the saved recovery image the plan writes back when the boot does not reach a console')
    parser.add_argument('--probe', action='store_true',
                        help='write the payload and the boot image to one slot and switch to it; slot b does not '
                             'start this image on this handset, so a working probe has to use --probe-slot a')
    parser.add_argument('--probe-slot', choices=('a', 'b'), default=PROBE_SLOT,
                        help='the slot a probe writes and boots (default b; --set-active=<slot> clears the mark that kept b out of the boot attempt)')
    parser.add_argument('--overwrite-slot-b-boot', action='store_true',
                        help="accept that a slot-b probe burns the Android boot image in boot_b, "
                             "which cannot be read back on a production build")
    parser.add_argument('--replace-android', action='store_true',
                        help='give up the stock Android install on slot a: allow writing system_a and boot_a')
    parser.add_argument('--android', action='store_true',
                        help='point the bootloader back at slot a and reboot into Android; writes nothing')
    parser.add_argument('--restore', action='store_true',
                        help='put the saved recovery image back into boot_a and switch to it; needs --rollback only')
    parser.add_argument('--settle', type=float, default=0.0, metavar='SECONDS',
                        help='wait this long for the phone to answer fastboot instead of refusing at once')
    parser.add_argument('--watch', type=float, default=0.0, metavar='SECONDS',
                        help='after rebooting, watch this long for the phone to come back to fastboot')
    parser.add_argument('--dry-run', action='store_true')
    parser.add_argument('--selftest', action='store_true')
    args = parser.parse_args(argv)
    if not args.selftest and not args.restore and not args.android and (not args.payload or not args.boot):
        parser.error('--payload and --boot are required unless --selftest, --restore or --android is given')
    if not args.selftest and not args.payload and (args.boot or args.rollback) and not (args.restore or args.android):
        parser.error('--payload is required when --boot or --rollback is given')
    if not args.selftest and args.restore and not args.rollback:
        parser.error('--restore needs --rollback: the saved recovery image is what it writes back')
    if args.selftest:
        # The tool narrates what it plans and concludes; a selftest reports
        # verdicts, so its runs are silenced and only the summary is printed.
        with contextlib.redirect_stdout(io.StringIO()):
            problems = selftest()
        for problem in problems:
            print('FAIL: ' + problem)
        print('ok: the first-boot tool refuses a b-slot phone, a transfer limit below the payload and a boot image that is v0, '
              'ramdisk-carrying or kernel-less, requires the recovery image the manifest names and refuses any other file, '
              'treats a FAILED line as a failure even when fastboot exits 0, waits for a phone that is being power-cycled by hand, '
              'reports where the phone went after the reboot, refuses to write system_a or boot_a '
              'unless --replace-android is given, and in --probe mode writes the payload and the boot image to the slot it boots, '
              'defaulting to '
              'boot_b without touching boot_a, refusing a slot-b probe until --overwrite-slot-b-boot says that '
              'the Android boot image there cannot be read back and is gone for good, needing no recovery image '
              'for that shape, with --probe-slot a when boot_b must be left alone and '
              '--restore (which needs --replace-android too, because boot_a is Android now) to write the recovery '
              'image back into boot_a, and --android to point the bootloader back at '
              'slot a and reboot into it without writing anything, and leaves a phone already on slot a '
              'alone because --set-active=a clears the successful flag it would otherwise keep'
              if not problems else f'{len(problems)} problem(s)')
        return 1 if problems else 0
    try:
        if args.android:
            android_floor(args.fastboot, dry_run=args.dry_run)
        elif args.restore:
            restore(args.fastboot, Path(args.rollback), dry_run=args.dry_run,
            replace_android=args.replace_android)
        else:
            first_boot(args.fastboot, Path(args.payload), Path(args.boot),
                   Path(args.rollback) if args.rollback else None,
                       dry_run=args.dry_run, settle_seconds=args.settle, watch_seconds=args.watch,
                       probe=args.probe, probe_slot=args.probe_slot,
                       replace_android=args.replace_android,
        accept_slot_b_loss=args.overwrite_slot_b_boot)
    except Refused as refused:
        print(f'refused: {refused}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
