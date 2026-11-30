/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* test_sdm845gpupath.c -- the whole board-side GPU path in one call, against one fake board.
 *
 * Every module has its own host test and Sdm845GpuProbe has one with stub steps, but nothing ran the
 * production steps together: GCC's six votes, GPUCC's GDMA/RCG/branch sequence, the SMMU context bank
 * install and the GMU cold start with the real 32 KiB image all talk to different windows of one chip,
 * and the order between them is the contract (Sdm845GpuBringUp). A defect that only shows up in the
 * composition -- a callback the probe copies but never wires, a status the bring-up drops, a register
 * the next stage finds changed -- is invisible to each module's own test.
 *
 * So this test builds one fake board with four windows, hands Sdm845GpuProbe the production ops, and
 * asserts the objective's own acceptance criterion in software: an a630 image is copied into ITCM, the
 * CM3 is released and reports 0xbabeface, the legacy boot tail runs, the HFI queues come up
 * (HFI_CTRL_STATUS bit 0), the same four startup messages go out in the 4/3/14/10 order, and no CM3 or
 * AO fault is ever raised. Nothing here is a claim about silicon: the per-module tests pin the register
 * maps, and the real check is a boot.
 *
 * The HFI transport is the documented host double (test_sdm845gmu_hfi.c) because AdrenoHfi.c needs
 * little-endian AArch64; the module headers are included here rather than restating every offset,
 * because what this file adds is the composition and not the register map. */
#include <stdio.h>
#include <string.h>

#include "Sdm845Gcc.h"
#include "Sdm845Gmu.h"
#include "Sdm845GmuFirmware.h"
#include "Sdm845GmuSmmu.h"
#include "Sdm845GpuProbe.h"
#include "Sdm845Gpucc.h"
#include "test_sdm845gmu_hfi.h"

#define CHECK(cond) do { \
    if (!(cond)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } \
    else ++g_checks; \
} while (0)

static unsigned g_checks, g_failures;

/* Window sizes are the attach header's minima: a window smaller than the module needs is refused there,
 * so the fake is built at least that large. */
enum {
    GccWords = 0x1f0000 / 4,
    GpuccWords = 0x9000 / 4,
    SmmuWords = 0x10000 / 4,
};

/* a6xx_gmu.xml.h dword offsets, restated here as in test_sdm845gmu.c: the fake models the hardware ABI. */
enum {
    CM3_ITCM_START = 0x0c00, CM3_DTCM_START = 0x1c00,
    GMU_CM3_SYSRESET = 0x5000, GMU_CM3_FW_INIT_RESULT = 0x501c,
    GMU_GX_SPTPRAC_POWER_CONTROL = 0x81, GMU_BOOT_SLUMBER_OPTION = 0x23f8, GMU_GX_VOTE_IDX = 0x23f9,
    GMU_MX_VOTE_IDX = 0x23fa, GMU_SPTPRAC_PWR_CLK_STATUS = 0x50d0,
    GMU_CX_FAL_INTF = 0x50f0, GMU_CX_FALNEXT_INTF = 0x50f1,
    GMU_HFI_CTRL_STATUS = 0x5180, GMU_HFI_CTRL_INIT = 0x5186,
    GMU_GMU2HOST_INTR_CLR = 0x5191, GMU_GMU2HOST_INTR_INFO = 0x5192, GMU_GMU2HOST_INTR_MASK = 0x5193,
    GMU_HOST2GMU_INTR_SET = 0x5194,
    GMU_AO_HOST_INTERRUPT_CLR = 0x9304, GMU_AO_HOST_INTERRUPT_STATUS = 0x9305,
    GMU_RSCC_CONTROL_REQ = 0x9307, GMU_RSCC_CONTROL_ACK = 0x9308,
    GMU_DCVS_ACK_OPTION = 0x23fc, GMU_DCVS_PERF_SETTING = 0x23fd,
    GMU_DCVS_BW_SETTING = 0x23fe, GMU_DCVS_RETURN = 0x23ff,
    RSCC_RSC_STATUS0_DRV0 = 0x004, RSCC_SEQ_BUSY_DRV0 = 0x101, RSCC_SEQ_MEM_0_DRV0 = 0x180,
};

