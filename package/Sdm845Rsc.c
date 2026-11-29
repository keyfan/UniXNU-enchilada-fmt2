/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 RPMh RSC transport: one active-only request, from MSGID to IRQ_CLEAR. */

#include "Sdm845Rsc.h"

static const char *const kStatusNames[Sdm845RscStatusCount] = {
    "success",
    "argument",
    "io-error",
    "busy",
    "write-not-latched",
    "timeout",
};

static uint32_t tcs_base(const Sdm845RscConfig *config)
{
    return config->drv_base + config->tcs_offset;
}

static int io_complete(const Sdm845RscIo *io)
{
    return (io->write32 != 0) && (io->read32 != 0) && (io->delay_us != 0);
}

static Sdm845RscStatus io_write(const Sdm845RscConfig *config, uint32_t address, uint32_t value,
                                Sdm845RscResult *result)
{
    if (config->io.write32(config->io.cookie, address, value) != 0) {
        return Sdm845RscIoError;
    }
    result->writes++;
    return Sdm845RscSuccess;
}

static Sdm845RscStatus io_read(const Sdm845RscConfig *config, uint32_t address, uint32_t *value,
                               Sdm845RscResult *result)
{
    if (config->io.read32(config->io.cookie, address, value) != 0) {
        return Sdm845RscIoError;
    }
    result->reads++;
    return Sdm845RscSuccess;
}

static Sdm845RscStatus io_delay(const Sdm845RscConfig *config, Sdm845RscResult *result)
{
    if (config->io.delay_us(config->io.cookie, config->delay_us) != 0) {
        return Sdm845RscIoError;
    }
    result->elapsed_us += config->delay_us;
    return Sdm845RscSuccess;
}

/* The driver's write_tcs_reg_sync(): write, then read back until the value sticks. */
static Sdm845RscStatus write_sync(const Sdm845RscConfig *config, uint32_t address, uint32_t value,
                                  Sdm845RscResult *result)
{
    uint32_t seen = 0;
    uint32_t attempt;
    Sdm845RscStatus status;

    for (attempt = 0; attempt < config->sync_budget; attempt++) {
        status = io_write(config, address, value, result);
        if (status != Sdm845RscSuccess) {
            return status;
        }
        status = io_read(config, address, &seen, result);
        if (status != Sdm845RscSuccess) {
            return status;
        }
        if (seen == value) {
            return Sdm845RscSuccess;
        }
        status = io_delay(config, result);
        if (status != Sdm845RscSuccess) {
            return status;
        }
    }
    return Sdm845RscWriteNotLatched;
}

void Sdm845RscDefaultConfig(Sdm845RscConfig *config, Sdm845RscIo io)
{
    if (config == 0) {
        return;
    }
    config->io = io;
    config->drv_base = SDM845_RSC_DRV_BASE;
    config->tcs_offset = SDM845_RSC_TCS_OFFSET;
    config->drv_id = SDM845_RSC_DRV_ID;
    config->sync_budget = 100u;
    config->poll_budget = 1000u;
    config->delay_us = 1u;
}

uint32_t Sdm845RscTcAddress(const Sdm845RscConfig *config, uint32_t tcs_id, uint32_t reg,
                            uint32_t cmd_id)
{
    if (config == 0) {
        return 0;
    }
    return tcs_base(config) + SDM845_RSC_TCS_STRIDE * tcs_id + reg + SDM845_RSC_CMD_STRIDE * cmd_id;
}

const char *Sdm845RscStatusName(Sdm845RscStatus status)
{
    if ((unsigned)status >= (unsigned)Sdm845RscStatusCount) {
        return "unknown";
    }
    return kStatusNames[status];
}

