/*-
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * The command-DB-to-TCS chain: one clock rate becomes one RPMh command.
 */

#include "Sdm845CornerVote.h"

static const char *const kStatusNames[Sdm845CornerVoteStatusCount] = {
    "Success", "Argument", "CommandDb", "NoRail",
    "UnknownCorner", "RateTooHigh", "Transport",
};

static Sdm845CornerVoteStatus from_db(Sdm845CmdDbStatus status)
{
    return status == Sdm845CmdDbSuccess ? Sdm845CornerVoteSuccess
                                        : Sdm845CornerVoteCommandDb;
}

static Sdm845CornerVoteStatus from_voter(Sdm845RpmpdStatus status)
{
    switch (status) {
    case Sdm845RpmpdSuccess:
        return Sdm845CornerVoteSuccess;
    case Sdm845RpmpdArgument:
        return Sdm845CornerVoteArgument;
    case Sdm845RpmpdUnknownCorner:
        return Sdm845CornerVoteUnknownCorner;
    case Sdm845RpmpdNoAddress:
        /* The voter refuses zero, and Attach already refuses a zero address the
         * table stored, so this is the voter refusing one the caller passed. */
        return Sdm845CornerVoteNoRail;
    case Sdm845RpmpdRateTooHigh:
        return Sdm845CornerVoteRateTooHigh;
    case Sdm845RpmpdTransport:
        return Sdm845CornerVoteTransport;
    case Sdm845RpmpdStatusCount:
        break;
    }
    return Sdm845CornerVoteArgument;
}

static int io_readable(const Sdm845CmdDbIo *io)
{
    return io->read != 0;
}

Sdm845CornerVoteStatus Sdm845CornerVoteAttach(Sdm845CornerVote *vote,
                                              Sdm845CmdDbIo db_io,
                                              uint32_t db_base,
                                              uint32_t db_size,
                                              const Sdm845RscConfig *rsc)
{
    Sdm845CmdDbStatus db_status;
    Sdm845CmdDbEntry entry = {0};
    Sdm845CornerVoteStatus status;
    uint32_t address = 0u;

    if (vote == 0 || rsc == 0 || !io_readable(&db_io) || db_size == 0u) {
        return Sdm845CornerVoteArgument;
    }

    vote->db_status = Sdm845CmdDbArgument;
    vote->voter_status = Sdm845RpmpdArgument;
    vote->rail_address = 0u;

    /* Rebuild the voter from the caller's geometry every time, so a failed
     * attach cannot leave a previous address behind it. */
    Sdm845RpmpdInit(&vote->pd, rsc, 0u);

    db_status = Sdm845CmdDbAttach(&vote->db, db_io, db_base, db_size);
    vote->db_status = db_status;
    status = from_db(db_status);
    if (status != Sdm845CornerVoteSuccess) {
        return status;
    }

    db_status = Sdm845CmdDbLookup(&vote->db,
                                   SDM845_RPMHPD_CX_RESOURCE_ID,
                                   &entry);
    vote->db_status = db_status;
    if (db_status != Sdm845CmdDbSuccess) {
        /* The table read cleanly but the rail is not in it: that is a fact
         * about the rail, not about the table, so the caller learns NoRail
         * while `db_status` still names the precise reason. */
        return Sdm845CornerVoteNoRail;
    }
    address = entry.address;

    /* A table that stores zero for the rail is as useful as one that never
     * listed it: the voter would refuse the vote anyway, and refusing it here
     * says why. */
    if (address == 0u) {
        return Sdm845CornerVoteNoRail;
    }

    Sdm845RpmpdInit(&vote->pd, rsc, address);
    vote->rail_address = address;
    return Sdm845CornerVoteSuccess;
}

Sdm845CornerVoteStatus Sdm845CornerVoteRate(Sdm845CornerVote *vote,
                                            uint32_t rate_hz,
                                            Sdm845RpmpdVote *out)
{
    Sdm845RpmpdStatus voter_status;
    Sdm845CornerVoteStatus status;

    if (vote == 0 || out == 0) {
        return Sdm845CornerVoteArgument;
    }
    if (vote->rail_address == 0u) {
        return Sdm845CornerVoteNoRail;
    }

    voter_status = Sdm845RpmpdVoteForRate(&vote->pd, rate_hz, out);
    vote->voter_status = voter_status;
    status = from_voter(voter_status);
    return status;
}

Sdm845CornerVoteStatus Sdm845CornerVoteCorner(Sdm845CornerVote *vote,
                                              uint32_t corner,
                                              Sdm845RpmpdVote *out)
{
    Sdm845RpmpdStatus voter_status;
    Sdm845CornerVoteStatus status;

    if (vote == 0 || out == 0) {
        return Sdm845CornerVoteArgument;
    }
    if (vote->rail_address == 0u) {
        return Sdm845CornerVoteNoRail;
    }

    voter_status = Sdm845RpmpdVoteCorner(&vote->pd, corner, out);
    vote->voter_status = voter_status;
    status = from_voter(voter_status);
    return status;
}

const char *Sdm845CornerVoteStatusName(Sdm845CornerVoteStatus status)
{
    if (status < 0 || status >= Sdm845CornerVoteStatusCount) {
        return "?";
    }
    return kStatusNames[status];
}