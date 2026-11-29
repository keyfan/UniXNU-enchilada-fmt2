/* Copyright (c) 2026 The UniXNU authors. SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * test_sdm845ufs.c - the UFS host command path against a fake UFSHCI.
 *
 * The fake is a register file with the three behaviours the module depends on:
 *
 *   - HCS reports DEVICE_PRESENT plus the three ready bits (the test can clear
 *     them, or clear them only after the first write, to prove the module waits),
 *   - writing UICCMD starts a command: UIC_COMMAND_READY drops until the
 *     interrupt status shows UIC_COMMAND_COMPL, at which point argument 2
 *     carries the result code and argument 3 the attribute value,
 *   - writing the doorbell makes the "device" fill in the UTRD's overall
 *     command status and write a response UPIU into the command descriptor.
 *
 * Descriptor memory is two windows (UTRD list and command descriptors) behind
 * the io callbacks, so the bytes the module writes can be read back exactly.
 */
#include <stdio.h>
#include <string.h>

#include "Sdm845Ufs.h"

#define REG_BASE 0x1D84000u
#define UTRD_BASE 0x1E000000u
#define UCD_BASE 0x1E100000u
#define REG_WORDS 0x40u
#define UTRD_SLOTS 4u
#define UCD_SLOTS 4u
#define UTRD_WORDS (SDM845_UFS_UTRD_SIZE / 4u * UTRD_SLOTS)
#define UCD_WORDS (SDM845_UFS_UCD_SIZE / 4u * UCD_SLOTS)
#define DATA_BASE 0x1F000000u
#define DATA_BYTES 65536u
#define LOG_MAX 64u

static int failures;

#define CHECK_EQ(actual, expected)                                                                 \
    do {                                                                                           \
        unsigned long long check_actual = (unsigned long long)(actual);                             \
        unsigned long long check_expected = (unsigned long long)(expected);                         \
        if (check_actual != check_expected) {                                                       \
            printf("  %s:%d: wanted 0x%llx, got 0x%llx\n", __FILE__, __LINE__, check_expected,       \
                   check_actual);                                                                   \
            failures++;                                                                             \
        }                                                                                          \
    } while (0)

typedef struct {
    uint32_t regs[REG_WORDS];
    uint32_t utrd[UTRD_WORDS];
    uint32_t ucd[UCD_WORDS];
    uint8_t data[DATA_BYTES];
    uint32_t cap;
    uint32_t hcs;
    uint32_t is;
    uint32_t uic_result;
    uint32_t arg3_value;
    uint32_t uic_opcode;
    uint32_t uic_arg1;
    uint32_t uic_arg2;
    uint32_t uic_arg3;
    uint32_t uic_commands;
    uint32_t doorbell;
    uint32_t response_transaction;
    uint32_t response_code;
    uint32_t response_status;
    uint32_t ocs;
    uint32_t residual;
    uint32_t query_answer_opcode;
    uint32_t query_length;
    uint8_t query_desc[64];
    uint32_t query_requests;
    uint32_t hce;
    uint32_t link_failures;
    uint32_t phy_error_reads;
    int uic_never_completes;
    int nop_never_completes;
    int fail_cap_read;
    int hce_never_starts;
    int hce_stuck_on;
    int link_reports_no_device;
    uint32_t writes[LOG_MAX];
    uint32_t write_values[LOG_MAX];
    uint32_t write_count;
    uint32_t reads;
    uint32_t elapsed_us;
} Fake;

static void fake_reset(Fake *fake)
{
    memset(fake, 0, sizeof(*fake));
    fake->cap = 31u; /* CAP holds the slot count minus one: 32 slots. */
    fake->hcs = SDM845_UFS_HCS_DEVICE_PRESENT | SDM845_UFS_HCS_READY_MASK;
    fake->ocs = SDM845_UFS_OCS_SUCCESS;
    fake->response_transaction = SDM845_UFS_UPIU_TRANSACTION_NOP_IN;
    fake->query_answer_opcode = SDM845_UFS_QUERY_OPCODE_READ_DESC;
}

static void push_write(Fake *fake, uint32_t offset, uint32_t value)
{
    if (fake->write_count < LOG_MAX) {
        fake->writes[fake->write_count] = offset;
        fake->write_values[fake->write_count] = value;
    }
    fake->write_count++;
}

static int fake_read32(void *cookie, uint32_t address, uint32_t *value)
{
    Fake *fake = (Fake *)cookie;
    uint32_t offset = address - REG_BASE;
    if (cookie == NULL || value == NULL || offset >= REG_WORDS * 4u || (offset & 3u) != 0u) {
        return -1;
    }
    fake->reads++;
    switch (offset) {
    case SDM845_UFS_REG_CAPABILITIES:
        if (fake->fail_cap_read) {
            return -1;
        }
        *value = fake->cap;
        return 0;
    case SDM845_UFS_REG_CONTROLLER_STATUS:
        *value = fake->hcs;
        return 0;
    case SDM845_UFS_REG_CONTROLLER_ENABLE:
        *value = fake->hce;
        return 0;
    case SDM845_UFS_REG_UIC_ERROR_CODE_PHY_ADAPTER_LAYER:
        fake->phy_error_reads++;
        *value = 0u;
        return 0;
    case SDM845_UFS_REG_INTERRUPT_STATUS:
        *value = fake->is;
        return 0;
    case SDM845_UFS_REG_UIC_ARG_2:
        *value = fake->uic_result;
        return 0;
    case SDM845_UFS_REG_UIC_ARG_3:
        *value = fake->arg3_value;
        return 0;
    case SDM845_UFS_REG_UTRL_DOORBELL:
        *value = fake->doorbell;
        return 0;
    default:
        *value = fake->regs[offset / 4u];
        return 0;
    }
}

static void complete_uic(Fake *fake)
{
    fake->is |= SDM845_UFS_IS_UIC_COMMAND_COMPLETE;
    fake->hcs |= SDM845_UFS_HCS_UIC_COMMAND_READY;
}

static uint32_t le16_at(const uint8_t *bytes, uint32_t offset)
{
    return ((uint32_t)bytes[offset]) | ((uint32_t)bytes[offset + 1u] << 8);
}

static uint32_t le32_at(const uint8_t *bytes, uint32_t offset)
{
    return ((uint32_t)bytes[offset]) | ((uint32_t)bytes[offset + 1u] << 8) |
           ((uint32_t)bytes[offset + 2u] << 16) | ((uint32_t)bytes[offset + 3u] << 24);
}

static uint64_t le64_at(const uint8_t *bytes, uint32_t offset)
{
    return (uint64_t)le32_at(bytes, offset) | ((uint64_t)le32_at(bytes, offset + 4u) << 32);
}

static uint32_t be32_at(const uint8_t *bytes, uint32_t offset)
{
    return ((uint32_t)bytes[offset] << 24) | ((uint32_t)bytes[offset + 1u] << 16) |
           ((uint32_t)bytes[offset + 2u] << 8) | ((uint32_t)bytes[offset + 3u]);
}

static uint32_t be16_at(const uint8_t *bytes, uint32_t offset)
{
    return ((uint32_t)bytes[offset] << 8) | ((uint32_t)bytes[offset + 1u]);
}

/* The bytes a device would return for this LBA: sector number xor the offset,
 * which is enough to tell one transfer from another in an assertion. */
static uint8_t data_byte_for(uint32_t lba, uint32_t sector, uint32_t offset)
{
    return (uint8_t)((lba + sector) & 0xFFu) ^ (uint8_t)(offset & 0xFFu);
}

