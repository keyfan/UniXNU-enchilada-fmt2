/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 / Adreno 630 GMU cold start -- see Sdm845Gmu.h for the [SDM845] differences from A650Gmu.c. */
#include <stddef.h>

#include "Sdm845Gmu.h"
#include "AdrenoFirmware.h"
#include "AdrenoHfiVotes.h"

/* a6xx_gmu.xml.h, GMU block (dword offsets). */
enum {
    GMU_CM3_ITCM_START = 0x0c00, GMU_CM3_DTCM_START = 0x1c00,
    GMU_ICACHE_CONFIG = 0x4c00, GMU_DCACHE_CONFIG = 0x4c01, GMU_SYS_BUS_CONFIG = 0x4c0f,
    GMU_CM3_SYSRESET = 0x5000, GMU_CM3_BOOT_CONFIG = 0x5001, GMU_CM3_FW_INIT_RESULT = 0x501c, GMU_CM3_CFG = 0x502d,
    GMU_PWR_COL_INTER_FRAME_CTRL = 0x50c0, GMU_RPMH_CTRL = 0x50e8,
    GMU_CX_FAL_INTF = 0x50f0, GMU_CX_FALNEXT_INTF = 0x50f1, GMU_PWR_COL_CP_MSG = 0x5100, GMU_PWR_COL_CP_RESP = 0x5101,
    GMU_HFI_CTRL_STATUS = 0x5180, GMU_HFI_SFR_ADDR = 0x5182, GMU_HFI_QTBL_INFO = 0x5184, GMU_HFI_QTBL_ADDR = 0x5185,
    GMU_HFI_CTRL_INIT = 0x5186,
    GMU_GMU2HOST_INTR_CLR = 0x5191, GMU_GMU2HOST_INTR_INFO = 0x5192, GMU_GMU2HOST_INTR_MASK = 0x5193,
    GMU_HOST2GMU_INTR_SET = 0x5194, GMU_GENERAL_7 = 0x51cc,
    GMU_AO_HOST_INTERRUPT_CLR = 0x9304, GMU_AO_HOST_INTERRUPT_STATUS = 0x9305, GMU_AO_HOST_INTERRUPT_MASK = 0x9306,
    GMU_RSCC_CONTROL_REQ = 0x9307, GMU_RSCC_CONTROL_ACK = 0x9308, GMU_AHB_FENCE_RANGE_0 = 0x9311,
};
/* The RSCC block (gmu_write_rscc) and the PDC block (a6xx.xml.h, pdc_write). */
enum {
    RSCC_RSC_STATUS0_DRV0 = 0x004, RSCC_PDC_SEQ_START_ADDR = 0x008, RSCC_PDC_MATCH_VALUE_LO = 0x009,
    RSCC_PDC_MATCH_VALUE_HI = 0x00a, RSCC_PDC_SLAVE_ID_DRV0 = 0x00b, RSCC_HIDDEN_TCS_CMD0_ADDR = 0x00d,
    RSCC_HIDDEN_TCS_CMD0_DATA = 0x00e, RSCC_OVERRIDE_START_ADDR = 0x100, RSCC_SEQ_BUSY_DRV0 = 0x101,
    RSCC_SEQ_MEM_0_DRV0 = 0x180,
    /* a6xx.xml.h, through pdc_write()'s dword offsets: the PDC sequencer microcode,
     * then the two TCS banks that drive the power-up and power-down handshakes. */
    PDC_GPU_SEQ_MEM_0 = 0x0000,
    PDC_GPU_TCS1_CONTROL = 0x1572, PDC_GPU_TCS1_CMD_ENABLE_BANK = 0x1573,
    PDC_GPU_TCS1_CMD_WAIT_FOR_CMPL_BANK = 0x1574, PDC_GPU_TCS1_CMD0_MSGID = 0x1575,
    PDC_GPU_TCS1_CMD0_ADDR = 0x1576, PDC_GPU_TCS1_CMD0_DATA = 0x1577,
    PDC_GPU_TCS3_CONTROL = 0x15d6, PDC_GPU_TCS3_CMD_ENABLE_BANK = 0x15d7,
    PDC_GPU_TCS3_CMD_WAIT_FOR_CMPL_BANK = 0x15d8, PDC_GPU_TCS3_CMD0_MSGID = 0x15d9,
    PDC_GPU_TCS3_CMD0_ADDR = 0x15da, PDC_GPU_TCS3_CMD0_DATA = 0x15db,
    PDC_GPU_ENABLE_PDC = 0x1140, PDC_GPU_SEQ_START_ADDR = 0x1148,
};
/* A6XX_GMU_IRQ_MASK (WDOG_BITE, HOST_AHB_BUS_ERROR, FENCE_ERR) and A6XX_HFI_IRQ_MASK (CM3_FAULT). */
#define AO_FATAL 0x29u
#define CM3_FATAL 0x00800000u
/* a6xx_gmu_power_config: GMU_RPMH_CTRL's interface, LLC, DDR, MX, CX and GFX vote enables. */
#define RPMH_CTRL_VOTES 0x00000f11u
#define FENCE_RANGE ((1u << 31) | (0xau << 18) | 0xa0u)
#define ITCM_BASE 0x00000000u
#define DTCM_BASE 0x10004000u     /* a6xx_gmu_fw_load: the a650 family's DTCM */
#define TCM_BYTES 0x4000u
#define ICACHE_IOVA 0x00004000u
#define DUMMY_IOVA 0x60000000u
/* The boot tail's registers and the out-of-band bits, all needed by the helpers below the poll loop. a6xx_gmu.xml.h's
 * GMU block: GX_SPTPRAC_POWER_CONTROL and the three boot-slumber words. */
enum {
    GMU_GX_SPTPRAC_POWER_CONTROL = 0x81,
    GMU_BOOT_SLUMBER_OPTION = 0x23f8,
    GMU_GX_VOTE_IDX = 0x23f9,
    GMU_MX_VOTE_IDX = 0x23fa,
    GMU_DCVS_ACK_OPTION = 0x23fc,
    GMU_DCVS_PERF_SETTING = 0x23fd,
    GMU_DCVS_BW_SETTING = 0x23fe,
    GMU_DCVS_RETURN = 0x23ff,
    GMU_SPTPRAC_PWR_CLK_STATUS = 0x50d0,
    /* The GMU's own always-on counter, the pair a6xx_gmu_get_timestamp's GMU path reads. The driver's GMU source
     * names the same two words as byte offsets 0x14220/0x14224 (NativeAdrenoTimer's derivation), and 0x14220 / 4
     * == 0x5088, so both ends of this port count the same register. */
    GMU_ALWAYS_ON_COUNTER_L = 0x5088,
    GMU_ALWAYS_ON_COUNTER_H = 0x5089,
};
/* a6xx_gmu_oob_bits (a6xx_gmu.c:259-293) and the legacy branch of a6xx_gmu_set_oob (:307): the GFX rail request answers on
 * 16/24 for a legacy GMU and 30/31 for a newer one; the boot slumber request is 22/30 either way. */
#define OOB_GPU_SET_REQUEST 30
#define OOB_GPU_SET_ACK 31
#define OOB_GPU_SET_REQUEST_LEGACY 16
#define OOB_GPU_SET_ACK_LEGACY 24
#define OOB_BOOT_SLUMBER_REQUEST 22
#define OOB_BOOT_SLUMBER_ACK 30
/* GMU_OOB_DCVS_SET: 23/31 with a 31 clear, both families alike (a6xx_gmu_oob_bits). The legacy frequency path below hands
 * its level over through these words instead of an HFI command, because HFI v1 has no GX_BW_PERF_VOTE handler. */
