#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the timestamp read to the bracket Linux puts around it.

``a6xx_gmu_get_timestamp()`` (a6xx_gpu.c:2042-2059) is four lines with a comment that
says why:

    mutex_lock(&a6xx_gpu->gmu.lock);
    /* Force the GPU power on so we can read this register */
    a6xx_gmu_set_oob(&a6xx_gpu->gmu, GMU_OOB_PERFCOUNTER_SET);
    *value = gpu_read64(gpu, REG_A6XX_CP_ALWAYS_ON_COUNTER);
    a6xx_gmu_clear_oob(&a6xx_gpu->gmu, GMU_OOB_PERFCOUNTER_SET);

The counter is in the GX domain. Read it while that domain is collapsed and the number
that comes back is not the number the GPU would have produced -- it is whatever the
register last held. So the request is not decoration: it is the thing that makes the
read a measurement.

``a6xx_gmu_oob_bits`` (a6xx_gmu.c:270) gives GMU_OOB_PERFCOUNTER_SET two pairs:

    legacy:  set 17, ack 25, clear 25
    newer:   set 28, ack 30, clear 29

This board is an a630, which is the legacy family (a6xx_gmu.c:1640 sets gmu->legacy),
so 17/25/25 is the pair that matters here -- and the newer pair has to be right too,
because the same code runs on a chip that answers 28.

The counter itself is two dwords (GMU_ALWAYS_ON_COUNTER_L/H, a6xx_gmu.xml.h:122-123,
dwords 0x5088/0x5089 = byte offsets 0x14220/0x14224), and the low word can roll over
between two reads. Reading high, low, high and keeping the pair only when the two high
words agree is what makes a torn read a retry instead of a wrong answer.

Five checks, one per half of the contract:

  1. package/Sdm845Gmu.c declares the two counter dwords, the six out-of-band bits and
     the retry count, with the values a6xx_gmu_oob_bits and a6xx_gmu.xml.h give.
  2. Sdm845GmuReadTimestamp runs set_oob with the family's pair BEFORE it reads the
     counter, so the read is inside the bracket rather than beside it.
  3. The read is high, low, high, and the pair is kept only when the two high words
     agree; the assembled value is (high << 32) | low.
  4. The clear is written through HOST2GMU_INTR_SET after the read whatever the read
     returned, and a poisoned device is refused before the request.
  5. package/test_sdm845gmu.c pins the value, the retry, the timeout, the silent GMU,
     the newer pair's clear bit and the refusals.
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
MODULE = ROOT / "package" / "Sdm845Gmu.c"
HEADER = ROOT / "package" / "Sdm845Gmu.h"
UNIT_TEST = ROOT / "package" / "test_sdm845gmu.c"
DRIVER = ROOT / "drivers" / "Adreno650" / "NativeAdrenoTimer.cpp"
DRIVER_HEADER = ROOT / "drivers" / "Adreno650" / "NativeAdrenoTimer.h"
DRIVER_TEST = ROOT / "drivers" / "Adreno650" / "tests" / "test_timer.cpp"
GPU = ROOT / "drivers" / "Adreno650" / "NativeAdrenoGpu.cpp"
GPU_HEADER = ROOT / "drivers" / "Adreno650" / "NativeAdrenoGpu.h"
GPU_TEST = ROOT / "drivers" / "Adreno650" / "tests" / "test_gpu.cpp"

COUNTER_DWORDS = {
    "GMU_ALWAYS_ON_COUNTER_L": "0x5088",
    "GMU_ALWAYS_ON_COUNTER_H": "0x5089",
}

# a6xx_gmu_oob_bits[GMU_OOB_PERFCOUNTER_SET]: .set/.ack/.clear for a legacy GMU and
# .set_new/.ack_new/.clear_new for a newer one.
OOB_BITS = {
    "OOB_PERFCOUNTER_REQUEST_LEGACY": 17,
    "OOB_PERFCOUNTER_ACK_LEGACY": 25,
    "OOB_PERFCOUNTER_CLEAR_LEGACY": 25,
    "OOB_PERFCOUNTER_REQUEST": 28,
    "OOB_PERFCOUNTER_ACK": 30,
    "OOB_PERFCOUNTER_CLEAR": 29,
}

