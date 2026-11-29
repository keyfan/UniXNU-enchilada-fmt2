/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Sdm845Rsc host tests -- the transport's addresses and sequence, without an RSC. */

#include "Sdm845Rsc.h"

#include <stdio.h>
#include <string.h>

#define FAILURES_MAX 64u
#define WINDOW_WORDS (SDM845_RSC_TCS_WINDOW / 4u)
#define DRV_WORDS (SDM845_RSC_DRV_WINDOW / 4u)
#define LOG_MAX 128u

typedef struct {
    uint32_t address;
    uint32_t value;
    uint32_t is_write;
} LogEntry;

typedef struct {
    uint32_t base;
    uint32_t window;
    uint32_t memory[WINDOW_WORDS];
    uint32_t drv_memory[DRV_WORDS];
    uint32_t drv_accesses;
    uint32_t outside_accesses;
    uint32_t writes;
    uint32_t reads;
    uint32_t delays;
    LogEntry log[LOG_MAX];
    uint32_t log_count;
    uint32_t fail_write_at;
    uint32_t fail_read_at;
    uint32_t fail_delay_at;
    uint32_t stuck_control;
    uint32_t never_complete;
    uint32_t complete_other;
    uint32_t complete_after_reads;
    uint32_t irq_reads;
    uint32_t pending_mask;
} Fake;

static unsigned g_failures;
static const char *g_case;

static void fail(const char *what)
{
    if (g_failures < FAILURES_MAX) {
        printf("FAIL %s: %s\n", g_case, what);
    }
    g_failures++;
}

static void check_u32(const char *what, uint32_t wanted, uint32_t got)
{
    if (wanted != got) {
        char message[128];

        (void)snprintf(message, sizeof(message), "%s: wanted 0x%08x, got 0x%08x", what,
                       (unsigned)wanted, (unsigned)got);
        fail(message);
    }
}

static void check_int(const char *what, int wanted, int got)
{
    if (wanted != got) {
        char message[128];

        (void)snprintf(message, sizeof(message), "%s: wanted %d, got %d", what, wanted, got);
        fail(message);
    }
}

static void fake_log(Fake *fake, uint32_t address, uint32_t value, uint32_t is_write)
{
    if (fake->log_count < LOG_MAX) {
        fake->log[fake->log_count].address = address;
        fake->log[fake->log_count].value = value;
        fake->log[fake->log_count].is_write = is_write;
    }
    fake->log_count++;
}

static uint32_t tcs_of(const Fake *fake, uint32_t address)
{
    return (address - fake->base) / SDM845_RSC_TCS_STRIDE;
}

static uint32_t reg_of(const Fake *fake, uint32_t address)
{
    return (address - fake->base) % SDM845_RSC_TCS_STRIDE;
}

static uint32_t *word_of(Fake *fake, uint32_t address)
{
    return &fake->memory[(address - fake->base) / 4u];
}

static int in_window(const Fake *fake, uint32_t address)
{
    return (address >= fake->base) && ((address - fake->base) < fake->window) &&
           (((address - fake->base) % 4u) == 0);
}

static int fake_write(void *cookie, uint32_t address, uint32_t value)
{
    Fake *fake = (Fake *)cookie;

    fake->writes++;
    fake_log(fake, address, value, 1);
    if ((fake->fail_write_at != 0) && (fake->writes != 0) && (fake->fail_write_at == fake->writes)) {
        return 1;
    }
    if (!in_window(fake, address)) {
        uint32_t drv_base = fake->base - SDM845_RSC_TCS_OFFSET;

        if ((address >= drv_base) && (address < drv_base + SDM845_RSC_DRV_WINDOW)) {
            fake->drv_accesses++;
            fake->drv_memory[(address - drv_base) / 4u] = value;
            return 0;
        }
        fake->outside_accesses++;
        return 1;
    }

    if (reg_of(fake, address) == SDM845_RSC_REG_CONTROL) {
        if (fake->stuck_control != 0) {
            return 0;
        }
        *word_of(fake, address) = value;
        if ((value & SDM845_RSC_CONTROL_AMC_TRIGGER) != 0) {
            uint32_t tcs = tcs_of(fake, address);
            uint32_t target = (fake->complete_other != 0)
                                      ? ((tcs + 1u) % SDM845_RSC_ACTIVE_TCS_COUNT)
                                      : tcs;

            if (fake->never_complete == 0) {
                fake->pending_mask |= (1u << target);
            }
        }
        return 0;
    }

    *word_of(fake, address) = value;
    return 0;
}

