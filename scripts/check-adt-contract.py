#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the payload's device tree to the numbers this board declares.

DarwinBoot hands XNU an Apple device tree (`Payloads/kernel.adt`), not an FDT:
a node is `u32 property count, u32 child count`, then that many
`(char key[32], u32 length, value padded to four)` properties, then that many
child nodes back to back, each carrying its own name as the `name` property
(scripts/unixnu/devicetree.py:388-404 builds it that way, and the shape is
readable in work/UniXNU-enchilada/scripts/make-enchilada-adt.py:39-45).

Nothing used to read the bytes that reach the kernel.  The two properties the
early `_arm_init` path cannot survive without are `chosen`'s `dram-base` and
`dram-size`: `arm_vm_init` maps DRAM from them, and `board.toml`'s
`payload.dram_size` is a second, independent statement of the same number.
That number has already been wrong once -- the DTS and board.toml both claimed
0x1fc8a0000, 133 MiB more than the live FDT's two banks fold to (round 33) --
so this check compares the ADT the payload actually carries against
`payload.dram_size` rather than trusting either to agree with the other.

`tests/data/enchilada.adt` is that payload's blob, byte for byte (13,344 B,
sha256 861d41498cef4ca975f0a1eaea8cd0b0f303fef49d29366469c88f7e45d1c035, read out
of artifacts/payload-gpu-off.img's `EFI/UNIXNU/Payloads/kernel.adt`).  It is a
fixture, not a generated file: refreshing it means re-reading the volume, and
this check exists so that refresh cannot go unnoticed.

