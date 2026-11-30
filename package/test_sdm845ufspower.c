/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for Sdm845UfsPower: a sparse register file that models the GCC
 * branch halt bits, the PHY GDSCR and the I/O failures the module must not
 * confuse with a clock that simply has not come up. */
#include <stdio.h>
#include <string.h>

#include "Sdm845UfsPower.h"

#define CHECK(condition) do { if (!(condition)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); return 1; } } while (0)
#define WORDS (SDM845_UFS_GCC_BYTES / 4u)

typedef struct {
    uint32_t regs[WORDS];
    unsigned writes;
    unsigned reads;
    unsigned waits;
    int stuck_gdsc;
    int stuck_bcr;
    int stuck_branch;   /* index, or -1 */
    long fail_read_at;  /* read number counted from 1, or -1 */
    long fail_write_at;
} Fake;

static int in_range(uint32_t address)
{
    return (address & 3u) == 0u && address + 4u <= SDM845_UFS_GCC_BYTES;
}

static int fake_read(void *cookie, uint32_t address, uint32_t *value)
{
    Fake *fake = (Fake *)cookie;
    fake->reads++;
    if (!in_range(address)) return -1;
    if (fake->fail_read_at > 0 && (long)fake->reads == fake->fail_read_at) return -1;
    *value = fake->regs[address / 4u];
    return 0;
}

static int fake_write(void *cookie, uint32_t address, uint32_t value)
{
    Fake *fake = (Fake *)cookie;
    fake->writes++;
    if (!in_range(address)) return -1;
    if (fake->fail_write_at > 0 && (long)fake->writes == fake->fail_write_at) return -1;
    fake->regs[address / 4u] = value;
    if (address == SDM845_UFS_BCR) {
        /* A reset that does not take keeps the block held. */
        fake->regs[address / 4u] = fake->stuck_bcr
            ? (value | SDM845_UFS_BCR_BIT)
            : (value & ~SDM845_UFS_BCR_BIT);
        return 0;
    }
    if (address == SDM845_UFS_GDSCR) {
        if (!fake->stuck_gdsc && (value & SDM845_UFS_GDSCR_SW_COLLAPSE) == 0u)
            fake->regs[address / 4u] |= SDM845_UFS_GDSCR_PWR_ON;
    } else if ((value & SDM845_UFS_BRANCH_ENABLE) != 0u) {
        if (fake->stuck_branch >= 0 && address == ((const uint32_t[]){
                SDM845_UFS_AHB_BRANCH, SDM845_UFS_AXI_BRANCH,
                SDM845_UFS_AGGRE_AXI_BRANCH, SDM845_UFS_UNIPRO_BRANCH,
                SDM845_UFS_ICE_BRANCH, SDM845_UFS_CLKREF_BRANCH,
                SDM845_UFS_PHY_AUX_BRANCH })[fake->stuck_branch])
            return 0;
        fake->regs[address / 4u] &= ~SDM845_UFS_BRANCH_CLK_OFF;
    }
    return 0;
}

static void fake_barrier(void *cookie) { (void)cookie; }

static int fake_wait(void *cookie, unsigned microseconds)
{
    (void)microseconds;
    ((Fake *)cookie)->waits++;
    return 0;
}

static void cold_board(Fake *fake)
{
    memset(fake, 0, sizeof(*fake));
    fake->stuck_branch = -1;
    fake->fail_read_at = -1;
    fake->fail_write_at = -1;
    fake->regs[SDM845_UFS_BCR / 4u] = SDM845_UFS_BCR_BIT;
    fake->regs[SDM845_UFS_GDSCR / 4u] = SDM845_UFS_GDSCR_SW_COLLAPSE;
    const uint32_t branches[] = {
        SDM845_UFS_AHB_BRANCH, SDM845_UFS_AXI_BRANCH, SDM845_UFS_AGGRE_AXI_BRANCH,
        SDM845_UFS_UNIPRO_BRANCH, SDM845_UFS_ICE_BRANCH, SDM845_UFS_CLKREF_BRANCH,
        SDM845_UFS_PHY_AUX_BRANCH };
    for (unsigned i = 0; i < sizeof(branches) / sizeof(branches[0]); ++i)
        fake->regs[branches[i] / 4u] = SDM845_UFS_BRANCH_CLK_OFF;
}

