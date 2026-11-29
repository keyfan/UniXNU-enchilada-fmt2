/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for Sdm845GmuLoadAndStartHfi: the Sdm845Gmu.c register sequence from the untouched GMU through the release
 * and the HFI queues' readiness (phases 1-8), against a fake GMU core, RSCC and PDC window model.
 *
 * What this pins, all of it invisible until a phone boots and none of it covered by a compile:
 *   - the window protocol: three extents read from IO, byte offsets are dword * 4, every poll is bounded by the budget;
 *   - the RSC microcode words this board's a630 needs and the PDC start/enable the AOP cannot do;
 *   - the firmware copy: ITCM/DTCM through GMU_CM3_*_START registers, the instruction cache and the dummy page through
 *     the CPU's view, every word read back before release;
 *   - the boot registers Linux's a6xx_gmu_fw_start writes (CM3_CFG 0x4052, the HFI table and SFR address, the AHB fence
 *     range, the log's CP_MSG, the idle level) and the RPMh vote mask;
 *   - the DTCM firmware-version gate (<= 0x20010004 gets 0xbabeface, anything newer gets 0x100 in the low 9 bits);
 *   - the failure contract: a fault or a timeout puts the GMU back in reset, verifies it, and poisons the device.
 *
 * The real AdrenoFirmware planner runs over a synthetic record image (the same 16-byte header + payload stream), so the
 * offsets and sizes the load walks are the contract's, not test-local arithmetic. The HFI transport is out of scope:
 * test_sdm845gmu_hfi.c supplies it because AdrenoHfi.c needs little-endian AArch64; the queue header it writes is the
 * one AdrenoHfi.c writes. */
#include "Sdm845Gmu.h"
#include "AdrenoFirmware.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* a6xx_gmu.xml.h dword offsets, restated here instead of including the driver's enum: this test asserts the hardware
 * ABI, so a renumbered driver constant must fail here rather than agree with itself. */
enum {
    CM3_ITCM_START = 0x0c00, CM3_DTCM_START = 0x1c00,
    GMU_ICACHE_CONFIG = 0x4c00, GMU_DCACHE_CONFIG = 0x4c01, GMU_SYS_BUS_CONFIG = 0x4c0f,
    GMU_CM3_SYSRESET = 0x5000, GMU_CM3_BOOT_CONFIG = 0x5001, GMU_CM3_FW_INIT_RESULT = 0x501c, GMU_CM3_CFG = 0x502d,
    GMU_PWR_COL_INTER_FRAME_CTRL = 0x50c0, GMU_RPMH_CTRL = 0x50e8, GMU_CX_FAL_INTF = 0x50f0,
    GMU_CX_FALNEXT_INTF = 0x50f1, GMU_PWR_COL_CP_MSG = 0x5100, GMU_PWR_COL_CP_RESP = 0x5101,
    GMU_HFI_CTRL_STATUS = 0x5180, GMU_HFI_SFR_ADDR = 0x5182, GMU_HFI_QTBL_INFO = 0x5184, GMU_HFI_QTBL_ADDR = 0x5185,
    GMU_HFI_CTRL_INIT = 0x5186, GMU_GMU2HOST_INTR_CLR = 0x5191, GMU_GMU2HOST_INTR_INFO = 0x5192,
    GMU_GMU2HOST_INTR_MASK = 0x5193, GMU_HOST2GMU_INTR_SET = 0x5194, GMU_GENERAL_7 = 0x51cc,
    GMU_AO_HOST_INTERRUPT_CLR = 0x9304, GMU_AO_HOST_INTERRUPT_STATUS = 0x9305, GMU_AO_HOST_INTERRUPT_MASK = 0x9306,
    GMU_RSCC_CONTROL_REQ = 0x9307, GMU_RSCC_CONTROL_ACK = 0x9308, GMU_AHB_FENCE_RANGE_0 = 0x9311,
    RSCC_RSC_STATUS0_DRV0 = 0x004, RSCC_PDC_SEQ_START_ADDR = 0x008, RSCC_PDC_MATCH_VALUE_LO = 0x009,
    RSCC_PDC_MATCH_VALUE_HI = 0x00a, RSCC_PDC_SLAVE_ID_DRV0 = 0x00b, RSCC_HIDDEN_TCS_CMD0_ADDR = 0x00d,
    RSCC_HIDDEN_TCS_CMD0_DATA = 0x00e, RSCC_OVERRIDE_START_ADDR = 0x100, RSCC_SEQ_BUSY_DRV0 = 0x101,
    RSCC_SEQ_MEM_0_DRV0 = 0x180,
    PDC_GPU_ENABLE_PDC = 0x1140, PDC_GPU_SEQ_START_ADDR = 0x1148,
};

