/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Knobs and observations of the host-only HFI peer in test_sdm845gmu_hfi.c.
 *
 * The peer stands in for a running GMU firmware: it acknowledges every published command after a configurable number of
 * empty polls, so the caller's startup sequencing (Sdm845GmuColdStart's performance table, bandwidth table, core start
 * and start messages, then SetFreq and PowerGx's vote) can be exercised on the build host. It is NOT a model of the wire
 * format, the queues or the packet headers: kits/AdrenoFirmware/test_hfi.c and test_startup.c are the authority on those,
 * and this file is part of no shipping build tree.
 *
 * TestHfiReset restores every knob and clears the observations; the test calls it once per scenario. */
#ifndef TEST_SDM845GMU_HFI_H
#define TEST_SDM845GMU_HFI_H

#include <stddef.h>
#include <stdint.h>

void TestHfiReset(void);

/* Empty polls before the acknowledgement (default 1). */
extern unsigned TestHfiAckPolls;
/* Nonzero: the acknowledgement carries this firmware error instead of succeeding. */
extern unsigned TestHfiFirmwareError;
/* Nonzero: AdrenoHfiSend refuses with AdrenoHfiNoSpace before recording anything. */
extern unsigned TestHfiRefuseSend;
/* Nonzero: the peer never answers, so every poll returns Empty. */
extern unsigned TestHfiSilent;
/* Called once after the acknowledgement that brings the answer count to this number (0 disables).
 * The test uses it to raise the CM3 fault on a real register read, which ColdStart's health callback observes at the
 * next stage boundary. */
extern unsigned TestHfiFaultAfterAcks;
extern void (*TestHfiAckHook)(unsigned acknowledgements);

/* Observations: the commands the peer saw, in order. */
extern unsigned TestHfiAnswers;             /* acknowledgements the peer produced */
extern unsigned TestHfiSends;               /* successful AdrenoHfiSend calls */
extern unsigned TestHfiPollReads;           /* every AdrenoHfiPoll call, including the empty ones */
extern unsigned TestHfiExchanges;           /* successful AdrenoHfiExchange calls */
extern unsigned TestHfiIdCount;             /* recorded ids, capped at 32 */
extern unsigned TestHfiIds[32];
extern size_t TestHfiWords[32];
extern uint32_t TestHfiPayload[32][160];

#endif