RETRIES = ("TIMESTAMP_RETRIES", 8)

SET_OOB = "set_oob(d, request, ack, &r->oob_info, &r->oob_polls, &oob)"
FAMILY_PICK = [
    "const unsigned request = d->legacy ? OOB_PERFCOUNTER_REQUEST_LEGACY : OOB_PERFCOUNTER_REQUEST;",
    "const unsigned ack = d->legacy ? OOB_PERFCOUNTER_ACK_LEGACY : OOB_PERFCOUNTER_ACK;",
    "const unsigned clear = d->legacy ? OOB_PERFCOUNTER_CLEAR_LEGACY : OOB_PERFCOUNTER_CLEAR;",
]

TEST_PINS = [
    ("stamp.ticks == UINT64_C(0x0000000789abcdef)", "the value the counter answered"),
    ("stamp.retries == 2u", "the rollover that cost one retry"),
    ("stamp.ticks == UINT64_C(0x00000008fffffff0)", "the value after the rollover"),
    ("Sdm845GmuReadTimestamp(&unsettled, &stamp) == Sdm845GmuTimeout", "a counter that never settles"),
    ("stamp.retries == 8u", "the attempt count the timeout reports"),
    ("fake.perfcounter_never_ack = 1u", "a GMU that never answers the request"),
    ("stamp.oob_polls == 100u", "the polls the unanswered request took"),
    ("fake.core[GMU_HOST2GMU_INTR_SET] == (1u << OOB_PERFCOUNTER_CLEAR)", "the newer clear bit"),
    ("Sdm845GmuReadTimestamp(0, &stamp) == Sdm845GmuArgument", "a null device"),
    ("Sdm845GmuReadTimestamp(&device, 0) == Sdm845GmuArgument", "a null result"),
    ("Sdm845GmuReadTimestamp(&device, &stamp) == Sdm845GmuPoisoned", "a poisoned device"),
    ("Sdm845GmuReadTimestamp(&failing, &stamp) == Sdm845GmuIoError", "a read that fails inside the bracket"),
]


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


