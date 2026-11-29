/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 DSI0 command transport -- how the panel's declared command list reaches the glass.
 *
 * Sdm845DsiLink (the PLL and PHY) makes the link live and Sdm845PanelPower brings the panel out of
 * reset, but neither one sends the panel a single byte. This module is the missing end of that
 * chain: it parses the vendor command blob the board device tree carries, turns each entry into the
 * controller's command-DMA buffer, and pushes it out with the same prepare / commit / poll / restore
 * sequence mainline runs for every DCS write (msm_dsi_manager_cmd_xfer -> msm_dsi_host_cmd_xfer ->
 * msm_dsi_host_cmd_xfer_commit).
 *
 * THE BLOB FORMAT, measured rather than assumed. `qcom,mdss-dsi-on-command` and
 * `qcom,mdss-dsi-off-command` in dts/enchilada.dts are flat byte arrays in the Qualcomm panel
 * encoding, and the encoding is a seven-byte header per command:
 *
 *   [dtype] [last] [vc] [ack] [wait_ms] [length_hi] [length_lo] [payload ... length bytes]
 *
 * The lengths are 16-bit, which is what makes this parse exact: the on-command array is 103 bytes
 * and splits without a remainder into 11 commands (four long writes of 10 bytes: 0xF0 0x5A 0x5A,
 * 0xF0 0xA5 0xA5 twice and 0xF0 0x5A 0x5A, and seven 9-byte short writes); the off-command array is
 * 18 bytes and splits into 2 short writes of 9 bytes each. A six-byte header leaves a remainder on
 * both arrays, which is how the width was settled rather than assumed.
 * The first byte of each payload is the DCS command itself (0x11 sleep out, 0x29 display on,
 * 0x28 display off, 0x10 sleep in, 0x51 brightness, 0x53 control display, 0x55 power save, or a
 * vendor 0xB0/0xB6/0xF0 write), exactly as the panel node documents. `last` is 0x01 in all twelve
 * entries; `ack` is 0 everywhere, so this module never performs a read (no bus turnaround).
 *
 * THE CONTROLLER WINDOW. dsi0 is declared as one 0x400 window at 0x0ae94000, but the 6G controller
 * puts 6G_HW_VERSION at offset 0 and shifts every other register down by four bytes: mainline maps
 * the window, reads the version from the unshifted base, then does `ctrl_base += cfg->io_offset`
 * (DSI_6G_REG_SHIFT = 4) and works from 0x0ae94004. Every offset below is relative to THAT shifted
 * base, and `Sdm845DsiPanelRegShift` is exposed so a caller maps `base + 4` and never 0x0ae94000.
 *
 * WHAT THIS MODULE DOES NOT DO: it does not bring the controller up from reset (clock enables,
 * CMD_CFG0/1, TRIG_CTRL, LANE_CTRL). On this board the bootloader has already left DSI0 in command
 * mode with the lanes up, which is how the splash reaches the panel, and re-running the full cold
 * configuration on a live controller would disturb the scanout. The cold values are recorded as
 * macros below so a later cold-boot path has them in one place instead of re-deriving them.
 *
 * Everything here is pure C over the injected Sdm845GccIo bus (read32 / write32 / barrier / wait_us),
 * the same shape Sdm845Gcc, Sdm845Gpucc, Sdm845Dispcc and Sdm845DsiLink use, so the whole transmit
 * path is host-tested against a fake controller before any real MMIO happens.
 *
 * Sources: mainline v6.6 drivers/gpu/drm/msm/dsi/{dsi_host.c, dsi_cfg.c} and
 * drivers/gpu/drm/msm/registers/display/dsi.xml; the format-1 device-verified transport
 * (drivers/NativeMsmDsi/MsmDsiCmd.c, drivers/NativeDsiBacklight/DsiDcs.c) which established on
 * hardware that a WFE-based poll never returns here, so the busy-wait is a CPU spin. */
#ifndef SDM845_DSIPANEL_H
#define SDM845_DSIPANEL_H
#include <stddef.h>
#include <stdint.h>

