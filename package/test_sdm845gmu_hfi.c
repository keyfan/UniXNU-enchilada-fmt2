/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only double for the kit's modern HFI transport, used by test_sdm845gmu.c and by nothing else.
 *
 * kits/AdrenoFirmware/AdrenoHfi.c refuses to compile off little-endian AArch64 because its acquire/publish/complete
 * barriers are real `dmb oshld`/`dsb oshst`/`dmb osh` instructions. Sdm845Gmu.c calls only AdrenoHfiInitializeStopped
 * before the queues are ready, but Sdm845GmuColdStart's startup sequence, Sdm845GmuSetFreq and Sdm845GmuPowerGx all
 * publish commands and wait for answers. This file supplies those entry points:
 *   - InitializeStopped writes the same initialise-stopped image AdrenoHfi.c writes: one six-word header (0, 120, 6, 12,
 *     2, 2) and two 12-word queue descriptors at word 6 + 12q holding read = write = 0 -- the command queue at
 *     +0x1000 with type 0xa00 and the response queue at +0x2000 with type 0xa04 on a legacy (a630) GMU.
 *   - Send records the command and publishes a wire header; the peer acknowledges it after TestHfiAckPolls empty polls,
 *     or never (TestHfiSilent), or with a firmware error (TestHfiFirmwareError), or refuses it (TestHfiRefuseSend).
 *   - Poll answers the pending command, and Exchange runs the send/poll/wait loop with the same poisoning the real
 *     transport does on a wait failure or a timeout.
 *
 * The peer is a sequencing model, not a wire model: it does not own the shared image, the queues or the packet headers,
 * so kits/AdrenoFirmware/test_hfi.c and test_startup.c remain the authority on those. This file is part of no build tree
 * that ships. */
#include "AdrenoHfi.h"
#include "test_sdm845gmu_hfi.h"

#include <string.h>

#define HFI_WORDS 1024u
#define HFI_PEERS 4
#define HFI_MAX_PAYLOAD 159u

unsigned TestHfiAckPolls = 1;
unsigned TestHfiFirmwareError;
unsigned TestHfiRefuseSend;
unsigned TestHfiSilent;
unsigned TestHfiFaultAfterAcks;
void (*TestHfiAckHook)(unsigned acknowledgements);

unsigned TestHfiAnswers, TestHfiSends, TestHfiPollReads, TestHfiExchanges;
unsigned TestHfiIdCount;
unsigned TestHfiIds[32];
size_t TestHfiWords[32];
uint32_t TestHfiPayload[32][160];

typedef struct {
    AdrenoHfi *h;            /* NULL: free */
    unsigned pending, id, empty_polls;
    size_t words;
    uint32_t payload[160];
} Peer;

static Peer peers[HFI_PEERS];

static Peer *peer_of(AdrenoHfi *h, int create)
{
    for (unsigned i = 0; i < HFI_PEERS; ++i) if (peers[i].h == h) return &peers[i];
    if (!create) return NULL;
    for (unsigned i = 0; i < HFI_PEERS; ++i) if (!peers[i].h) {
        memset(&peers[i], 0, sizeof peers[i]);
        peers[i].h = h;
        return &peers[i];
    }
    return NULL;
}

void TestHfiReset(void)
{
    memset(peers, 0, sizeof peers);
    TestHfiAckPolls = 1;
    TestHfiFirmwareError = 0;
    TestHfiRefuseSend = 0;
    TestHfiSilent = 0;
    TestHfiFaultAfterAcks = 0;
    TestHfiAckHook = NULL;
    TestHfiAnswers = TestHfiSends = TestHfiPollReads = TestHfiExchanges = 0;
    TestHfiIdCount = 0;
}

AdrenoHfiStatus AdrenoHfiInitializeStopped(AdrenoHfi *h, volatile uint32_t *shared, size_t bytes, uint64_t iova,
                                           unsigned legacy, void *cookie, int (*notify)(void *))
{
    if (!h || !shared || !notify || bytes != 16384 || ((uintptr_t)shared & 4095) || !iova || (iova & 4095) ||
        iova > UINT32_MAX - 16383)
        return AdrenoHfiInvalid;
    for (unsigned i = 0; i < 4096; ++i) shared[i] = 0;
    shared[1] = 120; shared[2] = 6; shared[3] = 12; shared[4] = 2; shared[5] = 2;
    for (unsigned q = 0; q < 2; ++q) {
        volatile uint32_t *v = shared + 6 + 12 * q;
        v[0] = 1; v[1] = (uint32_t)iova + (q + 1) * 4096;
        v[2] = (10u << 8) | (q ? (legacy ? 4u : 1u) : 0u); v[3] = HFI_WORDS;
        v[6] = 1; v[7] = 1; v[8] = 1;
    }
    *h = (AdrenoHfi){shared, (uint32_t)iova, 0, 0, 0, legacy ? 1u : 0u, cookie, notify, 0, 0, 0, 0};
    Peer *peer = peer_of(h, 1);
    if (peer) { peer->pending = 0; peer->empty_polls = 0; peer->words = 0; }
    return AdrenoHfiSuccess;
}

