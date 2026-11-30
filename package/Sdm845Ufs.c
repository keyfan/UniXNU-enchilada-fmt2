/* Copyright (c) 2026 The UniXNU authors. SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Sdm845Ufs.c - the UIC handshake and one UTP request, polled.
 *
 * The register order and every constant come from drivers/ufs/core/ufshcd.c
 * (v6.6): ufshcd_dispatch_uic_cmd() writes ARG1, ARG2, ARG3 and then UICCMD,
 * ufshcd_ready_for_uic_cmd() polls HCS.UIC_COMMAND_READY before writing,
 * ufshcd_wait_for_uic_cmd() takes the result from REG_UIC_COMMAND_ARG_2's low
 * byte, and ufshcd_dme_get_attr() takes the attribute's value from
 * REG_UIC_COMMAND_ARG_3.  The transfer path follows ufshcd_host_memory_configure()
 * (the response UPIU sits 512 bytes into the command descriptor and the PRDT at
 * 1024, both described to the controller in double words) and
 * ufshcd_send_command() (a single doorbell bit per slot).
 */
#include <stddef.h>

#include "Sdm845Ufs.h"

static Sdm845UfsStatus io_read(const Sdm845UfsConfig *config, uint32_t offset, uint32_t *value,
                               Sdm845UfsResult *result)
{
    if (config->io.read32(config->io.cookie, config->base + offset, value) != 0) {
        return Sdm845UfsArgument;
    }
    result->reads++;
    return Sdm845UfsSuccess;
}

static Sdm845UfsStatus io_write(const Sdm845UfsConfig *config, uint32_t offset, uint32_t value,
                                Sdm845UfsResult *result)
{
    if (config->io.write32(config->io.cookie, config->base + offset, value) != 0) {
        return Sdm845UfsArgument;
    }
    result->writes++;
    return Sdm845UfsSuccess;
}

static void delay_for(const Sdm845UfsConfig *config, Sdm845UfsResult *result, uint32_t microseconds)
{
    if (microseconds != 0u && config->io.delay_us != NULL) {
        if (config->io.delay_us(config->io.cookie, microseconds) == 0) {
            result->elapsed_us += microseconds;
        }
    }
}

static void sleep_us(const Sdm845UfsConfig *config, Sdm845UfsResult *result)
{
    delay_for(config, result, config->delay_us);
}

/* Poll a register until (value & mask) == expected.  A failed readiness wait
 * reports the caller's own status, an expired completion wait reports Timeout. */
static Sdm845UfsStatus poll_register(const Sdm845UfsConfig *config, uint32_t offset, uint32_t mask,
                                     uint32_t expected, Sdm845UfsStatus exhausted,
                                     Sdm845UfsResult *result, uint32_t *observed)
{
    uint32_t value = 0;
    uint32_t attempts;
    Sdm845UfsStatus status;

    for (attempts = 0; attempts < config->poll_budget; attempts++) {
        status = io_read(config, offset, &value, result);
        if (status != Sdm845UfsSuccess) {
            return status;
        }
        result->polls++;
        if ((value & mask) == expected) {
            if (observed != NULL) {
                *observed = value;
            }
            return Sdm845UfsSuccess;
        }
        sleep_us(config, result);
    }
    if (observed != NULL) {
        *observed = value;
    }
    return exhausted;
}

void Sdm845UfsDefaultConfig(Sdm845UfsConfig *config, Sdm845UfsIo io, uint32_t base,
                            uint32_t utrd_base, uint32_t ucd_base)
{
    if (config == NULL) {
        return;
    }
    config->io = io;
    config->base = base;
    config->utrd_base = utrd_base;
    config->ucd_base = ucd_base;
    config->slots = 32u;
    config->slot = 0u;
    config->poll_budget = 100u;
    config->delay_us = 1u;
}

static int config_usable(const Sdm845UfsConfig *config)
{
    if (config == NULL || config->io.read32 == NULL || config->io.write32 == NULL ||
        config->io.write_bytes == NULL || config->io.read_bytes == NULL) {
        return 0;
    }
    if (config->base == 0u || config->utrd_base == 0u || config->ucd_base == 0u) {
        return 0;
    }
    if (config->slots == 0u || config->slots > 32u || config->slot >= config->slots) {
        return 0;
    }
    if (config->poll_budget == 0u || config->delay_us == 0u) {
        return 0;
    }
    return 1;
}

