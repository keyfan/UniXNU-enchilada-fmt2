/*-
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Host test for Sdm845Rpmpd.c: one corner vote must become exactly one TCS
 * command through Sdm845RscWrite(), the corner must arrive in the data word
 * untouched, only an increase may wait, and the display path's four rates must
 * name the corners the SoC tree's mdp_opp_table names.
 *
 * The mailbox below is the same shape the RSC test uses: a memory model of the
 * 0x3000-byte TCS window, an access log, and a completion driven by the status
 * read so the test cannot pass by accident.
 */

#include <stdio.h>
#include <string.h>

#include "Sdm845Rpmpd.h"

#define FAILURES_MAX 64u
#define WINDOW_WORDS (SDM845_RSC_TCS_WINDOW / 4u)
#define DRV_WORDS (SDM845_RSC_DRV_WINDOW / 4u)
#define LOG_MAX 128u

/* A cmd-db address is a firmware value this host cannot read, so the test uses
 * an arbitrary 19-bit number and pins it through every assertion. */
#define TEST_ADDRESS 0x0002c000u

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
    uint32_t never_complete;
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

static void check_status(const char *what, Sdm845RpmpdStatus wanted, Sdm845RpmpdStatus got)
{
    if (wanted != got) {
        char message[160];

        (void)snprintf(message, sizeof(message), "%s: wanted %s, got %s", what,
                       Sdm845RpmpdStatusName(wanted), Sdm845RpmpdStatusName(got));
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
    if ((fake->fail_write_at != 0) && (fake->fail_write_at == fake->writes)) {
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
        *word_of(fake, address) = value;
        if ((value & SDM845_RSC_CONTROL_AMC_TRIGGER) != 0) {
            if (fake->never_complete == 0) {
                fake->pending_mask |= (1u << tcs_of(fake, address));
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
        if ((fake->pending_mask & (1u << tcs)) != 0) {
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
    (void)microseconds;
    return 0;
}

static void fake_reset(Fake *fake)
{
    (void)memset(fake, 0, sizeof(*fake));
    fake->base = SDM845_RSC_TCS_BASE;
    fake->window = SDM845_RSC_TCS_WINDOW;
}

static void config_of(Fake *fake, Sdm845RscConfig *config)
{
    (void)memset(config, 0, sizeof(*config));
    config->io.cookie = fake;
    config->io.write32 = fake_write;
    config->io.read32 = fake_read;
    config->io.delay_us = fake_delay;
    config->drv_base = SDM845_RSC_DRV_BASE;
    config->tcs_offset = SDM845_RSC_TCS_OFFSET;
    config->drv_id = SDM845_RSC_DRV_ID;
    config->sync_budget = 4u;
    config->poll_budget = 5u;
    config->delay_us = 1u;
}

static uint32_t command_word(const Fake *fake, uint32_t reg, uint32_t command)
{
    return fake->memory[(reg + command) / 4u];
}

static void expect_no_transport(Fake *fake)
{
    check_u32("no I/O happened", 0u, fake->writes + fake->reads);
}

static void case_geometry(void)
{
    Fake fake;
    Sdm845RscConfig config;
    Sdm845Rpmpd pd;

    g_case = "geometry";
    fake_reset(&fake);
    config_of(&fake, &config);
    Sdm845RpmpdInit(&pd, &config, TEST_ADDRESS);

    check_u32("the tcs is the first active one", 0u, pd.tcs_id);
    check_u32("no corner before the first vote", 0u, pd.current_corner);
    check_u32("the address is the caller's", TEST_ADDRESS, pd.resource_address);
    check_u32("the rsc keeps the caller's geometry", SDM845_RSC_TCS_OFFSET, pd.rsc.tcs_offset);
    check_int("the cx resource id is the firmware's", 1,
              strcmp(SDM845_RPMHPD_CX_RESOURCE_ID, "cx.lvl") == 0 ? 1 : 0);

    check_int("16 is a corner", 1, Sdm845RpmpdCornerKnown(16u));
    check_int("48 is a corner", 1, Sdm845RpmpdCornerKnown(48u));
    check_int("64 is a corner", 1, Sdm845RpmpdCornerKnown(64u));
    check_int("128 is a corner", 1, Sdm845RpmpdCornerKnown(128u));
    check_int("192 is a corner", 1, Sdm845RpmpdCornerKnown(192u));
    check_int("256 is a corner", 1, Sdm845RpmpdCornerKnown(256u));
    check_int("320 is a corner", 1, Sdm845RpmpdCornerKnown(320u));
    check_int("336 is a corner", 1, Sdm845RpmpdCornerKnown(336u));
    check_int("384 is a corner", 1, Sdm845RpmpdCornerKnown(384u));
    check_int("416 is a corner", 1, Sdm845RpmpdCornerKnown(416u));
    check_int("50 is not a corner", 0, Sdm845RpmpdCornerKnown(50u));
    check_int("0 is not a corner", 0, Sdm845RpmpdCornerKnown(0u));

    check_int("256 is nom", 1, strcmp(Sdm845RpmpdCornerName(256u), "nom") == 0 ? 1 : 0);
    check_int("128 is svs", 1, strcmp(Sdm845RpmpdCornerName(128u), "svs") == 0 ? 1 : 0);
    check_int("192 is svs_l1", 1, strcmp(Sdm845RpmpdCornerName(192u), "svs_l1") == 0 ? 1 : 0);
    check_int("336 is nom_l2", 1, strcmp(Sdm845RpmpdCornerName(336u), "nom_l2") == 0 ? 1 : 0);
    check_int("an unknown corner has no name", 1, Sdm845RpmpdCornerName(50u) == 0 ? 1 : 0);
    check_int("a bad status has a name", 1,
              strcmp(Sdm845RpmpdStatusName((Sdm845RpmpdStatus)99), "unknown") == 0 ? 1 : 0);
    check_int("the status table ends", 6, (int)Sdm845RpmpdStatusCount);
}

static void case_rate_table(void)
{
    uint32_t corner = 0u;

    g_case = "rate table";
    check_status("19.2 MHz", Sdm845RpmpdSuccess, Sdm845RpmpdCornerForRate(19200000u, &corner));
    check_u32("19.2 MHz needs min_svs", 48u, corner);
    check_status("171.4 MHz", Sdm845RpmpdSuccess, Sdm845RpmpdCornerForRate(171428571u, &corner));
    check_u32("171.4 MHz needs low_svs", 64u, corner);
    check_status("344 MHz", Sdm845RpmpdSuccess, Sdm845RpmpdCornerForRate(344000000u, &corner));
    check_u32("344 MHz needs svs_l1", 192u, corner);
    check_status("430 MHz", Sdm845RpmpdSuccess, Sdm845RpmpdCornerForRate(430000000u, &corner));
    check_u32("430 MHz needs nom", 256u, corner);
    check_status("a rate between two rows rounds up",
                 Sdm845RpmpdSuccess, Sdm845RpmpdCornerForRate(400000000u, &corner));
    check_u32("400 MHz needs the 430 MHz row", 256u, corner);
    check_status("a rate below the first row clamps",
                 Sdm845RpmpdSuccess, Sdm845RpmpdCornerForRate(1000u, &corner));
    check_u32("1 kHz still needs min_svs", 48u, corner);
    check_status("above the top row",
                 Sdm845RpmpdRateTooHigh, Sdm845RpmpdCornerForRate(430000001u, &corner));
    check_u32("a refused rate leaves the corner alone", 48u, corner);
    check_status("no corner out-parameter",
                 Sdm845RpmpdArgument, Sdm845RpmpdCornerForRate(19200000u, 0));
}

static void case_one_vote(void)
{
    Fake fake;
    Sdm845RscConfig config;
    Sdm845Rpmpd pd;
    Sdm845RpmpdVote vote;

    g_case = "one vote";
    fake_reset(&fake);
    config_of(&fake, &config);
    Sdm845RpmpdInit(&pd, &config, TEST_ADDRESS);

    check_status("a vote for nom", Sdm845RpmpdSuccess,
                 Sdm845RpmpdVoteCorner(&pd, SDM845_RPMHPD_CORNER_NOM, &vote));
    check_u32("the corner is nom", 256u, vote.corner);
    check_u32("nothing was there before", 0u, vote.previous);
    check_int("an increase waits", 1, vote.increased);
    check_u32("the tcs reports the corner", 256u, pd.current_corner);
    check_u32("one write, not a dance", 1u, vote.rsc.commands);
    check_int("the transport succeeded", 1, vote.rsc.completed);

    /* One TCS command: MSGID with the response flag, the address, the corner.  The
     * transport reclaims the slots after the status bit arrives, so the enable
     * word ends at zero and the clear word holds this TCS's bit. */
    check_u32("the slots are reclaimed", 0x00000000u, command_word(&fake, 0x1cu, 0u));
    check_u32("the interrupt is cleared", 0x00000001u, command_word(&fake, 0x08u, 0u));
    check_u32("the msgid asks for the completion", 0x00010108u, command_word(&fake, 0x30u, 0u));
    check_u32("the address is the cmd-db address", TEST_ADDRESS, command_word(&fake, 0x34u, 0u));
    check_u32("the data is the corner", 256u, command_word(&fake, 0x38u, 0u));
    check_u32("the status slot is not used", 0u, command_word(&fake, 0x3cu, 0u));
    check_u32("no drv window access", 0u, fake.drv_accesses);
    check_u32("nothing outside the window", 0u, fake.outside_accesses);
    check_u32("the command was acknowledged", 1u, vote.rsc.polls);
}

static void case_descent(void)
{
    Fake fake;
    Sdm845RscConfig config;
    Sdm845Rpmpd pd;
    Sdm845RpmpdVote vote;

    g_case = "descent";
    fake_reset(&fake);
    config_of(&fake, &config);
    Sdm845RpmpdInit(&pd, &config, TEST_ADDRESS);

    check_status("up to svs_l1", Sdm845RpmpdSuccess,
                 Sdm845RpmpdVoteCorner(&pd, SDM845_RPMHPD_CORNER_SVS_L1, &vote));
    check_u32("the first vote waited", 1u, vote.rsc.polls);

    (void)memset(&vote, 0, sizeof(vote));
    check_status("down to svs", Sdm845RpmpdSuccess,
                 Sdm845RpmpdVoteCorner(&pd, SDM845_RPMHPD_CORNER_SVS, &vote));
    check_u32("the corner is svs", 128u, vote.corner);
    check_u32("the previous corner survives", 192u, vote.previous);
    check_int("a descent does not wait", 0, vote.increased);
    /* The fence bit is what changes; this transport has no interrupt handler, so it
     * still polls once to reclaim the slots. */
    check_u32("one status read reclaims the slots", 1u, vote.rsc.polls);
    check_u32("the msgid has no response flag", 0x00010008u, command_word(&fake, 0x30u, 0u));
    check_u32("the data is still the corner", 128u, command_word(&fake, 0x38u, 0u));
    check_u32("the tcs now holds svs", 128u, pd.current_corner);

    (void)memset(&vote, 0, sizeof(vote));
    check_status("the same corner again", Sdm845RpmpdSuccess,
                 Sdm845RpmpdVoteCorner(&pd, SDM845_RPMHPD_CORNER_SVS, &vote));
    check_int("a repeat does not wait", 0, vote.increased);
    check_u32("a repeat polls once too", 1u, vote.rsc.polls);
}

static void case_refusals(void)
{
    Fake fake;
    Sdm845RscConfig config;
    Sdm845Rpmpd pd;
    Sdm845RpmpdVote vote;

    g_case = "refusals";
    fake_reset(&fake);
    config_of(&fake, &config);
    Sdm845RpmpdInit(&pd, &config, TEST_ADDRESS);

    check_status("a corner the binding does not have",
                 Sdm845RpmpdUnknownCorner, Sdm845RpmpdVoteCorner(&pd, 100u, &vote));
    check_u32("a refused vote leaves the corner alone", 0u, pd.current_corner);
    expect_no_transport(&fake);

    check_status("a null domain", Sdm845RpmpdArgument,
                 Sdm845RpmpdVoteCorner(0, SDM845_RPMHPD_CORNER_NOM, &vote));
    check_status("a null vote", Sdm845RpmpdArgument,
                 Sdm845RpmpdVoteCorner(&pd, SDM845_RPMHPD_CORNER_NOM, 0));

    {
        Sdm845Rpmpd bare;
        Sdm845RpmpdVote refused;

        /* cmd-db is a firmware table: until the board reads it, there is no address
         * and a vote must not guess one. */
        Sdm845RpmpdInit(&bare, &config, 0u);
        check_status("an unmeasured address is refused",
                     Sdm845RpmpdNoAddress,
                     Sdm845RpmpdVoteCorner(&bare, SDM845_RPMHPD_CORNER_NOM, &refused));
        check_u32("an unmeasured vote leaves the corner alone", 0u, bare.current_corner);
        Sdm845RpmpdInit(&bare, &config, 0x000fffffu);
        check_status("an address past the 19-bit command field",
                     Sdm845RpmpdArgument,
                     Sdm845RpmpdVoteCorner(&bare, SDM845_RPMHPD_CORNER_NOM, &refused));
        check_status("a rate above the top row never votes",
                     Sdm845RpmpdRateTooHigh,
                     Sdm845RpmpdVoteForRate(&pd, 500000000u, &vote));
    }

    expect_no_transport(&fake);
}

static void case_transport_failure(void)
{
    Fake fake;
    Sdm845RscConfig config;
    Sdm845Rpmpd pd;
    Sdm845RpmpdVote vote;

    g_case = "transport failure";
    fake_reset(&fake);
    fake.never_complete = 1u;
    config_of(&fake, &config);
    Sdm845RpmpdInit(&pd, &config, TEST_ADDRESS);

    check_status("a vote that never completes", Sdm845RpmpdTransport,
                 Sdm845RpmpdVoteCorner(&pd, SDM845_RPMHPD_CORNER_NOM, &vote));
    check_u32("the corner is not taken", 0u, pd.current_corner);
    check_u32("the vote records what was asked", 256u, vote.corner);
    check_u32("the polls were spent", 5u, vote.rsc.polls);

    fake_reset(&fake);
    fake.fail_write_at = 1u;
    config_of(&fake, &config);
    Sdm845RpmpdInit(&pd, &config, TEST_ADDRESS);
    check_status("a mailbox that refuses the first write", Sdm845RpmpdTransport,
                 Sdm845RpmpdVoteCorner(&pd, SDM845_RPMHPD_CORNER_SVS, &vote));
    check_u32("still no corner", 0u, pd.current_corner);
}

static void case_rate_votes(void)
{
    Fake fake;
    Sdm845RscConfig config;
    Sdm845Rpmpd pd;
    Sdm845RpmpdVote vote;

    g_case = "rate votes";
    fake_reset(&fake);
    config_of(&fake, &config);
    Sdm845RpmpdInit(&pd, &config, TEST_ADDRESS);

    check_status("19.2 MHz", Sdm845RpmpdSuccess,
                 Sdm845RpmpdVoteForRate(&pd, 19200000u, &vote));
    check_u32("19.2 MHz votes min_svs", 48u, vote.corner);
    check_u32("min_svs in the data word", 48u, command_word(&fake, 0x38u, 0u));

    check_status("344 MHz", Sdm845RpmpdSuccess,
                 Sdm845RpmpdVoteForRate(&pd, 344000000u, &vote));
    check_u32("344 MHz votes svs_l1", 192u, vote.corner);
    check_u32("svs_l1 in the data word", 192u, command_word(&fake, 0x38u, 0u));

    check_status("430 MHz", Sdm845RpmpdSuccess,
                 Sdm845RpmpdVoteForRate(&pd, 430000000u, &vote));
    check_u32("430 MHz votes nom", 256u, vote.corner);
    check_u32("nom in the data word", 256u, command_word(&fake, 0x38u, 0u));
    check_int("the top row waited", 1, vote.increased);
    check_u32("one command per vote, always", 1u, vote.rsc.commands);
}

int main(void)
{
    case_geometry();
    case_rate_table();
    case_one_vote();
    case_descent();
    case_refusals();
    case_transport_failure();
    case_rate_votes();

    if (g_failures != 0) {
        printf("sdm845-rpmpd: %u failure(s)\n", g_failures);
        return 1;
    }

    printf("sdm845-rpmpd: the ten corners, the four MDP rates, one command per vote, "
           "the response flag only on an increase and six refusal paths passed\n");
    return 0;
}