#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the GMU's bandwidth table to the one an a630 is given.

`a6xx_hfi_send_bw_table` picks a builder per family, and the one an a630 gets is the fallback,
`a6xx_build_bw_table` (Linux v6.6, drivers/gpu/drm/msm/adreno/a6xx_hfi.c:509-546):

    /* Send a single "off" entry since the 630 GMU doesn't do bus scaling */
    msg->bw_level_num = 1;
    msg->ddr_cmds_num = 3;
    msg->ddr_wait_bitmask = 0x07;
    msg->ddr_cmds_addrs[0] = 0x50000; msg->ddr_cmds_addrs[1] = 0x5005c; msg->ddr_cmds_addrs[2] = 0x5000c;
    msg->ddr_cmds_data[0][0..2] = 0x40000000;
    msg->cnoc_cmds_num = 3;
    msg->cnoc_wait_bitmask = 0x05;
    msg->cnoc_cmds_addrs[0] = 0x50034; msg->cnoc_cmds_addrs[1] = 0x5007c; msg->cnoc_cmds_addrs[2] = 0x5004c;
    msg->cnoc_cmds_data[0][0..2] = 0x40000000, 0x00000000, 0x40000000;
    msg->cnoc_cmds_data[1][0..2] = 0x60000001, 0x20000001, 0x60000001;

Three things about it are easy to get wrong and none of them is visible to a host test, because
the fake GMU window is a plain array:

  * the addresses are the *firmware's* BCM block, not iovas this kernel maps. The board used to
    take them from its command DB and pass 0x10000000-style values, which tell the firmware to
    write memory instead of the BCMs;
  * an a630 gets three CNOC commands, with the second data row carrying three different words.
    `a650_build_bw_table` -- the table this port started from -- has one command and one row;
  * there is no second bandwidth level. The flag that asked for one (`Sdm845GmuDdrVote`) is gone:
    Linux gives the GMU an "off" level and votes bus bandwidth from the kernel side.

The bandwidth word of `HFI_H2F_MSG_GX_BW_PERF_VOTE` is checked here too: `a6xx_hfi_set_freq` sets
`msg.bw = 0` with a "TODO: bus scaling" beside it, so a non-zero word would index a level that does
not exist.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MODULE = ROOT / "package" / "Sdm845Gmu.c"
HEADER = ROOT / "package" / "Sdm845Gmu.h"
ATTACH = ROOT / "package" / "Sdm845GpuAttach.h"
PAYLOAD_TEST = ROOT / "package" / "test_sdm845hfipayload.c"

# a6xx_build_bw_table, in the order the firmware reads them.
DDR = ("0x50000", "0x5005c", "0x5000c")
CNOC = ("0x50034", "0x5007c", "0x5004c")
DDR_DATA = ("0x40000000", "0x40000000", "0x40000000")
CNOC_ROW0 = ("0x40000000", "0x00000000", "0x40000000")
CNOC_ROW1 = ("0x60000001", "0x20000001", "0x60000001")

failures: list[str] = []


def fail(message: str) -> None:
    failures.append(message)


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def squash(text: str) -> str:
    return " ".join(text.split())


def same(got: str | None, want: str) -> bool:
    """Compare a C integer literal to one of ours, ignoring the unsigned suffix and hex case."""
    if got is None:
        return False
    text = got.strip().rstrip("uUlL")
    try:
        return int(text, 0) == int(want.rstrip("uUlL"), 0)
    except ValueError:
        return False


def assignment(text: str, name: str) -> str | None:
    match = re.search(rf"\b{re.escape(name)}\s*=\s*([^;]+);", text)
    return None if match is None else squash(match.group(1))


def check_shape(body: str) -> None:
    level = assignment(body, "c.bandwidth_count")
    if level is None or level != "1":
        fail("Sdm845GmuBuildStartup's c.bandwidth_count is {!r}, a6xx_build_bw_table writes 1 for an a630".format(level))

    ddr_count = assignment(body, "c.ddr_count")
    ddr_mask = assignment(body, "c.ddr_wait_mask")
    cnoc_count = assignment(body, "c.cnoc_count")
    cnoc_mask = assignment(body, "c.cnoc_wait_mask")
    if ddr_count != "3" or ddr_mask != "0x07":
        fail("the DDR half is {!r} commands waited on with {!r}; a6xx_build_bw_table writes 3 and 0x07".format(ddr_count, ddr_mask))
    if cnoc_count != "3" or cnoc_mask != "0x05":
        fail("the CNOC half is {!r} commands waited on with {!r}; a6xx_build_bw_table writes 3 and 0x05".format(cnoc_count, cnoc_mask))


