#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
#
# The payload volume carries the kernel command line, and nothing compared that
# line with the one board.toml declares.
#
# The workflow builds two volumes from one kernel: `payload-gpu-off.img` adds
# `--kernel-arg gpu-bringup=0`, and `payload-gpu-on.img` adds nothing, so the
# second one must inherit the whole declared list.  The 2026-12-01 volumes on
# this workstation carry nine arguments board.toml no longer declares and
# `gpu-bringup=0`, which turns the Adreno driver off without a line anywhere
# saying so -- a payload flashed from them cannot reach the GPU at all, and the
# flash tool has no way to notice.
#
# Two rules, one file:
#   * the source rule reads `.github/workflows/format2.yml` and requires exactly
#     one build with `gpu-bringup=0` (the volume copied to payload-gpu-off.img)
#     and one build with no `gpu-bringup` (the volume copied to payload-gpu-on.img);
#   * the volume rule (`--image`) reads `/EFI/UniXNU/unixnu.toml` out of a FAT32
#     payload and requires every argument board.toml declares.

import argparse
import re
import struct
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / "board.toml"
WORKFLOW = ROOT / ".github" / "workflows" / "format2.yml"

TOML_PATH = "unixnu.toml"
ATTR_DIRECTORY = 0x10
ATTR_LONG_NAME = 0x0F
END_OF_DIRECTORY = 0x00
DELETED = 0xE5
LAST_LONG_ENTRY = 0x40

ARGS = re.compile(r'^\s*args\s*=\s*"(?P<value>[^"]*)"', re.M)

# Arguments the payload must carry because the GPU cannot be reached without
# them: gpu-bringup arms the driver, gpu-asid names the SMMU address space.  The
# value is part of the requirement: gpu-bringup=0 is the switch that turns the
# driver off, and a volume built for the on case that carries it is a mistake the
# name alone would not catch.
GPU_REQUIRED = {"gpu-bringup": "1", "gpu-asid": "1"}


def split_args(line):
    """name -> list of values for one command line.  A flag has value None."""
    seen = {}
    for token in line.split():
        name, sep, value = token.partition("=")
        seen.setdefault(name, []).append(value if sep else None)
    return seen


def compare(declared, actual_text, role, problems):
    """Problems for one volume's command line against board.toml's list."""
    actual = split_args(actual_text)
    for entry in declared:
        name, sep, value = entry.partition("=")
        if role == "off" and name == "gpu-bringup":
            # The off volume is the declared line with the driver turned off, and
            # the role rule below is the one that says so.
            continue
        if name not in actual:
            problems.append(f"[{role}] the volume does not carry {entry!r}")
            continue
        if sep and (actual[name][0] != value):
            problems.append(f"[{role}] the volume carries {name}={actual[name][0]!r}, board.toml declares {value!r}")
    for name, values in actual.items():
        if len(values) > 1 and name in GPU_REQUIRED:
            problems.append(f"[{role}] the volume carries {name} {len(values)} times")
    if role == "on":
        if actual.get("gpu-bringup") != ["1"]:
            problems.append(f"[{role}] payload-gpu-on.img must carry gpu-bringup=1, it carries {actual.get('gpu-bringup')}")
        if actual.get("gpu-asid") != ["1"]:
            problems.append(f"[{role}] payload-gpu-on.img must carry gpu-asid=1, it carries {actual.get('gpu-asid')}")
    else:
        if actual.get("gpu-bringup") != ["0"]:
            problems.append(f"[{role}] payload-gpu-off.img must carry gpu-bringup=0, it carries {actual.get('gpu-bringup')}")


