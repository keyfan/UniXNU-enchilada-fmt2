/*
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * The display bring-up as one call.
 *
 * Four modules each own one piece of the panel path and each has its own host test: Sdm845Dispcc.c
 * lights the MDP and DSI clocks, Sdm845DsiLink.c programs the 10 nm PHY and PLL, Sdm845PanelPower.c
 * sequences the rail, the two enable pins and the reset pulse, and Sdm845DsiPanel.c ships the on and
 * off command lists through the controller.  A kext that called them one at a time would have to
 * restate the order, and the order is the part that is easy to get wrong:
 *
 *   corner   the voltage the clock tree is allowed to run at.  It comes first, before the first
 *            display clock gate, because a clock gate wants a live CX rail under it and the GUI
 *            never sees the transaction; the stage is numbered last so that the four panel stages
 *            keep the bit positions a caller's log already knows;
 *   dispcc   the pixel, byte and MDP clocks have to exist before the PHY is enabled, because the
 *            PHY's refgen and the byte clock mux are clocked from them;
 *   link     the PHY has to be enabled before the PLL starts, because dsi_10nm_set_usecase writes
 *            CMN_CLK_CFG1 whole-register and clears the global-clock bit the PLL step sets;
 *   panel    the panel may only be released once its bit clock is running, or the first command
 *            goes into a display that is not listening;
 *   commands the command list needs a running link and a released panel; the list settles it.
 *
 * So this module is the board's entry point, in the same shape as Sdm845GpuProbe: a plan of prepared
 * callbacks, a result that carries every stage's own result even when a later one fails, and a
 * status that names the stage at fault.  Nothing here decides a register value or a delay; those
 * live in the modules.
 */
#ifndef SDM845_DISPLAY_BRINGUP_H
#define SDM845_DISPLAY_BRINGUP_H

#include "Sdm845CornerVote.h"
#include "Sdm845Dispcc.h"
#include "Sdm845DsiLink.h"
#include "Sdm845DsiPanel.h"
#include "Sdm845PanelPower.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    Sdm845DisplayStageDispcc = 0,
    Sdm845DisplayStageLink,
    Sdm845DisplayStagePanel,
    Sdm845DisplayStageCommands,
    Sdm845DisplayStageCorner,
    Sdm845DisplayStageCount
} Sdm845DisplayStage;

typedef enum {
    Sdm845DisplaySuccess = 0,
    Sdm845DisplayArgument,
    Sdm845DisplayDispccError,
    Sdm845DisplayLinkError,
    Sdm845DisplayPanelError,
    Sdm845DisplayCommandError,
    Sdm845DisplayCornerError
} Sdm845DisplayStatus;

typedef struct {
    /* Sdm845DispccIo: the GCC window for the parents and the DISPCC window for the branches. */
    const Sdm845DispccIo *dispcc;
    /* The DSI PHY's 0x7c0 window and the mode the panel asks for. */
    const Sdm845DsiLinkIo *link;
    const Sdm845DsiLinkMode *mode;
    /* The three pins and the rail. */
    const Sdm845PanelPowerIo *panel;
    const Sdm845PanelPowerConfig *panel_config;
    /* The controller window and the DMA bounce buffer the transport writes through. */
    const Sdm845GccIo *dsi;
    uint8_t *dma_buffer;
    size_t dma_capacity;
    uint32_t dma_address;
    /* The two command blobs, as the board device tree carries them, and the scratch the parsed list
     * is walked into.  Twelve entries cover the eleven-command on list with one to spare. */
    const uint8_t *on_commands;
    size_t on_bytes;
    const uint8_t *off_commands;
    size_t off_bytes;
    Sdm845DsiPanelCommand *command_buffer;
    unsigned command_capacity;
    /* The corner vote, which is optional: with corner NULL the four stages run exactly as before.
     * The rate is the MDP's own clock, not the pixel clock, because upstream's mdp_opp_table is what
     * names a corner, and a rate is rounded up to the next row of that table - 200 MHz lands on the
     * 344 MHz row, whose corner is SVS_L1.  The board therefore passes the rate it programmed and
     * lets the voter pick the corner, instead of pasting a corner number here. */
    Sdm845CornerVote *corner;
    uint32_t mdp_rate_hz;
} Sdm845DisplayPlan;

typedef struct {
    Sdm845DisplayStatus status;
    Sdm845DisplayStage stage; /* the stage at fault, or StageCount when every stage ran */
    unsigned completed;       /* one bit per Sdm845DisplayStage that finished */
    Sdm845DispccResult dispcc;
    Sdm845DsiLinkResult link;
    Sdm845PanelPowerResult panel;
    Sdm845DsiPanelResult commands;
    Sdm845DsiPanelParse on_parse;
    Sdm845DsiPanelParse off_parse;
    Sdm845DispccStatus dispcc_status;
    Sdm845DsiLinkStatus link_status;
    Sdm845PanelPowerStatus panel_status;
    Sdm845DsiPanelStatus command_status;
    Sdm845CornerVoteStatus corner_status;
    Sdm845RpmpdVote corner_vote;
    int corner_voted;
} Sdm845DisplayResult;

/* The stages in the order above.  Every pointer except the off blob and the corner vote is required:
 * this is the boot path, not a diagnostic, so a plan with a piece missing is refused before the first
 * register is touched.  A failure stops the chain and copies the failing stage's own result across, so
 * the caller can log what did run.  When the plan carries a corner vote, a non-zero rate is required
 * with it: a vote with no rate is a plan error, not a silent skip. */
Sdm845DisplayStatus Sdm845DisplayBringUp(const Sdm845DisplayPlan *plan, Sdm845DisplayResult *result);

/* The reverse for a re-program or a shutdown: the off list, then the panel down, then the link.  The
 * DISPCC stage has no counterpart here on purpose - the board has no display-clock teardown, and
 * turning the pixel clock off under a lit panel is not something to invent an order for. */
Sdm845DisplayStatus Sdm845DisplayShutDown(const Sdm845DisplayPlan *plan, Sdm845DisplayResult *result);

const char *Sdm845DisplayStageName(Sdm845DisplayStage stage);

#ifdef __cplusplus
}
#endif
#endif