/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for Sdm845Gmu.c: Sdm845GmuLoadAndStartHfi's register sequence from the untouched GMU through the release
 * and the HFI queues' readiness (phases 1-8), Sdm845GmuColdStart's HFI startup sequence (a6xx_hfi_start's performance,
 * bandwidth, core-start and start messages), and the votes Sdm845GmuSetFreq and Sdm845GmuPowerGx send, against a fake
 * GMU core, RSCC and PDC window model plus the documented host-only HFI peer.
 *
 * What this pins, all of it invisible until a phone boots and none of it covered by a compile:
 *   - the window protocol: three extents read from IO, byte offsets are dword * 4, every poll is bounded by the budget;
 *   - the RSC microcode words this board's a630 needs and the PDC start/enable the AOP cannot do;
 *   - the firmware copy: ITCM/DTCM through GMU_CM3_*_START registers, the instruction cache and the dummy page through
 *     the CPU's view, every word read back before release;
 *   - the boot registers Linux's a6xx_gmu_fw_start writes (CM3_CFG 0x4052, the HFI table and SFR address, the AHB fence
 *     range, the log's CP_MSG, the idle level) and the RPMh vote mask;
 *   - the DTCM firmware-version gate (<= 0x20010004 gets 0xbabeface, anything newer gets 0x100 in the low 9 bits);
 *   - the startup sequencing: the four messages the caller's table becomes, one ACK each, then the GMU2HOST interrupt
 *     clear and mask a6xx_gmu_resume does; the votes' payloads, their bounds, and GX-on when SPTPRAC's off bits clear;
 *   - the failure contract: a fault or a timeout puts the GMU back in reset, verifies it, and poisons the device.
 *
 * The real AdrenoFirmware planner runs over a synthetic record image (the same 16-byte header + payload stream), so the
 * offsets and sizes the load walks are the contract's, not test-local arithmetic. The HFI transport is out of scope:
 * test_sdm845gmu_hfi.c supplies it because AdrenoHfi.c needs little-endian AArch64; the queue header it writes is the
 * one AdrenoHfi.c writes. */
#include "Sdm845Gmu.h"
#include "Sdm845GmuFirmware.h"
#include "AdrenoFirmware.h"
#include "test_sdm845gmu_hfi.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* a6xx_gmu.xml.h dword offsets, restated here instead of including the driver's enum: this test asserts the hardware
 * ABI, so a renumbered driver constant must fail here rather than agree with itself. */
enum {
    CM3_ITCM_START = 0x0c00, CM3_DTCM_START = 0x1c00,
    GMU_ICACHE_CONFIG = 0x4c00, GMU_DCACHE_CONFIG = 0x4c01, GMU_SYS_BUS_CONFIG = 0x4c0f,
    GMU_CM3_SYSRESET = 0x5000, GMU_CM3_BOOT_CONFIG = 0x5001, GMU_CM3_FW_INIT_RESULT = 0x501c, GMU_CM3_CFG = 0x502d,
    GMU_GX_SPTPRAC_POWER_CONTROL = 0x81, GMU_BOOT_SLUMBER_OPTION = 0x23f8, GMU_GX_VOTE_IDX = 0x23f9, GMU_MX_VOTE_IDX = 0x23fa,
    GMU_DCVS_ACK_OPTION = 0x23fc, GMU_DCVS_PERF_SETTING = 0x23fd, GMU_DCVS_BW_SETTING = 0x23fe, GMU_DCVS_RETURN = 0x23ff,
    GMU_SPTPRAC_PWR_CLK_STATUS = 0x50d0,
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
    PDC_GPU_SEQ_MEM_0 = 0x0000,
    PDC_GPU_TCS1_CONTROL = 0x1572, PDC_GPU_TCS1_CMD_ENABLE_BANK = 0x1573,
    PDC_GPU_TCS1_CMD_WAIT_FOR_CMPL_BANK = 0x1574, PDC_GPU_TCS1_CMD0_MSGID = 0x1575,
    PDC_GPU_TCS1_CMD0_ADDR = 0x1576, PDC_GPU_TCS1_CMD0_DATA = 0x1577,
    PDC_GPU_TCS3_CONTROL = 0x15d6, PDC_GPU_TCS3_CMD_ENABLE_BANK = 0x15d7,
    PDC_GPU_TCS3_CMD_WAIT_FOR_CMPL_BANK = 0x15d8, PDC_GPU_TCS3_CMD0_MSGID = 0x15d9,
    PDC_GPU_TCS3_CMD0_ADDR = 0x15da, PDC_GPU_TCS3_CMD0_DATA = 0x15db,
    PDC_GPU_ENABLE_PDC = 0x1140, PDC_GPU_SEQ_START_ADDR = 0x1148,
};

#define AO_FATAL_MASK 0x29u          /* WDOG_BITE | HOST_AHB_BUS_ERROR | FENCE_ERR */
#define CM3_FATAL_BIT (1u << 23)     /* A6XX_HFI_IRQ_MASK's CM3_FAULT */
#define RPMH_VOTES 0x00000f11u
#define GX_OFF_BITS 0xc0u            /* GX_HM_GDSC_POWER_OFF | GX_HM_CLK_OFF, a6xx_gmu_gx_is_on */
#define SPTPRAC_READY 0x28u          /* GMU_UP_POWER_STATE | SPTPRAC_GDSC_POWER_ON, a6xx_sptprac_enable's mask */
#define SPTPRAC_POWER_ON 0x00778000u /* what the enable step writes */
#define OOB_GPU_SET_ACK 31u          /* GMU2HOST_INTR_INFO's OOB_GPU_SET answer, a6xx_gmu_wait_for_ack */
#define OOB_GPU_SET_REQUEST 30u      /* HOST2GMU_INTR_SET's GMU_OOB_GPU_SET request */
/* a6xx_gmu_oob_bits: a legacy GMU answers the same request on 16/24 and the boot slumber request on 22/30 (a6xx_gmu.c:259),
 * which is the pair this chip uses. */
#define OOB_GPU_SET_ACK_LEGACY 24u
#define OOB_GPU_SET_REQUEST_LEGACY 16u
#define OOB_BOOT_SLUMBER_ACK 30u
#define OOB_BOOT_SLUMBER_REQUEST 22u
/* GMU_OOB_DCVS_SET: the legacy frequency path's request/ack pair and the three register values it writes. */
#define OOB_DCVS_SET_REQUEST_LEGACY 23u
#define OOB_DCVS_SET_ACK_LEGACY 31u
#define DCVS_PERF_SETTING_MODE (3u << 28)
/* a6xx_gmu_oob_bits' clear column: GPU_SET clears on 24 (legacy) or 31 (new), boot slumber on 30. */
#define OOB_GPU_SET_CLEAR_LEGACY 24u
#define OOB_GPU_SET_CLEAR_NEW 31u
#define OOB_BOOT_SLUMBER_CLEAR 30u
#define DCVS_BW_INVALID 0xffu
/* GMU_OOB_PERFCOUNTER_SET: 17/25 with a 25 clear on a legacy GMU, 28/30 with a 29 clear on a newer one. */
#define OOB_PERFCOUNTER_REQUEST_LEGACY 17u
#define OOB_PERFCOUNTER_ACK_LEGACY 25u
#define OOB_PERFCOUNTER_CLEAR_LEGACY 25u
#define OOB_PERFCOUNTER_REQUEST 28u
#define OOB_PERFCOUNTER_ACK 30u
#define OOB_PERFCOUNTER_CLEAR 29u
#define GMU_ALWAYS_ON_COUNTER_L 0x5088u
#define GMU_ALWAYS_ON_COUNTER_H 0x5089u

