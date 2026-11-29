/*
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Sdm845DisplayBringUp.c - the four display stages in the order the panel needs them.
 */
#include "Sdm845DisplayBringUp.h"

#include <string.h>

static const char *const kStageNames[] = {
    "dispcc",
    "link",
    "panel",
    "commands",
    "complete",
};

static Sdm845DisplayStatus finish(Sdm845DisplayResult *result, Sdm845DisplayStatus status)
{
    result->status = status;
    return status;
}

static int io_complete(const Sdm845GccIo *io)
{
    return io && io->read32 && io->write32 && io->barrier && io->wait_us;
}

/* Everything the boot path needs, checked before the first register is touched. */
static int plan_complete(const Sdm845DisplayPlan *plan)
{
    if (!plan->dispcc || !io_complete(plan->dispcc->gcc) || !io_complete(plan->dispcc->dispcc)) {
        return 0;
    }
    if (!plan->link || !io_complete(plan->link->phy) || !plan->mode) {
        return 0;
    }
    if (!plan->panel || !plan->panel->gpio_write || !plan->panel->gpio_read ||
        !plan->panel->delay_ms || !plan->panel->rail || !plan->panel_config) {
        return 0;
    }
    if (!io_complete(plan->dsi)) {
        return 0;
    }
    if (!plan->dma_buffer || plan->dma_capacity < SDM845_DSI_PANEL_DMA_MAX) {
        return 0;
    }
    return plan->command_buffer && plan->command_capacity != 0u;
}

/* One blob end to end: parse into the caller's scratch, then send the list with its settle times. */
static Sdm845DsiPanelStatus send_list(const Sdm845DisplayPlan *plan, const uint8_t *blob, size_t bytes,
                                      Sdm845DsiPanelParse *parse, Sdm845DsiPanelResult *result)
{
    Sdm845DsiPanelStatus status = Sdm845DsiPanelParseCommands(blob, bytes, plan->command_buffer,
                                                              plan->command_capacity, parse);
    if (status != Sdm845DsiPanelSuccess) {
        return status;
    }
    if (parse->commands == 0u) {
        return Sdm845DsiPanelSuccess;
    }
    return Sdm845DsiPanelSendCommands(plan->dsi, plan->dma_buffer, plan->dma_capacity,
                                      plan->dma_address, plan->command_buffer, parse->commands, result);
}

Sdm845DisplayStatus Sdm845DisplayBringUp(const Sdm845DisplayPlan *plan, Sdm845DisplayResult *result)
{
    Sdm845DsiPanelStatus status;

    if (!result) {
        return Sdm845DisplayArgument;
    }
    memset(result, 0, sizeof(*result));
    result->stage = Sdm845DisplayStageCount;
    if (!plan || !plan_complete(plan) || !plan->on_commands || plan->on_bytes == 0u) {
        return finish(result, Sdm845DisplayArgument);
    }

    /* 1. The clock tree: the GCC parents, the MDP source at 200 MHz and the DISPCC branches. */
    result->dispcc_status = Sdm845DispccEnableDisplay(plan->dispcc, &result->dispcc);
    if (result->dispcc_status != Sdm845DispccSuccess) {
        result->stage = Sdm845DisplayStageDispcc;
        return finish(result, Sdm845DisplayDispccError);
    }
    result->completed |= 1u << Sdm845DisplayStageDispcc;

    /* 2. The PHY and the PLL.  EnablePhy has to run before StartPll; Sdm845DsiLinkEnable is that
     * pair in the one order the hardware accepts, then reads the global clock back. */
    result->link_status = Sdm845DsiLinkEnable(plan->link, plan->mode, &result->link);
    if (result->link_status != Sdm845DsiLinkSuccess) {
        result->stage = Sdm845DisplayStageLink;
        return finish(result, Sdm845DisplayLinkError);
    }
    result->completed |= 1u << Sdm845DisplayStageLink;

    /* 3. Rail, VCI, POC and the reset pulse.  The panel may only come out of reset once the bit
     * clock is running, which is why this follows the link rather than preceding it. */
    result->panel_status = Sdm845PanelPowerOn(plan->panel, plan->panel_config, &result->panel);
    if (result->panel_status != Sdm845PanelPowerSuccess) {
        result->stage = Sdm845DisplayStagePanel;
        return finish(result, Sdm845DisplayPanelError);
    }
    result->completed |= 1u << Sdm845DisplayStagePanel;

    /* 4. The on list, with each entry's settle time. */
    status = send_list(plan, plan->on_commands, plan->on_bytes, &result->on_parse, &result->commands);
    result->command_status = status;
    if (status != Sdm845DsiPanelSuccess) {
        result->stage = Sdm845DisplayStageCommands;
        return finish(result, Sdm845DisplayCommandError);
    }
    result->completed |= 1u << Sdm845DisplayStageCommands;
    return finish(result, Sdm845DisplaySuccess);
}

Sdm845DisplayStatus Sdm845DisplayShutDown(const Sdm845DisplayPlan *plan, Sdm845DisplayResult *result)
{
    Sdm845DsiPanelStatus status;

    if (!result) {
        return Sdm845DisplayArgument;
    }
    memset(result, 0, sizeof(*result));
    result->stage = Sdm845DisplayStageCount;
    if (!plan || !plan_complete(plan) || !plan->off_commands || plan->off_bytes == 0u) {
        return finish(result, Sdm845DisplayArgument);
    }

    /* 1. The off list first: display off, then sleep in, each with its settle time. */
    status = send_list(plan, plan->off_commands, plan->off_bytes, &result->off_parse, &result->commands);
    result->command_status = status;
    if (status != Sdm845DsiPanelSuccess) {
        result->stage = Sdm845DisplayStageCommands;
        return finish(result, Sdm845DisplayCommandError);
    }
    result->completed |= 1u << Sdm845DisplayStageCommands;

    /* 2. The panel down: reset asserted, POC and VCI low, rail off. */
    result->panel_status = Sdm845PanelPowerOff(plan->panel, plan->panel_config, &result->panel);
    if (result->panel_status != Sdm845PanelPowerSuccess) {
        result->stage = Sdm845DisplayStagePanel;
        return finish(result, Sdm845DisplayPanelError);
    }
    result->completed |= 1u << Sdm845DisplayStagePanel;

    /* 3. The link down: global clock off, PLL stop, resync FIFO off, bias off, lanes powered down. */
    result->link_status = Sdm845DsiLinkDisable(plan->link, &result->link);
    if (result->link_status != Sdm845DsiLinkSuccess) {
        result->stage = Sdm845DisplayStageLink;
        return finish(result, Sdm845DisplayLinkError);
    }
    result->completed |= 1u << Sdm845DisplayStageLink;
    return finish(result, Sdm845DisplaySuccess);
}

const char *Sdm845DisplayStageName(Sdm845DisplayStage stage)
{
    if ((unsigned)stage > (unsigned)Sdm845DisplayStageCount) {
        stage = Sdm845DisplayStageCount;
    }
    return kStageNames[stage];
}