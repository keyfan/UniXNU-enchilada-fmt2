#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the board's frequency path to the mechanism the chip actually has.

A frequency change is two different code paths in Linux. a6xx_gmu_set_freq (v6.6
drivers/gpu/drm/msm/adreno/a6xx_gmu.c:107-161) computes perf_index, then:

    if (!gmu->legacy) {
            a6xx_hfi_set_freq(gmu, perf_index);
            dev_pm_opp_set_opp(&gpu->pdev->dev, opp);
            return;
    }
    gmu_write(gmu, REG_A6XX_GMU_DCVS_ACK_OPTION, 0);
    gmu_write(gmu, REG_A6XX_GMU_DCVS_PERF_SETTING, ((3 & 0xf) << 28) | perf_index);
    gmu_write(gmu, REG_A6XX_GMU_DCVS_BW_SETTING, 0xff);
    a6xx_gmu_set_oob(gmu, GMU_OOB_DCVS_SET);
    a6xx_gmu_clear_oob(gmu, GMU_OOB_DCVS_SET);
    ret = gmu_read(gmu, REG_A6XX_GMU_DCVS_RETURN);
    if (ret)
            dev_err(gmu->dev, "GMU set GPU frequency error: %d\n", ret);

with a6xx_hfi_set_freq (:1003-1013) sending HFI_H2F_MSG_GX_BW_PERF_VOTE with
{ ack_type = 1 (blocking), freq = index, bw = 0 }. GMU_OOB_DCVS_SET's legacy pair is
23/31 with a 31 clear (a6xx_gmu_oob_bits), and a6xx_gmu_clear_oob writes that clear
bit to REG_A6XX_GMU_HOST2GMU_INTR_SET -- the *request* register -- not to the ack one.

This Sdm845 chip is an a630: gmu->legacy is true and its firmware is HFI v1, which has
no GX_BW_PERF_VOTE handler. The board used to send the vote for every chip, so a
runtime frequency change would ask this firmware for a command it does not implement.
The four registers are dwords in a6xx_gmu.xml.h:

    REG_A6XX_GMU_DCVS_ACK_OPTION    0x23fc
    REG_A6XX_GMU_DCVS_PERF_SETTING  0x23fd
    REG_A6XX_GMU_DCVS_BW_SETTING    0x23fe
    REG_A6XX_GMU_DCVS_RETURN        0x23ff

Four checks, one per side of the contract:

  1. package/Sdm845Gmu.c declares the four registers with those values, the mode word
     (3 << 28), the invalid bandwidth index (0xff) and the legacy DCVS pair 23/31.
  2. Its legacy branch writes the three settings in that order, runs set_oob with the
     DCVS pair, writes the clear bit to HOST2GMU_INTR_SET, reads DCVS_RETURN into the
     result, and returns Success whatever the return word says -- Linux logs it.
  3. The HFI path is inside `if (!d->legacy)`'s else: no HFI command 30 may be reachable
     on the legacy branch, and the non-legacy branch may not touch the DCVS registers.
  4. package/test_sdm845gmu.c pins the legacy writes, the handshake, the clear counter,
     the zero and non-zero return words, the unusable-level timeout, and the a630's
     failure to send a fifth HFI message.
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
MODULE = ROOT / "package" / "Sdm845Gmu.c"
UNIT_TEST = ROOT / "package" / "test_sdm845gmu.c"

DCVS_REGISTERS = {
    "GMU_DCVS_ACK_OPTION": "0x23fc",
    "GMU_DCVS_PERF_SETTING": "0x23fd",
    "GMU_DCVS_BW_SETTING": "0x23fe",
    "GMU_DCVS_RETURN": "0x23ff",
}

ENUM_ENTRY = r"{name}\s*=\s*{value}\s*,"
SET_OOB_CALL = (
    "set_oob(d, OOB_DCVS_SET_REQUEST_LEGACY, OOB_DCVS_SET_ACK_LEGACY, &r->oob_info, &r->oob_polls, &io)"
)
PERF_MODE_DEFINE = re.compile(r"#define\s+DCVS_PERF_SETTING_MODE\s+\(3u\s*<<\s*28\)")