static void fill_read_data(Fake *fake, uint32_t slot, const uint8_t *utrd)
{
    const uint8_t *ucd = (const uint8_t *)&fake->ucd[slot * (SDM845_UFS_UCD_SIZE / 4u)];
    const uint8_t *prdt = ucd + SDM845_UFS_UCD_PRDT_OFFSET;
    uint8_t *response =
        (uint8_t *)&fake->ucd[(slot * (SDM845_UFS_UCD_SIZE / 4u)) +
                              (SDM845_UFS_UCD_RESPONSE_OFFSET / 4u)];
    uint32_t residual = fake->residual;
    uint32_t bytes = 0;
    uint64_t address = 0;
    uint32_t lba = 0;
    uint32_t offset = 0;
    uint32_t sector = 0;

    (void)utrd;
    address = le64_at(prdt, SDM845_UFS_PRDT_ADDR);
    bytes = le32_at(prdt, SDM845_UFS_PRDT_SIZE) + 1u;
    lba = be32_at(ucd, SDM845_UFS_UPIU_CDB_OFFSET + SDM845_UFS_CDB_READ10_LBA);

    for (offset = 0; offset < bytes; offset++) {
        sector = offset / SDM845_UFS_SECTOR_SIZE;
        if (address + offset < DATA_BASE || address + offset >= DATA_BASE + DATA_BYTES) {
            break;
        }
        fake->data[(uint32_t)(address + offset - DATA_BASE)] = data_byte_for(lba, sector, offset);
    }
    /* Residual transfer count, big endian, right after the response header. */
    response[SDM845_UFS_RESPONSE_RESIDUAL_OFFSET + 0u] = (uint8_t)((residual >> 24) & 0xFFu);
    response[SDM845_UFS_RESPONSE_RESIDUAL_OFFSET + 1u] = (uint8_t)((residual >> 16) & 0xFFu);
    response[SDM845_UFS_RESPONSE_RESIDUAL_OFFSET + 2u] = (uint8_t)((residual >> 8) & 0xFFu);
    response[SDM845_UFS_RESPONSE_RESIDUAL_OFFSET + 3u] = (uint8_t)(residual & 0xFFu);
    /* A data transfer is answered with RESPONSE, not with the NOP's NOP_IN; the
     * test can still ask for a reject by setting the transaction itself. */
    if (fake->response_transaction == SDM845_UFS_UPIU_TRANSACTION_NOP_IN) {
        response[0] = SDM845_UFS_UPIU_TRANSACTION_RESPONSE;
    }
}

static void fill_query_response(Fake *fake, uint32_t slot)
{
    uint8_t *ucd = (uint8_t *)&fake->ucd[slot * (SDM845_UFS_UCD_SIZE / 4u)];
    uint8_t *response = ucd + SDM845_UFS_UCD_RESPONSE_OFFSET;
    uint32_t offset;

    /* The answer's transaction code is QUERY_RSP unless the test asked for
     * something else by setting the transaction itself. */
    if (fake->response_transaction == SDM845_UFS_UPIU_TRANSACTION_NOP_IN) {
        response[0] = SDM845_UFS_UPIU_TRANSACTION_QUERY_RSP;
    }
    response[SDM845_UFS_UPIU_QUERY_OFFSET] = (uint8_t)fake->query_answer_opcode;
    response[10] = (uint8_t)((fake->query_length >> 8) & 0xFFu);
    response[11] = (uint8_t)(fake->query_length & 0xFFu);
    for (offset = 0; offset < fake->query_length && offset < sizeof(fake->query_desc); offset++) {
        response[SDM845_UFS_QUERY_RESPONSE_OFFSET + offset] = fake->query_desc[offset];
    }
}

static void complete_nop(Fake *fake, uint32_t doorbell)
{
    uint32_t slot = 0u;

    if (doorbell != 0u) {
        slot = (uint32_t)__builtin_ctz(doorbell);
    }
    {
        uint32_t *utrd = &fake->utrd[slot * (SDM845_UFS_UTRD_SIZE / 4u)];
        uint8_t *ucd = (uint8_t *)&fake->ucd[slot * (SDM845_UFS_UCD_SIZE / 4u)];
        uint8_t *response = ucd + SDM845_UFS_UCD_RESPONSE_OFFSET;

        ((uint8_t *)utrd)[SDM845_UFS_UTRD_OCS] = (uint8_t)(fake->ocs & 0x0Fu);
        response[0] = (uint8_t)fake->response_transaction;
        response[6] = (uint8_t)fake->response_code;
        response[7] = (uint8_t)fake->response_status;
        fake->is |= SDM845_UFS_IS_UTP_TRANSFER_COMPLETE;
        if (ucd[0] == SDM845_UFS_UPIU_TRANSACTION_QUERY_REQ) {
            fill_query_response(fake, slot);
        } else if (((((const uint8_t *)utrd)[SDM845_UFS_UTRD_CONTROL] >> 1) & 0x3u) ==
                   SDM845_UFS_DIR_DEVICE_TO_HOST) {
            fill_read_data(fake, slot, (const uint8_t *)utrd);
        }
    }
}

static int fake_write32(void *cookie, uint32_t address, uint32_t value)
{
    Fake *fake = (Fake *)cookie;
    uint32_t offset = address - REG_BASE;
    if (cookie == NULL || offset >= REG_WORDS * 4u || (offset & 3u) != 0u) {
        return -1;
    }
    push_write(fake, offset, value);
    switch (offset) {
    case SDM845_UFS_REG_UIC_COMMAND:
        fake->uic_opcode = value;
        fake->uic_commands++;
        fake->hcs &= ~SDM845_UFS_HCS_UIC_COMMAND_READY;
        if (value == SDM845_UFS_UIC_LINK_STARTUP) {
            /* A link startup that the UniPro side refuses still completes the
             * UIC command; the refusal arrives in the result byte. */
            if (fake->link_failures > 0u) {
                fake->link_failures--;
                fake->uic_result = 0x0Au;
                if (!fake->uic_never_completes) {
                    complete_uic(fake);
                }
                return 0;
            }
            fake->uic_result = 0u;
            if (fake->link_reports_no_device) {
                fake->hcs &= ~SDM845_UFS_HCS_DEVICE_PRESENT;
            } else {
                fake->hcs |= SDM845_UFS_HCS_DEVICE_PRESENT;
            }
        }
        if (!fake->uic_never_completes) {
            complete_uic(fake);
        }
        return 0;
    case SDM845_UFS_REG_CONTROLLER_ENABLE:
        if ((value & SDM845_UFS_HCE_ENABLE) != 0u) {
            fake->hce = fake->hce_never_starts ? 0u : SDM845_UFS_HCE_ENABLE;
        } else if (!fake->hce_stuck_on) {
            fake->hce = 0u;
        }
        return 0;
    case SDM845_UFS_REG_UIC_ARG_1:
        fake->uic_arg1 = value;
        return 0;
    case SDM845_UFS_REG_UIC_ARG_2:
        fake->uic_arg2 = value;
        return 0;
    case SDM845_UFS_REG_UIC_ARG_3:
        fake->uic_arg3 = value;
        return 0;
    case SDM845_UFS_REG_INTERRUPT_STATUS:
        fake->is &= ~value;
        return 0;
    case SDM845_UFS_REG_UTRL_DOORBELL:
        fake->doorbell = value;
        if (value != 0u && !fake->nop_never_completes) {
            complete_nop(fake, value);
            fake->doorbell = 0u;
        }
        return 0;
    default:
        fake->regs[offset / 4u] = value;
        return 0;
    }
}

