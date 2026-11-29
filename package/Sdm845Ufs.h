/* Copyright (c) 2026 The UniXNU authors. SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Sdm845Ufs.h - the UFS host controller's command path, the part that does not
 * need the device to answer.
 *
 * WHAT THIS IS
 *
 *   A UFS host controller (UFSHCI) takes two kinds of work: UIC commands that
 *   talk to the UniPro link, and UTP transfer requests that carry a UPIU to the
 *   device through a descriptor list in host memory.  This module implements the
 *   pieces a bring-up needs first:
 *
 *     - the UIC command handshake (wait for HCS.UIC_COMMAND_READY, write the
 *       three argument registers, write UICCMD, poll the interrupt status for
 *       UIC_COMMAND_COMPL, read the result code out of argument 2),
 *     - the UIC command encodings for DME_GET / DME_SET and their peer forms,
 *     - one UTP transfer request: compose the request UPIU in the command
 *       descriptor, fill the UTRD around it, ring the doorbell, wait for the
 *       completion bit, then read back the overall command status and the
 *       response UPIU.
 *
 *   The first requests are a NOP OUT and one READ(10) block transfer, because
 *   between them they need no LUN discovery and no capability query: if the
 *   controller and the link are alive, the device answers NOP_IN, and if either
 *   is not, the status word says which.  The read adds the two things a NOP
 *   does not exercise: a command UPIU with a big-endian length, a CDB and a
 *   PRDT entry, and a response whose residual transfer count has to be zero.
 *
 * MEASURED ON THE DEVICE
 *
 *   The controller is at 0x1d84000 (0x2500 bytes), its interrupt is SPI 265,
 *   its SMMU stream is <&apps_smmu 0x100 0xf>, and its register window carries
 *   no deviation from the UFSHCI 2.1 layout below: the vendor device tree
 *   describes the same nine clocks and the same reset that this board's tree
 *   does, and the driver's register table (drivers/ufs/core/ufshcd.c, v6.6) is
 *   the source for every offset here.
 *
 * DELIBERATE LIMITS
 *
 *   - No interrupt handler.  Every wait is a poll with a budget, so the module
 *     works before the kernel has an interrupt controller for this device.
 *   - No task management, no MCQ, no crypto stream: the controller's task
 *     request list, the MCQ queues and the ICE keys are left to their own
 *     rounds.
 *   - HCE (REG_CONTROLLER_ENABLE) is written by exactly one function,
 *     Sdm845UfsStartController(), and by nothing else in the file: enabling the
 *     host controller also starts the reference clock's accounting inside the
 *     PHY and the controller will not come back from a UIC error until the link
 *     is reset, so the sequencing has one owner instead of five.  Init is the
 *     step after it and checks the bits it has to have set.
 */
#ifndef SDM845_UFS_H
#define SDM845_UFS_H

#include <stdint.h>

/* UFSHCI register offsets, from ufshci.h's REG_* names (UFSHCI 2.1). */
#define SDM845_UFS_REG_CAPABILITIES 0x00u
#define SDM845_UFS_REG_INTERRUPT_STATUS 0x20u
#define SDM845_UFS_REG_INTERRUPT_ENABLE 0x24u
#define SDM845_UFS_REG_CONTROLLER_STATUS 0x30u
#define SDM845_UFS_REG_CONTROLLER_ENABLE 0x34u
#define SDM845_UFS_REG_UIC_ERROR_CODE_PHY_ADAPTER_LAYER 0x38u
#define SDM845_UFS_REG_UTRL_BASE_L 0x50u
#define SDM845_UFS_REG_UTRL_BASE_H 0x54u
#define SDM845_UFS_REG_UTRL_DOORBELL 0x58u
#define SDM845_UFS_REG_UTRL_CLEAR 0x5Cu
#define SDM845_UFS_REG_UTRL_RUN_STOP 0x60u
#define SDM845_UFS_REG_UIC_COMMAND 0x90u
#define SDM845_UFS_REG_UIC_ARG_1 0x94u
#define SDM845_UFS_REG_UIC_ARG_2 0x98u
#define SDM845_UFS_REG_UIC_ARG_3 0x9Cu