def check_addresses(body: str) -> None:
    for index, value in enumerate(DDR):
        got = assignment(body, f"c.ddr_addresses[{index}]")
        if not same(got, value):
            fail(f"c.ddr_addresses[{index}] is {got!r}, a6xx_build_bw_table writes {value}")
    for index, value in enumerate(CNOC):
        got = assignment(body, f"c.cnoc_addresses[{index}]")
        if not same(got, value):
            fail(f"c.cnoc_addresses[{index}] is {got!r}, a6xx_build_bw_table writes {value}")
    for index, value in enumerate(DDR_DATA):
        got = assignment(body, f"c.ddr_data[0][{index}]")
        if got is not None and "=" in got:
            continue  # the folded form check_flat_assignments covers
        if not same(got, value):
            fail(f"c.ddr_data[0][{index}] is {got!r}, a6xx_build_bw_table writes {value}")
    for index, value in enumerate(CNOC_ROW0):
        got = assignment(body, f"c.cnoc_data[0][{index}]")
        if got is not None and not same(got, value):
            fail(f"c.cnoc_data[0][{index}] is {got!r}, a6xx_build_bw_table writes {value}")
    for index, value in enumerate(CNOC_ROW1):
        got = assignment(body, f"c.cnoc_data[1][{index}]")
        if got is not None and not same(got, value):
            fail(f"c.cnoc_data[1][{index}] is {got!r}, a6xx_build_bw_table writes {value}")


def check_flat_assignments(body: str) -> None:
    """The builder writes the three zeros of row 0 in one statement; fold that form in."""
    joined = re.search(r"c\.ddr_data\[0\]\[0\]\s*=\s*c\.ddr_data\[0\]\[1\]\s*=\s*c\.ddr_data\[0\]\[2\]\s*=\s*([^;]+);", body)
    if joined is None:
        fail("Sdm845GmuBuildStartup does not write c.ddr_data[0][0..2] in one statement any more")
        return
    value = squash(joined.group(1))
    if not same(value, DDR_DATA[0]):
        fail(f"c.ddr_data[0][0..2] are all {value}, a6xx_build_bw_table writes {DDR_DATA[0]}")


def check_no_level_flag(module: str, header: str, attach: str) -> None:
    for label, text in (("package/Sdm845Gmu.c", module), ("package/Sdm845Gmu.h", header)):
        if "Sdm845GmuDdrVote" in text:
            fail(f"{label} still mentions Sdm845GmuDdrVote; an a630 has one bandwidth level and Linux votes bus bandwidth from the kernel")
    body = squash(strip_comments(module))
    if "c.bandwidth_count = 2" in body or "c.ddr_data[1][0]" in body:
        fail("package/Sdm845Gmu.c still builds a second bandwidth level")
    for field in ("mc0", "sh0", "acv", "cn0"):
        if re.search(rf"\buint32_t\s+{field}\s*;", attach):
            fail(f"Sdm845GpuAttachTables still carries {field}; the BCM addresses are the firmware's, not a caller's")


def check_vote_word(module: str) -> None:
    body = strip_comments(module)
    matches = re.findall(r"const uint32_t vote\[3\] = \{([^}]*)\}", body)
    if len(matches) != 2:
        fail(f"package/Sdm845Gmu.c declares {len(matches)} frequency votes, expected two (PowerGx and SetFreq)")
        return
    for vote in matches:
        words = [squash(part) for part in vote.split(",")]
        if len(words) != 3:
            fail(f"a frequency vote is {words!r}, expected three words")
            continue
        if words[0] != "1" or words[2] != "0u":
            fail(f"a frequency vote is {words!r}; a6xx_hfi_set_freq sends ack_type 1 and bw 0")


def check_payload_test(test: str) -> None:
    body = squash(strip_comments(test))
    if "DDR0_MC0 0x50000u" not in body:
        fail("package/test_sdm845hfipayload.c does not define DDR0_MC0 0x50000u")
    for needle in (
        "CHECK_EQ(payload[1], 3u);",
        "CHECK_EQ(payload[3], 0x05u);",
        "CHECK_EQ(payload[4], 0x07u);",
        "CHECK_EQ(payload[18], 0x20000001u);",
        "CHECK_EQ(c.cnoc_count, 3u);",
    ):
        if squash(needle) not in body:
            fail(f"package/test_sdm845hfipayload.c no longer pins {needle!r}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--module", default=str(MODULE))
    parser.add_argument("--header", default=str(HEADER))
    parser.add_argument("--attach", default=str(ATTACH))
    parser.add_argument("--test", default=str(PAYLOAD_TEST))
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args()

    module = read(Path(args.module))
    header = read(Path(args.header))
    attach = read(Path(args.attach))
    test = read(Path(args.test))

    body = squash(strip_comments(module))
    start = body.find("AdrenoHfiStartupStatus Sdm845GmuBuildStartup")
    builder = body[start:] if start >= 0 else body
    if start < 0:
        fail("package/Sdm845Gmu.c no longer defines Sdm845GmuBuildStartup")

    check_shape(builder)
    check_flat_assignments(builder)
    check_addresses(builder)
    check_no_level_flag(module, header, attach)
    check_vote_word(module)
    check_payload_test(test)

    for message in failures:
        print(f"FAIL {message}")
    if failures:
        return 1
    if not args.quiet:
        print(
            "ok: the bandwidth table is the one an a630 gets -- a single level, three DDR commands at 0x50000/"
            "0x5005c/0x5000c waited on with 0x07, three CNOC commands at 0x50034/0x5007c/0x5004c waited on with "
            "0x05 and the sdm845 vote words, no DDR-vote flag, no BCM addresses passed in by the caller, and a zero "
            "bandwidth word in both frequency votes"
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())