#include "Sdm845Gcc.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    Sdm845DsiPanelCtrlBase = 0x0ae94000, /* dsi0 window start; version register lives at +0 */
    Sdm845DsiPanelRegShift = 4,          /* DSI_6G_REG_SHIFT: every other register is base + 4 + off */

    /* Offsets relative to the SHIFTED base (0x0ae94004). */
    Sdm845DsiPanelRegCtrl = 0x000,
    Sdm845DsiPanelRegStatus0 = 0x004,
    Sdm845DsiPanelRegCmdDmaCtrl = 0x038,
    Sdm845DsiPanelRegCmdCfg0 = 0x03c,
    Sdm845DsiPanelRegCmdCfg1 = 0x040,
    Sdm845DsiPanelRegDmaBase = 0x044,
    Sdm845DsiPanelRegDmaLen = 0x048,
    Sdm845DsiPanelRegTrigCtrl = 0x080,
    Sdm845DsiPanelRegTrigDma = 0x08c,
    Sdm845DsiPanelRegIntrCtrl = 0x10c,
    Sdm845DsiPanelRegClkCtrl = 0x118,
};

/* CTRL bits (dsi.xml). */
#define SDM845_DSI_PANEL_CTRL_ENABLE 0x1u
#define SDM845_DSI_PANEL_CTRL_CMD_MODE_EN 0x4u
/* STATUS0 bit the poll watches: set while a command DMA is in flight. */
#define SDM845_DSI_PANEL_STATUS0_CMD_DMA_BUSY 0x2u

/* Busy-wait budget, matching the format-1 device-verified transport: 2000 polls of 10 us. The
 * delay callback must be a CPU spin. On enchilada a WFE-based wait never came back, so an
 * implementation that maps wait_us onto a WFE instruction will hang here. */
#define SDM845_DSI_PANEL_POLL_BUDGET 2000u
#define SDM845_DSI_PANEL_POLL_US 10u

/* Commands in the board's two blobs, and the largest payload any of them carries. Eleven and two
 * are asserted by package/test_sdm845dsipanel.c and by scripts/check-dsi-command-blobs.py; the
 * payload bound is the driver's transmit limit, not a measured maximum (the widest command this
 * panel declares carries three bytes). */
#define SDM845_DSI_PANEL_ON_COMMANDS 11u
#define SDM845_DSI_PANEL_OFF_COMMANDS 2u
#define SDM845_DSI_PANEL_MAX_PAYLOAD 16u
#define SDM845_DSI_PANEL_HEADER_BYTES 7u
#define SDM845_DSI_PANEL_PACKET_HEADER 4u
#define SDM845_DSI_PANEL_DMA_MAX (SDM845_DSI_PANEL_PACKET_HEADER + SDM845_DSI_PANEL_MAX_PAYLOAD)

/* Command-DMA buffer tag byte (data[3] in dsi_cmd_dma_add). */
#define SDM845_DSI_PANEL_DMA_LAST 0x80u
#define SDM845_DSI_PANEL_DMA_LONG 0x40u

/* Cold-boot configuration the bootloader already applied on this board. Recorded, not written:
 * Sdm845DsiPanelSendCommands never touches these registers. */
#define SDM845_DSI_PANEL_COLD_CLK_CTRL 0x23fu
#define SDM845_DSI_PANEL_COLD_CMD_DMA_CTRL ((1u << 28) | (1u << 26))
#define SDM845_DSI_PANEL_COLD_TRIG_CTRL(channel) \
    (0x80000000u | (1u << 12) | 4u | (((uint32_t)(channel) & 0x3u) << 8))
#define SDM845_DSI_PANEL_COLD_CMD_CFG0_RGB888 0x8u
#define SDM845_DSI_PANEL_COLD_CMD_CFG1_DCS ((1u << 16) | (0x3cu << 8) | 0x2cu)

typedef enum {
    Sdm845DsiPanelSuccess = 0,
    Sdm845DsiPanelArgument,
    Sdm845DsiPanelIoError,
    Sdm845DsiPanelTimeout,
    Sdm845DsiPanelStateMismatch,
    Sdm845DsiPanelMalformed,
    Sdm845DsiPanelCapacity,
    Sdm845DsiPanelStatusCount,
} Sdm845DsiPanelStatus;

/* One parsed command. The payload keeps the raw bytes including the leading DCS command. */
typedef struct {
    uint8_t dtype;   /* MIPI data type as declared: 0x05 short, 0x15 short with a parameter, 0x39 long */
    uint8_t last;    /* 0x01 in every entry this panel declares; not the DMA tag bit (see below) */
    uint8_t channel; /* virtual channel, 0 for this panel */
    uint8_t ack;     /* 0: write only, no BTA */
    uint16_t wait_ms;
    uint16_t length;
    uint8_t payload[SDM845_DSI_PANEL_MAX_PAYLOAD];
} Sdm845DsiPanelCommand;

