/*-
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * One vote, one TCS command.  See Sdm845Rpmpd.h for the three measured facts and
 * the omissions this implementation takes on purpose.
 */

#include "Sdm845Rpmpd.h"

typedef struct {
    uint32_t corner;
    const char *name;
} Sdm845RpmpdCorner;

static const Sdm845RpmpdCorner kCorners[SDM845_RPMHPD_CORNER_COUNT] = {
    { SDM845_RPMHPD_CORNER_RETENTION, "retention" },
    { SDM845_RPMHPD_CORNER_MIN_SVS, "min_svs" },
    { SDM845_RPMHPD_CORNER_LOW_SVS, "low_svs" },
    { SDM845_RPMHPD_CORNER_SVS, "svs" },
    { SDM845_RPMHPD_CORNER_SVS_L1, "svs_l1" },
    { SDM845_RPMHPD_CORNER_NOM, "nom" },
    { SDM845_RPMHPD_CORNER_NOM_L1, "nom_l1" },
    { SDM845_RPMHPD_CORNER_NOM_L2, "nom_l2" },
    { SDM845_RPMHPD_CORNER_TURBO, "turbo" },
    { SDM845_RPMHPD_CORNER_TURBO_L1, "turbo_l1" },
};

/* The four rows of the SoC tree's mdp_opp_table, in its order: the rate the MDP
 * clock runs at and the CX corner the same node's required-opps names. */
typedef struct {
    uint32_t rate_hz;
    uint32_t corner;
} Sdm845RpmpdRate;

static const Sdm845RpmpdRate kMdpRates[4] = {
    { 19200000u, SDM845_RPMHPD_CORNER_MIN_SVS },
    { 171428571u, SDM845_RPMHPD_CORNER_LOW_SVS },
    { 344000000u, SDM845_RPMHPD_CORNER_SVS_L1 },
    { 430000000u, SDM845_RPMHPD_CORNER_NOM },
};

static const char *kStatusNames[Sdm845RpmpdStatusCount] = {
    "success",
    "argument",
    "unknown corner",
    "no address",
    "rate too high",
    "transport",
};

static int corner_index(uint32_t corner)
{
    uint32_t index;

    for (index = 0u; index < SDM845_RPMHPD_CORNER_COUNT; index++) {
        if (kCorners[index].corner == corner) {
            return (int)index;
        }
    }

    return -1;
}

void
Sdm845RpmpdInit(Sdm845Rpmpd *pd, const Sdm845RscConfig *rsc, uint32_t resource_address)
{
    if (pd == 0) {
        return;
    }

    if (rsc != 0) {
        pd->rsc = *rsc;
    } else {
        Sdm845RscIo io = { 0 };

        /* No mailbox yet: the geometry defaults and every write will refuse. */
        Sdm845RscDefaultConfig(&pd->rsc, io);
    }

    pd->resource_address = resource_address;
    pd->tcs_id = SDM845_RSC_ACTIVE_TCS;
    pd->current_corner = 0u;
}

int
Sdm845RpmpdCornerKnown(uint32_t corner)
{
    return corner_index(corner) >= 0 ? 1 : 0;
}

const char *
Sdm845RpmpdCornerName(uint32_t corner)
{
    int index = corner_index(corner);

    return index >= 0 ? kCorners[index].name : 0;
}

const char *
Sdm845RpmpdStatusName(Sdm845RpmpdStatus status)
{
    if ((unsigned)status < (unsigned)Sdm845RpmpdStatusCount) {
        return kStatusNames[status];
    }

    return "unknown";
}

Sdm845RpmpdStatus
Sdm845RpmpdCornerForRate(uint32_t rate_hz, uint32_t *corner)
{
    uint32_t index;

    if (corner == 0) {
        return Sdm845RpmpdArgument;
    }

    if (rate_hz > kMdpRates[3].rate_hz) {
        return Sdm845RpmpdRateTooHigh;
    }

    for (index = 0u; index < 4u; index++) {
        if (rate_hz <= kMdpRates[index].rate_hz) {
            *corner = kMdpRates[index].corner;
            return Sdm845RpmpdSuccess;
        }
    }

    *corner = kMdpRates[3].corner;
    return Sdm845RpmpdSuccess;
}

Sdm845RpmpdStatus
Sdm845RpmpdVoteCorner(Sdm845Rpmpd *pd, uint32_t corner, Sdm845RpmpdVote *vote)
{
    Sdm845RscCommand command;
    Sdm845RscStatus status;
    int sync;
    int index;

    if (pd == 0 || vote == 0) {
        return Sdm845RpmpdArgument;
    }

    index = corner_index(corner);
    if (index < 0) {
        return Sdm845RpmpdUnknownCorner;
    }

    if (pd->resource_address == 0u) {
        return Sdm845RpmpdNoAddress;
    }

    if (pd->resource_address > SDM845_RSC_RESOURCE_ADDR_MAX) {
        return Sdm845RpmpdArgument;
    }

    /* rpmhpd_send_corner(): the corner is the data, and only an increase waits. */
    sync = corner > pd->current_corner ? 1 : 0;

    command.address = pd->resource_address;
    command.data = corner;
    command.wait = sync;

    status = Sdm845RscWrite(&pd->rsc, pd->tcs_id, &command, 1u, sync, &vote->rsc);

    vote->corner = corner;
    vote->previous = pd->current_corner;
    vote->increased = sync;

    if (status != Sdm845RscSuccess) {
        return Sdm845RpmpdTransport;
    }

    pd->current_corner = corner;
    return Sdm845RpmpdSuccess;
}

Sdm845RpmpdStatus
Sdm845RpmpdVoteForRate(Sdm845Rpmpd *pd, uint32_t rate_hz, Sdm845RpmpdVote *vote)
{
    uint32_t corner = 0u;
    Sdm845RpmpdStatus status;

    status = Sdm845RpmpdCornerForRate(rate_hz, &corner);
    if (status != Sdm845RpmpdSuccess) {
        return status;
    }

    if (vote != 0) {
        vote->previous = pd != 0 ? pd->current_corner : 0u;
    }

    return Sdm845RpmpdVoteCorner(pd, corner, vote);
}