def fail(problems: list[str], message: str) -> None:
    problems.append(message)


def squash(text: str) -> str:
    """One line of single spaces, so a needle can be compared without counting indentation."""
    return " ".join(text.split())


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def constants(text: str) -> dict[str, int]:
    table: dict[str, int] = {}
    for name, value in re.findall(r"([A-Za-z_]\w*)\s*=\s*(0x[0-9a-fA-F]+|\d+)u?\s*[,}]", text):
        table[name] = int(value, 0)
    for name, value in re.findall(r"#define\s+([A-Za-z_]\w*)\s+\(?(0x[0-9a-fA-F]+|\d+)u?\)?", text):
        table[name] = int(value, 0)
    return table


def check_declarations(module: str, problems: list[str]) -> None:
    values = constants(strip_comments(module))
    for name, want in DCVS_REGISTERS.items():
        got = values.get(name)
        if got is None:
            fail(problems, f"{name} is not declared in package/Sdm845Gmu.c")
        elif f"0x{got:04x}" != want:
            fail(problems, f"{name} is 0x{got:04x} in package/Sdm845Gmu.c, a6xx_gmu.xml.h says {want}")
    if not PERF_MODE_DEFINE.search(module):
        fail(
            problems,
            "DCVS_PERF_SETTING_MODE is not written as (3u << 28); a6xx_gmu_set_freq writes ((3 & 0xf) << 28) | perf_index",
        )
    bw = values.get("DCVS_BW_INVALID")
    if bw != 0xFF:
        fail(problems, f"DCVS_BW_INVALID is {bw!r}, a6xx_gmu_set_freq writes 0xff")
    request = values.get("OOB_DCVS_SET_REQUEST_LEGACY")
    ack = values.get("OOB_DCVS_SET_ACK_LEGACY")
    if request != 23 or ack != 31:
        fail(problems, f"the legacy DCVS out-of-band pair is {request}/{ack}, a6xx_gmu_oob_bits says 23/31")


def check_legacy_branch(module: str, problems: list[str]) -> None:
    body = squash(strip_comments(module))
    if squash(SET_OOB_CALL) not in body:
        settings = re.findall(r"set_oob\(d,\s*([A-Z0-9_,\s&>.-]+)\)", body)
        fail(
            problems,
            "the legacy frequency path does not run set_oob with the DCVS pair; it calls "
            + ("nothing" if not settings else f"set_oob({settings[0].strip()})"),
        )
    order = [
        "GMU_DCVS_ACK_OPTION, 0",
        "GMU_DCVS_PERF_SETTING, DCVS_PERF_SETTING_MODE",
        "GMU_DCVS_BW_SETTING, DCVS_BW_INVALID",
    ]
    positions = [body.find(needle) for needle in order]
    if min(positions) < 0 or positions != sorted(positions):
        fail(problems, "the legacy frequency path does not write ACK_OPTION, PERF_SETTING and BW_SETTING in that order")
    if "GMU_HOST2GMU_INTR_SET, 1u << OOB_DCVS_SET_ACK_LEGACY" not in body:
        fail(
            problems,
            "the legacy frequency path does not clear the request through HOST2GMU_INTR_SET; "
            "a6xx_gmu_clear_oob writes the clear bit to the request register",
        )
    if "core_read(d, GMU_DCVS_RETURN, &r->dcvs_return" not in body:
        fail(problems, "the legacy frequency path does not read GMU_DCVS_RETURN into the result")
    if "r->vote_status = AdrenoHfiSuccess;" not in body:
        fail(problems, "the legacy frequency path does not report the vote as success once the handshake completed")
    if "if (waited != Sdm845GmuSuccess) return waited;" not in body:
        fail(problems, "the legacy frequency path ignores the DCVS handshake's own result")
    rejected = re.search(r"return[^;]*dcvs_return", body)
    if rejected:
        fail(
            problems,
            "the legacy frequency path lets GMU_DCVS_RETURN decide its result: a6xx_gmu_set_freq logs it and still "
            "succeeds (" + " ".join(rejected.group(0).split()) + ")",
        )


