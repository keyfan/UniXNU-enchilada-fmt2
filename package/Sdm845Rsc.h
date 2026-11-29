/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 RPMh RSC transport -- the vote path every other corner request rides on.
 *
 * Nothing in this port has ever sent a vote to RPMh. The trees describe the provider (rpmhpd, nine
 * domains and ten corners), the rails (four PM8998 LDOs) and the consumers (mdss, dsi0, the touch
 * controller), and the display path's operating points name the corners they need -- but no module
 * writes a command into the RSC, so none of it reaches the hardware. This file is that writer.
 *
 * WHERE THE REGISTERS ARE. The live FDT describes /soc/mailbox@179e0000 as
 *     reg = <0x0 0x179e0000 0x0 0x100>, <0x0 0x179e0d00 0x0 0x3000>
 * i.e. a 0x100-byte DRV window at 0x179e0000 and a 0x3000-byte TCS window at 0x179e0d00. Upstream
 * reaches the same two windows from one node with three drv-N ranges and
 *     qcom,tcs-offset = <0xd00>;      (sdm845.dtsi:5140)
 * because rpmh_probe_tcs_config() computes tcs_base = drv_base + tcs_offset
 * (drivers/soc/qcom/rpmh-rsc.c). This board's drv-id is 2 (qcom,drv-id = <2>), so its DRV window is
 * upstream's "drv-2" and its IRQ is the third of <GIC_SPI 3>, <GIC_SPI 4>, <GIC_SPI 5>.
 *
 * THE TCS LAYOUT, taken verbatim from the driver's version-2.7 register table
 * (drivers/soc/qcom/rpmh-rsc.c, rpmh_rsc_reg_offset_ver_2_7[]):
 *
 *   RSC_DRV_TCS_OFFSET      672     stride from one TCS to the next
 *   RSC_DRV_CMD_OFFSET       20     stride from one command slot to the next
 *   RSC_DRV_IRQ_ENABLE     0x00     per-TCS bit in one window-wide register
 *   RSC_DRV_IRQ_STATUS     0x04     same
 *   RSC_DRV_IRQ_CLEAR      0x08     same
 *   RSC_DRV_CMD_WAIT_FOR_CMPL 0x10
 *   RSC_DRV_CONTROL        0x14     AMC mode: enable bit 16, trigger bit 24
 *   RSC_DRV_STATUS         0x18
 *   RSC_DRV_CMD_ENABLE     0x1C     bit per command slot in this TCS
 *   RSC_DRV_CMD_MSGID      0x30     per command slot
 *   RSC_DRV_CMD_ADDR       0x34
 *   RSC_DRV_CMD_DATA       0x38
 *   RSC_DRV_CMD_STATUS     0x3C
 *   RSC_DRV_CMD_RESP_DATA  0x40
 *
 * A TCS register is at tcs_base + 672 * tcs_id + reg; a command register adds 20 * cmd_id. The
 * 0x3000-byte window holds 18 TCSes, and the active ones are ids 0 and 1: the FDT's
 * qcom,tcs-config = <2 2 0 3 1 3 3 1> puts the active type first with a count of two, exactly as
 * upstream's <ACTIVE_TCS 2>, <SLEEP_TCS 3>, <WAKE_TCS 3>, <CONTROL_TCS 1> does after its own
 * enumeration (rpmh_probe_tcs_config assigns offsets in config order).
 *
 * WHAT A WRITE LOOKS LIKE (__tcs_buffer_write() and __tcs_set_trigger()):
 *   1. For each command: MSGID, then ADDR, then DATA, each a 32-bit write into that command slot.
 *      MSGID is CMD_MSGID_LEN (8) | CMD_MSGID_WRITE (bit 16), plus CMD_MSGID_RESP_REQ (bit 8) when
 *      the caller wants a completion -- set for the whole request by wait_for_completion, or for one
 *      command by its own wait flag.
 *   2. CMD_ENABLE |= the bit of every slot written.
 *   3. The trigger dance, in this order, each step read back until the write latches:
 *        CONTROL &= ~TRIGGER      (clear the last trigger)
 *        CONTROL &= ~ENABLE       (clear AMC mode)
 *        CONTROL  = ENABLE        (re-enter AMC mode)
 *        CONTROL  = ENABLE|TRIGGER
 *   4. Poll IRQ_STATUS for this TCS's bit. The interrupt handler clears CMD_ENABLE and writes
 *      IRQ_CLEAR with that bit, so this module does the same once the bit appears.
 *
 * WHAT THIS MODULE DELIBERATELY DOES NOT DO. It does not set WAKE/SLEEP votes (the AP only ever
 * triggers active-only transfers), it does not program the AMC's data buffers, and it does not touch
 * the DRV window: no register write is needed there for an active vote, and a module that wanders
 * into 0x179e0000 by arithmetic accident would corrupt the per-driver configuration the TCS
 * arithmetic is derived from. Sdm845RscTcAddress() is the only address builder, and the host test
 * asserts that every address it hands the transport lands inside the TCS window.
 */

#ifndef SDM845_RSC_H
#define SDM845_RSC_H

#include <stdint.h>

/* The two windows, as the board device tree describes them (qcom,tcs-offset = <0xd00>). */
#define SDM845_RSC_DRV_BASE 0x179E0000u
#define SDM845_RSC_DRV_WINDOW 0x100u
#define SDM845_RSC_TCS_OFFSET 0xD00u
#define SDM845_RSC_TCS_WINDOW 0x3000u
#define SDM845_RSC_TCS_BASE (SDM845_RSC_DRV_BASE + SDM845_RSC_TCS_OFFSET)

