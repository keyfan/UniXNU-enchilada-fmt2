#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the UFS host module to the driver it was written from.

drivers/ufs/core/ufshcd.c and include/ufs/ufshci.h decide what every number in
package/Sdm845Ufs.h means.  A register offset that is one word out, an
interrupt bit that names the wrong completion, a slot count read without the
"+ 1" the driver applies to CAP, or a UTRD field written at the wrong offset
all produce the same thing on hardware: a controller that never answers.  This
check pins the constants against the driver's table and then watches the shape
of the code that uses them.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOC = ROOT.parent / "UniXNU-sdm845-common"
HEADER = ROOT / "package" / "Sdm845Ufs.h"
MODULE = ROOT / "package" / "Sdm845Ufs.c"
TEST = ROOT / "package" / "test_sdm845ufs.c"
BUILD = ROOT / "scripts" / "build-enchilada-gmu.py"
DTS = SOC / "dts" / "sdm845.dtsi"

# include/ufs/ufshci.h, REG_* offsets.
REGISTERS = {
    "SDM845_UFS_REG_CAPABILITIES": 0x00,
    "SDM845_UFS_REG_INTERRUPT_STATUS": 0x20,
    "SDM845_UFS_REG_INTERRUPT_ENABLE": 0x24,
    "SDM845_UFS_REG_CONTROLLER_STATUS": 0x30,
    "SDM845_UFS_REG_CONTROLLER_ENABLE": 0x34,
    "SDM845_UFS_REG_UIC_ERROR_CODE_PHY_ADAPTER_LAYER": 0x38,
    "SDM845_UFS_REG_UTRL_BASE_L": 0x50,
    "SDM845_UFS_REG_UTRL_BASE_H": 0x54,
    "SDM845_UFS_REG_UTRL_DOORBELL": 0x58,
    "SDM845_UFS_REG_UTRL_CLEAR": 0x5C,
    "SDM845_UFS_REG_UTRL_RUN_STOP": 0x60,
    "SDM845_UFS_REG_UIC_COMMAND": 0x90,
    "SDM845_UFS_REG_UIC_ARG_1": 0x94,
    "SDM845_UFS_REG_UIC_ARG_2": 0x98,
    "SDM845_UFS_REG_UIC_ARG_3": 0x9C,
}

# include/ufs/ufshci.h, the bits this module looks at.
BITS = {
    "SDM845_UFS_CAP_SLOTS_MASK": 0x1F,
    "SDM845_UFS_IS_UTP_TRANSFER_COMPLETE": 0x1,
    "SDM845_UFS_IS_UIC_ERROR": 0x4,
    "SDM845_UFS_IS_UIC_COMMAND_COMPLETE": 0x400,
    "SDM845_UFS_IS_FATAL_MASK": 0x70804,
    "SDM845_UFS_HCS_DEVICE_PRESENT": 0x1,
    "SDM845_UFS_HCS_UTRL_READY": 0x2,
    "SDM845_UFS_HCS_UTMRL_READY": 0x4,
    "SDM845_UFS_HCS_UIC_COMMAND_READY": 0x8,
    "SDM845_UFS_HCS_READY_MASK": 0xE,
    "SDM845_UFS_HCE_ENABLE": 0x1,
    "SDM845_UFS_HCE_DISABLE": 0x0,
    "SDM845_UFS_RUN_STOP_ENABLE": 0x1,
    "SDM845_UFS_UIC_RESULT_MASK": 0xFF,
}

# ufshcd_hba_execute_hce() / ufshcd_hba_stop() / ufshcd_link_startup(): the
# driver's own wait and retry numbers.  These are not tuning knobs.
TIMING = {
    "SDM845_UFS_HCE_SETTLE_US": 1000,
    "SDM845_UFS_HCE_TOLERANCE_US": 100,
    "SDM845_UFS_HCE_POLLS": 50,
    "SDM845_UFS_HCE_STOP_POLLS": 10,
    "SDM845_UFS_HCE_STOP_POLL_US": 1,
    "SDM845_UFS_LINK_STARTUP_RETRIES": 3,
}

# include/ufs/ufshci.h, the UIC opcodes.
UIC = {
    "SDM845_UFS_UIC_DME_GET": 0x01,
    "SDM845_UFS_UIC_DME_SET": 0x02,
    "SDM845_UFS_UIC_DME_PEER_GET": 0x03,
    "SDM845_UFS_UIC_DME_PEER_SET": 0x04,
    "SDM845_UFS_UIC_LINK_STARTUP": 0x16,
}