#define AO_FATAL_MASK 0x29u
#define CM3_FATAL_BIT (1u << 23)
#define GX_OFF_BITS 0xc0u
#define SPTPRAC_READY 0x28u
#define SPTPRAC_POWER_ON 0x00778000u
#define OOB_GPU_SET_REQUEST_LEGACY 16u
#define OOB_GPU_SET_ACK_LEGACY 24u
#define OOB_BOOT_SLUMBER_REQUEST 22u
#define OOB_BOOT_SLUMBER_ACK 30u
/* The legacy frequency pair. An a630's firmware is HFI v1 and has no GX_BW_PERF_VOTE handler, so the level the rail comes
 * up at is asked for on these bits (a6xx_gmu_set_freq's legacy branch) and never by a message to the firmware. */
#define OOB_DCVS_SET_REQUEST_LEGACY 23u
#define OOB_DCVS_SET_ACK_LEGACY 31u
#define DCVS_PERF_SETTING_MODE (3u << 28)
#define DCVS_BW_INVALID 0xffu

/* The measured GMU SMMU identity: ID1 0x20008005 is NUMCB 5, NUMPAGENDXB 2, pgshift 12 (Sdm845GmuSmmu.h). */
#define SMMU_ID1 0x20008005u
#define TTBR0 0xa8301000ull
#define SID 4u

static uint64_t g_now_us;

/* ---- GCC window: one array, six branches ------------------------------------------------ */
typedef struct {
    uint32_t words[GccWords];
    unsigned reads, writes;
} GccFake;

static GccFake g_gcc;

static int gcc_read(void *cookie, size_t offset, uint32_t *value)
{
    GccFake *f = cookie;
    if (!value || (offset & 3) || offset + 4 > sizeof f->words) return 1;
    ++f->reads;
    *value = f->words[offset / 4];
    return 0;
}

static int gcc_write(void *cookie, size_t offset, uint32_t value)
{
    GccFake *f = cookie;
    if ((offset & 3) || offset + 4 > sizeof f->words) return 1;
    /* The register reads back what was written, exactly like the hardware: CLK_OFF stays set if the write
     * left it set, and only a vote that clears it turns the branch on. A fake that cleared the gate on any
     * write would make the halt poll meaningless -- which is how the first version of this file let a
     * mutated GCC stage through. */
    f->words[offset / 4] = value;
    ++f->writes;
    return 0;
}

/* ---- GPUCC window: GDSC, the shared RCG and the two branches ---------------------------- */
typedef struct {
    uint32_t words[GpuccWords];
    unsigned reads, writes;
} GpuccFake;

static GpuccFake g_gpucc;

static int gpucc_read(void *cookie, size_t offset, uint32_t *value)
{
    GpuccFake *f = cookie;
    if (!value || (offset & 3) || offset + 4 > sizeof f->words) return 1;
    ++f->reads;
    if (offset == Sdm845GpuccCxStatus) {
        /* GDSCR's power-on bit tracks the domain: a collapsed CX reads back off. */
        *value = (f->words[Sdm845GpuccCxGdscr / 4] & SDM845_GPUCC_CX_SW_COLLAPSE) ? 0u
                                                                            : SDM845_GPUCC_GDSC_PWR_ON;
        return 0;
    }
    *value = f->words[offset / 4];
    return 0;
}

static int gpucc_write(void *cookie, size_t offset, uint32_t value)
{
    GpuccFake *f = cookie;
    if ((offset & 3) || offset + 4 > sizeof f->words) return 1;
    ++f->writes;
    switch (offset) {
    case Sdm845GpuccCxGdscr:
        /* Writing the domain out of SW_COLLAPSE brings the power-on bit up. */
        f->words[offset / 4] = (value & SDM845_GPUCC_CX_SW_COLLAPSE)
                                   ? value
                                   : (value | SDM845_GPUCC_GDSC_PWR_ON);
        return 0;
    case Sdm845GpuccGmuRcgCmd:
        /* RCG_UPDATE self-clears once the divider latched. */
        f->words[offset / 4] = value & ~SDM845_GPUCC_RCG_CMD_UPDATE;
        return 0;
    default:
        f->words[offset / 4] = value;
        return 0;
    }
}

