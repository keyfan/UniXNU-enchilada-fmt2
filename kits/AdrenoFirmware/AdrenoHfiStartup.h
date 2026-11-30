/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ADRENO_HFI_STARTUP_H
#define ADRENO_HFI_STARTUP_H
#include "AdrenoHfi.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Modern A6xx/A7xx wire profile. Legacy and A8xx table formats are excluded. */
typedef struct {uint64_t hz;uint32_t vote;} AdrenoHfiPerformanceLevel;
typedef struct {
    unsigned gpu_count,gmu_count;
    AdrenoHfiPerformanceLevel gpu[16],gmu[4];
    unsigned bandwidth_count,cnoc_count,ddr_count;
    uint32_t cnoc_wait_mask,ddr_wait_mask;
    uint32_t cnoc_addresses[6],cnoc_data[2][6];
    uint32_t ddr_addresses[8],ddr_data[16][8];
    uint32_t acd_version,acd_enable_mask,acd_stride,acd_count,acd_data[32];
    unsigned enable_ifpc;
    /* Legacy (pre-a650/HFI v1) GMUs take a different sequence: INIT, FW_VERSION,
     * the two-word performance table, the bandwidth table and TEST, with no CORE_FW_START
     * and no START. INIT carries the debug buffer the firmware writes its log into. */
    unsigned legacy;
    uint32_t debug_address,debug_size,boot_state;
} AdrenoHfiStartupConfig;
/* The two values a6xx_hfi_msg_gmu_init_cmd.boot_state may take, named. a6xx_gmu.h:28,31 defines
 * GMU_WARM_BOOT 0 and GMU_COLD_BOOT 1, and a6xx_gmu_resume passes whichever one it decided on into
 * a6xx_hfi_start -> a6xx_hfi_send_gmu_init, which puts it in the INIT message unchanged. The pair is
 * named here because the bare 0 reads as "nothing to say" and got sent on a cold boot for exactly
 * that reason: a GMU whose image has just been written into ITCM and which has just come out of
 * reset is booting cold whatever the field says, and the firmware is entitled to act on it. */
#define ADRENO_HFI_WARM_BOOT 0u
#define ADRENO_HFI_COLD_BOOT 1u
typedef enum {
    AdrenoHfiStageNone,AdrenoHfiStageInit,AdrenoHfiStageFwVersion,
    AdrenoHfiStagePerformance,AdrenoHfiStageBandwidth,AdrenoHfiStageTest,
    AdrenoHfiStageAcdEnable,AdrenoHfiStageAcdTable,AdrenoHfiStageIfpc,
    AdrenoHfiStageCoreStart,AdrenoHfiStageStart,AdrenoHfiStageComplete
} AdrenoHfiStartupStage;
typedef enum {
    AdrenoHfiStartupSuccess,AdrenoHfiStartupInvalid,AdrenoHfiStartupBusy,
    AdrenoHfiStartupPoisoned,AdrenoHfiStartupClockError,AdrenoHfiStartupWaitError,
    AdrenoHfiStartupTimeout,AdrenoHfiStartupPlatformFault,AdrenoHfiStartupTransportError
} AdrenoHfiStartupStatus;
typedef struct {
    void *cookie;
    int (*now_us)(void *,uint64_t *);
    int (*wait_us)(void *,unsigned);
    int (*check_health)(void *); /* real platform fault/ownership checks */
    unsigned polls_per_command,wait_interval_us;
    uint64_t command_timeout_us,total_timeout_us;
} AdrenoHfiStartupServices;
typedef struct {unsigned attempted,poisoned,completed;} AdrenoHfiStartup;
typedef struct {
    AdrenoHfiStartupStage stage;
    AdrenoHfiStatus transport_status;
    uint32_t firmware_error,wire_header,acknowledged_stages;
    unsigned published_commands,poll_reads,resources_must_retain;
    uint64_t elapsed_us;
} AdrenoHfiStartupResult;
/* Validate every input before any queue publication. Frequencies include the
 * zero/off entry, are strictly ascending, exactly representable in wire kHz.
 * Votes and command-db addresses are trusted platform inputs, never guessed
 * by this library. ACD entries are packed for each enabled GPU level; AOSS
 * notification and IFPC power prerequisites must already be established.
 * Unused fixed-capacity slots must be zero. This prevents silently ignoring
 * unsupported or malformed configuration. No input is authenticated here. */
AdrenoHfiStartupStatus AdrenoHfiStartupValidate(const AdrenoHfiStartupConfig *);
AdrenoHfiStartupStatus AdrenoHfiStartupValidateServices(const AdrenoHfiStartupServices *);
/* Payload excludes header. All output storage must be disjoint from inputs.
 * Encodes one selected stage; unused optional stages refuse. Failure leaves
 * payload/header outputs untouched except word_count=0. Capacity >=159. */
AdrenoHfiStartupStatus AdrenoHfiStartupEncode(const AdrenoHfiStartupConfig *,
    AdrenoHfiStartupStage,uint32_t *id,uint32_t *payload,size_t capacity,size_t *word_count);
/* Single attempt, serialized, caller-owned zero-initialized state. Requires
 * a real ready GMU, exclusive coherent HFI allocation and active native4K GMU
 * mappings. Only matching actual ACKs advance the startup sequence. All
 * commands and the whole sequence have monotonic-time AND iteration bounds.
 * Callback operations must themselves be bounded. On any attempted-sequence
 * failure the transport is poisoned; no replay, synthetic ACK or implicit
 * stop occurs. Even success does not authorize resource release or prove GPU
 * execution, power/coherence/SMMU readiness, shader submission or a desktop.
 * Input, state, services, transport, result and shared queues must remain
 * disjoint and pinned; config remains immutable throughout the sequence. */
AdrenoHfiStartupStatus AdrenoHfiStartupRun(AdrenoHfiStartup *,AdrenoHfi *,
    const AdrenoHfiStartupConfig *,const AdrenoHfiStartupServices *,AdrenoHfiStartupResult *);
#ifdef __cplusplus
}
#endif
#endif