#define AO_FATAL_MASK 0x29u          /* WDOG_BITE | HOST_AHB_BUS_ERROR | FENCE_ERR */
#define CM3_FATAL_BIT (1u << 23)     /* A6XX_HFI_IRQ_MASK's CM3_FAULT */
#define RPMH_VOTES 0x00000f11u

#define ICACHE_IOVA 0x4000u
#define DUMMY_IOVA 0x60000000u
#define LOG_IOVA 0x10000000u
#define HFI_IOVA 0x20000000u
#define DTCM_BASE 0x10004000u

typedef struct {
    uint32_t core[SDM845_GMU_CORE_BYTES / 4], rscc[SDM845_GMU_RSCC_BYTES / 4], pdc[SDM845_GMU_PDC_BYTES / 4];
    uint64_t now;
    unsigned reads, writes;
    unsigned legacy_ready, modern_ready;   /* which ready value the "CM3 firmware" wrote on release */
    unsigned never_ready;                  /* leave CM3_FW_INIT_RESULT alone: exercise the phase 6 timeout */
    unsigned fault_on_hfi_init;            /* the CM3 faults when told to start its queues (round 332) */
    unsigned seq_busy;                     /* RSCC_SEQ_BUSY_DRV0 reads nonzero: the RSC is not idle */
    unsigned corrupt_dword;                /* a core dword whose reads are one bit off (0 = none) */
    unsigned write_budget;                 /* zero: unlimited; else writes fail once this many have succeeded */
} Fake;

static Fake fake;

static int fake_read(void *cookie, unsigned window, size_t offset, uint32_t *value)
{
    Fake *f = cookie;
    if (!value || window >= Sdm845GmuWindows || (offset & 3)) return 1;
    const size_t bytes = window == Sdm845GmuCore ? SDM845_GMU_CORE_BYTES
                        : window == Sdm845GmuRscc ? SDM845_GMU_RSCC_BYTES : SDM845_GMU_PDC_BYTES;
    if (offset + 4 > bytes) return 1;
    const uint32_t dword = (uint32_t)(offset / 4);
    uint32_t word;
    switch (window) {
    case Sdm845GmuCore:
        word = f->core[dword];
        if (dword == GMU_RSCC_CONTROL_ACK) word = f->core[GMU_RSCC_CONTROL_REQ];
        break;
    case Sdm845GmuRscc:
        word = f->rscc[dword];
        /* The RSC raises done when it takes the stop request, exactly what a6xx_rpmh_stop polls for. */
        if (dword == RSCC_RSC_STATUS0_DRV0 && (f->core[GMU_RSCC_CONTROL_REQ] & 1)) word |= 1u << 16;
        if (dword == RSCC_SEQ_BUSY_DRV0 && f->seq_busy) word = 1;
        break;
    default:
        word = f->pdc[dword];
        break;
    }
    if (f->corrupt_dword && dword == f->corrupt_dword) word ^= 1;
    ++f->reads;
    *value = word;
    return 0;
}