static int fake_write_bytes(void *cookie, uint32_t address, const uint8_t *bytes, uint32_t length)
{
    Fake *fake = (Fake *)cookie;
    if (cookie == NULL || bytes == NULL) {
        return -1;
    }
    if (address >= UTRD_BASE && address + length <= UTRD_BASE + UTRD_WORDS * 4u) {
        memcpy((uint8_t *)fake->utrd + (address - UTRD_BASE), bytes, length);
        return 0;
    }
    if (address >= UCD_BASE && address + length <= UCD_BASE + UCD_WORDS * 4u) {
        memcpy((uint8_t *)fake->ucd + (address - UCD_BASE), bytes, length);
        return 0;
    }
    return -1; /* the data window is the controller's to write, not the host's */
}

static int fake_read_bytes(void *cookie, uint32_t address, uint8_t *bytes, uint32_t length)
{
    Fake *fake = (Fake *)cookie;
    if (cookie == NULL || bytes == NULL) {
        return -1;
    }
    if (address >= UTRD_BASE && address + length <= UTRD_BASE + UTRD_WORDS * 4u) {
        memcpy(bytes, (uint8_t *)fake->utrd + (address - UTRD_BASE), length);
        return 0;
    }
    if (address >= UCD_BASE && address + length <= UCD_BASE + UCD_WORDS * 4u) {
        memcpy(bytes, (uint8_t *)fake->ucd + (address - UCD_BASE), length);
        return 0;
    }
    if (address >= DATA_BASE && address + length <= DATA_BASE + DATA_BYTES) {
        memcpy(bytes, fake->data + (address - DATA_BASE), length);
        return 0;
    }
    return -1;
}

static int fake_delay_us(void *cookie, uint32_t microseconds)
{
    Fake *fake = (Fake *)cookie;
    if (cookie == NULL) {
        return -1;
    }
    fake->elapsed_us += microseconds;
    return 0;
}

static Sdm845UfsIo fake_io(Fake *fake)
{
    Sdm845UfsIo io;
    memset(&io, 0, sizeof(io));
    io.cookie = fake;
    io.read32 = fake_read32;
    io.write32 = fake_write32;
    io.write_bytes = fake_write_bytes;
    io.read_bytes = fake_read_bytes;
    io.delay_us = fake_delay_us;
    return io;
}

static Sdm845UfsConfig make_config(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsDefaultConfig(&config, fake_io(fake), REG_BASE, UTRD_BASE, UCD_BASE);
    config.slot = 0u;
    return config;
}

static void case_geometry(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("geometry\n");
    CHECK_EQ(config.base, REG_BASE);
    CHECK_EQ(config.slots, 32u);
    CHECK_EQ(config.poll_budget, 100u);
    CHECK_EQ(SDM845_UFS_REG_UIC_COMMAND, 0x90u);
    CHECK_EQ(SDM845_UFS_REG_UIC_ARG_3, 0x9Cu);
    CHECK_EQ(SDM845_UFS_REG_UTRL_DOORBELL, 0x58u);
    CHECK_EQ(SDM845_UFS_UPIU_HEADER_SIZE, 12u);
    CHECK_EQ(SDM845_UFS_UPIU_REQUEST_SIZE, 32u);
    CHECK_EQ(SDM845_UFS_UCD_RESPONSE_OFFSET >> 2, 128u);
    CHECK_EQ(SDM845_UFS_UCD_PRDT_OFFSET >> 2, 256u);
    CHECK_EQ(SDM845_UFS_UIC_ARG_MIB_SEL(0x1571u, 4u), 0x15710004u);
    CHECK_EQ(SDM845_UFS_UIC_ARG_ATTR_TYPE(4u), 0x00040000u);
    CHECK_EQ(SDM845_UFS_UIC_RESULT_MASK, 0xFFu);
    CHECK_EQ(SDM845_UFS_REG_UIC_ERROR_CODE_PHY_ADAPTER_LAYER, 0x38u);
    CHECK_EQ(SDM845_UFS_UIC_LINK_STARTUP, 0x16u);
    CHECK_EQ(SDM845_UFS_LINK_STARTUP_RETRIES, 3u);
    CHECK_EQ(SDM845_UFS_HCE_POLLS, 50u);
    CHECK_EQ(SDM845_UFS_HCE_STOP_POLLS, 10u);
}

static void case_init(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("init\n");
    CHECK_EQ(Sdm845UfsInit(&config, &result), Sdm845UfsSuccess);
    CHECK_EQ(fake->write_count, 3u);
    CHECK_EQ(fake->writes[0], SDM845_UFS_REG_UTRL_BASE_L);
    CHECK_EQ(fake->write_values[0], UTRD_BASE);
    CHECK_EQ(fake->writes[1], SDM845_UFS_REG_UTRL_BASE_H);
    CHECK_EQ(fake->write_values[1], 0u);
    CHECK_EQ(fake->writes[2], SDM845_UFS_REG_UTRL_RUN_STOP);
    CHECK_EQ(fake->write_values[2], SDM845_UFS_RUN_STOP_ENABLE);
    CHECK_EQ(result.hcs & SDM845_UFS_HCS_DEVICE_PRESENT, SDM845_UFS_HCS_DEVICE_PRESENT);
    CHECK_EQ(result.writes, 3u);
    if (result.reads < 3u) {
        printf("  expected at least three reads, got %u\n", result.reads);
        failures++;
    }
}

static void case_init_not_ready(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    fake->hcs = SDM845_UFS_HCS_DEVICE_PRESENT;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    config.poll_budget = 5u;
    printf("init not ready\n");
    CHECK_EQ(Sdm845UfsInit(&config, &result), Sdm845UfsNotReady);
    CHECK_EQ(result.polls, 5u);
    CHECK_EQ(fake->write_count, 0u);
}

static void case_init_no_device(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    fake->hcs = SDM845_UFS_HCS_READY_MASK;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("init without a device\n");
    CHECK_EQ(Sdm845UfsInit(&config, &result), Sdm845UfsNotReady);
    CHECK_EQ(fake->write_count, 0u);
}

static void case_init_capabilities(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    fake->cap = 0u;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("init on a one-slot controller\n");
    CHECK_EQ(Sdm845UfsInit(&config, &result), Sdm845UfsArgument);
    CHECK_EQ(fake->write_count, 0u);

    fake_reset(fake);
    fake->cap = 4u;
    config = make_config(fake);
    config.slot = 4u;
    config.slots = 8u;
    memset(&result, 0, sizeof(result));
    printf("init on a slot the controller lacks\n");
    CHECK_EQ(Sdm845UfsInit(&config, &result), Sdm845UfsArgument);
    CHECK_EQ(fake->write_count, 0u);
}

static void case_start_controller(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("controller start\n");
    CHECK_EQ(Sdm845UfsStartController(&config, &result), Sdm845UfsSuccess);
    CHECK_EQ(fake->write_count, 1u);
    CHECK_EQ(fake->writes[0], SDM845_UFS_REG_CONTROLLER_ENABLE);
    CHECK_EQ(fake->write_values[0], SDM845_UFS_HCE_ENABLE);
    CHECK_EQ(fake->hce, SDM845_UFS_HCE_ENABLE);
    CHECK_EQ(result.writes, 1u);
    CHECK_EQ(result.polls, 1u);
    if (result.elapsed_us < SDM845_UFS_HCE_SETTLE_US) {
        printf("  expected the hba settle delay, elapsed %u us\n", result.elapsed_us);
        failures++;
    }
}