/* CAP: the low five bits are the number of transfer request slots. */
#define SDM845_UFS_CAP_SLOTS_MASK 0x1Fu

/* HCS bits (REG_CONTROLLER_STATUS). */
#define SDM845_UFS_HCS_DEVICE_PRESENT 0x1u
#define SDM845_UFS_HCS_UTRL_READY 0x2u
#define SDM845_UFS_HCS_UTMRL_READY 0x4u
#define SDM845_UFS_HCS_UIC_COMMAND_READY 0x8u
#define SDM845_UFS_HCS_READY_MASK \
    (SDM845_UFS_HCS_UTRL_READY | SDM845_UFS_HCS_UTMRL_READY | SDM845_UFS_HCS_UIC_COMMAND_READY)

/* HCE bits (REG_CONTROLLER_ENABLE). */
#define SDM845_UFS_HCE_ENABLE 0x1u
#define SDM845_UFS_HCE_DISABLE 0x0u

/* The controller's own initialisation sequence, from ufshcd_hba_execute_hce():
 * the driver writes HCE, waits hba_enable_delay_us (1000 us by default, the
 * +-100 us of ufshcd_delay_us is why the constant is here at all), then reads
 * HCE back up to 50 times at roughly 1 ms intervals, and restarts the whole
 * thing up to 3 times before giving up.  On the way in it stops a controller
 * that is already running and waits at most 10 times of 1 us for HCE to drop,
 * from ufshcd_hba_stop().  These numbers are the driver's, not tuning knobs. */
#define SDM845_UFS_HCE_SETTLE_US 1000u
#define SDM845_UFS_HCE_TOLERANCE_US 100u
#define SDM845_UFS_HCE_POLLS 50u
#define SDM845_UFS_HCE_STOP_POLLS 10u
#define SDM845_UFS_HCE_STOP_POLL_US 1u
#define SDM845_UFS_LINK_STARTUP_RETRIES 3u

/* IS bits (REG_INTERRUPT_STATUS).  A write of ones clears them. */
#define SDM845_UFS_IS_UTP_TRANSFER_COMPLETE 0x1u
#define SDM845_UFS_IS_UIC_ERROR 0x4u
#define SDM845_UFS_IS_UIC_COMMAND_COMPLETE 0x400u
#define SDM845_UFS_IS_FATAL_MASK 0x70804u /* UIC error and the device, controller and crypto fatals */

/* UTRLRSR: bit 0 runs the list. */
#define SDM845_UFS_RUN_STOP_ENABLE 0x1u

/* UIC command opcodes, from ufshci.h's enum uic_cmd_dme. */
#define SDM845_UFS_UIC_DME_GET 0x01u
#define SDM845_UFS_UIC_DME_SET 0x02u
#define SDM845_UFS_UIC_DME_PEER_GET 0x03u
#define SDM845_UFS_UIC_DME_PEER_SET 0x04u
#define SDM845_UFS_UIC_LINK_STARTUP 0x16u

/* UIC argument helpers, from ufshci.h. */
#define SDM845_UFS_UIC_ARG_MIB_SEL(attr, selector) \
    ((((uint32_t)(attr) & 0xFFFFu) << 16) | ((uint32_t)(selector) & 0xFFFFu))
#define SDM845_UFS_UIC_ARG_ATTR_TYPE(type) (((uint32_t)(type) & 0xFFu) << 16)
#define SDM845_UFS_UIC_RESULT_MASK 0xFFu

/* UPIU transaction codes, from ufs.h's enums. */
#define SDM845_UFS_UPIU_TRANSACTION_NOP_OUT 0x00u
#define SDM845_UFS_UPIU_TRANSACTION_COMMAND 0x01u
#define SDM845_UFS_UPIU_TRANSACTION_NOP_IN 0x20u
#define SDM845_UFS_UPIU_TRANSACTION_RESPONSE 0x21u
#define SDM845_UFS_UPIU_TRANSACTION_REJECT 0x3Fu