static int fake_read(void *cookie, uint32_t address, uint32_t *value)
{
    Fake *fake = (Fake *)cookie;

    fake->reads++;
    if ((fake->fail_read_at != 0) && (fake->fail_read_at == fake->reads)) {
        fake_log(fake, address, 0, 0);
        return 1;
    }
    if (!in_window(fake, address)) {
        uint32_t drv_base = fake->base - SDM845_RSC_TCS_OFFSET;

        if ((address >= drv_base) && (address < drv_base + SDM845_RSC_DRV_WINDOW)) {
            fake->drv_accesses++;
            *value = fake->drv_memory[(address - drv_base) / 4u];
            fake_log(fake, address, *value, 0);
            return 0;
        }
        fake_log(fake, address, 0, 0);
        fake->outside_accesses++;
        return 1;
    }

    if (reg_of(fake, address) == SDM845_RSC_REG_IRQ_STATUS) {
        uint32_t tcs = tcs_of(fake, address);

        fake->irq_reads++;
        if (((fake->pending_mask & (1u << tcs)) != 0) &&
            (fake->irq_reads > fake->complete_after_reads)) {
            *word_of(fake, address) |= (1u << tcs);
            fake->pending_mask &= ~(1u << tcs);
        }
    }

    *value = *word_of(fake, address);
    fake_log(fake, address, *value, 0);
    return 0;
}

static int fake_delay(void *cookie, uint32_t microseconds)
{
    Fake *fake = (Fake *)cookie;

    fake->delays++;
    if ((fake->fail_delay_at != 0) && (fake->fail_delay_at == fake->delays)) {
        return 1;
    }
    (void)microseconds;
    return 0;
}

static void fake_reset(Fake *fake)
{
    (void)memset(fake, 0, sizeof(*fake));
    fake->base = SDM845_RSC_TCS_BASE;
    fake->window = SDM845_RSC_TCS_WINDOW;
}

static Sdm845RscConfig config_of(Fake *fake)
{
    Sdm845RscConfig config;
    Sdm845RscIo io;

    io.cookie = fake;
    io.write32 = fake_write;
    io.read32 = fake_read;
    io.delay_us = fake_delay;
    Sdm845RscDefaultConfig(&config, io);
    return config;
}

static uint32_t address_of(Fake *fake, uint32_t tcs, uint32_t reg, uint32_t cmd)
{
    return fake->base + SDM845_RSC_TCS_STRIDE * tcs + reg + SDM845_RSC_CMD_STRIDE * cmd;
}

static uint32_t word_at(Fake *fake, uint32_t address)
{
    return *word_of(fake, address);
}

static void expect_entry(Fake *fake, uint32_t index, uint32_t address, uint32_t value,
                         uint32_t is_write)
{
    char what[64];

    if (index >= fake->log_count) {
        (void)snprintf(what, sizeof(what), "log has %u entries, wanted %u",
                       (unsigned)fake->log_count, (unsigned)(index + 1));
        fail(what);
        return;
    }
    (void)snprintf(what, sizeof(what), "log[%u] address", (unsigned)index);
    check_u32(what, address, fake->log[index].address);
    (void)snprintf(what, sizeof(what), "log[%u] value", (unsigned)index);
    check_u32(what, value, fake->log[index].value);
    (void)snprintf(what, sizeof(what), "log[%u] direction", (unsigned)index);
    check_u32(what, is_write, fake->log[index].is_write);
}