Sdm845RscStatus Sdm845RscWrite(const Sdm845RscConfig *config, uint32_t tcs_id,
                               const Sdm845RscCommand *commands, uint32_t count,
                               uint32_t wait_for_completion, Sdm845RscResult *result)
{
    uint32_t control_address;
    uint32_t enable_address;
    uint32_t status_address;
    uint32_t clear_address;
    uint32_t control = 0;
    uint32_t enable = 0;
    uint32_t msgid_base;
    uint32_t index;
    uint32_t poll;
    Sdm845RscStatus status;

    if ((config == 0) || (result == 0)) {
        return Sdm845RscArgument;
    }
    result->tcs_id = tcs_id;
    result->commands = count;
    result->writes = 0;
    result->reads = 0;
    result->polls = 0;
    result->elapsed_us = 0;
    result->enable = 0;
    result->msgid = 0;
    result->completed = 0;

    if (!io_complete(&config->io)) {
        return Sdm845RscArgument;
    }
    if ((config->sync_budget == 0) || (config->poll_budget == 0) || (config->delay_us == 0)) {
        return Sdm845RscArgument;
    }
    if ((commands == 0) || (count == 0) || (count > SDM845_RSC_MAX_COMMANDS)) {
        return Sdm845RscArgument;
    }
    /* Active-only: the AP never programs a sleep or wake TCS from this path. */
    if (tcs_id >= SDM845_RSC_ACTIVE_TCS_COUNT) {
        return Sdm845RscArgument;
    }
    for (index = 0; index < count; index++) {
        if (commands[index].address > SDM845_RSC_RESOURCE_ADDR_MAX) {
            return Sdm845RscArgument;
        }
    }

    enable_address = Sdm845RscTcAddress(config, tcs_id, SDM845_RSC_REG_CMD_ENABLE, 0);
    control_address = Sdm845RscTcAddress(config, tcs_id, SDM845_RSC_REG_CONTROL, 0);
    status_address = Sdm845RscTcAddress(config, tcs_id, SDM845_RSC_REG_IRQ_STATUS, 0);
    clear_address = Sdm845RscTcAddress(config, tcs_id, SDM845_RSC_REG_IRQ_CLEAR, 0);

    /*
     * A TCS with commands still enabled belongs to a transfer in flight. The driver checks its own
     * bookkeeping; without that bookkeeping the only honest test is the hardware's, and a module
     * that writes over an in-flight request loses the previous vote silently.
     */
    status = io_read(config, enable_address, &enable, result);
    if (status != Sdm845RscSuccess) {
        return status;
    }
    if (enable != 0) {
        return Sdm845RscBusy;
    }

    msgid_base = SDM845_RSC_MSGID_LEN | SDM845_RSC_MSGID_WRITE;
    if (wait_for_completion != 0) {
        msgid_base |= SDM845_RSC_MSGID_RESP_REQ;
    }
    for (index = 0; index < count; index++) {
        uint32_t msgid = msgid_base;

        if (commands[index].wait != 0) {
            msgid |= SDM845_RSC_MSGID_RESP_REQ;
        }
        status = io_write(config,
                          Sdm845RscTcAddress(config, tcs_id, SDM845_RSC_REG_CMD_MSGID, index),
                          msgid, result);
        if (status != Sdm845RscSuccess) {
            return status;
        }
        status = io_write(config,
                          Sdm845RscTcAddress(config, tcs_id, SDM845_RSC_REG_CMD_ADDR, index),
                          commands[index].address, result);
        if (status != Sdm845RscSuccess) {
            return status;
        }
        status = io_write(config,
                          Sdm845RscTcAddress(config, tcs_id, SDM845_RSC_REG_CMD_DATA, index),
                          commands[index].data, result);
        if (status != Sdm845RscSuccess) {
            return status;
        }
        result->msgid = msgid;
        enable |= (1u << index);
    }

    status = io_write(config, enable_address, enable, result);
    if (status != Sdm845RscSuccess) {
        return status;
    }
    result->enable = enable;

    /*
     * __tcs_set_trigger(): clear the old trigger, clear AMC mode, re-enter AMC mode, then trigger.
     * Each of the first three steps must latch; the last one is a plain write, because the solver
     * consumes the request and sets the interrupt.
     */
    status = io_read(config, control_address, &control, result);
    if (status != Sdm845RscSuccess) {
        return status;
    }
    control &= ~SDM845_RSC_CONTROL_AMC_TRIGGER;
    status = write_sync(config, control_address, control, result);
    if (status != Sdm845RscSuccess) {
        return status;
    }
    control &= ~SDM845_RSC_CONTROL_AMC_ENABLE;
    status = write_sync(config, control_address, control, result);
    if (status != Sdm845RscSuccess) {
        return status;
    }
    status = write_sync(config, control_address, SDM845_RSC_CONTROL_AMC_ENABLE, result);
    if (status != Sdm845RscSuccess) {
        return status;
    }
    status = io_write(config, control_address,
                      SDM845_RSC_CONTROL_AMC_ENABLE | SDM845_RSC_CONTROL_AMC_TRIGGER, result);
    if (status != Sdm845RscSuccess) {
        return status;
    }

    /* The interrupt handler's half: wait for this TCS's bit, then reclaim the slots. */
    for (poll = 0; poll < config->poll_budget; poll++) {
        uint32_t irq_status = 0;

        status = io_delay(config, result);
        if (status != Sdm845RscSuccess) {
            return status;
        }
        status = io_read(config, status_address, &irq_status, result);
        if (status != Sdm845RscSuccess) {
            return status;
        }
        result->polls++;
        if ((irq_status & (1u << tcs_id)) != 0) {
            result->completed = 1;
            break;
        }
    }
    if (result->completed == 0) {
        return Sdm845RscTimeout;
    }

    status = io_write(config, enable_address, 0, result);
    if (status != Sdm845RscSuccess) {
        return status;
    }
    status = io_write(config, clear_address, 1u << tcs_id, result);
    if (status != Sdm845RscSuccess) {
        return status;
    }
    return Sdm845RscSuccess;
}