/* Request flags and command set types, from ufs.h. */
#define SDM845_UFS_UPIU_FLAGS_NONE 0x00u
#define SDM845_UFS_UPIU_FLAGS_READ 0x40u
#define SDM845_UFS_UPIU_CMD_SET_TYPE_SCSI 0x0u
/* The command UPIU carries a 32-bit big-endian length then the 16-byte CDB. */
#define SDM845_UFS_UPIU_CMD_LENGTH 12u
#define SDM845_UFS_UPIU_CDB_OFFSET 16u
#define SDM845_UFS_UPIU_CDB_SIZE 16u
/* SCSI READ(10): opcode 0x28, LBA at B-2..5, transfer length in sectors at B-7..8. */
#define SDM845_UFS_CDB_READ10 0x28u
#define SDM845_UFS_CDB_READ10_LBA 2u
#define SDM845_UFS_CDB_READ10_LENGTH 7u
#define SDM845_UFS_SECTOR_SIZE 512u
#define SDM845_UFS_MAX_READ_SECTORS 128u /* 64 KiB, a quarter of PRDT_DATA_BYTE_COUNT_MAX */

/* Response UPIU: the status block starts after the 12-byte header. */
#define SDM845_UFS_RESPONSE_RESIDUAL_OFFSET 12u /* be32, sectors' worth of bytes left */

/* Descriptor geometry, from ufshci.h / ufs.h. */
#define SDM845_UFS_UPIU_HEADER_SIZE 12u
#define SDM845_UFS_UPIU_REQUEST_SIZE 32u
#define SDM845_UFS_UTRD_SIZE 32u
#define SDM845_UFS_UCD_COMMAND_OFFSET 0u
#define SDM845_UFS_UCD_RESPONSE_OFFSET 512u
#define SDM845_UFS_UCD_PRDT_OFFSET 1024u
#define SDM845_UFS_UCD_SIZE 2048u
/* Offsets inside one PRDT entry (struct ufshcd_sg_entry): u64 then two dwords. */
#define SDM845_UFS_PRDT_ENTRY_SIZE 16u
#define SDM845_UFS_PRDT_ADDR 0u /* u64, little endian */
#define SDM845_UFS_PRDT_RESERVED 8u
#define SDM845_UFS_PRDT_SIZE 12u /* u32, little endian, zero based */
#define SDM845_UFS_PRDT_DATA_BYTE_COUNT_MAX 262144u /* 256 KiB, the spec's ceiling */
/* The UTRD stores the PRDT's length in entries and its offset in dwords. */
#define SDM845_UFS_PRDT_ENTRIES_ONE 1u
#define SDM845_UFS_PRDT_OFFSET_DWORDS (SDM845_UFS_UCD_PRDT_OFFSET >> 2)
#define SDM845_UFS_RESPONSE_OFFSET_DWORDS (SDM845_UFS_UCD_RESPONSE_OFFSET >> 2)
#define SDM845_UFS_RESPONSE_LENGTH_DWORDS 128u /* ALIGNED_UPIU_SIZE >> 2 */
/* Offsets inside a UTRD (struct utp_transfer_req_desc). */
#define SDM845_UFS_UTRD_CCI 0u
#define SDM845_UFS_UTRD_EHS_LENGTH 1u
#define SDM845_UFS_UTRD_CONTROL 3u /* interrupt | data direction | command type */
#define SDM845_UFS_UTRD_DESC_BASE 16u /* u64, little endian */
#define SDM845_UFS_UTRD_RESPONSE_LENGTH 24u /* u16, little endian, dwords */
#define SDM845_UFS_UTRD_RESPONSE_OFFSET 26u /* u16, little endian, dwords */
#define SDM845_UFS_UTRD_PRDT_LENGTH 28u
#define SDM845_UFS_UTRD_PRDT_OFFSET 30u
#define SDM845_UFS_UTRD_OCS 8u
/* Command types (bits 4..7 of the UTRD control byte). */
#define SDM845_UFS_CMD_TYPE_SCSI 0x0u
#define SDM845_UFS_CMD_TYPE_UFS 0x1u
/* Data direction (bits 1..2 of the same byte, ufshci.h's enum utp_data_direction). */
#define SDM845_UFS_DIR_NONE 0x0u
#define SDM845_UFS_DIR_DEVICE_TO_HOST 0x2u
/* interrupt:1 | direction:2 | reserved:1 | type:4, the little-endian order of
 * request_desc_header's bitfields.  This module polls, so the interrupt bit is
 * zero in every descriptor it builds; a NOP carries no data either way. */