static int fake_write(void *cookie, unsigned window, size_t offset, uint32_t value)
{
    Fake *f = cookie;
    if (window >= Sdm845GmuWindows || (offset & 3)) return 1;
    const size_t bytes = window == Sdm845GmuCore ? SDM845_GMU_CORE_BYTES
                        : window == Sdm845GmuRscc ? SDM845_GMU_RSCC_BYTES : SDM845_GMU_PDC_BYTES;
    if (offset + 4 > bytes) return 1;
    if (f->write_budget && f->writes >= f->write_budget) return 1;
    const uint32_t dword = (uint32_t)(offset / 4);
    if (window != Sdm845GmuCore) {
        (window == Sdm845GmuRscc ? f->rscc : f->pdc)[dword] = value;
        ++f->writes;
        return 0;
    }
    if (dword == GMU_CM3_SYSRESET) {
        const uint32_t previous = f->core[GMU_CM3_SYSRESET];
        f->core[dword] = value;
        /* The CM3 runs on release and posts its init result: the microcode's own version gate. */
        if (previous == 1 && value == 0 && !f->never_ready) {
            const uint32_t version = f->core[CM3_DTCM_START + 0xff8];
            if (version <= 0x20010004u) { f->core[GMU_CM3_FW_INIT_RESULT] = 0xbabefaceu; ++f->legacy_ready; }
            else { f->core[GMU_CM3_FW_INIT_RESULT] = 0x100u; ++f->modern_ready; }
        }
    } else if (dword == GMU_HFI_CTRL_INIT) {
        if (f->fault_on_hfi_init) f->core[GMU_GMU2HOST_INTR_INFO] |= CM3_FATAL_BIT;
        else f->core[GMU_HFI_CTRL_STATUS] |= value & 1u;   /* the firmware sets ready */
        f->core[dword] = value;
    } else if (dword == GMU_GMU2HOST_INTR_CLR) {
        f->core[GMU_GMU2HOST_INTR_INFO] &= ~value;
        f->core[dword] = value;
    } else if (dword == GMU_AO_HOST_INTERRUPT_CLR) {
        f->core[GMU_AO_HOST_INTERRUPT_STATUS] &= ~value;
        f->core[dword] = value;
    } else {
        f->core[dword] = value;
    }
    ++f->writes;
    return 0;
}

static int fake_barrier(void *cookie)
{
    (void)cookie;
    return 0;
}

static int fake_now(void *cookie, uint64_t *value)
{
    *value = ((Fake *)cookie)->now;
    return 0;
}

static int fake_wait(void *cookie, unsigned us)
{
    ((Fake *)cookie)->now += us;
    return 0;
}

/* The GMU's SMMU context is the caller's obligation; here it is plain aligned storage the CPU reaches. */
_Alignas(4096) static uint8_t icache[0x10000];
_Alignas(4096) static uint8_t dummy[0x1000];
_Alignas(4096) static uint8_t log_memory[0x4000];
_Alignas(4096) static uint8_t hfi_memory[0x4000];
_Alignas(16) static uint8_t image[0x600];
static size_t image_bytes;

static void reset_fake(void)
{
    memset(&fake, 0, sizeof fake);
    memset(icache, 0, sizeof icache);
    memset(dummy, 0, sizeof dummy);
    memset(log_memory, 0, sizeof log_memory);
    memset(hfi_memory, 0, sizeof hfi_memory);
    fake.core[GMU_CM3_SYSRESET] = 1;   /* a fresh board holds the GMU in reset */
}

static uint8_t *put_le32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value; p[1] = (uint8_t)(value >> 8); p[2] = (uint8_t)(value >> 16); p[3] = (uint8_t)(value >> 24);
    return p + 4;
}

static uint8_t *record(uint8_t *p, uint32_t address, uint32_t bytes)
{
    p = put_le32(p, address);
    p = put_le32(p, bytes);
    p = put_le32(p, 1);
    return put_le32(p, 0);
}