Sdm845UfsStatus Sdm845UfsInit(const Sdm845UfsConfig *config, Sdm845UfsResult *result)
{
    uint32_t capabilities = 0;
    uint32_t hcs = 0;
    uint32_t slots = 0;
    Sdm845UfsStatus status;

    if (result == NULL) {
        return Sdm845UfsArgument;
    }
    result->hcs = 0u;
    result->uic_result = 0u;
    result->ocs = SDM845_UFS_OCS_INVALID_COMMAND_STATUS;
    result->transaction = 0u;
    if (!config_usable(config)) {
        return Sdm845UfsArgument;
    }

    status = io_read(config, SDM845_UFS_REG_CAPABILITIES, &capabilities, result);
    if (status != Sdm845UfsSuccess) {
        return status;
    }
    /* CAP's low five bits hold the slot count minus one: ufshcd_init() computes
     * hba->nutrs = (capabilities & MASK_TRANSFER_REQUESTS_SLOTS) + 1. */
    slots = (capabilities & SDM845_UFS_CAP_SLOTS_MASK) + 1u;
    if (config->slot >= slots || config->slots > slots) {
        return Sdm845UfsArgument;
    }

    status = poll_register(config, SDM845_UFS_REG_CONTROLLER_STATUS, SDM845_UFS_HCS_READY_MASK,
                           SDM845_UFS_HCS_READY_MASK, Sdm845UfsNotReady, result, &hcs);
    result->hcs = hcs;
    if (status != Sdm845UfsSuccess) {
        return status;
    }
    if ((hcs & SDM845_UFS_HCS_DEVICE_PRESENT) == 0u) {
        return Sdm845UfsNotReady;
    }

    status = io_write(config, SDM845_UFS_REG_UTRL_BASE_L, config->utrd_base, result);
    if (status == Sdm845UfsSuccess) {
        status = io_write(config, SDM845_UFS_REG_UTRL_BASE_H, 0u, result);
    }
    if (status == Sdm845UfsSuccess) {
        status = io_write(config, SDM845_UFS_REG_UTRL_RUN_STOP, SDM845_UFS_RUN_STOP_ENABLE, result);
    }
    if (status != Sdm845UfsSuccess) {
        return status;
    }

    return poll_register(config, SDM845_UFS_REG_CONTROLLER_STATUS, SDM845_UFS_HCS_UTRL_READY,
                         SDM845_UFS_HCS_UTRL_READY, Sdm845UfsNotReady, result, &hcs);
}

Sdm845UfsStatus Sdm845UfsStartController(const Sdm845UfsConfig *config, Sdm845UfsResult *result)
{
    uint32_t hce = 0;
    uint32_t attempts;
    uint32_t stops;
    Sdm845UfsStatus status;

    if (result == NULL) {
        return Sdm845UfsArgument;
    }
    result->hcs = 0u;
    result->uic_result = 0u;
    result->ocs = SDM845_UFS_OCS_INVALID_COMMAND_STATUS;
    result->transaction = 0u;
    if (!config_usable(config)) {
        return Sdm845UfsArgument;
    }

    status = io_read(config, SDM845_UFS_REG_CONTROLLER_ENABLE, &hce, result);
    if (status != Sdm845UfsSuccess) {
        return status;
    }
    if ((hce & SDM845_UFS_HCE_ENABLE) != 0u) {
        /* ufshcd_hba_stop(): the driver drops HCE and then waits a short, very
         * tight loop for the controller to accept it before restarting. */
        status = io_write(config, SDM845_UFS_REG_CONTROLLER_ENABLE, SDM845_UFS_HCE_DISABLE, result);
        if (status != Sdm845UfsSuccess) {
            return status;
        }
        for (stops = 0; stops < SDM845_UFS_HCE_STOP_POLLS; stops++) {
            status = io_read(config, SDM845_UFS_REG_CONTROLLER_ENABLE, &hce, result);
            if (status != Sdm845UfsSuccess) {
                return status;
            }
            result->polls++;
            if ((hce & SDM845_UFS_HCE_ENABLE) == 0u) {
                break;
            }
            delay_for(config, result, SDM845_UFS_HCE_STOP_POLL_US);
        }
        if ((hce & SDM845_UFS_HCE_ENABLE) != 0u) {
            return Sdm845UfsNotReady;
        }
    }

    status = io_write(config, SDM845_UFS_REG_CONTROLLER_ENABLE, SDM845_UFS_HCE_ENABLE, result);
    if (status != Sdm845UfsSuccess) {
        return status;
    }
    /* The controller resets itself and raises HCE again when its own start-up
     * is done.  A read taken too early sees the bit this write just set, which
     * is why the driver waits hba_enable_delay_us (1000 us, +-100) first. */
    delay_for(config, result, SDM845_UFS_HCE_SETTLE_US);
    for (attempts = 0; attempts < SDM845_UFS_HCE_POLLS; attempts++) {
        status = io_read(config, SDM845_UFS_REG_CONTROLLER_ENABLE, &hce, result);
        if (status != Sdm845UfsSuccess) {
            return status;
        }
        result->polls++;
        if ((hce & SDM845_UFS_HCE_ENABLE) != 0u) {
            return Sdm845UfsSuccess;
        }
        delay_for(config, result, SDM845_UFS_HCE_SETTLE_US);
    }
    return Sdm845UfsNotReady;
}