/* Geometry. 18 TCSes fit the window; the active group is ids 0 and 1. */
#define SDM845_RSC_TCS_STRIDE 672u
#define SDM845_RSC_CMD_STRIDE 20u
#define SDM845_RSC_TCS_COUNT (SDM845_RSC_TCS_WINDOW / SDM845_RSC_TCS_STRIDE)
#define SDM845_RSC_ACTIVE_TCS 0u
#define SDM845_RSC_ACTIVE_TCS_COUNT 2u
#define SDM845_RSC_ACTIVE_TCS_MASK 0x3u
#define SDM845_RSC_MAX_COMMANDS 16u

/* Identity, measured: qcom,drv-id = <2>, interrupts = <GIC_SPI 5 ...>. */
#define SDM845_RSC_DRV_ID 2u
#define SDM845_RSC_IRQ_SPI 5u

/* Per-TCS register offsets (version 2.7). */
#define SDM845_RSC_REG_IRQ_ENABLE 0x00u
#define SDM845_RSC_REG_IRQ_STATUS 0x04u
#define SDM845_RSC_REG_IRQ_CLEAR 0x08u
#define SDM845_RSC_REG_CMD_WAIT 0x10u
#define SDM845_RSC_REG_CONTROL 0x14u
#define SDM845_RSC_REG_STATUS 0x18u
#define SDM845_RSC_REG_CMD_ENABLE 0x1Cu
#define SDM845_RSC_REG_CMD_MSGID 0x30u
#define SDM845_RSC_REG_CMD_ADDR 0x34u
#define SDM845_RSC_REG_CMD_DATA 0x38u
#define SDM845_RSC_REG_CMD_STATUS 0x3Cu
#define SDM845_RSC_REG_CMD_RESP 0x40u

/* CONTROL bits and the MSGID word (tcs.h and rpmh-rsc.c). */
#define SDM845_RSC_CONTROL_AMC_ENABLE (1u << 16)
#define SDM845_RSC_CONTROL_AMC_TRIGGER (1u << 24)
#define SDM845_RSC_MSGID_LEN 8u
#define SDM845_RSC_MSGID_RESP_REQ (1u << 8)
#define SDM845_RSC_MSGID_WRITE (1u << 16)

/* A resource address is slv_id:18:16 | offset:15:0 (include/soc/qcom/tcs.h, struct tcs_cmd). */
#define SDM845_RSC_RESOURCE_ADDR(slave, offset) ((((slave) & 0x7u) << 16) | ((offset) & 0xFFFFu))
#define SDM845_RSC_RESOURCE_ADDR_MAX 0x7FFFFu

typedef enum {
    Sdm845RscSuccess = 0,
    Sdm845RscArgument,
    Sdm845RscIoError,
    Sdm845RscBusy,
    Sdm845RscWriteNotLatched,
    Sdm845RscTimeout,
    Sdm845RscStatusCount
} Sdm845RscStatus;

/* One addr/data pair, the unit rpmh_write() sends. */
typedef struct {
    uint32_t address;   /* SDM845_RSC_RESOURCE_ADDR(slave, offset) */
    uint32_t data;
    uint32_t wait;      /* ask for a completion on this command alone */
} Sdm845RscCommand;

/* The transport: three 32-bit MMIO callbacks and a delay. Each returns 0 on success. */
typedef struct {
    void *cookie;
    int (*write32)(void *cookie, uint32_t address, uint32_t value);
    int (*read32)(void *cookie, uint32_t address, uint32_t *value);
    int (*delay_us)(void *cookie, uint32_t microseconds);
} Sdm845RscIo;

typedef struct {
    Sdm845RscIo io;
    uint32_t drv_base;      /* SDM845_RSC_DRV_BASE */
    uint32_t tcs_offset;    /* SDM845_RSC_TCS_OFFSET */
    uint32_t drv_id;        /* SDM845_RSC_DRV_ID */
    uint32_t sync_budget;   /* read-backs allowed per trigger step (each followed by delay_us) */
    uint32_t poll_budget;   /* IRQ_STATUS reads allowed before Timeout */
    uint32_t delay_us;      /* how long each read-back / poll waits */
} Sdm845RscConfig;

typedef struct {
    uint32_t tcs_id;
    uint32_t commands;
    uint32_t writes;
    uint32_t reads;
    uint32_t polls;
    uint32_t elapsed_us;
    uint32_t enable;        /* CMD_ENABLE the request asked for */
    uint32_t msgid;         /* the last MSGID written */
    uint32_t completed;     /* 1 once the TCS reported done */
} Sdm845RscResult;

void Sdm845RscDefaultConfig(Sdm845RscConfig *config, Sdm845RscIo io);

/* tcs_base + 672 * tcs_id + reg + 20 * cmd_id. The only address builder in the module. */
uint32_t Sdm845RscTcAddress(const Sdm845RscConfig *config, uint32_t tcs_id, uint32_t reg,
                            uint32_t cmd_id);

/* Write one active-only request into a TCS, trigger it, and wait for the completion. */
Sdm845RscStatus Sdm845RscWrite(const Sdm845RscConfig *config, uint32_t tcs_id,
                               const Sdm845RscCommand *commands, uint32_t count,
                               uint32_t wait_for_completion, Sdm845RscResult *result);

const char *Sdm845RscStatusName(Sdm845RscStatus status);

#endif /* SDM845_RSC_H */