#define OOB_DCVS_SET_REQUEST_LEGACY 23
#define OOB_DCVS_SET_ACK_LEGACY 31
#define OOB_GPU_SET_CLEAR_LEGACY 24
#define OOB_GPU_SET_CLEAR_NEW 31
#define OOB_BOOT_SLUMBER_CLEAR 30
/* GMU_OOB_PERFCOUNTER_SET: 17/25 with a 25 clear on a legacy GMU, 28/30 with a 29 clear on a newer one
 * (a6xx_gmu_oob_bits, a6xx_gmu.c:270). Its only user in the driver is the timestamp read, whose comment is
 * "Force the GPU power on so we can read this register" -- the request is what makes the counter meaningful. */
#define OOB_PERFCOUNTER_REQUEST_LEGACY 17
#define OOB_PERFCOUNTER_ACK_LEGACY 25
#define OOB_PERFCOUNTER_CLEAR_LEGACY 25
#define OOB_PERFCOUNTER_REQUEST 28
#define OOB_PERFCOUNTER_ACK 30
#define OOB_PERFCOUNTER_CLEAR 29
/* The counter's two dwords can be split by a rollover, so the high word is read twice and the pair is taken
 * only when the two agree. Eight attempts is the driver's own TimerRetries, so both ends give up together. */
#define TIMESTAMP_RETRIES 8u
#define DCVS_PERF_SETTING_MODE (3u << 28)   /* a6xx_gmu_set_freq: ((3 & 0xf) << 28) | perf_index */
#define DCVS_BW_INVALID 0xffu               /* no bandwidth index: let the firmware pick */
#define SPTPRAC_POWER_ON 0x00778000u   /* a6xx_sptprac_enable's GX_SPTPRAC_POWER_CONTROL value */
#define SPTPRAC_READY_MASK 0x38u       /* GMU_UP_POWER_STATE | SPTPRAC_GDSC_POWER_ON */
#define SPTPRAC_READY 0x28u