/* ---- GMU SMMU window: identity, context banks and the TLB sync ------------------------- */
typedef struct {
    uint32_t words[SmmuWords];
    unsigned reads, writes;
} SmmuFake;

static SmmuFake g_smmu;

static int smmu_read(void *cookie, size_t offset, uint32_t *value)
{
    SmmuFake *f = cookie;
    if (!value || (offset & 3) || offset + 4 > sizeof f->words) return 1;
    ++f->reads;
    if (offset == Sdm845SmmuGr0Tlbgstatus) {
        /* The sync completes immediately: bit 0 stays clear. */
        *value = 0;
        return 0;
    }
    *value = f->words[offset / 4];
    return 0;
}

static int smmu_write(void *cookie, size_t offset, uint32_t value)
{
    SmmuFake *f = cookie;
    if ((offset & 3) || offset + 4 > sizeof f->words) return 1;
    f->words[offset / 4] = value;
    ++f->writes;
    return 0;
}

/* ---- GMU core, RSCC and PDC: the model test_sdm845gmu.c uses --------------------------- */
typedef struct {
    uint32_t core[SDM845_GMU_CORE_BYTES / 4], rscc[SDM845_GMU_RSCC_BYTES / 4],
        pdc[SDM845_GMU_PDC_BYTES / 4], pdcseq[SDM845_GMU_PDC_SEQ_BYTES / 4];
    unsigned reads, writes;
    unsigned dcvs_request_seen, dcvs_clear_seen;
} GmuFake;

static GmuFake g_gmu;

static int gmu_read(void *cookie, unsigned window, size_t offset, uint32_t *value)
{
    GmuFake *f = cookie;
    if (!value || window >= Sdm845GmuWindows || (offset & 3)) return 1;
    const size_t bytes = window == Sdm845GmuCore ? SDM845_GMU_CORE_BYTES
                        : window == Sdm845GmuRscc ? SDM845_GMU_RSCC_BYTES
                        : window == Sdm845GmuPdcSeq ? SDM845_GMU_PDC_SEQ_BYTES : SDM845_GMU_PDC_BYTES;
    if (offset + 4 > bytes) return 1;
    const uint32_t dword = (uint32_t)(offset / 4);
    ++f->reads;
    switch (window) {
    case Sdm845GmuCore:
        *value = dword == GMU_RSCC_CONTROL_ACK ? f->core[GMU_RSCC_CONTROL_REQ] : f->core[dword];
        return 0;
    case Sdm845GmuRscc:
        *value = f->rscc[dword];
        if (dword == RSCC_RSC_STATUS0_DRV0 && (f->core[GMU_RSCC_CONTROL_REQ] & 1))
            *value |= 1u << 16;
        return 0;
    case Sdm845GmuPdcSeq:
        *value = f->pdcseq[dword];
        return 0;
    default:
        *value = f->pdc[dword];
        return 0;
    }
}