def check_source(text, problems):
    """The two payload builds and the two copies have to agree with each other."""
    build = None
    builds = []
    off_line = None
    on_line = None
    for number, line in enumerate(text.splitlines(), 1):
        stripped = line.strip()
        if "build payload" in stripped:
            build = (number, stripped)
            builds.append(build)
        if "payload-gpu-off.img" in stripped and stripped.startswith("cp "):
            off_line = build
        if "payload-gpu-on.img" in stripped and stripped.startswith("cp "):
            on_line = build
    if off_line is None:
        problems.append("the workflow never copies a build to payload-gpu-off.img")
    else:
        if "gpu-bringup=0" not in off_line[1]:
            problems.append(f"format2.yml:{off_line[0]}: the build behind payload-gpu-off.img does not pass gpu-bringup=0")
    if on_line is None:
        problems.append("the workflow never copies a build to payload-gpu-on.img")
    else:
        if "gpu-bringup" in on_line[1]:
            problems.append(f"format2.yml:{on_line[0]}: the build behind payload-gpu-on.img names gpu-bringup itself, "
                            "so the volume no longer inherits board.toml's arguments")
    return len(builds)


def declared_args(path=BOARD):
    with open(path, "rb") as handle:
        board = tomllib.load(handle)
    return list(board["payload"]["kernel_args"])


#
# Just enough FAT32 to read one directory tree out of a payload volume.
#

def geometry(blob):
    bytes_per_sector, = struct.unpack_from("<H", blob, 11)
    sectors_per_cluster = blob[13]
    reserved, = struct.unpack_from("<H", blob, 14)
    fats, = struct.unpack_from("<B", blob, 16)
    fat_sectors, = struct.unpack_from("<I", blob, 36)
    root_cluster, = struct.unpack_from("<I", blob, 44)
    data = reserved * bytes_per_sector + fats * fat_sectors * bytes_per_sector
    return bytes_per_sector, sectors_per_cluster, fat_sectors * bytes_per_sector, root_cluster, data


def chain(blob, cluster, cluster_bytes, fat, limit=1 << 20):
    seen = 0
    while 2 <= cluster < 0x0FFFFFF8 and seen < limit:
        yield cluster
        cluster = struct.unpack_from("<I", blob, fat + cluster * 4)[0] & 0x0FFFFFFF
        seen += 1


def read_chain(blob, cluster, cluster_bytes, fat, data):
    out = bytearray()
    for index in chain(blob, cluster, cluster_bytes, fat):
        start = data + (index - 2) * cluster_bytes
        out += blob[start:start + cluster_bytes]
    return bytes(out)


def directory(raw):
    """(name, start cluster, size, is directory) for every entry in a directory."""
    long_name, entries = [], []
    for offset in range(0, len(raw) - 31, 32):
        entry = raw[offset:offset + 32]
        if entry[0] == END_OF_DIRECTORY:
            break
        if entry[0] == DELETED:
            long_name = []
            continue
        if entry[11] == ATTR_LONG_NAME:
            long_name.append((entry[0] & 0x3F, entry[1:11] + entry[14:26] + entry[28:32]))
            continue
        short = entry[0:11].decode("ascii", "replace").rstrip().lstrip(".")
        if short in ("", ".", ".."):
            long_name = []
            continue
        if long_name:
            name = "".join(part.decode("utf-16-le", "replace").split("\x00")[0]
                           for _, part in sorted(long_name))
            long_name = []
        else:
            name = short
        size, = struct.unpack_from("<I", entry, 28)
        high, = struct.unpack_from("<H", entry, 20)
        low, = struct.unpack_from("<H", entry, 26)
        entries.append((name, (high << 16) | low, size, bool(entry[11] & ATTR_DIRECTORY)))
    return entries


def volume_toml(path):
    """The unixnu.toml text inside the payload volume at path."""
    blob = path.read_bytes()
    bps, spc, fat_bytes, root_cluster, data = geometry(blob)
    cluster_bytes = spc * bps
    reserved, = struct.unpack_from("<H", blob, 14)
    fat = reserved * bps
    pending = [(root_cluster, "")]
    while pending:
        cluster, prefix = pending.pop()
        for name, start, size, is_dir in directory(read_chain(blob, cluster, cluster_bytes, fat, data)):
            here = f"{prefix}/{name}"
            if is_dir:
                if prefix.count("/") < 3:
                    pending.append((start, here))
                continue
            if name.lower() == TOML_PATH:
                body = read_chain(blob, start, cluster_bytes, fat, data)
                return body[:size].decode("utf-8", "replace")
    return None


