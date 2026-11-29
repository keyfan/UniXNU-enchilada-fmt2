/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only double for the kit's modern HFI transport, used by test_sdm845gmu.c and by nothing else.
 *
 * kits/AdrenoFirmware/AdrenoHfi.c refuses to compile off little-endian AArch64 because its acquire/publish/complete
 * barriers are real `dmb oshld`/`dsb oshst`/`dmb osh` instructions. Sdm845Gmu.c calls only AdrenoHfiInitializeStopped
 * before the queues are ready, so the register-sequence host test cannot link the real object but still has to compile
 * the caller unchanged. This file supplies the transport's entry points:
 *   - InitializeStopped writes the same initialise-stopped image AdrenoHfi.c writes: one six-word header (0, 168, 6, 12,
 *     3, 3) and three 12-word queue descriptors at word 6 + 12q holding read = write = 0.
 *   - Send, Poll and Exchange refuse with AdrenoHfiInvalid. The test never sends an HFI message: the kit's own
 *     test_hfi.c is the authority on the transport, and this file is not part of any build tree that ships. */
#include "AdrenoHfi.h"

#define HFI_WORDS 1024u

AdrenoHfiStatus AdrenoHfiInitializeStopped(AdrenoHfi *h, volatile uint32_t *shared, size_t bytes, uint64_t iova,
                                           void *cookie, int (*notify)(void *))
{
    if (!h || !shared || !notify || bytes != 16384 || ((uintptr_t)shared & 4095) || !iova || (iova & 4095) ||
        iova > UINT32_MAX - 16383)
        return AdrenoHfiInvalid;
    for (unsigned i = 0; i < 4096; ++i) shared[i] = 0;
    shared[1] = 168; shared[2] = 6; shared[3] = 12; shared[4] = 3; shared[5] = 3;
    for (unsigned q = 0; q < 3; ++q) {
        volatile uint32_t *v = shared + 6 + 12 * q;
        v[0] = 1; v[1] = (uint32_t)iova + (q + 1) * 4096; v[2] = 0xa00u | q; v[3] = HFI_WORDS;
        v[6] = 1; v[7] = 1; v[8] = 1;
    }
    *h = (AdrenoHfi){shared, (uint32_t)iova, 0, 0, 0, cookie, notify, 0, 0, 0, 0};
    return AdrenoHfiSuccess;
}

AdrenoHfiStatus AdrenoHfiSend(AdrenoHfi *h, unsigned id, const uint32_t *payload, size_t payload_words,
                              uint32_t *wire_header)
{
    (void)h; (void)id; (void)payload; (void)payload_words; (void)wire_header;
    return AdrenoHfiInvalid;
}

AdrenoHfiStatus AdrenoHfiPoll(AdrenoHfi *h, uint32_t *payload, size_t capacity, size_t *payload_words,
                              uint32_t *firmware_error)
{
    (void)h; (void)payload; (void)capacity; (void)payload_words; (void)firmware_error;
    return AdrenoHfiInvalid;
}

AdrenoHfiStatus AdrenoHfiExchange(AdrenoHfi *h, unsigned id, const uint32_t *payload, size_t payload_words,
                                  unsigned poll_budget, int (*wait_once)(void *), uint32_t *output,
                                  size_t capacity, size_t *returned_words, uint32_t *firmware_error)
{
    (void)h; (void)id; (void)payload; (void)payload_words; (void)poll_budget; (void)wait_once; (void)output;
    (void)capacity; (void)returned_words; (void)firmware_error;
    return AdrenoHfiInvalid;
}