static void expect_geometry(void)
{
    Sdm845RscConfig config;
    Fake fake;

    g_case = "geometry";
    fake_reset(&fake);
    config = config_of(&fake);

    check_u32("tcs base", 0x179E0D00u, SDM845_RSC_TCS_BASE);
    check_u32("drv base plus offset", SDM845_RSC_TCS_BASE,
              SDM845_RSC_DRV_BASE + SDM845_RSC_TCS_OFFSET);
    check_u32("tcs count", 18u, SDM845_RSC_TCS_COUNT);
    check_u32("active mask", 0x3u, SDM845_RSC_ACTIVE_TCS_MASK);
    check_u32("drv id", 2u, SDM845_RSC_DRV_ID);
    check_u32("irq spi", 5u, SDM845_RSC_IRQ_SPI);
    check_u32("tcs0 cmd_enable", 0x179E0D1Cu,
              Sdm845RscTcAddress(&config, 0, SDM845_RSC_REG_CMD_ENABLE, 0));
    check_u32("tcs1 control", 0x179E0FB4u,
              Sdm845RscTcAddress(&config, 1, SDM845_RSC_REG_CONTROL, 0));
    check_u32("tcs1 slot2 addr", 0x179E0FFCu,
              Sdm845RscTcAddress(&config, 1, SDM845_RSC_REG_CMD_ADDR, 2));
    check_u32("resource address", 0x00001440u, SDM845_RSC_RESOURCE_ADDR(0, 0x1440));
    check_u32("resource address with slave", 0x00031440u, SDM845_RSC_RESOURCE_ADDR(3, 0x1440));
    check_int("last slot inside window", 1,
              Sdm845RscTcAddress(&config, SDM845_RSC_TCS_COUNT - 1u, SDM845_RSC_REG_CMD_RESP,
                                 SDM845_RSC_MAX_COMMANDS - 1u) <
                      (SDM845_RSC_TCS_BASE + SDM845_RSC_TCS_WINDOW));
}

static void expect_default_config(void)
{
    Sdm845RscConfig config;
    Sdm845RscIo io;

    g_case = "default config";
    (void)memset(&io, 0, sizeof(io));
    Sdm845RscDefaultConfig(0, io);
    Sdm845RscDefaultConfig(&config, io);
    check_u32("drv base", SDM845_RSC_DRV_BASE, config.drv_base);
    check_u32("tcs offset", SDM845_RSC_TCS_OFFSET, config.tcs_offset);
    check_u32("drv id", SDM845_RSC_DRV_ID, config.drv_id);
    check_int("sync budget set", 1, config.sync_budget != 0);
    check_int("poll budget set", 1, config.poll_budget != 0);
    check_int("delay set", 1, config.delay_us != 0);
}

static void expect_window_bounds(void)
{
    Fake fake;
    uint32_t index;

    g_case = "window bounds";
    fake_reset(&fake);
    for (index = 0; index < SDM845_RSC_TCS_COUNT; index++) {
        uint32_t address = address_of(&fake, index, SDM845_RSC_REG_CMD_RESP,
                                      SDM845_RSC_MAX_COMMANDS - 1u);

        check_int("slot inside window", 1,
                  (address >= SDM845_RSC_TCS_BASE) &&
                          (address < SDM845_RSC_TCS_BASE + SDM845_RSC_TCS_WINDOW));
    }
    check_u32("gap between drv and tcs windows", 0xC00u,
              (SDM845_RSC_TCS_BASE - SDM845_RSC_DRV_BASE) - SDM845_RSC_DRV_WINDOW);
}