# include/ufs/ufs.h and struct utp_transfer_req_desc: sizes and field offsets.
GEOMETRY = {
    "SDM845_UFS_UPIU_HEADER_SIZE": 12,
    "SDM845_UFS_UPIU_REQUEST_SIZE": 32,
    "SDM845_UFS_UTRD_SIZE": 32,
    "SDM845_UFS_UCD_COMMAND_OFFSET": 0,
    "SDM845_UFS_UCD_RESPONSE_OFFSET": 512,
    "SDM845_UFS_UCD_PRDT_OFFSET": 1024,
    "SDM845_UFS_UCD_SIZE": 2048,
    "SDM845_UFS_UTRD_CCI": 0,
    "SDM845_UFS_UTRD_EHS_LENGTH": 1,
    "SDM845_UFS_UTRD_CONTROL": 3,
    "SDM845_UFS_UTRD_DESC_BASE": 16,
    "SDM845_UFS_UTRD_RESPONSE_LENGTH": 24,
    "SDM845_UFS_UTRD_RESPONSE_OFFSET": 26,
    "SDM845_UFS_UTRD_PRDT_LENGTH": 28,
    "SDM845_UFS_UTRD_PRDT_OFFSET": 30,
    "SDM845_UFS_UTRD_OCS": 8,
    "SDM845_UFS_UPIU_TRANSACTION_NOP_OUT": 0x00,
    "SDM845_UFS_UPIU_TRANSACTION_NOP_IN": 0x20,
    "SDM845_UFS_UPIU_TRANSACTION_COMMAND": 0x01,
    "SDM845_UFS_UPIU_TRANSACTION_RESPONSE": 0x21,
    "SDM845_UFS_UPIU_TRANSACTION_REJECT": 0x3F,
    "SDM845_UFS_UPIU_FLAGS_NONE": 0x00,
    "SDM845_UFS_UPIU_FLAGS_READ": 0x40,
    "SDM845_UFS_UPIU_CMD_SET_TYPE_SCSI": 0x0,
    "SDM845_UFS_UPIU_CMD_LENGTH": 12,
    "SDM845_UFS_UPIU_CDB_OFFSET": 16,
    "SDM845_UFS_UPIU_CDB_SIZE": 16,
    "SDM845_UFS_CDB_READ10": 0x28,
    "SDM845_UFS_CDB_READ10_LBA": 2,
    "SDM845_UFS_CDB_READ10_LENGTH": 7,
    "SDM845_UFS_SECTOR_SIZE": 512,
    "SDM845_UFS_MAX_READ_SECTORS": 128,
    "SDM845_UFS_RESPONSE_RESIDUAL_OFFSET": 12,
    "SDM845_UFS_PRDT_ENTRY_SIZE": 16,
    "SDM845_UFS_PRDT_ADDR": 0,
    "SDM845_UFS_PRDT_RESERVED": 8,
    "SDM845_UFS_PRDT_SIZE": 12,
    "SDM845_UFS_PRDT_DATA_BYTE_COUNT_MAX": 262144,
    "SDM845_UFS_PRDT_ENTRIES_ONE": 1,
    "SDM845_UFS_PRDT_OFFSET_DWORDS": 256,
    "SDM845_UFS_RESPONSE_OFFSET_DWORDS": 128,
    "SDM845_UFS_RESPONSE_LENGTH_DWORDS": 128,
    "SDM845_UFS_DIR_NONE": 0x0,
    "SDM845_UFS_DIR_DEVICE_TO_HOST": 0x2,
    "SDM845_UFS_UTRD_CONTROL_READ": 0x14,
    "SDM845_UFS_CMD_TYPE_SCSI": 0x0,
    "SDM845_UFS_CMD_TYPE_UFS": 0x1,
    "SDM845_UFS_OCS_SUCCESS": 0x0,
    "SDM845_UFS_OCS_INVALID_COMMAND_STATUS": 0xF,
    "SDM845_UFS_UPIU_TRANSACTION_QUERY_REQ": 0x16,
    "SDM845_UFS_UPIU_TRANSACTION_QUERY_RSP": 0x36,
    "SDM845_UFS_UPIU_FUNC_OFFSET": 5,
    "SDM845_UFS_UPIU_QUERY_FUNC_READ": 0x01,
    "SDM845_UFS_UPIU_QUERY_OFFSET": 12,
    "SDM845_UFS_QUERY_OSF_SIZE": 20,
    "SDM845_UFS_QUERY_OPCODE_READ_DESC": 0x01,
    "SDM845_UFS_QUERY_IDN_DEVICE": 0x00,
    "SDM845_UFS_QUERY_LENGTH_OFFSET": 6,
    "SDM845_UFS_QUERY_DESC_MAX_SIZE": 255,
    "SDM845_UFS_QUERY_DESC_MIN_SIZE": 2,
    "SDM845_UFS_QUERY_RESPONSE_OFFSET": 32,
    "SDM845_UFS_DESC_LENGTH_OFFSET": 0x0,
    "SDM845_UFS_DESC_TYPE_OFFSET": 0x01,
    "SDM845_UFS_DEVICE_DESC_TYPE": 0x01,
    "SDM845_UFS_DEVICE_DESC_NUM_LU": 0x06,
    "SDM845_UFS_DEVICE_DESC_SPEC_VER": 0x10,
    "SDM845_UFS_DEVICE_DESC_MANF_ID": 0x18,
    "SDM845_UFS_UTRD_CONTROL_NOP": 0x10,
}