typedef struct {
    unsigned commands;
    unsigned longs;
    unsigned shorts;
    unsigned bytes_consumed;
    unsigned total_wait_ms;
} Sdm845DsiPanelParse;

/* The MIPI view of a command: a 4-byte header plus an optional payload. Kept separate from the
 * controller's buffer because the two layouts differ in byte 3 and in where the payload goes. */
typedef struct {
    uint8_t header[SDM845_DSI_PANEL_PACKET_HEADER];
    uint8_t payload[SDM845_DSI_PANEL_MAX_PAYLOAD];
    uint16_t payload_length;
    uint16_t size;
} Sdm845DsiPanelPacket;

typedef struct {
    Sdm845DsiPanelStatus status;
    unsigned commands_sent;
    unsigned bytes_sent;
    unsigned writes;
    unsigned reads;
    unsigned polls;
    unsigned waited_ms;
    uint32_t ctrl_before;
    uint32_t ctrl_after;
    uint32_t status0;
    unsigned dma_length; /* length of the last command's DMA buffer */
} Sdm845DsiPanelResult;

/* Walk one blob. Returns Success and fills up to `capacity` commands, or Malformed on a truncated
 * header or payload, or Capacity when the blob holds more commands than the caller allowed. Nothing
 * is written outside `commands` and `out`; a refusal leaves both untouched. */
Sdm845DsiPanelStatus Sdm845DsiPanelParseCommands(const uint8_t *blob, size_t bytes,
                                                 Sdm845DsiPanelCommand *commands, unsigned capacity,
                                                 Sdm845DsiPanelParse *out);

/* Build the MIPI packet for one command. A long write (0x39) carries its length in header[1..2] and
 * its bytes in the payload; a short write carries up to two parameter bytes in header[1..2] and has
 * no payload. */
Sdm845DsiPanelStatus Sdm845DsiPanelBuildPacket(const Sdm845DsiPanelCommand *command,
                                               Sdm845DsiPanelPacket *out);

/* Build the controller's command-DMA buffer, which is the packet repacked:
 *   byte 0: word count low / short-write parameter 1
 *   byte 1: word count high / short-write parameter 2
 *   byte 2: the data identifier, ((channel & 3) << 6) | (dtype & 0x3f)
 *   byte 3: 0x80 (last packet) | 0x40 when the packet is long; bit 5 (read) is never set here
 *   byte 4..: payload, then 0xff padding up to a four-byte multiple.
 * Returns the length in `out_length`. */
Sdm845DsiPanelStatus Sdm845DsiPanelBuildDmaBuffer(const Sdm845DsiPanelCommand *command,
                                                  uint8_t *buffer, size_t capacity,
                                                  unsigned *out_length);

/* One command end to end: prepare (CTRL |= CMD_MODE_EN | ENABLE, remember the old value), commit
 * (DMA_BASE, DMA_LEN, TRIG_DMA = 1, barrier), poll STATUS0 until the busy bit clears, restore CTRL —
 * also after a timeout, so a failure never leaves CMD_MODE_EN stuck on. `dma_address` is the physical
 * address of `dma_buffer`; the caller owns the buffer and its mapping. */
Sdm845DsiPanelStatus Sdm845DsiPanelSendCommand(const Sdm845GccIo *io, uint8_t *dma_buffer,
                                               size_t capacity, uint32_t dma_address,
                                               const Sdm845DsiPanelCommand *command,
                                               Sdm845DsiPanelResult *out);

/* The whole list, in order, honouring each entry's wait_ms. Stops at the first failure and reports
 * how many commands had gone out. */
Sdm845DsiPanelStatus Sdm845DsiPanelSendCommands(const Sdm845GccIo *io, uint8_t *dma_buffer,
                                                size_t capacity, uint32_t dma_address,
                                                const Sdm845DsiPanelCommand *commands, unsigned count,
                                                Sdm845DsiPanelResult *out);

const char *Sdm845DsiPanelStatusName(Sdm845DsiPanelStatus status);

#ifdef __cplusplus
}
#endif

#endif /* SDM845_DSIPANEL_H */