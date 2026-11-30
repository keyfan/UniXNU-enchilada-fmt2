/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 DSI0 command transport. See Sdm845DsiPanel.h for the blob format, the shifted window and
 * the decision to leave the controller's cold configuration alone. */
#include <stddef.h>

#include "Sdm845DsiPanel.h"

static const char *const kStatusNames[Sdm845DsiPanelStatusCount] = {
    "success",
    "argument",
    "io error",
    "timeout",
    "state mismatch",
    "malformed blob",
    "capacity",
};

static int io_complete(const Sdm845GccIo *io) {
    return io != NULL && io->read32 != NULL && io->write32 != NULL && io->barrier != NULL &&
           io->wait_us != NULL;
}

static int packet_is_long(const Sdm845DsiPanelCommand *command) {
    /* 0x39 is the only long data type this panel declares. Anything else is a short write whose
     * payload has to fit the two parameter bytes of the header. */
    return command->dtype == 0x39u;
}

/* Record the verdict on the result and hand it back, so every early return reports one status. */
static Sdm845DsiPanelStatus finish(Sdm845DsiPanelResult *out, Sdm845DsiPanelStatus status) {
    if (out != NULL) out->status = status;
    return status;
}

const char *Sdm845DsiPanelStatusName(Sdm845DsiPanelStatus status) {
    const unsigned index = (unsigned)status;
    if (index >= (unsigned)Sdm845DsiPanelStatusCount) return "unknown";
    return kStatusNames[index];
}

Sdm845DsiPanelStatus Sdm845DsiPanelParseCommands(const uint8_t *blob, size_t bytes,
                                                 Sdm845DsiPanelCommand *commands, unsigned capacity,
                                                 Sdm845DsiPanelParse *out) {
    if (blob == NULL || commands == NULL || out == NULL || capacity == 0u || bytes == 0u)
        return Sdm845DsiPanelArgument;

    unsigned offset = 0u;
    unsigned count = 0u;
    unsigned longs = 0u;
    unsigned shorts = 0u;
    unsigned wait_total = 0u;

    while (offset < bytes) {
        /* A header that does not fit is a truncated blob, not a short final command. */
        if (bytes - offset < (size_t)SDM845_DSI_PANEL_HEADER_BYTES) return Sdm845DsiPanelMalformed;

        const uint8_t *header = blob + offset;
        const unsigned length = ((unsigned)header[5] << 8) | (unsigned)header[6];

        /* A command without a payload carries no DCS byte, and a payload larger than the driver's
         * transmit limit cannot be built. Both are refusals rather than silent truncation. */
        if (length == 0u || length > (unsigned)SDM845_DSI_PANEL_MAX_PAYLOAD)
            return Sdm845DsiPanelMalformed;
        if ((size_t)SDM845_DSI_PANEL_HEADER_BYTES + length > bytes - offset)
            return Sdm845DsiPanelMalformed;

        const int is_long = header[0] == 0x39u;
        /* A short write keeps its parameters in the header, so a third byte has nowhere to go. */
        if (!is_long && length > 2u) return Sdm845DsiPanelMalformed;

        if (count == capacity) return Sdm845DsiPanelCapacity;

        Sdm845DsiPanelCommand *command = &commands[count];
        command->dtype = header[0];
        command->last = header[1];
        command->channel = (uint8_t)(header[2] & 0x3u);
        command->ack = (uint8_t)(header[3] & 0x1u);
        command->wait_ms = (uint16_t)header[4];
        command->length = (uint16_t)length;
        for (unsigned i = 0u; i < length; i++)
            command->payload[i] = header[SDM845_DSI_PANEL_HEADER_BYTES + i];

        wait_total += (unsigned)header[4];
        if (is_long) longs++; else shorts++;
        count++;
        offset += (unsigned)SDM845_DSI_PANEL_HEADER_BYTES + length;
    }

    out->commands = count;
    out->longs = longs;
    out->shorts = shorts;
    out->bytes_consumed = offset;
    out->total_wait_ms = wait_total;
    return Sdm845DsiPanelSuccess;
}