static void case_start_restart(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    fake->hce = SDM845_UFS_HCE_ENABLE; /* someone left the controller running */
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("controller restart\n");
    CHECK_EQ(Sdm845UfsStartController(&config, &result), Sdm845UfsSuccess);
    CHECK_EQ(fake->write_count, 2u);
    CHECK_EQ(fake->writes[0], SDM845_UFS_REG_CONTROLLER_ENABLE);
    CHECK_EQ(fake->write_values[0], SDM845_UFS_HCE_DISABLE);
    CHECK_EQ(fake->writes[1], SDM845_UFS_REG_CONTROLLER_ENABLE);
    CHECK_EQ(fake->write_values[1], SDM845_UFS_HCE_ENABLE);
    CHECK_EQ(result.writes, 2u);
}

static void case_start_stuck(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    fake->hce = SDM845_UFS_HCE_ENABLE;
    fake->hce_stuck_on = 1;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("controller that will not stop\n");
    CHECK_EQ(Sdm845UfsStartController(&config, &result), Sdm845UfsNotReady);
    CHECK_EQ(fake->write_count, 1u);
    CHECK_EQ(fake->write_values[0], SDM845_UFS_HCE_DISABLE);
    CHECK_EQ(result.polls, SDM845_UFS_HCE_STOP_POLLS);
}

static void case_start_never_ready(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    fake->hce_never_starts = 1;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("controller that never raises HCE\n");
    CHECK_EQ(Sdm845UfsStartController(&config, &result), Sdm845UfsNotReady);
    CHECK_EQ(fake->write_count, 1u);
    CHECK_EQ(fake->write_values[0], SDM845_UFS_HCE_ENABLE);
    CHECK_EQ(result.polls, SDM845_UFS_HCE_POLLS);
}

static void case_link_startup(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    fake->hcs = SDM845_UFS_HCS_READY_MASK;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("link startup\n");
    CHECK_EQ(Sdm845UfsLinkStartup(&config, &result), Sdm845UfsSuccess);
    CHECK_EQ(fake->uic_commands, 1u);
    CHECK_EQ(fake->uic_opcode, SDM845_UFS_UIC_LINK_STARTUP);
    CHECK_EQ(fake->uic_arg1, 0u);
    CHECK_EQ(fake->uic_arg2, 0u);
    CHECK_EQ(fake->uic_arg3, 0u);
    CHECK_EQ(result.uic_result, 0u);
    CHECK_EQ(result.hcs & SDM845_UFS_HCS_DEVICE_PRESENT, SDM845_UFS_HCS_DEVICE_PRESENT);
    /* UECPA is read once, after the link came up, to clear the line reset's
     * leftover error code. */
    CHECK_EQ(fake->phy_error_reads, 1u);
    /* ARG1, ARG2, ARG3, the UIC command itself, and the interrupt status
     * write that clears the completion bit. */
    CHECK_EQ(fake->write_count, 5u);
}

static void case_link_retries(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    fake->link_failures = 2u;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("link startup that needs the driver's retries\n");
    CHECK_EQ(Sdm845UfsLinkStartup(&config, &result), Sdm845UfsSuccess);
    /* Three UIC attempts (each five writes: ARG1, ARG2, ARG3, UICCMD and the
     * interrupt status clear) plus the controller restarts the driver runs
     * between attempts: the first restart starts a controller that was never
     * on (one write), the second has to stop it first (two writes). */
    CHECK_EQ(fake->uic_commands, 3u);
    CHECK_EQ(fake->write_count, 18u);
    CHECK_EQ(result.uic_result, 0u);
    CHECK_EQ(fake->phy_error_reads, 1u);
}

static void case_link_exhausted(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    fake->link_failures = 99u;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("link startup that never comes up\n");
    CHECK_EQ(Sdm845UfsLinkStartup(&config, &result), Sdm845UfsUicFailed);
    /* One attempt plus DME_LINKSTARTUP_RETRIES of them. */
    CHECK_EQ(fake->uic_commands, 1u + SDM845_UFS_LINK_STARTUP_RETRIES);
    CHECK_EQ(result.uic_result, 0x0Au);
    CHECK_EQ(fake->phy_error_reads, 0u);
}

static void case_link_no_device(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    fake->link_reports_no_device = 1;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("link startup without a device\n");
    CHECK_EQ(Sdm845UfsLinkStartup(&config, &result), Sdm845UfsNoDevice);
    CHECK_EQ(fake->uic_commands, 1u);
    CHECK_EQ(fake->phy_error_reads, 0u);
    CHECK_EQ(result.hcs & SDM845_UFS_HCS_DEVICE_PRESENT, 0u);
}

static void case_uic_get(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;
    uint32_t value = 0u;

    fake_reset(fake);
    fake->uic_result = 0u;
    fake->arg3_value = 0x5Au;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("uic get\n");
    CHECK_EQ(Sdm845UfsUicRead(&config, 0x1571u, 4u, 0, &value, &result), Sdm845UfsSuccess);
    CHECK_EQ(value, 0x5Au);
    CHECK_EQ(fake->uic_commands, 1u);
    CHECK_EQ(fake->uic_opcode, SDM845_UFS_UIC_DME_GET);
    CHECK_EQ(fake->uic_arg1, 0x15710004u);
    CHECK_EQ(fake->uic_arg2, 0u);
    CHECK_EQ(fake->uic_arg3, 0u);
    CHECK_EQ(fake->is, 0u);
    CHECK_EQ(result.uic_result, 0u);
    CHECK_EQ(result.writes, 5u);

    fake_reset(fake);
    fake->arg3_value = 0x11u;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("uic peer get\n");
    CHECK_EQ(Sdm845UfsUicRead(&config, 0x1560u, 0u, 1, &value, &result), Sdm845UfsSuccess);
    CHECK_EQ(fake->uic_opcode, SDM845_UFS_UIC_DME_PEER_GET);
    CHECK_EQ(value, 0x11u);
}

static void case_uic_failure(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;
    uint32_t value = 0xBEEFu;

    fake_reset(fake);
    fake->uic_result = 0x09u;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("uic failure\n");
    CHECK_EQ(Sdm845UfsUicRead(&config, 0x1571u, 4u, 0, &value, &result), Sdm845UfsUicFailed);
    CHECK_EQ(result.uic_result, 0x09u);
    CHECK_EQ(value, 0xBEEFu);

    fake_reset(fake);
    fake->uic_never_completes = 1;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    config.poll_budget = 3u;
    printf("uic timeout\n");
    CHECK_EQ(Sdm845UfsUicRead(&config, 0x1571u, 4u, 0, &value, &result), Sdm845UfsTimeout);
    /* One poll for the ready bit, then poll_budget polls for the completion. */
    CHECK_EQ(result.polls, 4u);
}

static void case_uic_write(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("uic write\n");
    CHECK_EQ(Sdm845UfsUicWrite(&config, 0x1550u, 1u, 4u, 0x1234u, 0, &result), Sdm845UfsSuccess);
    CHECK_EQ(fake->uic_opcode, SDM845_UFS_UIC_DME_SET);
    CHECK_EQ(fake->uic_arg1, 0x15500001u);
    CHECK_EQ(fake->uic_arg2, 0x00040000u);
    CHECK_EQ(fake->uic_arg3, 0x1234u);
    CHECK_EQ(Sdm845UfsUicWrite(&config, 0x1550u, 1u, 4u, 1u, 1, &result), Sdm845UfsSuccess);
    CHECK_EQ(fake->uic_opcode, SDM845_UFS_UIC_DME_PEER_SET);
}