def function_body(text: str, name: str) -> str:
    """The body of a top-level C function, from its opening brace to the matching one."""
    start = text.find(name)
    if start < 0:
        return ""
    brace = text.find("{", start)
    if brace < 0:
        return ""
    depth = 0
    for index in range(brace, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return text[brace : index + 1]
    return ""


def check_declarations(module: str, problems: list[str]) -> None:
    values = constants(strip_comments(module))
    for name, want in COUNTER_DWORDS.items():
        got = values.get(name)
        if got is None:
            fail(problems, f"{name} is not declared in package/Sdm845Gmu.c")
        elif f"0x{got:04x}" != want:
            fail(problems, f"{name} is 0x{got:04x} in package/Sdm845Gmu.c, a6xx_gmu.xml.h says {want}")
    for name, want in OOB_BITS.items():
        got = values.get(name)
        if got is None:
            fail(problems, f"{name} is not declared in package/Sdm845Gmu.c")
        elif got != want:
            fail(problems, f"{name} is {got}, a6xx_gmu_oob_bits says {want}")
    name, want = RETRIES
    got = values.get(name)
    if got is None:
        fail(problems, f"{name} is not declared in package/Sdm845Gmu.c")
    elif got != want:
        fail(problems, f"{name} is {got}, the driver's TimerRetries is {want}")


def check_bracket(module: str, problems: list[str]) -> None:
    body = squash(strip_comments(function_body(module, "Sdm845GmuReadTimestamp")))
    if not body:
        fail(problems, "package/Sdm845Gmu.c has no Sdm845GmuReadTimestamp")
        return
    for needle in FAMILY_PICK:
        if squash(needle) not in body:
            fail(problems, "the read does not pick its out-of-band bits by family: " + needle)
    if squash(SET_OOB) not in body:
        fail(
            problems,
            "the read does not run set_oob with the family's pair; a6xx_gmu_get_timestamp brackets the counter "
            "read with GMU_OOB_PERFCOUNTER_SET, and a timestamp outside that request is a number nobody measured",
        )
        return
    # The request has to come first: a read before set_oob is a read outside the bracket.
    request_at = body.find(squash(SET_OOB))
    read_at = body.find("core_read(d, GMU_ALWAYS_ON_COUNTER_H")
    if read_at < 0:
        fail(problems, "the read does not read GMU_ALWAYS_ON_COUNTER_H")
    elif read_at < request_at:
        fail(problems, "the counter is read before the perfcounter request, so the value is not a measurement")


def check_sequence(module: str, problems: list[str]) -> None:
    body = squash(strip_comments(function_body(module, "Sdm845GmuReadTimestamp")))
    if not body:
        return
    order = [
        "core_read(d, GMU_ALWAYS_ON_COUNTER_H, &high_first",
        "core_read(d, GMU_ALWAYS_ON_COUNTER_L, &low",
        "core_read(d, GMU_ALWAYS_ON_COUNTER_H, &high_second",
    ]
    positions = [body.find(needle) for needle in order]
    if min(positions) < 0:
        fail(problems, "the read is not high, low, high; a single high read cannot see a rollover")
    elif positions != sorted(positions):
        fail(problems, "the read is not high, low, high; the two high reads have to bracket the low one")
    if "if (high_first != high_second) continue;" not in body:
        fail(
            problems,
            "the two high words are not compared, so a rollover between them is accepted as a value",
        )
    if "r->ticks = ((uint64_t)high_second << 32) | (uint64_t)low;" not in body:
        fail(problems, "the value is not assembled as (high << 32) | low")
    if "attempt < TIMESTAMP_RETRIES" not in body:
        fail(problems, "the retry loop is not bounded by TIMESTAMP_RETRIES")
    clear_at = body.find("1u << clear")
    if clear_at < 0 or "GMU_HOST2GMU_INTR_SET" not in body[: clear_at + 1]:
        fail(problems, "the clear is not written through HOST2GMU_INTR_SET, which is the request register")
    elif body.find("core_read(d, GMU_ALWAYS_ON_COUNTER_H") > clear_at:
        fail(problems, "the clear goes out before the read, so the read is outside the bracket")


def check_refusals(module: str, problems: list[str]) -> None:
    body = squash(strip_comments(function_body(module, "Sdm845GmuReadTimestamp")))
    if not body:
        return
    if "d->poisoned || d->hfi.poisoned" not in body:
        fail(
            problems,
            "a poisoned device is not refused; a GMU whose firmware stopped answering must not be asked for a "
            "timestamp and reported as if it had one",
        )
    poison_at = body.find("d->poisoned || d->hfi.poisoned")
    request_at = body.find(squash(SET_OOB))
    if request_at >= 0 and poison_at > request_at:
        fail(problems, "the poisoned check runs after the request; it has to refuse before touching the GMU")


def check_header(header: str, problems: list[str]) -> None:
    text = squash(header)
    if "Sdm845GmuStatus Sdm845GmuReadTimestamp(Sdm845GmuDevice *, Sdm845GmuTimestampResult *);" not in text:
        fail(problems, "package/Sdm845Gmu.h does not declare Sdm845GmuReadTimestamp")
    for field in ("request_status", "oob_polls", "oob_info", "low", "high", "retries", "ticks"):
        if not re.search(rf"\b{field}\b", text):
            fail(problems, f"Sdm845GmuTimestampResult does not carry {field}")


def check_unit_test(test: str, problems: list[str]) -> None:
    body = squash(strip_comments(test))
    if "Sdm845GmuReadTimestamp" not in body:
        fail(problems, "package/test_sdm845gmu.c never calls Sdm845GmuReadTimestamp")
    for needle, what in TEST_PINS:
        if squash(needle) not in body:
            fail(problems, f"package/test_sdm845gmu.c does not pin {what}")
    if "expect_read_timestamp();" not in body:
        fail(problems, "package/test_sdm845gmu.c defines the timestamp case but main never runs it")


# The driver's own bracket. The same numbers, reached through a different window: the
# counter lives in the GMU core block the board already maps, and the request and answer
# registers are in the same block, so one handle serves all three.
DRIVER_REGISTERS = {
    "TimerHost2GmuIntrSet": "0x5194u * 4u",
    "TimerGmu2HostIntrInfo": "0x5192u * 4u",
}
DRIVER_BITS = {
    "TimerPerfRequestLegacy": 17,
    "TimerPerfAckLegacy": 25,
    "TimerPerfClearLegacy": 25,
    "TimerPerfRequest": 28,
    "TimerPerfAck": 30,
    "TimerPerfClear": 29,
}
DRIVER_TEST_PINS = [
    ("timer.attachGmu(&gmu)==kIOReturnNotReady", "attachGmu refusing before attach"),
    ("timer.attachGmu(nullptr)==kIOReturnBadArgument", "a null GMU handle"),
    ("gmu_peer.last_value==(1u<<25)", "the legacy clear bit"),
    ("gmu_peer.last_value==(1u<<29)", "the newer clear bit"),
    ("gmu_peer.waits==100", "the whole wait when the GMU never answers"),
    ("peer.reads==0", "that an unanswered request reads no counter"),
]


def check_driver(driver: str, header: str, test: str, problems: list[str]) -> None:
    text = squash(strip_comments(driver))
    for name, value in DRIVER_REGISTERS.items():
        if not re.search(rf"{name}\s*=\s*{re.escape(value)}", text):
            fail(problems, f"the driver does not address {name} as {value}, which is the GMU core dword times four")
    for name, bit in DRIVER_BITS.items():
        if not re.search(rf"{name}\s*=\s*{bit}u", text):
            fail(problems, f"the driver does not carry {name} = {bit}u, so one family's request is missing")
    if "source_==NativeAdrenoTimeGmu && gmu_.write32!=nullptr" not in text:
        fail(
            problems,
            "the bracket is not conditional on the GMU source and a bound handle; the CP counter is not behind a "
            "switchable domain and must not be bracketed",
        )
    request_at = text.find("1u<<request")
    ack_at = text.find("info&(1u<<ack)")
    read_at = text.find("io_.read32(io_.cookie,high")
    # The clear appears twice: once on the unanswered-request path, which returns before
    # the read, and once after the loop. The rule is about the last one.
    clear_at = text.rfind("1u<<clear")
    if request_at < 0:
        fail(problems, "the driver never writes the perfcounter request")
    if ack_at < 0:
        fail(problems, "the driver never waits for the perfcounter answer")
    if read_at < 0:
        fail(problems, "the driver never reads the counter")
    if clear_at < 0:
        fail(problems, "the driver never clears the perfcounter request")
    if request_at >= 0 and ack_at >= 0 and request_at > ack_at:
        fail(problems, "the answer is awaited before the request is written")
    if ack_at >= 0 and read_at >= 0 and ack_at > read_at:
        fail(problems, "the counter is read before the answer arrives, so the read is outside the bracket")
    if read_at >= 0 and clear_at >= 0 and clear_at < read_at:
        fail(problems, "the clear goes out before the read")
    if "if(!answered)" not in text:
        fail(problems, "an unanswered request is not detected, so a silent GMU still yields a timestamp")
    if "return kIOReturnTimeout;" not in text:
        fail(problems, "an unanswered request does not report a timeout")
    header_text = squash(strip_comments(header))
    if "struct NativeAdrenoTimeGmuIo {" not in header_text:
        fail(problems, "NativeAdrenoTimer.h does not define the GMU handle")
    for field in ("read32", "write32", "wait_us", "legacy"):
        if not re.search(rf"\b{field}\b", header_text):
            fail(problems, f"the GMU handle does not carry {field}")
    if "IOReturn attachGmu(const NativeAdrenoTimeGmuIo *" not in header_text:
        fail(problems, "NativeAdrenoTimer does not declare attachGmu")
    test_text = squash(strip_comments(test))
    for needle, what in DRIVER_TEST_PINS:
        if squash(needle) not in test_text:
            fail(problems, f"drivers/Adreno650/tests/test_timer.cpp does not pin {what}")




GPU_HALF_HANDLE = (
    "if(!config->gmu.write32 && (config->gmu.read32 || config->gmu.wait_us || config->gmu.cookie))",
)
GPU_TEST_PINS = (
    "u.gmu={&bracket,bracket_read32,bracket_write32,bracket_wait_us,1u};",
    "bracket.never_ack=true;",
)


def check_gpu_config(driver: str, header: str, test: str, problems: list[str]) -> None:
    """The bracket is only reachable if a config can carry the handle, and only
    half a handle is worse than none: a reader without a writer polls a domain
    nobody asked to wake."""
    if "NativeAdrenoTimeGmuIo gmu;" not in strip_comments(header):
        fail(problems, "NativeAdrenoGpuConfig has no gmu field, so attachGmu() has no caller")
    for needle in GPU_HALF_HANDLE:
        if needle not in squash(driver):
            fail(problems, "the GPU start does not refuse a half GMU handle")
    if "timer_.attachGmu(&config->gmu)" not in squash(driver):
        fail(problems, "the GPU start never hands the GMU handle to the timer")
    if "if(config->gmu.write32) {" not in squash(driver):
        fail(problems, "the timer bracket is not conditional on the write direction")
    for needle in GPU_TEST_PINS:
        if needle not in test:
            fail(problems, f"test_gpu.cpp no longer pins {needle!r}")

def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--module", type=pathlib.Path, default=MODULE)
    parser.add_argument("--header", type=pathlib.Path, default=HEADER)
    parser.add_argument("--test", type=pathlib.Path, default=UNIT_TEST)
    parser.add_argument("--quiet", action="store_true")
    parser.add_argument("--driver", type=pathlib.Path, default=DRIVER)
    parser.add_argument("--driver-header", type=pathlib.Path, default=DRIVER_HEADER)
    parser.add_argument("--driver-test", type=pathlib.Path, default=DRIVER_TEST)
    parser.add_argument("--gpu", type=pathlib.Path, default=GPU)
    parser.add_argument("--gpu-header", type=pathlib.Path, default=GPU_HEADER)
    parser.add_argument("--gpu-test", type=pathlib.Path, default=GPU_TEST)
    args = parser.parse_args(argv)

    problems: list[str] = []
    module = args.module.read_text(encoding="utf-8")
    header = args.header.read_text(encoding="utf-8")
    test = args.test.read_text(encoding="utf-8")
    check_declarations(module, problems)
    check_bracket(module, problems)
    check_sequence(module, problems)
    check_refusals(module, problems)
    check_header(header, problems)
    check_unit_test(test, problems)
    check_driver(
        args.driver.read_text(encoding="utf-8"),
        args.driver_header.read_text(encoding="utf-8"),
        args.driver_test.read_text(encoding="utf-8"),
        problems,
    )
    check_gpu_config(
        args.gpu.read_text(encoding="utf-8"),
        args.gpu_header.read_text(encoding="utf-8"),
        args.gpu_test.read_text(encoding="utf-8"),
        problems,
    )

    for problem in problems:
        print(f"FAIL {problem}")
    if problems:
        return 1
    if not args.quiet:
        print(
            "ok: the timestamp is read the way a6xx_gmu_get_timestamp reads it -- the counter's two dwords at "
            "GMU dwords 0x5088/0x5089 are taken high, low, high inside a GMU_OOB_PERFCOUNTER_SET request (17/25 on "
            "this a630, 28/30 on a newer GMU), a rollover costs a retry instead of a value, the clear goes out "
            "through HOST2GMU_INTR_SET whatever the read returned, and a poisoned device is refused before the "
            "request -- and the driver's own timer sends the same request through HOST2GMU_INTR_SET before it "
            "touches the counter, waits for the answer, reads the counter only inside it, clears it either way and "
            "leaves the CP counter unbracketed -- and NativeAdrenoGpuConfig carries the handle "
            "the bracket needs, refusing half of one before the board is touched"
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())