static void expect_single_write(void)
{
    Sdm845RscConfig config;
    Sdm845RscResult result;
    Sdm845RscCommand command;
    Fake fake;
    Sdm845RscStatus status;
    uint32_t msgid;

    g_case = "single write";
    fake_reset(&fake);
    config = config_of(&fake);
    command.address = SDM845_RSC_RESOURCE_ADDR(0, 0x1440);
    command.data = 0x40u;
    command.wait = 0;

    status = Sdm845RscWrite(&config, 0, &command, 1, 1, &result);
    check_int("status", (int)Sdm845RscSuccess, (int)status);
    if (status != Sdm845RscSuccess) {
        fail(Sdm845RscStatusName(status));
        return;
    }
    check_u32("completed", 1u, result.completed);
    check_u32("commands", 1u, result.commands);
    check_u32("enable", 0x1u, result.enable);
    check_u32("polls", 1u, result.polls);
    check_u32("writes", 10u, result.writes);
    check_u32("reads", 6u, result.reads);
    check_u32("elapsed", config.delay_us, result.elapsed_us);
    check_int("log entries", 16, (int)fake.log_count);

    msgid = SDM845_RSC_MSGID_LEN | SDM845_RSC_MSGID_WRITE | SDM845_RSC_MSGID_RESP_REQ;
    expect_entry(&fake, 0, address_of(&fake, 0, SDM845_RSC_REG_CMD_ENABLE, 0), 0, 0);
    expect_entry(&fake, 1, address_of(&fake, 0, SDM845_RSC_REG_CMD_MSGID, 0), msgid, 1);
    expect_entry(&fake, 2, address_of(&fake, 0, SDM845_RSC_REG_CMD_ADDR, 0), command.address, 1);
    expect_entry(&fake, 3, address_of(&fake, 0, SDM845_RSC_REG_CMD_DATA, 0), command.data, 1);
    expect_entry(&fake, 4, address_of(&fake, 0, SDM845_RSC_REG_CMD_ENABLE, 0), 0x1u, 1);
    expect_entry(&fake, 5, address_of(&fake, 0, SDM845_RSC_REG_CONTROL, 0), 0, 0);
    expect_entry(&fake, 6, address_of(&fake, 0, SDM845_RSC_REG_CONTROL, 0), 0, 1);
    expect_entry(&fake, 7, address_of(&fake, 0, SDM845_RSC_REG_CONTROL, 0), 0, 0);
    expect_entry(&fake, 8, address_of(&fake, 0, SDM845_RSC_REG_CONTROL, 0), 0, 1);
    expect_entry(&fake, 9, address_of(&fake, 0, SDM845_RSC_REG_CONTROL, 0), 0, 0);
    expect_entry(&fake, 10, address_of(&fake, 0, SDM845_RSC_REG_CONTROL, 0),
                 SDM845_RSC_CONTROL_AMC_ENABLE, 1);
    expect_entry(&fake, 11, address_of(&fake, 0, SDM845_RSC_REG_CONTROL, 0),
                 SDM845_RSC_CONTROL_AMC_ENABLE, 0);
    expect_entry(&fake, 12, address_of(&fake, 0, SDM845_RSC_REG_CONTROL, 0),
                 SDM845_RSC_CONTROL_AMC_ENABLE | SDM845_RSC_CONTROL_AMC_TRIGGER, 1);
    expect_entry(&fake, 13, address_of(&fake, 0, SDM845_RSC_REG_IRQ_STATUS, 0), 0x1u, 0);
    expect_entry(&fake, 14, address_of(&fake, 0, SDM845_RSC_REG_CMD_ENABLE, 0), 0, 1);
    expect_entry(&fake, 15, address_of(&fake, 0, SDM845_RSC_REG_IRQ_CLEAR, 0), 1u, 1);

    check_u32("drv accesses", 0u, fake.drv_accesses);
    check_u32("outside accesses", 0u, fake.outside_accesses);
    check_u32("cmd enable left clean", 0u, word_at(&fake, address_of(&fake, 0, SDM845_RSC_REG_CMD_ENABLE, 0)));
    check_u32("irq clear latched", 1u, word_at(&fake, address_of(&fake, 0, SDM845_RSC_REG_IRQ_CLEAR, 0)));
    check_u32("control left in amc mode", SDM845_RSC_CONTROL_AMC_ENABLE | SDM845_RSC_CONTROL_AMC_TRIGGER,
              word_at(&fake, address_of(&fake, 0, SDM845_RSC_REG_CONTROL, 0)));
}