static void warm_board(Fake *fake)
{
    cold_board(fake);
    fake->regs[SDM845_UFS_BCR / 4u] = 0u;
    fake->regs[SDM845_UFS_GDSCR / 4u] = SDM845_UFS_GDSCR_PWR_ON;
    const uint32_t branches[] = {
        SDM845_UFS_AHB_BRANCH, SDM845_UFS_AXI_BRANCH, SDM845_UFS_AGGRE_AXI_BRANCH,
        SDM845_UFS_UNIPRO_BRANCH, SDM845_UFS_ICE_BRANCH, SDM845_UFS_CLKREF_BRANCH,
        SDM845_UFS_PHY_AUX_BRANCH };
    for (unsigned i = 0; i < sizeof(branches) / sizeof(branches[0]); ++i)
        fake->regs[branches[i] / 4u] = SDM845_UFS_BRANCH_ENABLE;
}

static Sdm845UfsPowerIo io_of(Fake *fake)
{
    Sdm845UfsPowerIo io = {fake, fake_read, fake_write, fake_barrier, fake_wait};
    return io;
}

static int case_geometry(void)
{
    CHECK(SDM845_UFS_GDSCR == 0x77004u);
    CHECK(SDM845_UFS_AHB_BRANCH == 0x77010u);
    CHECK(SDM845_UFS_AXI_BRANCH == 0x7700cu);
    CHECK(SDM845_UFS_AGGRE_AXI_BRANCH == 0x82024u);
    CHECK(SDM845_UFS_UNIPRO_BRANCH == 0x77054u);
    CHECK(SDM845_UFS_ICE_BRANCH == 0x77058u);
    CHECK(SDM845_UFS_CLKREF_BRANCH == 0x8c000u);
    CHECK(SDM845_UFS_PHY_AUX_BRANCH == 0x7708cu);
    CHECK(SDM845_UFS_TX_SYMBOL_BRANCH == 0x77014u &&
          SDM845_UFS_RX_SYMBOL0_BRANCH == 0x77018u &&
          SDM845_UFS_RX_SYMBOL1_BRANCH == 0x770a8u);
    CHECK(SDM845_UFS_BCR == 0x77000u && SDM845_UFS_BCR_BIT == 1u);
    CHECK(strcmp(Sdm845UfsPowerBranchName(0), "ahb") == 0);
    CHECK(strcmp(Sdm845UfsPowerBranchName(6), "phy-aux") == 0);
    CHECK(strcmp(Sdm845UfsPowerBranchName(7), "?") == 0);
    return 0;
}

static int case_cold_board(void)
{
    Fake fake;
    cold_board(&fake);
    Sdm845UfsPowerIo io = io_of(&fake);
    Sdm845UfsPowerResult result;
    CHECK(Sdm845UfsPowerUp(&io, &result) == Sdm845UfsPowerSuccess);
    CHECK(result.gdsc_on && result.all_on);
    CHECK((result.gdscr_before & SDM845_UFS_GDSCR_SW_COLLAPSE) != 0u);
    CHECK((result.gdscr_after & SDM845_UFS_GDSCR_PWR_ON) != 0u);
    CHECK(fake.writes == 9u);       /* one GDSCR, seven branches, one BCR */
    CHECK(result.polls == 8u);      /* one read per register after the write */
    CHECK(result.bcr_deasserted == 1u);
    CHECK((result.bcr_before & SDM845_UFS_BCR_BIT) != 0u);
    CHECK((result.bcr_after & SDM845_UFS_BCR_BIT) == 0u);
    CHECK((fake.regs[SDM845_UFS_BCR / 4u] & SDM845_UFS_BCR_BIT) == 0u);
    CHECK((result.after[Sdm845UfsBranchAhb] & SDM845_UFS_BRANCH_CLK_OFF) == 0u);
    return 0;
}

static int case_idempotent(void)
{
    Fake fake;
    warm_board(&fake);
    Sdm845UfsPowerIo io = io_of(&fake);
    Sdm845UfsPowerResult result;
    CHECK(Sdm845UfsPowerUp(&io, &result) == Sdm845UfsPowerSuccess);
    CHECK(result.all_on);
    CHECK(result.bcr_deasserted == 1u);
    CHECK((result.bcr_before & SDM845_UFS_BCR_BIT) == 0u);
    CHECK(fake.writes == 0u);
    CHECK(result.polls == 8u);
    return 0;
}