#define SDM845_UFS_UTRD_CONTROL_NOP 0x10u
/* interrupt:1 | direction:2 | reserved:1 | type:4 -- a DMA_FROM_DEVICE command
 * with interrupts left to the caller's poll. */
#define SDM845_UFS_UTRD_CONTROL_READ ((SDM845_UFS_DIR_DEVICE_TO_HOST << 1) | \
                                      (SDM845_UFS_CMD_TYPE_UFS << 4))
/* OCS values (ufshci.h enum utp_ocs). */
#define SDM845_UFS_OCS_SUCCESS 0x0u
#define SDM845_UFS_OCS_INVALID_COMMAND_STATUS 0x0Fu
/* Query requests (ufs.h enums upiu_transaction / query_opcode / desc_idn /
 * upiu_query_function).  The query structure sits at offset 12 of the UPIU --
 * GENERAL_UPIU_REQUEST_SIZE (32) minus QUERY_OSF_SIZE (20) -- and travels with
 * the request UPIU itself; only a WRITE_DESC puts bytes in the header's data
 * segment length. */
#define SDM845_UFS_UPIU_TRANSACTION_QUERY_REQ 0x16u
#define SDM845_UFS_UPIU_TRANSACTION_QUERY_RSP 0x36u
#define SDM845_UFS_UPIU_FUNC_OFFSET 5u
#define SDM845_UFS_UPIU_QUERY_FUNC_READ 0x01u
#define SDM845_UFS_UPIU_QUERY_OFFSET 12u
#define SDM845_UFS_QUERY_OSF_SIZE 20u
#define SDM845_UFS_QUERY_OPCODE_READ_DESC 0x01u
#define SDM845_UFS_QUERY_IDN_DEVICE 0x00u
#define SDM845_UFS_QUERY_LENGTH_OFFSET 6u /* be16, inside the query structure */
#define SDM845_UFS_QUERY_DESC_MAX_SIZE 255u
#define SDM845_UFS_QUERY_DESC_MIN_SIZE 2u
/* The descriptor is answered in the response UPIU's own data segment, which
 * starts a GENERAL_UPIU_REQUEST_SIZE (32) past the response UPIU's address. */
#define SDM845_UFS_QUERY_RESPONSE_OFFSET 32u
/* Device descriptor fields (ufs.h enum device_desc_param), big endian. */
#define SDM845_UFS_DESC_LENGTH_OFFSET 0x0u
#define SDM845_UFS_DESC_TYPE_OFFSET 0x01u
#define SDM845_UFS_DEVICE_DESC_TYPE 0x01u
#define SDM845_UFS_DEVICE_DESC_NUM_LU 0x06u
#define SDM845_UFS_DEVICE_DESC_SPEC_VER 0x10u
#define SDM845_UFS_DEVICE_DESC_MANF_ID 0x18u

