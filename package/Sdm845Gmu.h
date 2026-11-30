/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SDM845 (Adreno 630, enchilada) GMU cold start. Derived line for line from pipa's A650Gmu.c (Adreno 650, SM8250),
 * with only the board constants changed; the sequence itself is Linux v6.6 a6xx_gmu.c's a6xx family order:
 * a6xx_gmu_rpmh_init (GPU RSC + the PDC start/enable the AOP cannot do for us), a6xx_rpmh_stop, then
 * a6xx_gmu_resume's cold path (a6xx_gmu_fw_start: FAL interfaces, register retention, the RSC wake-up, firmware into
 * ITCM/DTCM/instruction cache, the boot registers, a6xx_gmu_power_config, a6xx_gmu_start, a6xx_gmu_hfi_start) and
 * a6xx_hfi_start (performance table, bandwidth table, core firmware start, start) through UniXNU's
 * kits/AdrenoFirmware HFI transport.
 *
 * Differences from A650Gmu.c, all marked [SDM845]:
 *   - chip id 0x06030001 (a630) instead of 0x06050002 (a650);
 *   - the RSC sequencer microcode is the a630 image (0xa7a506a0 ... 0x0020e8a8) instead of the a650 image;
 *   - the caller passes the SDM845 windows: GMU core 0x0506a000+0x30000 (RSCC at +0x23000), PDC 0x0b280000+0x10000.
 *   - the a630 is legacy (a6xx_gmu.c:1640), so the image is copied into ITCM instead of planned from records, and the
 *     boot tail of a6xx_gmu_fw_start runs between the reset release and the HFI start (a6xx_gmu.c:814-833): the GX rail
 *     request carrying the highest level's arc vote and the boot-slumber OOB handshake, then SPTPRAC. A legacy GMU also
 *     answers GMU_OOB_GPU_SET on bits 16/24 rather than 30/31 (a6xx_gmu.c:307).
 * No clock, power, SMMU or GX action happens here: the caller has CX on, the GMU clocks running and the GMU's own
 * SMMU context mapping the four memory regions. Host-tested by package/test_sdm845gmu.c (phases 1-8, ten refusal, fault,
 * timeout and mismatch controls; the HFI transport is a documented host double in package/test_sdm845gmu_hfi.c because
 * AdrenoHfi.c needs little-endian AArch64); the upstream A650GmuTests.c covers the pipa port. See SDM845-GMU-PORT.md for
 * the bring-up checklist. */
