#!/usr/bin/env python3
"""Hold the board's prelink kernel path to the artifact the baseline build leaves behind.

`unixnu build kernel` runs `kernel.build()` and then `kernel.prelink()`, and prelink
reads `[kernel.prelink].kernel` from `board.toml`.  The XNU recipe builds one machine
configuration and names its output after that machine; if the board names a different
one, prelink fails with "not found; run unixnu build kernel first" after a build that
had just succeeded, which is the most misleading message the tree can produce.

The board was migrated from a format-1 tree whose kernel was
DEVELOPMENT_ARM64_SWEET/mach.development.sweet, while
scripts/build-xnu-4k-baseline.sh builds MACHINE_CONFIGS=BCM2837 under
OBJROOT=build/xnu/ios-obj.  This checker reads both files and refuses to let them
disagree again.

It also holds the workflow's kernel job to what prelink needs: `unixnu build kernel`
always calls prelink, and prelink needs a kernelcache (`[kernel.prelink].kernelcache`,
or an `[ipsw]` to take one from).  This repository carries neither, so the job must
pass `--skip-prelink` and stage the native Mach-O; if a kernelcache source ever
appears, the flag must come off.

It also holds the job's artifact upload to the framework checkout: `unixnu build
kernel` writes `out/<os>/<config>/<device>/kernel/kernel.macho` under the framework
checkout, so a `device/out/**` path names a directory no step ever creates -- the
upload then reports "No files were found" after a successful multi-hour build.
"""
import argparse
import re
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / 'board.toml'
WORKFLOW = ROOT / '.github/workflows/format2.yml'

OUT_DIR = re.compile(r"out\s*=\s*Path\('build/xnu/ios-obj/DEVELOPMENT_ARM64_([A-Za-z0-9_]+)'\)")
MACHINE = re.compile(r'MACHINE_CONFIGS=([A-Za-z0-9_]+)')
UNLINK = re.compile(r"\(\s*out\s*/\s*'mach\.development\.([a-z0-9_]+)\.unstripped'\s*\)\.unlink")
KERNEL_STEP = re.compile(r'- name: Build the kernel\n((?:[ \t]+[^\n]*\n)+)')
UPLOAD_STEP = re.compile(r'- name: Upload the kernel\n((?:[ \t]+[^\n]*\n)+)')


def upload_paths(block):
    """The entries of a YAML `path: |` block, in order."""
    lines = block.splitlines()
    for index, line in enumerate(lines):
        match = re.match(r'^(\s*)path:\s*\|?\s*$', line)
        if not match:
            continue
        indent = len(match.group(1))
        entries = []
        for following in lines[index + 1:]:
            if not following.strip():
                continue
            deeper = len(following) - len(following.lstrip())
            if deeper <= indent:
                break
            entries.append(following.strip())
        return entries
    return []


def check_upload(workflow, problems):
    """The kernel image is written under the framework checkout, never under device/."""
    if workflow is None:
        return
    step = UPLOAD_STEP.search(workflow)
    if step is None:
        problems.append('format2.yml: no "Upload the kernel" step carries the built Mach-O')
        return
    entries = upload_paths(step.group(1))
    if not entries:
        problems.append('format2.yml: the Upload the kernel step names no path')
        return
    for entry in entries:
        if not entry.startswith('UniXNU-fmt2/out/'):
            problems.append(f'format2.yml: the kernel artifact path {entry} is not under the '
                            'framework checkout (unixnu writes out/ there; device/out never exists)')
    if not any(entry.endswith('kernel/kernel.macho') for entry in entries):
        problems.append('format2.yml: the Upload the kernel step does not name kernel/kernel.macho')


def kernelcache_source(board):
    """Where prelink would take its kernelcache, or None when it cannot run here."""
    prelink = board.get('kernel', {}).get('prelink', {})
    if prelink.get('kernelcache'):
        return 'board.toml [kernel.prelink].kernelcache'
    if board.get('ipsw', {}).get('url'):
        return 'board.toml [ipsw].url'
    return None


