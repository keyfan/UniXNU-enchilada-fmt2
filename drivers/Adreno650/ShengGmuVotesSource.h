/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The chip id this board's GMU votes with.
 *
 * NativeAdrenoService.cpp includes this header inside `#if __has_include("ShengGmuVotesSource.h")` and only then
 * defines NATIVE_ADRENO_HAVE_GMU_VOTES, which is the guard around the entire cold-start block: without this file the
 * driver compiles, links, loads, and boots nothing — it never even reaches the log line that would say why.
 *
 * The value is the a630's own, and it is load-bearing in two places at once. The board's Sdm845GmuConfig validation
 * refuses any chip_id other than SDM845_GMU_CHIP_ID, and Sdm845Gmu.c writes the same number into GENERAL_10 before
 * releasing the core, so a driver that passed the SM8550's id would be refused by name rather than timing out in the
 * firmware. The board header is the authority; this is an alias, not a second number. */
#ifndef SHENG_GMU_VOTES_SOURCE_H
#define SHENG_GMU_VOTES_SOURCE_H
#include "Sdm845Gmu.h"

#define SHENG_GMU_VOTES_CHIP_ID SDM845_GMU_CHIP_ID

#endif