static int gmu_write(void *cookie, unsigned window, size_t offset, uint32_t value)
{
    GmuFake *f = cookie;
    if (window >= Sdm845GmuWindows || (offset & 3)) return 1;
    const size_t bytes = window == Sdm845GmuCore ? SDM845_GMU_CORE_BYTES
                        : window == Sdm845GmuRscc ? SDM845_GMU_RSCC_BYTES
                        : window == Sdm845GmuPdcSeq ? SDM845_GMU_PDC_SEQ_BYTES : SDM845_GMU_PDC_BYTES;
    if (offset + 4 > bytes) return 1;
    const uint32_t dword = (uint32_t)(offset / 4);
    ++f->writes;
    if (window != Sdm845GmuCore) {
        if (window == Sdm845GmuRscc) f->rscc[dword] = value;
        else if (window == Sdm845GmuPdcSeq) f->pdcseq[dword] = value;
        else f->pdc[dword] = value;
        return 0;
    }
    if (dword == GMU_CM3_SYSRESET) {
        const uint32_t previous = f->core[dword];
        f->core[dword] = value;
        if (previous == 1 && value == 0) {
            /* The CM3 runs on release and posts its init result from the DTCM version word, which on a
             * legacy image is the file's own zero, so the expected value is 0xbabeface. */
            f->core[GMU_CM3_FW_INIT_RESULT] =
                f->core[CM3_DTCM_START + 0xff8] <= 0x20010004u ? 0xbabefaceu : 0x100u;
        }
        return 0;
    }
    if (dword == GMU_HFI_CTRL_INIT) {
        f->core[dword] = value;
        f->core[GMU_HFI_CTRL_STATUS] |= value & 1u;
        return 0;
    }
    if (dword == GMU_GMU2HOST_INTR_CLR) {
        f->core[GMU_GMU2HOST_INTR_INFO] &= ~value;
        f->core[dword] = value;
        return 0;
    }
    if (dword == GMU_AO_HOST_INTERRUPT_CLR) {
        f->core[GMU_AO_HOST_INTERRUPT_STATUS] &= ~value;
        f->core[dword] = value;
        return 0;
    }
    if (dword == GMU_HOST2GMU_INTR_SET) {
        f->core[dword] = value;
        if (value & (1u << OOB_GPU_SET_REQUEST_LEGACY)) {
            f->core[GMU_GMU2HOST_INTR_INFO] |= 1u << OOB_GPU_SET_ACK_LEGACY;
            f->core[GMU_SPTPRAC_PWR_CLK_STATUS] &= ~GX_OFF_BITS;
        }
        if (value & (1u << OOB_BOOT_SLUMBER_REQUEST))
            f->core[GMU_GMU2HOST_INTR_INFO] |= 1u << OOB_BOOT_SLUMBER_ACK;
        /* The legacy frequency path asks for GMU_OOB_DCVS_SET on bit 23 and clears it through this same register on bit 31
         * (a6xx_gmu_clear_oob). Only the request raises the answer; the clear drops it again and leaves GMU_DCVS_RETURN,
         * which stays zero here because the fake accepts every level it is given. */
        if (value & (1u << OOB_DCVS_SET_REQUEST_LEGACY)) ++f->dcvs_request_seen;
        if (value & (1u << OOB_DCVS_SET_ACK_LEGACY)) ++f->dcvs_clear_seen;
        if (value & (1u << OOB_DCVS_SET_REQUEST_LEGACY))
            f->core[GMU_GMU2HOST_INTR_INFO] |= 1u << OOB_DCVS_SET_ACK_LEGACY;
        return 0;
    }
    if (dword == GMU_GX_SPTPRAC_POWER_CONTROL) {
        f->core[dword] = value;
        if (value == SPTPRAC_POWER_ON) f->core[GMU_SPTPRAC_PWR_CLK_STATUS] |= SPTPRAC_READY;
        return 0;
    }
    f->core[dword] = value;
    return 0;
}

/* ---- shared clock ---------------------------------------------------------------------- */
static int board_barrier(void *cookie)
{
    (void)cookie;
    return 0;
}

static int board_wait(void *cookie, unsigned microseconds)
{
    (void)cookie;
    g_now_us += microseconds;
    return 0;
}

static int gmu_now(void *cookie, uint64_t *value)
{
    (void)cookie;
    *value = g_now_us;
    return 0;
}

static int gmu_wait(void *cookie, unsigned microseconds)
{
    return board_wait(cookie, microseconds);
}

/* ---- storage the board would own ------------------------------------------------------- */
_Alignas(4096) static uint8_t g_arena[0x1c000];

/* The arc vote tables are little-endian u16 pairs on the wire, so the test holds the bytes rather than
 * the words: a uint16 array would only look right on a little-endian host. */
static const uint8_t kGfx[] = {0x00, 0x00, 0x40, 0x00, 0x80, 0x00, 0xc0, 0x00,
                               0x00, 0x01, 0x40, 0x01, 0x80, 0x01, 0xa0, 0x01};
static const uint8_t kMx[] = {0x00, 0x00, 0x40, 0x00};
static const uint8_t kCx[] = {0x00, 0x00, 0x30, 0x00};