def selftest(problems):
    declared = ["debug=0x8", "gpu-bringup=1", "gpu-asid=1"]
    good = "debug=0x8 gpu-bringup=1 gpu-asid=1 rd=ufsroot0"
    cases = [
        ("a volume with the declared line", good, "on", False),
        ("a volume that turns the driver off", "debug=0x8 gpu-bringup=0 gpu-asid=1", "on", True),
        ("a volume missing an argument", "debug=0x8 gpu-asid=1", "on", True),
        ("a volume with a different value", "debug=0x1c gpu-bringup=1 gpu-asid=1", "on", True),
        ("the off volume turned on", "debug=0x8 gpu-bringup=1 gpu-asid=1", "off", True),
        ("the off volume as built", "debug=0x8 gpu-bringup=0 gpu-asid=1", "off", False),
    ]
    for label, text, role, must_fail in cases:
        found = []
        compare(declared, text, role, found)
        if bool(found) != must_fail:
            problems.append(f"selftest: {label} gave {found!r}")
    workflow = (
        "        python unixnu build payload --kernel k --kernel-arg gpu-bringup=0\n"
        '        cp "$work/payload.img" "$work/payload-gpu-off.img"\n'
        "        python unixnu build payload --kernel k\n"
        '        cp "$work/payload.img" "$work/payload-gpu-on.img"\n'
    )
    found = []
    check_source(workflow, found)
    if found:
        problems.append(f"selftest: a correct workflow gave {found!r}")
    broken = workflow.replace("--kernel-arg gpu-bringup=0", "--kernel-arg gpu-bringup=1")
    found = []
    check_source(broken, found)
    if not found:
        problems.append("selftest: an off volume built with gpu-bringup=1 passed")


def main():
    parser = argparse.ArgumentParser(description="Compare a payload volume's command line with board.toml.")
    parser.add_argument("--image", help="a payload volume to read /EFI/UniXNU/unixnu.toml from")
    parser.add_argument("--role", choices=("on", "off"), default="on",
                        help="which volume this is: gpu-bringup must be 1 for on, 0 for off")
    parser.add_argument("--selftest", action="store_true")
    arguments = parser.parse_args()

    problems = []
    if arguments.selftest:
        selftest(problems)
        for problem in problems:
            print(f"FAIL: {problem}")
        if problems:
            return 1
        print("PASS: the volume rule rejects a line that loses or changes a declared argument, and the source rule "
              "rejects a workflow that builds the off volume with the driver on")
        return 0

    declared = declared_args()
    builds = check_source(WORKFLOW.read_text(encoding="utf-8"), problems)
    for name, value in GPU_REQUIRED.items():
        if f"{name}={value}" not in declared:
            problems.append(f"board.toml does not declare {name}={value}, so the payload has no way to carry it")
    if "gpu-bringup=1" not in declared:
        problems.append("board.toml does not declare gpu-bringup=1 for the payload the workflow builds without arguments")

    line = None
    carrying = None
    if arguments.image:
        line = volume_toml(Path(arguments.image))
        if line is None:
            problems.append(f"{arguments.image}: no {TOML_PATH} in the payload volume")
        else:
            match = ARGS.search(line)
            if match is None:
                problems.append(f"{arguments.image}: {TOML_PATH} has no args line")
            else:
                carrying = split_args(match.group("value"))
                compare(declared, match.group("value"), arguments.role, problems)

    for problem in problems:
        print(f"FAIL: {problem}")
    if problems:
        return 1
    if line is None:
        print(f"ok: format2.yml builds the off volume with gpu-bringup=0 and the on volume with no gpu-bringup of its "
              f"own, and board.toml declares all {len(declared)} arguments the on volume must inherit "
              f"(gpu-bringup=1, gpu-asid=1)")
    else:
        print(f"ok: {Path(arguments.image).name} carries all {len(declared)} arguments board.toml declares, "
              f"gpu-bringup={carrying.get('gpu-bringup')} for a {arguments.role} volume")
    return 0


if __name__ == "__main__":
    sys.exit(main())
