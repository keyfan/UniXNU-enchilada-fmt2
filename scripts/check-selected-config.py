#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the configuration the kernel build actually reads against the repository.

`unixnu kernel` does not read `configs/enchilada_defconfig`.  It reads
`<out>/<board>/<os-profile>/<name>/.config`, which `unixnu defconfig` writes by
concatenating the `[kernel] config_fragments` profile files and then the device
defconfig.  That leaves two ways for the build to disagree with the repository, and
neither said anything before this check:

  * the assembled file can be older than the defconfig.  On this working copy it was
    still the format-1 copy that named sixteen archives nothing in this repository
    builds, and the kernel step would have read it without a word, because
    `scripts/build-xnu-4k-baseline.sh` appends `CONFIG_XNU_EXTRA_LD_ARCHIVES` to the
    link line without checking that the files exist;
  * a profile fragment and the device defconfig can set the same switch to different
    values.  Last one wins, silently, and the winner is always the device file - so a
    fragment that turns a feature on and a defconfig that forgets it stays on is a
    difference nobody sees in review.

So three things are checked, in the order a reader would want them:

  1. every input the board declares exists and parses with the tool's own grammar;
  2. a switch two inputs disagree about is a deliberate override and is listed in
     OVERRIDES below with its reason (a stale entry fails too, so the list stays true);
  3. the assembled `.config`, when present, is byte for byte what the current inputs
     would write - the drift guard.  `--require-config` makes its absence fatal, which
     is what the CI step after `unixnu defconfig` wants.

The merged value of each switch is also held to what this board means: archives on,
one `{tree}`-relative `.a` per force_load, every `*_ARCHIVE` string `{tree}`-relative,
and `XNU_NATIVE_ADRENO` on exactly when `component:Adreno650` is selected.  Which
recipe has to produce each archive is `scripts/check-archives-linked.py`'s question,
not this one: here the question is only what the kernel will be told.

Usage: python scripts/check-selected-config.py [--framework ../UniXNU-fmt2]
       [--soc ../UniXNU-sdm845-common] [--arch arm64] [--require-config] [--quiet]
"""
import argparse
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / 'board.toml'

# Switches a profile fragment and the device defconfig disagree about, with the reason the device
# file is the one that wins.  Each entry also pins the value the device file must end up at, so a
# change of mind here is a change of mind in this table too.
OVERRIDES = {
    'XNU_SOURCE_PTHREAD': ('n', 'arch profile turns it on; SWEET supplies pthread inside XNU and a second provider is wrong'),
    'XNU_NATIVE_AES': ('n', 'arch profile turns it on; the AES bindings belong to the A740 kit path and this board builds no AES archive'),
}

# The archive this board adds on top of the profile set, force-loaded because nothing in the kernel
# calls the board entry points yet.  check-archives-linked.py proves a recipe produces it.
BOARD_ARCHIVE = 'build/enchilada-gmu/libEnchiladaGmu.a'

UNSET = re.compile(r'#\s*CONFIG_(\w+) is not set')
SETTING = re.compile(r'CONFIG_(\w+)=(.*)')
INTEGER = re.compile(r'-?(0x[0-9a-fA-F]+|\d+)')
FORCE_LOAD = re.compile(r'^-Wl,-force_load,\{tree\}/(.+\.a)$')

failures = 0


def fail(message):
    global failures
    failures += 1
    print(f'FAIL {message}')


def parse_config(text, label):
    """The tool's grammar (`scripts/unixnu/config.py:86`), reimplemented so a bad line names its input."""
    values = {}
    for number, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        unset = UNSET.fullmatch(line)
        if unset:
            values[unset.group(1)] = False
            continue
        if not line or line.startswith('#'):
            continue
        match = SETTING.fullmatch(line)
        if not match:
            fail(f'{label}:{number}: not CONFIG_NAME=value: {line}')
            continue
        name, raw = match.groups()
        if raw == 'y':
            values[name] = True
        elif raw == 'n':
            values[name] = False
        elif raw.startswith('"') and raw.endswith('"') and len(raw) >= 2:
            values[name] = raw[1:-1]
        elif INTEGER.fullmatch(raw):
            values[name] = int(raw, 16 if raw.lstrip('-').startswith('0x') else 10)
        else:
            fail(f'{label}:{number}: value must be y, n, a number or a quoted string: {raw}')
    return values