Sdm845UfsStatus Sdm845UfsLinkStartup(const Sdm845UfsConfig *config, Sdm845UfsResult *result)
{
    uint32_t retries = SDM845_UFS_LINK_STARTUP_RETRIES;
    uint32_t hcs = 0;
    uint32_t phy_error = 0;
    Sdm845UfsStatus status;

    if (result == NULL) {
        return Sdm845UfsArgument;
    }
    result->hcs = 0u;
    result->uic_result = 0u;
    result->ocs = SDM845_UFS_OCS_INVALID_COMMAND_STATUS;
    result->transaction = 0u;
    if (!config_usable(config)) {
        return Sdm845UfsArgument;
    }

    for (;;) {
        status = Sdm845UfsUicCommand(config, SDM845_UFS_UIC_LINK_STARTUP, 0u, 0u, 0u, result);
        if (status == Sdm845UfsSuccess) {
            /* ufshcd_link_startup(): once the UIC command completes, the
             * interconnect layer either detected the device or it did not,
             * and that answer is HCS.DEVICE_PRESENT.  No retry follows a
             * missing device: the driver returns -ENXIO there. */
            status = io_read(config, SDM845_UFS_REG_CONTROLLER_STATUS, &hcs, result);
            result->hcs = hcs;
            if (status != Sdm845UfsSuccess) {
                return status;
            }
            if ((hcs & SDM845_UFS_HCS_DEVICE_PRESENT) == 0u) {
                return Sdm845UfsNoDevice;
            }
            /* The line reset inside link startup leaves a phy-adapter-layer
             * error behind; the driver reads UECPA once to clear it. */
            return io_read(config, SDM845_UFS_REG_UIC_ERROR_CODE_PHY_ADAPTER_LAYER, &phy_error,
                           result);
        }
        if (retries == 0u || (status != Sdm845UfsUicFailed && status != Sdm845UfsTimeout)) {
            return status;
        }
        retries--;
        status = Sdm845UfsStartController(config, result);
        if (status != Sdm845UfsSuccess) {
            return status;
        }
    }
}

Sdm845UfsStatus Sdm845UfsUicCommand(const Sdm845UfsConfig *config, uint32_t opcode,
                                    uint32_t argument1, uint32_t argument2, uint32_t argument3,
                                    Sdm845UfsResult *result)
{
    uint32_t interrupt = 0;
    uint32_t argument = 0;
    Sdm845UfsStatus status;

    if (result == NULL || (opcode & ~0xFFu) != 0u || !config_usable(config)) {
        return Sdm845UfsArgument;
    }
    result->uic_result = 0u;

    status = poll_register(config, SDM845_UFS_REG_CONTROLLER_STATUS,
                           SDM845_UFS_HCS_UIC_COMMAND_READY, SDM845_UFS_HCS_UIC_COMMAND_READY,
                           Sdm845UfsNotReady, result, &result->hcs);
    if (status != Sdm845UfsSuccess) {
        return status;
    }

    status = io_write(config, SDM845_UFS_REG_UIC_ARG_1, argument1, result);
    if (status == Sdm845UfsSuccess) {
        status = io_write(config, SDM845_UFS_REG_UIC_ARG_2, argument2, result);
    }
    if (status == Sdm845UfsSuccess) {
        status = io_write(config, SDM845_UFS_REG_UIC_ARG_3, argument3, result);
    }
    if (status == Sdm845UfsSuccess) {
        status = io_write(config, SDM845_UFS_REG_UIC_COMMAND, opcode & 0xFFu, result);
    }
    if (status != Sdm845UfsSuccess) {
        return status;
    }

    status = poll_register(config, SDM845_UFS_REG_INTERRUPT_STATUS,
                           SDM845_UFS_IS_UIC_COMMAND_COMPLETE | SDM845_UFS_IS_FATAL_MASK,
                           SDM845_UFS_IS_UIC_COMMAND_COMPLETE, Sdm845UfsTimeout, result, &interrupt);
    if (status != Sdm845UfsSuccess) {
        return status;
    }
    if ((interrupt & SDM845_UFS_IS_FATAL_MASK) != 0u) {
        (void)io_write(config, SDM845_UFS_REG_INTERRUPT_STATUS, interrupt, result);
        return Sdm845UfsTransferFailed;
    }
    status = io_write(config, SDM845_UFS_REG_INTERRUPT_STATUS,
                      SDM845_UFS_IS_UIC_COMMAND_COMPLETE, result);
    if (status != Sdm845UfsSuccess) {
        return status;
    }

    status = io_read(config, SDM845_UFS_REG_UIC_ARG_2, &argument, result);
    if (status != Sdm845UfsSuccess) {
        return status;
    }
    result->uic_result = argument & SDM845_UFS_UIC_RESULT_MASK;
    return result->uic_result == 0u ? Sdm845UfsSuccess : Sdm845UfsUicFailed;
}

Sdm845UfsStatus Sdm845UfsUicRead(const Sdm845UfsConfig *config, uint32_t attribute,
                                 uint32_t selector, int peer, uint32_t *value,
                                 Sdm845UfsResult *result)
{
    Sdm845UfsStatus status;
    uint32_t argument3 = 0;

    if (value == NULL || attribute > 0xFFFFu || selector > 0xFFFFu) {
        return Sdm845UfsArgument;
    }
    status = Sdm845UfsUicCommand(config,
                                 peer ? SDM845_UFS_UIC_DME_PEER_GET : SDM845_UFS_UIC_DME_GET,
                                 SDM845_UFS_UIC_ARG_MIB_SEL(attribute, selector), 0u, 0u, result);
    if (status != Sdm845UfsSuccess) {
        return status;
    }
    status = io_read(config, SDM845_UFS_REG_UIC_ARG_3, &argument3, result);
    if (status != Sdm845UfsSuccess) {
        return status;
    }
    *value = argument3;
    return Sdm845UfsSuccess;
}