# The response and PRDT dwords ufshcd_host_memory_configure() writes into each
# UTRD for the standard 2 KiB command descriptor.
UCD_RESPONSE_DWORD = 128
UCD_PRDT_DWORD = 256


def mask_comments(text: str) -> str:
    """Replace comment bodies with spaces, keeping every offset."""
    out = list(text)
    index = 0
    length = len(text)
    while index < length:
        if text.startswith("/*", index):
            end = text.find("*/", index + 2)
            end = length if end < 0 else end + 2
            for pos in range(index, end):
                if out[pos] != "\n":
                    out[pos] = " "
            index = end
        elif text.startswith("//", index):
            end = text.find("\n", index)
            end = length if end < 0 else end
            for pos in range(index, end):
                out[pos] = " "
            index = end
        else:
            index += 1
    return "".join(out)


def macro_bodies(text: str) -> dict[str, str]:
    """Map each object-like macro to its right-hand side, joined over continuations."""
    joined = re.sub(r"\\\n\s*", " ", mask_comments(text))
    bodies: dict[str, str] = {}
    pattern = re.compile(r"^#define\s+(SDM845_UFS_\w+)\s+(.+)$", re.M)
    for match in pattern.finditer(joined):
        bodies.setdefault(match.group(1), match.group(2).strip())
    return bodies


def balanced(text: str) -> bool:
    """True when every parenthesis in the text is closed inside it."""
    depth = 0
    for character in text:
        if character == "(":
            depth += 1
        elif character == ")":
            depth -= 1
            if depth < 0:
                return False
    return depth == 0


def evaluate(body: str, bodies: dict[str, str], depth: int = 0) -> int | None:
    """Evaluate a macro body made of integer literals, macros, ORs and shifts."""
    if depth > 8:
        return None
    body = body.strip()
    while body.startswith("(") and body.endswith(")") and balanced(body[1:-1]):
        body = body[1:-1].strip()
    literal = re.fullmatch(r"(0x[0-9a-fA-F]+|\d+)[uU]?", body)
    if literal:
        return int(literal.group(1), 0)
    if re.fullmatch(r"SDM845_UFS_\w+", body):
        if body not in bodies:
            return None
        return evaluate(bodies[body], bodies, depth + 1)
    if "|" not in body:
        shift = re.fullmatch(r"(.+?)\s*(>>|<<)\s*(\d+)", body)
        if shift is not None:
            left = evaluate(shift.group(1), bodies, depth + 1)
            if left is None:
                return None
            amount = int(shift.group(3), 0)
            return left >> amount if shift.group(2) == ">>" else left << amount
    total = 0
    for term in body.split("|"):
        value = evaluate(term, bodies, depth + 1)
        if value is None:
            return None
        total |= value
    return total


def defines(text: str) -> dict[str, int]:
    """Read every SDM845_UFS_* macro as an integer, following simple compositions."""
    bodies = macro_bodies(mask_comments(text))
    values: dict[str, int] = {}
    for name in bodies:
        value = evaluate(bodies[name], bodies)
        if value is not None:
            values[name] = value
    return values