#ifndef SDM845_GMU_H
#define SDM845_GMU_H
#include "AdrenoHfiStartup.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Four register blocks, because the a630's GMU node declares three reg entries and the RSC lives
 * inside the first: `gmu` at 0x0506a000 for 0x30000 bytes, `gmu_pdc` at 0x0b280000 for 0x10000 and
 * `gmu_pdc_seq` at 0x0b480000 for 0x10000 (dts/sdm845.dtsi, upstream's cells). The RSCC is the tail
 * of the core window from +0x23000, which is how a6xx_gmu.c derives it when the tree has no separate
 * `rscc` resource (a6xx_gmu.c:1668-1674) -- this tree has none, so 0xd000 is the slice's real size and
 * 0x10000 was a number no window here can satisfy. */
enum {Sdm845GmuCore, Sdm845GmuRscc, Sdm845GmuPdc, Sdm845GmuPdcSeq, Sdm845GmuWindows};
#define SDM845_GMU_CORE_BYTES 0x30000u
#define SDM845_GMU_RSCC_BYTES 0xd000u   /* the core window from +0x23000 to its end */
#define SDM845_GMU_PDC_BYTES 0x10000u
#define SDM845_GMU_PDC_SEQ_BYTES 0x10000u
/* The cold start's poll budget: how many times one register is read before it counts as
 * not ready.  Sdm845Gmu's poll() reads once per 100 us and returns Timeout when
 * `now - start >= 10000`, so 10000/100 + 1 = 101 reads are reachable and any larger
 * number is one the wall clock stops first -- behaviourally the same, textually a
 * different claim.  This is the only definition: Sdm845GpuAttach.h and Sdm845GpuBoot.h
 * alias it, and the driver passes it instead of a literal, because three copies of one
 * number is how the a630 path came to poll 512 times for a bound that reaches 101. */
#define SDM845_GMU_POLL_BUDGET 101u
#define SDM845_GMU_CHIP_ID 0x06030001u   /* DTS qcom,chipid */
typedef enum {
    Sdm845GmuSuccess, Sdm845GmuArgument, Sdm845GmuFirmware, Sdm845GmuBusy, Sdm845GmuIoError, Sdm845GmuStateMismatch, Sdm845GmuTimeout,
    Sdm845GmuClockError, Sdm845GmuPoisoned, Sdm845GmuFault, Sdm845GmuProtocolError
} Sdm845GmuStatus;
typedef struct {
    void *cookie;
    size_t bytes[Sdm845GmuWindows];
    int (*read32)(void *, unsigned window, size_t byte_offset, uint32_t *);
    int (*write32)(void *, unsigned window, size_t byte_offset, uint32_t);
    int (*barrier)(void *);
} Sdm845GmuIo;
typedef struct {
    void *cookie;
    int (*now_us)(void *, uint64_t *);
    int (*wait_us)(void *, unsigned);
} Sdm845GmuServices;
/* A region the GMU reaches through its SMMU context, and the CPU's view of it (Normal non-cacheable or write-combined). */
typedef struct {volatile uint32_t *cpu; size_t bytes; uint64_t iova;} Sdm845GmuMemory;
typedef struct {
    uint32_t chip_id;
    const uint8_t *firmware; size_t firmware_bytes;   /* a630_gmu.bin */
    Sdm845GmuMemory icache, dummy, log, hfi;            /* a6xx_gmu_init: icache at 0x4000, dummy page at 0x60000000 */
    /* The region an HFI v1 firmware writes its log into, handed to it in INIT (a6xx_gmu.c allocates 16 KiB for an
     * a630). Unused by a newer GMU, which is sent no such field. */
    Sdm845GmuMemory debug;
    unsigned poll_budget;                              /* polls of 100 us, each poll also stopped at 10 ms */
    /* How the image is loaded. a6xx_gmu.c marks the a630 family legacy ("HFI v1, has sptprac") and then copies the
     * file to GMU_CM3_ITCM_START word by word instead of walking its block records: the a630 image is not a block
     * stream, it is the ITCM and DTCM contents themselves (32768 bytes, so it runs from 0x0c00 to 0x2bff and covers
     * both). Nonzero selects that path; the a630 allocates no icache and no dummy page, so their geometry is not
     * checked. The board sets it (it knows its chip id); the block path stays for the a650 family. */
    unsigned legacy;
} Sdm845GmuConfig;
typedef struct {
    Sdm845GmuIo io; Sdm845GmuServices services; AdrenoHfi hfi;
    uint32_t poisoned, boot_attempted;
    AdrenoHfiStartup startup;
    /* What the load learned and a later PowerGx still needs without a config in hand: whether the GMU answers the legacy
     * out-of-band bits (16/24) or the newer pair (30/31), and the arc vote the legacy boot tail sends. */
    unsigned legacy;
    uint32_t boot_vote;
} Sdm845GmuDevice;
typedef struct {
    uint32_t phase, write_attempts, read_attempts, poll_reads;
    uint32_t blocks, memory_changed, reset_verified;
    uint32_t rsc_stop_status, rscc_ack, firmware_version, firmware_init_result, hfi_status;
    uint32_t firmware_ready_observed, hfi_ready_observed;
    uint32_t ao_fault_status, cm3_fault_status;
    uint32_t resources_must_retain;
    /* The legacy tail between the reset release and the HFI start: the vote the GX rail request carried, the boot
     * slumber answer, and the SPTPRAC status the enable step polled. */
    uint32_t boot_vote, boot_info, sptprac_status;
    uint32_t gx_rail_observed, sptprac_observed;
} Sdm845GmuResult;
/* The RSC setup, firmware load and GMU release up to the HFI queues' readiness. One attempt per device; any failure after
 * the first write puts the GMU back in reset and poisons the device. */
Sdm845GmuStatus Sdm845GmuLoadAndStartHfi(Sdm845GmuDevice *, const Sdm845GmuConfig *, Sdm845GmuResult *);
typedef struct {
    unsigned polls_per_command, wait_interval_us;
    uint64_t command_timeout_us, total_timeout_us;
} Sdm845GmuStartupLimits;
typedef struct {
    Sdm845GmuResult load;
    AdrenoHfiStartupResult protocol;
    AdrenoHfiStartupStatus protocol_status;
    Sdm845GmuStatus health_status;
} Sdm845GmuStartupResult;
/* The load, then the HFI startup messages with their acknowledgements; then the GMU2HOST interrupt clear and mask of
 * a6xx_gmu_resume. */
Sdm845GmuStatus Sdm845GmuColdStart(Sdm845GmuDevice *, const Sdm845GmuConfig *, const AdrenoHfiStartupConfig *,
    const Sdm845GmuStartupLimits *, Sdm845GmuStartupResult *);
/* After a complete cold start: GX power through the GMU, as Linux brings it up. The level is set first, in the mechanism
 * the family has: a6xx_gmu_set_initial_freq's legacy branch (the DCVS registers plus GMU_OOB_DCVS_SET) on an a630, whose
 * HFI v1 firmware has no GX_BW_PERF_VOTE handler, or the vote {ack_type 1 (blocking), perf_index, bandwidth 0} on a newer
 * one. Then hw_init's a6xx_gmu_set_oob(GMU_OOB_GPU_SET) sets HOST2GMU bit 16 and waits for GMU2HOST bit 24 on a legacy
 * GMU, or 30 and 31 on a newer one (100 us apart, 10 ms), then clears it. GX is on when SPTPRAC_PWR_CLK_STATUS shows
 * neither GX_HM_GDSC_POWER_OFF (bit 6) nor GX_HM_CLK_OFF (bit 7) (a6xx_gmu_gx_is_on). perf_index 1..7 picks the GPU level
 * of Sdm845GmuBuildStartup's table (257 to 710 MHz). */
typedef struct {
    uint32_t vote_status, vote_error, oob_polls, oob_info, gx_before, gx_after;
    uint32_t gx_on;
    /* The legacy frequency path's GMU_DCVS_RETURN, which Linux logs rather than fails on; 0 when it accepted the level.
     * Set by both Sdm845GmuSetFreq and a legacy Sdm845GmuPowerGx, unused by the non-legacy path. */
    uint32_t dcvs_return;
} Sdm845GmuGxResult;
Sdm845GmuStatus Sdm845GmuPowerGx(Sdm845GmuDevice *, unsigned perf_index, Sdm845GmuGxResult *);
/* A frequency change with GX already up, in the mechanism the chip has. A legacy GMU (a630, HFI v1) is driven through the
 * DCVS registers plus the GMU_OOB_DCVS_SET handshake and answers with GMU_DCVS_RETURN, which a6xx_gmu_set_freq logs rather
 * than fails on; a non-legacy one gets HFI_H2F_MSG_GX_BW_PERF_VOTE {ack_type 1 (blocking), perf_index, bandwidth} and
 * nothing else. The OOB handshake here is DCVS's, not GMU_OOB_GPU_SET's (that one is power-on and belongs to PowerGx). */
Sdm845GmuStatus Sdm845GmuSetFreq(Sdm845GmuDevice *, unsigned perf_index, Sdm845GmuGxResult *);
/* Hands the GPU back to the GMU after the cold start: a6xx_hw_init() ends with
 * a6xx_gmu_clear_oob(GMU_OOB_GPU_SET) and, on a legacy GMU, a further clear of GMU_OOB_BOOT_SLUMBER
 * (a6xx_gpu.c:1460-1465). Both are level requests, not pulses: leaving either set keeps the GMU in the
 * out-of-band mode the boot put it in, so its own power management never resumes and a later rail or
 * frequency request answers a GMU that is still waiting for the host. The clear bits are written through
 * HOST2GMU_INTR_SET, as a6xx_gmu_clear_oob does (a6xx_gmu_oob_bits: GPU_SET clear 24 legacy / 31 new,
 * BOOT_SLUMBER clear 30). */
Sdm845GmuStatus Sdm845GmuReleaseGpu(Sdm845GmuDevice *, Sdm845GmuResult *);
/* The GPU's always-on counter, read the way a6xx_gmu_get_timestamp reads it (a6xx_gpu.c:2042-2059): inside
 * a6xx_gmu_set_oob(GMU_OOB_PERFCOUNTER_SET) / a6xx_gmu_clear_oob(GMU_OOB_PERFCOUNTER_SET), under the gmu lock,
 * with the comment "Force the GPU power on so we can read this register" over it. The bracket is the whole
 * point: on a collapsed GX rail the counter is frozen or answers whatever the domain left in the register, so
 * a timestamp taken outside the request is a number nobody measured. The counter is 64 bits over two dwords
 * and can roll over between them, so the high word is read twice and the pair is retried until it is stable;
 * a counter that never settles is a timeout, not a value. The bits are 17/25 with a 25 clear on a legacy GMU
 * and 28/30 with a 29 clear on a newer one (a6xx_gmu_oob_bits). The clear is written whatever the request
 * returned, as a6xx_gmu_set_oob does, so a failed handshake does not leave the GMU in out-of-band mode. */
typedef struct {
    uint32_t request_status, oob_polls, oob_info;
    uint32_t low, high, retries;
    uint64_t ticks;
} Sdm845GmuTimestampResult;
Sdm845GmuStatus Sdm845GmuReadTimestamp(Sdm845GmuDevice *, Sdm845GmuTimestampResult *);
/* The HFI tables for enchilada: the GPU levels of sdm845.dtsi's gpu_opp_table (257 to 710 MHz, RPMh levels 64 to 416) and
 * the GMU's 200 MHz at MIN_SVS (48), each with an off entry, voted from the command DB's gfx/mx and cx/mx level lists
 * (16-bit words); the bandwidth table is a6xx_build_bw_table's, which is the one an a630 gets: a single "off" level and the
 * firmware's own BCM addresses (DDR 0x50000/0x5005c/0x5000c waited on with mask 0x07, CNOC 0x50034/0x5007c/0x5004c with
 * 0x05), not iovas this kernel maps. Linux hard-codes them because "the values for the sdm845 GMU are known and fixed". */
AdrenoHfiStartupStatus Sdm845GmuBuildStartup(const uint8_t *gfx, size_t gfx_bytes, const uint8_t *mx, size_t mx_bytes,
    const uint8_t *cx, size_t cx_bytes, AdrenoHfiStartupConfig *out);
#ifdef __cplusplus
}
#endif
#endif
