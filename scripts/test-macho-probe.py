#!/usr/bin/env python3
"""Offline test for the Mach-O reader inside scripts/build-adreno650-accelerator.py.

It compiles a throwaway C++ translation unit to a real Mach-O arm64 object (no Darwin SDK headers
needed), then checks that the reader finds the sections and symbols the recipe needs, that dropping
__DATA,__mod_init_func zeroes exactly that section's size, and that the initializer becomes external.
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
SCRIPT = HERE / 'build-adreno650-accelerator.py'

text = SCRIPT.read_text()
prefix = text.split("plan_paths = [", 1)[0]
namespace = {'__name__': 'macho_probe', '__file__': str(SCRIPT)}
exec(compile(prefix, str(SCRIPT), 'exec'), namespace)
MachO = namespace['MachO']

SOURCE = r'''
extern int opaque(int);
static int counter;
struct Holder { Holder() { counter = opaque(7); } };
static Holder holder __attribute__((used));
extern "C" int use() { return counter; }
'''

clang = None
for candidate in ('clang++', 'clang', 'g++'):
    found = shutil.which(candidate)
    if found:
        clang = found
        break
if clang is None:
    sys.exit('skipped: no clang on PATH to produce a Mach-O object')

work = Path(os.environ.get('MACHO_PROBE_DIR') or tempfile.mkdtemp(prefix='macho-probe-'))
work.mkdir(parents=True, exist_ok=True)
source = work / 'NativeAdrenoAccelerator.cpp'
source.write_text(SOURCE)

# -target arm64-apple-ios17.0 keeps it Mach-O; -nostdinc++ avoids needing a Darwin SDK, and the
# file uses no headers anyway.
result = subprocess.run([clang, '-target', 'arm64-apple-ios17.0', '-std=c++17', '-O2',
                         '-fno-exceptions', '-fno-rtti', '-c', str(source), '-o', str(work / 'a.o')],
                        capture_output=True, text=True)
if result.returncode:
    sys.exit('skipped: this clang cannot emit Mach-O:\n' + result.stderr[-800:])

original = (work / 'a.o').read_bytes()
macho = MachO(original)
sections = sorted(macho.sections)
if ('__DATA', '__mod_init_func') not in macho.sections:
    sys.exit('no __DATA,__mod_init_func in the object; sections were %s' % (sections,))

names = [symbol for _, _, _, _, _, symbol in macho.symbols()]
initializer = next((n for n in names if n.startswith('__GLOBAL__sub_I_')), None)
if initializer is None:
    sys.exit('no __GLOBAL__sub_I_ symbol among %d symbols' % len(names))

before = macho.sections[('__DATA', '__mod_init_func')][2]
if before == 0:
    sys.exit('__DATA,__mod_init_func is already empty; the test proves nothing')
dropped = macho.drop_section('__DATA', '__mod_init_func')
after = MachO(bytes(macho.data)).sections[('__DATA', '__mod_init_func')][2]
if dropped != before or after != 0:
    sys.exit('drop_section reported %d / %d but the size reads %d' % (dropped, before, after))

local = [entry for entry in macho.symbols() if entry[5] == initializer][0]
if local[2] & 0x01:
    sys.exit('%s was already external; the test proves nothing' % initializer)
if not macho.globalize(initializer):
    sys.exit('globalize could not find %s' % initializer)
external = [entry for entry in MachO(bytes(macho.data)).symbols() if entry[5] == initializer][0]
if not external[2] & 0x01:
    sys.exit('%s is still not external after globalize' % initializer)

# Everything else in the file must be untouched: the section's size word and the one n_type byte.
field = macho.sections[('__DATA', '__mod_init_func')][0]
allowed = set(range(field, field + 8)) | {local[0] + 4}
changed = {i for i, (a, b) in enumerate(zip(original, macho.data)) if a != b}
if not changed or not changed <= allowed:
    sys.exit('unexpected bytes changed: %s' % sorted(changed - allowed))

print('PASS: MachO reader drops __DATA,__mod_init_func (%d bytes) and globalizes %s; %d sections, %d symbols'
      % (before, initializer, len(macho.sections), len(names)))
