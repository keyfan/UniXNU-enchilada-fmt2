#!/usr/bin/env python3
"""Check the HFI startup sequence is the one the chip's family takes.

Linux splits this in `a6xx_hfi_start` (drivers/gpu/drm/msm/adreno/a6xx_hfi.c, v6.6):

    int a6xx_hfi_start(struct a6xx_gmu *gmu, int boot_state)
    {
        if (gmu->legacy)
            return a6xx_hfi_start_v1(gmu, boot_state);
        ret = a6xx_hfi_send_perf_table(gmu);
        ...
        ret = a6xx_hfi_send_bw_table(gmu);
        ...
        ret = a6xx_hfi_send_core_fw_start(gmu);
        ...
        ret = a6xx_hfi_send_start(gmu);
        ...
    }

and `a6xx_hfi_start_v1` is a different sequence: INIT (0) with the debug buffer,
FW_VERSION (1), the v1 performance table (4, two words per level and no ACD word),
the bandwidth table (3), and TEST (5). It never sends CORE_FW_START (14) or START
(10). An SDM845 is an a630, which `a6xx_gmu.c:1640` marks legacy ("HFI v1, has
sptprac") and gives a 16 KiB debug region and no icache or dummy page.

That difference is a hardware fact spread over four files -- the kit's encoder and
its run loop, the board's cold start, the board's arena carve, and the two tests --
so this check holds all four to it: the ids, the word counts, the two-word rows, the
debug buffer INIT reports, the skipped pair, and the markings in the headers that
say why.

Nothing here is measured from hardware: the numbers come from the pinned upstream
source, and the payload test is where they are turned into words.
"""

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
KIT = ROOT / "kits" / "AdrenoFirmware" / "AdrenoHfiStartup.c"
KIT_HEADER = ROOT / "kits" / "AdrenoFirmware" / "AdrenoHfiStartup.h"
MODULE = ROOT / "package" / "Sdm845Gmu.c"
HEADER = ROOT / "package" / "Sdm845Gmu.h"
BOARD = ROOT / "package" / "Sdm845GmuBoardConfig.c"
UNIT_TEST = ROOT / "package" / "test_sdm845gmu.c"
PAYLOAD_TEST = ROOT / "package" / "test_sdm845hfipayload.c"

LEGACY_STAGES = {
    "Init": ("case AdrenoHfiStageInit: message=0;n=4;", "p[0]=0", "p[1]=c->debug_address",
             "p[2]=c->debug_size", "p[3]=c->boot_state"),
    "FwVersion": ("case AdrenoHfiStageFwVersion: message=1;n=1;p[0]=(1u<<28)|(1u<<19)|(1u<<17);",),
    "Test": ("case AdrenoHfiStageTest:message=5;n=0;",),
}
V1_ROWS = ("p[2+2*i]=c->gpu[i].vote", "p[3+2*i]=(uint32_t)(c->gpu[i].hz/1000)",
           "p[34+2*i]=c->gmu[i].vote", "p[35+2*i]=(uint32_t)(c->gmu[i].hz/1000)")
MODERN_ROWS = ("p[2+3*i]=c->gpu[i].vote", "p[3+3*i]=UINT32_MAX",
               "p[4+3*i]=(uint32_t)(c->gpu[i].hz/1000)", "p[50+2*i]=c->gmu[i].vote")
RUN_SKIP_LEGACY = ("if(c->legacy) {", "if(step==AdrenoHfiStageCoreStart || step==AdrenoHfiStageStart)continue;")
RUN_SKIP_MODERN = ("step==AdrenoHfiStageInit || step==AdrenoHfiStageFwVersion",
                   "step==AdrenoHfiStageTest)continue;")
COLD_START = ("effective.legacy = 1;", "effective.debug_address = (uint32_t)c->debug.iova;",
              "effective.debug_size = (uint32_t)c->debug.bytes;",
              "effective.boot_state = ADRENO_HFI_COLD_BOOT;",
              "AdrenoHfiStartupRun(&d->startup, &d->hfi, &effective,")
BOOT_STATE_DEFINES = ("#define ADRENO_HFI_WARM_BOOT 0u", "#define ADRENO_HFI_COLD_BOOT 1u")
PAYLOAD_BOOT_STATE = ("c.boot_state = ADRENO_HFI_COLD_BOOT;", "CHECK_EQ(payload[3], 1u);",
                      "c.boot_state = ADRENO_HFI_WARM_BOOT;", "CHECK_EQ(payload[3], 0u);")
# A bare literal in the board's cold start is what let 0 travel as the cold state; the named constant is
# the whole point, so the literal is refused wherever the board sets the field.
BARE_BOOT_STATE = re.compile(r"effective\.boot_state\s*=\s*\d")
BOARD_CARVE = "out->debug = out->dummy;"
BOARD_VALIDATE = "if (c->legacy && (c->debug.bytes != 0x4000 || !c->debug.iova"
KIT_VALIDATE = ("if(!c->debug_size || (c->debug_size&4095u)", "c->boot_state>1")
UNIT_IDS = ("TestHfiIds[0] == 0 && TestHfiIds[1] == 1 && TestHfiIds[2] == 4 && TestHfiIds[3] == 3 && "
            "TestHfiIds[4] == 5",)
UNIT_WORDS = ("TestHfiWords[0] == 4 && TestHfiWords[1] == 1 && TestHfiWords[2] == 42 && "
              "TestHfiWords[3] == 159 && TestHfiWords[4] == 0",)