def typed(value):
    """True/False/1 are equal in Python; a switch written y and one written 1 are not the same text."""
    return (type(value).__name__, value)


def load_board():
    try:
        import tomllib
    except ModuleNotFoundError:  # Python < 3.11
        import tomli as tomllib  # type: ignore
    return tomllib.loads(BOARD.read_text(encoding='utf-8'))


def resolve(entry, roots, device):
    """The prefixes `unixnu` resolves (`scripts/unixnu/profiles.py:87`); an unknown one is device-relative."""
    prefix, separator, relative = entry.partition(':')
    if separator and prefix in roots:
        return roots[prefix] / relative
    path = Path(entry)
    return path if path.is_absolute() else device / path


def expected_config(inputs):
    """Exactly what `cli.cmd_defconfig` writes: each input rstripped, one newline, joined by a newline."""
    return '\n'.join(text.rstrip() + '\n' for _, text in inputs)


def check_inputs(board, roots, device):
    kernel = board.get('kernel', {})
    name = kernel.get('defconfig')
    if not name or Path(str(name)).name != str(name):
        fail(f'[kernel] defconfig is {name!r}; it has to be a bare file name inside configs/')
        return None, []
    declared = list(kernel.get('config_fragments', [])) + [f'device:configs/{name}']
    inputs, paths = [], []
    for entry in declared:
        path = resolve(entry, roots, device)
        if not path.is_file():
            fail(f'configuration input missing: {entry} -> {path}')
            continue
        text = path.read_text(encoding='utf-8')
        values = parse_config(text, entry)
        inputs.append((entry, text))
        paths.append((entry, path, text, values))
    return name, paths


def check_overrides(paths):
    seen = {}
    for index, (entry, _, _, values) in enumerate(paths):
        for key, value in values.items():
            seen.setdefault(key, []).append((index, entry, value))
    merged = {}
    for _, _, _, values in paths:
        merged.update(values)
    overrides = {}
    for key, sites in seen.items():
        if len({typed(value) for _, _, value in sites}) > 1:
            overrides[key] = (sites, merged[key])
    for key, (sites, value) in sorted(overrides.items()):
        detail = ', '.join(f'{entry}={value!r}' for _, entry, value in sites)
        if key not in OVERRIDES:
            fail(f'{key} is set by more than one input and is not a deliberate override: {detail}')
            continue
        wanted, reason = OVERRIDES[key]
        # The table spells the value the way a defconfig does; parse_config turns y and n into booleans.
        expected = True if wanted == 'y' else False if wanted == 'n' else wanted
        if typed(value) != typed(expected):
            fail(f'{key} is overridden to {value!r}, the override table says {wanted!r} ({reason})')
    for key in OVERRIDES:
        if key not in overrides:
            fail(f'{key} is listed as a deliberate override but no input disagrees about it any more')
    return merged, len(overrides)


def check_meaning(board, merged):
    if merged.get('XNU_BUILD_ARCHIVES') is not True:
        fail('XNU_BUILD_ARCHIVES is off: the kernel step refuses to build without it (scripts/unixnu/kernel.py:169)')
    extra = merged.get('XNU_EXTRA_LD_ARCHIVES')
    if not isinstance(extra, str) or not extra:
        fail(f'XNU_EXTRA_LD_ARCHIVES is {extra!r}; the board archive needs a -force_load entry')
    else:
        # The baseline script interpolates the value into a quoted shell string
        # (scripts/build-xnu-4k-baseline.sh:793), so the separator is whitespace: one -Wl, token per
        # archive, and the commas inside a token are part of that token.
        entries = extra.split()
        if not all(FORCE_LOAD.match(item) for item in entries):
            fail(f'XNU_EXTRA_LD_ARCHIVES has an entry that is not -Wl,-force_load,{{tree}}/<path>.a: {extra}')
        if len(set(entries)) != len(entries):
            fail(f'XNU_EXTRA_LD_ARCHIVES repeats an archive: {extra}')
        if not any(FORCE_LOAD.match(item) and FORCE_LOAD.match(item).group(1) == BOARD_ARCHIVE for item in entries):
            fail(f'XNU_EXTRA_LD_ARCHIVES does not force-load {BOARD_ARCHIVE}: {extra}')
    for key, value in sorted(merged.items()):
        if key.startswith('XNU_') and key.endswith('_ARCHIVE') and isinstance(value, str):
            if not value.startswith('{tree}/') or not value.endswith('.a') or '..' in value:
                fail(f'{key} is {value!r}; an inactive archive path is still written as {{tree}}/<path>.a')
    selected = board.get('components', {}).get('include', [])
    adreno = merged.get('XNU_NATIVE_ADRENO') is True
    if adreno != ('Adreno650' in selected):
        fail(f'XNU_NATIVE_ADRENO is {adreno} but [components] include {"does" if "Adreno650" in selected else "does not"} name Adreno650')


