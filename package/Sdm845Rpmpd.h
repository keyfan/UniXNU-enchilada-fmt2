/*-
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * The first RPMh voter: one command that asks the apps RSC for a CX corner.
 *
 * Three measured facts shape this file, and each of them cost a fetch to learn:
 *
 * 1. The address is not in the device tree.  The vendor's regulator containers
 *    (`/soc/rpmh-regulator-ldoaNN`) carry `qcom,resource-name`, `mboxes` and the
 *    mode tables, and no numeric address; `drivers/soc/qcom/cmd-db.c` resolves the
 *    name at boot.  `drivers/pmdomain/qcom/rpmhpd.c` (v6.6) does
 *        vreg->addr = cmd_db_read_addr(rpmh_resource_name);
 *    and the power domain's id for our SoC is `"cx.lvl"`, not `"cx"`:
 *        static struct rpmhpd cx = { .pd = { .name = "cx" }, .peer = &cx_ao,
 *                                    .res_name = "cx.lvl", };
 *    So the address enters this module as a parameter the board measures on
 *    hardware (cmd-db is a firmware table), never as a constant.
 *
 * 2. The corner goes into the data word verbatim.
 *        struct tcs_cmd cmd = { .addr = pd->addr, .data = corner, };
 *    where `corner` is the raw RPMH_REGULATOR_LEVEL_* value -- 256 for NOM, the
 *    same number the tree's `rpmhpd_opp_table` writes as `opp-level`.  No packing,
 *    no shift, no correction.  These are the ten levels of
 *    dt-bindings/power/qcom-rpmpd.h, sorted, with upstream's label names.
 *
 * 3. Only an *increase* asks for the completion.
 *        if (sync)
 *                return rpmh_write(pd->dev, state, &cmd, 1);
 *        else
 *                return rpmh_write_async(pd->dev, state, &cmd, 1);
 *    and `sync` is `active_corner > pd->active_corner`.  A lower corner is fire
 *    and forget.  Here that decision sets the TCS command's response-request bit
 *    and nothing else: `Sdm845RscWrite()` still polls for the status bit in both
 *    cases, because this transport has no interrupt handler and must reclaim the
 *    TCS slots before the next vote.  The difference is whether the vote waits for
 *    a promise or for a fact -- and the fact is needed either way.
 *
 * What is deliberately absent: the sleep and wake votes.  Linux sends three
 * commands when a domain has an active-only peer (ACTIVE_ONLY, then WAKE_ONLY and
 * SLEEP through `rpmhpd_aggregate_corner()`); those states need the sleep and wake
 * TCSes, and `Sdm845RscWrite()` refuses every TCS but the two active ones.  Until
 * this port has sleep states, one active vote is the honest subset.
 *
 * The display path is the first caller: `mdp_opp_table` in the SoC tree names four
 * rates and the corner each one needs, and `Sdm845RpmpdVoteForRate()` turns a
 * chosen MDP clock into the CX vote that comes with it.
 */

#ifndef SDM845_RPMHPD_H
#define SDM845_RPMHPD_H

#include "Sdm845Rsc.h"

#define SDM845_RPMHPD_CORNER_RETENTION 16u
#define SDM845_RPMHPD_CORNER_MIN_SVS   48u
#define SDM845_RPMHPD_CORNER_LOW_SVS   64u
#define SDM845_RPMHPD_CORNER_SVS      128u
#define SDM845_RPMHPD_CORNER_SVS_L1   192u
#define SDM845_RPMHPD_CORNER_NOM      256u
#define SDM845_RPMHPD_CORNER_NOM_L1   320u
#define SDM845_RPMHPD_CORNER_NOM_L2   336u
#define SDM845_RPMHPD_CORNER_TURBO    384u
#define SDM845_RPMHPD_CORNER_TURBO_L1 416u
#define SDM845_RPMHPD_CORNER_COUNT    10u

/* The cmd-db resource id of the CX rail.  Not the DT label: the tree labels it
 * `rpmhpd`, the vendor overlay calls the mailbox `apps_rsc`, and the firmware
 * calls the resource `cx.lvl`.  A different name resolves to a different
 * address, which would silently vote on the wrong rail. */
#define SDM845_RPMHPD_CX_RESOURCE_ID "cx.lvl"

typedef enum {
    Sdm845RpmpdSuccess = 0,
    Sdm845RpmpdArgument,
    Sdm845RpmpdUnknownCorner,
    Sdm845RpmpdNoAddress,
    Sdm845RpmpdRateTooHigh,
    Sdm845RpmpdTransport,
    Sdm845RpmpdStatusCount,
} Sdm845RpmpdStatus;

typedef struct {
    Sdm845RscConfig rsc;      /* the apps RSC's geometry and mailbox */
    uint32_t resource_address; /* cmd-db's address for "cx.lvl", measured at boot */
    uint32_t tcs_id;
    uint32_t current_corner;   /* 0 before the first vote, as Linux starts it */
} Sdm845Rpmpd;

typedef struct {
    uint32_t corner;
    uint32_t previous;
    int      increased;
    Sdm845RscResult rsc;
} Sdm845RpmpdVote;

void Sdm845RpmpdInit(Sdm845Rpmpd *pd, const Sdm845RscConfig *rsc, uint32_t resource_address);

int Sdm845RpmpdCornerKnown(uint32_t corner);

const char *Sdm845RpmpdCornerName(uint32_t corner);

const char *Sdm845RpmpdStatusName(Sdm845RpmpdStatus status);

/* The smallest mdp_opp_table row whose rate can carry `rate_hz`, clamped to the
 * top row's corner; a rate above 430 MHz is refused rather than rounded down. */
Sdm845RpmpdStatus Sdm845RpmpdCornerForRate(uint32_t rate_hz, uint32_t *corner);

Sdm845RpmpdStatus Sdm845RpmpdVoteCorner(Sdm845Rpmpd *pd, uint32_t corner, Sdm845RpmpdVote *vote);

Sdm845RpmpdStatus Sdm845RpmpdVoteForRate(Sdm845Rpmpd *pd, uint32_t rate_hz, Sdm845RpmpdVote *vote);

#endif /* SDM845_RPMHPD_H */