Sdm845UfsStatus Sdm845UfsUicWrite(const Sdm845UfsConfig *config, uint32_t attribute,
                                  uint32_t selector, uint32_t attr_set, uint32_t value, int peer,
                                  Sdm845UfsResult *result)
{
    if (attr_set > 0xFFu || attribute > 0xFFFFu || selector > 0xFFFFu) {
        return Sdm845UfsArgument;
    }
    return Sdm845UfsUicCommand(config,
                               peer ? SDM845_UFS_UIC_DME_PEER_SET : SDM845_UFS_UIC_DME_SET,
                               SDM845_UFS_UIC_ARG_MIB_SEL(attribute, selector),
                               SDM845_UFS_UIC_ARG_ATTR_TYPE(attr_set), value, result);
}

/* The UPIU's own fields are big endian, unlike the descriptor's. */
static void put16_be(uint8_t *bytes, uint32_t offset, uint16_t value)
{
    bytes[offset] = (uint8_t)((value >> 8) & 0xFFu);
    bytes[offset + 1u] = (uint8_t)(value & 0xFFu);
}

static void put32_be(uint8_t *bytes, uint32_t offset, uint32_t value)
{
    bytes[offset] = (uint8_t)((value >> 24) & 0xFFu);
    bytes[offset + 1u] = (uint8_t)((value >> 16) & 0xFFu);
    bytes[offset + 2u] = (uint8_t)((value >> 8) & 0xFFu);
    bytes[offset + 3u] = (uint8_t)(value & 0xFFu);
}

void Sdm845UfsNopUpiu(uint8_t upiu[SDM845_UFS_UPIU_REQUEST_SIZE], uint32_t task_tag)
{
    uint32_t index;

    for (index = 0; index < SDM845_UFS_UPIU_REQUEST_SIZE; index++) {
        upiu[index] = 0u;
    }
    upiu[0] = SDM845_UFS_UPIU_TRANSACTION_NOP_OUT;
    upiu[3] = (uint8_t)(task_tag & 0xFFu);
}

void Sdm845UfsReadUpiu(uint8_t upiu[SDM845_UFS_UPIU_REQUEST_SIZE], uint32_t task_tag,
                       uint32_t lba, uint32_t sectors)
{
    uint32_t index;
    uint32_t bytes = sectors * SDM845_UFS_SECTOR_SIZE;

    /* ufshcd_prepare_utp_scsi_cmd_upiu() zeroes the header, sets LUN 0, task tag,
     * command set type SCSI, and puts the transfer length in the command slot as
     * a big-endian dword.  data_segment_length stays zero for a command UPIU. */
    for (index = 0; index < SDM845_UFS_UPIU_REQUEST_SIZE; index++) {
        upiu[index] = 0u;
    }
    upiu[0] = SDM845_UFS_UPIU_TRANSACTION_COMMAND;
    upiu[1] = SDM845_UFS_UPIU_FLAGS_READ;
    upiu[2] = 0u; /* LUN: the boot LUN is discovered, not assumed */
    upiu[3] = (uint8_t)(task_tag & 0xFFu);
    upiu[4] = SDM845_UFS_UPIU_CMD_SET_TYPE_SCSI;
    put32_be(upiu, SDM845_UFS_UPIU_CMD_LENGTH, bytes);
    upiu[SDM845_UFS_UPIU_CDB_OFFSET] = SDM845_UFS_CDB_READ10;
    put32_be(upiu, SDM845_UFS_UPIU_CDB_OFFSET + SDM845_UFS_CDB_READ10_LBA, lba);
    put16_be(upiu, SDM845_UFS_UPIU_CDB_OFFSET + SDM845_UFS_CDB_READ10_LENGTH,
             (uint16_t)(sectors & 0xFFFFu));
}

/* Little-endian field writers, because the descriptor memory is a byte window. */
static void put16(uint8_t *bytes, uint32_t offset, uint16_t value)
{
    bytes[offset] = (uint8_t)(value & 0xFFu);
    bytes[offset + 1u] = (uint8_t)((value >> 8) & 0xFFu);
}

static void put32(uint8_t *bytes, uint32_t offset, uint32_t value)
{
    bytes[offset] = (uint8_t)(value & 0xFFu);
    bytes[offset + 1u] = (uint8_t)((value >> 8) & 0xFFu);
    bytes[offset + 2u] = (uint8_t)((value >> 16) & 0xFFu);
    bytes[offset + 3u] = (uint8_t)((value >> 24) & 0xFFu);
}

static void put64(uint8_t *bytes, uint32_t offset, uint32_t low, uint32_t high)
{
    put32(bytes, offset, low);
    put32(bytes, offset + 4u, high);
}

/* The doorbell half of a transfer: ring this slot, wait for the completion bit,
 * refuse to read a status word a fatal bit poisoned, then clear it.  Shared by
 * the NOP and the read so the two paths cannot drift apart. */