def check_constants(values: dict[str, int], problems: list[str]) -> int:
    checked = 0
    for table in (REGISTERS, BITS, UIC, GEOMETRY, TIMING):
        for name, expected in table.items():
            if name not in values:
                problems.append(f"{name} is not defined as a plain integer")
                continue
            checked += 1
            if values[name] != expected:
                problems.append(f"{name} is {values[name]:#x}, the driver has {expected:#x}")
    return checked


def check_fatal_mask(values: dict[str, int], problems: list[str]) -> None:
    fatal = values.get("SDM845_UFS_IS_FATAL_MASK", 0)
    completion = values.get("SDM845_UFS_IS_UIC_COMMAND_COMPLETE", 0)
    transfer = values.get("SDM845_UFS_IS_UTP_TRANSFER_COMPLETE", 0)
    for bit, name in ((completion, "the UIC completion bit"), (transfer, "the transfer completion bit")):
        if fatal & bit:
            problems.append(f"the fatal mask {fatal:#x} includes {name}")
    for name in ("SDM845_UFS_IS_UIC_ERROR",):
        if not fatal & values.get(name, 0):
            problems.append(f"the fatal mask {fatal:#x} ignores {name}")
    for bit, name in ((0x800, "DEVICE_FATAL_ERROR"), (0x10000, "CONTROLLER_FATAL_ERROR"),
                      (0x20000, "SYSTEM_BUS_FATAL_ERROR"), (0x40000, "CRYPTO_ENGINE_FATAL_ERROR")):
        if not fatal & bit:
            problems.append(f"the fatal mask {fatal:#x} ignores {name} ({bit:#x})")


def check_ready_mask(values: dict[str, int], problems: list[str]) -> None:
    mask = values.get("SDM845_UFS_HCS_READY_MASK", 0)
    wanted = (values.get("SDM845_UFS_HCS_UTRL_READY", 0) | values.get("SDM845_UFS_HCS_UTMRL_READY", 0)
              | values.get("SDM845_UFS_HCS_UIC_COMMAND_READY", 0))
    if mask != 0xE or wanted != 0xE:
        problems.append(f"the ready mask is {mask:#x} over UTRL/UTMR/UIC bits {wanted:#x}, "
                        f"the driver's UFSHCD_STATUS_READY is 0xe")


def check_cap_rule(module: str, problems: list[str]) -> None:
    if "(capabilities & SDM845_UFS_CAP_SLOTS_MASK) + 1u" not in module:
        problems.append("Sdm845UfsInit does not add one to CAP's slot field the way ufshcd_init does")
    if "config->slot >= slots" not in module:
        problems.append("Sdm845UfsInit does not refuse a slot past the controller's count")


def function_body(text: str, name: str) -> str:
    """Return the body of the first definition of name(...) in text."""
    match = re.search(rf"^[A-Za-z][\w \*]*\b{re.escape(name)}\(", text, re.M)
    if match is None:
        return ""
    open_brace = text.find("{", match.end())
    if open_brace < 0:
        return ""
    body = node_body(text, open_brace)
    return body


def check_hce(module: str, problems: list[str]) -> None:
    """HCE is turned on in one place, and that place is Sdm845UfsStartController."""
    start = function_body(module, "Sdm845UfsStartController")
    if "SDM845_UFS_REG_CONTROLLER_ENABLE" not in start:
        problems.append("Sdm845UfsStartController never writes the controller enable register")
    for probe, why in (("SDM845_UFS_HCE_ENABLE", "the enable value"),
                       ("SDM845_UFS_HCE_DISABLE", "stopping a controller that is already on"),
                       ("SDM845_UFS_HCE_SETTLE_US", "the hba_enable_delay_us settle before the read"),
                       ("SDM845_UFS_HCE_POLLS", "the fifty reads of the enable bit"),
                       ("SDM845_UFS_HCE_STOP_POLLS", "the ten reads ufshcd_hba_stop waits")):
        if probe not in start:
            problems.append(f"Sdm845UfsStartController does not use {probe}: {why}")
    for other in ("Sdm845UfsInit", "Sdm845UfsLinkStartup", "Sdm845UfsNopOut", "Sdm845UfsUicCommand"):
        body = function_body(module, other)
        if "SDM845_UFS_HCE_ENABLE" in body or "SDM845_UFS_REG_CONTROLLER_ENABLE" in body:
            problems.append(f"{other} writes the controller enable register; only "
                            f"Sdm845UfsStartController owns HCE")
    if "SDM845_UFS_REG_CONTROLLER_ENABLE" in module.replace(start, ""):
        problems.append("a literal read or write of the controller enable register happens outside "
                        "Sdm845UfsStartController")


