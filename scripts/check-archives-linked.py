#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Guard: every link input the defconfig asks for must have a producer that actually runs.

Why this guard exists
---------------------
`board.toml` `[kernel] archives` only decides the BUILD ORDER: `scripts/unixnu/kernel.py`
`archive_plan()` returns each entry and `build_archives()` runs it. The archives that reach the
kernel link come from `configs/<board>_defconfig`, and `scripts/build-xnu-4k-baseline.sh` derives
them from switches in two different ways:

  * `CONFIG_XNU_EXTRA_LD_ARCHIVES` is appended verbatim
    (`KERNEL_EXTRA_ARCHIVES="$KERNEL_EXTRA_ARCHIVES ${XNU_EXTRA_LD_ARCHIVES:-}"`, :793) and becomes
    `LD_KERNEL_ARCHIVES`. Nothing checks that those files exist, so a stale path is not a build
    error here - it is a link failure on the Linux CI runner, long after the change that caused it.
  * every other archive is selected by a switch and `test -f`-guarded before it is force-loaded
    (:607 corecrypto, :642 armdt, :648 armcpu, :654 sheng-ufs, :662 adreno, :682 legacy display,
    :698 aes, :704 virtio, :734 ram block, :763 pthread + bootstrap object, :771 verified root,
    :777 mockfs, :783 pmgr, :790 boot progress), so a missing one fails the kernel build outright.

This repository was migrated from a format-1 tree and the defconfig came across verbatim. Sixteen
link inputs it named had no producer here: the seven format-1 probe archives (dwc3, touch, cpufreq,
msm-dsi, gauge, smmu, adreno), plus corecrypto, pthread, sheng-ufs, software-aes, the verified-root
bundle, the virtio bundle, legacy display, sheng-platform-power and boot-progress. The alioth
record documents the same failure class: its eleventh run reached the link input check after 26
archives had run and stopped on a bundle nothing produced.

Output directory names do not follow recipe names (`build-corecrypto-14.py` writes
`build/corecrypto-2023/`, `build-verified-root-probe.py` writes `build/verified-root-os-xnu-bundle/`),
so this guard is table-driven instead of guessing: `PRODUCERS` states, for every link input this
board can legitimately ask for, which recipe produces it and where that recipe runs.

  * `archive`   - a device or framework script that must appear in `[kernel] archives`.
  * `component` - a catalog component; it must be in `[components] include` AND named by a
                  `component:<id>` entry in `[kernel] archives`, which is what builds it.
  * `ci`        - a step that only the workflow runs (the verified-root signing chain needs the
                  IPSW, an RSA-3072 key pair and a host build of the kit).

The guard also runs the other way. `build_archives()` runs every `[kernel] archives` entry, so
an entry that no switch links compiles an archive the link then discards -- work with no effect,
and a plan that claims more of the kernel than it builds. `ENTRY_SWITCH` says which switch has to
be on for each entry's output to reach the link (or `None` when the entry is force-loaded
unconditionally); an entry whose switch is off is a failure.