static Sdm845UfsStatus ring_and_wait(const Sdm845UfsConfig *config, Sdm845UfsResult *result)
{
    uint32_t interrupt = 0;
    Sdm845UfsStatus status;

    status = io_write(config, SDM845_UFS_REG_UTRL_DOORBELL, 1u << config->slot, result);
    if (status != Sdm845UfsSuccess) {
        return status;
    }
    status = poll_register(config, SDM845_UFS_REG_INTERRUPT_STATUS,
                           SDM845_UFS_IS_UTP_TRANSFER_COMPLETE | SDM845_UFS_IS_FATAL_MASK,
                           SDM845_UFS_IS_UTP_TRANSFER_COMPLETE, Sdm845UfsTimeout, result, &interrupt);
    if (status != Sdm845UfsSuccess) {
        return status;
    }
    if ((interrupt & SDM845_UFS_IS_FATAL_MASK) != 0u) {
        (void)io_write(config, SDM845_UFS_REG_INTERRUPT_STATUS, interrupt, result);
        return Sdm845UfsTransferFailed;
    }
    return io_write(config, SDM845_UFS_REG_INTERRUPT_STATUS, SDM845_UFS_IS_UTP_TRANSFER_COMPLETE,
                    result);
}

Sdm845UfsStatus Sdm845UfsNopOut(const Sdm845UfsConfig *config, Sdm845UfsResult *result)
{
    uint8_t upiu[SDM845_UFS_UPIU_REQUEST_SIZE];
    uint8_t utrd[SDM845_UFS_UTRD_SIZE];
    uint8_t response[SDM845_UFS_UPIU_HEADER_SIZE];
    uint32_t ucd = 0;
    uint32_t utrd_address = 0;
    uint32_t index;
    Sdm845UfsStatus status;

    if (result == NULL || !config_usable(config)) {
        return Sdm845UfsArgument;
    }
    result->ocs = SDM845_UFS_OCS_INVALID_COMMAND_STATUS;
    result->transaction = 0u;

    ucd = config->ucd_base + config->slot * SDM845_UFS_UCD_SIZE;
    utrd_address = config->utrd_base + config->slot * SDM845_UFS_UTRD_SIZE;

    Sdm845UfsNopUpiu(upiu, config->slot);
    if (config->io.write_bytes(config->io.cookie, ucd + SDM845_UFS_UCD_COMMAND_OFFSET, upiu,
                               SDM845_UFS_UPIU_REQUEST_SIZE) != 0) {
        return Sdm845UfsArgument;
    }
    for (index = 0; index < SDM845_UFS_UPIU_REQUEST_SIZE; index++) {
        upiu[index] = 0u;
    }
    if (config->io.write_bytes(config->io.cookie, ucd + SDM845_UFS_UCD_RESPONSE_OFFSET, upiu,
                               SDM845_UFS_UPIU_REQUEST_SIZE) != 0) {
        return Sdm845UfsArgument;
    }

    for (index = 0; index < SDM845_UFS_UTRD_SIZE; index++) {
        utrd[index] = 0u;
    }
    /* UTRD header: interrupt = 1, data direction = none, command type = UFS
     * storage (0x1 for UFSHCI 1.1 and later, which is what this controller is). */
    utrd[SDM845_UFS_UTRD_CONTROL] = (uint8_t)SDM845_UFS_UTRD_CONTROL_NOP;
    utrd[SDM845_UFS_UTRD_OCS] = SDM845_UFS_OCS_INVALID_COMMAND_STATUS;
    put64(utrd, SDM845_UFS_UTRD_DESC_BASE, ucd, 0u);
    put16(utrd, SDM845_UFS_UTRD_RESPONSE_LENGTH, (uint16_t)(SDM845_UFS_UCD_RESPONSE_OFFSET >> 2));
    put16(utrd, SDM845_UFS_UTRD_RESPONSE_OFFSET, (uint16_t)(SDM845_UFS_UCD_RESPONSE_OFFSET >> 2));
    put16(utrd, SDM845_UFS_UTRD_PRDT_LENGTH, 0u);
    put16(utrd, SDM845_UFS_UTRD_PRDT_OFFSET, (uint16_t)(SDM845_UFS_UCD_PRDT_OFFSET >> 2));

    if (config->io.write_bytes(config->io.cookie, utrd_address, utrd, SDM845_UFS_UTRD_SIZE) != 0) {
        return Sdm845UfsArgument;
    }
    status = ring_and_wait(config, result);
    if (status != Sdm845UfsSuccess) {
        return status;
    }

    if (config->io.read_bytes(config->io.cookie, utrd_address, utrd, SDM845_UFS_UTRD_SIZE) != 0) {
        return Sdm845UfsArgument;
    }
    result->ocs = utrd[SDM845_UFS_UTRD_OCS] & 0x0Fu;
    if (result->ocs != SDM845_UFS_OCS_SUCCESS) {
        return Sdm845UfsTransferFailed;
    }

    if (config->io.read_bytes(config->io.cookie, ucd + SDM845_UFS_UCD_RESPONSE_OFFSET, response,
                              SDM845_UFS_UPIU_HEADER_SIZE) != 0) {
        return Sdm845UfsArgument;
    }
    result->transaction = response[0];
    if (response[0] != SDM845_UFS_UPIU_TRANSACTION_NOP_IN || response[6] != 0u ||
        response[7] != 0u) {
        return Sdm845UfsBadResponse;
    }
    return Sdm845UfsSuccess;
}