static int read32(Sdm845GmuDevice *d, unsigned w, uint32_t dword, uint32_t *v, Sdm845GmuResult *r)
{++r->read_attempts; return d->io.read32(d->io.cookie, w, (size_t)dword * 4, v);}
static int write32(Sdm845GmuDevice *d, unsigned w, uint32_t dword, uint32_t v, Sdm845GmuResult *r)
{++r->write_attempts; return d->io.write32(d->io.cookie, w, (size_t)dword * 4, v);}
static int core_read(Sdm845GmuDevice *d, uint32_t dword, uint32_t *v, Sdm845GmuResult *r) {return read32(d, Sdm845GmuCore, dword, v, r);}
static int core_write(Sdm845GmuDevice *d, uint32_t dword, uint32_t v, Sdm845GmuResult *r) {return write32(d, Sdm845GmuCore, dword, v, r);}
static uint32_t le32(const uint8_t *p)
{return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static int extent(uintptr_t at, size_t bytes) {return at && bytes && bytes - 1 <= UINTPTR_MAX - at;}
static int overlap(uintptr_t a, size_t na, uintptr_t b, size_t nb) {return a <= b ? (b - a < na) : (a - b < nb);}

static Sdm845GmuStatus check_faults(Sdm845GmuDevice *d, Sdm845GmuResult *r)
{
    if (core_read(d, GMU_AO_HOST_INTERRUPT_STATUS, &r->ao_fault_status, r) ||
        core_read(d, GMU_GMU2HOST_INTR_INFO, &r->cm3_fault_status, r)) return Sdm845GmuIoError;
    return (r->ao_fault_status & AO_FATAL) || (r->cm3_fault_status & CM3_FATAL) ? Sdm845GmuFault : Sdm845GmuSuccess;
}
/* gmu_poll_timeout(.., 100, 10000): a read every 100 us for at most 10 ms, also bounded by the poll budget. */
static Sdm845GmuStatus poll(Sdm845GmuDevice *d, unsigned w, uint32_t dword, uint32_t mask, uint32_t expected, unsigned budget,
                          int faults, uint32_t *observed, Sdm845GmuResult *r)
{
    uint64_t start, last, now;
    if (d->services.now_us(d->services.cookie, &start)) return Sdm845GmuClockError;
    last = start;
    for (unsigned i = 0; i < budget; ++i) {
        if (d->services.now_us(d->services.cookie, &now) || now < last) return Sdm845GmuClockError;
        if (now - start >= 10000) return Sdm845GmuTimeout;
        last = now; ++r->poll_reads;
        if (faults) {Sdm845GmuStatus f = check_faults(d, r); if (f != Sdm845GmuSuccess) return f;}
        if (read32(d, w, dword, observed, r)) return Sdm845GmuIoError;
        if ((*observed & mask) == expected) return d->io.barrier(d->io.cookie) ? Sdm845GmuIoError : Sdm845GmuSuccess;
        if (i + 1 < budget && d->services.wait_us(d->services.cookie, 100)) return Sdm845GmuClockError;
    }
    return Sdm845GmuTimeout;
}
static void reset_after_failure(Sdm845GmuDevice *d, Sdm845GmuResult *r)
{
    uint32_t actual;
    r->reset_verified = 0; d->poisoned = 1; d->hfi.poisoned = 1;
    if (!core_write(d, GMU_CM3_SYSRESET, 1, r) && !d->io.barrier(d->io.cookie) &&
        !core_read(d, GMU_CM3_SYSRESET, &actual, r) && actual == 1) r->reset_verified = 1;
}
static int notify(void *cookie)
{
    Sdm845GmuDevice *d = cookie;
    return d->io.barrier(d->io.cookie) ||
           d->io.write32(d->io.cookie, Sdm845GmuCore, (size_t)GMU_HOST2GMU_INTR_SET * 4, 1) || d->io.barrier(d->io.cookie);
}
/* a6xx_gmu_set_oob: ask on HOST2GMU_INTR_SET, wait for the answer on GMU2HOST_INTR_INFO, then clear the answer back. The
 * caller gets the last observed word and, when it wants it, the number of polls taken; a request that is never answered
 * still gets its clear written, which is what the upstream helper does before it returns the timeout. */
static Sdm845GmuStatus set_oob(Sdm845GmuDevice *d, unsigned request, unsigned ack, uint32_t *info, unsigned *polls,
                              Sdm845GmuResult *r)
{
    if (core_write(d, GMU_HOST2GMU_INTR_SET, 1u << request, r) || d->io.barrier(d->io.cookie)) return Sdm845GmuIoError;
    Sdm845GmuStatus status = Sdm845GmuTimeout;
    unsigned count = 0;
    for (; count < 100; ++count) {
        if (core_read(d, GMU_GMU2HOST_INTR_INFO, info, r)) return Sdm845GmuIoError;
        if (*info & (1u << ack)) {status = Sdm845GmuSuccess; ++count; break;}
        if (d->services.wait_us(d->services.cookie, 100)) return Sdm845GmuClockError;
    }
    if (polls) *polls = count;
    if (core_write(d, GMU_GMU2HOST_INTR_CLR, 1u << ack, r) || d->io.barrier(d->io.cookie)) return Sdm845GmuIoError;
    return status;
}
/* a6xx_gmu_gfx_rail_on (:403-418): tell the GMU a boot is coming, hand it the highest level's arc vote as the GX and MX
 * indices, then wait for the boot-slumber answer. */
static Sdm845GmuStatus gfx_rail_on(Sdm845GmuDevice *d, Sdm845GmuResult *r)
{
    if (core_write(d, GMU_BOOT_SLUMBER_OPTION, 0, r) || core_write(d, GMU_GX_VOTE_IDX, d->boot_vote & 0xffu, r) ||
        core_write(d, GMU_MX_VOTE_IDX, (d->boot_vote >> 8) & 0xffu, r) || d->io.barrier(d->io.cookie))
        return Sdm845GmuIoError;
    return set_oob(d, OOB_BOOT_SLUMBER_REQUEST, OOB_BOOT_SLUMBER_ACK, &r->boot_info, NULL, r);
}
/* a6xx_sptprac_enable (:359-378): 0x778000 takes the GX domain out of software power collapse and the status word reports
 * GMU_UP_POWER_STATE together with SPTPRAC_GDSC_POWER_ON. Upstream logs a timeout here and carries on, because a GMU that
 * cannot power its GX domain will fail the HFI start with an error of its own; the timeout is reported to the caller
 * through the result rather than turned into a failure here. */
static Sdm845GmuStatus sptprac_enable(Sdm845GmuDevice *d, Sdm845GmuResult *r)
{
    if (core_write(d, GMU_GX_SPTPRAC_POWER_CONTROL, SPTPRAC_POWER_ON, r) || d->io.barrier(d->io.cookie))
        return Sdm845GmuIoError;
    for (unsigned i = 0; i < 100; ++i) {
        if (core_read(d, GMU_SPTPRAC_PWR_CLK_STATUS, &r->sptprac_status, r)) return Sdm845GmuIoError;
        if ((r->sptprac_status & SPTPRAC_READY_MASK) == SPTPRAC_READY) {r->sptprac_observed = 1; return Sdm845GmuSuccess;}
        if (i + 1 < 100 && d->services.wait_us(d->services.cookie, 1)) return Sdm845GmuClockError;
    }
    return Sdm845GmuTimeout;
}

static Sdm845GmuStatus validate(Sdm845GmuDevice *d, const Sdm845GmuConfig *c)
{
    static const size_t windows[Sdm845GmuWindows] = {
        SDM845_GMU_CORE_BYTES, SDM845_GMU_RSCC_BYTES, SDM845_GMU_PDC_BYTES, SDM845_GMU_PDC_SEQ_BYTES
    };
    if (!d || !c || !d->io.read32 || !d->io.write32 || !d->io.barrier || !d->services.now_us || !d->services.wait_us ||
        c->chip_id != SDM845_GMU_CHIP_ID || !c->firmware || c->firmware_bytes < 16 || c->firmware_bytes > 0x100000 ||
        !extent((uintptr_t)c->firmware, c->firmware_bytes) || !c->poll_budget || c->poll_budget > 1024)
        return Sdm845GmuArgument;
    if (d->poisoned) return Sdm845GmuPoisoned;
    if (d->boot_attempted) return Sdm845GmuBusy;
    for (unsigned i = 0; i < Sdm845GmuWindows; ++i) if (d->io.bytes[i] != windows[i]) return Sdm845GmuArgument;
    const Sdm845GmuMemory *mem[4] = {&c->icache, &c->dummy, &c->log, &c->hfi};
    for (unsigned i = 0; i < 4; ++i) {
        const Sdm845GmuMemory *m = mem[i];
        if (!m->bytes || (m->bytes & 4095) || !extent((uintptr_t)m->cpu, m->bytes) || ((uintptr_t)m->cpu & 4095) ||
            !m->iova || (m->iova & 4095) || m->iova > UINT32_MAX - (m->bytes - 1) ||
            overlap((uintptr_t)m->cpu, m->bytes, (uintptr_t)c->firmware, c->firmware_bytes)) return Sdm845GmuArgument;
        for (unsigned j = 0; j < i; ++j)
            if (overlap((uintptr_t)m->cpu, m->bytes, (uintptr_t)mem[j]->cpu, mem[j]->bytes) ||
                overlap((uintptr_t)m->iova, m->bytes, (uintptr_t)mem[j]->iova, mem[j]->bytes)) return Sdm845GmuArgument;
    }
    /* a6xx_gmu_init for the a650: the icache region at 0x4000 (16 MiB - 16 KiB), the dummy page at 0x60000000; the log
     * (16 KiB, its size goes into PWR_COL_CP_MSG) and the HFI queues (16 KiB) anywhere. The a630 allocates neither the
     * icache nor the dummy page (a6xx_gmu.c:1640 allocates only a debug region), so a legacy image is held to the log
     * and the queues alone. */
    if (c->log.bytes != 0x4000 || c->hfi.bytes != 0x4000) return Sdm845GmuArgument;
    if (!c->legacy && (c->icache.iova != ICACHE_IOVA || c->icache.bytes < 0x10000 || c->dummy.iova != DUMMY_IOVA))
        return Sdm845GmuArgument;
    /* A legacy boot hands INIT the debug buffer the firmware logs into, so the span has to exist: 16 KiB, aligned, and
     * mapped (a nonzero iova like every other span). */
    if (c->legacy && (c->debug.bytes != 0x4000 || !c->debug.iova || (uintptr_t)c->debug.cpu & 4095))
        return Sdm845GmuArgument;
    return Sdm845GmuSuccess;
}
/* Where a planned block goes: 1 ITCM, 2 the icache region, 3 DTCM, 4 the dummy region. */
static volatile uint32_t *block_memory(const Sdm845GmuConfig *c, const AdrenoFirmwareBlock *b)
{
    if (b->region_identifier == 2) return c->icache.cpu + (b->address - ICACHE_IOVA) / 4;
    if (b->region_identifier == 4) return c->dummy.cpu + (b->address - DUMMY_IOVA) / 4;
    return 0;
}
static uint32_t block_register(const AdrenoFirmwareBlock *b)
{
    return b->region_identifier == 1 ? GMU_CM3_ITCM_START + (b->address - ITCM_BASE) / 4
                                     : GMU_CM3_DTCM_START + (b->address - DTCM_BASE) / 4;
}

Sdm845GmuStatus Sdm845GmuLoadAndStartHfi(Sdm845GmuDevice *d, const Sdm845GmuConfig *c, Sdm845GmuResult *r)
{
    if (!r) return Sdm845GmuArgument;
    *r = (Sdm845GmuResult){0}; r->resources_must_retain = 1;
    Sdm845GmuStatus status = validate(d, c);
    if (status != Sdm845GmuSuccess) return status;
    /* The generation is part of what the device now knows: a PowerGx after this call has no config in hand and still has to
     * pick the legacy out-of-band bits. */
    d->legacy = c->legacy ? 1u : 0u;
    AdrenoFirmwareBlock blocks[48]; size_t count = 0;
    if (c->legacy) {
        /* a6xx_gmu_fw_load's legacy branch: the file is the contents themselves and must fit the 32768 bytes from
         * GMU_CM3_ITCM_START through the end of DTCM. It is refused above 0x8000 (upstream -EINVAL) and no block walk
         * happens -- the real a630 image starts with Thumb code (0x00043f80), not with a block header. */
        if (c->firmware_bytes > 0x8000) return Sdm845GmuFirmware;
    } else {
        const AdrenoFirmwareRegion regions[] = {{ITCM_BASE, TCM_BYTES, 1}, {ICACHE_IOVA, c->icache.bytes, 2},
                                                {DTCM_BASE, TCM_BYTES, 3}, {DUMMY_IOVA, c->dummy.bytes, 4}};
        if (AdrenoFirmwarePlanGmu(c->firmware, c->firmware_bytes, regions, 4, blocks, 48, &count) != AdrenoFirmwareSuccess)
            return Sdm845GmuFirmware;
    }
    r->blocks = (uint32_t)count;
    /* Phase 1, read only: the GMU held in reset, the RSC sequencer idle, no stale HFI readiness. */
    r->phase = 1;
    uint32_t value;
    if (core_read(d, GMU_CM3_SYSRESET, &value, r)) return Sdm845GmuIoError;
    if (value != 1) return Sdm845GmuBusy;
    r->reset_verified = 1;
    if (read32(d, Sdm845GmuRscc, RSCC_SEQ_BUSY_DRV0, &value, r)) return Sdm845GmuIoError;
    if (value) return Sdm845GmuBusy;
    if (core_read(d, GMU_HFI_CTRL_STATUS, &value, r)) return Sdm845GmuIoError;
    if (value & 1) return Sdm845GmuStateMismatch;
    /* Phase 2: a6xx_gmu_resume's interrupt clear and mask (GMU2HOST cleared too, so a stale bit cannot read as a CM3
     * fault), then a6xx_gmu_rpmh_init for the a650 and a6xx_rpmh_stop. */
    r->phase = 2;
    d->boot_attempted = 1;
    if (core_write(d, GMU_AO_HOST_INTERRUPT_CLR, ~0u, r) || core_write(d, GMU_AO_HOST_INTERRUPT_MASK, ~AO_FATAL, r) ||
        core_write(d, GMU_GMU2HOST_INTR_CLR, ~0u, r) || d->io.barrier(d->io.cookie)) {status = Sdm845GmuIoError; goto failed;}
    status = check_faults(d, r);
    if (status != Sdm845GmuSuccess) goto failed;
    static const struct {unsigned window; uint32_t dword, value;} rsc[] = {
        {Sdm845GmuRscc, RSCC_RSC_STATUS0_DRV0, 1u << 24},                 /* disable SDE clock gating */
        {Sdm845GmuRscc, RSCC_PDC_SLAVE_ID_DRV0, 1},
        {Sdm845GmuRscc, RSCC_HIDDEN_TCS_CMD0_DATA, 0}, {Sdm845GmuRscc, RSCC_HIDDEN_TCS_CMD0_ADDR, 0},
        {Sdm845GmuRscc, RSCC_HIDDEN_TCS_CMD0_DATA + 2, 0}, {Sdm845GmuRscc, RSCC_HIDDEN_TCS_CMD0_ADDR + 2, 0},
        {Sdm845GmuRscc, RSCC_HIDDEN_TCS_CMD0_DATA + 4, 0x80000000u}, {Sdm845GmuRscc, RSCC_HIDDEN_TCS_CMD0_ADDR + 4, 0},
        {Sdm845GmuRscc, RSCC_OVERRIDE_START_ADDR, 0},
        {Sdm845GmuRscc, RSCC_PDC_SEQ_START_ADDR, 0x4520},
        {Sdm845GmuRscc, RSCC_PDC_MATCH_VALUE_LO, 0x4510}, {Sdm845GmuRscc, RSCC_PDC_MATCH_VALUE_HI, 0x4514},
        /* [SDM845] the a630 family's RSC sequencer microcode for sleep and wake-up (a6xx_gmu.c, non-a650 branch) */
        {Sdm845GmuRscc, RSCC_SEQ_MEM_0_DRV0, 0xa7a506a0u}, {Sdm845GmuRscc, RSCC_SEQ_MEM_0_DRV0 + 1, 0xa1e6a6e7u},
        {Sdm845GmuRscc, RSCC_SEQ_MEM_0_DRV0 + 2, 0xa2e081e1u}, {Sdm845GmuRscc, RSCC_SEQ_MEM_0_DRV0 + 3, 0xe9a982e2u},
        {Sdm845GmuRscc, RSCC_SEQ_MEM_0_DRV0 + 4, 0x0020e8a8u},
        /* The PDC block. a6xx_gmu_rpmh_init only skips this for a650/a660, whose PDC lives
         * in the AOP; an a630 owns its own, so Linux writes the sequencer microcode and both
         * TCS banks here. The a630 branch of that code also picks pdc_address_offset 0x30080
         * (a618/a640 use 0x30090, a619 0x300a0) and 0x3 for TCS3's second command, which is
         * what makes this a per-chip table rather than a constant. */
        /* The sequencer microcode is a block of its own. a6xx_gmu_rpmh_init writes it through
         * `seqptr` (the `gmu_pdc_seq` resource) and the TCS banks below through `pdcptr`, because
         * they are two different register blocks at two different addresses; writing both through
         * one window puts the microcode where the TCS commands live. */
        {Sdm845GmuPdcSeq, PDC_GPU_SEQ_MEM_0, 0xfebea1e1u}, {Sdm845GmuPdcSeq, PDC_GPU_SEQ_MEM_0 + 1, 0xa5a4a3a2u},
        {Sdm845GmuPdcSeq, PDC_GPU_SEQ_MEM_0 + 2, 0x8382a6e0u}, {Sdm845GmuPdcSeq, PDC_GPU_SEQ_MEM_0 + 3, 0xbce3e284u},
        {Sdm845GmuPdcSeq, PDC_GPU_SEQ_MEM_0 + 4, 0x002081fcu},
        /* TCS1: the power-up sequence. Enable the bank, wait for no command, load three
         * commands: MSGID 0x10108 (the PDC's own message id) to 0x30010, to 0x30000 and to
         * the address offset. */
        {Sdm845GmuPdc, PDC_GPU_TCS1_CMD_ENABLE_BANK, 7}, {Sdm845GmuPdc, PDC_GPU_TCS1_CMD_WAIT_FOR_CMPL_BANK, 0},
        {Sdm845GmuPdc, PDC_GPU_TCS1_CONTROL, 0},
        {Sdm845GmuPdc, PDC_GPU_TCS1_CMD0_MSGID, 0x10108u}, {Sdm845GmuPdc, PDC_GPU_TCS1_CMD0_ADDR, 0x30010u},
        {Sdm845GmuPdc, PDC_GPU_TCS1_CMD0_DATA, 1},
        {Sdm845GmuPdc, PDC_GPU_TCS1_CMD0_MSGID + 4, 0x10108u}, {Sdm845GmuPdc, PDC_GPU_TCS1_CMD0_ADDR + 4, 0x30000u},
        {Sdm845GmuPdc, PDC_GPU_TCS1_CMD0_DATA + 4, 0},
        {Sdm845GmuPdc, PDC_GPU_TCS1_CMD0_MSGID + 8, 0x10108u}, {Sdm845GmuPdc, PDC_GPU_TCS1_CMD0_ADDR + 8, 0x30080u},
        {Sdm845GmuPdc, PDC_GPU_TCS1_CMD0_DATA + 8, 0},
        /* TCS3: the power-down sequence, the same three commands with data 2, 3 and 3. */
        {Sdm845GmuPdc, PDC_GPU_TCS3_CMD_ENABLE_BANK, 7}, {Sdm845GmuPdc, PDC_GPU_TCS3_CMD_WAIT_FOR_CMPL_BANK, 0},
        {Sdm845GmuPdc, PDC_GPU_TCS3_CONTROL, 0},
        {Sdm845GmuPdc, PDC_GPU_TCS3_CMD0_MSGID, 0x10108u}, {Sdm845GmuPdc, PDC_GPU_TCS3_CMD0_ADDR, 0x30010u},
        {Sdm845GmuPdc, PDC_GPU_TCS3_CMD0_DATA, 2},
        {Sdm845GmuPdc, PDC_GPU_TCS3_CMD0_MSGID + 4, 0x10108u}, {Sdm845GmuPdc, PDC_GPU_TCS3_CMD0_ADDR + 4, 0x30000u},
        {Sdm845GmuPdc, PDC_GPU_TCS3_CMD0_DATA + 4, 3},
        {Sdm845GmuPdc, PDC_GPU_TCS3_CMD0_MSGID + 8, 0x10108u}, {Sdm845GmuPdc, PDC_GPU_TCS3_CMD0_ADDR + 8, 0x30080u},
        {Sdm845GmuPdc, PDC_GPU_TCS3_CMD0_DATA + 8, 3},
        /* setup_pdc: start the sequencer and enable the PDC. */
        {Sdm845GmuPdc, PDC_GPU_SEQ_START_ADDR, 0}, {Sdm845GmuPdc, PDC_GPU_ENABLE_PDC, 0x80000001u},
    };
    for (unsigned i = 0; i < sizeof rsc / sizeof rsc[0]; ++i)
        if (write32(d, rsc[i].window, rsc[i].dword, rsc[i].value, r)) {status = Sdm845GmuIoError; goto failed;}
    if (d->io.barrier(d->io.cookie)) {status = Sdm845GmuIoError; goto failed;}
    /* a6xx_rpmh_stop: Linux reports a timeout here and goes on; so does this. */
    if (core_write(d, GMU_RSCC_CONTROL_REQ, 1, r)) {status = Sdm845GmuIoError; goto failed;}
    {
        Sdm845GmuStatus stop = poll(d, Sdm845GmuRscc, RSCC_RSC_STATUS0_DRV0, 1u << 16, 1u << 16, c->poll_budget, 0, &value, r);
        if (stop == Sdm845GmuIoError || stop == Sdm845GmuClockError) {status = stop; goto failed;}
        r->rsc_stop_status = stop;
    }
    if (core_write(d, GMU_RSCC_CONTROL_REQ, 0, r)) {status = Sdm845GmuIoError; goto failed;}
    /* Phase 3, a6xx_gmu_fw_start (cold): register retention and the RSC wake-up. The two CX FAL
     * interfaces are written only for the a650 family (a6xx_gmu.c:753-756 guards them with
     * adreno_is_a650_family): they are that family's interface to the AP, and an a630 has neither
     * a caller nor a definition for them, so a legacy boot leaves both registers alone rather than
     * poking a reserved offset. */
    r->phase = 3;
    if ((!c->legacy && (core_write(d, GMU_CX_FALNEXT_INTF, 1, r) || core_write(d, GMU_CX_FAL_INTF, 1, r))) ||
        core_write(d, GMU_GENERAL_7, 1, r) ||
        core_write(d, GMU_RSCC_CONTROL_REQ, 1u << 1, r) || d->io.barrier(d->io.cookie)) {status = Sdm845GmuIoError; goto failed;}
    status = poll(d, Sdm845GmuCore, GMU_RSCC_CONTROL_ACK, 1u << 1, 1u << 1, c->poll_budget, 1, &r->rscc_ack, r);
    if (status != Sdm845GmuSuccess) goto failed;
    status = poll(d, Sdm845GmuRscc, RSCC_SEQ_BUSY_DRV0, ~0u, 0, c->poll_budget, 1, &value, r);
    if (status != Sdm845GmuSuccess) goto failed;
    if (core_write(d, GMU_RSCC_CONTROL_REQ, 0, r)) {status = Sdm845GmuIoError; goto failed;}
    /* Phase 4, a6xx_gmu_fw_load: zero the GMU's memory (the GMU is still in reset), set up the HFI queues, copy the
     * image, then read every word back before the GMU is released. The a630 writes the file straight into its TCMs
     * through the register window; the a650 splits it into blocks across the icache, both TCMs and the dummy page. */
    r->phase = 4;
    {
        const Sdm845GmuMemory *zero[3] = {&c->icache, &c->dummy, &c->log};
        r->memory_changed = 1;
        for (unsigned m = 0; m < 3; ++m) for (size_t i = 0; i < zero[m]->bytes / 4; ++i) zero[m]->cpu[i] = 0;
    }
    if (AdrenoHfiInitializeStopped(&d->hfi, c->hfi.cpu, c->hfi.bytes, c->hfi.iova, c->legacy ? 1u : 0u, d, notify) !=
        AdrenoHfiSuccess) {
        status = Sdm845GmuArgument; goto failed;
    }
    if (c->legacy) {
        /* a6xx_gmu_fw_load, legacy: gmu_write_bulk(GMU_CM3_ITCM_START, fw_image->data, fw_image->size). The window
         * continues into DTCM (0x1c00 is 4096 dwords further on), which is why one 32768-byte file covers both. */
        for (size_t at = 0; at < c->firmware_bytes; at += 4)
            if (core_write(d, GMU_CM3_ITCM_START + (uint32_t)(at / 4), le32(c->firmware + at), r)) {status = Sdm845GmuIoError; goto failed;}
        if (d->io.barrier(d->io.cookie)) {status = Sdm845GmuIoError; goto failed;}
        for (size_t at = 0; at < c->firmware_bytes; at += 4) {
            if (core_read(d, GMU_CM3_ITCM_START + (uint32_t)(at / 4), &value, r)) {status = Sdm845GmuIoError; goto failed;}
            if (value != le32(c->firmware + at)) {status = Sdm845GmuStateMismatch; goto failed;}
        }
    } else {
        for (size_t i = 0; i < count; ++i) {
            const AdrenoFirmwareBlock *b = blocks + i;
            volatile uint32_t *memory = block_memory(c, b);
            for (size_t at = 0; at < b->bytes; at += 4) {
                const uint32_t word = le32(c->firmware + b->payload_offset + at);
                if (memory) memory[at / 4] = word;
                else if (core_write(d, block_register(b) + (uint32_t)(at / 4), word, r)) {status = Sdm845GmuIoError; goto failed;}
            }
        }
        if (d->io.barrier(d->io.cookie)) {status = Sdm845GmuIoError; goto failed;}
        for (size_t i = 0; i < count; ++i) {
            const AdrenoFirmwareBlock *b = blocks + i;
            volatile uint32_t *memory = block_memory(c, b);
            for (size_t at = 0; at < b->bytes; at += 4) {
                if (memory) value = memory[at / 4];
                else if (core_read(d, block_register(b) + (uint32_t)(at / 4), &value, r)) {status = Sdm845GmuIoError; goto failed;}
                if (value != le32(c->firmware + b->payload_offset + at)) {status = Sdm845GmuStateMismatch; goto failed;}
            }
        }
    }
    /* Phase 5: the boot registers and a6xx_gmu_power_config (idle level ACTIVE: no IFPC, no SPTP collapse), each read back. */
    r->phase = 5;
    {
        /* The GMU's chip id: the upper 16 bits, then the minor and patch ids in four bits each. */
        const uint32_t chipid = (c->chip_id & 0xffff0000u) | ((c->chip_id << 4) & 0xf000u) | ((c->chip_id << 8) & 0x0f00u);
        const uint32_t regs[] = {GMU_CM3_FW_INIT_RESULT, GMU_CM3_BOOT_CONFIG, GMU_HFI_QTBL_ADDR, GMU_HFI_QTBL_INFO,
                                 GMU_AHB_FENCE_RANGE_0, GMU_CM3_CFG, GMU_HFI_SFR_ADDR, GMU_PWR_COL_CP_MSG, GMU_SYS_BUS_CONFIG,
                                 GMU_ICACHE_CONFIG, GMU_DCACHE_CONFIG, GMU_PWR_COL_INTER_FRAME_CTRL};
        const uint32_t values[] = {0, 2, (uint32_t)c->hfi.iova, 1, FENCE_RANGE, 0x4052, chipid,
                                   (uint32_t)c->log.iova | (uint32_t)(c->log.bytes / 4096 - 1), 1, 1, 1, 0x9c40400u};
        for (unsigned i = 0; i < sizeof regs / sizeof regs[0]; ++i)
            if (core_write(d, regs[i], values[i], r)) {status = Sdm845GmuIoError; goto failed;}
        if (core_read(d, GMU_RPMH_CTRL, &value, r) || core_write(d, GMU_RPMH_CTRL, value | RPMH_CTRL_VOTES, r) ||
            d->io.barrier(d->io.cookie)) {status = Sdm845GmuIoError; goto failed;}
        for (unsigned i = 0; i < sizeof regs / sizeof regs[0]; ++i) {
            if (core_read(d, regs[i], &value, r)) {status = Sdm845GmuIoError; goto failed;}
            if (value != values[i]) {status = Sdm845GmuStateMismatch; goto failed;}
        }
        if (core_read(d, GMU_RPMH_CTRL, &value, r)) {status = Sdm845GmuIoError; goto failed;}
        if ((value & RPMH_CTRL_VOTES) != RPMH_CTRL_VOTES) {status = Sdm845GmuStateMismatch; goto failed;}
    }
    /* Phase 6, a6xx_gmu_start: the firmware version in DTCM picks the ready value, then reset, the log index, release. */
    r->phase = 6;
    if (core_read(d, GMU_CM3_DTCM_START + 0xff8, &r->firmware_version, r)) {status = Sdm845GmuIoError; goto failed;}
    {
        const uint32_t mask = r->firmware_version <= 0x20010004u ? 0xffffffffu : 0x1ffu;
        const uint32_t ready = mask == 0xffffffffu ? 0xbabefaceu : 0x100u;
        if (core_write(d, GMU_CM3_SYSRESET, 1, r) || core_write(d, GMU_PWR_COL_CP_RESP, 0, r) || d->io.barrier(d->io.cookie)) {
            status = Sdm845GmuIoError; goto failed;
        }
        r->reset_verified = 0;
        if (core_write(d, GMU_CM3_SYSRESET, 0, r) || d->io.barrier(d->io.cookie)) {status = Sdm845GmuIoError; goto failed;}
        status = poll(d, Sdm845GmuCore, GMU_CM3_FW_INIT_RESULT, mask, ready, c->poll_budget, 1, &r->firmware_init_result, r);
        if (status != Sdm845GmuSuccess) goto failed;
        r->firmware_ready_observed = 1;
    }
    if (c->legacy) {
        /* a6xx_gmu_fw_start's legacy tail (a6xx_gmu.c:818-829), which upstream runs after a6xx_gmu_start and before
         * a6xx_gmu_hfi_start: the GFX rail request carries the highest level's arc vote and waits for the boot-slumber
         * answer, then SPTPRAC takes the GX domain out of software collapse. It belongs to phase 6 because the firmware is
         * released there; the queues are only asked for in phase 7, once the domain can answer for them. */
        r->boot_vote = d->boot_vote;
        status = gfx_rail_on(d, r);
        if (status != Sdm845GmuSuccess) goto failed;
        r->gx_rail_observed = 1;
        status = sptprac_enable(d, r);
        /* Upstream logs the SPTPRAC timeout and carries on to the HFI start; the status word stays in the result so a
         * caller can see that the domain never reported ready. */
        if (status == Sdm845GmuTimeout) status = Sdm845GmuSuccess;
        else if (status != Sdm845GmuSuccess) goto failed;
    }
    /* Phase 7, a6xx_gmu_hfi_start. */
    r->phase = 7;
    if (core_write(d, GMU_HFI_CTRL_INIT, 1, r) || d->io.barrier(d->io.cookie)) {status = Sdm845GmuIoError; goto failed;}
    status = poll(d, Sdm845GmuCore, GMU_HFI_CTRL_STATUS, 1, 1, c->poll_budget, 1, &r->hfi_status, r);
    if (status != Sdm845GmuSuccess) goto failed;
    status = check_faults(d, r);
    if (status != Sdm845GmuSuccess) goto failed;
    r->hfi_ready_observed = 1; r->phase = 8;
    return Sdm845GmuSuccess;
failed:
    reset_after_failure(d, r);
    return status;
}

typedef struct {Sdm845GmuDevice *device; Sdm845GmuStartupResult *result;} StartupContext;
static int startup_now(void *cookie, uint64_t *value)
{Sdm845GmuDevice *d = ((StartupContext *)cookie)->device; return d->services.now_us(d->services.cookie, value);}
static int startup_wait(void *cookie, unsigned us)
{Sdm845GmuDevice *d = ((StartupContext *)cookie)->device; return d->services.wait_us(d->services.cookie, us);}
static int startup_health(void *cookie)
{
    StartupContext *c = cookie; Sdm845GmuDevice *d = c->device; Sdm845GmuStartupResult *r = c->result;
    uint32_t reset, hfi;
    r->health_status = check_faults(d, &r->load);
    if (r->health_status != Sdm845GmuSuccess) return 1;
    if (core_read(d, GMU_CM3_SYSRESET, &reset, &r->load) || core_read(d, GMU_HFI_CTRL_STATUS, &hfi, &r->load))
        r->health_status = Sdm845GmuIoError;
    else if (reset != 0 || !(hfi & 1)) r->health_status = Sdm845GmuStateMismatch;
    return r->health_status != Sdm845GmuSuccess;
}
Sdm845GmuStatus Sdm845GmuColdStart(Sdm845GmuDevice *d, const Sdm845GmuConfig *c, const AdrenoHfiStartupConfig *config,
                               const Sdm845GmuStartupLimits *limits, Sdm845GmuStartupResult *r)
{
    if (!r) return Sdm845GmuArgument;
    *r = (Sdm845GmuStartupResult){0}; r->load.resources_must_retain = r->protocol.resources_must_retain = 1;
    r->protocol_status = AdrenoHfiStartupInvalid;
    if (!d || !c || !limits || AdrenoHfiStartupValidate(config) != AdrenoHfiStartupSuccess) return Sdm845GmuArgument;
    StartupContext context = {d, r};
    AdrenoHfiStartupServices services = {&context, startup_now, startup_wait, startup_health, limits->polls_per_command,
                                         limits->wait_interval_us, limits->command_timeout_us, limits->total_timeout_us};
    if (AdrenoHfiStartupValidateServices(&services) != AdrenoHfiStartupSuccess) return Sdm845GmuArgument;
    if (d->poisoned || d->startup.poisoned) return Sdm845GmuPoisoned;
    if (d->startup.attempted || d->startup.completed) return Sdm845GmuBusy;
    /* a6xx_gmu_gfx_rail_on votes gmu->gx_arc_votes[nr_gpu_freqs - 1]: the highest level's arc vote, which is the last row
     * of the startup table the caller built (the off row is row 0, exactly as Linux's a6xx_gmu_pwrlevels_probe adds it). */
    d->boot_vote = config->gpu_count ? config->gpu[config->gpu_count - 1].vote : 0;
    /* The sequence itself is the chip's. On this a630 it is HFI v1's: INIT, FW_VERSION, the two-word performance table,
     * the bandwidth table and TEST, none of CORE_FW_START or START (a6xx_hfi_start sends that pair only to a newer GMU).
     * INIT carries the debug buffer the firmware writes its log into, and the boot state. The state is COLD, not warm:
     * this path has just written the image into ITCM and taken the CM3 out of reset, so the firmware is booting cold
     * whatever the field says -- and a6xx_gmu_resume, which is where the field comes from on Linux, sends
     * GMU_COLD_BOOT for exactly this case. Phase 3's GMU_GENERAL_7 = 1 is the DRIVER's marker for its own next resume
     * (a6xx_gmu_resume reads it back to choose warm), not a claim about this boot. Sending 0 here said "warm" to the
     * firmware on a cold boot, which is the one reading a6xx_hfi_send_gmu_init never intends. */
    AdrenoHfiStartupConfig effective = *config;
    if (c->legacy) {
        effective.legacy = 1;
        effective.debug_address = (uint32_t)c->debug.iova;
        effective.debug_size = (uint32_t)c->debug.bytes;
        effective.boot_state = ADRENO_HFI_COLD_BOOT;
    }
    Sdm845GmuStatus status = Sdm845GmuLoadAndStartHfi(d, c, &r->load);
    if (status != Sdm845GmuSuccess) return status;
    r->protocol_status = AdrenoHfiStartupRun(&d->startup, &d->hfi, &effective, &services, &r->protocol);
    if (r->protocol_status == AdrenoHfiStartupSuccess) {
        /* a6xx_gmu_resume after a6xx_hfi_start: clear GMU2HOST and unmask only the CM3 fault. */
        if (core_write(d, GMU_GMU2HOST_INTR_CLR, ~0u, &r->load) || core_write(d, GMU_GMU2HOST_INTR_MASK, ~CM3_FATAL, &r->load) ||
            d->io.barrier(d->io.cookie)) {status = Sdm845GmuIoError; goto failed;}
        return Sdm845GmuSuccess;
    }
    switch (r->protocol_status) {
    case AdrenoHfiStartupClockError: case AdrenoHfiStartupWaitError: status = Sdm845GmuClockError; break;
    case AdrenoHfiStartupTimeout: status = Sdm845GmuTimeout; break;
    case AdrenoHfiStartupPlatformFault: status = r->health_status; break;
    default: status = Sdm845GmuProtocolError; break;
    }
failed:
    reset_after_failure(d, &r->load); d->startup.poisoned = 1;
    return status;
}

#define GX_OFF_BITS 0xc0u         /* GX_HM_GDSC_POWER_OFF | GX_HM_CLK_OFF */
static int hfi_wait(void *cookie) {Sdm845GmuDevice *d = cookie; return d->services.wait_us(d->services.cookie, 100);}
/* A frequency change with GX already up, in the mechanism the chip itself has. Linux splits by family: the legacy branch of
 * a6xx_gmu_set_freq (a6xx_gmu.c:107-161) writes GMU_DCVS_ACK_OPTION = 0, GMU_DCVS_PERF_SETTING = (3 << 28) | perf_index and
 * GMU_DCVS_BW_SETTING = 0xff, then runs the GMU_OOB_DCVS_SET handshake (23 set, 31 ack) and clears it, and finally reads
 * GMU_DCVS_RETURN and only LOGS a non-zero answer. The non-legacy branch sends HFI_H2F_MSG_GX_BW_PERF_VOTE {ack_type 1
 * (blocking), perf_index, bandwidth 0 -- Linux never sets bw, "TODO: bus scaling"} and nothing else (a6xx_hfi_set_freq). An
 * a630 is legacy -- its firmware is HFI v1 and has no GX_BW_PERF_VOTE handler -- so the vote alone, which is what this
 * function used to send for every chip, would ask the firmware for a command it does not implement. GMU_OOB_GPU_SET is the
 * power-on request and is not part of either path. */
/* The legacy frequency mechanism, shared by the two callers that can ask for a level: Sdm845GmuSetFreq (a later change
 * with GX already up) and Sdm845GmuPowerGx (the level the rail comes up at). It is a helper and not a paragraph copied
 * twice because the copy is what this file has already been burned by: the HFI vote below sat in the power-on path for
 * an a630 while the DCVS writes it needs sat here, and the host double answered the vote the chip never answers. */
static Sdm845GmuStatus set_freq_legacy(Sdm845GmuDevice *d, unsigned perf_index, Sdm845GmuGxResult *r)
{
    Sdm845GmuResult io = {0};
    if (core_write(d, GMU_DCVS_ACK_OPTION, 0, &io) ||
        core_write(d, GMU_DCVS_PERF_SETTING, DCVS_PERF_SETTING_MODE | (perf_index & 0xfu), &io) ||
        core_write(d, GMU_DCVS_BW_SETTING, DCVS_BW_INVALID, &io) || d->io.barrier(d->io.cookie))
        return Sdm845GmuIoError;
    const Sdm845GmuStatus waited = set_oob(d, OOB_DCVS_SET_REQUEST_LEGACY, OOB_DCVS_SET_ACK_LEGACY, &r->oob_info,
                                           &r->oob_polls, &io);
    /* a6xx_gmu_clear_oob writes the CLEAR bit through HOST2GMU_INTR_SET -- the request register, not the ack one the
     * set_oob path uses -- and it does so whatever the wait returned, so a failed handshake still drops the request. */
    if (core_write(d, GMU_HOST2GMU_INTR_SET, 1u << OOB_DCVS_SET_ACK_LEGACY, &io) || d->io.barrier(d->io.cookie))
        return Sdm845GmuIoError;
    if (waited != Sdm845GmuSuccess) return waited;
    if (core_read(d, GMU_DCVS_RETURN, &r->dcvs_return, &io)) return Sdm845GmuIoError;
    /* Linux logs a non-zero GMU_DCVS_RETURN and carries on, so the status stays Success and the raw answer is the caller's
     * to read -- devfreq treats the change as applied, exactly as it would there. */
    r->vote_status = AdrenoHfiSuccess;
    r->vote_error = 0;
    return Sdm845GmuSuccess;
}

Sdm845GmuStatus Sdm845GmuSetFreq(Sdm845GmuDevice *d, unsigned perf_index, Sdm845GmuGxResult *r)
{
    if (!r) return Sdm845GmuArgument;
    *r = (Sdm845GmuGxResult){0};
    if (!d || perf_index < 1 || perf_index > 7) return Sdm845GmuArgument;
    if (d->poisoned || d->hfi.poisoned) return Sdm845GmuPoisoned;
    if (!d->startup.completed) return Sdm845GmuStateMismatch;
    r->gx_on = 1;                    /* this path does not touch GX */
    if (d->legacy) return set_freq_legacy(d, perf_index, r);
    /* The bandwidth word is 0: a6xx_hfi_set_freq sets msg.bw = 0 with a "TODO: bus scaling" beside it, and the table it would
     * index into has a single level anyway (a6xx_build_bw_table for an a630). */
    const uint32_t vote[3] = {1, perf_index, 0u};
    uint32_t out[16]; size_t count = 0;
    r->vote_status = AdrenoHfiExchange(&d->hfi, 30, vote, 3, 1000, hfi_wait, out, 16, &count, &r->vote_error);
    if (r->vote_status == AdrenoHfiSuccess) return Sdm845GmuSuccess;
    return r->vote_status == AdrenoHfiFirmwareError ? Sdm845GmuProtocolError : Sdm845GmuTimeout;
}

Sdm845GmuStatus Sdm845GmuPowerGx(Sdm845GmuDevice *d, unsigned perf_index, Sdm845GmuGxResult *r)
{
    if (!r) return Sdm845GmuArgument;
    *r = (Sdm845GmuGxResult){0};
    if (!d || perf_index < 1 || perf_index > 7) return Sdm845GmuArgument;
    if (d->poisoned || d->hfi.poisoned) return Sdm845GmuPoisoned;
    if (!d->startup.completed) return Sdm845GmuStateMismatch;
    Sdm845GmuResult io = {0};
    if (core_read(d, GMU_SPTPRAC_PWR_CLK_STATUS, &r->gx_before, &io)) return Sdm845GmuIoError;
    /* An a630's firmware is HFI v1: it has no GX_BW_PERF_VOTE handler, so a vote here is a message nobody answers and
     * the wait would time out with the rail still collapsed. Linux sets the level with the DCVS registers and the
     * GMU_OOB_DCVS_SET handshake -- a6xx_gmu_set_freq's legacy branch, which a6xx_gmu_fw_start runs before hw_init's
     * GMU_OOB_GPU_SET -- so the power-on path uses the same mechanism and then asks for the rail. */
    Sdm845GmuStatus tuned = Sdm845GmuSuccess;
    if (d->legacy) {
        tuned = set_freq_legacy(d, perf_index, r);
    } else {
        const uint32_t vote[3] = {1, perf_index, 0u};
        uint32_t out[16]; size_t count = 0;
        r->vote_status = AdrenoHfiExchange(&d->hfi, 30, vote, 3, 1000, hfi_wait, out, 16, &count, &r->vote_error);
        if (r->vote_status != AdrenoHfiSuccess) tuned = r->vote_status == AdrenoHfiFirmwareError ? Sdm845GmuProtocolError : Sdm845GmuTimeout;
    }
    /* The rail word is read even when the level did not take: a caller that is told the vote failed still needs to know
     * whether GX is up, and the two answers are different failures. */
    if (core_read(d, GMU_SPTPRAC_PWR_CLK_STATUS, &r->gx_after, &io)) return Sdm845GmuIoError;
    if (tuned != Sdm845GmuSuccess) { r->gx_on = 0; return tuned; }
    /* a6xx_gmu_set_oob(GMU_OOB_GPU_SET): the legacy GMU answers on 16/24, the newer one on 30/31 (a6xx_gmu.c:259-293). */
    const unsigned request = d->legacy ? OOB_GPU_SET_REQUEST_LEGACY : OOB_GPU_SET_REQUEST;
    const unsigned ack = d->legacy ? OOB_GPU_SET_ACK_LEGACY : OOB_GPU_SET_ACK;
    Sdm845GmuStatus status = set_oob(d, request, ack, &r->oob_info, &r->oob_polls, &io);
    if (core_read(d, GMU_SPTPRAC_PWR_CLK_STATUS, &r->gx_after, &io)) return Sdm845GmuIoError;
    r->gx_on = status == Sdm845GmuSuccess && !(r->gx_after & GX_OFF_BITS);
    if (status == Sdm845GmuSuccess && !r->gx_on) status = Sdm845GmuStateMismatch;
    return status;
}

Sdm845GmuStatus Sdm845GmuReleaseGpu(Sdm845GmuDevice *d, Sdm845GmuResult *r)
{
    if (!d || !r) return Sdm845GmuArgument;
    const Sdm845GmuIo io = d->io;
    /* a6xx_gmu_clear_oob writes the CLEAR bit through HOST2GMU_INTR_SET: the request register is the one the
     * firmware watches, and the ack register only carries the answer. Leaving GPU_SET set keeps the GMU in the
     * out-of-band mode the cold start put it in, so its own power management never takes the GPU back. */
    const unsigned clear = d->legacy ? OOB_GPU_SET_CLEAR_LEGACY : OOB_GPU_SET_CLEAR_NEW;
    if (core_write(d, GMU_HOST2GMU_INTR_SET, 1u << clear, r) || io.barrier(io.cookie)) return Sdm845GmuIoError;
    /* A legacy GMU was also told a boot was coming (GMU_OOB_BOOT_SLUMBER); that request has to go with the other. */
    if (d->legacy &&
        (core_write(d, GMU_HOST2GMU_INTR_SET, 1u << OOB_BOOT_SLUMBER_CLEAR, r) || io.barrier(io.cookie)))
        return Sdm845GmuIoError;
    return Sdm845GmuSuccess;
}

Sdm845GmuStatus Sdm845GmuReadTimestamp(Sdm845GmuDevice *d, Sdm845GmuTimestampResult *r)
{
    if (!r) return Sdm845GmuArgument;
    *r = (Sdm845GmuTimestampResult){0};
    if (!d) return Sdm845GmuArgument;
    /* No startup requirement: Linux reads this counter through whichever of the two paths the chip's funcs
     * table names, and the gmuwrapper path only needs the GMU the device record already holds. Refusing here
     * when the cold start has not run would be a rule this port invented. */
    if (d->poisoned || d->hfi.poisoned) return Sdm845GmuPoisoned;
    const Sdm845GmuIo io = d->io;
    const unsigned request = d->legacy ? OOB_PERFCOUNTER_REQUEST_LEGACY : OOB_PERFCOUNTER_REQUEST;
    const unsigned ack = d->legacy ? OOB_PERFCOUNTER_ACK_LEGACY : OOB_PERFCOUNTER_ACK;
    const unsigned clear = d->legacy ? OOB_PERFCOUNTER_CLEAR_LEGACY : OOB_PERFCOUNTER_CLEAR;
    /* a6xx_gmu_set_oob writes the request, waits for the answer and always clears the answer back, so the
     * bracket is one helper call and one explicit clear of the request bit itself. */
    Sdm845GmuResult oob = {0};
    r->request_status = (uint32_t)set_oob(d, request, ack, &r->oob_info, &r->oob_polls, &oob);
    if (r->request_status != (uint32_t)Sdm845GmuSuccess) return (Sdm845GmuStatus)r->request_status;
    /* The read is inside the bracket: a6xx_gmu_get_timestamp holds the request across the gpu_read64 and only
     * then clears it. */
    Sdm845GmuStatus status = Sdm845GmuTimeout;
    for (uint32_t attempt = 0; attempt < TIMESTAMP_RETRIES; ++attempt) {
        uint32_t high_first = 0, low = 0, high_second = 0;
        ++r->retries;
        if (core_read(d, GMU_ALWAYS_ON_COUNTER_H, &high_first, &oob) ||
            core_read(d, GMU_ALWAYS_ON_COUNTER_L, &low, &oob) ||
            core_read(d, GMU_ALWAYS_ON_COUNTER_H, &high_second, &oob)) {
            status = Sdm845GmuIoError;
            break;
        }
        r->high = high_second;
        r->low = low;
        if (high_first != high_second) continue;   /* the counter carried between the two high reads */
        r->ticks = ((uint64_t)high_second << 32) | (uint64_t)low;
        status = Sdm845GmuSuccess;
        break;
    }
    /* The clear goes out on the request register, like every other clear in this file, and it goes out even when
     * the read failed: leaving the GMU out of band would cost more than the read it was asked for. */
    if (core_write(d, GMU_HOST2GMU_INTR_SET, 1u << clear, &oob) || io.barrier(io.cookie)) return Sdm845GmuIoError;
    return status;
}

AdrenoHfiStartupStatus Sdm845GmuBuildStartup(const uint8_t *gfx, size_t gfx_bytes, const uint8_t *mx, size_t mx_bytes,
    const uint8_t *cx, size_t cx_bytes, AdrenoHfiStartupConfig *out)
{
    /* [SDM845] sdm845.dtsi gpu_opp_table: 710/675/596/520/414/342/257 MHz with RPMh levels
     * TURBO_L1/TURBO/NOM_L1/NOM/SVS_L1/SVS/LOW_SVS = 416/384/320/256/192/128/64 (qcom-rpmpd.h), plus
     * the off entry Linux's a6xx_gmu_pwrlevels_probe adds. */
    static const uint64_t gpu_hz[8] = {0, 257000000, 342000000, 414000000, 520000000, 596000000, 675000000, 710000000};
    static const uint32_t gpu_level[8] = {0, 64, 128, 192, 256, 320, 384, 416};
    static const uint64_t gmu_hz[2] = {0, 200000000};
    static const uint32_t gmu_level[2] = {0, 48};
    if (!out || !gfx || !mx || !cx) return AdrenoHfiStartupInvalid;
    AdrenoHfiStartupConfig c = {0};
    uint32_t votes[16];
    if (AdrenoHfiArcVotes(gpu_level, 8, gfx, gfx_bytes, mx, mx_bytes, votes, 16)) return AdrenoHfiStartupInvalid;
    c.gpu_count = 8;
    for (unsigned i = 0; i < 8; ++i) c.gpu[i] = (AdrenoHfiPerformanceLevel){gpu_hz[i], votes[i]};
    if (AdrenoHfiArcVotes(gmu_level, 2, cx, cx_bytes, mx, mx_bytes, votes, 16)) return AdrenoHfiStartupInvalid;
    c.gmu_count = 2;
    for (unsigned i = 0; i < 2; ++i) c.gmu[i] = (AdrenoHfiPerformanceLevel){gmu_hz[i], votes[i]};
    /* a6xx_build_bw_table (a6xx_hfi.c:509-546), which is the table an a630 gets and not a650_build_bw_table's shape: one "off"
     * level, "since the 630 GMU doesn't do bus scaling", three DDR commands waited on with mask 0x07 and three CNOC commands
     * waited on with 0x05, each three commit words. The addresses are the firmware's own BCM block -- DDR 0x50000, 0x5005c,
     * 0x5000c; CNOC 0x50034, 0x5007c, 0x5004c -- not iovas this kernel maps: Linux hard-codes them because "the values for the
     * sdm845 GMU are known and fixed so we can hard code them", and the firmware writes the BCMs itself. */
    c.bandwidth_count = 1;
    c.ddr_count = 3; c.ddr_wait_mask = 0x07;
    c.ddr_addresses[0] = 0x50000u; c.ddr_addresses[1] = 0x5005cu; c.ddr_addresses[2] = 0x5000cu;
    c.ddr_data[0][0] = c.ddr_data[0][1] = c.ddr_data[0][2] = 0x40000000u;
    c.cnoc_count = 3; c.cnoc_wait_mask = 0x05;
    c.cnoc_addresses[0] = 0x50034u; c.cnoc_addresses[1] = 0x5007cu; c.cnoc_addresses[2] = 0x5004cu;
    c.cnoc_data[0][0] = 0x40000000u; c.cnoc_data[0][1] = 0x00000000u; c.cnoc_data[0][2] = 0x40000000u;
    c.cnoc_data[1][0] = 0x60000001u; c.cnoc_data[1][1] = 0x20000001u; c.cnoc_data[1][2] = 0x60000001u;
    if (AdrenoHfiStartupValidate(&c) != AdrenoHfiStartupSuccess) return AdrenoHfiStartupInvalid;
    *out = c;
    return AdrenoHfiStartupSuccess;
}
