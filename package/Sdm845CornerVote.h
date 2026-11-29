/*-
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * The chain, end to end: a clock rate in, one TCS command out.
 *
 * Three modules were written one round apart and each was tested against a fake
 * of the thing before it: `Sdm845CmdDb.c` walks the firmware table that holds
 * command addresses, `Sdm845Rpmpd.c` turns a CX corner into one TCS command, and
 * `Sdm845Rsc.c` writes that command into an active TCS. None of them had a
 * caller that spanned the whole path, so the wall between "road built" and "road
 * used" was a caller, not a wire. This file is that caller.
 *
 * What it does, in order:
 *
 *   1. attaches to the command DB window the payload received (`base`, `size`,
 *      one byte-read callback) and looks up `SDM845_RPMHPD_CX_RESOURCE_ID`
 *      ("cx.lvl" -- see the note in `Sdm845Rpmpd.h` for why not "cx"). The
 *      address it returns is the number `drivers/pmdomain/qcom/rpmhpd.c` reads
 *      as `pd->addr = cmd_db_read_addr(pd->res_name)`; this file never spells
 *      it;
 *   2. hands the address it found to `Sdm845RpmpdInit()` together with the RSC
 *      geometry, so the voter's `NoAddress` refusal can only fire on a table
 *      that stored a zero;
 *   3. votes: `Sdm845CornerVoteRate()` for a clock rate (the four MDP rows of
 *      `mdp_opp_table`), or `Sdm845CornerVoteCorner()` when the caller already
 *      knows the corner.
 *
 * The status vocabulary keeps the three layers apart on purpose. `CommandDb`
 * means the table refused (bad magic, a window too small, a walk that ran off
 * the end) and nothing was written. `NoRail` means the table was readable but had
 * no `"cx.lvl"` entry, or stored zero for it. `Transport` means the command was
 * built and the bus refused it. A caller that logs a corner vote can tell which
 * of the three it got, and only the last one implies a half-written TCS.
 *
 * The one thing this file deliberately does not do is retry. `Attach` runs once
 * per boot: cmd-db is firmware data and does not change, so a failure there is a
 * fact about the payload's window, not a transient. A failed vote can be retried
 * by the caller, which is why `Vote` keeps `current_corner` in the voter rather
 * than in a local.
 */

#ifndef SDM845_CORNER_VOTE_H
#define SDM845_CORNER_VOTE_H

#include "Sdm845CmdDb.h"
#include "Sdm845Rpmpd.h"

typedef enum {
    Sdm845CornerVoteSuccess = 0,
    Sdm845CornerVoteArgument,
    Sdm845CornerVoteCommandDb,   /* the table refused; nothing was written */
    Sdm845CornerVoteNoRail,      /* no "cx.lvl", or a zero address for it */
    Sdm845CornerVoteUnknownCorner,
    Sdm845CornerVoteRateTooHigh,
    Sdm845CornerVoteTransport,   /* the command was built; the bus refused it */
    Sdm845CornerVoteStatusCount
} Sdm845CornerVoteStatus;

typedef struct {
    Sdm845CmdDb  db;
    Sdm845Rpmpd  pd;
    uint32_t     rail_address;   /* what the table said for "cx.lvl" */
    Sdm845CmdDbStatus db_status; /* the last refusal from the table, for logs */
    Sdm845RpmpdStatus voter_status;
} Sdm845CornerVote;

/* Attach to the firmware table and resolve the CX rail's address.  The RSC
 * geometry is copied, not referenced: the caller may build it on the stack. */
Sdm845CornerVoteStatus Sdm845CornerVoteAttach(Sdm845CornerVote *vote,
                                              Sdm845CmdDbIo db_io,
                                              uint32_t db_base,
                                              uint32_t db_size,
                                              const Sdm845RscConfig *rsc);

Sdm845CornerVoteStatus Sdm845CornerVoteRate(Sdm845CornerVote *vote,
                                            uint32_t rate_hz,
                                            Sdm845RpmpdVote *out);

Sdm845CornerVoteStatus Sdm845CornerVoteCorner(Sdm845CornerVote *vote,
                                              uint32_t corner,
                                              Sdm845RpmpdVote *out);

const char *Sdm845CornerVoteStatusName(Sdm845CornerVoteStatus status);

#endif /* SDM845_CORNER_VOTE_H */