AdrenoHfiStatus AdrenoHfiSend(AdrenoHfi *h, unsigned id, const uint32_t *payload, size_t payload_words,
                              uint32_t *wire_header)
{
    if (!h || !payload || payload_words > HFI_MAX_PAYLOAD || !wire_header) return AdrenoHfiInvalid;
    if (h->poisoned) return AdrenoHfiPoisoned;
    if (TestHfiRefuseSend) return AdrenoHfiNoSpace;
    Peer *peer = peer_of(h, 1);
    if (!peer) return AdrenoHfiNoSpace;
    if (peer->pending) return AdrenoHfiBusy;
    peer->pending = 1; peer->id = id; peer->words = payload_words; peer->empty_polls = TestHfiAckPolls;
    memcpy(peer->payload, payload, payload_words * sizeof *payload);
    *wire_header = 1;
    ++TestHfiSends;
    if (TestHfiIdCount < 32) {
        TestHfiIds[TestHfiIdCount] = id;
        TestHfiWords[TestHfiIdCount] = payload_words;
        memcpy(TestHfiPayload[TestHfiIdCount], payload, payload_words * sizeof *payload);
        ++TestHfiIdCount;
    }
    return AdrenoHfiSuccess;
}

AdrenoHfiStatus AdrenoHfiPoll(AdrenoHfi *h, uint32_t *payload, size_t capacity, size_t *payload_words,
                              uint32_t *firmware_error)
{
    if (!h || !payload || !payload_words || !firmware_error || capacity < 16) return AdrenoHfiInvalid;
    ++TestHfiPollReads;
    if (h->poisoned) return AdrenoHfiPoisoned;
    Peer *peer = peer_of(h, 0);
    if (!peer || !peer->pending) return AdrenoHfiEmpty;
    if (TestHfiSilent) return AdrenoHfiEmpty;
    if (peer->empty_polls) { --peer->empty_polls; return AdrenoHfiEmpty; }
    peer->pending = 0;
    ++TestHfiAnswers;
    if (TestHfiAckHook && TestHfiFaultAfterAcks && TestHfiAnswers == TestHfiFaultAfterAcks)
        TestHfiAckHook(TestHfiAnswers);
    if (TestHfiFirmwareError) { *firmware_error = TestHfiFirmwareError; return AdrenoHfiFirmwareError; }
    payload[0] = 0;
    *payload_words = 1;
    *firmware_error = 0;
    return AdrenoHfiSuccess;
}

AdrenoHfiStatus AdrenoHfiExchange(AdrenoHfi *h, unsigned id, const uint32_t *payload, size_t payload_words,
                                  unsigned poll_budget, int (*wait_once)(void *), uint32_t *output,
                                  size_t capacity, size_t *returned_words, uint32_t *firmware_error)
{
    if (!h || !payload || !payload_words || !wait_once || !output || !returned_words || !firmware_error ||
        capacity < 16 || !poll_budget)
        return AdrenoHfiInvalid;
    if (h->poisoned) return AdrenoHfiPoisoned;
    uint32_t header = 0;
    AdrenoHfiStatus status = AdrenoHfiSend(h, id, payload, payload_words, &header);
    if (status != AdrenoHfiSuccess) return status;
    size_t words = 0;
    for (unsigned i = 0; i < poll_budget; ++i) {
        status = AdrenoHfiPoll(h, output, capacity, &words, firmware_error);
        if (status == AdrenoHfiSuccess) {
            *returned_words = words;
            ++TestHfiExchanges;
            return AdrenoHfiSuccess;
        }
        if (status != AdrenoHfiEmpty) return status;
        if (i + 1 < poll_budget && wait_once(h->cookie)) { h->poisoned = 1; return AdrenoHfiWaitError; }
    }
    h->poisoned = 1;
    return AdrenoHfiTimeout;
}