Usage: python scripts/check-adt-contract.py [--adt tests/data/enchilada.adt]
"""

from __future__ import annotations

import argparse
import struct
import tomllib
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / 'board.toml'
DEFAULT_ADT = ROOT / 'tests' / 'data' / 'enchilada.adt'

# The architected timer, and the CPU affinities, are the same numbers
# scripts/check-cpus.py holds /cpus to; the ADT must agree with them.
TIMEBASE = 19_200_000
AFFINITIES = tuple(index << 8 for index in range(8))
ROOT_PROPERTIES = ('name', 'compatible', '#address-cells', '#size-cells', 'model', 'target-type')
ROOT_CHILDREN = ('arm-io', 'chosen', 'cpus', 'defaults', 'options', 'product', 'psci')
CHOSEN = ('dram-base', 'dram-size', 'nvram-bank-size', 'nvram-bank-count',
          'nvram-current-bank', 'nvram-proxy-data', 'random-seed',
          'darwinboot-memory-size', 'root-matching')
CHOSEN_CHILDREN = ('manifest-properties', 'memory-map')
CPUS = ('compatible', 'device_type', 'reg', 'state', 'timebase-frequency')


class Node:
    __slots__ = ('name', 'properties', 'children')

    def __init__(self, name, properties, children):
        self.name = name
        self.properties = properties
        self.children = children

    def child(self, name):
        for node in self.children:
            if node.name == name:
                return node
        return None

    def u32(self, key):
        return struct.unpack('<I', self.properties[key])[0]

    def u64(self, key):
        return struct.unpack('<Q', self.properties[key])[0]

    def text(self, key):
        return self.properties[key].split(b'\0')[0].decode('latin-1')


def parse_node(blob, at):
    count, children = struct.unpack_from('<II', blob, at)
    at += 8
    properties = {}
    for _ in range(count):
        key, size = struct.unpack_from('<32sI', blob, at)
        at += 36
        properties[key.split(b'\0')[0].decode('latin-1')] = blob[at:at + size]
        at += size + (-size % 4)
    kids = []
    for _ in range(children):
        kid, at = parse_node(blob, at)
        kids.append(kid)
    name = properties.get('name', b'?').split(b'\0')[0].decode('latin-1')
    return Node(name, properties, kids), at


def parse(blob):
    node, at = parse_node(blob, 0)
    if at != len(blob):
        raise ValueError(f'the tree ends at byte {at}, the blob is {len(blob)} bytes')
    return node


def check_root(tree, problems):
    for key in ROOT_PROPERTIES:
        if key not in tree.properties:
            problems.append(f'root: the {key} property is missing')
    if tree.properties.get('name', b'').split(b'\0')[0] != b'device-tree':
        problems.append("root: name is not 'device-tree'")
    if tree.properties.get('compatible', b'').split(b'\0')[0] != b'J120AP':
        problems.append("root: compatible is not the J120AP this board presents")
    if 'model' in tree.properties and b'iPad' not in tree.properties['model']:
        problems.append(f"root: model is {tree.text('model')!r}, not an iPad model name")
    for key in ('#address-cells', '#size-cells'):
        if key in tree.properties and tree.u32(key) != 2:
            problems.append(f'root: {key} is {tree.u32(key)}, XNU maps cell pairs as two')
    # `pram` is optional: pe_init.c's check_for_panic_log() returns without it and the
    # kernel boots, so an ADT generated before panic_log existed is not a contract
    # violation.  When it is there, the range has to be the pair pe_init.c expects, and
    # the length has to be in /chosen -- the two halves are useless apart.
    names = tuple(sorted(child.name for child in tree.children if child.name != 'pram'))
    if names != ROOT_CHILDREN:
        problems.append(f'root: children are {names}, expected {ROOT_CHILDREN}')
    pram = tree.child('pram')
    if pram is not None:
        reg = pram.properties.get('reg')
        if reg is None or len(reg) != 16:
            problems.append(f'pram: reg is {0 if reg is None else len(reg)} bytes, pe_init.c reads two 64-bit cells')
        elif 'embedded-panic-log-size' not in chosen.properties:
            problems.append('pram: the node is there but /chosen has no embedded-panic-log-size, '
                            'so pe_init.c never looks at it')


def check_chosen(tree, dram_size, problems):
    chosen = tree.child('chosen')
    if chosen is None:
        problems.append('root: there is no chosen node, and arm_init panics without it')
        return
    for key in CHOSEN:
        if key not in chosen.properties:
            problems.append(f'chosen: the {key} property is missing')
    if 'dram-base' in chosen.properties and chosen.u64('dram-base') != 0x80000000:
        problems.append(f'chosen: dram-base is {chosen.u64("dram-base"):#x}, the live FDT starts DRAM at 0x80000000')
    if 'dram-size' in chosen.properties:
        got = chosen.u64('dram-size')
        if got != dram_size:
            problems.append(f'chosen: dram-size is {got:#x}, board.toml payload.dram_size is {dram_size:#x}')
    proxy = chosen.properties.get('nvram-proxy-data', b'')
    if proxy and len(proxy) != 8192:
        problems.append(f'chosen: nvram-proxy-data is {len(proxy)} bytes, the CHRP bank is 8192')
    names = tuple(sorted(child.name for child in chosen.children))
    if names != CHOSEN_CHILDREN:
        problems.append(f'chosen: children are {names}, expected {CHOSEN_CHILDREN}')
    if 'darwinboot-memory-size' in chosen.properties:
        owned = chosen.u64('darwinboot-memory-size')
        if not 256 << 20 <= owned <= 8 << 30:
            problems.append(f'chosen: darwinboot-memory-size is {owned:#x}, outside the 256 MiB..8 GiB '
                            f'make-enchilada-adt.py:126 accepts')


def check_cpus(tree, problems):
    cpus = tree.child('cpus')
    if cpus is None:
        problems.append('root: there is no cpus node')
        return 0
    names = tuple(child.name for child in cpus.children)
    expected = tuple(f'cpu{index}' for index in range(8))
    if names != expected:
        problems.append(f'cpus: children are {names}, expected {expected}')
    for index, child in enumerate(cpus.children):
        for key in CPUS:
            if key not in child.properties:
                problems.append(f'cpus/{child.name}: the {key} property is missing')
        if 'reg' in child.properties and child.u32('reg') != AFFINITIES[index]:
            problems.append(f'cpus/{child.name}: reg is {child.u32("reg"):#x}, the MPIDR affinity is {AFFINITIES[index]:#x}')
        if 'timebase-frequency' in child.properties and child.u32('timebase-frequency') != TIMEBASE:
            problems.append(f'cpus/{child.name}: timebase-frequency is {child.u32("timebase-frequency")}, the timer runs at {TIMEBASE}')
        if 'state' in child.properties:
            want = 'running' if index == 0 else 'waiting'
            if child.text('state') != want:
                problems.append(f'cpus/{child.name}: state is {child.text("state")!r}, expected {want!r}')
        if 'compatible' in child.properties and child.text('compatible') != 'arm,armv8':
            problems.append(f'cpus/{child.name}: compatible is {child.text("compatible")!r}')
    return len(cpus.children)


def check_psci(tree, problems):
    psci = tree.child('psci')
    if psci is None:
        return
    if psci.properties.get('compatible', b'').split(b'\0')[0] != b'arm,psci-1.0':
        problems.append('psci: compatible is not arm,psci-1.0')
    if 'method' not in psci.properties or not psci.properties['method'].split(b'\0')[0]:
        problems.append('psci: method is missing, so XNU has no way to call in')


def check_defaults(tree, problems):
    defaults = tree.child('defaults')
    if defaults is None:
        problems.append('root: there is no defaults node')
        return
    if 'kern.maxvnodes' not in defaults.properties:
        problems.append('defaults: kern.maxvnodes is missing, so the kernel keeps the built-in 1024')


def check_arm_io(tree, problems):
    """`arm-io` is the node XNU's platform glue walks to find the bus."""
    arm_io = tree.child('arm-io')
    if arm_io is None:
        problems.append('root: there is no arm-io node')
        return
    if arm_io.text('device_type') != 'arm-io':
        problems.append(f'arm-io: device_type is {arm_io.text("device_type")!r}, not "arm-io"')
    for key in ('#address-cells', '#size-cells'):
        if key not in arm_io.properties:
            problems.append(f'arm-io: the {key} property is missing')
        elif arm_io.u32(key) != 2:
            problems.append(f'arm-io: {key} is {arm_io.u32(key)}, and every cell in this tree is 64-bit')
    if 'ranges' not in arm_io.properties:
        problems.append('arm-io: ranges is missing, so nothing maps the child bus space')