Sdm845UfsStatus Sdm845UfsRead(const Sdm845UfsConfig *config, uint32_t lba, uint32_t sectors,
                              uint64_t data_address, Sdm845UfsResult *result)
{
    uint8_t upiu[SDM845_UFS_UPIU_REQUEST_SIZE];
    uint8_t utrd[SDM845_UFS_UTRD_SIZE];
    uint8_t prdt[SDM845_UFS_PRDT_ENTRY_SIZE];
    uint8_t response[SDM845_UFS_UPIU_HEADER_SIZE + 4u];
    uint32_t ucd = 0;
    uint32_t utrd_address = 0;
    uint32_t index;
    uint32_t bytes = 0;
    Sdm845UfsStatus status;

    if (result == NULL || !config_usable(config)) {
        return Sdm845UfsArgument;
    }
    result->ocs = SDM845_UFS_OCS_INVALID_COMMAND_STATUS;
    result->transaction = 0u;
    result->residual = 0u;
    result->lba = lba;
    result->sectors = sectors;

    if (sectors == 0u || sectors > SDM845_UFS_MAX_READ_SECTORS) {
        return Sdm845UfsArgument;
    }
    if (data_address == 0u || (data_address & 0x3u) != 0u) {
        return Sdm845UfsArgument; /* the PRDT counts in dwords: a byte-granular base is illegal */
    }
    bytes = sectors * SDM845_UFS_SECTOR_SIZE;
    if (bytes > SDM845_UFS_PRDT_DATA_BYTE_COUNT_MAX) {
        return Sdm845UfsArgument;
    }

    ucd = config->ucd_base + config->slot * SDM845_UFS_UCD_SIZE;
    utrd_address = config->utrd_base + config->slot * SDM845_UFS_UTRD_SIZE;

    Sdm845UfsReadUpiu(upiu, config->slot, lba, sectors);
    if (config->io.write_bytes(config->io.cookie, ucd + SDM845_UFS_UCD_COMMAND_OFFSET, upiu,
                               SDM845_UFS_UPIU_REQUEST_SIZE) != 0) {
        return Sdm845UfsArgument;
    }
    for (index = 0; index < SDM845_UFS_UPIU_REQUEST_SIZE; index++) {
        upiu[index] = 0u;
    }
    if (config->io.write_bytes(config->io.cookie, ucd + SDM845_UFS_UCD_RESPONSE_OFFSET, upiu,
                               SDM845_UFS_UPIU_REQUEST_SIZE) != 0) {
        return Sdm845UfsArgument;
    }

    /* One PRDT entry: u64 address, a reserved dword, then the data byte count,
     * which the spec defines as a zero-based value -- 512 bytes store 511. */
    for (index = 0; index < SDM845_UFS_PRDT_ENTRY_SIZE; index++) {
        prdt[index] = 0u;
    }
    put64(prdt, SDM845_UFS_PRDT_ADDR, (uint32_t)(data_address & 0xFFFFFFFFu),
          (uint32_t)(data_address >> 32));
    put32(prdt, SDM845_UFS_PRDT_SIZE, bytes - 1u);
    if (config->io.write_bytes(config->io.cookie, ucd + SDM845_UFS_UCD_PRDT_OFFSET, prdt,
                               SDM845_UFS_PRDT_ENTRY_SIZE) != 0) {
        return Sdm845UfsArgument;
    }

    for (index = 0; index < SDM845_UFS_UTRD_SIZE; index++) {
        utrd[index] = 0u;
    }
    /* interrupt = 0 (this module polls), data direction = device to host,
     * command type = UFS storage. */
    utrd[SDM845_UFS_UTRD_CONTROL] = (uint8_t)SDM845_UFS_UTRD_CONTROL_READ;
    utrd[SDM845_UFS_UTRD_OCS] = SDM845_UFS_OCS_INVALID_COMMAND_STATUS;
    put64(utrd, SDM845_UFS_UTRD_DESC_BASE, ucd, 0u);
    put16(utrd, SDM845_UFS_UTRD_RESPONSE_LENGTH, (uint16_t)SDM845_UFS_RESPONSE_LENGTH_DWORDS);
    put16(utrd, SDM845_UFS_UTRD_RESPONSE_OFFSET, (uint16_t)SDM845_UFS_RESPONSE_OFFSET_DWORDS);
    put16(utrd, SDM845_UFS_UTRD_PRDT_LENGTH, (uint16_t)SDM845_UFS_PRDT_ENTRIES_ONE);
    put16(utrd, SDM845_UFS_UTRD_PRDT_OFFSET, (uint16_t)SDM845_UFS_PRDT_OFFSET_DWORDS);

    if (config->io.write_bytes(config->io.cookie, utrd_address, utrd, SDM845_UFS_UTRD_SIZE) != 0) {
        return Sdm845UfsArgument;
    }
    status = ring_and_wait(config, result);
    if (status != Sdm845UfsSuccess) {
        return status;
    }

    if (config->io.read_bytes(config->io.cookie, utrd_address, utrd, SDM845_UFS_UTRD_SIZE) != 0) {
        return Sdm845UfsArgument;
    }
    result->ocs = utrd[SDM845_UFS_UTRD_OCS] & 0x0Fu;
    if (result->ocs != SDM845_UFS_OCS_SUCCESS) {
        return Sdm845UfsTransferFailed;
    }

    if (config->io.read_bytes(config->io.cookie, ucd + SDM845_UFS_UCD_RESPONSE_OFFSET, response,
                               SDM845_UFS_UPIU_HEADER_SIZE + 4u) != 0) {
        return Sdm845UfsArgument;
    }
    result->transaction = response[0];
    result->residual = ((uint32_t)response[SDM845_UFS_RESPONSE_RESIDUAL_OFFSET] << 24) |
                       ((uint32_t)response[SDM845_UFS_RESPONSE_RESIDUAL_OFFSET + 1u] << 16) |
                       ((uint32_t)response[SDM845_UFS_RESPONSE_RESIDUAL_OFFSET + 2u] << 8) |
                       (uint32_t)response[SDM845_UFS_RESPONSE_RESIDUAL_OFFSET + 3u];
    if (response[0] != SDM845_UFS_UPIU_TRANSACTION_RESPONSE || response[6] != 0u ||
        response[7] != 0u) {
        return Sdm845UfsBadResponse;
    }
    if (result->residual != 0u) {
        return Sdm845UfsShortTransfer;
    }
    return Sdm845UfsSuccess;
}