static void case_nop_out(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;
    uint8_t utrd[SDM845_UFS_UTRD_SIZE];
    uint8_t upiu[SDM845_UFS_UPIU_REQUEST_SIZE];

    fake_reset(fake);
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("nop out\n");
    CHECK_EQ(Sdm845UfsNopOut(&config, &result), Sdm845UfsSuccess);
    CHECK_EQ(result.ocs, SDM845_UFS_OCS_SUCCESS);
    CHECK_EQ(result.transaction, SDM845_UFS_UPIU_TRANSACTION_NOP_IN);
    CHECK_EQ(result.writes, 2u); /* doorbell and the interrupt clear */
    CHECK_EQ(fake->uic_commands, 0u);
    memcpy(utrd, fake->utrd, SDM845_UFS_UTRD_SIZE);
    CHECK_EQ(utrd[SDM845_UFS_UTRD_CONTROL], 0x10u);
    CHECK_EQ(utrd[SDM845_UFS_UTRD_OCS], SDM845_UFS_OCS_SUCCESS);
    CHECK_EQ(utrd[SDM845_UFS_UTRD_DESC_BASE], UCD_BASE & 0xFFu);
    CHECK_EQ(utrd[SDM845_UFS_UTRD_RESPONSE_LENGTH] | (utrd[SDM845_UFS_UTRD_RESPONSE_LENGTH + 1] << 8),
             128u);
    CHECK_EQ(utrd[SDM845_UFS_UTRD_PRDT_LENGTH] | (utrd[SDM845_UFS_UTRD_PRDT_LENGTH + 1] << 8), 0u);
    CHECK_EQ(utrd[SDM845_UFS_UTRD_PRDT_OFFSET] | (utrd[SDM845_UFS_UTRD_PRDT_OFFSET + 1] << 8), 256u);
    memcpy(upiu, fake->ucd, SDM845_UFS_UPIU_REQUEST_SIZE);
    CHECK_EQ(upiu[0], SDM845_UFS_UPIU_TRANSACTION_NOP_OUT);
    CHECK_EQ(upiu[3], 0u);
    {
        uint32_t index;
        uint32_t nonzero = 0u;
        for (index = 0; index < SDM845_UFS_UPIU_REQUEST_SIZE; index++) {
            if (index != 0u && upiu[index] != 0u) {
                nonzero++;
            }
        }
        CHECK_EQ(nonzero, 0u);
    }
    CHECK_EQ(fake->is, 0u);
}

static void case_nop_slot(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;
    uint8_t utrd[SDM845_UFS_UTRD_SIZE];

    fake_reset(fake);
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    config.slot = 3u;
    printf("nop out on slot three\n");
    CHECK_EQ(Sdm845UfsNopOut(&config, &result), Sdm845UfsSuccess);
    memcpy(utrd, fake->utrd + 3u * SDM845_UFS_UTRD_SIZE, SDM845_UFS_UTRD_SIZE);
    CHECK_EQ(utrd[SDM845_UFS_UTRD_DESC_BASE], (UCD_BASE + 3u * SDM845_UFS_UCD_SIZE) & 0xFFu);
    CHECK_EQ(fake->ucd[3u * (SDM845_UFS_UCD_SIZE / 4u)] & 0xFFu, SDM845_UFS_UPIU_TRANSACTION_NOP_OUT);
    CHECK_EQ(fake->write_values[0], 1u << 3u);
}

static void case_nop_failures(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    fake->ocs = 0x05u;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("nop out with a failed status\n");
    CHECK_EQ(Sdm845UfsNopOut(&config, &result), Sdm845UfsTransferFailed);
    CHECK_EQ(result.ocs, 0x05u);

    fake_reset(fake);
    fake->response_transaction = 0x3Fu;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("nop out answered with a reject\n");
    CHECK_EQ(Sdm845UfsNopOut(&config, &result), Sdm845UfsBadResponse);
    CHECK_EQ(result.transaction, 0x3Fu);

    fake_reset(fake);
    fake->response_code = 1u;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("nop out answered with a failure code\n");
    CHECK_EQ(Sdm845UfsNopOut(&config, &result), Sdm845UfsBadResponse);

    fake_reset(fake);
    fake->nop_never_completes = 1;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    config.poll_budget = 2u;
    printf("nop out that is never answered\n");
    CHECK_EQ(Sdm845UfsNopOut(&config, &result), Sdm845UfsTimeout);
    CHECK_EQ(result.polls, 2u);
}

static void case_refusals(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;
    uint32_t value = 0u;

    fake_reset(fake);
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("refusals\n");
    CHECK_EQ(Sdm845UfsInit(NULL, &result), Sdm845UfsArgument);
    CHECK_EQ(Sdm845UfsUicCommand(&config, 0x01u, 0u, 0u, 0u, NULL), Sdm845UfsArgument);
    CHECK_EQ(Sdm845UfsUicCommand(&config, 0x100u, 0u, 0u, 0u, &result), Sdm845UfsArgument);
    CHECK_EQ(Sdm845UfsUicRead(&config, 0x1u, 0u, 0, NULL, &result), Sdm845UfsArgument);
    CHECK_EQ(Sdm845UfsUicRead(&config, 0x10000u, 0u, 0, &value, &result), Sdm845UfsArgument);
    CHECK_EQ(Sdm845UfsUicWrite(&config, 0x1u, 0u, 0x100u, 0u, 0, &result), Sdm845UfsArgument);
    CHECK_EQ(Sdm845UfsNopOut(NULL, &result), Sdm845UfsArgument);
    CHECK_EQ(Sdm845UfsNopOut(&config, NULL), Sdm845UfsArgument);

    config = make_config(fake);
    config.io.read32 = NULL;
    CHECK_EQ(Sdm845UfsInit(&config, &result), Sdm845UfsArgument);
    config = make_config(fake);
    config.io.read_bytes = NULL;
    CHECK_EQ(Sdm845UfsNopOut(&config, &result), Sdm845UfsArgument);
    config = make_config(fake);
    config.poll_budget = 0u;
    CHECK_EQ(Sdm845UfsInit(&config, &result), Sdm845UfsArgument);
    config = make_config(fake);
    config.slot = 32u;
    CHECK_EQ(Sdm845UfsInit(&config, &result), Sdm845UfsArgument);
    CHECK_EQ(Sdm845UfsNopOut(&config, &result), Sdm845UfsArgument);
    CHECK_EQ(fake->write_count, 0u);
    CHECK_EQ(fake->uic_commands, 0u);

    fake_reset(fake);
    config = make_config(fake);
    fake->fail_cap_read = 1;
    printf("refusals with an unreadable capability word\n");
    CHECK_EQ(Sdm845UfsInit(&config, &result), Sdm845UfsArgument);
    CHECK_EQ(fake->write_count, 0u);
}

