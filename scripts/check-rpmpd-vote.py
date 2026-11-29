#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the first RPMh voter to the tree that describes the corners.

`package/Sdm845Rpmpd.c` carries two tables that a device tree already states:
the ten RPMH regulator levels (`rpmhpd_opp_table`, `opp-level` per label) and the
four MDP operating points (`mdp_opp_table`, `opp-hz` plus the `required-opps`
label).  A copy of a table is only worth having if it cannot drift, so this check
compares them cell by cell in both directions, and then holds the request shape
the kernel driver uses:

    drivers/pmdomain/qcom/rpmhpd.c, rpmhpd_send_corner()
    struct tcs_cmd cmd = { .addr = pd->addr, .data = corner };
    if (sync) rpmh_write(...); else rpmh_write_async(...);
    rpmhpd_aggregate_corner(): sync = active_corner > pd->active_corner

`pd->addr` comes from `cmd_db_read_addr("cx.lvl")`, a firmware table the device
tree does not carry, so the module must take it as a parameter and must not hold
an address of its own.

Usage:  python scripts/check-rpmpd-vote.py [--soc <path>] [--quiet]
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
SOC = ROOT.parent / "UniXNU-sdm845-common"
DTSI = SOC / "dts" / "sdm845.dtsi"
MODULE = ROOT / "package" / "Sdm845Rpmpd.c"
HEADER = ROOT / "package" / "Sdm845Rpmpd.h"

# (level, name the driver gives it, label the tree gives it).  Retention is the
# odd one out: the binding says RPMH_REGULATOR_LEVEL_RETENTION, the tree calls the
# node `rpmhpd_opp_ret`.
CORNERS = (
    (16, "retention", "ret"),
    (48, "min_svs", "min_svs"),
    (64, "low_svs", "low_svs"),
    (128, "svs", "svs"),
    (192, "svs_l1", "svs_l1"),
    (256, "nom", "nom"),
    (320, "nom_l1", "nom_l1"),
    (336, "nom_l2", "nom_l2"),
    (384, "turbo", "turbo"),
    (416, "turbo_l1", "turbo_l1"),
)

MDP = (
    (19200000, 48),
    (171428571, 64),
    (344000000, 192),
    (430000000, 256),
)

RESOURCE_ID = "cx.lvl"

COMMENT_LINE = re.compile(r"//[^\n]*")
COMMENT_BLOCK = re.compile(r"/\*.*?\*/", re.S)
DEFINE = re.compile(r"#define\s+(SDM845_RPMHPD_CORNER_\w+)\s+(\d+)u")
MODULE_CORNER = re.compile(r'\{\s*(SDM845_RPMHPD_CORNER_\w+)\s*,\s*"([a-z0-9_]+)"\s*\}')
MODULE_RATE = re.compile(r"\{\s*(\d+)u\s*,\s*(SDM845_RPMHPD_CORNER_\w+)\s*\}")
TREE_LEVEL = re.compile(r"(rpmhpd_opp_\w+):\s*\w+\s*\{\s*opp-level\s*=\s*<(\d+)>\s*;\s*\}")
TREE_MDP = re.compile(
    r"opp-(\d+)\s*\{\s*opp-hz\s*=\s*/bits/\s*64\s*<(\d+)>\s*;\s*"
    r"required-opps\s*=\s*<&(rpmhpd_opp_\w+)>\s*;\s*\}"
)


def mask_comments(text: str) -> str:
    """Blank comment bodies while keeping every offset in place."""
    masked = COMMENT_BLOCK.sub(lambda match: " " * (match.end() - match.start()), text)
    return COMMENT_LINE.sub(lambda match: " " * (match.end() - match.start()), masked)


def fail(problems: list[str], message: str) -> None:
    problems.append(message)