typedef enum {
    Sdm845UfsSuccess = 0,
    Sdm845UfsArgument,
    Sdm845UfsNotReady,
    Sdm845UfsTimeout,
    Sdm845UfsUicFailed,
    Sdm845UfsTransferFailed,
    Sdm845UfsBadResponse,
    Sdm845UfsShortTransfer, /* OCS and the response code were clean, residual was not */
    Sdm845UfsNoDevice, /* link startup completed but HCS says no device answered */
    Sdm845UfsBadDescriptor, /* the query answer's own length or type disagreed */
    Sdm845UfsStatusCount
} Sdm845UfsStatus;

/* The host's side of the contract: MMIO plus a window of descriptor memory. */
typedef struct {
    void *cookie;
    int (*read32)(void *cookie, uint32_t address, uint32_t *value);
    int (*write32)(void *cookie, uint32_t address, uint32_t value);
    int (*write_bytes)(void *cookie, uint32_t address, const uint8_t *bytes, uint32_t length);
    int (*read_bytes)(void *cookie, uint32_t address, uint8_t *bytes, uint32_t length);
    int (*delay_us)(void *cookie, uint32_t microseconds);
} Sdm845UfsIo;

typedef struct {
    Sdm845UfsIo io;
    uint32_t base;        /* UFSHCI register base, 0x1d84000 on this board */
    uint32_t utrd_base;   /* UTRD list, 32 bytes per slot */
    uint32_t ucd_base;    /* command descriptors, 2048 bytes per slot */
    uint32_t slots;       /* transfer request slots, from CAP */
    uint32_t slot;        /* the slot this module owns */
    uint32_t poll_budget; /* iterations for every wait */
    uint32_t delay_us;    /* pause between iterations */
} Sdm845UfsConfig;

typedef struct {
    uint32_t reads;
    uint32_t writes;
    uint32_t polls;
    uint32_t elapsed_us;
    uint32_t hcs;       /* the last REG_CONTROLLER_STATUS read */
    uint32_t uic_result; /* argument 2's low byte after a UIC command */
    uint32_t ocs;       /* the UTRD's overall command status */
    uint32_t transaction; /* the response UPIU's transaction code */
    uint32_t lba;       /* the LBA the last read asked for */
    uint32_t sectors;   /* the sector count the last read asked for */
    uint32_t residual;  /* the response UPIU's residual transfer count, in bytes */
    uint32_t descriptor_length; /* the query answer's bLength */
    uint32_t manufacturer_id; /* the device descriptor's wManufacturerID, be16 */
    uint32_t spec_version; /* the device descriptor's bSpecVersion, be16 */
} Sdm845UfsResult;

/* Fill a default configuration for the board's controller window. */
void Sdm845UfsDefaultConfig(Sdm845UfsConfig *config, Sdm845UfsIo io, uint32_t base,
                            uint32_t utrd_base, uint32_t ucd_base);

/* Read CAP, check the three ready bits, program the transfer request list base
 * address and start the list.  Returns NotReady if HCE is not set yet: this
 * function is the step after Sdm845UfsStartController(). */
Sdm845UfsStatus Sdm845UfsInit(const Sdm845UfsConfig *config, Sdm845UfsResult *result);

/* Turn the controller on the way ufshcd_hba_execute_hce() does: stop it if it
 * is already running, write HCE, wait for the controller to raise the bit
 * again.  Returns NotReady when the bit never came back; the driver restarts
 * the sequence up to three times there, and so can the caller. */
Sdm845UfsStatus Sdm845UfsStartController(const Sdm845UfsConfig *config, Sdm845UfsResult *result);

/* UIC DME_LINK_STARTUP, then the two checks ufshcd_link_startup() makes: HCS
 * must report a device, and UECPA is read once to clear the error a line reset
 * leaves behind.  The driver retries the whole sequence (including a fresh
 * HCE) DME_LINKSTARTUP_RETRIES times, which is what this function does. */
Sdm845UfsStatus Sdm845UfsLinkStartup(const Sdm845UfsConfig *config, Sdm845UfsResult *result);

/* One UIC command.  Returns UicFailed when the device answered with a non-zero
 * result code; the code itself is left in result->uic_result. */