static void expect_two_commands(void)
{
    Sdm845RscConfig config;
    Sdm845RscResult result;
    Sdm845RscCommand commands[2];
    Fake fake;
    Sdm845RscStatus status;
    uint32_t msgid;

    g_case = "two commands";
    fake_reset(&fake);
    config = config_of(&fake);
    commands[0].address = SDM845_RSC_RESOURCE_ADDR(0, 0x1440);
    commands[0].data = 0x40u;
    commands[0].wait = 0;
    commands[1].address = SDM845_RSC_RESOURCE_ADDR(1, 0x0008);
    commands[1].data = 0x2080u;
    commands[1].wait = 1;

    status = Sdm845RscWrite(&config, 1, commands, 2, 0, &result);
    check_int("status", (int)Sdm845RscSuccess, (int)status);
    if (status != Sdm845RscSuccess) {
        return;
    }
    check_u32("enable keeps both slots", 0x3u, result.enable);
    check_u32("commands", 2u, result.commands);
    check_u32("tcs selected", 1u, result.tcs_id);
    msgid = SDM845_RSC_MSGID_LEN | SDM845_RSC_MSGID_WRITE;
    expect_entry(&fake, 1, address_of(&fake, 1, SDM845_RSC_REG_CMD_MSGID, 0), msgid, 1);
    expect_entry(&fake, 4, address_of(&fake, 1, SDM845_RSC_REG_CMD_MSGID, 1),
                 msgid | SDM845_RSC_MSGID_RESP_REQ, 1);
    expect_entry(&fake, 5, address_of(&fake, 1, SDM845_RSC_REG_CMD_ADDR, 1), commands[1].address, 1);
    expect_entry(&fake, 6, address_of(&fake, 1, SDM845_RSC_REG_CMD_DATA, 1), commands[1].data, 1);
    expect_entry(&fake, 7, address_of(&fake, 1, SDM845_RSC_REG_CMD_ENABLE, 0), 0x3u, 1);
}

static void expect_many_commands(void)
{
    Sdm845RscConfig config;
    Sdm845RscResult result;
    Sdm845RscCommand commands[SDM845_RSC_MAX_COMMANDS];
    Fake fake;
    Sdm845RscStatus status;
    uint32_t index;

    g_case = "sixteen commands";
    fake_reset(&fake);
    config = config_of(&fake);
    for (index = 0; index < SDM845_RSC_MAX_COMMANDS; index++) {
        commands[index].address = SDM845_RSC_RESOURCE_ADDR(index % 8u, index * 4u);
        commands[index].data = index;
        commands[index].wait = 0;
    }

    status = Sdm845RscWrite(&config, 0, commands, SDM845_RSC_MAX_COMMANDS, 0, &result);
    check_int("status", (int)Sdm845RscSuccess, (int)status);
    if (status != Sdm845RscSuccess) {
        return;
    }
    check_u32("enable all slots", 0xFFFFu, result.enable);
    check_u32("commands", SDM845_RSC_MAX_COMMANDS, result.commands);
    expect_entry(&fake, 1u + 3u * 15u, address_of(&fake, 0, SDM845_RSC_REG_CMD_MSGID, 15),
                 SDM845_RSC_MSGID_LEN | SDM845_RSC_MSGID_WRITE, 1);
    expect_entry(&fake, 2u + 3u * 15u, address_of(&fake, 0, SDM845_RSC_REG_CMD_ADDR, 15),
                 commands[15].address, 1);
}

static void expect_busy(void)
{
    Sdm845RscConfig config;
    Sdm845RscResult result;
    Sdm845RscCommand command;
    Fake fake;
    Sdm845RscStatus status;

    g_case = "busy";
    fake_reset(&fake);
    config = config_of(&fake);
    command.address = SDM845_RSC_RESOURCE_ADDR(0, 0x1440);
    command.data = 0x40u;
    command.wait = 0;
    *word_of(&fake, address_of(&fake, 0, SDM845_RSC_REG_CMD_ENABLE, 0)) = 0x1u;

    status = Sdm845RscWrite(&config, 0, &command, 1, 0, &result);
    check_int("status", (int)Sdm845RscBusy, (int)status);
    check_int("log entries", 1, (int)fake.log_count);
    check_u32("writes", 0u, result.writes);
    check_u32("reads", 1u, result.reads);
}