/* Three records: ITCM, instruction cache and the DTCM tail whose second word is the firmware version a6xx_gmu_start
 * reads back from GMU_CM3_DTCM_START + 0xff8 after the copy. */
static void build_image(uint32_t version)
{
    uint8_t *p = image;
    p = record(p, 0x0, 0x100);
    for (unsigned i = 0; i < 0x100 / 4; ++i) p = put_le32(p, 0x00010000u + i * 7u);
    p = record(p, ICACHE_IOVA, 0x200);
    for (unsigned i = 0; i < 0x200 / 4; ++i) p = put_le32(p, 0x00020000u + i * 13u);
    p = record(p, DTCM_BASE + 0x3fdc, 0x20);
    p = put_le32(p, 0xfeedfaceu);
    p = put_le32(p, version);
    for (unsigned i = 0; i < 6; ++i) p = put_le32(p, 0x00030002u + i);
    image_bytes = (size_t)(p - image);
    assert(image_bytes == 16 * 3 + 0x100 + 0x200 + 0x20);
}

static Sdm845GmuDevice new_device(void)
{
    Sdm845GmuDevice device;
    memset(&device, 0, sizeof device);
    device.io.cookie = &fake;
    device.io.bytes[Sdm845GmuCore] = SDM845_GMU_CORE_BYTES;
    device.io.bytes[Sdm845GmuRscc] = SDM845_GMU_RSCC_BYTES;
    device.io.bytes[Sdm845GmuPdc] = SDM845_GMU_PDC_BYTES;
    device.io.read32 = fake_read;
    device.io.write32 = fake_write;
    device.io.barrier = fake_barrier;
    device.services.cookie = &fake;
    device.services.now_us = fake_now;
    device.services.wait_us = fake_wait;
    return device;
}

static Sdm845GmuConfig new_config(uint32_t version)
{
    build_image(version);
    Sdm845GmuConfig config;
    memset(&config, 0, sizeof config);
    config.chip_id = SDM845_GMU_CHIP_ID;
    config.firmware = image;
    config.firmware_bytes = image_bytes;
    config.icache = (Sdm845GmuMemory){(volatile uint32_t *)icache, sizeof icache, ICACHE_IOVA};
    config.dummy = (Sdm845GmuMemory){(volatile uint32_t *)dummy, sizeof dummy, DUMMY_IOVA};
    config.log = (Sdm845GmuMemory){(volatile uint32_t *)log_memory, sizeof log_memory, LOG_IOVA};
    config.hfi = (Sdm845GmuMemory){(volatile uint32_t *)hfi_memory, sizeof hfi_memory, HFI_IOVA};
    config.poll_budget = 64;
    return config;
}