def check_link_startup(module: str, test: str, problems: list[str]) -> None:
    body = function_body(module, "Sdm845UfsLinkStartup")
    if body == "":
        problems.append("the module has no Sdm845UfsLinkStartup")
        return
    if "Sdm845UfsUicCommand(config, SDM845_UFS_UIC_LINK_STARTUP, 0u, 0u, 0u, result)" not in body:
        problems.append("link startup is not one UIC command with no arguments")
    if "SDM845_UFS_HCS_DEVICE_PRESENT" not in body or "Sdm845UfsNoDevice" not in body:
        problems.append("link startup does not report the device the interconnect layer did not find")
    if "SDM845_UFS_REG_UIC_ERROR_CODE_PHY_ADAPTER_LAYER" not in body:
        problems.append("link startup does not read UECPA once, to clear the line reset's leftover error")
    if "SDM845_UFS_LINK_STARTUP_RETRIES" not in body:
        problems.append("link startup does not use the driver's DME_LINKSTARTUP_RETRIES budget")
    if "Sdm845UfsStartController(config, result)" not in body:
        problems.append("link startup never restarts the controller between attempts")
    if "Sdm845UfsUicFailed" not in body or "Sdm845UfsTimeout" not in body:
        problems.append("link startup retries only some of the failures the driver retries")
    if "CHECK_EQ(Sdm845UfsLinkStartup(&config, &result), Sdm845UfsSuccess);" not in test:
        problems.append("the test never runs a link startup to completion")
    if "1u + SDM845_UFS_LINK_STARTUP_RETRIES" not in test:
        problems.append("the test does not count the attempts a failing link startup makes")


def check_polls(module: str, problems: list[str]) -> None:
    for probe in ("SDM845_UFS_REG_INTERRUPT_STATUS", "SDM845_UFS_REG_CONTROLLER_STATUS"):
        if probe not in module:
            problems.append(f"the module never polls {probe}")
    if "SDM845_UFS_IS_FATAL_MASK" not in module:
        problems.append("the completion poll does not look at the fatal bits")


def check_nop(module: str, test: str, problems: list[str]) -> None:
    body = function_body(module, "Sdm845UfsNopOut")
    if body == "":
        problems.append("the module has no Sdm845UfsNopOut")
        return
    ring = function_body(module, "ring_and_wait")
    if "1u << config->slot" not in ring:
        problems.append("the ring helper does not ring the slot's doorbell bit")
    if "ring_and_wait(config, result)" not in body:
        problems.append("Sdm845UfsNopOut does not submit through the shared ring helper")
    read = function_body(module, "Sdm845UfsRead")
    if "ring_and_wait(config, result)" not in read:
        problems.append("Sdm845UfsRead does not submit through the shared ring helper")
    if "(uint8_t)SDM845_UFS_UTRD_CONTROL_NOP" not in body:
        problems.append("the request descriptor's control byte is not the UFS storage command type")
    for probe, where in (("SDM845_UFS_UCD_RESPONSE_OFFSET >> 2", "the response UPIU dword offset"),
                         ("SDM845_UFS_UCD_PRDT_OFFSET >> 2", "the PRDT dword offset")):
        if probe not in body:
            problems.append(f"the request descriptor does not carry {where}")
    if "SDM845_UFS_UTRD_DESC_BASE" not in body:
        problems.append("the request descriptor has no command descriptor address")
    if "utrd[SDM845_UFS_UTRD_OCS] = SDM845_UFS_OCS_INVALID_COMMAND_STATUS" not in body:
        problems.append("the request descriptor is not marked invalid before the doorbell")
    if "CHECK_EQ(utrd[SDM845_UFS_UTRD_CONTROL], 0x10u)" not in test:
        problems.append("the test does not pin the control byte the module writes")


