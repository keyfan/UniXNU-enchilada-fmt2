/* SPDX-License-Identifier: MIT */
/* Which command-processor generation this board's GPU is, from the one number the
 * board already trusts.
 *
 * Why this file exists: NativeAdrenoCpInitConfig carries a `generation` field whose
 * 0 means "the a7xx sequence", and both construction sites in this driver passed a
 * literal 0. On an a630 that is not a missing value, it is a wrong answer: the CP
 * would be started with CP_THREAD_CONTROL plus a seven-word CP_ME_INIT and a
 * power-up register list, where a6xx_cp_init() (a6xx_gpu.c) sends one eight-word
 * CP_ME_INIT with no thread control and no list at all. Nothing in the driver looks
 * wrong at review time, because 0 is what the field is documented to accept.
 *
 * The input is the same chip id the GMU path is already keyed on
 * (SHENG_GMU_VOTES_CHIP_ID = SDM845_GMU_CHIP_ID = 0x06030001): major in bits 31:24,
 * minor in 23:16. Major 6 is the a6xx family, whose command processor is the one
 * a6xx_cp_init() starts; every other family this driver knows (a7xx) keeps the
 * seven-word sequence with the list. Unknown majors answer 7 -- the sequence this
 * driver was written for -- rather than guessing 6 for a part that has not been
 * seen here.
 *
 * One number, one place: both NativeAdrenoService.cpp and NativeAdrenoGpu.cpp ask
 * this header instead of spelling the generation, so a second GPU cannot get a
 * different answer in the ring's prologue than in its CP_ME_INIT. */
#ifndef SHENG_GMU_GENERATION_H
#define SHENG_GMU_GENERATION_H

/* 6 when the chip id names an a6xx (major 6), 7 otherwise. Never 0: the caller
 * passing this into NativeAdrenoCpInitConfig is what makes the choice explicit. */
static inline unsigned ShengGmuCoreGeneration(uint32_t chip_id)
{
    return (chip_id >> 24) == 6u ? 6u : 7u;
}

/* The same test the board's own memory profile uses (NativeAdrenoGmuSizesForChip:
 * major 6, minor 3). Kept separate because the two questions are different: the
 * memory profile is per-family-and-minor, the CP sequence is per-major. */
static inline int ShengGmuIsA6xx(uint32_t chip_id)
{
    return (chip_id >> 24) == 6u;
}

#endif