def check_corners(text: str, header: str, problems: list[str]) -> dict[str, int]:
    """The module's ten pairs against the tree's ten, and the header's values."""
    defined = {name: int(value) for name, value in DEFINE.findall(header)
               if not name.endswith("_COUNT")}
    wanted = {f"SDM845_RPMHPD_CORNER_{name.upper()}": level for level, name, _ in CORNERS}
    if defined != wanted:
        missing = sorted(set(wanted) - set(defined))
        extra = sorted(set(defined) - set(wanted))
        for name in missing:
            fail(problems, f"package/Sdm845Rpmpd.h does not define {name} "
                            f"(the binding gives it {wanted[name]})")
        for name in extra:
            fail(problems, f"package/Sdm845Rpmpd.h defines {name} = {defined[name]}, "
                            f"which is not one of the ten RPMH levels")
    for name, level in wanted.items():
        if name in defined and defined[name] != level:
            fail(problems, f"package/Sdm845Rpmpd.h gives {name} = {defined[name]}, "
                            f"the binding gives it {level}")

    pairs = MODULE_CORNER.findall(text)
    if len(pairs) != len(CORNERS):
        fail(problems, f"package/Sdm845Rpmpd.c lists {len(pairs)} corner(s), "
                        f"the binding has {len(CORNERS)}")
    for index, (macro, name) in enumerate(pairs):
        if index >= len(CORNERS):
            fail(problems, f"package/Sdm845Rpmpd.c has an extra corner {macro} {name}")
            continue
        level, wanted_name, _ = CORNERS[index]
        value = defined.get(macro)
        if value is None:
            fail(problems, f"package/Sdm845Rpmpd.c uses {macro}, "
                            f"which package/Sdm845Rpmpd.h does not define")
        elif value != level:
            fail(problems, f"package/Sdm845Rpmpd.c corner {index} is {name} = {value}, "
                            f"the binding gives {name} {level}")
        if name != wanted_name:
            fail(problems, f"package/Sdm845Rpmpd.c corner {index} is named {name}, "
                            f"the binding calls {level} {wanted_name}")

    return defined


def tree_tables(text: str, problems: list[str]) -> tuple[dict[str, int], list[tuple[int, str]]]:
    """Read the tree's corner table and its MDP rows."""
    masked = mask_comments(text)
    levels: dict[str, int] = {}
    for label, value in TREE_LEVEL.findall(masked):
        if label in levels:
            fail(problems, f"dts/sdm845.dtsi declares {label} twice")
        levels[label] = int(value)
    if len(levels) != len(CORNERS):
        fail(problems, f"dts/sdm845.dtsi declares {len(levels)} rpmhpd corner(s), "
                        f"the binding has {len(CORNERS)}")
    for level, name, label_name in CORNERS:
        label = f"rpmhpd_opp_{label_name}"
        if label not in levels:
            fail(problems, f"dts/sdm845.dtsi declares no {label}")
        elif levels[label] != level:
            fail(problems, f"dts/sdm845.dtsi gives {label} opp-level {levels[label]}, "
                            f"the binding gives it {level}")

    # Only the MDP's table: the DSI controller has its own, five-row table in the
    # same node, and a regex over the whole file reads both.
    start = masked.find("mdp_opp_table: opp-table-mdp {")
    if start < 0:
        fail(problems, "dts/sdm845.dtsi declares no mdp_opp_table")
        return levels, []
    depth = 0
    end = start
    for position in range(masked.find("{", start), len(masked)):
        if masked[position] == "{":
            depth += 1
        elif masked[position] == "}":
            depth -= 1
            if depth == 0:
                end = position + 1
                break
    rows = TREE_MDP.findall(masked[start:end])
    if len(rows) != len(MDP):
        fail(problems, f"dts/sdm845.dtsi's mdp_opp_table has {len(rows)} row(s), "
                        f"the measurement has {len(MDP)}")
    parsed: list[tuple[int, str]] = []
    for name, hz, label in rows:
        if int(name) != int(hz):
            fail(problems, f"dts/sdm845.dtsi's row opp-{name} carries opp-hz {hz}")
        parsed.append((int(hz), label))
        if label not in levels:
            fail(problems, f"dts/sdm845.dtsi's row opp-{name} requires {label}, "
                            f"which the corner table does not define")
    return levels, parsed