def check_read(module: str, test: str, problems: list[str]) -> None:
    body = function_body(module, "Sdm845UfsRead")
    if body == "":
        problems.append("the module has no Sdm845UfsRead")
        return
    if "SDM845_UFS_PRDT_SIZE, bytes - 1u" not in body:
        problems.append("the PRDT's data byte count is not zero based, as the spec and "
                        "ufshcd_sgl_to_prdt() define it")
    elif "SDM845_UFS_PRDT_SIZE, bytes)" in body:
        problems.append("the PRDT's data byte count is not zero based, as the spec and "
                        "ufshcd_sgl_to_prdt() define it")
    if "(uint16_t)SDM845_UFS_PRDT_ENTRIES_ONE" not in body:
        problems.append("the request descriptor does not count PRDT entries")
    if "SDM845_UFS_UTRD_CONTROL_READ" not in body:
        problems.append("the read's control byte does not say device to host")
    for refusal in ("sectors == 0u", "SDM845_UFS_MAX_READ_SECTORS", "(data_address & 0x3u)"):
        if refusal not in body:
            problems.append(f"the read does not refuse {refusal}")
    if "response[SDM845_UFS_RESPONSE_RESIDUAL_OFFSET] << 24" not in body:
        problems.append("the read never reads the residual transfer count")
    if "Sdm845UfsShortTransfer" not in body:
        problems.append("the read treats a short transfer as a success")
    if "Sdm845UfsReadUpiu(" not in body:
        problems.append("the read does not build its UPIU with Sdm845UfsReadUpiu")
    if "le32_at(prdt, SDM845_UFS_PRDT_SIZE), 8u * SDM845_UFS_SECTOR_SIZE - 1u" not in test:
        problems.append("the test does not pin the zero-based PRDT byte count")
    if "utrd[SDM845_UFS_UTRD_CONTROL], SDM845_UFS_UTRD_CONTROL_READ" not in test:
        problems.append("the test does not pin the read's control byte")
    if "CHECK_EQ(upiu[SDM845_UFS_UPIU_CDB_OFFSET], SDM845_UFS_CDB_READ10);" not in test:
        problems.append("the test does not pin the READ(10) opcode it put in the CDB")


def check_query(module: str, test: str, problems: list[str]) -> None:
    body = function_body(module, "Sdm845UfsReadDescriptor")
    if body == "":
        problems.append("the module has no Sdm845UfsReadDescriptor")
        return
    upiu = function_body(module, "Sdm845UfsQueryUpiu")
    if upiu == "":
        problems.append("the module has no Sdm845UfsQueryUpiu")
        return
    if "SDM845_UFS_UPIU_TRANSACTION_QUERY_REQ" not in upiu:
        problems.append("the query UPIU's transaction code is not the query request")
    if "upiu[SDM845_UFS_UPIU_FUNC_OFFSET] = (uint8_t)SDM845_UFS_UPIU_QUERY_FUNC_READ;" not in upiu:
        problems.append("the query UPIU does not carry the standard read function")
    if "SDM845_UFS_QUERY_OPCODE_READ_DESC" not in upiu:
        problems.append("the query UPIU does not ask for a descriptor read")
    if "put16_be(upiu, SDM845_UFS_UPIU_QUERY_OFFSET + SDM845_UFS_QUERY_LENGTH_OFFSET" not in upiu:
        problems.append("the query UPIU's length field is not the big-endian bLength request")
    if "data[offset] = response[SDM845_UFS_QUERY_RESPONSE_OFFSET + offset];" not in body:
        problems.append("the descriptor is not read from the response UPIU's data segment")
    if ("if (segment < SDM845_UFS_QUERY_DESC_MIN_SIZE || segment > "
            "SDM845_UFS_QUERY_DESC_MAX_SIZE) {") not in body:
        problems.append("the answer's segment length is not held to the driver's two bounds")
    if "SDM845_UFS_QUERY_OPCODE_READ_DESC" not in body:
        problems.append("the answer's query opcode is not checked")
    if "SDM845_UFS_DESC_LENGTH_OFFSET" not in body:
        problems.append("the descriptor's own bLength is not compared with the segment")
    if ("        return Sdm845UfsBadDescriptor; /* bLength is the segment's own claim */"
            ) not in body:
        problems.append("a descriptor that disagrees with its own length is not reported")
    if "SDM845_UFS_DEVICE_DESC_MANF_ID" not in body or "SDM845_UFS_DEVICE_DESC_SPEC_VER" not in body:
        problems.append("the device descriptor's manufacturer and version are not reported")
    if "SDM845_UFS_DEVICE_DESC_TYPE" not in body:
        problems.append("the device descriptor's type byte is not checked")
    if "SDM845_UFS_UTRD_CONTROL_NOP" not in body:
        problems.append("the query request's descriptor does not say it carries no data")
    for probe, where in (("SDM845_UFS_UPIU_QUERY_OFFSET], SDM845_UFS_QUERY_OPCODE_READ_DESC",
                          "the query opcode the module writes"),
                         ("SDM845_UFS_UTRD_CONTROL_NOP", "the control byte the module writes"),
                         ("SDM845_UFS_DEVICE_DESC_MANF_ID + 1u", "the manufacturer id's low byte"),
                         ("Sdm845UfsBadDescriptor", "a descriptor whose bLength disagrees")):
        if probe not in test:
            problems.append(f"the test does not pin {where}")
    if "Sdm845UfsReadDescriptor(&config, SDM845_UFS_QUERY_IDN_DEVICE" not in test:
        problems.append("the test never reads the device descriptor")