#define ICACHE_IOVA 0x4000u
#define DUMMY_IOVA 0x60000000u
#define LOG_IOVA 0x10000000u
#define HFI_IOVA 0x20000000u
#define DTCM_BASE 0x10004000u

typedef struct {
    uint32_t core[SDM845_GMU_CORE_BYTES / 4], rscc[SDM845_GMU_RSCC_BYTES / 4], pdc[SDM845_GMU_PDC_BYTES / 4];
    uint32_t pdcseq[SDM845_GMU_PDC_SEQ_BYTES / 4];
    uint64_t now;
    unsigned reads, writes;
    unsigned legacy_ready, modern_ready;   /* which ready value the "CM3 firmware" wrote on release */
    unsigned never_ready;                  /* leave CM3_FW_INIT_RESULT alone: exercise the phase 6 timeout */
    unsigned fault_on_hfi_init;            /* the CM3 faults when told to start its queues (round 332) */
    unsigned seq_busy;                     /* RSCC_SEQ_BUSY_DRV0 reads nonzero: the RSC is not idle */
    unsigned corrupt_dword;                /* a core dword whose reads are one bit off (0 = none) */
    unsigned write_budget;                 /* zero: unlimited; else writes fail once this many have succeeded */
    unsigned oob_never_ack;                /* GMU_OOB_GPU_SET gets no answer: PowerGx's 100-poll timeout */
    unsigned gx_never_on;                  /* the GX domain stays off after the OOB request: StateMismatch */
    unsigned boot_slumber_never_ack;       /* the legacy boot tail's GMU_OOB_BOOT_SLUMBER goes unanswered */
    unsigned sptprac_never_ready;          /* SPTPRAC never reports ready: upstream logs it and carries on */
    /* HOST2GMU_INTR_SET is write-one-to-set, so one word cannot hold the request and the clear at once: count the
     * writes that carried each bit instead of reading the word back. */
    unsigned dcvs_request_seen;
    unsigned dcvs_clear_seen;
    /* The always-on counter the timestamp read brackets, and how many of its high-word reads still answer with the
     * previous value: one torn read proves the retry, zero proves the steady path. */
    uint32_t counter_low, counter_high;
    unsigned counter_torn_reads, counter_high_reads;
    unsigned counter_never_settles;
    unsigned counter_read_fails;           /* the counter reads fail after the request went out */
    unsigned perfcounter_request_seen, perfcounter_clear_seen;
    unsigned perfcounter_never_ack;
} Fake;

static Fake fake;