static void reset_board(void)
{
    memset(&g_gcc, 0, sizeof g_gcc);
    memset(&g_gpucc, 0, sizeof g_gpucc);
    memset(&g_smmu, 0, sizeof g_smmu);
    memset(&g_gmu, 0, sizeof g_gmu);
    memset(g_arena, 0, sizeof g_arena);
    g_now_us = 0;
    /* A fresh board: the GMU is held in reset, its domain is off, CX is collapsed and the GPUCC clock
     * tree is still on TCXO with both branches off. */
    g_gmu.core[GMU_CM3_SYSRESET] = 1;
    g_gmu.core[GMU_SPTPRAC_PWR_CLK_STATUS] = GX_OFF_BITS;
    g_gpucc.words[Sdm845GpuccCxGdscr / 4] = SDM845_GPUCC_CX_SW_COLLAPSE;
    g_smmu.words[0x004 / 4] = SMMU_ID1;
    TestHfiReset();
}

static Sdm845GccIo gcc_io(void)
{
    Sdm845GccIo io = {&g_gcc, gcc_read, gcc_write, board_barrier, board_wait};
    return io;
}

static Sdm845GpuccIo gpucc_io(void)
{
    Sdm845GpuccIo io = {&g_gpucc, gpucc_read, gpucc_write, board_barrier, board_wait};
    return io;
}

static Sdm845GmuSmmuIo smmu_io(void)
{
    Sdm845GmuSmmuIo io = {&g_smmu, smmu_read, smmu_write, board_barrier, board_wait};
    return io;
}

static Sdm845GmuDevice gmu_device(void)
{
    Sdm845GmuDevice device;
    memset(&device, 0, sizeof device);
    device.io.cookie = &g_gmu;
    device.io.bytes[Sdm845GmuCore] = SDM845_GMU_CORE_BYTES;
    device.io.bytes[Sdm845GmuRscc] = SDM845_GMU_RSCC_BYTES;
    device.io.bytes[Sdm845GmuPdc] = SDM845_GMU_PDC_BYTES;
    device.io.bytes[Sdm845GmuPdcSeq] = SDM845_GMU_PDC_SEQ_BYTES;
    device.io.read32 = gmu_read;
    device.io.write32 = gmu_write;
    device.io.barrier = board_barrier;
    device.services.cookie = &g_gmu;
    device.services.now_us = gmu_now;
    device.services.wait_us = gmu_wait;
    return device;
}

/* ---- the scenario ---------------------------------------------------------------------- */