def node_body(text: str, start: int) -> str:
    depth = 0
    index = start
    while index < len(text):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return text[start:index]
        index += 1
    return ""


def check_tree(problems: list[str]) -> None:
    text = DTS.read_text(encoding="utf-8")
    masked = mask_comments(text)
    controller = re.search(r"\bufshc:\s*ufs@([0-9a-fA-F]+)\s*\{", masked)
    if controller is None:
        problems.append("the SoC device tree declares no ufshc node")
        return
    body = node_body(masked, controller.end() - 1)
    if "interrupts = <0x0 265 0x4>;" not in body:
        problems.append("ufshc's interrupt specifier is not the measured <0 265 4>")
    if "iommus = <&apps_smmu 0x100 0xf>;" not in body:
        problems.append("ufshc has no SMMU stream for its own descriptors")
    if "phys = <&ufsphy>;" not in body:
        problems.append("ufshc is not linked to the PHY the module's lanes belong to")


def check_build(problems: list[str]) -> None:
    text = BUILD.read_text(encoding="utf-8")
    block = text.split("SOURCES = [", 1)[-1].split("]", 1)[0] if "SOURCES = [" in text else ""
    if "Sdm845Ufs.c" not in block:
        problems.append("scripts/build-enchilada-gmu.py does not compile package/Sdm845Ufs.c")


def main() -> int:
    problems: list[str] = []
    header = HEADER.read_text(encoding="utf-8")
    module = MODULE.read_text(encoding="utf-8")
    test = TEST.read_text(encoding="utf-8")

    values = defines(header)
    checked = check_constants(values, problems)
    check_fatal_mask(values, problems)
    check_ready_mask(values, problems)
    check_cap_rule(module, problems)
    check_hce(module, problems)
    check_polls(module, problems)
    check_nop(module, test, problems)
    check_read(module, test, problems)
    check_query(module, test, problems)
    check_link_startup(module, test, problems)
    check_tree(problems)
    check_build(problems)

    if problems:
        for problem in problems:
            print(f"FAIL: {problem}")
        return 1
    print(f"ok: package/Sdm845Ufs.h's {checked} register, bit, opcode, geometry and timing "
          f"constants are the driver's, the module derives the slot count as (CAP & 0x1f) + 1, "
          f"HCE is written only by Sdm845UfsStartController (1000 us settle, fifty reads, ten "
          f"reads to stop), link startup is one unargumented UIC command retried "
          f"{TIMING['SDM845_UFS_LINK_STARTUP_RETRIES']} times with a fresh HCE and one UECPA "
          f"read, and the NOP OUT rings 1 << slot with a 0x10 control byte and the "
          f"{UCD_RESPONSE_DWORD}/{UCD_PRDT_DWORD} dword response and PRDT offsets, while one "
          f"READ(10) rings with a 0x14 control byte, a big-endian UPIU and a PRDT whose byte "
          f"count is the transfer length minus one, and one QUERY READ_DESC takes the device "
          f"descriptor out of the response UPIU's own data segment")
    return 0


if __name__ == "__main__":
    sys.exit(main())