Run: python scripts/check-archives-linked.py
"""
import re
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFCONFIG = ROOT / 'configs/enchilada_defconfig'
BOARD = ROOT / 'board.toml'
WORKFLOW = ROOT / '.github/workflows/format2.yml'

# Link input -> (kind, recipe). `recipe` is the [kernel] archives entry for `archive`, the component
# id for `component`, and the exact command a workflow step runs for `ci`.
PRODUCERS = {
    'build/corecrypto-2023/libcorecrypto_kernel_noasm.a': ('archive', 'build-corecrypto-14.py'),
    'build/corecrypto-2023/libcorecrypto_kernel_noasm-namespaced.a': ('archive', 'build-corecrypto-14.py --namespace'),
    'build/libpthread-kernel/libpthread_kernel.a': ('archive', 'build-libpthread-kernel.py'),
    'build/libpthread-kernel/source_pthread_bootstrap.o': ('archive', 'build-libpthread-kernel.py'),
    'build/mockfs-fixture/libmockfs_fixture.a': ('archive', 'build-mockfs-fixture.py'),
    'build/enchilada-gmu/libEnchiladaGmu.a': ('archive', 'build-enchilada-gmu.py'),
    'build/armdt-platform/libArmDTPlatform.a': ('component', 'ArmDTPlatform'),
    'build/armcpu/libArmCpu.a': ('component', 'ArmCpu'),
    'build/ram-block/libRamBlock.a': ('component', 'RamBlock'),
    'build/adreno740/libAdreno740.a': ('component', 'Adreno650'),
    'build/sheng-ufs/libShengUfs.a': ('component', 'ShengUfs'),
    'build/software-aes/libSoftwareAES.a': ('component', 'SoftwareAES'),
    'build/virtio-mmio-block/libVirtioMmioBlock.a': ('component', 'VirtioMmioBlock'),
    'build/verified-root-os-xnu-bundle/libVerifiedRootProbe.a': ('ci', 'python3 scripts/build-verified-root-probe.py --component os --include-systemos'),
}

# Switch -> the link inputs the baseline script demands when it is on. Line numbers are in
# scripts/build-xnu-4k-baseline.sh at the pinned framework revision.
SWITCH_ARCHIVES = {
    'CONFIG_XNU_SOURCE_CORECRYPTO14': ['build/corecrypto-2023/libcorecrypto_kernel_noasm-namespaced.a'],  # :607
    'CONFIG_XNU_SOURCE_PTHREAD': ['build/libpthread-kernel/libpthread_kernel.a',                         # :763
                                  'build/libpthread-kernel/source_pthread_bootstrap.o'],                 # :764
    'CONFIG_XNU_ARM_DT_PLATFORM': ['build/armdt-platform/libArmDTPlatform.a'],                           # :642
    'CONFIG_XNU_ARMCPU': ['build/armcpu/libArmCpu.a'],                                                   # :648
    'CONFIG_XNU_NATIVE_UFS': ['build/sheng-ufs/libShengUfs.a'],                                          # :654
    'CONFIG_XNU_NATIVE_AES': ['build/software-aes/libSoftwareAES.a'],                                    # :698
    'CONFIG_XNU_NATIVE_VIRTIO_BLOCK': ['build/native-virtio-block-verified-bundle/libVirtioMmioBlock.a'],  # :704
    'CONFIG_XNU_NATIVE_RAM_BLOCK': ['build/ram-block/libRamBlock.a'],                                    # :734
    'CONFIG_XNU_VERIFIED_ROOT_PROBE': ['build/verified-root-os-xnu-bundle/libVerifiedRootProbe.a'],      # :771
    'CONFIG_XNU_NATIVE_LEGACY_DISPLAY': ['build/native-legacy-display/libNativeLegacyDisplay.late.a'],   # :682
    'CONFIG_XNU_NATIVE_MOBILE_DISPLAY': ['build/gop-framebuffer/libGopFramebuffer.late.a'],              # :668
    'CONFIG_XNU_NATIVE_ADRENO': ['build/adreno740/libAdreno740.a'],                                      # :662
    'CONFIG_XNU_SHENG_PMGR': ['build/sheng-platform-power/libShengPlatformPower.a'],                     # :783
    'CONFIG_XNU_SOURCE_MOCKFS': ['build/mockfs-fixture/libmockfs_fixture.a'],                             # :777
    'CONFIG_XNU_BOOT_PROGRESS': ['build/boot-progress/libBootProgress.a'],                               # :790
}

# The virtio bundle has two spellings: the plain component output and the verified one the defconfig
# selects through CONFIG_XNU_NATIVE_VIRTIO_BLOCK_ARCHIVE. Only the plain one is producible here.
VIRTIO_VERIFIED = 'build/native-virtio-block-verified-bundle/libVirtioMmioBlock.a'

# Archive entry -> the switch that has to be on for its output to reach the kernel link. A `None`
# entry is consumed unconditionally (an arch archive the baseline always force-loads, or a board
# archive named by CONFIG_XNU_EXTRA_LD_ARCHIVES). An entry missing here is reported as unchecked
# rather than assumed good: PRODUCERS has to say what the recipe writes before this guard can ask
# whether anything links it.
# Entries the framework makes the build run even though nothing links their output. A
# buildable kernel component must have a component: entry (archive_plan() raises otherwise),
# so its archive is compiled and then left out of the link. Declared, not silently allowed.
BUILD_ONLY = {
    'component:RamBlock': 'archive_plan() requires a component: entry for every buildable '
                           'kernel component; CONFIG_XNU_NATIVE_RAM_BLOCK is n, so nothing links it',
}

ENTRY_SWITCH = {
    'component:ArmDTPlatform': 'CONFIG_XNU_ARM_DT_PLATFORM',
    'component:ArmCpu': 'CONFIG_XNU_ARMCPU',
    'component:RamBlock': None,
    'component:ShengUfs': 'CONFIG_XNU_NATIVE_UFS',
    'component:SoftwareAES': 'CONFIG_XNU_NATIVE_AES',
    'component:VirtioMmioBlock': 'CONFIG_XNU_NATIVE_VIRTIO_BLOCK',
    'component:VerifiedRoot': 'CONFIG_XNU_VERIFIED_ROOT_PROBE',
    'component:GopFramebuffer': 'CONFIG_XNU_NATIVE_MOBILE_DISPLAY',
    'component:Adreno650': 'CONFIG_XNU_NATIVE_ADRENO',
    'component:Adreno740': 'CONFIG_XNU_NATIVE_ADRENO',
    'build-mockfs-fixture.py': 'CONFIG_XNU_SOURCE_MOCKFS',
    'build-libpthread-kernel.py': 'CONFIG_XNU_SOURCE_PTHREAD',
    'build-corecrypto-14.py --namespace': 'CONFIG_XNU_SOURCE_CORECRYPTO14',
    # The plain corecrypto archive is force-loaded by the arch archive chain unconditionally.
    'build-corecrypto-14.py': None,
}


def parse_config():
    config = {}
    for line in DEFCONFIG.read_text(encoding='utf-8').splitlines():
        match = re.match(r'^(CONFIG_[A-Z0-9_]+)="?([^"]*)"?$', line.strip())
        if match:
            config[match.group(1)] = match.group(2)
    return config


def selected_components():
    data = tomllib.loads(BOARD.read_text(encoding='utf-8'))
    return list(data.get('components', {}).get('include', []))


def board_archives():
    data = tomllib.loads(BOARD.read_text(encoding='utf-8'))
    return list(data.get('kernel', {}).get('archives', []))


def workflow_text():
    return WORKFLOW.read_text(encoding='utf-8') if WORKFLOW.is_file() else ''


def produced_paths(entry):
    """The link inputs PRODUCERS attributes to this [kernel] archives entry."""
    if entry.startswith('component:'):
        ident = entry.split(':', 1)[1]
        return [path for path, (kind, recipe) in PRODUCERS.items() if kind == 'component' and recipe == ident]
    return [path for path, (kind, recipe) in PRODUCERS.items() if kind == 'archive' and recipe == entry]


def check_consumed(config, archives, loads, problems):
    """Every entry is built, so every entry has to be linked by something."""
    forced = {relative[len('{tree}/'):] for relative in loads}
    consumed = 0
    unchecked = []
    for entry in archives:
        paths = produced_paths(entry)
        if not paths:
            unchecked.append(entry)
            continue
        switch = ENTRY_SWITCH.get(entry)
        linked = [path for path in paths if path in forced]
        if linked:
            consumed += 1
            continue
        if switch is None:
            if entry in ENTRY_SWITCH:
                consumed += 1
                continue
            unchecked.append(entry)
            continue
        if config.get(switch) == 'y':
            consumed += 1
            continue
        if entry in BUILD_ONLY:
            continue
        problems.append(f'{entry} is a [kernel] archives entry, so build_archives() runs it, but '
                        f'{switch} is off and so is the only link input it produces '
                        f'({", ".join(paths)}): the archive is compiled and discarded')
    return consumed, unchecked


def main():
    config = parse_config()
    archives = board_archives()
    components = selected_components()
    workflow = workflow_text()

    loads = re.findall(r'-Wl,-force_load,([^\s]+)', config.get('CONFIG_XNU_EXTRA_LD_ARCHIVES', ''))
    problems = []
    consumed, unchecked = check_consumed(config, archives, loads, problems)

    def why_missing(path):
        """A one-line reason this link input has no producer, or None when it has one."""
        if path == VIRTIO_VERIFIED:
            return ('the verified bundle is a different archive: it needs build-storage-bindings.py '
                    'and the image4 ignition inputs; the plain component output is '
                    'build/virtio-mmio-block/libVirtioMmioBlock.a')
        entry = PRODUCERS.get(path)
        if entry is None:
            return 'no recipe in PRODUCERS produces it'
        kind, recipe = entry
        if kind == 'archive':
            if recipe not in archives:
                return f'{recipe} is not a [kernel] archives entry, so nothing builds it before the link'
        elif kind == 'component':
            if recipe not in components:
                return f'component {recipe} is not in [components] include'
            if f'component:{recipe}' not in archives:
                return f'component:{recipe} is not a [kernel] archives entry'
        elif kind == 'ci':
            if recipe not in workflow:
                return f'the workflow does not run: {recipe}'
        return None

    seen = set()
    for relative in loads:
        if not relative.startswith('{tree}/'):
            problems.append(f'-force_load path is not {{tree}}-relative: {relative}')
            continue
        if not relative.endswith('.a'):
            problems.append(f'-force_load target is not an archive: {relative}')
            continue
        if relative in seen:
            problems.append(f'duplicate -force_load entry: {relative}')
            continue
        seen.add(relative)
        path = relative[len('{tree}/'):]
        reason = why_missing(path)
        if reason:
            problems.append(f'{path}: force-loaded but {reason}')

    required = []
    for switch, paths in SWITCH_ARCHIVES.items():
        if config.get(switch) != 'y':
            continue
        for path in paths:
            required.append(path)
            reason = why_missing(path)
            if reason:
                problems.append(f'{path}: {switch}=y demands it, but {reason}')

    # Every *_ARCHIVE override must be a {tree}-relative archive path, must be producible, and must not
    # name anything at all while its switch is off: scripts/unixnu/kernel.py:191-193 walks the whole
    # environment after the archive plan and raises for every *_ARCHIVE value ending in .a whose file
    # does not exist, without asking whether the switch that owns it is on.
    for key in sorted(config):
        if not key.endswith('_ARCHIVE'):
            continue
        value = config[key]
        if not value.startswith('{tree}/') or not value.endswith('.a'):
            problems.append(f'{key}="{value}": not a {{tree}}-relative archive path')
            continue
        switch = key[:-len('_ARCHIVE')]
        if config.get(switch) != 'y':
            problems.append(f'{key}="{value}": {switch} is off, and every *_ARCHIVE value is '
                            'validated after the archive plan whether its switch is on or not')
            continue
        path = value[len('{tree}/'):]
        reason = why_missing(path)
        if reason:
            problems.append(f'{key}="{value}": {switch}=y, but {reason}')

    if problems:
        for problem in problems:
            print('FAIL:', problem)
        print(f'{len(problems)} link-input problem(s) in this repository')
        raise SystemExit(1)

    # A path that a switch already force-loads must not also sit in CONFIG_XNU_EXTRA_LD_ARCHIVES: the
    # kernel would link the archive twice, which is the duplicate-symbol failure the format-1 guard also
    # rejected.
    for relative in loads:
        path = relative[len('{tree}/'):]
        if path in required:
            problems.append(f'{path}: force-loaded by CONFIG_XNU_EXTRA_LD_ARCHIVES and again by its switch')

    if problems:
        for problem in problems:
            print('FAIL:', problem)
        print(f'{len(problems)} link input(s) are requested twice')
        raise SystemExit(1)

    # Two archives that are both force-loaded must not compile the same source, or every symbol in it is
    # defined twice. The board archive is board code only; the kits belong to component:Adreno650, whose
    # build-adreno650.py compiles the four AdrenoFirmware sources.
    board_recipe = ROOT / 'scripts/build-enchilada-gmu.py'
    if board_recipe.is_file():
        text = board_recipe.read_text(encoding='utf-8')
        block = text.split('SOURCES = [', 1)
        if len(block) == 2:
            block = block[1].split(']', 1)[0]
            kit_sources = re.findall(r"kits/[A-Za-z0-9_./-]+\.c", block)
            for source in kit_sources:
                problems.append(f'{board_recipe.name} compiles {source}, which component:Adreno650 also '
                                f'compiles; both archives are force-loaded, so every symbol would be defined twice')

    if problems:
        for problem in problems:
            print('FAIL:', problem)
        print(f'{len(problems)} duplicated source(s) across the force-loaded archives')
        raise SystemExit(1)

    print(f'ok: {len(loads)} force-loaded archives and {len(required)} switch-selected link inputs, '
          f'every one produced by a recipe that runs, and all {consumed} of the {len(archives)} '
          f'[kernel] archives entries that PRODUCERS can trace are consumed by a switch that is on, '
          f'a force-load, or a declared build-only entry')
    if unchecked:
        print(f'  unchecked (no PRODUCERS entry yet): {", ".join(unchecked)}')
    for entry in BUILD_ONLY:
        if entry in archives:
            print(f'  build-only {entry}: {BUILD_ONLY[entry]}')
    for relative in loads:
        print('  force_load ' + relative)
    for path in required:
        print('  switch     ' + path)


if __name__ == '__main__':
    main()