static void case_read_geometry(Fake *fake)
{
    (void)fake;
    printf("read geometry\n");
    CHECK_EQ(SDM845_UFS_UPIU_TRANSACTION_COMMAND, 0x01u);
    CHECK_EQ(SDM845_UFS_UPIU_TRANSACTION_RESPONSE, 0x21u);
    CHECK_EQ(SDM845_UFS_UPIU_FLAGS_READ, 0x40u);
    CHECK_EQ(SDM845_UFS_UPIU_CMD_SET_TYPE_SCSI, 0x0u);
    CHECK_EQ(SDM845_UFS_UPIU_CMD_LENGTH, 12u);
    CHECK_EQ(SDM845_UFS_UPIU_CDB_OFFSET, 16u);
    CHECK_EQ(SDM845_UFS_CDB_READ10, 0x28u);
    CHECK_EQ(SDM845_UFS_CDB_READ10_LBA, 2u);
    CHECK_EQ(SDM845_UFS_CDB_READ10_LENGTH, 7u);
    CHECK_EQ(SDM845_UFS_SECTOR_SIZE, 512u);
    CHECK_EQ(SDM845_UFS_MAX_READ_SECTORS, 128u);
    CHECK_EQ(SDM845_UFS_PRDT_ENTRY_SIZE, 16u);
    CHECK_EQ(SDM845_UFS_PRDT_ADDR, 0u);
    CHECK_EQ(SDM845_UFS_PRDT_SIZE, 12u);
    CHECK_EQ(SDM845_UFS_PRDT_OFFSET_DWORDS, 256u);
    CHECK_EQ(SDM845_UFS_RESPONSE_OFFSET_DWORDS, 128u);
    CHECK_EQ(SDM845_UFS_RESPONSE_LENGTH_DWORDS, 128u);
    CHECK_EQ(SDM845_UFS_RESPONSE_RESIDUAL_OFFSET, 12u);
    CHECK_EQ(SDM845_UFS_UTRD_CONTROL_READ, 0x14u);
    CHECK_EQ(SDM845_UFS_UTRD_CONTROL_READ,
             (SDM845_UFS_DIR_DEVICE_TO_HOST << 1) | (SDM845_UFS_CMD_TYPE_UFS << 4));
}

static void case_read_transfer(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;
    uint8_t utrd[SDM845_UFS_UTRD_SIZE];
    uint8_t upiu[SDM845_UFS_UPIU_REQUEST_SIZE];
    uint8_t prdt[SDM845_UFS_PRDT_ENTRY_SIZE];
    uint32_t index;
    uint32_t mismatch = 0u;

    fake_reset(fake);
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("read eight sectors\n");
    CHECK_EQ(Sdm845UfsRead(&config, 0x1234u, 8u, DATA_BASE, &result), Sdm845UfsSuccess);
    CHECK_EQ(result.ocs, SDM845_UFS_OCS_SUCCESS);
    CHECK_EQ(result.transaction, SDM845_UFS_UPIU_TRANSACTION_RESPONSE);
    CHECK_EQ(result.residual, 0u);
    CHECK_EQ(result.lba, 0x1234u);
    CHECK_EQ(result.sectors, 8u);
    CHECK_EQ(result.writes, 2u); /* doorbell and the interrupt clear */
    CHECK_EQ(result.polls, 1u);

    memcpy(upiu, fake->ucd, SDM845_UFS_UPIU_REQUEST_SIZE);
    CHECK_EQ(upiu[0], SDM845_UFS_UPIU_TRANSACTION_COMMAND);
    CHECK_EQ(upiu[1], SDM845_UFS_UPIU_FLAGS_READ);
    CHECK_EQ(upiu[2], 0u);
    CHECK_EQ(upiu[3], 0u);
    CHECK_EQ(upiu[4], 0u);
    CHECK_EQ(upiu[10], 0u);
    CHECK_EQ(upiu[11], 0u);
    CHECK_EQ(be32_at(upiu, SDM845_UFS_UPIU_CMD_LENGTH), 8u * SDM845_UFS_SECTOR_SIZE);
    CHECK_EQ(upiu[SDM845_UFS_UPIU_CDB_OFFSET], SDM845_UFS_CDB_READ10);
    CHECK_EQ(be32_at(upiu, SDM845_UFS_UPIU_CDB_OFFSET + SDM845_UFS_CDB_READ10_LBA), 0x1234u);
    CHECK_EQ(be16_at(upiu, SDM845_UFS_UPIU_CDB_OFFSET + SDM845_UFS_CDB_READ10_LENGTH), 8u);
    CHECK_EQ(upiu[17], 0u);
    CHECK_EQ(upiu[25], 0u);

    memcpy(prdt, (const uint8_t *)fake->ucd + SDM845_UFS_UCD_PRDT_OFFSET,
           SDM845_UFS_PRDT_ENTRY_SIZE);
    CHECK_EQ(le64_at(prdt, SDM845_UFS_PRDT_ADDR), (uint64_t)DATA_BASE);
    CHECK_EQ(le32_at(prdt, SDM845_UFS_PRDT_RESERVED), 0u);
    CHECK_EQ(le32_at(prdt, SDM845_UFS_PRDT_SIZE), 8u * SDM845_UFS_SECTOR_SIZE - 1u);

    memcpy(utrd, fake->utrd, SDM845_UFS_UTRD_SIZE);
    CHECK_EQ(utrd[SDM845_UFS_UTRD_CONTROL], SDM845_UFS_UTRD_CONTROL_READ);
    CHECK_EQ(utrd[SDM845_UFS_UTRD_OCS], SDM845_UFS_OCS_SUCCESS);
    CHECK_EQ(le64_at(utrd, SDM845_UFS_UTRD_DESC_BASE), (uint64_t)UCD_BASE);
    CHECK_EQ(le16_at(utrd, SDM845_UFS_UTRD_RESPONSE_LENGTH),
             (uint32_t)SDM845_UFS_RESPONSE_LENGTH_DWORDS);
    CHECK_EQ(le16_at(utrd, SDM845_UFS_UTRD_RESPONSE_OFFSET),
             (uint32_t)SDM845_UFS_RESPONSE_OFFSET_DWORDS);
    CHECK_EQ(le16_at(utrd, SDM845_UFS_UTRD_PRDT_LENGTH), (uint32_t)SDM845_UFS_PRDT_ENTRIES_ONE);
    CHECK_EQ(le16_at(utrd, SDM845_UFS_UTRD_PRDT_OFFSET),
             (uint32_t)SDM845_UFS_PRDT_OFFSET_DWORDS);

    for (index = 0; index < 8u * SDM845_UFS_SECTOR_SIZE; index++) {
        if (fake->data[index] != data_byte_for(0x1234u, index / SDM845_UFS_SECTOR_SIZE, index)) {
            mismatch++;
        }
    }
    CHECK_EQ(mismatch, 0u);
    CHECK_EQ(fake->is, 0u);
}

static void case_read_short_and_failures(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    fake->residual = 2u * SDM845_UFS_SECTOR_SIZE;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("read answered short\n");
    CHECK_EQ(Sdm845UfsRead(&config, 0u, 8u, DATA_BASE, &result), Sdm845UfsShortTransfer);
    CHECK_EQ(result.residual, 2u * SDM845_UFS_SECTOR_SIZE);

    fake_reset(fake);
    fake->ocs = 0x05u;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("read with a failed status\n");
    CHECK_EQ(Sdm845UfsRead(&config, 0u, 8u, DATA_BASE, &result), Sdm845UfsTransferFailed);
    CHECK_EQ(result.ocs, 0x05u);

    fake_reset(fake);
    fake->response_transaction = 0x3Fu;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("read answered with a reject\n");
    CHECK_EQ(Sdm845UfsRead(&config, 0u, 8u, DATA_BASE, &result), Sdm845UfsBadResponse);
    CHECK_EQ(result.transaction, 0x3Fu);

    fake_reset(fake);
    fake->response_status = 0x02u; /* CHECK CONDITION */
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("read answered with a check condition\n");
    CHECK_EQ(Sdm845UfsRead(&config, 0u, 8u, DATA_BASE, &result), Sdm845UfsBadResponse);

    fake_reset(fake);
    fake->nop_never_completes = 1;
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    config.poll_budget = 2u;
    printf("read that is never answered\n");
    CHECK_EQ(Sdm845UfsRead(&config, 0u, 8u, DATA_BASE, &result), Sdm845UfsTimeout);
    CHECK_EQ(result.polls, 2u);
}