def check_product(tree, problems):
    """The product identity the kernel's platform expert reports."""
    product = tree.child('product')
    if product is None:
        problems.append('root: there is no product node')
        return
    for key in ('product-name', 'product-id'):
        if key not in product.properties or not product.properties[key].split(b'\0')[0]:
            problems.append(f'product: {key} is missing or empty')
    if product.text('artwork-device-idiom') != 'pad':
        problems.append(f'product: artwork-device-idiom is {product.text("artwork-device-idiom")!r}, and this handset is a pad')


def check_options(tree, problems):
    """`options` is present and deliberately empty; a value here would override the build."""
    options = tree.child('options')
    if options is None:
        problems.append('root: there is no options node')
        return
    if options.children:
        problems.append(f'options: it carries {len(options.children)} children, and this board overrides nothing through it')
    extra = [key for key in options.properties if key != 'name']
    if extra:
        problems.append(f'options: it carries {extra}, and this board overrides nothing through it')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--adt', type=Path, default=DEFAULT_ADT)
    args = parser.parse_args()

    board = tomllib.loads(BOARD.read_text(encoding='utf-8'))
    dram_size = int(str(board['payload']['dram_size']), 0)

    problems = []
    if not args.adt.is_file():
        print(f'FAIL: {args.adt} does not exist')
        return 1
    try:
        tree = parse(args.adt.read_bytes())
    except (struct.error, ValueError) as error:
        print(f'FAIL: {args.adt} is not an Apple device tree: {error}')
        return 1

    check_root(tree, problems)
    check_chosen(tree, dram_size, problems)
    count = check_cpus(tree, problems)
    check_psci(tree, problems)
    check_defaults(tree, problems)
    check_arm_io(tree, problems)
    check_product(tree, problems)
    check_options(tree, problems)

    if problems:
        for problem in problems:
            print(f'FAIL: {problem}')
        return 1
    print(f'ok: {args.adt.name} is an Apple device tree ({len(args.adt.read_bytes())} bytes) whose root '
          f'carries the {len(ROOT_PROPERTIES)} properties and {len(ROOT_CHILDREN)} children XNU walks, whose chosen node maps '
          f'0x80000000 + {dram_size:#x} -- the same fold board.toml payload.dram_size declares -- '
          f'whose arm-io node declares the two-cell bus geometry, whose product node names the pad, '
          f'and whose {count} cpu nodes carry the MPIDR affinities, the {TIMEBASE} Hz timebase and '
          f'the running/waiting states the kernel reads')
    return 0


if __name__ == '__main__':
    sys.exit(main())