Sdm845DsiPanelStatus Sdm845DsiPanelBuildPacket(const Sdm845DsiPanelCommand *command,
                                               Sdm845DsiPanelPacket *out) {
    if (command == NULL || out == NULL) return Sdm845DsiPanelArgument;
    if (command->length == 0u || command->length > (uint16_t)SDM845_DSI_PANEL_MAX_PAYLOAD)
        return Sdm845DsiPanelArgument;
    if (command->channel > 3u) return Sdm845DsiPanelArgument;

    const int is_long = packet_is_long(command);
    if (!is_long && command->length > 2u) return Sdm845DsiPanelArgument;

    for (unsigned i = 0u; i < (unsigned)SDM845_DSI_PANEL_PACKET_HEADER; i++) out->header[i] = 0u;
    for (unsigned i = 0u; i < (unsigned)SDM845_DSI_PANEL_MAX_PAYLOAD; i++) out->payload[i] = 0u;
    out->payload_length = 0u;

    out->header[0] = (uint8_t)(((command->channel & 3u) << 6) | (command->dtype & 0x3fu));
    if (is_long) {
        out->header[1] = (uint8_t)(command->length & 0xffu);
        out->header[2] = (uint8_t)((command->length >> 8) & 0xffu);
        for (unsigned i = 0u; i < command->length; i++) out->payload[i] = command->payload[i];
        out->payload_length = command->length;
        out->size = (uint16_t)(SDM845_DSI_PANEL_PACKET_HEADER + command->length);
    } else {
        /* Short write: the first payload byte is the DCS command, the optional second is its
         * parameter. No payload follows the header. */
        out->header[1] = command->payload[0];
        if (command->length > 1u) out->header[2] = command->payload[1];
        out->size = (uint16_t)SDM845_DSI_PANEL_PACKET_HEADER;
    }
    return Sdm845DsiPanelSuccess;
}

Sdm845DsiPanelStatus Sdm845DsiPanelBuildDmaBuffer(const Sdm845DsiPanelCommand *command,
                                                  uint8_t *buffer, size_t capacity,
                                                  unsigned *out_length) {
    if (buffer == NULL || out_length == NULL) return Sdm845DsiPanelArgument;

    Sdm845DsiPanelPacket packet;
    const Sdm845DsiPanelStatus status = Sdm845DsiPanelBuildPacket(command, &packet);
    if (status != Sdm845DsiPanelSuccess) return status;

    /* dsi_host.c: len = (packet.size + 3) & ~3, padded with 0xff. */
    const unsigned length = ((unsigned)packet.size + 3u) & ~3u;
    if (length > capacity || length > (unsigned)SDM845_DSI_PANEL_DMA_MAX)
        return Sdm845DsiPanelCapacity;

    buffer[0] = packet.header[1];
    buffer[1] = packet.header[2];
    buffer[2] = packet.header[0];
    /* Each command is its own transfer, so the last-packet tag is always set. Bit 5 would ask the
     * controller for a bus turnaround (a read); this module only writes, so it stays clear. */
    buffer[3] = (uint8_t)(SDM845_DSI_PANEL_DMA_LAST |
                          (packet_is_long(command) ? SDM845_DSI_PANEL_DMA_LONG : 0u));
    for (unsigned i = 0u; i < packet.payload_length; i++) buffer[4u + i] = packet.payload[i];
    for (unsigned i = (unsigned)packet.size; i < length; i++) buffer[i] = 0xffu;

    *out_length = length;
    return Sdm845DsiPanelSuccess;
}