static void expect_success(void)
{
    reset_fake();
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = new_config(0x20010005u);
    Sdm845GmuResult result;
    assert(Sdm845GmuLoadAndStartHfi(&device, &config, &result) == Sdm845GmuSuccess);
    assert(result.phase == 8 && result.blocks == 3);
    /* reset_verified reports the failure quarantine: on success the GMU is running, so it stays 0 (ShengGmuHostTests.c
     * line 193 asserts the same). */
    assert(!result.reset_verified && result.memory_changed && result.firmware_ready_observed && result.hfi_ready_observed);
    assert(result.resources_must_retain == 1);
    assert(result.firmware_version == 0x20010005u && result.firmware_init_result == 0x100u && result.hfi_status == 1);
    assert(fake.modern_ready == 1 && fake.legacy_ready == 0);
    /* Phase 1's read-only observations and phase 6's two reset writes. */
    assert(fake.core[GMU_CM3_SYSRESET] == 0);
    /* Phase 4: the ITCM and DTCM went through the registers, the icache through memory, and the image is what landed. */
    assert(fake.core[CM3_ITCM_START] == 0x00010000u && fake.core[CM3_ITCM_START + 0x3f] == 0x00010000u + 0x3fu * 7u);
    assert(fake.core[CM3_DTCM_START + 0xff7] == 0xfeedfaceu && fake.core[CM3_DTCM_START + 0xff8] == 0x20010005u);
    assert(((volatile uint32_t *)icache)[0] == 0x00020000u && ((volatile uint32_t *)icache)[0x7f] == 0x00020000u + 0x7fu * 13u);
    assert(((volatile uint32_t *)icache)[0x80] == 0);   /* the zero of phase 4 was not overwritten past the payload */
    /* Phase 5: Linux's a6xx_gmu_fw_start boot registers, and the RPMh vote. */
    assert(fake.core[GMU_CM3_FW_INIT_RESULT] == 0x100u);
    assert(fake.core[GMU_CM3_BOOT_CONFIG] == 2u);
    assert(fake.core[GMU_HFI_QTBL_ADDR] == HFI_IOVA && fake.core[GMU_HFI_QTBL_INFO] == 1u);
    assert(fake.core[GMU_AHB_FENCE_RANGE_0] == ((1u << 31) | (0xau << 18) | 0xa0u));
    assert(fake.core[GMU_CM3_CFG] == 0x4052u);
    assert(fake.core[GMU_HFI_SFR_ADDR] == 0x06030100u);   /* chip id 0x06030001: minor and patch repacked into four bits */
    assert(fake.core[GMU_PWR_COL_CP_MSG] == (LOG_IOVA | 3u));
    assert(fake.core[GMU_SYS_BUS_CONFIG] == 1u && fake.core[GMU_ICACHE_CONFIG] == 1u && fake.core[GMU_DCACHE_CONFIG] == 1u);
    assert(fake.core[GMU_PWR_COL_INTER_FRAME_CTRL] == 0x9c40400u);
    assert(fake.core[GMU_RPMH_CTRL] == RPMH_VOTES);
    /* Phase 2 and 3: the interrupt clear/mask, the RSC microcode, the PDC start/enable, the wake request. */
    assert(fake.core[GMU_AO_HOST_INTERRUPT_MASK] == (~AO_FATAL_MASK));
    assert(fake.core[GMU_GMU2HOST_INTR_MASK] == 0);     /* only a6xx_gmu_resume masks it, after the HFI start */
    assert(fake.core[GMU_CX_FALNEXT_INTF] == 1u && fake.core[GMU_CX_FAL_INTF] == 1u && fake.core[GMU_GENERAL_7] == 1u);
    assert(fake.rscc[RSCC_RSC_STATUS0_DRV0] == 1u << 24);
    assert(fake.rscc[RSCC_PDC_SLAVE_ID_DRV0] == 1u);
    assert(fake.rscc[RSCC_PDC_SEQ_START_ADDR] == 0x4520u && fake.rscc[RSCC_PDC_MATCH_VALUE_LO] == 0x4510u &&
           fake.rscc[RSCC_PDC_MATCH_VALUE_HI] == 0x4514u && fake.rscc[RSCC_OVERRIDE_START_ADDR] == 0u);
    assert(fake.rscc[RSCC_HIDDEN_TCS_CMD0_DATA] == 0u && fake.rscc[RSCC_HIDDEN_TCS_CMD0_ADDR] == 0u);
    assert(fake.rscc[RSCC_HIDDEN_TCS_CMD0_DATA + 4] == 0x80000000u);
    assert(fake.rscc[RSCC_SEQ_MEM_0_DRV0] == 0xa7a506a0u && fake.rscc[RSCC_SEQ_MEM_0_DRV0 + 1] == 0xa1e6a6e7u);
    assert(fake.rscc[RSCC_SEQ_MEM_0_DRV0 + 2] == 0xa2e081e1u && fake.rscc[RSCC_SEQ_MEM_0_DRV0 + 3] == 0xe9a982e2u);
    assert(fake.rscc[RSCC_SEQ_MEM_0_DRV0 + 4] == 0x0020e8a8u);
    assert(fake.pdc[PDC_GPU_ENABLE_PDC] == 0x80000001u && fake.pdc[PDC_GPU_SEQ_START_ADDR] == 0u);
    assert(fake.core[GMU_PWR_COL_CP_RESP] == 0u);
    assert(fake.core[GMU_RSCC_CONTROL_REQ] == 0u);
    /* Phase 7: HFI init was written and the ready status was polled. */
    assert(fake.core[GMU_HFI_CTRL_INIT] == 1u && fake.core[GMU_HFI_CTRL_STATUS] == 1u);
    /* The transport's initialize-stopped image, then the second attempt refused without a write. */
    assert(device.hfi.shared == (volatile uint32_t *)hfi_memory && device.hfi.iova == HFI_IOVA);
    assert(hfi_memory[0] == 0 && ((volatile uint32_t *)hfi_memory)[1] == 168 && ((volatile uint32_t *)hfi_memory)[2] == 6);
    const unsigned writes = fake.writes;
    assert(Sdm845GmuLoadAndStartHfi(&device, &config, &result) == Sdm845GmuBusy);
    assert(fake.writes == writes);
}