PAYLOAD_PINS = ("AdrenoHfiStageInit", "0x100a0000u", "CHECK_EQ(words, 42u);")
UNIT_BOOT_STATE = ("TestHfiPayload[0][3] == 1u",)


def fail(message):
    print("FAIL " + message)


def squashed(text):
    return " ".join(text.split())


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def check_encoder(kit, failures):
    body = squashed(strip_comments(kit))
    for name, needles in LEGACY_STAGES.items():
        for needle in needles:
            if squashed(needle) not in body:
                fail(f"the {name} stage does not encode {needle}")
                failures.append(1)
                break
    for needle in V1_ROWS:
        if squashed(needle) not in body:
            fail(f"the legacy performance table does not fill {needle}")
            failures.append(1)
    for needle in MODERN_ROWS:
        if squashed(needle) not in body:
            fail(f"the modern performance table no longer fills {needle}")
            failures.append(1)
    if squashed("message=4;n=42;") not in body:
        fail("the legacy performance table is not 42 words (16 GPU rows and 4 GMU rows of two)")
        failures.append(1)
    if squashed("message=4;n=58;") not in body:
        fail("the modern performance table is no longer 58 words")
        failures.append(1)


def check_run_loop(kit, failures):
    body = squashed(strip_comments(kit))
    for needle in RUN_SKIP_LEGACY + RUN_SKIP_MODERN:
        if squashed(needle) not in body:
            fail(f"the run loop does not skip by family: {needle}")
            failures.append(1)
    if squashed("for(unsigned step=AdrenoHfiStageInit;step<=AdrenoHfiStageStart;++step)") not in body:
        fail("the run loop does not start at INIT")
        failures.append(1)


def check_board(module, header, board, failures):
    body = squashed(strip_comments(module))
    for needle in COLD_START:
        if squashed(needle) not in body:
            fail(f"Sdm845GmuColdStart does not {needle}")
            failures.append(1)
    if BARE_BOOT_STATE.search(strip_comments(module)):
        fail("Sdm845GmuColdStart sets effective.boot_state to a bare number; the named family constant is what "
             "says which boot this is, and 0 in that field is what the board used to send on a cold boot")
        failures.append(1)
    if squashed(BOARD_VALIDATE) not in body:
        fail("the module does not require a legacy boot to carry a 16 KiB debug span")
        failures.append(1)
    if "debug" not in squashed(header):
        fail("Sdm845GmuConfig has no debug span")
        failures.append(1)
    carve = squashed(strip_comments(board))
    if squashed(BOARD_CARVE) not in carve:
        fail("the arena carve does not give the a630 its debug buffer")
        failures.append(1)


def check_kit_header(header, kit, failures):
    body = squashed(strip_comments(header))
    if "legacy" not in body:
        fail("AdrenoHfiStartupConfig has no legacy flag")
        failures.append(1)
    for name in ("debug_address", "debug_size", "boot_state"):
        if name not in body:
            fail(f"AdrenoHfiStartupConfig has no {name}")
            failures.append(1)
    for stage in ("AdrenoHfiStageInit", "AdrenoHfiStageFwVersion", "AdrenoHfiStageTest"):
        if stage not in body:
            fail(f"the stage enum has no {stage}")
            failures.append(1)
    kit_body = squashed(strip_comments(kit))
    for needle in KIT_VALIDATE:
        if squashed(needle) not in kit_body:
            fail(f"the kit's validation does not refuse {needle}")
            failures.append(1)
    for needle in BOOT_STATE_DEFINES:
        if squashed(needle) not in body:
            fail(f"AdrenoHfiStartup.h does not define {needle}")
            failures.append(1)


def check_tests(unit, payload, failures):
    unit_body = squashed(strip_comments(unit))
    for needle in UNIT_IDS + UNIT_WORDS + UNIT_BOOT_STATE:
        if squashed(needle) not in unit_body:
            fail(f"test_sdm845gmu.c does not pin {needle}")
            failures.append(1)
    payload_body = squashed(strip_comments(payload))
    for needle in PAYLOAD_PINS + PAYLOAD_BOOT_STATE:
        if squashed(needle) not in payload_body:
            fail(f"test_sdm845hfipayload.c does not pin {needle}")
            failures.append(1)


def main(argv):
    quiet = "--quiet" in argv
    failures = []
    kit = KIT.read_text(encoding="utf-8")
    kit_header = KIT_HEADER.read_text(encoding="utf-8")
    module = MODULE.read_text(encoding="utf-8")
    header = HEADER.read_text(encoding="utf-8")
    board = BOARD.read_text(encoding="utf-8")
    unit = UNIT_TEST.read_text(encoding="utf-8")
    payload = PAYLOAD_TEST.read_text(encoding="utf-8")

    check_encoder(kit, failures)
    check_run_loop(kit, failures)
    check_kit_header(kit_header, kit, failures)
    check_board(module, header, board, failures)
    check_tests(unit, payload, failures)

    if failures:
        print(f"the startup sequence is not the one an a630 takes ({len(failures)} problem(s))")
        return 1
    if not quiet:
        print("ok: the startup sequence is the chip's own -- an a630 (HFI v1) is sent INIT with its 16 KiB "
              "debug buffer and the COLD boot state (1, not 0), FW_VERSION with the 1.10 word, the 42-word "
              "two-row performance table, the bandwidth table and TEST, and is never sent CORE_FW_START or "
              "START, while a newer GMU gets the 58-word table, both of those and none of INIT, FW_VERSION or "
              "TEST; the cold start marks the config with the named constant and the board carves the buffer "
              "the firmware logs into")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))