Sdm845UfsStatus Sdm845UfsUicCommand(const Sdm845UfsConfig *config, uint32_t opcode,
                                    uint32_t argument1, uint32_t argument2, uint32_t argument3,
                                    Sdm845UfsResult *result);

/* DME_GET (peer selects DME_PEER_GET); the attribute's value lands in *value. */
Sdm845UfsStatus Sdm845UfsUicRead(const Sdm845UfsConfig *config, uint32_t attribute,
                                 uint32_t selector, int peer, uint32_t *value,
                                 Sdm845UfsResult *result);

/* DME_SET (peer selects DME_PEER_SET); attr_set is the UIC attribute set type. */
Sdm845UfsStatus Sdm845UfsUicWrite(const Sdm845UfsConfig *config, uint32_t attribute,
                                  uint32_t selector, uint32_t attr_set, uint32_t value, int peer,
                                  Sdm845UfsResult *result);

/* Compose one NOP OUT, submit it on the module's slot, and read the answer. */
Sdm845UfsStatus Sdm845UfsNopOut(const Sdm845UfsConfig *config, Sdm845UfsResult *result);

/* Read sectors into descriptor memory: one COMMAND UPIU carrying READ(10), one
 * PRDT entry, the same slot and doorbell as the NOP.  data_address is the
 * buffer the controller writes into (u64 for the descriptor's two dwords); the
 * PRDT's data byte count is zero based, which is why a 512-byte transfer stores
 * 511.  The response must be RESPONSE with code 0 and status 0, and the residual
 * count must be zero: the driver only warns on a short transfer, this one
 * reports it. */
Sdm845UfsStatus Sdm845UfsRead(const Sdm845UfsConfig *config, uint32_t lba, uint32_t sectors,
                              uint64_t data_address, Sdm845UfsResult *result);

/* Fill a 32-byte request UPIU with a COMMAND carrying READ(10) for this LBA and
 * sector count.  Exposed for the same reason as Sdm845UfsNopUpiu. */
void Sdm845UfsReadUpiu(uint8_t upiu[SDM845_UFS_UPIU_REQUEST_SIZE], uint32_t task_tag,
                       uint32_t lba, uint32_t sectors);

/* Fill a 32-byte request UPIU with a NOP OUT carrying this task tag.  Exposed
 * because the test pins its bytes and a later submit path will reuse it. */
void Sdm845UfsNopUpiu(uint8_t upiu[SDM845_UFS_UPIU_REQUEST_SIZE], uint32_t task_tag);

/* Fill a 32-byte request UPIU with a QUERY request carrying a READ_DESC opcode
 * for this idn/index/selector and the length the caller wants back.  The
 * request's header data segment length stays zero: only WRITE_DESC uses it, and
 * the descriptor comes back in the response UPIU's own data segment. */
void Sdm845UfsQueryUpiu(uint8_t upiu[SDM845_UFS_UPIU_REQUEST_SIZE], uint32_t task_tag,
                        uint32_t idn, uint32_t index, uint32_t selector, uint32_t length);

/* One QUERY READ_DESC: submit the query UPIU on the module's slot, then read the
 * descriptor out of the response UPIU's data segment.  The response must be
 * QUERY_RSP with code 0 and status 0, its query opcode must be READ_DESC, the
 * segment length must be between 2 and 255 and fit the caller's buffer, and the
 * descriptor's own bLength must equal that segment length.  For the device
 * descriptor (idn 0) the manufacturer id and the specification version are
 * reported in the result, both big endian as the driver reads them. */
Sdm845UfsStatus Sdm845UfsReadDescriptor(const Sdm845UfsConfig *config, uint32_t idn,
                                        uint32_t index, uint32_t selector, uint8_t *data,
                                        uint32_t capacity, uint32_t *length,
                                        Sdm845UfsResult *result);

const char *Sdm845UfsStatusName(Sdm845UfsStatus status);

#endif /* SDM845_UFS_H */