static void case_read_refusals(Fake *fake)
{
    Sdm845UfsConfig config;
    Sdm845UfsResult result;

    fake_reset(fake);
    memset(&result, 0, sizeof(result));
    config = make_config(fake);
    printf("read refusals\n");
    CHECK_EQ(Sdm845UfsRead(&config, 0u, 0u, DATA_BASE, &result), Sdm845UfsArgument);
    CHECK_EQ(Sdm845UfsRead(&config, 0u, SDM845_UFS_MAX_READ_SECTORS + 1u, DATA_BASE, &result),
             Sdm845UfsArgument);
    CHECK_EQ(Sdm845UfsRead(&config, 0u, 1u, 0u, &result), Sdm845UfsArgument);
    CHECK_EQ(Sdm845UfsRead(&config, 0u, 1u, DATA_BASE + 2u, &result), Sdm845UfsArgument);
    CHECK_EQ(Sdm845UfsRead(&config, 0u, 1u, DATA_BASE, NULL), Sdm845UfsArgument);
    config = make_config(fake);
    config.io.write_bytes = NULL;
    CHECK_EQ(Sdm845UfsRead(&config, 0u, 1u, DATA_BASE, &result), Sdm845UfsArgument);
    CHECK_EQ(fake->write_count, 0u);
    CHECK_EQ(fake->doorbell, 0u);
}

static void query_device_descriptor(Fake *fake)
{
    memset(fake->query_desc, 0, sizeof(fake->query_desc));
    fake->query_length = 0x40u;
    fake->query_desc[SDM845_UFS_DESC_LENGTH_OFFSET] = 0x40u;
    fake->query_desc[SDM845_UFS_DESC_TYPE_OFFSET] = SDM845_UFS_DEVICE_DESC_TYPE;
    fake->query_desc[SDM845_UFS_DEVICE_DESC_NUM_LU] = 0x06u;
    fake->query_desc[SDM845_UFS_DEVICE_DESC_SPEC_VER] = 0x03u;
    fake->query_desc[SDM845_UFS_DEVICE_DESC_SPEC_VER + 1u] = 0x00u;
    fake->query_desc[SDM845_UFS_DEVICE_DESC_MANF_ID] = 0x01u;
    fake->query_desc[SDM845_UFS_DEVICE_DESC_MANF_ID + 1u] = 0xADu;
}

static void case_query_geometry(Fake *fake)
{
    uint8_t upiu[SDM845_UFS_UPIU_REQUEST_SIZE];

    printf("query geometry\n");
    fake_reset(fake);
    Sdm845UfsQueryUpiu(upiu, 3u, SDM845_UFS_QUERY_IDN_DEVICE, 0u, 0u, 0x40u);
    CHECK_EQ(upiu[0], SDM845_UFS_UPIU_TRANSACTION_QUERY_REQ);
    CHECK_EQ(upiu[1], 0u); /* no data segment in the request */
    CHECK_EQ(upiu[3], 3u);
    CHECK_EQ(upiu[SDM845_UFS_UPIU_FUNC_OFFSET], SDM845_UFS_UPIU_QUERY_FUNC_READ);
    CHECK_EQ(upiu[SDM845_UFS_UPIU_QUERY_OFFSET], SDM845_UFS_QUERY_OPCODE_READ_DESC);
    CHECK_EQ(upiu[SDM845_UFS_UPIU_QUERY_OFFSET + 1u], SDM845_UFS_QUERY_IDN_DEVICE);
    CHECK_EQ(upiu[SDM845_UFS_UPIU_QUERY_OFFSET + 2u], 0u);
    CHECK_EQ(upiu[SDM845_UFS_UPIU_QUERY_OFFSET + 3u], 0u);
    CHECK_EQ(upiu[SDM845_UFS_UPIU_QUERY_OFFSET + SDM845_UFS_QUERY_LENGTH_OFFSET], 0u);
    CHECK_EQ(upiu[SDM845_UFS_UPIU_QUERY_OFFSET + SDM845_UFS_QUERY_LENGTH_OFFSET + 1u], 0x40u);
    CHECK_EQ(SDM845_UFS_UPIU_QUERY_OFFSET + SDM845_UFS_QUERY_OSF_SIZE,
             SDM845_UFS_UPIU_REQUEST_SIZE);
    CHECK_EQ(SDM845_UFS_QUERY_RESPONSE_OFFSET, SDM845_UFS_UPIU_REQUEST_SIZE);
}

static void case_read_descriptor(Fake *fake)
{
    uint8_t data[64];
    Sdm845UfsConfig config;
    Sdm845UfsResult result;
    uint32_t length = 0u;
    uint8_t *ucd = NULL;
    uint32_t *utrd = NULL;

    printf("device descriptor\n");
    fake_reset(fake);
    query_device_descriptor(fake);
    config = make_config(fake);
    memset(data, 0, sizeof(data));
    memset(&result, 0, sizeof(result));
    CHECK_EQ(Sdm845UfsReadDescriptor(&config, SDM845_UFS_QUERY_IDN_DEVICE, 0u, 0u, data,
                                     sizeof(data), &length, &result),
             Sdm845UfsSuccess);
    CHECK_EQ(length, 0x40u);
    CHECK_EQ(result.descriptor_length, 0x40u);
    CHECK_EQ(result.manufacturer_id, 0x01ADu);
    CHECK_EQ(result.spec_version, 0x0300u);
    CHECK_EQ(result.transaction, SDM845_UFS_UPIU_TRANSACTION_QUERY_RSP);
    CHECK_EQ(result.ocs, SDM845_UFS_OCS_SUCCESS);
    CHECK_EQ(data[SDM845_UFS_DEVICE_DESC_NUM_LU], 0x06u);
    CHECK_EQ(fake->write_values[0], 1u); /* the doorbell, cleared once it completed */
    CHECK_EQ(fake->write_count, 2u); /* the doorbell and the interrupt clear */
    /* The request the module left in the command descriptor, and the UTRD. */
    ucd = (uint8_t *)&fake->ucd[0];
    CHECK_EQ(ucd[0], SDM845_UFS_UPIU_TRANSACTION_QUERY_REQ);
    CHECK_EQ(ucd[SDM845_UFS_UPIU_QUERY_OFFSET], SDM845_UFS_QUERY_OPCODE_READ_DESC);
    CHECK_EQ(ucd[SDM845_UFS_UPIU_QUERY_OFFSET + 1u], SDM845_UFS_QUERY_IDN_DEVICE);
    CHECK_EQ(ucd[SDM845_UFS_UPIU_QUERY_OFFSET + SDM845_UFS_QUERY_LENGTH_OFFSET], 0u);
    CHECK_EQ(ucd[SDM845_UFS_UPIU_QUERY_OFFSET + SDM845_UFS_QUERY_LENGTH_OFFSET + 1u], 0x40u);
    utrd = &fake->utrd[0];
    CHECK_EQ(((uint8_t *)utrd)[SDM845_UFS_UTRD_CONTROL], SDM845_UFS_UTRD_CONTROL_NOP);
    CHECK_EQ(((uint8_t *)utrd)[SDM845_UFS_UTRD_PRDT_LENGTH], 0u);
    CHECK_EQ(((uint8_t *)utrd)[SDM845_UFS_UTRD_PRDT_LENGTH + 1u], 0u);
}