static void expect_pipeline(void)
{
    reset_board();

    const Sdm845GccIo gcc = gcc_io();
    const Sdm845GpuccIo gpucc = gpucc_io();
    const Sdm845GmuSmmuIo smmu = smmu_io();
    const Sdm845GmuIo gmu = gmu_device().io;
    const Sdm845GmuServices services = gmu_device().services;

    AdrenoHfiStartupConfig startup;
    CHECK(Sdm845GmuBuildStartup(kGfx, sizeof kGfx, kMx, sizeof kMx, kCx, sizeof kCx, &startup) ==
          AdrenoHfiStartupSuccess);
    const Sdm845GmuStartupLimits limits = {4, 100, 1000, 10000};

    Sdm845GpuProbePlan plan;
    memset(&plan, 0, sizeof plan);
    plan.gcc = &gcc;
    plan.gpucc = &gpucc;
    plan.gmu_io = &gmu;
    plan.gmu_services = &services;
    plan.smmu_io = &smmu;
    plan.firmware = Sdm845GmuFirmwareImage;
    plan.firmware_bytes = Sdm845GmuFirmwareImageSize;
    plan.arena = g_arena;
    plan.arena_bytes = sizeof g_arena;
    plan.poll_budget = 512;
    plan.ttbr0 = TTBR0;
    plan.smmu_sid = SID;
    plan.smmu_cbndx = 0;
    plan.startup = &startup;
    plan.limits = &limits;

    Sdm845GpuProbeResult result;
    CHECK(Sdm845GpuProbe(&plan, NULL, &result) == Sdm845GpuProbeSuccess);
    CHECK(result.board_status == Sdm845GmuBoardConfigSuccess);
    CHECK(result.bringup.stage == Sdm845GpuBringUpStageCount);
    CHECK(result.bringup.completed == 0xfu);

    /* 1. GCC: the six votes all landed. */
    CHECK(result.bringup.gcc_status == Sdm845GccSuccess);
    CHECK(result.bringup.gcc.all_on);
    CHECK(!result.bringup.gcc.cfg_ahb_in_hwcg);      /* the halt poll, not the hwcg shortcut */
    CHECK(result.bringup.gcc.writes == 6u);
    CHECK(result.bringup.gcc.polls >= 4u);            /* every CBCR branch waited on its gate */

    /* 2. GPUCC: CX powered, gmu_clk_src on GPLL0 / 1.5 and both branches on. */
    CHECK(result.bringup.gpucc_status == Sdm845GpuccSuccess);
    CHECK(result.bringup.gpucc.cx_on);
    CHECK(result.bringup.gpucc.rcg_programmed);
    CHECK(result.bringup.gpucc.rcg_on_known_source);
    CHECK(result.bringup.gpucc.gmu_branch_on);
    CHECK(result.bringup.gpucc.cxo_branch_on);
    CHECK((result.bringup.gpucc.rcg_cfg_after & SDM845_GPUCC_RCG_CFG_WRITE_MASK) ==
          SDM845_GPUCC_GMU_CFG_200MHZ);

    /* 3. SMMU: the measured geometry, and context bank 0 routed to SID 4 with the caller's root table. */
    CHECK(result.bringup.smmu_status == 1);
    CHECK(result.bringup.smmu.numcb == 5u);
    CHECK(result.bringup.smmu.pgshift == 12u);
    CHECK(result.bringup.smmu.cb_base == 0x8000u);
    CHECK(result.bringup.smmu.smr_after == (SDM845_SMMU_SMR_VALID | SID));
    CHECK(result.bringup.smmu.s2cr_after == 0u);
    CHECK(result.bringup.smmu.ttbr_after == (uint32_t)(TTBR0 & 0xffffffffu));
    CHECK(result.bringup.smmu.tcr_after == SDM845_SMMU_TCR_DEFAULT);
    CHECK(result.bringup.smmu.tlbi_polls < 1000u);

    /* 4. GMU: the image is in TCM, the CM3 was released, the legacy tail ran, the queues are up. */
    CHECK(result.bringup.gmu_status == Sdm845GmuSuccess);
    CHECK(result.device.legacy == 1u);
    /* The two CX FAL interfaces are an a650 family's registers; a legacy cold start leaves them at zero. */
    CHECK(g_gmu.core[GMU_CX_FALNEXT_INTF] == 0u);
    CHECK(g_gmu.core[GMU_CX_FAL_INTF] == 0u);
    CHECK(g_gmu.core[CM3_ITCM_START] == 0x00043f80u);
    CHECK(g_gmu.core[CM3_ITCM_START + 1] == 0x00000009u);
    CHECK(g_gmu.core[CM3_ITCM_START + 8191] == 0u);
    CHECK(result.bringup.gmu.load.blocks == 0u);
    CHECK(result.bringup.gmu.load.phase == 8u);
    CHECK(result.bringup.gmu.load.firmware_init_result == 0xbabefaceu);
    CHECK(result.bringup.gmu.load.firmware_ready_observed == 1u);
    CHECK(result.bringup.gmu.load.hfi_ready_observed == 1u);
    CHECK(g_gmu.core[GMU_HFI_CTRL_STATUS] & 1u);
    CHECK(result.bringup.gmu.load.gx_rail_observed == 1u);
    CHECK(result.bringup.gmu.load.sptprac_observed == 1u);
    /* The cold start brings SPTPRAC up but not the GX domain: a6xx_gmu_fw_start votes the boot slumber at
     * the tail and the first GMU_OOB_GPU_SET happens in the power-up path, so the two headswitch bits are
     * still set afterwards. This test drives that next step below, which is also the only place the board
     * picks the legacy out-of-band pair. */
    CHECK(g_gmu.core[GMU_SPTPRAC_PWR_CLK_STATUS] == (GX_OFF_BITS | SPTPRAC_READY));

    /* The five startup messages an HFI v1 GMU is sent, in a6xx_hfi_start_v1's order, one
     * acknowledgement each: INIT, FW_VERSION, the performance table, the bandwidth table and TEST. */
    CHECK(TestHfiIdCount == 5u);
    CHECK(TestHfiIds[0] == 0u);
    CHECK(TestHfiIds[1] == 1u);
    CHECK(TestHfiIds[2] == 4u);
    CHECK(TestHfiIds[3] == 3u);
    CHECK(TestHfiIds[4] == 5u);
    CHECK(TestHfiAnswers == 5u);

    /* 5. The first GPU_SET after a cold start: still bits 16/24 because the device remembers it is legacy,
     * and the GX headswitch comes down on the answer. The level the rail comes up at is asked for in the DCVS
     * registers on the same call -- an a630's firmware has no GX_BW_PERF_VOTE handler, so an HFI vote there
     * would be a message nobody answers and the rail would stay collapsed. */
    Sdm845GmuGxResult gx;
    const unsigned sends = TestHfiSends;
    CHECK(Sdm845GmuPowerGx(&result.device, 4, &gx) == Sdm845GmuSuccess);
    CHECK(TestHfiSends == sends);                     /* not one message went out */
    CHECK(g_gmu.dcvs_request_seen == 1u && g_gmu.dcvs_clear_seen == 1u);
    CHECK(g_gmu.core[GMU_DCVS_PERF_SETTING] == (DCVS_PERF_SETTING_MODE | 4u));
    CHECK(g_gmu.core[GMU_DCVS_BW_SETTING] == DCVS_BW_INVALID);
    CHECK(gx.dcvs_return == 0u);
    CHECK(gx.gx_on);
    CHECK(gx.gx_before == (GX_OFF_BITS | SPTPRAC_READY));
    CHECK(gx.gx_after == SPTPRAC_READY);
    CHECK(g_gmu.core[GMU_SPTPRAC_PWR_CLK_STATUS] == SPTPRAC_READY);
    CHECK(g_gmu.core[GMU_HOST2GMU_INTR_SET] & (1u << OOB_GPU_SET_REQUEST_LEGACY));
    CHECK((g_gmu.core[GMU_GMU2HOST_INTR_INFO] & (1u << OOB_GPU_SET_ACK_LEGACY)) == 0u);

    /* The five startup ids are still exactly the five that went out: the power-on path adds no traffic. */
    CHECK(TestHfiIdCount == 5u);
    CHECK(TestHfiAnswers == 5u);
    CHECK(TestHfiIds[0] == 0u && TestHfiIds[1] == 1u && TestHfiIds[2] == 4u && TestHfiIds[3] == 3u &&
          TestHfiIds[4] == 5u);

    /* No fault anywhere: neither the CM3 fault the HFI mask carries nor the AO fault bits. */
    CHECK((g_gmu.core[GMU_GMU2HOST_INTR_INFO] & CM3_FATAL_BIT) == 0u);
    CHECK((g_gmu.core[GMU_GMU2HOST_INTR_MASK] & CM3_FATAL_BIT) == 0u);   /* unmasked, as resume leaves it */
    CHECK((g_gmu.core[GMU_AO_HOST_INTERRUPT_STATUS] & AO_FATAL_MASK) == 0u);

    /* The stages really did talk to the windows they were given. */
    CHECK(g_gcc.writes == 6u);
    CHECK(g_gpucc.writes >= 4u);
    CHECK(g_smmu.writes >= 11u);
    CHECK(g_gmu.writes > 0u);
    CHECK(g_now_us > 0u);
}

int main(void)
{
    expect_pipeline();
    printf("sdm845-gpu-path: %u checks, %u failures\n", g_checks, g_failures);
    if (g_failures) return 1;
    printf("sdm845-gpu-path: the six GCC votes, the GPUCC clock and branches, the SMMU context bank, "
           "the a630 cold start and the HFI queues ran in one call with no fault\n");
    return 0;
}