def check_rates(text: str, defined: dict[str, int], levels: dict[str, int],
                rows: list[tuple[int, str]], problems: list[str]) -> None:
    module_rows = MODULE_RATE.findall(text)
    if len(module_rows) != len(MDP):
        fail(problems, f"package/Sdm845Rpmpd.c lists {len(module_rows)} MDP rate(s), "
                        f"the tree has {len(MDP)}")
    for index, (rate, macro) in enumerate(module_rows):
        if index >= len(MDP):
            fail(problems, f"package/Sdm845Rpmpd.c has an extra rate {rate}")
            continue
        wanted_rate, wanted_corner = MDP[index]
        if int(rate) != wanted_rate:
            fail(problems, f"package/Sdm845Rpmpd.c rate {index} is {rate}, "
                            f"the tree's row is {wanted_rate}")
        value = defined.get(macro)
        if value is None:
            fail(problems, f"package/Sdm845Rpmpd.c rate row uses {macro}, "
                            f"which package/Sdm845Rpmpd.h does not define")
            continue
        if value != wanted_corner:
            fail(problems, f"package/Sdm845Rpmpd.c maps {rate} HZ to {value}, "
                            f"the tree's row requires {wanted_corner}")
        if index < len(rows):
            tree_rate, tree_label = rows[index]
            expected = levels.get(tree_label)
            if expected != value:
                fail(problems, f"package/Sdm845Rpmpd.c maps {rate} HZ to corner {value}, "
                                f"the tree's row {tree_rate} requires {tree_label} "
                                f"({expected})")


def check_request(text: str, header: str, problems: list[str]) -> None:
    """The request shape the driver uses, and nothing of the module's own."""
    if 'SDM845_RPMHPD_CX_RESOURCE_ID "cx.lvl"' not in header:
        fail(problems, "package/Sdm845Rpmpd.h does not name the cmd-db resource "
                       f'"{RESOURCE_ID}" (rpmhpd.c: .res_name = "cx.lvl")')

    writes = text.count("Sdm845RscWrite(")
    if writes != 1:
        fail(problems, f"package/Sdm845Rpmpd.c calls Sdm845RscWrite() {writes} time(s), "
                        "a vote is one command")

    if "command.data = corner;" not in text:
        fail(problems, "package/Sdm845Rpmpd.c does not put the corner in the data word "
                       "verbatim (rpmhpd.c: .data = corner)")
    if "command.address = pd->resource_address;" not in text:
        fail(problems, "package/Sdm845Rpmpd.c does not take the address from the caller")
    if "command.wait = sync;" not in text:
        fail(problems, "package/Sdm845Rpmpd.c does not mark the command's wait flag")
    if "sync = corner > pd->current_corner ? 1 : 0;" not in text:
        fail(problems, "package/Sdm845Rpmpd.c does not sync only on an increase "
                       "(rpmhpd_aggregate_corner: active_corner > pd->active_corner)")
    if "Sdm845RpmpdCornerForRate" not in text:
        fail(problems, "package/Sdm845Rpmpd.c does not implement the rate lookup")

    literal = re.search(r"0x[0-9a-fA-F]{3,}", text)
    if literal is not None:
        fail(problems, f"package/Sdm845Rpmpd.c holds the address-like literal "
                        f"{literal.group(0)}; the address comes from cmd-db at runtime")


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--soc", type=pathlib.Path, default=SOC)
    parser.add_argument("--quiet", action="store_true")
    arguments = parser.parse_args(argv)

    problems: list[str] = []
    module = MODULE.read_text(encoding="utf-8")
    header = HEADER.read_text(encoding="utf-8")
    tree = (arguments.soc / "dts" / "sdm845.dtsi").read_text(encoding="utf-8")

    defined = check_corners(module, header, problems)
    levels, rows = tree_tables(tree, problems)
    check_rates(module, defined, levels, rows, problems)
    check_request(module, header, problems)

    if problems:
        for problem in problems:
            print(f"FAIL {problem}", file=sys.stderr)
        return 1

    if not arguments.quiet:
        corners = "/".join(str(level) for level, _, _ in CORNERS)
        rates = ", ".join(f"{rate}->{macro.replace('SDM845_RPMHPD_CORNER_', '').lower()}"
                          for rate, macro in MODULE_RATE.findall(module))
        print("ok: package/Sdm845Rpmpd.c's ten corners are the tree's rpmhpd_opp_table "
              f"({corners}), its four MDP rates are the tree's mdp_opp_table rows "
              f"({rates}), and one vote is one Sdm845RscWrite() carrying the corner as "
              "data and the caller's address")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))