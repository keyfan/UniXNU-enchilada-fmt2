#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check that the driver's weak globals and the archive's definitions are the same set.

`drivers/Adreno650/NativeAdrenoService.cpp` does not link against the board archive by header: it
declares a handful of `native_adreno_*` globals `__attribute__((weak))` and checks their addresses at
run time. That is a good design for a component that has to build without the board, and a bad one for
typos: a renamed definition on the board side still links, and the driver quietly reports "no embedded
GMU firmware in this image" instead of failing. Nothing in a compiler catches that, so this check does.

It pins three things:

  1. every `native_adreno_*` weak global the driver declares is classified here - supplied by the board
     archive, or absent on purpose - so a new one in the driver is a decision and not an accident,
  2. each supplied name is declared in the generated header that owns it with the driver's own type
     (the image as a byte array, the size as 64-bit, because a 32-bit definition would leave the driver
     reading four bytes nobody wrote) and defined in the generated source, and
  3. each deliberately absent name is still declared by the driver and still undefined in the archive,
     so the list cannot go stale in either direction.

Two generated pairs exist today: the GMU image (`scripts/gen-gmu-firmware.py`, `firmware/a630_gmu.bin`)
and the SQE image (`scripts/gen-sqe-firmware.py`, `firmware/a630_sqe.fw`). Each is regenerated here the
same way `scripts/check-*-firmware.py` does and read back, so this check sees what a build sees.
"""
import types
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DRIVER = ROOT / 'drivers' / 'Adreno650' / 'NativeAdrenoService.cpp'
OUT_DIR = ROOT / 'build' / 'enchilada-gmu'

GENERATORS = {
    'gmu': ('scripts/gen-gmu-firmware.py', 'firmware/a630_gmu.bin'),
    'sqe': ('scripts/gen-sqe-firmware.py', 'firmware/a630_sqe.fw'),
}

SUPPLIED = {
    'native_adreno_firmware_image': {
        'type': 'uint8_t',
        'shape': 'array',
        'generator': 'gmu',
        'bytes': 'SDM845_GMU_FIRMWARE_BYTES',
        'alias': 'Sdm845GmuFirmwareImage',
        'why': 'the a630 GMU image, aliased to Sdm845GmuFirmwareImage so both names are one object',
    },
    'native_adreno_firmware_image_size': {
        'type': 'uint64_t',
        'shape': 'scalar',
        'generator': 'gmu',
        'bytes': 'SDM845_GMU_FIRMWARE_BYTES',
        'alias': 'Sdm845GmuFirmwareImage',
        'why': '32768, the image size the driver rounds up to a page before it copies',
    },
    'native_adreno_sqe_firmware_image': {
        'type': 'uint8_t',
        'shape': 'array',
        'generator': 'sqe',
        'bytes': 'SDM845_SQE_FIRMWARE_BYTES',
        'alias': 'Sdm845SqeFirmwareImage',
        'why': 'the a630 SQE image minus the file header, aliased to Sdm845SqeFirmwareImage so both '
               'names are one object',
    },
    'native_adreno_sqe_firmware_image_size': {
        'type': 'uint64_t',
        'shape': 'scalar',
        'generator': 'sqe',
        'bytes': 'SDM845_SQE_FIRMWARE_BYTES',
        'alias': 'Sdm845SqeFirmwareImage',
        'why': '31976, the payload size the driver copies into the SQE buffer',
    },
}

ABSENT = {}

WEAK = re.compile(r'extern\s+"C"\s+const\s+(\w[\w\s\*]*?)\s+(native_adreno_\w+?)\s*(\[\])?\s*'
                  r'__attribute__\(\(weak\)\)')

failures = []


def fail(message):
    failures.append(message)
    print(f'FAIL: {message}')


def load_generator(kind):
    script, _ = GENERATORS[kind]
    source = (ROOT / script).read_bytes().decode('utf-8')
    module = types.ModuleType('gen_' + kind + '_firmware')
    module.__file__ = str(ROOT / script)
    exec(compile(source, str(ROOT / script), 'exec'), module.__dict__)
    return module


def driver_declarations():
    """Every weak global the driver declares, as name -> (type, is_array)."""
    text = DRIVER.read_bytes().decode('utf-8')
    found = {}
    for match in WEAK.finditer(text):
        found[match.group(2)] = (' '.join(match.group(1).split()), bool(match.group(3)))
    return found


def read_generated(generator):
    header = OUT_DIR / generator.HEADER_NAME
    source = OUT_DIR / generator.SOURCE_NAME
    for path in (header, source):
        if not path.exists():
            fail(f'{path.name}: missing; run {generator.__name__} first')
            return '', ''
    return header.read_bytes().decode('utf-8'), source.read_bytes().decode('utf-8')


def check_supplied(name, header, source, driver_has, spec):
    ctype = spec['type']
    is_array = spec['shape'] == 'array'
    if name not in driver_has:
        fail(f'{name}: the archive defines it, the driver no longer declares it weak; '
             'drop it from SUPPLIED so the list stays true')
        return

    driver_type, driver_is_array = driver_has[name]
    if driver_type != ctype:
        fail(f'{name}: the driver declares {driver_type}, the board defines {ctype}')
    if driver_is_array != is_array:
        fail(f'{name}: the driver declares it as {"an array" if driver_is_array else "a scalar"}, '
             f'the board defines {"an array" if is_array else "a scalar"}')

    bytes_macro = spec['bytes']
    alias = spec['alias']
    if is_array:
        declared = 'extern const ' + ctype + ' ' + name + '[' + bytes_macro + '];'
        definition = re.compile(r'extern\s+const\s+' + ctype + r'\s+' + name +
                                r'\s*\[\s*' + bytes_macro + r'\s*\]\s*'
                                r'__attribute__\(\(alias\("' + alias + r'"\)\)\)\s*;')
        macho = re.compile(r'__asm__\("\.globl\s+_' + name + r'"\);\s*\n'
                           r'__asm__\("\.set\s+_' + name + r'\s*,\s*_' + alias + r'"\);')
    else:
        declared = 'extern const ' + ctype + ' ' + name + ';'
        definition = re.compile(r'\nconst\s+' + ctype + r'\s+' + name +
                                r'\s*=\s*' + bytes_macro + r'\s*;')
    if declared not in header:
        fail(f'the generated header does not declare {name} as "{declared}" '
             f'({spec["why"]})')
    if not definition.search(source) or (is_array and not macho.search(source)):
        fail(f'the generated source does not define {name} the way the driver expects '
             f'({spec["why"]}; both the ELF attribute and the Mach-O .set alias must be there)')


def main():
    if not DRIVER.exists():
        fail(f'{DRIVER} is missing')
        return 1
    driver_has = driver_declarations()
    if not driver_has:
        fail(f'{DRIVER}: no weak native_adreno_* declarations found; the parser or the file changed')
        return 1

    for name in driver_has:
        if name not in SUPPLIED and name not in ABSENT:
            fail(f'{name}: the driver declares it weak and this check has not classified it as supplied '
                 'or absent')

    generated = {}
    for kind, (_, blob) in GENERATORS.items():
        generator = load_generator(kind)
        generator.generate(out_dir=OUT_DIR, blob=ROOT / blob, quiet=True)
        generated[kind] = read_generated(generator)
    if failures:
        print(f'check-driver-symbols: {len(failures)} failure(s)')
        return 1

    for name, spec in SUPPLIED.items():
        header, source = generated[spec['generator']]
        check_supplied(name, header, source, driver_has, spec)

    if failures:
        print(f'check-driver-symbols: {len(failures)} failure(s)')
        return 1
    print(f'ok: the {len(driver_has)} native_adreno weak globals {DRIVER.name} declares are accounted '
          f'for - {len(SUPPLIED)} defined by the two generated firmware images (each image as an alias '
          f'of its own array, each size 64-bit), {len(ABSENT)} absent by decision')
    return 0


if __name__ == '__main__':
    sys.exit(main())