static void expect_legacy_version(void)
{
    reset_fake();
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = new_config(0x20010004u);
    Sdm845GmuResult result;
    assert(Sdm845GmuLoadAndStartHfi(&device, &config, &result) == Sdm845GmuSuccess);
    assert(result.firmware_init_result == 0xbabefaceu);
    assert(fake.legacy_ready == 1 && fake.modern_ready == 0);
    assert(fake.core[GMU_CM3_FW_INIT_RESULT] == 0xbabefaceu);
}

static void expect_refusal(unsigned setup_kind)
{
    reset_fake();
    if (setup_kind == 0) fake.core[GMU_CM3_SYSRESET] = 0;          /* the GMU is already running */
    if (setup_kind == 1) fake.seq_busy = 1;                         /* the RSC sequencer is not idle */
    if (setup_kind == 2) fake.core[GMU_HFI_CTRL_STATUS] = 1;        /* a stale HFI session is ready */
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = new_config(0x20010005u);
    Sdm845GmuResult result;
    const Sdm845GmuStatus expected[] = {Sdm845GmuBusy, Sdm845GmuBusy, Sdm845GmuStateMismatch};
    assert(Sdm845GmuLoadAndStartHfi(&device, &config, &result) == expected[setup_kind]);
    assert(result.phase == 1 && result.write_attempts == 0);
    /* The held-in-reset observation is recorded before the sequencer and HFI checks, so a later phase-1 refusal keeps it. */
    assert(result.reset_verified == (setup_kind == 0 ? 0u : 1u));
    assert(fake.writes == 0 && device.poisoned == 0 && device.boot_attempted == 0);
}

static void expect_cm3_fault(void)
{
    reset_fake();
    fake.fault_on_hfi_init = 1;   /* round 332: the CM3's only fatal exit is HFI_CTRL_INIT */
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = new_config(0x20010005u);
    Sdm845GmuResult result;
    assert(Sdm845GmuLoadAndStartHfi(&device, &config, &result) == Sdm845GmuFault);
    assert(result.phase == 7 && result.cm3_fault_status & CM3_FATAL_BIT && !result.hfi_ready_observed);
    assert(device.poisoned == 1 && device.hfi.poisoned == 1);
    assert(fake.core[GMU_CM3_SYSRESET] == 1 && result.reset_verified == 1);
}

