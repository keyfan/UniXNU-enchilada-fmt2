#!/usr/bin/env python3
"""SPDX-License-Identifier: BSD-2-Clause-Patent

Hold the GX power-on to the level it votes and to the place it happens.

The defect this file exists for: `drivers/Adreno650` cold-starts the GMU and then walks straight into the
ring, the SQE and the CP start. A cold start deliberately leaves the GX domain collapsed -- the boot
slumber vote at the tail of the legacy path asks the firmware to keep the rail off -- so every one of
those registers is written into a domain that is powered down. On this chip that does not fault: the
writes are dropped and the CP waits forever for a buffer nobody filled. `package/Sdm845Gmu.c` has had
`Sdm845GmuPowerGx` since the legacy boot tail landed, `package/test_sdm845gmu.c` exercises it, and
nothing in `drivers/` called it.

The join is `drivers/Adreno650/ShengGmuPower.h` and the call site is
`drivers/Adreno650/NativeAdrenoService.cpp`. This checker holds both to what they claim:

  1. The level. `SHENG_GMU_BOOT_PERF_INDEX` is 7, the fastest OPP, because `a6xx_gmu_pwrlevels_probe()`
     ends with `current_perf_index = nr_gpu_freqs - 1` over a table whose last level is 710 MHz. A port
     that powered GX at a middle level would come up at a lower rate and look healthy.
  2. The translation. Both entry points go through `ShengGmuBoardDevice` and copy the board's device back
     with `ShengGmuCopyDevice`: a refused vote can poison the HFI queues or consume the one startup
     attempt, and the driver must not forget either.
  3. The refusals. Both entry points refuse a null device and a null result before translating, so a
     half-populated call cannot reach a register.
  4. The place. The vote happens after `ShengGmuColdStart` (PowerGx requires a completed startup) and
     before the ring is allocated and before `ready_` can be set: the ring, the SQE and the CP start are
     all GX-domain registers, so a CP started with the rail down is the failure this file is about.
  5. The gate. When the rail does not come up the driver must not fall through into the ring path; the
     chain is gated on `gx_on`, not on `started` alone.
  6. One level, one spelling. The call site passes the macro, never a literal, so the level is decided in
     one place.
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
POWER = ROOT / 'drivers/Adreno650/ShengGmuPower.h'
SERVICE = ROOT / 'drivers/Adreno650/NativeAdrenoService.cpp'
SMOKE = ROOT / 'tests/host/power_smoke.c'
GMU = ROOT / 'package/Sdm845Gmu.c'
GMU_TEST = ROOT / 'package/test_sdm845gmu.c'

# a6xx_gmu_pwrlevels_probe(): current_perf_index = nr_gpu_freqs - 1 over {0, 257, 342, 414, 520, 596,
# 675, 710} MHz. Index 0 is the "off" level, so the fastest GPU level is 7.
BOOT_INDEX = 7

# Both entry points, and the board function each one has to reach.
ENTRY_POINTS = (('ShengGmuPowerGx', 'Sdm845GmuPowerGx'), ('ShengGmuSetFreq', 'Sdm845GmuSetFreq'))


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
                if out[k] != '\n':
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


def check_index(text, problems):
    """The level is the fastest OPP, and the reason is written down next to it."""
    if not POWER.is_file():
        problems.append(f'{POWER.name}: missing')
        return
    values = defines(text)
    if 'SHENG_GMU_BOOT_PERF_INDEX' not in values:
        problems.append(f'{POWER.name}: SHENG_GMU_BOOT_PERF_INDEX is not defined')
    elif values['SHENG_GMU_BOOT_PERF_INDEX'] != BOOT_INDEX:
        problems.append(f'{POWER.name}: SHENG_GMU_BOOT_PERF_INDEX is '
                        f'{values["SHENG_GMU_BOOT_PERF_INDEX"]}, the fastest OPP is {BOOT_INDEX} '
                        f'(current_perf_index = nr_gpu_freqs - 1 over a table ending at 710 MHz)')
    # The justification has to be in the file, not in a commit message.
    if 'nr_gpu_freqs - 1' not in text:
        problems.append(f'{POWER.name}: the fastest-OPP rule is not quoted, so the index has no reason '
                        f'next to it')
    if 'a6xx_gmu_pwrlevels_probe' not in text:
        problems.append(f'{POWER.name}: the file that decides the index is not named')


def check_translation(text, problems):
    """Both entry points reach the board through the translators, and copy the device back."""
    masked = mask_comments(text)
    for entry, board_call in ENTRY_POINTS:
        body_text = body(text, f'{entry}(ShengGmuDevice *device, unsigned perf_index,')
        if not body_text:
            problems.append(f'{POWER.name}: {entry} is not defined with the (device, perf_index, result) '
                            f'shape the driver calls')
            continue
        if 'ShengGmuBoardDevice(device)' not in body_text:
            problems.append(f'{POWER.name}: {entry} does not translate through ShengGmuBoardDevice')
        if f'status = {board_call}(&board, perf_index, result);' not in body_text:
            problems.append(f'{POWER.name}: {entry} does not take its status from '
                            f'{board_call}(&board, perf_index, result)')
        if 'ShengGmuCopyDevice(device, &board)' not in body_text:
            problems.append(f'{POWER.name}: {entry} does not copy the board device back; a refused vote '
                            f'that poisoned the queues or consumed the startup attempt would be forgotten')
        if '!device || !result' not in body_text:
            problems.append(f'{POWER.name}: {entry} does not refuse a null device and a null result')
        if 'ShengGmuArgument' not in body_text:
            problems.append(f'{POWER.name}: {entry} refuses without reporting Argument')
        # The board's status is the answer: a join that substitutes its own would hide a refused vote.
        if 'return status;' not in body_text:
            problems.append(f'{POWER.name}: {entry} does not return the board status as-is')
    if masked.count('ShengGmuCopyDevice(device, &board)') < 2:
        problems.append(f'{POWER.name}: fewer than two copy-backs, so one entry point drops the board '
                        f'state')


def check_call_site(problems):
    """The vote happens after the cold start and before anything GX-domain is touched."""
    if not SERVICE.is_file():
        problems.append(f'{SERVICE.name}: missing')
        return
    text = SERVICE.read_text(encoding='utf-8')
    masked = mask_comments(text)
    if '#include "ShengGmuPower.h"' not in masked:
        problems.append('NativeAdrenoService.cpp does not include ShengGmuPower.h')
    vote_at = masked.find('ShengGmuPowerGx(')
    if vote_at < 0:
        problems.append('NativeAdrenoService.cpp never calls ShengGmuPowerGx; the GX rail is still never '
                        'powered, which is the defect this file exists for')
        return
    start_at = masked.find('ShengGmuColdStart(')
    if start_at < 0:
        problems.append('NativeAdrenoService.cpp never calls ShengGmuColdStart')
    elif vote_at < start_at:
        problems.append('NativeAdrenoService.cpp powers GX before the cold start; PowerGx requires a '
                        'completed startup record and would be refused')
    # The level comes from the macro, never from a literal. The call wraps, so the rule allows whitespace
    # between the arguments rather than pinning one line.
    if re.search(r'ShengGmuPowerGx\(\s*&gmu_device_\s*,\s*SHENG_GMU_BOOT_PERF_INDEX\s*,\s*&gx_result_\s*\)',
                 masked) is None:
        problems.append('NativeAdrenoService.cpp does not pass SHENG_GMU_BOOT_PERF_INDEX into '
                        'ShengGmuPowerGx; the level would be decided in two places')
    # A literal assigned to the level would decide it in a second place. The member's own `=0` initialiser
    # is not an assignment of a level, so the rule excludes the declaration.
    for match in re.finditer(r'gx_perf_index_\s*=\s*(\d+)u?\s*;', masked):
        if f'unsigned gx_perf_index_={match.group(1)};' in masked:
            continue
        problems.append('NativeAdrenoService.cpp assigns a literal to gx_perf_index_; the level has to '
                        'come from SHENG_GMU_BOOT_PERF_INDEX')
        break
    # The ring is GX-domain, so the vote has to precede it -- and ready_ cannot be set before it.
    ring_at = masked.find('ring_mem_.allocate(')
    if ring_at >= 0 and vote_at > ring_at:
        problems.append('NativeAdrenoService.cpp allocates the ring before it powers GX; the ring, the '
                        'SQE and the CP are GX-domain registers')
    # The gate: the chain below must test gx_on, not started alone. The closing parenthesis is part of the
    # pin because `!gx_on_seen` or `!gx_on_flag` would satisfy a prefix match while testing another value.
    if 'started==ShengGmuSuccess && !gx_on) {' not in masked:
        problems.append('NativeAdrenoService.cpp does not gate the ring path on gx_on; a CP started with '
                        'the rail down hangs on its first indirect write instead of failing')
    if 'GX rail did not come up' not in text:
        problems.append('NativeAdrenoService.cpp does not say what happened when the rail stayed down')
    if 'GX power status=%d' not in text:
        problems.append('NativeAdrenoService.cpp logs nothing about the GX vote')


def check_smoke(problems):
    """The host test pins the level and the two refusals that cannot be seen in a register dump."""
    if not SMOKE.is_file():
        problems.append(f'{SMOKE.name}: missing (the join has no host test)')
        return
    text = SMOKE.read_text(encoding='utf-8')
    masked = mask_comments(text)
    if f'SHENG_GMU_BOOT_PERF_INDEX != {BOOT_INDEX}u' not in masked:
        problems.append(f'tests/host/power_smoke.c does not pin the level ({BOOT_INDEX})')
    for entry, why in (('ShengGmuPowerGx(0, SHENG_GMU_BOOT_PERF_INDEX, &gx)', 'the null-device refusal'),
                       ('ShengGmuPowerGx(&device, SHENG_GMU_BOOT_PERF_INDEX, 0)', 'the null-result '
                        'refusal'),
                       ('ShengGmuSetFreq(0, 4, &gx)', 'the null-device refusal on the frequency path'),
                       ('ShengGmuSetFreq(&device, 4, 0)', 'the null-result refusal on the frequency '
                        'path')):
        if entry not in masked:
            problems.append(f'tests/host/power_smoke.c does not exercise {why}')
    # The poisoned case is the one that proves the copy-back: the board sets it, the driver keeps it.
    poisoned = body(text, 'int main(void)') or ''
    if 'device.poisoned = 1;' not in poisoned:
        problems.append('work/tmp/power_smoke.c does not poison the device')
    if 'if (!device.poisoned) return 1;' not in poisoned:
        problems.append('work/tmp/power_smoke.c does not assert that poisoning survives the crossing')
    if 'ShengGmuPoisoned' not in poisoned:
        problems.append('work/tmp/power_smoke.c does not exercise a poisoned device')


def check_level_mechanism(problems):
    """The level the rail comes up at is asked for in the registers an a630 answers.

    `Sdm845GmuPowerGx` used to send HFI message 30 (GX_BW_PERF_VOTE) for every family. An a630's firmware is
    HFI v1 and has no handler for it: the wait times out and the rail never comes up. Linux's
    a6xx_gmu_set_freq() splits by family, and its legacy branch is the DCVS registers plus
    GMU_OOB_DCVS_SET. The two callers that can ask for a level therefore share one helper, and the vote sits
    only in the branch whose firmware implements it.
    """
    if not GMU.is_file():
        problems.append(f'{GMU.name}: missing')
        return
    text = GMU.read_text(encoding='utf-8')
    masked = mask_comments(text)
    if masked.count('static Sdm845GmuStatus set_freq_legacy(') != 1:
        problems.append('package/Sdm845Gmu.c does not define set_freq_legacy exactly once; a second copy '
                        'of the DCVS writes is how the vote reached an a630 in the first place')
    helper = body(text, 'static Sdm845GmuStatus set_freq_legacy(')
    if not helper:
        problems.append('package/Sdm845Gmu.c: set_freq_legacy is not defined')
    else:
        for needle, why in (
                ('core_write(d, GMU_DCVS_ACK_OPTION, 0, &io)',
                 'the acknowledgement-option write a6xx_gmu_set_freq makes first'),
                ('DCVS_PERF_SETTING_MODE | (perf_index & 0xfu)', 'the level word with its mode field'),
                ('core_write(d, GMU_DCVS_BW_SETTING, DCVS_BW_INVALID, &io)', 'the bandwidth word'),
                ('core_write(d, GMU_HOST2GMU_INTR_SET, 1u << OOB_DCVS_SET_ACK_LEGACY, &io)',
                 'the clear a6xx_gmu_clear_oob sends through the request register'),
                ('core_read(d, GMU_DCVS_RETURN, &r->dcvs_return, &io)',
                 'the answer read Linux logs rather than fails on')):
            if needle not in helper:
                problems.append(f'Sdm845Gmu.c: set_freq_legacy drops {why}')
    frequency = body(text, 'Sdm845GmuStatus Sdm845GmuSetFreq(')
    if not frequency:
        problems.append('package/Sdm845Gmu.c: Sdm845GmuSetFreq is not defined')
    elif 'if (d->legacy) return set_freq_legacy(d, perf_index, r);' not in frequency:
        problems.append('Sdm845Gmu.c: Sdm845GmuSetFreq no longer takes the shared legacy path')
    power = body(text, 'Sdm845GmuStatus Sdm845GmuPowerGx(')
    if not power:
        problems.append('package/Sdm845Gmu.c: Sdm845GmuPowerGx is not defined')
        return
    if 'if (d->legacy) {' not in power or 'tuned = set_freq_legacy(d, perf_index, r);' not in power:
        problems.append('Sdm845Gmu.c: PowerGx does not set the level through set_freq_legacy on a legacy '
                        'GMU; an a630 firmware cannot answer the HFI vote')
    legacy_branch = ''
    at = power.find('if (d->legacy) {')
    if at >= 0:
        end = power.find('} else {', at)
        if end >= 0:
            legacy_branch = power[at:end]
    if 'AdrenoHfiExchange(&d->hfi, 30,' in legacy_branch:
        problems.append('Sdm845Gmu.c: PowerGx still sends the HFI vote in the legacy branch; an a630 '
                        'firmware has no GX_BW_PERF_VOTE handler, so the rail would never come up')
    if 'AdrenoHfiExchange(&d->hfi, 30,' not in power:
        problems.append('Sdm845Gmu.c: PowerGx no longer has the non-legacy vote either, so a newer GMU would '
                        'never set a level')
    read_rail = 'core_read(d, GMU_SPTPRAC_PWR_CLK_STATUS, &r->gx_after, &io)'
    read_at = power.find(read_rail)
    fail_at = power.find('if (tuned != Sdm845GmuSuccess)')
    if read_at < 0:
        problems.append('Sdm845Gmu.c: PowerGx does not read the rail word after setting the level')
    elif fail_at >= 0 and read_at > fail_at:
        problems.append('Sdm845Gmu.c: PowerGx reports a failed level before it reads the rail; the caller '
                        'would be told the vote failed without being told whether GX came up')


def check_handback(problems):
    """The GPU goes back to the GMU once the CP runs.

    a6xx_hw_init() finishes with a6xx_gmu_clear_oob(GMU_OOB_GPU_SET) and, on a legacy GMU, the same for
    GMU_OOB_BOOT_SLUMBER (a6xx_gpu.c:1460-1465). Both requests are levels held in HOST2GMU_INTR_SET: the ack
    register carries the answer, and only the clear retires the request. Without it the GMU stays in the
    out-of-band mode the cold start put it in and its own power management never resumes.
    """
    if not GMU.is_file():
        problems.append(f'{GMU.name}: missing')
        return
    text = GMU.read_text(encoding='utf-8')
    header = (ROOT / 'package' / 'Sdm845Gmu.h').read_text(encoding='utf-8')
    if 'Sdm845GmuStatus Sdm845GmuReleaseGpu(Sdm845GmuDevice *, Sdm845GmuResult *);' not in header:
        problems.append('package/Sdm845Gmu.h does not declare Sdm845GmuReleaseGpu')
    release = body(text, 'Sdm845GmuStatus Sdm845GmuReleaseGpu(')
    if not release:
        problems.append('package/Sdm845Gmu.c: Sdm845GmuReleaseGpu is not defined')
        return
    for needle, why in (
            ('d->legacy ? OOB_GPU_SET_CLEAR_LEGACY : OOB_GPU_SET_CLEAR_NEW',
             'the GPU_SET clear bit the family uses (24 legacy, 31 new)'),
            ('core_write(d, GMU_HOST2GMU_INTR_SET, 1u << clear, r)',
             'the clear written through the request register, as a6xx_gmu_clear_oob does'),
            ('OOB_BOOT_SLUMBER_CLEAR', 'the boot-slumber clear'),
            ('if (d->legacy &&', 'the legacy-only guard on the boot-slumber clear')):
        if needle not in release:
            problems.append(f'Sdm845Gmu.c: Sdm845GmuReleaseGpu drops {why}')
    for name, value in (('OOB_GPU_SET_CLEAR_LEGACY', '24'), ('OOB_GPU_SET_CLEAR_NEW', '31'),
                        ('OOB_BOOT_SLUMBER_CLEAR', '30')):
        if f'#define {name} {value}' not in text:
            problems.append(f'Sdm845Gmu.c does not define {name} as {value}')
    service = SERVICE.read_text(encoding='utf-8')
    shim = (ROOT / 'drivers' / 'Adreno650' / 'ShengGmuPower.h').read_text(encoding='utf-8')
    call = 'ShengGmuReleaseGpu(&gmu_device_)'
    if 'Sdm845GmuReleaseGpu(' in service:
        problems.append('NativeAdrenoService.cpp calls the board entry point directly; its device is a '
                        'ShengGmuDevice, so the shim is the only thing that can translate it')
    board_calls = re.findall(r'Sdm845Gmu(?!Smmu)\w*\(\s*&gmu_device_', service)
    if board_calls:
        problems.append(f'NativeAdrenoService.cpp calls {len(board_calls)} board entry point(s) with the '
                        'driver\'s own ShengGmuDevice; every one of them needs the ShengGmuBoardDevice '
                        'translation, which only the shim performs')
    if call not in service:
        problems.append('NativeAdrenoService.cpp never hands the GPU back after the CP starts')
    elif service.count(call) != 1:
        problems.append('NativeAdrenoService.cpp hands the GPU back more than once; the request is '
                        'cleared from one place, after the CP has run')
    elif not service.find('cp.run(') < service.find(call) < service.find('execbuf_=new NativeAdrenoSubmit;'):
        problems.append('NativeAdrenoService.cpp hands the GPU back outside the CP-start success branch; '
                        'a6xx_hw_init clears the out-of-band request only after a6xx_cp_init')
    wrapper = body(shim, 'static inline ShengGmuStatus ShengGmuReleaseGpu(')
    if not wrapper:
        problems.append('ShengGmuPower.h has no ShengGmuReleaseGpu wrapper')
    else:
        for needle, why in (
                ('Sdm845GmuDevice board;', 'the board device it hands the board function'),
                ('board = ShengGmuBoardDevice(device);', 'the device translation'),
                ('Sdm845GmuReleaseGpu(&board, &result)', 'the board call on the translated device'),
                ('ShengGmuCopyDevice(device, &board);', 'the copy-back that keeps the GMU state')):
            if needle not in wrapper:
                problems.append(f'ShengGmuPower.h: ShengGmuReleaseGpu drops {why}')
    case = body(GMU_TEST.read_text(encoding='utf-8'), 'static void expect_release_gpu(')
    if not case:
        problems.append('package/test_sdm845gmu.c has no release case')
    else:
        for needle, why in (
                ('fake.writes == before + 2u', 'the legacy two-write count'),
                ('1u << OOB_BOOT_SLUMBER_CLEAR', 'the last legacy write'),
                ('fake.writes == modern_before + 1u', 'the newer one-write count'),
                ('1u << OOB_GPU_SET_CLEAR_NEW', 'the newer clear bit'),
                ('Sdm845GmuReleaseGpu(0, &released) == Sdm845GmuArgument', 'the null-device refusal')):
            if needle not in case:
                problems.append(f'package/test_sdm845gmu.c does not pin {why} in the release case')


def check_board_test(problems):
    """The board test pins the mechanism, not just a success the host double can always give."""
    if not GMU_TEST.is_file():
        problems.append(f'{GMU_TEST.name}: missing')
        return
    text = GMU_TEST.read_text(encoding='utf-8')
    # Scoped to the one case that powers the rail on a legacy device: the same two lines appear in the
    # cold-start cases, where they assert something else entirely.
    case = body(text, 'static void expect_power_gx_legacy(')
    if not case:
        problems.append('package/test_sdm845gmu.c no longer has expect_power_gx_legacy; the legacy power-on '
                        'path would have no case of its own')
        return
    for needle, why in (('const unsigned sends = TestHfiSends;', 'the pre-call send count'),
                        ('assert(TestHfiSends == sends);', 'the assertion that no HFI message went out'),
                        ('fake.dcvs_request_seen == 1u && fake.dcvs_clear_seen == 1u',
                         'the DCVS request and its clear'),
                        ('fake.core[GMU_DCVS_PERF_SETTING] == (DCVS_PERF_SETTING_MODE | 4u)',
                         'the level word'),
                        ('fake.core[GMU_DCVS_BW_SETTING] == DCVS_BW_INVALID', 'the bandwidth word')):
        if needle not in case:
            problems.append(f'package/test_sdm845gmu.c does not pin {why} in the legacy power-on case')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--service', default=str(SERVICE))
    # Accepted and ignored: scripts/run-checks.py hands every SoC-side check the same --soc argument,
    # and this one reads only the driver and its host test.
    parser.add_argument('--soc', default=None)
    args = parser.parse_args()

    problems = []
    if POWER.is_file():
        text = POWER.read_text(encoding='utf-8')
        check_index(text, problems)
        check_translation(text, problems)
    else:
        problems.append(f'{POWER.name}: missing')
    check_call_site(problems)
    check_smoke(problems)
    check_level_mechanism(problems)
    check_board_test(problems)
    check_handback(problems)

    if problems:
        for problem in problems:
            print('FAIL: ' + problem)
        return 1
    print(f'ok: drivers/Adreno650 powers the GX rail at level {BOOT_INDEX} (the fastest OPP, '
          f'nr_gpu_freqs - 1) after the cold start and before the ring, both entry points translate '
          f'through ShengGmuBoardDevice/ShengGmuCopyDevice and refuse a null argument, the service '
          f'gates the ring path on gx_on instead of started alone, and the level a legacy GMU comes up at '
          f'is asked for in the DCVS registers and the GMU_OOB_DCVS_SET handshake rather than in an HFI '
          f'message an a630 firmware does not implement, and the GPU is handed back to the GMU after the CP runs the way a6xx_hw_init ends')
    return 0


if __name__ == '__main__':
    sys.exit(main())