static void expect_timeout(void)
{
    Sdm845RscConfig config;
    Sdm845RscResult result;
    Sdm845RscCommand command;
    Fake fake;
    Sdm845RscStatus status;

    g_case = "timeout";
    fake_reset(&fake);
    fake.never_complete = 1;
    config = config_of(&fake);
    config.poll_budget = 5u;
    command.address = SDM845_RSC_RESOURCE_ADDR(0, 0x1440);
    command.data = 0x40u;
    command.wait = 0;

    status = Sdm845RscWrite(&config, 0, &command, 1, 1, &result);
    check_int("status", (int)Sdm845RscTimeout, (int)status);
    check_u32("polls", 5u, result.polls);
    check_u32("completed", 0u, result.completed);
}

static void expect_wrong_tcs(void)
{
    Sdm845RscConfig config;
    Sdm845RscResult result;
    Sdm845RscCommand command;
    Fake fake;
    Sdm845RscStatus status;

    g_case = "wrong tcs";
    fake_reset(&fake);
    fake.complete_other = 1;
    config = config_of(&fake);
    config.poll_budget = 4u;
    command.address = SDM845_RSC_RESOURCE_ADDR(0, 0x1440);
    command.data = 0x40u;
    command.wait = 0;

    status = Sdm845RscWrite(&config, 0, &command, 1, 0, &result);
    check_int("status", (int)Sdm845RscTimeout, (int)status);
    check_u32("polls", 4u, result.polls);
}

static void expect_slow_completion(void)
{
    Sdm845RscConfig config;
    Sdm845RscResult result;
    Sdm845RscCommand command;
    Fake fake;
    Sdm845RscStatus status;

    g_case = "slow completion";
    fake_reset(&fake);
    fake.complete_after_reads = 3u;
    config = config_of(&fake);
    config.poll_budget = 10u;
    command.address = SDM845_RSC_RESOURCE_ADDR(0, 0x1440);
    command.data = 0x40u;
    command.wait = 0;

    status = Sdm845RscWrite(&config, 0, &command, 1, 0, &result);
    check_int("status", (int)Sdm845RscSuccess, (int)status);
    check_u32("polls", 4u, result.polls);
    check_u32("elapsed", 4u * config.delay_us, result.elapsed_us);
}

static void expect_stuck_control(void)
{
    Sdm845RscConfig config;
    Sdm845RscResult result;
    Sdm845RscCommand command;
    Fake fake;
    Sdm845RscStatus status;

    g_case = "stuck control";
    fake_reset(&fake);
    fake.stuck_control = 1;
    config = config_of(&fake);
    config.sync_budget = 3u;
    command.address = SDM845_RSC_RESOURCE_ADDR(0, 0x1440);
    command.data = 0x40u;
    command.wait = 0;

    status = Sdm845RscWrite(&config, 0, &command, 1, 0, &result);
    check_int("status", (int)Sdm845RscWriteNotLatched, (int)status);
    check_int("status name", 1, strcmp(Sdm845RscStatusName(status), "write-not-latched") == 0);
    check_u32("completed", 0u, result.completed);
}

static void expect_io_failures(void)
{
    Sdm845RscConfig config;
    Sdm845RscResult result;
    Sdm845RscCommand command;
    Fake fake;
    Sdm845RscStatus status;

    command.address = SDM845_RSC_RESOURCE_ADDR(0, 0x1440);
    command.data = 0x40u;
    command.wait = 0;

    g_case = "write failure";
    fake_reset(&fake);
    fake.fail_write_at = 3u;
    config = config_of(&fake);
    status = Sdm845RscWrite(&config, 0, &command, 1, 0, &result);
    check_int("status", (int)Sdm845RscIoError, (int)status);

    g_case = "read failure";
    fake_reset(&fake);
    fake.fail_read_at = 2u;
    config = config_of(&fake);
    status = Sdm845RscWrite(&config, 0, &command, 1, 0, &result);
    check_int("status", (int)Sdm845RscIoError, (int)status);

    g_case = "delay failure";
    fake_reset(&fake);
    fake.fail_delay_at = 1u;
    config = config_of(&fake);
    status = Sdm845RscWrite(&config, 0, &command, 1, 0, &result);
    check_int("status", (int)Sdm845RscIoError, (int)status);
}