static int case_reset_stuck(void)
{
    Fake fake;
    cold_board(&fake);
    fake.stuck_bcr = 1;
    Sdm845UfsPowerIo io = io_of(&fake);
    Sdm845UfsPowerResult result;
    CHECK(Sdm845UfsPowerUp(&io, &result) == Sdm845UfsPowerStateMismatch);
    CHECK(result.all_on == 1u);
    CHECK(result.bcr_deasserted == 0u);
    CHECK((result.bcr_after & SDM845_UFS_BCR_BIT) != 0u);
    CHECK(fake.writes == 9u);
    return 0;
}

static int case_gdsc_stuck(void)
{
    Fake fake;
    cold_board(&fake);
    fake.stuck_gdsc = 1;
    Sdm845UfsPowerIo io = io_of(&fake);
    Sdm845UfsPowerResult result;
    CHECK(Sdm845UfsPowerUp(&io, &result) == Sdm845UfsPowerTimeout);
    CHECK(fake.writes == 1u);
    CHECK(result.polls == SDM845_UFS_HALT_POLLS);
    CHECK(!result.all_on);
    return 0;
}

static int case_branch_stuck(void)
{
    Fake fake;
    cold_board(&fake);
    fake.stuck_branch = (int)Sdm845UfsBranchAxi;
    Sdm845UfsPowerIo io = io_of(&fake);
    Sdm845UfsPowerResult result;
    CHECK(Sdm845UfsPowerUp(&io, &result) == Sdm845UfsPowerTimeout);
    CHECK(fake.writes == 3u);       /* GDSCR, AHB, AXI */
    CHECK(result.ahb_on == 1u);
    CHECK(result.axi_on == 0u && result.aggre_axi_on == 0u);
    CHECK(fake.regs[SDM845_UFS_AGGRE_AXI_BRANCH / 4u] == SDM845_UFS_BRANCH_CLK_OFF);
    return 0;
}

static int case_io_errors(void)
{
    Fake fake;
    cold_board(&fake);
    fake.fail_write_at = 1;
    Sdm845UfsPowerIo io = io_of(&fake);
    Sdm845UfsPowerResult result;
    CHECK(Sdm845UfsPowerUp(&io, &result) == Sdm845UfsPowerIoError);
    CHECK(fake.writes == 1u);

    cold_board(&fake);
    fake.fail_read_at = 3;          /* the GDSCR read loop's second read */
    io = io_of(&fake);
    CHECK(Sdm845UfsPowerUp(&io, &result) == Sdm845UfsPowerIoError);

    cold_board(&fake);
    fake.fail_read_at = 2;          /* AHB's first read */
    io = io_of(&fake);
    CHECK(Sdm845UfsPowerUp(&io, &result) == Sdm845UfsPowerIoError);

    cold_board(&fake);
    fake.fail_write_at = 2;         /* AHB's enable write */
    io = io_of(&fake);
    CHECK(Sdm845UfsPowerUp(&io, &result) == Sdm845UfsPowerIoError);
    CHECK(result.gdsc_on == 1u);
    return 0;
}

static int case_arguments(void)
{
    Fake fake;
    cold_board(&fake);
    Sdm845UfsPowerIo io = io_of(&fake);
    Sdm845UfsPowerResult result;
    CHECK(Sdm845UfsPowerUp(NULL, &result) == Sdm845UfsPowerArgument);
    CHECK(Sdm845UfsPowerUp(&io, NULL) == Sdm845UfsPowerArgument);
    Sdm845UfsPowerIo bad;

    bad = io; bad.read32 = NULL;
    CHECK(Sdm845UfsPowerUp(&bad, &result) == Sdm845UfsPowerArgument);
    bad = io; bad.write32 = NULL;
    CHECK(Sdm845UfsPowerUp(&bad, &result) == Sdm845UfsPowerArgument);
    bad = io; bad.barrier = NULL;
    CHECK(Sdm845UfsPowerUp(&bad, &result) == Sdm845UfsPowerArgument);
    bad = io; bad.wait_us = NULL;
    CHECK(Sdm845UfsPowerUp(&bad, &result) == Sdm845UfsPowerArgument);
    CHECK(fake.writes == 0u);
    return 0;
}

int main(void)
{
    if (case_geometry()) return 1;
    if (case_cold_board()) return 1;
    if (case_idempotent()) return 1;
    if (case_reset_stuck()) return 1;
    if (case_gdsc_stuck()) return 1;
    if (case_branch_stuck()) return 1;
    if (case_io_errors()) return 1;
    if (case_arguments()) return 1;
    printf("sdm845-ufs-power: the GDSCR, the seven halt-reporting branches, the "
           "symbol gates left to the PHY, idempotence and every refusal passed\n");
    return 0;
}