void Sdm845UfsQueryUpiu(uint8_t upiu[SDM845_UFS_UPIU_REQUEST_SIZE], uint32_t task_tag,
                        uint32_t idn, uint32_t index, uint32_t selector, uint32_t length)
{
    uint32_t slot;

    for (slot = 0; slot < SDM845_UFS_UPIU_REQUEST_SIZE; slot++) {
        upiu[slot] = 0u;
    }
    upiu[0] = (uint8_t)SDM845_UFS_UPIU_TRANSACTION_QUERY_REQ;
    upiu[1] = 0u; /* the descriptor rides in the response, not in a data segment */
    upiu[2] = 0u; /* LUN 0: query requests are device-wide */
    upiu[3] = (uint8_t)task_tag;
    upiu[4] = 0u; /* command set type and initiator id */
    upiu[SDM845_UFS_UPIU_FUNC_OFFSET] = (uint8_t)SDM845_UFS_UPIU_QUERY_FUNC_READ;
    /* Header data_segment_length stays zero, as ufshcd_prepare_utp_query_req_upiu()
     * writes it for everything but WRITE_DESC. */
    upiu[SDM845_UFS_UPIU_QUERY_OFFSET] = (uint8_t)SDM845_UFS_QUERY_OPCODE_READ_DESC;
    upiu[SDM845_UFS_UPIU_QUERY_OFFSET + 1u] = (uint8_t)(idn & 0xFFu);
    upiu[SDM845_UFS_UPIU_QUERY_OFFSET + 2u] = (uint8_t)(index & 0xFFu);
    upiu[SDM845_UFS_UPIU_QUERY_OFFSET + 3u] = (uint8_t)(selector & 0xFFu);
    put16_be(upiu, SDM845_UFS_UPIU_QUERY_OFFSET + SDM845_UFS_QUERY_LENGTH_OFFSET,
             (uint16_t)(length & 0xFFFFu));
}