def check_assembled(board, name, inputs):
    if not inputs or not name:
        return None
    out_root = Path(os.environ.get('UNIXNU_OUT', '') or str(ROOT.parent / 'UniXNU-fmt2' / 'out'))
    os_profile = board.get('board', {}).get('os_profile')
    if not os_profile:
        fail('[board] os_profile is missing, so the output directory cannot be derived')
        return None
    config_path = out_root / board['board']['name'] / os_profile / str(name).removesuffix('_defconfig') / '.config'
    return config_path


def report_config(path, inputs, require):
    expected = expected_config(inputs)
    if not path.is_file():
        if require:
            fail(f'no assembled configuration at {path}: run "unixnu defconfig <name>" first')
        else:
            print(f'note  no assembled .config at {path} yet (run "unixnu defconfig <name>")')
        return
    actual = path.read_text(encoding='utf-8')
    if actual == expected:
        print(f'ok    the assembled .config matches the declared inputs byte for byte '
              f'({len(expected.splitlines())} lines)')
        return
    want, have = expected.splitlines(), actual.splitlines()
    for number, (left, right) in enumerate(zip(want, have), 1):
        if left != right:
            fail(f'the assembled .config is stale at line {number}: inputs say {left!r}, the file says {right!r}')
            break
    else:
        fail(f'the assembled .config has {len(have)} lines, the inputs describe {len(want)} '
             f'(run "unixnu defconfig <name>" again)')
    print(f'note  {path}')


def main():
    parser = argparse.ArgumentParser(description='Hold the selected kernel configuration against the repository.')
    parser.add_argument('--framework', default=ROOT.parent / 'UniXNU-fmt2',
                        help='the UniXNU framework checkout that owns the arch profile (default: ../UniXNU-fmt2)')
    parser.add_argument('--soc', default=ROOT.parent / 'UniXNU-sdm845-common',
                        help='the SDM845 SoC layer that owns the soc profile fragment (default: ../UniXNU-sdm845-common)')
    parser.add_argument('--arch', default='arm64', help='the arch profile name (default: arm64)')
    parser.add_argument('--require-config', action='store_true',
                        help='fail when the assembled .config is absent (the CI step after unixnu defconfig)')
    parser.add_argument('--quiet', action='store_true', help='only the summary')
    args = parser.parse_args()

    framework = Path(args.framework).resolve()
    roots = {'device': ROOT, 'arch': framework / 'profiles' / 'arch' / args.arch, 'soc': Path(args.soc).resolve()}
    if not (roots['arch'] / 'profile.toml').is_file():
        print(f'note  no arch profile at {roots["arch"]}: pass --framework (the fragments live in the framework)')

    board = load_board()
    name, paths = check_inputs(board, roots, ROOT)
    merged, overridden = check_overrides(paths)
    if merged:
        check_meaning(board, merged)
    config_path = check_assembled(board, name, paths)
    if config_path is not None:
        report_config(config_path, [(entry, text) for entry, _, text, _ in paths], args.require_config)

    if not args.quiet and merged:
        on = sum(1 for value in merged.values() if value is True)
        print(f'      {len(paths)} inputs, {len(merged)} switches, {on} on, {overridden} deliberate overrides')
    if failures:
        print(f'{failures} configuration problem(s)')
        return 1
    print(f'ok: the {len(paths)} inputs this board declares resolve and parse, {len(merged)} switches merge '
          f'with {overridden} deliberate overrides, and nothing silently disagrees')
    return 0


if __name__ == '__main__':
    sys.exit(main())