static void expect_timeout(void)
{
    reset_fake();
    fake.never_ready = 1;   /* the firmware never posts an init result */
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = new_config(0x20010005u);
    Sdm845GmuResult result;
    assert(Sdm845GmuLoadAndStartHfi(&device, &config, &result) == Sdm845GmuTimeout);
    assert(result.phase == 6 && result.firmware_ready_observed == 0);
    assert(device.poisoned == 1);
    assert(result.poll_reads == 3 + 64);   /* three phase-2/3 acknowledgements, then the budget, not a clock that never advanced */
    assert(fake.core[GMU_CM3_SYSRESET] == 1 && result.reset_verified == 1);
}

static void expect_copy_mismatch(void)
{
    reset_fake();
    fake.corrupt_dword = CM3_DTCM_START + 0xff7;   /* the DTCM payload reads back one bit off */
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = new_config(0x20010005u);
    Sdm845GmuResult result;
    assert(Sdm845GmuLoadAndStartHfi(&device, &config, &result) == Sdm845GmuStateMismatch);
    assert(result.phase == 4 && device.poisoned == 1);
    assert(fake.core[GMU_CM3_SYSRESET] == 1 && result.reset_verified == 1);
}

static void expect_io_error(void)
{
    reset_fake();
    fake.write_budget = 3;   /* the fourth write, the first RSC microcode word, fails */
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = new_config(0x20010005u);
    Sdm845GmuResult result;
    assert(Sdm845GmuLoadAndStartHfi(&device, &config, &result) == Sdm845GmuIoError);
    assert(result.phase == 2 && device.poisoned == 1);
    assert(fake.writes == 3 && result.reset_verified == 0);   /* the reset write failed too */
}

static void expect_argument(void)
{
    reset_fake();
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = new_config(0x20010005u);
    Sdm845GmuResult result;
    assert(Sdm845GmuLoadAndStartHfi(&device, &config, NULL) == Sdm845GmuArgument);
    Sdm845GmuConfig wrong = config;
    wrong.chip_id = 0x06050002u;   /* the a650/SM8250 id */
    assert(Sdm845GmuLoadAndStartHfi(&device, &wrong, &result) == Sdm845GmuArgument);
    wrong = config; wrong.firmware_bytes = 8;
    assert(Sdm845GmuLoadAndStartHfi(&device, &wrong, &result) == Sdm845GmuArgument);
    wrong = config; wrong.poll_budget = 0;
    assert(Sdm845GmuLoadAndStartHfi(&device, &wrong, &result) == Sdm845GmuArgument);
    wrong = config; wrong.hfi.iova = HFI_IOVA | 1u;
    assert(Sdm845GmuLoadAndStartHfi(&device, &wrong, &result) == Sdm845GmuArgument);
    wrong = config; wrong.log.bytes = 0x1000;   /* the log's size must be the 16 KiB PWR_COL_CP_MSG describes */
    assert(Sdm845GmuLoadAndStartHfi(&device, &wrong, &result) == Sdm845GmuArgument);
    wrong = config; wrong.log.cpu = config.hfi.cpu;   /* two regions the GMU reaches are never the same CPU memory */
    assert(Sdm845GmuLoadAndStartHfi(&device, &wrong, &result) == Sdm845GmuArgument);
    wrong = config; wrong.icache.bytes = 0x8000;   /* below the 0x4000..0x10000 window a6xx_gmu_init maps */
    assert(Sdm845GmuLoadAndStartHfi(&device, &wrong, &result) == Sdm845GmuArgument);
    wrong = config; device.io.bytes[Sdm845GmuCore] = 0x20000;
    assert(Sdm845GmuLoadAndStartHfi(&device, &wrong, &result) == Sdm845GmuArgument);
    assert(fake.writes == 0 && fake.reads == 0);
}

int main(void)
{
    expect_success();
    expect_legacy_version();
    expect_refusal(0); expect_refusal(1); expect_refusal(2);
    expect_cm3_fault();
    expect_timeout();
    expect_copy_mismatch();
    expect_io_error();
    expect_argument();
    puts("sdm845-gmu: load-and-start phases 1-8 and ten refusal, fault, timeout and mismatch controls passed");
    return 0;
}