Sdm845DsiPanelStatus Sdm845DsiPanelSendCommand(const Sdm845GccIo *io, uint8_t *dma_buffer,
                                               size_t capacity, uint32_t dma_address,
                                               const Sdm845DsiPanelCommand *command,
                                               Sdm845DsiPanelResult *out) {
    if (out != NULL) {
        out->status = Sdm845DsiPanelArgument;
        out->commands_sent = 0u;
        out->bytes_sent = 0u;
        out->writes = 0u;
        out->reads = 0u;
        out->polls = 0u;
        out->waited_ms = 0u;
        out->ctrl_before = 0u;
        out->ctrl_after = 0u;
        out->status0 = 0u;
        out->dma_length = 0u;
    }
    if (!io_complete(io) || dma_buffer == NULL || command == NULL)
        return finish(out, Sdm845DsiPanelArgument);

    unsigned length = 0u;
    const Sdm845DsiPanelStatus built =
        Sdm845DsiPanelBuildDmaBuffer(command, dma_buffer, capacity, &length);
    if (built != Sdm845DsiPanelSuccess) return finish(out, built);
    if (out != NULL) out->dma_length = length;

    /* Prepare: remember CTRL, then assert command mode and enable. A live controller already has
     * both bits set, so this is a read-modify-write that changes nothing and the restore puts back
     * exactly what was there. */
    uint32_t ctrl = 0u;
    if (io->read32(io->cookie, Sdm845DsiPanelRegCtrl, &ctrl))
        return finish(out, Sdm845DsiPanelIoError);
    if (out != NULL) {
        out->ctrl_before = ctrl;
        out->reads++;
    }
    const uint32_t prepared = ctrl | SDM845_DSI_PANEL_CTRL_ENABLE | SDM845_DSI_PANEL_CTRL_CMD_MODE_EN;
    if (io->write32(io->cookie, Sdm845DsiPanelRegCtrl, prepared))
        return finish(out, Sdm845DsiPanelIoError);
    if (out != NULL) out->writes++;

    /* Commit: base, length, trigger. The barrier orders the posted trigger write before the first
     * STATUS0 read of the poll, or the poll can sample the busy bit before the DMA has started. */
    if (io->write32(io->cookie, Sdm845DsiPanelRegDmaBase, dma_address))
        return finish(out, Sdm845DsiPanelIoError);
    if (out != NULL) out->writes++;
    if (io->write32(io->cookie, Sdm845DsiPanelRegDmaLen, length))
        return finish(out, Sdm845DsiPanelIoError);
    if (out != NULL) out->writes++;
    if (io->write32(io->cookie, Sdm845DsiPanelRegTrigDma, 1u))
        return finish(out, Sdm845DsiPanelIoError);
    if (out != NULL) out->writes++;
    if (io->barrier(io->cookie)) return finish(out, Sdm845DsiPanelIoError);

    uint32_t status0 = 0u;
    int busy = 1;
    for (unsigned i = 0u; i < (unsigned)SDM845_DSI_PANEL_POLL_BUDGET; i++) {
        if (io->read32(io->cookie, Sdm845DsiPanelRegStatus0, &status0))
            return finish(out, Sdm845DsiPanelIoError);
        if (out != NULL) {
            out->reads++;
            out->polls++;
            out->status0 = status0;
        }
        if ((status0 & SDM845_DSI_PANEL_STATUS0_CMD_DMA_BUSY) == 0u) {
            busy = 0;
            break;
        }
        io->wait_us(io->cookie, SDM845_DSI_PANEL_POLL_US);
    }

    /* Restore CTRL even on a timeout: leaving CMD_MODE_EN asserted while a transfer is stuck would
     * make the next command's prepare a no-op and hide the stall. */
    if (io->write32(io->cookie, Sdm845DsiPanelRegCtrl, ctrl))
        return finish(out, Sdm845DsiPanelIoError);
    if (out != NULL) {
        out->writes++;
        out->ctrl_after = ctrl;
        out->commands_sent = 1u;
        out->bytes_sent = length;
    }
    return finish(out, busy ? Sdm845DsiPanelTimeout : Sdm845DsiPanelSuccess);
}

Sdm845DsiPanelStatus Sdm845DsiPanelSendCommands(const Sdm845GccIo *io, uint8_t *dma_buffer,
                                                size_t capacity, uint32_t dma_address,
                                                const Sdm845DsiPanelCommand *commands, unsigned count,
                                                Sdm845DsiPanelResult *out) {
    if (out != NULL) {
        out->status = Sdm845DsiPanelArgument;
        out->commands_sent = 0u;
        out->bytes_sent = 0u;
        out->writes = 0u;
        out->reads = 0u;
        out->polls = 0u;
        out->waited_ms = 0u;
        out->ctrl_before = 0u;
        out->ctrl_after = 0u;
        out->status0 = 0u;
        out->dma_length = 0u;
    }
    if (!io_complete(io) || dma_buffer == NULL || commands == NULL || count == 0u)
        return finish(out, Sdm845DsiPanelArgument);

    unsigned waited_ms = 0u;
    for (unsigned i = 0u; i < count; i++) {
        Sdm845DsiPanelResult one;
        const Sdm845DsiPanelStatus status =
            Sdm845DsiPanelSendCommand(io, dma_buffer, capacity, dma_address, &commands[i], &one);
        if (out != NULL) {
            /* Partial work matters on a fault: report how far the list got. */
            out->writes += one.writes;
            out->reads += one.reads;
            out->polls += one.polls;
            out->status0 = one.status0;
            out->ctrl_before = one.ctrl_before;
            out->ctrl_after = one.ctrl_after;
            out->dma_length = one.dma_length;
            out->waited_ms = waited_ms;
        }
        if (status != Sdm845DsiPanelSuccess) return finish(out, status);
        if (out != NULL) {
            out->commands_sent++;
            out->bytes_sent += one.bytes_sent;
        }
        /* The panel asks for its own settle time between commands: 10 ms after sleep-out, 40 ms
         * after display-off and 160 ms after sleep-in. Skipping these is what makes a panel look
         * dead while the link is perfectly healthy. */
        if (commands[i].wait_ms != 0u) {
            io->wait_us(io->cookie, (unsigned)commands[i].wait_ms * 1000u);
            waited_ms += (unsigned)commands[i].wait_ms;
        }
    }
    if (out != NULL) {
        out->status = Sdm845DsiPanelSuccess;
        out->waited_ms = waited_ms;
    }
    return finish(out, Sdm845DsiPanelSuccess);
}