def baseline_path(framework):
    """The recipe lives in the framework repo; the assembled tree merges it into scripts/."""
    for candidate in (ROOT / 'scripts/build-xnu-4k-baseline.sh',
                      Path(framework) / 'scripts/build-xnu-4k-baseline.sh'):
        if candidate.is_file():
            return candidate
    return None


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--framework', default=str(ROOT.parent / 'UniXNU-fmt2'))
    args = parser.parse_args()
    problems = []
    baseline = baseline_path(args.framework)
    if baseline is None:
        print(f'FAIL: build-xnu-4k-baseline.sh not found in scripts/ or {args.framework}/scripts')
        return 1
    text = baseline.read_text(encoding='utf-8')
    dirs = OUT_DIR.findall(text)
    machines = MACHINE.findall(text)
    unlinks = UNLINK.findall(text)
    if not dirs:
        problems.append('build-xnu-4k-baseline.sh: no out = Path(...DEVELOPMENT_ARM64_...) line')
    if not machines:
        problems.append('build-xnu-4k-baseline.sh: no MACHINE_CONFIGS=... argument')
    if not unlinks:
        problems.append('build-xnu-4k-baseline.sh: no mach.development.<machine>.unstripped unlink line')
    machine = machines[0] if machines else None
    out_dir = dirs[0] if dirs else None
    if machine and out_dir and machine != out_dir:
        problems.append(f'build-xnu-4k-baseline.sh: builds MACHINE_CONFIGS={machine} '
                        f'but writes DEVELOPMENT_ARM64_{out_dir}')
    if machine and unlinks and unlinks[0] != machine.lower():
        problems.append(f'build-xnu-4k-baseline.sh: builds {machine} but names the artifact '
                        f'mach.development.{unlinks[0]}.unstripped')

    board = tomllib.loads(BOARD.read_text(encoding='utf-8'))
    prelink = board.get('kernel', {}).get('prelink', {})
    value = prelink.get('kernel')
    if not isinstance(value, str) or not value:
        problems.append('board.toml: [kernel.prelink] kernel is missing')
    else:
        path = Path(value)
        if path.is_absolute() or '..' in path.parts:
            problems.append(f'board.toml: prelink kernel {value} is not tree-relative')
        if machine:
            expected_dir = Path('build/xnu/ios-obj') / f'DEVELOPMENT_ARM64_{machine}'
            expected_name = f'mach.development.{machine.lower()}.unstripped'
            if path.parent != expected_dir:
                problems.append(f'board.toml: prelink kernel lives in {path.parent}, '
                                f'the baseline writes {expected_dir}')
            if path.name != expected_name:
                problems.append(f'board.toml: prelink kernel is named {path.name}, '
                                f'the baseline leaves {expected_name}')
        for token in ('SWEET', 'sweet'):
            if token in value:
                problems.append(f'board.toml: prelink kernel still names the format-1 '
                                f'machine {token}')

    workflow = WORKFLOW.read_text(encoding='utf-8') if WORKFLOW.is_file() else None
    step = KERNEL_STEP.search(workflow) if workflow else None
    source = kernelcache_source(board)
    if workflow is None:
        problems.append(f'{WORKFLOW}: the kernel job is missing')
    elif step is None:
        problems.append('format2.yml: no "Build the kernel" step runs unixnu inside the device tree')
    else:
        block = step.group(1)
        runs = re.findall(r'^\s+run: (.+)$', block, re.M)
        command = runs[-1].strip() if runs else ''
        if 'unixnu build kernel' not in command:
            problems.append(f'format2.yml: the kernel step runs "{command}", not unixnu build kernel')
        if source is None and '--skip-prelink' not in command:
            problems.append('format2.yml: the kernel step runs prelink, but this repository has '
                            'no kernelcache (no [kernel.prelink].kernelcache and no [ipsw].url), '
                            'so it must pass --skip-prelink')
        if source is not None and '--skip-prelink' in command:
            problems.append(f'format2.yml: the kernel step skips prelink although {source} '
                            'supplies a kernelcache')
    check_upload(workflow, problems)

    if problems:
        for problem in problems:
            print(f'FAIL: {problem}')
        return 1
    print(f'ok: board.toml\'s prelink kernel is the artifact the baseline leaves behind '
          f'({value}), the script builds and names the same machine '
          f'(MACHINE_CONFIGS={machine}), no other machine\'s name appears in the path, '
          f'the kernel artifact is uploaded from the framework checkout where unixnu writes '
          f'out/, and the kernel job {"skips prelink because no kernelcache is in the tree" if source is None else "runs prelink because " + source + " supplies one"}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