static void expect_arguments(void)
{
    Sdm845RscConfig config;
    Sdm845RscResult result;
    Sdm845RscCommand command;
    Fake fake;
    Sdm845RscStatus status;

    g_case = "arguments";
    fake_reset(&fake);
    config = config_of(&fake);
    command.address = SDM845_RSC_RESOURCE_ADDR(0, 0x1440);
    command.data = 0x40u;
    command.wait = 0;

    check_int("null result", (int)Sdm845RscArgument,
              (int)Sdm845RscWrite(&config, 0, &command, 1, 0, 0));
    check_int("null commands", (int)Sdm845RscArgument,
              (int)Sdm845RscWrite(&config, 0, 0, 1, 0, &result));
    check_int("zero commands", (int)Sdm845RscArgument,
              (int)Sdm845RscWrite(&config, 0, &command, 0, 0, &result));
    check_int("too many commands", (int)Sdm845RscArgument,
              (int)Sdm845RscWrite(&config, 0, &command, SDM845_RSC_MAX_COMMANDS + 1u, 0, &result));
    check_int("sleep tcs", (int)Sdm845RscArgument,
              (int)Sdm845RscWrite(&config, SDM845_RSC_ACTIVE_TCS_COUNT + 1u, &command, 1, 0,
                                  &result));
    command.address = SDM845_RSC_RESOURCE_ADDR_MAX + 1u;
    check_int("address too wide", (int)Sdm845RscArgument,
              (int)Sdm845RscWrite(&config, 0, &command, 1, 0, &result));

    command.address = SDM845_RSC_RESOURCE_ADDR(0, 0x1440);
    config.io.write32 = 0;
    check_int("no write callback", (int)Sdm845RscArgument,
              (int)Sdm845RscWrite(&config, 0, &command, 1, 0, &result));
    config = config_of(&fake);
    config.io.read32 = 0;
    check_int("no read callback", (int)Sdm845RscArgument,
              (int)Sdm845RscWrite(&config, 0, &command, 1, 0, &result));
    config = config_of(&fake);
    config.io.delay_us = 0;
    check_int("no delay callback", (int)Sdm845RscArgument,
              (int)Sdm845RscWrite(&config, 0, &command, 1, 0, &result));
    config = config_of(&fake);
    config.sync_budget = 0;
    check_int("zero sync budget", (int)Sdm845RscArgument,
              (int)Sdm845RscWrite(&config, 0, &command, 1, 0, &result));
    config = config_of(&fake);
    config.poll_budget = 0;
    check_int("zero poll budget", (int)Sdm845RscArgument,
              (int)Sdm845RscWrite(&config, 0, &command, 1, 0, &result));
    config = config_of(&fake);
    config.delay_us = 0;
    check_int("zero delay", (int)Sdm845RscArgument,
              (int)Sdm845RscWrite(&config, 0, &command, 1, 0, &result));

    check_int("no io happened", 0, (int)fake.log_count);
    check_u32("no writes", 0u, fake.writes);
    check_u32("no reads", 0u, fake.reads);
    check_int("status name", 1, strcmp(Sdm845RscStatusName(Sdm845RscArgument), "argument") == 0);
    check_int("unknown status name", 1,
              strcmp(Sdm845RscStatusName((Sdm845RscStatus)Sdm845RscStatusCount), "unknown") == 0);

    status = Sdm845RscWrite(0, 0, &command, 1, 0, &result);
    check_int("null config", (int)Sdm845RscArgument, (int)status);
    check_u32("address with null config", 0u, Sdm845RscTcAddress(0, 0, 0, 0));
}

int main(void)
{
    expect_geometry();
    expect_default_config();
    expect_window_bounds();
    expect_single_write();
    expect_two_commands();
    expect_many_commands();
    expect_busy();
    expect_timeout();
    expect_wrong_tcs();
    expect_slow_completion();
    expect_stuck_control();
    expect_io_failures();
    expect_arguments();

    if (g_failures != 0) {
        printf("sdm845-rsc: %u failure(s)\n", g_failures);
        return 1;
    }
    printf("sdm845-rsc: the geometry, the write order, the trigger dance, sixteen slots and "
           "thirteen refusal controls passed\n");
    return 0;
}