def check_split(module: str, problems: list[str]) -> None:
    text = strip_comments(module)
    start = text.find("Sdm845GmuStatus Sdm845GmuSetFreq(")
    if start < 0:
        fail(problems, "package/Sdm845Gmu.c has no Sdm845GmuSetFreq")
        return
    end = text.find("\n}\n", start)
    body = text[start:end if end > 0 else len(text)]
    legacy = body.find("if (d->legacy)")
    if legacy < 0:
        fail(
            problems,
            "Sdm845GmuSetFreq has no `if (d->legacy)` branch: an a630 takes the DCVS path and a newer GMU the HFI one",
        )
        return
    # The legacy branch takes the shared helper. The pin is the whole statement, not the condition: a
    # `&& 0` or a bare call without the return would leave the a630 on the HFI path this file is about.
    if "if (d->legacy) return set_freq_legacy(d, perf_index, r);" not in body:
        fail(problems, "the legacy branch of Sdm845GmuSetFreq does not return set_freq_legacy(d, perf_index, r), "
                       "so the level writes it needs are somewhere else")
    hfi = body.find("AdrenoHfiExchange(&d->hfi, 30")
    if hfi < 0:
        fail(problems, "Sdm845GmuSetFreq never sends HFI_H2F_MSG_GX_BW_PERF_VOTE for a newer GMU")
    elif hfi < legacy:
        fail(problems, "Sdm845GmuSetFreq sends HFI message 30 before it checks d->legacy, so the a630 takes the HFI path")
    elif "GMU_DCVS_PERF_SETTING" in body[hfi:]:
        fail(problems, "the non-legacy branch writes the DCVS registers as well as the HFI command")


def check_unit_test(test: str, problems: list[str]) -> None:
    body = squash(strip_comments(test))
    pins = [
        ("fake.core[GMU_DCVS_ACK_OPTION] == 0u", "the ack option the legacy path writes as zero"),
        ("fake.core[GMU_DCVS_PERF_SETTING] == (DCVS_PERF_SETTING_MODE | 5u)", "the level in the low nibble"),
        ("fake.core[GMU_DCVS_BW_SETTING] == DCVS_BW_INVALID", "the invalid bandwidth index"),
        ("fake.dcvs_request_seen == 1u && fake.dcvs_clear_seen == 1u", "the request and clear writes"),
        ("gx.dcvs_return == 0x77u", "a non-zero GMU_DCVS_RETURN still succeeding"),
        ("Sdm845GmuSetFreq(&mute, 6, &gx) == Sdm845GmuTimeout", "an unanswered handshake timing out"),
        ("TestHfiIdCount == 5u", "no sixth HFI message on the legacy path"),
    ]
    for needle, what in pins:
        if needle not in body:
            fail(problems, f"package/test_sdm845gmu.c does not pin {what}")
    if "expect_set_freq_legacy();" not in body:
        fail(problems, "package/test_sdm845gmu.c defines expect_set_freq_legacy but main never calls it")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--module", type=pathlib.Path, default=MODULE)
    parser.add_argument("--test", type=pathlib.Path, default=UNIT_TEST)
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args(argv)

    problems: list[str] = []
    module = args.module.read_text(encoding="utf-8")
    test = args.test.read_text(encoding="utf-8")
    check_declarations(module, problems)
    check_legacy_branch(module, problems)
    check_split(module, problems)
    check_unit_test(test, problems)

    for problem in problems:
        print(f"FAIL {problem}")
    if problems:
        return 1
    if not args.quiet:
        print(
            "ok: the frequency path is the chip's own -- a legacy GMU writes the four DCVS words 0x23fc..0x23ff, runs the "
            "23/31 handshake, clears it through HOST2GMU_INTR_SET and leaves a non-zero return word to the caller, while a "
            "newer GMU gets HFI message 30 and none of those registers, and the host test pins both halves"
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())