Sdm845UfsStatus Sdm845UfsReadDescriptor(const Sdm845UfsConfig *config, uint32_t idn,
                                        uint32_t index, uint32_t selector, uint8_t *data,
                                        uint32_t capacity, uint32_t *length,
                                        Sdm845UfsResult *result)
{
    uint8_t utrd[SDM845_UFS_UTRD_SIZE];
    uint8_t query[SDM845_UFS_UPIU_REQUEST_SIZE];
    uint8_t response[SDM845_UFS_QUERY_RESPONSE_OFFSET + SDM845_UFS_QUERY_DESC_MAX_SIZE];
    uint32_t ucd = 0;
    uint32_t utrd_address = 0;
    uint32_t offset;
    uint32_t segment;
    uint32_t wanted;
    Sdm845UfsStatus status;

    if (result == NULL || !config_usable(config) || data == NULL || length == NULL) {
        return Sdm845UfsArgument;
    }
    result->ocs = SDM845_UFS_OCS_INVALID_COMMAND_STATUS;
    result->transaction = 0u;
    result->descriptor_length = 0u;
    result->manufacturer_id = 0u;
    result->spec_version = 0u;
    *length = 0u;

    if (idn > 0xFFu || index > 0xFFu || selector > 0xFFu) {
        return Sdm845UfsArgument;
    }
    if (capacity < SDM845_UFS_QUERY_DESC_MIN_SIZE) {
        return Sdm845UfsArgument;
    }
    wanted = capacity < SDM845_UFS_QUERY_DESC_MAX_SIZE ? capacity : SDM845_UFS_QUERY_DESC_MAX_SIZE;

    ucd = config->ucd_base + config->slot * SDM845_UFS_UCD_SIZE;
    utrd_address = config->utrd_base + config->slot * SDM845_UFS_UTRD_SIZE;

    Sdm845UfsQueryUpiu(query, config->slot, idn, index, selector, wanted);
    if (config->io.write_bytes(config->io.cookie, ucd, query, SDM845_UFS_UPIU_REQUEST_SIZE) != 0) {
        return Sdm845UfsArgument;
    }
    for (offset = 0; offset < SDM845_UFS_QUERY_RESPONSE_OFFSET; offset++) {
        response[offset] = 0u; /* the response UPIU, not the descriptor */
    }
    if (config->io.write_bytes(config->io.cookie, ucd + SDM845_UFS_UCD_RESPONSE_OFFSET, response,
                               SDM845_UFS_QUERY_RESPONSE_OFFSET) != 0) {
        return Sdm845UfsArgument;
    }

    for (offset = 0; offset < SDM845_UFS_UTRD_SIZE; offset++) {
        utrd[offset] = 0u;
    }
    utrd[SDM845_UFS_UTRD_CONTROL] = (uint8_t)SDM845_UFS_UTRD_CONTROL_NOP;
    utrd[SDM845_UFS_UTRD_OCS] = SDM845_UFS_OCS_INVALID_COMMAND_STATUS;
    put64(utrd, SDM845_UFS_UTRD_DESC_BASE, ucd, 0u);
    put16(utrd, SDM845_UFS_UTRD_RESPONSE_LENGTH, (uint16_t)SDM845_UFS_RESPONSE_LENGTH_DWORDS);
    put16(utrd, SDM845_UFS_UTRD_RESPONSE_OFFSET, (uint16_t)SDM845_UFS_RESPONSE_OFFSET_DWORDS);
    put16(utrd, SDM845_UFS_UTRD_PRDT_LENGTH, 0u);
    put16(utrd, SDM845_UFS_UTRD_PRDT_OFFSET, (uint16_t)SDM845_UFS_PRDT_OFFSET_DWORDS);

    if (config->io.write_bytes(config->io.cookie, utrd_address, utrd, SDM845_UFS_UTRD_SIZE) != 0) {
        return Sdm845UfsArgument;
    }
    status = ring_and_wait(config, result);
    if (status != Sdm845UfsSuccess) {
        return status;
    }
    if (config->io.read_bytes(config->io.cookie, utrd_address, utrd, SDM845_UFS_UTRD_SIZE) != 0) {
        return Sdm845UfsArgument;
    }
    result->ocs = utrd[SDM845_UFS_UTRD_OCS] & 0x0Fu;
    if (result->ocs != SDM845_UFS_OCS_SUCCESS) {
        return Sdm845UfsTransferFailed;
    }
    if (config->io.read_bytes(config->io.cookie, ucd + SDM845_UFS_UCD_RESPONSE_OFFSET, response,
                              SDM845_UFS_QUERY_RESPONSE_OFFSET + wanted) != 0) {
        return Sdm845UfsArgument;
    }
    result->transaction = response[0];
    if (response[0] != SDM845_UFS_UPIU_TRANSACTION_QUERY_RSP || response[6] != 0u ||
        response[7] != 0u) {
        return Sdm845UfsBadResponse;
    }
    if (response[SDM845_UFS_UPIU_QUERY_OFFSET] != SDM845_UFS_QUERY_OPCODE_READ_DESC) {
        return Sdm845UfsBadResponse; /* the opcode a copy would believe */
    }
    segment = ((uint32_t)response[10] << 8) | (uint32_t)response[11];
    if (segment < SDM845_UFS_QUERY_DESC_MIN_SIZE || segment > SDM845_UFS_QUERY_DESC_MAX_SIZE) {
        return Sdm845UfsBadResponse;
    }
    if (segment > wanted) {
        return Sdm845UfsArgument; /* the caller's buffer is smaller than the answer */
    }
    for (offset = 0; offset < segment; offset++) {
        data[offset] = response[SDM845_UFS_QUERY_RESPONSE_OFFSET + offset];
    }
    result->descriptor_length = data[SDM845_UFS_DESC_LENGTH_OFFSET];
    if (result->descriptor_length != segment) {
        return Sdm845UfsBadDescriptor; /* bLength is the segment's own claim */
    }
    if (idn == SDM845_UFS_QUERY_IDN_DEVICE) {
        if ((data[SDM845_UFS_DESC_TYPE_OFFSET] & 0xFFu) != SDM845_UFS_DEVICE_DESC_TYPE) {
            return Sdm845UfsBadDescriptor;
        }
        result->manufacturer_id =
            ((uint32_t)data[SDM845_UFS_DEVICE_DESC_MANF_ID] << 8) |
            (uint32_t)data[SDM845_UFS_DEVICE_DESC_MANF_ID + 1u];
        result->spec_version =
            ((uint32_t)data[SDM845_UFS_DEVICE_DESC_SPEC_VER] << 8) |
            (uint32_t)data[SDM845_UFS_DEVICE_DESC_SPEC_VER + 1u];
    }
    *length = segment;
    return Sdm845UfsSuccess;
}

const char *Sdm845UfsStatusName(Sdm845UfsStatus status)
{
    switch (status) {
    case Sdm845UfsSuccess:
        return "success";
    case Sdm845UfsArgument:
        return "argument";
    case Sdm845UfsNotReady:
        return "not-ready";
    case Sdm845UfsTimeout:
        return "timeout";
    case Sdm845UfsUicFailed:
        return "uic-failed";
    case Sdm845UfsTransferFailed:
        return "transfer-failed";
    case Sdm845UfsBadResponse:
        return "bad-response";
    case Sdm845UfsShortTransfer:
        return "short-transfer";
    case Sdm845UfsNoDevice:
        return "no-device";
    case Sdm845UfsBadDescriptor:
        return "bad-descriptor";
    case Sdm845UfsStatusCount:
    default:
        return "unknown";
    }
}