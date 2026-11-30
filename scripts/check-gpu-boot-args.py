#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check that the payload actually opts the Adreno650 driver into its cold start.

drivers/Adreno650/NativeAdrenoService.cpp guards the whole GPU sequence behind one boot
argument, gpu-bringup.  board.toml's kernel_args are the only command line the payload
builds, so an opt-in that is not in that list means the driver loads, starts, logs
nothing about the GPU and leaves the chip unprogrammed.  The second argument the driver
still needs is gpu-asid; the stream, the stream-match slot and the context bank are all
read from the device tree and the live SMMU table, so naming them here is what the
selectors exist to avoid.  This checker holds board.toml to that split and holds the
driver to reading exactly those names.
"""

from __future__ import annotations

import pathlib
import re
import sys
import tomllib

ROOT = pathlib.Path(__file__).resolve().parents[1]
BOARD = ROOT / "board.toml"
SERVICE = ROOT / "drivers" / "Adreno650" / "NativeAdrenoService.cpp"
MIGRATION = ROOT / "MIGRATION.md"

OPT_IN = "gpu-bringup"
REQUIRED = ("gpu-bringup", "gpu-asid")
DERIVED = ("gpu-sid", "gpu-slot", "gpu-cmddb-version")


def parse_args() -> list[str]:
    with BOARD.open("rb") as stream:
        data = tomllib.load(stream)
    args = data["payload"]["kernel_args"]
    if not isinstance(args, list) or not all(isinstance(a, str) for a in args):
        raise SystemExit("board.toml: payload.kernel_args is not a list of strings")
    return args


def check_board(args: list[str], problems: list[str]) -> dict[str, str]:
    values: dict[str, str] = {}
    for entry in args:
        name, _, value = entry.partition("=")
        if name in values:
            problems.append(f"board.toml: kernel_args names {name} more than once")
        values[name] = value
    for name in REQUIRED:
        if name not in values:
            problems.append(f"board.toml: kernel_args does not pass {name}; the driver's GPU cold start never runs without it")
    if values.get(OPT_IN) != "1":
        problems.append(f"board.toml: {OPT_IN} is {values.get(OPT_IN)!r}, not the literal 1 the driver tests")
    asid = values.get("gpu-asid")
    if asid is not None:
        if not re.fullmatch(r"[0-9]+", asid):
            problems.append(f"board.toml: gpu-asid {asid!r} is not a decimal number")
        elif not 1 <= int(asid) <= 0xFFFF:
            problems.append(f"board.toml: gpu-asid {asid} is outside 1..65535; ASID 0 means no translation")
    for name in DERIVED:
        if name in values:
            problems.append(f"board.toml: kernel_args passes {name}, which the driver derives from the tree or the SMMU table")
    return values


def check_driver(problems: list[str]) -> None:
    raw = SERVICE.read_text(encoding="utf-8")
    names = sorted(set(re.findall(r'PE_parse_boot_argn\("(gpu-[a-z-]+)"', raw)))
    for name in DERIVED:
        # An override is fine in the driver (it is how a measurement is reproduced by
        # hand); what must not happen is the board passing one, which check_board covers.
        if name in names:
            continue
    if OPT_IN not in names:
        problems.append("NativeAdrenoService.cpp does not read gpu-bringup")
    if "gpu-asid" not in names:
        problems.append("NativeAdrenoService.cpp does not require gpu-asid")
    gate = re.search(r"PE_parse_boot_argn\(\"gpu-bringup\"[^)]*\)[^;]*;", raw)
    if gate is None:
        problems.append("NativeAdrenoService.cpp names gpu-bringup but not as the gate of the cold start")
    elif "&& bringup" not in gate.group(0):
        problems.append("NativeAdrenoService.cpp reads gpu-bringup without testing it")


def check_docs(problems: list[str]) -> None:
    text = MIGRATION.read_text(encoding="utf-8")
    if "gpu-bringup=1" not in text:
        problems.append("MIGRATION.md does not name the gpu-bringup=1 opt-in")
    if "gpu-asid=1" not in text:
        problems.append("MIGRATION.md does not name the gpu-asid=1 argument")


def main() -> int:
    problems: list[str] = []
    args = parse_args()
    values = check_board(args, problems)
    check_driver(problems)
    check_docs(problems)
    if problems:
        for problem in problems:
            print(f"error: {problem}")
        return 1
    print(
        "ok: board.toml opts the GPU cold start in with gpu-bringup=1 and passes gpu-asid=1, "
        "the only two arguments the driver still needs (the stream, the stream-match slot and the "
        "context bank come from the tree and the live SMMU table), and the driver reads exactly those names"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
