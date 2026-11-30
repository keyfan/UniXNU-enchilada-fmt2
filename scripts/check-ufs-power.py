#!/usr/bin/env python3
"""check-ufs-power.py - hold the UFS GCC power module to the driver's offsets.

The offsets come from Linux's drivers/clk/qcom/gcc-sdm845.c (v6.6): every
gcc_ufs_* branch there is BRANCH_HALT with enable bit 0 and halt bit 31 of the
same register, and the UFS PHY GDSCR is 0x77004. The three symbol gates are
BRANCH_HALT_SKIP and belong to the PHY, so this module must document them and
must not vote them.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "package" / "Sdm845UfsPower.h"
MODULE = ROOT / "package" / "Sdm845UfsPower.c"
TEST = ROOT / "package" / "test_sdm845ufspower.c"

OFFSETS = {
    "SDM845_UFS_GDSCR": 0x77004,
    "SDM845_UFS_AHB_BRANCH": 0x77010,
    "SDM845_UFS_AXI_BRANCH": 0x7700C,
    "SDM845_UFS_AGGRE_AXI_BRANCH": 0x82024,
    "SDM845_UFS_UNIPRO_BRANCH": 0x77054,
    "SDM845_UFS_ICE_BRANCH": 0x77058,
    "SDM845_UFS_CLKREF_BRANCH": 0x8C000,
    "SDM845_UFS_PHY_AUX_BRANCH": 0x7708C,
    "SDM845_UFS_TX_SYMBOL_BRANCH": 0x77014,
    "SDM845_UFS_RX_SYMBOL0_BRANCH": 0x77018,
    "SDM845_UFS_RX_SYMBOL1_BRANCH": 0x770A8,
    "SDM845_UFS_BCR": 0x77000,
}
BRANCH_ORDER = ("AHB", "AXI", "AGGRE_AXI", "UNIPRO", "ICE", "CLKREF", "PHY_AUX")


def read(path):
    return path.read_text(encoding="utf-8")


def mask_comments(text):
    out = list(text)
    index = 0
    while index < len(text):
        if text.startswith("/*", index):
            end = text.find("*/", index + 2)
            end = len(text) - 2 if end < 0 else end
            for at in range(index, min(end + 2, len(text))):
                if out[at] != "\n":
                    out[at] = " "
            index = end + 2
        elif text.startswith("//", index):
            end = text.find("\n", index)
            end = len(text) if end < 0 else end
            for at in range(index, end):
                out[at] = " "
            index = end
        else:
            index += 1
    return "".join(out)


def define_value(masked, name):
    match = re.search(r"#define\s+" + name + r"\s+(0x[0-9A-Fa-f]+|\d+)[uUlL]*", masked)
    return int(match.group(1), 0) if match else None


def body(text, signature):
    start = text.find(signature)
    if start < 0:
        return ""
    opening = text.find("{", start)
    if opening < 0:
        return ""
    depth = 0
    for at in range(opening, len(text)):
        if text[at] == "{":
            depth += 1
        elif text[at] == "}":
            depth -= 1
            if depth == 0:
                return text[start:at + 1]
    return ""


def check_header(problems, header):
    masked = mask_comments(header)
    for name, expected in OFFSETS.items():
        value = define_value(masked, name)
        if value is None:
            problems.append(f"Sdm845UfsPower.h: {name} is not defined")
        elif value != expected:
            problems.append(f"Sdm845UfsPower.h: {name} is 0x{value:x}, the driver's table has 0x{expected:x}")
    for name, expected in (("SDM845_UFS_GDSCR_PWR_ON", 0x80000000),
                           ("SDM845_UFS_GDSCR_SW_COLLAPSE", 1),
                           ("SDM845_UFS_BRANCH_ENABLE", 1),
                           ("SDM845_UFS_BRANCH_CLK_OFF", 0x80000000),
                           ("SDM845_UFS_HALT_POLLS", 200),
                           ("SDM845_UFS_HALT_DELAY_US", 10),
                           ("SDM845_UFS_BCR_BIT", 1)):
        value = define_value(masked, name)
        if value != expected:
            problems.append(f"Sdm845UfsPower.h: {name} is {value}, expected {expected}")
    raw = header
    if "deassert" not in raw or "block reset" not in raw:
        problems.append("Sdm845UfsPower.h: the controller's block reset and its deassert are not written down")
    if "BRANCH_HALT_SKIP" not in raw:
        problems.append("Sdm845UfsPower.h: the symbol gates' halt-skip reason is not written down")
    if "PHY driver owns them" not in raw and "PHY owns them" not in raw and "the\n * QMP PHY" not in raw:
        problems.append("Sdm845UfsPower.h: the symbol gates are not left to the PHY in so many words")
    for name in ("SDM845_UFS_TX_SYMBOL_BRANCH", "SDM845_UFS_RX_SYMBOL0_BRANCH", "SDM845_UFS_RX_SYMBOL1_BRANCH"):
        if re.search(name + r"\s*(,|\))", masked):
            problems.append(f"Sdm845UfsPower.h: {name} is voted by this module; the PHY owns the symbol gates")


def check_module(problems, module):
    masked = mask_comments(module)
    table = body(masked, "} kBranch[")
    if not table:
        problems.append("Sdm845UfsPower.c: the branch table is missing")
    else:
        order = re.findall(r'\{"([a-z\-]+)",\s*SDM845_UFS_([A-Z_]+)_BRANCH\}', masked)
        names = [entry[1] for entry in order]
        if len(order) != len(BRANCH_ORDER):
            problems.append(f"Sdm845UfsPower.c: the branch table has {len(order)} entries, expected {len(BRANCH_ORDER)}")
        elif tuple(names) != tuple(name.upper() for name in BRANCH_ORDER):
            problems.append(f"Sdm845UfsPower.c: the branch order is {names}, expected {[name.upper() for name in BRANCH_ORDER]}")

    helper = body(masked, "static Sdm845UfsPowerStatus enable_branch(")
    if "read_reg(io, offset, &value)" not in helper:
        problems.append("Sdm845UfsPower.c: enable_branch does not read the branch before writing it")
    if "SDM845_UFS_BRANCH_ENABLE) == 0u" not in helper:
        problems.append("Sdm845UfsPower.c: enable_branch does not test the enable bit before writing it")
    if "SDM845_UFS_BRANCH_CLK_OFF) == 0u" not in helper:
        problems.append("Sdm845UfsPower.c: enable_branch does not wait for the clock-off bit to clear")
    if helper.count("io->wait_us") != 1:
        problems.append("Sdm845UfsPower.c: enable_branch does not wait exactly once per halted poll")

    power = body(masked, "Sdm845UfsPowerStatus Sdm845UfsPowerUp(")
    cleared = power.find("~SDM845_UFS_GDSCR_SW_COLLAPSE")
    gdsc_poll = power.find("SDM845_UFS_GDSCR_PWR_ON) break")
    first_branch = power.find("enable_branch(io, index")
    if cleared < 0 or gdsc_poll < 0 or first_branch < 0:
        problems.append("Sdm845UfsPower.c: the GDSCR clear/poll or the branch loop is missing")
    elif not (cleared < gdsc_poll < first_branch):
        problems.append("Sdm845UfsPower.c: the branches are voted before the PHY domain is on")
    if "if (!result->gdsc_on) return Sdm845UfsPowerStateMismatch;" not in power:
        problems.append("Sdm845UfsPower.c: a GDSC that never reports on is not refused")

    reset = body(masked, "static Sdm845UfsPowerStatus deassert_reset(")
    if not reset:
        problems.append("Sdm845UfsPower.c: the block-reset deassert is missing")
    else:
        if "read_reg(io, SDM845_UFS_BCR, &value)" not in reset:
            problems.append("Sdm845UfsPower.c: the deassert does not read the reset register first")
        if "value & ~SDM845_UFS_BCR_BIT" not in reset:
            problems.append("Sdm845UfsPower.c: the deassert does not clear the reset bit")
        if "read_reg(io, SDM845_UFS_BCR, &result->bcr_after)" not in reset:
            problems.append("Sdm845UfsPower.c: the deassert does not read the reset bit back")
        if "result->bcr_after & SDM845_UFS_BCR_BIT" not in reset:
            problems.append("Sdm845UfsPower.c: the deassert does not check that the bit stayed clear")
        if "result->bcr_deasserted = 1;" not in reset:
            problems.append("Sdm845UfsPower.c: the deassert does not record that it took")
    if "return deassert_reset(io, result);" not in power:
        problems.append("Sdm845UfsPower.c: Sdm845UfsPowerUp never deasserts the controller reset")
    elif power.find("return deassert_reset(io, result);") < power.find("result->all_on"):
        problems.append("Sdm845UfsPower.c: the reset is deasserted before the branches are on")


def check_test(problems, test):
    cold = body(test, "static int case_cold_board(")
    warm = body(test, "static int case_idempotent(")
    stuck = body(test, "static int case_gdsc_stuck(")
    branch = body(test, "static int case_branch_stuck(")
    if "fake.writes == 9u" not in cold:
        problems.append("test_sdm845ufspower.c: the cold-board case does not count the block-reset write")
    if "result.bcr_deasserted == 1u" not in cold:
        problems.append("test_sdm845ufspower.c: the cold-board case does not pin the deassert")
    stuck_reset = body(test, "static int case_reset_stuck(")
    if "Sdm845UfsPowerStateMismatch" not in stuck_reset:
        problems.append("test_sdm845ufspower.c: the stuck-reset case does not expect a mismatch")
    if "result.bcr_deasserted == 0u" not in stuck_reset:
        problems.append("test_sdm845ufspower.c: the stuck-reset case does not pin the failed deassert")
    if "result.polls == 8u" not in cold:
        problems.append("test_sdm845ufspower.c: the cold-board case does not pin one poll per register")
    if "fake.writes == 0u" not in warm:
        problems.append("test_sdm845ufspower.c: idempotence is not pinned")
    if "fake.writes == 1u" not in stuck:
        problems.append("test_sdm845ufspower.c: the stuck-GDSC case does not pin that no branch was written")
    if "fake.writes == 3u" not in branch:
        problems.append("test_sdm845ufspower.c: the stuck-branch case does not pin the two branches before it")
    if "SDM845_UFS_BRANCH_CLK_OFF)" not in test:
        problems.append("test_sdm845ufspower.c: the fake never models the clock-off bit")


def main():
    problems = []
    check_header(problems, read(HEADER))
    check_module(problems, read(MODULE))
    check_test(problems, read(TEST))
    if problems:
        for problem in problems:
            print(f"FAIL: {problem}")
        return 1
    print("ok: the UFS power module carries the driver's eight offsets, the controller's block "
          "reset and the three symbol gates (unvoted, the PHY's), brings the PHY domain up before "
          "any branch, waits for each branch's clock-off bit, deasserts the block reset last and "
          "reads it back, and its host test pins the nine writes, the idempotent second call, the "
          "stuck reset and every refusal path")
    return 0


if __name__ == "__main__":
    sys.exit(main())