static int fake_read(void *cookie, unsigned window, size_t offset, uint32_t *value)
{
    Fake *f = cookie;
    if (!value || window >= Sdm845GmuWindows || (offset & 3)) return 1;
    const size_t bytes = window == Sdm845GmuCore ? SDM845_GMU_CORE_BYTES
                        : window == Sdm845GmuRscc ? SDM845_GMU_RSCC_BYTES
                        : window == Sdm845GmuPdcSeq ? SDM845_GMU_PDC_SEQ_BYTES : SDM845_GMU_PDC_BYTES;
    if (offset + 4 > bytes) return 1;
    const uint32_t dword = (uint32_t)(offset / 4);
    uint32_t word;
    switch (window) {
    case Sdm845GmuCore:
        word = f->core[dword];
        if (dword == GMU_RSCC_CONTROL_ACK) word = f->core[GMU_RSCC_CONTROL_REQ];
        /* The always-on counter is a live register, not storage: it answers what the test seeded, and the first
         * counter_torn_reads high-word reads answer with the previous value so the reader has to try again. */
        if (dword == GMU_ALWAYS_ON_COUNTER_L) word = f->counter_low;
        if (f->counter_read_fails && (dword == GMU_ALWAYS_ON_COUNTER_L || dword == GMU_ALWAYS_ON_COUNTER_H)) return 1;
        if (dword == GMU_ALWAYS_ON_COUNTER_H) {
            ++f->counter_high_reads;
            if (f->counter_never_settles)
                /* Every pair disagrees, so the reader exhausts its attempts. */
                word = f->counter_high + ((f->counter_high_reads >> 1) & 1u);
            else
                word = f->counter_high_reads <= f->counter_torn_reads ? f->counter_high + 1u : f->counter_high;
        }
        break;
    case Sdm845GmuRscc:
        word = f->rscc[dword];
        /* The RSC raises done when it takes the stop request, exactly what a6xx_rpmh_stop polls for. */
        if (dword == RSCC_RSC_STATUS0_DRV0 && (f->core[GMU_RSCC_CONTROL_REQ] & 1)) word |= 1u << 16;
        if (dword == RSCC_SEQ_BUSY_DRV0 && f->seq_busy) word = 1;
        break;
    case Sdm845GmuPdcSeq:
        word = f->pdcseq[dword];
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
                        : window == Sdm845GmuRscc ? SDM845_GMU_RSCC_BYTES
                        : window == Sdm845GmuPdcSeq ? SDM845_GMU_PDC_SEQ_BYTES : SDM845_GMU_PDC_BYTES;
    if (offset + 4 > bytes) return 1;
    if (f->write_budget && f->writes >= f->write_budget) return 1;
    const uint32_t dword = (uint32_t)(offset / 4);
    if (window != Sdm845GmuCore) {
        if (window == Sdm845GmuRscc) f->rscc[dword] = value;
        else if (window == Sdm845GmuPdcSeq) f->pdcseq[dword] = value;
        else f->pdc[dword] = value;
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
    } else if (dword == GMU_HOST2GMU_INTR_SET) {
        f->core[dword] = value;
        /* The GMU firmware answers the out-of-band requests it is given. A legacy GMU answers GMU_OOB_GPU_SET on bit 24
         * (request 16) and the boot slumber on bit 30 (request 22); the newer one answers GPU_SET on bit 31 (request 30).
         * The GX headswitch and clocks come up only with a GPU_SET answer, which is why SPTPRAC's enable step leaves
         * GX_HM_GDSC_POWER_OFF and GX_HM_CLK_OFF set: those are the bits a6xx_gmu_gx_is_on reads. */
        if ((value & (1u << OOB_GPU_SET_REQUEST_LEGACY)) && !f->oob_never_ack) {
            f->core[GMU_GMU2HOST_INTR_INFO] |= 1u << OOB_GPU_SET_ACK_LEGACY;
            if (!f->gx_never_on) f->core[GMU_SPTPRAC_PWR_CLK_STATUS] &= ~GX_OFF_BITS;
        }
        if ((value & (1u << OOB_BOOT_SLUMBER_REQUEST)) && !f->boot_slumber_never_ack)
            f->core[GMU_GMU2HOST_INTR_INFO] |= 1u << OOB_BOOT_SLUMBER_ACK;
        if ((value & (1u << OOB_GPU_SET_REQUEST)) && !f->oob_never_ack) {
            f->core[GMU_GMU2HOST_INTR_INFO] |= 1u << OOB_GPU_SET_ACK;
            if (!f->gx_never_on) f->core[GMU_SPTPRAC_PWR_CLK_STATUS] &= ~GX_OFF_BITS;
        }
        /* The legacy frequency path asks for GMU_OOB_DCVS_SET on bit 23 and then clears it by writing bit 31 to this same
         * register (a6xx_gmu_clear_oob writes CLEAR through HOST2GMU_INTR_SET). Only the request raises the answer; the clear
         * leaves GMU_DCVS_RETURN alone, which the test seeds. */
        if (value & (1u << OOB_DCVS_SET_REQUEST_LEGACY)) ++f->dcvs_request_seen;
        if (value & (1u << OOB_DCVS_SET_ACK_LEGACY)) ++f->dcvs_clear_seen;
        if ((value & (1u << OOB_DCVS_SET_REQUEST_LEGACY)) && !f->oob_never_ack)
            f->core[GMU_GMU2HOST_INTR_INFO] |= 1u << OOB_DCVS_SET_ACK_LEGACY;
        /* GMU_OOB_PERFCOUNTER_SET: the legacy GMU answers 17 on 25, the newer one 28 on 30. The clear bit is
         * counted, not answered -- a6xx_gmu_clear_oob writes it through this same register and expects nothing
         * back, which is why the two families' clear bits are distinct from their ack bits only on the newer one. */
        if ((value & (1u << OOB_PERFCOUNTER_REQUEST_LEGACY)) && !f->perfcounter_never_ack) {
            ++f->perfcounter_request_seen;
            f->core[GMU_GMU2HOST_INTR_INFO] |= 1u << OOB_PERFCOUNTER_ACK_LEGACY;
        }
        if ((value & (1u << OOB_PERFCOUNTER_REQUEST)) && !f->perfcounter_never_ack) {
            ++f->perfcounter_request_seen;
            f->core[GMU_GMU2HOST_INTR_INFO] |= 1u << OOB_PERFCOUNTER_ACK;
        }
        if (value & (1u << OOB_PERFCOUNTER_CLEAR_LEGACY)) ++f->perfcounter_clear_seen;
        if (value & (1u << OOB_PERFCOUNTER_CLEAR)) ++f->perfcounter_clear_seen;
    } else if (dword == GMU_GX_SPTPRAC_POWER_CONTROL) {
        f->core[dword] = value;
        /* a6xx_sptprac_enable's 0x778000 brings up GMU_UP_POWER_STATE and the SPTPRAC domain; the GX headswitch is not part
         * of it, so the off bits stay set until the GPU_SET answer above. */
        if (value == SPTPRAC_POWER_ON && !f->sptprac_never_ready) f->core[GMU_SPTPRAC_PWR_CLK_STATUS] |= SPTPRAC_READY;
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
/* An a630 has no dummy page but does need a 16 KiB debug buffer for INIT; a650-style configs leave it unused. */
_Alignas(4096) static uint8_t debug_memory[0x4000];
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
    fake.core[GMU_SPTPRAC_PWR_CLK_STATUS] = GX_OFF_BITS;   /* and its GX domain is off until PowerGx */
    TestHfiReset();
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
    device.io.bytes[Sdm845GmuPdcSeq] = SDM845_GMU_PDC_SEQ_BYTES;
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

/* The startup table ColdStart is given: the off and 257 MHz GPU levels, the GMU's off and 200 MHz levels, one CNOC and
 * one DDR bandwidth level with the BCM addresses the board build also uses. Votes and addresses are platform inputs the
 * protocol library never guesses, so the test states them. */
static AdrenoHfiStartupConfig new_startup(void)
{
    AdrenoHfiStartupConfig startup;
    memset(&startup, 0, sizeof startup);
    startup.gpu_count = 2;
    startup.gmu_count = 2;
    startup.gpu[0] = (AdrenoHfiPerformanceLevel){0, 0};
    startup.gpu[1] = (AdrenoHfiPerformanceLevel){257000000u, 64};
    startup.gmu[0] = (AdrenoHfiPerformanceLevel){0, 0};
    startup.gmu[1] = (AdrenoHfiPerformanceLevel){200000000u, 48};
    startup.bandwidth_count = 1;
    startup.cnoc_count = 1;
    startup.ddr_count = 1;
    startup.cnoc_wait_mask = 1;
    startup.ddr_wait_mask = 1;
    startup.cnoc_addresses[0] = 0x40000000u;
    startup.cnoc_data[0][0] = 0x40000000u;
    startup.ddr_addresses[0] = 0x60000000u;
    startup.ddr_data[0][0] = 0x60000000u;
    return startup;
}

static const Sdm845GmuStartupLimits startup_limits = {8, 100, 10000, 100000};

/* A CM3 fault the peer raises with its second answer: ColdStart's health callback must catch it at the next stage
 * boundary, before the next message is published. */
static void raise_cm3_fault_after_two(uint32_t acknowledgements)
{
    assert(acknowledgements == 2);
    fake.core[GMU_GMU2HOST_INTR_INFO] |= CM3_FATAL_BIT;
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
    /* The sequencer block. a6xx_gmu_rpmh_init only skips it for a650/a660, whose PDC lives in
     * the AOP; an a630 owns its own, and it is a block of its own at its own address: Linux
     * writes this microcode through `seqptr` (the `gmu_pdc_seq` resource) and the TCS banks
     * below through `pdcptr`, so a port that sends both to one window writes the microcode
     * into the TCS registers. */
    assert(fake.pdcseq[PDC_GPU_SEQ_MEM_0] == 0xfebea1e1u && fake.pdcseq[PDC_GPU_SEQ_MEM_0 + 1] == 0xa5a4a3a2u);
    assert(fake.pdcseq[PDC_GPU_SEQ_MEM_0 + 2] == 0x8382a6e0u && fake.pdcseq[PDC_GPU_SEQ_MEM_0 + 3] == 0xbce3e284u);
    assert(fake.pdcseq[PDC_GPU_SEQ_MEM_0 + 4] == 0x002081fcu);
    assert(fake.pdc[PDC_GPU_TCS1_CMD_ENABLE_BANK] == 7u && fake.pdc[PDC_GPU_TCS1_CMD_WAIT_FOR_CMPL_BANK] == 0u);
    assert(fake.pdc[PDC_GPU_TCS1_CONTROL] == 0u);
    assert(fake.pdc[PDC_GPU_TCS1_CMD0_MSGID] == 0x10108u && fake.pdc[PDC_GPU_TCS1_CMD0_ADDR] == 0x30010u);
    assert(fake.pdc[PDC_GPU_TCS1_CMD0_DATA] == 1u);
    assert(fake.pdc[PDC_GPU_TCS1_CMD0_ADDR + 4] == 0x30000u && fake.pdc[PDC_GPU_TCS1_CMD0_DATA + 4] == 0u);
    assert(fake.pdc[PDC_GPU_TCS1_CMD0_ADDR + 8] == 0x30080u && fake.pdc[PDC_GPU_TCS1_CMD0_DATA + 8] == 0u);
    assert(fake.pdc[PDC_GPU_TCS3_CMD_ENABLE_BANK] == 7u && fake.pdc[PDC_GPU_TCS3_CMD_WAIT_FOR_CMPL_BANK] == 0u);
    assert(fake.pdc[PDC_GPU_TCS3_CONTROL] == 0u);
    assert(fake.pdc[PDC_GPU_TCS3_CMD0_MSGID] == 0x10108u && fake.pdc[PDC_GPU_TCS3_CMD0_ADDR] == 0x30010u);
    assert(fake.pdc[PDC_GPU_TCS3_CMD0_DATA] == 2u);
    assert(fake.pdc[PDC_GPU_TCS3_CMD0_ADDR + 4] == 0x30000u && fake.pdc[PDC_GPU_TCS3_CMD0_DATA + 4] == 3u);
    assert(fake.pdc[PDC_GPU_TCS3_CMD0_ADDR + 8] == 0x30080u && fake.pdc[PDC_GPU_TCS3_CMD0_DATA + 8] == 3u);
    assert(fake.core[GMU_PWR_COL_CP_RESP] == 0u);
    assert(fake.core[GMU_RSCC_CONTROL_REQ] == 0u);
    /* Phase 7: HFI init was written and the ready status was polled. */
    assert(fake.core[GMU_HFI_CTRL_INIT] == 1u && fake.core[GMU_HFI_CTRL_STATUS] == 1u);
    /* The transport's initialize-stopped image, then the second attempt refused without a write. */
    assert(device.hfi.shared == (volatile uint32_t *)hfi_memory && device.hfi.iova == HFI_IOVA);
    assert(hfi_memory[0] == 0 && ((volatile uint32_t *)hfi_memory)[1] == 120 && ((volatile uint32_t *)hfi_memory)[2] == 6);
    /* Two queues, and the response one is the id this config's family polls. This case leaves `legacy` clear, so the
     * response queue is 0xa01; the a630 case below (legacy_config) requires 0xa04. */
    assert(((volatile uint32_t *)hfi_memory)[4] == 2 && ((volatile uint32_t *)hfi_memory)[5] == 2);
    assert(((volatile uint32_t *)hfi_memory)[6 + 12 + 2] == 0xa01 && device.hfi.legacy == 0);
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

/* The image the board actually ships (firmware/a630_gmu.bin, 32768 bytes), loaded the way its chip loads it. The
 * a630 is legacy (a6xx_gmu.c:1640), so the file is copied word by word into GMU_CM3_ITCM_START: no record header is
 * walked, and the copy runs on into DTCM because the file covers both TCMs. */
static Sdm845GmuConfig legacy_config(void)
{
    Sdm845GmuConfig config;
    memset(&config, 0, sizeof config);
    config.chip_id = SDM845_GMU_CHIP_ID;
    config.legacy = 1;
    config.firmware = Sdm845GmuFirmwareImage;
    config.firmware_bytes = Sdm845GmuFirmwareImageSize;
    /* The a630 has neither an icache nor a dummy page, so their geometry is not the a650's: one small page at an
     * address the a650 would refuse, and one page high up. The loader must not read through either of them. */
    config.icache = (Sdm845GmuMemory){(volatile uint32_t *)icache, 0x1000, 0x00008000u};
    config.dummy = (Sdm845GmuMemory){(volatile uint32_t *)dummy, sizeof dummy, 0x70000000u};
    config.log = (Sdm845GmuMemory){(volatile uint32_t *)log_memory, sizeof log_memory, LOG_IOVA};
    config.hfi = (Sdm845GmuMemory){(volatile uint32_t *)hfi_memory, sizeof hfi_memory, HFI_IOVA};
    /* INIT hands the firmware a 16 KiB debug buffer; a6xx_gmu.c allocates one for an a630 and no icache or dummy page. */
    config.debug = (Sdm845GmuMemory){(volatile uint32_t *)debug_memory, sizeof debug_memory, 0x60000000u};
    config.poll_budget = 64;
    return config;
}

/* The first word of the real file is 0x00043f80, an initial stack pointer, where a block header would have to put an
 * address inside one of the four regions -- and the walk of that "header" asks for 36767434797 bytes. This pins the
 * bulk copy, the ready value the DTCM word selects, and the untouched words past the end of the file. */
static void expect_legacy_image(void)
{
    reset_fake();
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = legacy_config();
    Sdm845GmuResult result;
    assert(Sdm845GmuLoadAndStartHfi(&device, &config, &result) == Sdm845GmuSuccess);
    assert(result.phase == 8 && result.blocks == 0);
    assert(fake.core[CM3_ITCM_START] == 0x00043f80u && fake.core[CM3_ITCM_START + 1] == 0x00000009u);
    assert(fake.core[CM3_ITCM_START + 8191] == 0u);
    /* Words after the file, still inside the 0x30000-byte core window, are not written by the copy. */
    assert(fake.core[CM3_ITCM_START + 8192] == 0u);
    /* Image word 2046 lands on the DTCM version word and is zero, which is what selects the legacy ready value. */
    assert(fake.core[CM3_DTCM_START + 0xff8] == 0u && result.firmware_version == 0u);
    assert(result.firmware_init_result == 0xbabefaceu && result.hfi_status == 1);
    assert(fake.legacy_ready == 1 && fake.modern_ready == 0);
    /* The table this boot published: two queues, and the response one carries the legacy id 4 that the a630's firmware
     * polls (a6xx_hfi_init's `gmu->legacy ? 4 : 1`). */
    assert(((volatile uint32_t *)hfi_memory)[1] == 120 && ((volatile uint32_t *)hfi_memory)[4] == 2);
    assert(((volatile uint32_t *)hfi_memory)[6 + 12 + 2] == 0xa04 && device.hfi.legacy == 1);
    assert(result.firmware_ready_observed && result.hfi_ready_observed);
    /* The two CX FAL interfaces belong to the a650 family (upstream guards them with
     * adreno_is_a650_family); a legacy boot must leave both registers at zero. */
    assert(fake.core[GMU_CX_FALNEXT_INTF] == 0u && fake.core[GMU_CX_FAL_INTF] == 0u);
    /* The legacy tail between the release and the HFI start: the rail request (boot slumber option cleared, the arc vote
     * split into the GX and MX indices, the 22/30 handshake) and SPTPRAC's 0x778000, whose 0x38 mask reports ready while
     * the GX headswitch bits stay set until the GPU_SET answer. */
    assert(result.gx_rail_observed == 1 && result.boot_vote == 0u);
    assert(fake.core[GMU_BOOT_SLUMBER_OPTION] == 0u && fake.core[GMU_GX_VOTE_IDX] == 0u && fake.core[GMU_MX_VOTE_IDX] == 0u);
    assert(result.boot_info & (1u << OOB_BOOT_SLUMBER_ACK));
    assert(result.sptprac_observed == 1 && result.sptprac_status == (GX_OFF_BITS | SPTPRAC_READY));
    assert(fake.core[GMU_GX_SPTPRAC_POWER_CONTROL] == SPTPRAC_POWER_ON);
    /* An image over 0x8000 is refused before anything is written (upstream: "GMU firmware is bigger than ..."). */
    config.firmware_bytes = 0x8004;
    Sdm845GmuDevice second = new_device();
    assert(Sdm845GmuLoadAndStartHfi(&second, &config, &result) == Sdm845GmuFirmware);
    /* A GMU that never reports SPTPRAC ready must not fail the boot: upstream logs the timeout and goes on to ask for the
     * HFI queues, and the status word is what tells a caller the domain did not come up. */
    reset_fake();
    fake.sptprac_never_ready = 1;
    config.firmware_bytes = Sdm845GmuFirmwareImageSize;
    Sdm845GmuDevice slow = new_device();
    assert(Sdm845GmuLoadAndStartHfi(&slow, &config, &result) == Sdm845GmuSuccess);
    assert(result.phase == 8 && result.sptprac_observed == 0 && result.sptprac_status == GX_OFF_BITS);
    assert(result.hfi_ready_observed == 1);
    fake.sptprac_never_ready = 0;
    /* The real image through the whole cold start: the HFI startup messages are the chip's own (4, 3, 14, 10). */
    reset_fake();
    Sdm845GmuDevice third = new_device();
    config.firmware_bytes = Sdm845GmuFirmwareImageSize;
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GmuStartupResult startup_result;
    assert(Sdm845GmuColdStart(&third, &config, &startup, &startup_limits, &startup_result) == Sdm845GmuSuccess);
    assert(startup_result.load.blocks == 0 && startup_result.load.phase == 8);
    /* The cold start hands the rail request the highest level's arc vote (the test table's last GPU row votes 64). */
    assert(startup_result.load.boot_vote == 64u);
    assert(fake.core[GMU_GX_VOTE_IDX] == 64u && fake.core[GMU_MX_VOTE_IDX] == 0u);
    assert(startup_result.load.gx_rail_observed == 1 && startup_result.load.sptprac_observed == 1);
    /* HFI v1's sequence, not a newer GMU's: INIT, FW_VERSION, the performance table, the bandwidth table and TEST. */
    assert(TestHfiIdCount == 5);
    assert(TestHfiIds[0] == 0 && TestHfiIds[1] == 1 && TestHfiIds[2] == 4 && TestHfiIds[3] == 3 && TestHfiIds[4] == 5);
    assert(TestHfiWords[0] == 4 && TestHfiWords[1] == 1 && TestHfiWords[2] == 42 && TestHfiWords[3] == 159 && TestHfiWords[4] == 0);
    /* The last word is the boot state, and COLD is 1 (a6xx_gmu.h:31): this path just wrote the image into ITCM and
     * took the CM3 out of reset, so the firmware is booting cold whatever the field would otherwise say. */
    assert(TestHfiPayload[0][0] == 0u && TestHfiPayload[0][1] == 0x60000000u && TestHfiPayload[0][2] == 0x4000u &&
           TestHfiPayload[0][3] == 1u);
    assert(TestHfiPayload[1][0] == ((1u << 28) | (1u << 19) | (1u << 17)));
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

static void expect_cold_start(void)
{
    reset_fake();
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = new_config(0x20010005u);
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GmuStartupResult result;
    assert(Sdm845GmuColdStart(&device, &config, &startup, &startup_limits, &result) == Sdm845GmuSuccess);
    assert(result.load.phase == 8 && result.load.reset_verified == 0 && result.load.hfi_ready_observed);
    /* Four messages -- performance (4), bandwidth (3), core start (14), start (10) -- each acknowledged after one empty
     * poll; the wait between the two polls is the 100 us the protocol's wait callback asks for. */
    assert(result.protocol.stage == AdrenoHfiStageComplete);
    /* Stages 3, 4, 9 and 10 in the enum's numbering: performance, bandwidth, core start and start. */
    assert(result.protocol.acknowledged_stages == ((1u << AdrenoHfiStagePerformance) | (1u << AdrenoHfiStageBandwidth) |
                                                    (1u << AdrenoHfiStageCoreStart) | (1u << AdrenoHfiStageStart)));
    assert(result.protocol.published_commands == 4 && result.protocol.poll_reads == 8);
    assert(result.protocol.transport_status == AdrenoHfiSuccess && result.protocol.firmware_error == 0);
    assert(result.protocol.elapsed_us == 4 * 100);
    assert(TestHfiIdCount == 4 && TestHfiIds[0] == 4 && TestHfiIds[1] == 3 && TestHfiIds[2] == 14 && TestHfiIds[3] == 10);
    assert(TestHfiWords[0] == 58 && TestHfiWords[1] == 159 && TestHfiWords[2] == 1 && TestHfiWords[3] == 0);
    /* The performance table: the two GPU levels and the two GMU levels with their votes and kHz values, in order. */
    assert(TestHfiPayload[0][0] == 2 && TestHfiPayload[0][1] == 2);
    assert(TestHfiPayload[0][2] == 0 && TestHfiPayload[0][3] == 0xffffffffu && TestHfiPayload[0][4] == 0);
    assert(TestHfiPayload[0][5] == 64 && TestHfiPayload[0][6] == 0xffffffffu && TestHfiPayload[0][7] == 257000u);
    assert(TestHfiPayload[0][50] == 0 && TestHfiPayload[0][51] == 0);
    assert(TestHfiPayload[0][52] == 48 && TestHfiPayload[0][53] == 200000u);
    /* The bandwidth table: one level, one CNOC vote and one DDR vote, their addresses and data. */
    assert(TestHfiPayload[1][0] == 1 && TestHfiPayload[1][1] == 1 && TestHfiPayload[1][2] == 1);
    assert(TestHfiPayload[1][3] == 1 && TestHfiPayload[1][4] == 1);
    assert(TestHfiPayload[1][5] == 0x40000000u && TestHfiPayload[1][11] == 0x40000000u);
    assert(TestHfiPayload[1][23] == 0x60000000u && TestHfiPayload[1][31] == 0x60000000u);
    assert(TestHfiPayload[2][0] == 0);
    /* a6xx_gmu_resume after a6xx_hfi_start: clear GMU2HOST, unmask only the CM3 fault. */
    assert(fake.core[GMU_GMU2HOST_INTR_CLR] == 0xffffffffu);
    assert(fake.core[GMU_GMU2HOST_INTR_MASK] == ~CM3_FATAL_BIT);
    assert(device.startup.completed == 1);
    /* One attempt per device: a second cold start is refused before it publishes anything. */
    const unsigned sends = TestHfiSends;
    assert(Sdm845GmuColdStart(&device, &config, &startup, &startup_limits, &result) == Sdm845GmuBusy);
    assert(TestHfiSends == sends);
}

static void expect_cold_start_timeout(void)
{
    reset_fake();
    TestHfiSilent = 1;   /* the GMU never answers the first startup message */
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = new_config(0x20010005u);
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GmuStartupResult result;
    assert(Sdm845GmuColdStart(&device, &config, &startup, &startup_limits, &result) == Sdm845GmuTimeout);
    assert(result.protocol_status == AdrenoHfiStartupTimeout);
    assert(result.protocol.stage == AdrenoHfiStagePerformance);
    assert(result.protocol.published_commands == 1 && result.protocol.poll_reads == 8);
    assert(result.protocol.elapsed_us == 7 * 100);
    /* The load succeeded, but a startup failure still puts the GMU back in reset and poisons it. */
    assert(device.poisoned == 1 && device.startup.poisoned == 1 && device.hfi.poisoned == 1);
    assert(fake.core[GMU_CM3_SYSRESET] == 1 && result.load.reset_verified == 1);
}

static void expect_cold_start_firmware_error(void)
{
    reset_fake();
    TestHfiFirmwareError = 0x1234u;
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = new_config(0x20010005u);
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GmuStartupResult result;
    assert(Sdm845GmuColdStart(&device, &config, &startup, &startup_limits, &result) == Sdm845GmuProtocolError);
    assert(result.protocol_status == AdrenoHfiStartupTransportError);
    assert(result.protocol.transport_status == AdrenoHfiFirmwareError);
    assert(result.protocol.stage == AdrenoHfiStagePerformance && result.protocol.firmware_error == 0x1234u);
    assert(device.poisoned == 1 && fake.core[GMU_CM3_SYSRESET] == 1 && result.load.reset_verified == 1);
}

static void expect_cold_start_health_fault(void)
{
    reset_fake();
    TestHfiFaultAfterAcks = 2;
    TestHfiAckHook = raise_cm3_fault_after_two;
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = new_config(0x20010005u);
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GmuStartupResult result;
    assert(Sdm845GmuColdStart(&device, &config, &startup, &startup_limits, &result) == Sdm845GmuFault);
    assert(result.protocol_status == AdrenoHfiStartupPlatformFault);
    assert(result.protocol.stage == AdrenoHfiStageBandwidth);
    assert(result.protocol.acknowledged_stages == 1u << AdrenoHfiStagePerformance);
    assert(result.health_status == Sdm845GmuFault && result.load.cm3_fault_status == CM3_FATAL_BIT);
    assert(device.poisoned == 1 && fake.core[GMU_CM3_SYSRESET] == 1 && result.load.reset_verified == 1);
}

static void expect_cold_start_argument(void)
{
    reset_fake();
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = new_config(0x20010005u);
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GmuStartupResult result;
    assert(Sdm845GmuColdStart(&device, &config, &startup, &startup_limits, NULL) == Sdm845GmuArgument);
    assert(Sdm845GmuColdStart(NULL, &config, &startup, &startup_limits, &result) == Sdm845GmuArgument);
    assert(Sdm845GmuColdStart(&device, NULL, &startup, &startup_limits, &result) == Sdm845GmuArgument);
    assert(Sdm845GmuColdStart(&device, &config, NULL, &startup_limits, &result) == Sdm845GmuArgument);
    assert(Sdm845GmuColdStart(&device, &config, &startup, NULL, &result) == Sdm845GmuArgument);
    /* The service limits: a zero poll budget, a zero wait, a command budget at the total, and one past the contract. */
    Sdm845GmuStartupLimits limits = startup_limits;
    limits.polls_per_command = 0;
    assert(Sdm845GmuColdStart(&device, &config, &startup, &limits, &result) == Sdm845GmuArgument);
    limits = startup_limits; limits.wait_interval_us = 0;
    assert(Sdm845GmuColdStart(&device, &config, &startup, &limits, &result) == Sdm845GmuArgument);
    limits = startup_limits; limits.total_timeout_us = limits.command_timeout_us - 1;
    assert(Sdm845GmuColdStart(&device, &config, &startup, &limits, &result) == Sdm845GmuArgument);
    /* The table itself: the off level must come first and the frequencies must ascend. */
    AdrenoHfiStartupConfig bad = startup;
    bad.gpu[0].hz = bad.gpu[1].hz;
    assert(Sdm845GmuColdStart(&device, &config, &bad, &startup_limits, &result) == Sdm845GmuArgument);
    assert(fake.writes == 0 && TestHfiSends == 0);
}

static void expect_set_freq(void)
{
    reset_fake();
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = new_config(0x20010005u);
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GmuStartupResult started;
    Sdm845GmuGxResult gx;
    assert(Sdm845GmuColdStart(&device, &config, &startup, &startup_limits, &started) == Sdm845GmuSuccess);
    assert(Sdm845GmuSetFreq(&device, 5, &gx) == Sdm845GmuSuccess);
    assert(gx.vote_status == AdrenoHfiSuccess && gx.vote_error == 0 && gx.gx_on == 1);
    assert(TestHfiIdCount == 5 && TestHfiIds[4] == 30 && TestHfiWords[4] == 3);
    assert(TestHfiPayload[4][0] == 1 && TestHfiPayload[4][1] == 5 && TestHfiPayload[4][2] == 0);
    assert(TestHfiExchanges == 1);
    /* The bounds a6xx_hfi_set_freq enforces: seven levels above off, and a vote means the cold start already ran. */
    assert(Sdm845GmuSetFreq(&device, 0, &gx) == Sdm845GmuArgument);
    assert(Sdm845GmuSetFreq(&device, 8, &gx) == Sdm845GmuArgument);
    Sdm845GmuDevice fresh = new_device();
    assert(Sdm845GmuSetFreq(&fresh, 3, &gx) == Sdm845GmuStateMismatch);
    /* A firmware error on the vote is a protocol error; a silent peer is a timeout that poisons the transport. */
    TestHfiFirmwareError = 0x77u;
    assert(Sdm845GmuSetFreq(&device, 2, &gx) == Sdm845GmuProtocolError);
    assert(gx.vote_status == AdrenoHfiFirmwareError && gx.vote_error == 0x77u);
    TestHfiFirmwareError = 0;
    TestHfiSilent = 1;
    assert(Sdm845GmuSetFreq(&device, 7, &gx) == Sdm845GmuTimeout);
    assert(gx.vote_status == AdrenoHfiTimeout && device.hfi.poisoned == 1);
    assert(Sdm845GmuSetFreq(&device, 3, &gx) == Sdm845GmuPoisoned);
    /* The non-legacy path is the HFI command alone: none of the four DCVS words may move on this chip's sibling. */
    assert(fake.core[GMU_DCVS_ACK_OPTION] == 0u && fake.core[GMU_DCVS_PERF_SETTING] == 0u &&
           fake.core[GMU_DCVS_BW_SETTING] == 0u && fake.core[GMU_DCVS_RETURN] == 0u);
}

/* An a630's frequency change: the DCVS registers and the GMU_OOB_DCVS_SET handshake, with the answer left in the return word
 * rather than an HFI reply (a6xx_gmu_set_freq's legacy branch). */
static void expect_set_freq_legacy(void)
{
    reset_fake();
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = legacy_config();
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GmuStartupResult started;
    Sdm845GmuGxResult gx;
    assert(Sdm845GmuColdStart(&device, &config, &startup, &startup_limits, &started) == Sdm845GmuSuccess);
    assert(device.legacy == 1);
    assert(Sdm845GmuSetFreq(&device, 5, &gx) == Sdm845GmuSuccess);
    assert(gx.gx_on == 1 && gx.vote_status == AdrenoHfiSuccess && gx.vote_error == 0);
    assert(gx.dcvs_return == 0u);
    /* The three settings a6xx_gmu_set_freq writes: no ack option, mode 3 with the level in the low nibble, no bw index. */
    assert(fake.core[GMU_DCVS_ACK_OPTION] == 0u);
    assert(fake.core[GMU_DCVS_PERF_SETTING] == (DCVS_PERF_SETTING_MODE | 5u));
    assert(fake.core[GMU_DCVS_BW_SETTING] == DCVS_BW_INVALID);
    /* The handshake asked on bit 23, was answered on bit 31, and was cleared by writing bit 31 to the request register. */
    assert(fake.dcvs_request_seen == 1u && fake.dcvs_clear_seen == 1u);
    assert((gx.oob_info & (1u << OOB_DCVS_SET_ACK_LEGACY)) != 0u && gx.oob_polls == 1u);
    /* No HFI traffic beyond the four startup messages: this chip's firmware has no GX_BW_PERF_VOTE handler to answer. */
    assert(TestHfiIdCount == 5u); /* no HFI traffic beyond the five startup messages */
    /* A non-zero GMU_DCVS_RETURN is Linux's log line, not a failure: the status stays Success and the word is visible. */
    fake.core[GMU_DCVS_RETURN] = 0x77u;
    assert(Sdm845GmuSetFreq(&device, 3, &gx) == Sdm845GmuSuccess);
    assert(gx.dcvs_return == 0x77u && fake.core[GMU_DCVS_PERF_SETTING] == (DCVS_PERF_SETTING_MODE | 3u));
    /* A GMU that never answers the request is the one failure: the level was written and nothing confirmed it. */
    reset_fake();
    Sdm845GmuDevice mute = new_device();
    assert(Sdm845GmuColdStart(&mute, &config, &startup, &startup_limits, &started) == Sdm845GmuSuccess);
    fake.oob_never_ack = 1;
    assert(Sdm845GmuSetFreq(&mute, 6, &gx) == Sdm845GmuTimeout);
    assert(gx.oob_polls == 100u && fake.core[GMU_DCVS_PERF_SETTING] == (DCVS_PERF_SETTING_MODE | 6u));
    /* The clear still went out after the failed wait, so the request does not stay pending. */
    assert(fake.dcvs_clear_seen == 1u && fake.dcvs_request_seen == 1u);
}

/* 0: the normal answer; 1: the GMU never answers the out-of-band request; 2: it answers but GX never leaves its off
 * state, which a6xx_gmu_gx_is_on reports through SPTPRAC's two bits. */
static void expect_power_gx(unsigned kind)
{
    reset_fake();
    if (kind == 1) fake.oob_never_ack = 1;
    if (kind == 2) fake.gx_never_on = 1;
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = new_config(0x20010005u);
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GmuStartupResult started;
    Sdm845GmuGxResult gx;
    assert(Sdm845GmuColdStart(&device, &config, &startup, &startup_limits, &started) == Sdm845GmuSuccess);
    const unsigned sends = TestHfiSends;
    if (kind == 0) {
        assert(Sdm845GmuPowerGx(&device, 5, &gx) == Sdm845GmuSuccess);
        assert(gx.vote_status == AdrenoHfiSuccess && gx.gx_on == 1);
        assert(gx.gx_before == GX_OFF_BITS && gx.gx_after == 0);
        assert(gx.oob_polls == 1 && (gx.oob_info & (1u << OOB_GPU_SET_ACK)));
        assert(TestHfiSends == sends + 1 && TestHfiIds[TestHfiIdCount - 1] == 30);
        assert(TestHfiPayload[TestHfiIdCount - 1][0] == 1 && TestHfiPayload[TestHfiIdCount - 1][1] == 5);
        /* a6xx_gmu_clear_oob: the answer does not stay raised, and the request word was written. */
        assert(!(fake.core[GMU_GMU2HOST_INTR_INFO] & (1u << OOB_GPU_SET_ACK)));
        assert(fake.core[GMU_HOST2GMU_INTR_SET] == (1u << OOB_GPU_SET_REQUEST));
        assert(Sdm845GmuPowerGx(&device, 0, &gx) == Sdm845GmuArgument);
        assert(Sdm845GmuPowerGx(&device, 8, &gx) == Sdm845GmuArgument);
        Sdm845GmuDevice fresh = new_device();
        assert(Sdm845GmuPowerGx(&fresh, 3, &gx) == Sdm845GmuStateMismatch);
    } else if (kind == 1) {
        assert(Sdm845GmuPowerGx(&device, 5, &gx) == Sdm845GmuTimeout);
        assert(gx.vote_status == AdrenoHfiSuccess && gx.oob_polls == 100 && gx.gx_on == 0);
        assert(gx.gx_after == GX_OFF_BITS && !(fake.core[GMU_GMU2HOST_INTR_INFO] & (1u << OOB_GPU_SET_ACK)));
    } else {
        assert(Sdm845GmuPowerGx(&device, 5, &gx) == Sdm845GmuStateMismatch);
        assert(gx.vote_status == AdrenoHfiSuccess && gx.oob_polls == 1 && gx.gx_on == 0);
        assert(gx.gx_after == GX_OFF_BITS);
    }
}

/* The chip's own out-of-band pair. A legacy GMU answers GMU_OOB_GPU_SET on 16/24 (a6xx_gmu.c:259-293), so the PowerGx
 * that follows a legacy cold start must ask on 16 and wait for 24; the newer 30/31 pair would stay unanswered here, which
 * is exactly the difference that made a board built from the SM8550 kit hang on this chip. The cold start has already
 * taken SPTPRAC up, so what the GPU_SET answer clears is the GX headswitch and clock bits. */
static void expect_power_gx_legacy(void)
{
    reset_fake();
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = legacy_config();
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GmuStartupResult started;
    Sdm845GmuGxResult gx;
    assert(Sdm845GmuColdStart(&device, &config, &startup, &startup_limits, &started) == Sdm845GmuSuccess);
    assert(device.legacy == 1);
    /* An a630's firmware is HFI v1 and has no GX_BW_PERF_VOTE handler, so the power-on path must not send one: the level
     * comes from the DCVS registers and the GMU_OOB_DCVS_SET handshake, exactly as a6xx_gmu_set_freq's legacy branch does
     * before hw_init asks for the rail. */
    const unsigned sends = TestHfiSends;
    assert(Sdm845GmuPowerGx(&device, 4, &gx) == Sdm845GmuSuccess);
    assert(TestHfiSends == sends);
    assert(fake.dcvs_request_seen == 1u && fake.dcvs_clear_seen == 1u);
    assert(fake.core[GMU_DCVS_PERF_SETTING] == (DCVS_PERF_SETTING_MODE | 4u));
    assert(fake.core[GMU_DCVS_BW_SETTING] == DCVS_BW_INVALID);
    assert(gx.vote_status == AdrenoHfiSuccess && gx.gx_on == 1);
    assert(gx.gx_before == (GX_OFF_BITS | SPTPRAC_READY) && gx.gx_after == SPTPRAC_READY);
    assert(gx.oob_polls == 1 && (gx.oob_info & (1u << OOB_GPU_SET_ACK_LEGACY)));
    assert(fake.core[GMU_HOST2GMU_INTR_SET] == (1u << OOB_GPU_SET_REQUEST_LEGACY));
    /* The answer was cleared again, and the newer pair's bit never rose: nothing answered on 31. */
    assert(!(fake.core[GMU_GMU2HOST_INTR_INFO] & (1u << OOB_GPU_SET_ACK_LEGACY)));
    assert(!(fake.core[GMU_GMU2HOST_INTR_INFO] & (1u << OOB_GPU_SET_ACK)));
    /* The same wait must still time out rather than pass when the firmware never answers. It is the DCVS handshake that
     * goes unanswered first now, so the rail is never even asked for. */
    reset_fake();
    fake.oob_never_ack = 1;
    Sdm845GmuDevice again = new_device();
    assert(Sdm845GmuColdStart(&again, &config, &startup, &startup_limits, &started) == Sdm845GmuSuccess);
    assert(Sdm845GmuPowerGx(&again, 4, &gx) == Sdm845GmuTimeout);
    assert(gx.oob_polls == 100 && gx.gx_on == 0 && gx.gx_after == (GX_OFF_BITS | SPTPRAC_READY));
    assert(fake.dcvs_request_seen == 1u && fake.dcvs_clear_seen == 1u);
}

/* a6xx_hw_init ends with a6xx_gmu_clear_oob(GMU_OOB_GPU_SET) and, on a legacy GMU, a second clear of
 * GMU_OOB_BOOT_SLUMBER (a6xx_gpu.c:1460-1465). Both are level requests held in HOST2GMU_INTR_SET, so the
 * release has to write the CLEAR bit through that same register: the answer word is only the acknowledgement.
 * A legacy GMU clears 24 and then 30; a newer one clears 31 and nothing else. */
static void expect_release_gpu(void)
{
    /* Legacy: two writes, GPU_SET's clear first and the boot-slumber clear second. */
    reset_fake();
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = legacy_config();
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GmuStartupResult started;
    Sdm845GmuResult released;
    assert(Sdm845GmuColdStart(&device, &config, &startup, &startup_limits, &started) == Sdm845GmuSuccess);
    assert(device.legacy == 1);
    Sdm845GmuGxResult gx;
    assert(Sdm845GmuPowerGx(&device, 7, &gx) == Sdm845GmuSuccess);
    const unsigned before = fake.writes;
    assert(Sdm845GmuReleaseGpu(&device, &released) == Sdm845GmuSuccess);
    assert(fake.writes == before + 2u);
    assert(fake.core[GMU_HOST2GMU_INTR_SET] == (1u << OOB_BOOT_SLUMBER_CLEAR));
    assert(!(fake.core[GMU_GMU2HOST_INTR_INFO] & (1u << OOB_GPU_SET_ACK_LEGACY)));

    /* Newer GMU: one write, the GPU_SET clear on 31; boot slumber was never requested. */
    reset_fake();
    Sdm845GmuDevice modern = new_device();
    Sdm845GmuConfig modern_config = new_config(0x20010005u);
    assert(Sdm845GmuColdStart(&modern, &modern_config, &startup, &startup_limits, &started) == Sdm845GmuSuccess);
    assert(modern.legacy == 0);
    assert(Sdm845GmuPowerGx(&modern, 7, &gx) == Sdm845GmuSuccess);
    const unsigned modern_before = fake.writes;
    assert(Sdm845GmuReleaseGpu(&modern, &released) == Sdm845GmuSuccess);
    assert(fake.writes == modern_before + 1u);
    assert(fake.core[GMU_HOST2GMU_INTR_SET] == (1u << OOB_GPU_SET_CLEAR_NEW));

    /* Refusals write nothing, and a write that fails is reported as an I/O error. */
    reset_fake();
    const unsigned none = fake.writes;
    assert(Sdm845GmuReleaseGpu(0, &released) == Sdm845GmuArgument);
    assert(Sdm845GmuReleaseGpu(&device, 0) == Sdm845GmuArgument);
    assert(fake.writes == none);
    fake.write_budget = none + 1u;
    assert(Sdm845GmuReleaseGpu(&device, &released) == Sdm845GmuIoError);
}

static void expect_read_timestamp(void)
{
    /* Legacy: the bracket is 17/25 and the counter is read inside it, so both the request and its clear are seen
     * and the value is the pair the counter answered. */
    reset_fake();
    Sdm845GmuDevice device = new_device();
    Sdm845GmuConfig config = legacy_config();
    AdrenoHfiStartupConfig startup = new_startup();
    Sdm845GmuStartupResult started;
    assert(Sdm845GmuColdStart(&device, &config, &startup, &startup_limits, &started) == Sdm845GmuSuccess);
    assert(device.legacy == 1);
    fake.counter_low = 0x89abcdefu;
    fake.counter_high = 0x00000007u;
    Sdm845GmuTimestampResult stamp;
    assert(Sdm845GmuReadTimestamp(&device, &stamp) == Sdm845GmuSuccess);
    assert(stamp.ticks == UINT64_C(0x0000000789abcdef));
    assert(stamp.low == 0x89abcdefu && stamp.high == 0x00000007u);
    assert(stamp.retries == 1u);
    assert(stamp.request_status == Sdm845GmuSuccess);
    assert(fake.perfcounter_request_seen == 1u && fake.perfcounter_clear_seen == 1u);
    /* The clear is written through HOST2GMU_INTR_SET -- the request register -- not the ack one. */
    assert(fake.core[GMU_HOST2GMU_INTR_SET] == (1u << OOB_PERFCOUNTER_CLEAR_LEGACY));

    /* A rollover between the two high-word reads costs one retry and no wrong value. */
    reset_fake();
    Sdm845GmuDevice torn = new_device();
    assert(Sdm845GmuColdStart(&torn, &config, &startup, &startup_limits, &started) == Sdm845GmuSuccess);
    fake.counter_low = 0xfffffff0u;
    fake.counter_high = 0x00000008u;
    fake.counter_torn_reads = 1u;
    assert(Sdm845GmuReadTimestamp(&torn, &stamp) == Sdm845GmuSuccess);
    assert(stamp.retries == 2u);
    assert(stamp.ticks == UINT64_C(0x00000008fffffff0));
    /* Two high-word reads per attempt that settles, so two attempts is four. */
    assert(fake.counter_high_reads == 4u);

    /* A counter that never settles is a timeout, and the clear still goes out. */
    reset_fake();
    Sdm845GmuDevice unsettled = new_device();
    assert(Sdm845GmuColdStart(&unsettled, &config, &startup, &startup_limits, &started) == Sdm845GmuSuccess);
    fake.counter_low = 1u;
    fake.counter_high = 2u;
    fake.counter_never_settles = 1u;
    const unsigned cleared_before = fake.perfcounter_clear_seen;
    assert(Sdm845GmuReadTimestamp(&unsettled, &stamp) == Sdm845GmuTimeout);
    assert(stamp.retries == 8u);
    assert(stamp.ticks == 0);
    assert(fake.perfcounter_clear_seen == cleared_before + 1u);

    /* A GMU that never answers the request is a timeout before any counter read, and it is still cleared. */
    reset_fake();
    Sdm845GmuDevice silent = new_device();
    assert(Sdm845GmuColdStart(&silent, &config, &startup, &startup_limits, &started) == Sdm845GmuSuccess);
    fake.perfcounter_never_ack = 1u;
    assert(Sdm845GmuReadTimestamp(&silent, &stamp) == Sdm845GmuTimeout);
    assert(stamp.retries == 0u && stamp.ticks == 0);
    assert(fake.counter_high_reads == 0u);
    assert(stamp.oob_polls == 100u);

    /* Newer GMU: 28/30 with a 29 clear, and the same counter. */
    reset_fake();
    Sdm845GmuDevice modern = new_device();
    Sdm845GmuConfig modern_config = new_config(0x20010005u);
    assert(Sdm845GmuColdStart(&modern, &modern_config, &startup, &startup_limits, &started) == Sdm845GmuSuccess);
    assert(modern.legacy == 0);
    fake.counter_low = 0x00000002u;
    fake.counter_high = 0x00000001u;
    assert(Sdm845GmuReadTimestamp(&modern, &stamp) == Sdm845GmuSuccess);
    assert(stamp.ticks == UINT64_C(0x0000000100000002));
    assert(fake.core[GMU_HOST2GMU_INTR_SET] == (1u << OOB_PERFCOUNTER_CLEAR));

    /* Refusals write nothing and touch no counter. */
    reset_fake();
    const unsigned none = fake.writes;
    assert(Sdm845GmuReadTimestamp(0, &stamp) == Sdm845GmuArgument);
    assert(Sdm845GmuReadTimestamp(&device, 0) == Sdm845GmuArgument);
    assert(fake.writes == none && fake.counter_high_reads == 0u);
    /* A poisoned device is refused before the request, because the firmware is no longer trusted to answer it. */
    device.poisoned = 1;
    assert(Sdm845GmuReadTimestamp(&device, &stamp) == Sdm845GmuPoisoned);
    assert(fake.writes == none);
    /* A read that fails after the request is an I/O error, and the clear still goes out. */
    reset_fake();
    Sdm845GmuDevice failing = new_device();
    assert(Sdm845GmuColdStart(&failing, &config, &startup, &startup_limits, &started) == Sdm845GmuSuccess);
    fake.counter_read_fails = 1u;
    const unsigned fail_clear = fake.perfcounter_clear_seen;
    assert(Sdm845GmuReadTimestamp(&failing, &stamp) == Sdm845GmuIoError);
    assert(fake.perfcounter_clear_seen == fail_clear + 1u);
}

int main(void)
{
    expect_success();
    expect_legacy_version();
    expect_legacy_image();
    expect_refusal(0); expect_refusal(1); expect_refusal(2);
    expect_cm3_fault();
    expect_timeout();
    expect_copy_mismatch();
    expect_io_error();
    expect_argument();
    expect_cold_start();
    expect_cold_start_timeout();
    expect_cold_start_firmware_error();
    expect_cold_start_health_fault();
    expect_cold_start_argument();
    expect_set_freq();
    expect_set_freq_legacy();
    expect_power_gx(0); expect_power_gx(1); expect_power_gx(2);
    expect_power_gx_legacy();
    expect_release_gpu();
    expect_read_timestamp();
    puts("sdm845-gmu: load-and-start phases 1-8, the a630 bulk copy of the real image, the startup sequence "
         "each GMU family has (INIT/FW_VERSION/4/3/TEST with two-word rows here, the 4/3/14/10 pair on a newer "
         "one), the frequency and GX votes passed, in both frequency paths, and the timestamp read bracketed by "
         "the perfcounter request it needs");
    return 0;
}