static void case_read_descriptor_failures(Fake *fake)
{
    uint8_t data[64];
    Sdm845UfsConfig config;
    Sdm845UfsResult result;
    uint32_t length = 0u;

    printf("descriptor refusals\n");
    fake_reset(fake);
    query_device_descriptor(fake);
    config = make_config(fake);

    /* A segment length that does not fit the caller's buffer: the module
     * refuses before it rings, so the request never leaves the host. */
    memset(&result, 0, sizeof(result));
    CHECK_EQ(Sdm845UfsReadDescriptor(&config, SDM845_UFS_QUERY_IDN_DEVICE, 0u, 0u, data, 4u,
                                     &length, &result),
             Sdm845UfsArgument);
    CHECK_EQ(length, 0u);

    /* bLength disagreeing with the segment's own length. */
    fake_reset(fake);
    query_device_descriptor(fake);
    fake->query_desc[SDM845_UFS_DESC_LENGTH_OFFSET] = 0x3Fu;
    config = make_config(fake);
    data[0] = 0u;
    CHECK_EQ(Sdm845UfsReadDescriptor(&config, SDM845_UFS_QUERY_IDN_DEVICE, 0u, 0u, data, 0x40u,
                                     &length, &result),
             Sdm845UfsBadDescriptor);

    /* The wrong descriptor type for idn 0. */
    fake_reset(fake);
    query_device_descriptor(fake);
    fake->query_desc[SDM845_UFS_DESC_TYPE_OFFSET] = 0x02u;
    config = make_config(fake);
    CHECK_EQ(Sdm845UfsReadDescriptor(&config, SDM845_UFS_QUERY_IDN_DEVICE, 0u, 0u, data, 0x40u,
                                     &length, &result),
             Sdm845UfsBadDescriptor);

    /* An answer whose opcode is not the read we asked for. */
    fake_reset(fake);
    query_device_descriptor(fake);
    fake->query_answer_opcode = 0x02u;
    config = make_config(fake);
    CHECK_EQ(Sdm845UfsReadDescriptor(&config, SDM845_UFS_QUERY_IDN_DEVICE, 0u, 0u, data, 0x40u,
                                     &length, &result),
             Sdm845UfsBadResponse);

    /* A segment length of one byte, below the descriptor header. */
    fake_reset(fake);
    query_device_descriptor(fake);
    fake->query_length = 1u;
    config = make_config(fake);
    CHECK_EQ(Sdm845UfsReadDescriptor(&config, SDM845_UFS_QUERY_IDN_DEVICE, 0u, 0u, data, 0x40u,
                                     &length, &result),
             Sdm845UfsBadResponse);

    /* An OCS that is not success. */
    fake_reset(fake);
    query_device_descriptor(fake);
    fake->ocs = 5u;
    config = make_config(fake);
    CHECK_EQ(Sdm845UfsReadDescriptor(&config, SDM845_UFS_QUERY_IDN_DEVICE, 0u, 0u, data, 0x40u,
                                     &length, &result),
             Sdm845UfsTransferFailed);

    /* Argument refusals that must not touch the controller. */
    fake_reset(fake);
    query_device_descriptor(fake);
    config = make_config(fake);
    fake->write_count = 0u;
    fake->doorbell = 0u;
    CHECK_EQ(Sdm845UfsReadDescriptor(&config, 0x100u, 0u, 0u, data, 0x40u, &length, &result),
             Sdm845UfsArgument);
    CHECK_EQ(Sdm845UfsReadDescriptor(&config, 0u, 0u, 0u, NULL, 0x40u, &length, &result),
             Sdm845UfsArgument);
    CHECK_EQ(Sdm845UfsReadDescriptor(&config, 0u, 0u, 0u, data, 0x40u, NULL, &result),
             Sdm845UfsArgument);
    CHECK_EQ(Sdm845UfsReadDescriptor(&config, 0u, 0u, 0u, data, 1u, &length, &result),
             Sdm845UfsArgument);
    CHECK_EQ(Sdm845UfsReadDescriptor(&config, 0u, 0u, 0u, data, 0x40u, &length, NULL),
             Sdm845UfsArgument);
    CHECK_EQ(fake->write_count, 0u);
    CHECK_EQ(fake->doorbell, 0u);
}

static void case_names(Fake *fake)
{
    (void)fake;
    printf("status names\n");
    CHECK_EQ(strcmp(Sdm845UfsStatusName(Sdm845UfsSuccess), "success"), 0);
    CHECK_EQ(strcmp(Sdm845UfsStatusName(Sdm845UfsNotReady), "not-ready"), 0);
    CHECK_EQ(strcmp(Sdm845UfsStatusName(Sdm845UfsUicFailed), "uic-failed"), 0);
    CHECK_EQ(strcmp(Sdm845UfsStatusName(Sdm845UfsTransferFailed), "transfer-failed"), 0);
    CHECK_EQ(strcmp(Sdm845UfsStatusName(Sdm845UfsBadResponse), "bad-response"), 0);
    CHECK_EQ(strcmp(Sdm845UfsStatusName(Sdm845UfsTimeout), "timeout"), 0);
    CHECK_EQ(strcmp(Sdm845UfsStatusName(Sdm845UfsArgument), "argument"), 0);
    CHECK_EQ(strcmp(Sdm845UfsStatusName(Sdm845UfsNoDevice), "no-device"), 0);
    CHECK_EQ(strcmp(Sdm845UfsStatusName(Sdm845UfsShortTransfer), "short-transfer"), 0);
    CHECK_EQ(strcmp(Sdm845UfsStatusName(Sdm845UfsBadDescriptor), "bad-descriptor"), 0);
    CHECK_EQ(Sdm845UfsStatusCount, 10);
}

int main(void)
{
    Fake fake;

    failures = 0;
    case_geometry(&fake);
    case_init(&fake);
    case_init_not_ready(&fake);
    case_init_no_device(&fake);
    case_init_capabilities(&fake);
    case_start_controller(&fake);
    case_start_restart(&fake);
    case_start_stuck(&fake);
    case_start_never_ready(&fake);
    case_link_startup(&fake);
    case_link_retries(&fake);
    case_link_exhausted(&fake);
    case_link_no_device(&fake);
    case_uic_get(&fake);
    case_uic_failure(&fake);
    case_uic_write(&fake);
    case_nop_out(&fake);
    case_nop_slot(&fake);
    case_nop_failures(&fake);
    case_read_geometry(&fake);
    case_read_transfer(&fake);
    case_read_short_and_failures(&fake);
    case_read_refusals(&fake);
    case_query_geometry(&fake);
    case_read_descriptor(&fake);
    case_read_descriptor_failures(&fake);
    case_refusals(&fake);
    case_names(&fake);

    if (failures != 0) {
        printf("sdm845-ufs: %d failure(s)\n", failures);
        return 1;
    }
    printf("sdm845-ufs: the doorbell sequence, the UIC handshake, the NOP OUT, one READ(10) with "
           "a zero-based PRDT, one QUERY READ_DESC for the device descriptor and every refusal "
           "path around them passed\n");
    return 0;
}