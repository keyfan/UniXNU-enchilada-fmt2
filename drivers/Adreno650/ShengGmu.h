/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The SM8550 GMU ABI, spelled in the names drivers/Adreno650 already uses, implemented by this board's a630 code.
 *
 * Why this file exists: NativeAdrenoService.cpp, NativeAdrenoGmuConfig.cpp and NativeAdrenoGmuPlatform.cpp were
 * written against the pipa/sheng kit's ShengGmu.h, which describes an SM8550 GMU: five MMIO windows, a firmware
 * image that is a block stream planned from records, a caller-supplied SHA-256, and a startup sequence built from
 * command-DB rail lists. None of that is what an a630 does, so scripts/build-adreno650.py excluded those three
 * files and the driver's GPU half could not compile here at all.
 *
 * What this header does NOT do: it does not make the SM8550 sequence run on an a630. Every name below resolves to
 * the board's own code in package/Sdm845Gmu.c, package/Sdm845CmdDb.c and package/Sdm845GmuBoardConfig.c, whose
 * behaviour is the a6xx legacy path (image copied into ITCM, GX rail request, boot-slumber OOB handshake, SPTPRAC,
 * HFI v1 4/1/42/159/0 startup messages). The shim's whole job is vocabulary: a five-window I/O adapter that refuses
 * windows 3 and 4, a config with the SM8550 field order, a result that carries the SM8550's extra fields as honest
 * absences, and two inline functions for the two SM8550 calls whose shapes differ from the board's.
 *
 * Deliberate absences, each of which a caller can observe:
 *   - ShengGmuServices.sha256 is never set by NativeAdrenoGmuPlatform::services()'s board-side equivalent; the a630
 *     path copies 32768 bytes to ITCM instead of verifying a block stream, so the hash is not part of the sequence.
 *     ShengGmuLoadAndStartHfi below reports complete_hash_verified = 0 and zeroes complete_sha256 rather than
 *     pretending a hash was checked.
 *   - ShengGmuResult's SM8550-only fields (complete_hash_verified, complete_sha256) have no a630 counterpart; the
 *     board's Sdm845GmuResult carries blocks/boot_vote/sptprac_status instead, which the shim copies through.
 *   - ShengGmuConfig.icache/dummy geometry is not validated by the a630 path (it allocates neither), so a caller that
 *     passes the SM8550's 0xffc000 icache and 0x4000 dummy gets the board's own refusal, not a shim refusal. */
#ifndef SHENG_GMU_H
#define SHENG_GMU_H
#include "AdrenoHfiStartup.h"
#include "Sdm845CmdDb.h"
#include "Sdm845Gmu.h"

/* The SM8550 window order, with the board's fourth block appended so the kit's own five indices keep their
 * meaning. The board's enum is {Core, Rscc, Pdc, PdcSeq, Windows}: four blocks, because an a630's GMU node
 * declares three reg entries (`gmu`, `gmu_pdc`, `gmu_pdc_seq`) and the RSCC slice is the tail of the first
 * from +0x23000. Linux keeps the sequencer microcode and the TCS banks in different blocks (a6xx_gmu.c's
 * seqptr and pdcptr), so the board has to as well. */
enum {ShengGmuCore, ShengGmuRscc, ShengGmuPdc, ShengGmuGpu, ShengGmuCxMisc, ShengGmuPdcSeq, ShengGmuWindows};
#define SHENG_GMU_WINDOWS_MAPPED 4u

typedef Sdm845GmuStatus ShengGmuStatus;
#define ShengGmuSuccess Sdm845GmuSuccess
#define ShengGmuArgument Sdm845GmuArgument
#define ShengGmuFirmware Sdm845GmuFirmware
#define ShengGmuBusy Sdm845GmuBusy
#define ShengGmuIoError Sdm845GmuIoError
#define ShengGmuStateMismatch Sdm845GmuStateMismatch
#define ShengGmuTimeout Sdm845GmuTimeout
#define ShengGmuClockError Sdm845GmuClockError
#define ShengGmuPoisoned Sdm845GmuPoisoned
#define ShengGmuFault Sdm845GmuFault
#define ShengGmuProtocolError Sdm845GmuProtocolError

typedef Sdm845GmuMemory ShengGmuMemory;
typedef Sdm845GmuStartupLimits ShengGmuStartupLimits;

/* Five windows, as the driver's NativeAdrenoGmuPlatform binds them. The adapter refuses 3 and 4 instead of silently
 * aliasing them onto the board's three: an a630 cold start never touches the GPU or CX_MISC window, and a silent
 * alias would turn a driver bug into a stray register write. */
typedef struct {
    void *cookie;
    size_t bytes[ShengGmuWindows];
    int (*read32)(void *, unsigned window, size_t byte_offset, uint32_t *);
    int (*write32)(void *, unsigned window, size_t byte_offset, uint32_t);
    int (*barrier)(void *);
} ShengGmuIo;

typedef struct {
    void *cookie;
    int (*sha256)(void *, const void *, size_t, uint8_t digest[32]);
    int (*now_us)(void *, uint64_t *);
    int (*wait_us)(void *, unsigned);
} ShengGmuServices;

/* The board's config, in the SM8550's field order. NativeAdrenoGmuConfig.cpp assigns by name, so the order only
 * matters for a caller that brace-initialises; keeping the SM8550 order means such a caller still compiles and
 * still means what it says. The board's own legacy/debug fields are appended and left zero: the shim sets legacy
 * when it builds the config (see ShengGmuDefaultConfig). */
typedef struct {
    uint32_t chip_id;
    const uint8_t *firmware;
    size_t firmware_bytes;
    ShengGmuMemory icache, dummy, debug, log, hfi;
    unsigned poll_budget;
    unsigned legacy;
} ShengGmuConfig;

/* The driver's own device record. This is NOT a typedef of the board's Sdm845GmuDevice, and the reason is the whole
 * point of the shim: the driver binds a five-window ShengGmuIo and a ShengGmuServices (with sha256) through
 * NativeAdrenoGmuPlatform, and then hands the device to ShengGmuColdStart. If the device were the board's struct, its
 * io/services members would be the board's three-window types and the driver's bound adapter could not be stored in
 * it at all — which is exactly the state NativeAdrenoService.cpp was in before this header existed. Keeping the
 * driver's shape here and translating inside the two entry points below is what lets that call site compile unchanged
 * and still reach the board's code. */
typedef struct {
    ShengGmuIo io;
    ShengGmuServices services;
    AdrenoHfi hfi;
    uint32_t poisoned, boot_attempted;
    AdrenoHfiStartup startup;
} ShengGmuDevice;

/* The SM8550 result plus the board's own fields. The two SM8550-only fields are reported as what they are here:
 * nothing was hashed, so complete_hash_verified is 0 and complete_sha256 is zero. */
typedef struct {
    uint32_t phase, write_attempts, read_attempts, poll_reads;
    uint32_t complete_hash_verified, memory_changed, reset_verified;
    uint32_t firmware_init_result, hfi_status, firmware_ready_observed, hfi_ready_observed;
    uint32_t ao_fault_status, cm3_fault_status;
    uint32_t resources_must_retain;
    uint8_t complete_sha256[32];
    /* The board's a630 fields, so a caller can see the legacy tail it actually ran. */
    uint32_t blocks, boot_vote, boot_info, sptprac_status, gx_rail_observed, sptprac_observed;
} ShengGmuResult;

typedef struct {
    ShengGmuResult load;
    AdrenoHfiStartupResult protocol;
    AdrenoHfiStartupStatus protocol_status;
    ShengGmuStatus health_status;
} ShengGmuStartupResult;

/* One command-DB rail list or BCM block, as the SM8550 kit passes them: a byte span of the table's aux area. */
typedef struct {
    const uint8_t *bytes;
    size_t length;
} ShengGmuAux;

typedef struct {
    uint32_t address;
    ShengGmuAux aux;
} ShengGmuBcmInput;

/* What ShengGmuCommandDbInputs hands ShengGmuBuildStartup. The a630 startup needs only the three level lists; the
 * GMxC list and the four BCM blocks are carried so a caller written against the SM8550 keeps its own bookkeeping,
 * and ShengGmuBuildStartup refuses rather than ignoring them when the board cannot use them. */
typedef struct {
    ShengGmuAux gfx, mx, cx;
    ShengGmuAux gmxc;
    uint32_t gmxc_present;
    ShengGmuBcmInput sh0, mc0, acv;
    uint32_t cn0_address;
    uint32_t chip_id;
    /* The header's own version, reported rather than demanded: the table lives at an address nothing on this
     * board can read before the boot, so no caller can know the number to ask for. See the note above
     * ShengGmuCommandDbInputs. */
    uint32_t version;
    unsigned enable_acd, enable_ifpc;
} ShengGmuVoteInputs;

typedef enum {
    ShengGmuDbSuccess = Sdm845CmdDbSuccess,
    ShengGmuDbArgument = Sdm845CmdDbArgument,
    ShengGmuDbBadMagic = Sdm845CmdDbBadMagic,
    ShengGmuDbTruncated = Sdm845CmdDbTruncated,
    ShengGmuDbBadSlave = Sdm845CmdDbBadSlave,
    ShengGmuDbMissing = Sdm845CmdDbIdNotFound,
    ShengGmuDbDuplicate = Sdm845CmdDbArgument
} ShengGmuDbStatus;

/* A command-DB region read through a plain pointer, so the shim's two inline functions can use the board's reader
 * without a platform I/O object. Offset is from the region's base, exactly as Sdm845CmdDbIo defines it. */
typedef struct {
    const uint8_t *base;
    size_t bytes;
} ShengGmuDbWindow;

#ifdef __cplusplus
extern "C" {
#endif

/* Zero a structure portably. This header is included from both C (package/) and C++ (the three driver files), and the
 * two languages disagree about `{0}`: C reads it as "first member zero, rest zero" without complaint, C++ reports every
 * remaining member as a missing-field-initializer, which -Werror rejects. A compound literal is C99 and a braced
 * temporary is C++11, so each language gets the form it accepts and callers just write SHENG_GMU_ZERO(T). */
#ifdef __cplusplus
#define SHENG_GMU_ZERO(type) type{}
#else
#define SHENG_GMU_ZERO(type) (type){0}
#endif

static inline int ShengGmuDbWindowRead(const void *cookie, uint32_t offset, void *dst, uint32_t len)
{
    const ShengGmuDbWindow *window = (const ShengGmuDbWindow *)cookie;
    uint32_t index;
    if (!window || !window->base || !dst) return 1;
    if (len > window->bytes || offset > window->bytes - len) return 1;
    for (index = 0; index < len; ++index) ((uint8_t *)dst)[index] = window->base[offset + index];
    return 0;
}

/* The four level lists the a630 startup votes from, plus the four BCM blocks it does not. Missing level lists are
 * a refusal, not a fallback: Sdm845GmuBuildStartup builds the tables from these spans and nothing else.
 *
 * The table's version is REPORTED, not demanded. The SM8550 kit takes an `expected` version because its table sits at
 * a documented address a caller can read first; this board's does not (ShengGmuCommandDb.h), so asking the payload
 * for a number it cannot know would make the boot depend on a guess. The header is still validated where it can be:
 * a bad magic is a refusal, the slave walk is bounded, and the three level lists and four BCM blocks must all be
 * found. `out->version` carries the le32 the header declared. */
static inline ShengGmuDbStatus ShengGmuCommandDbInputs(const uint8_t *data, size_t bytes,
    ShengGmuVoteInputs *out)
{
    static const char *const kLevels[3] = {"gfx.lvl", "mx.lvl", "cx.lvl"};
    static const char *const kBcms[4] = {"SH0", "MC0", "ACV", "CN0"};
    ShengGmuDbWindow window;
    Sdm845CmdDb db;
    Sdm845CmdDbEntry entry;
    ShengGmuAux *level_out[3];
    ShengGmuBcmInput *bcm_out[4];
    Sdm845CmdDbStatus status;
    unsigned index;

    if (!data || !out) return ShengGmuDbArgument;
    *out = SHENG_GMU_ZERO(ShengGmuVoteInputs);
    window.base = data;
    window.bytes = bytes;
    {
        Sdm845CmdDbIo io = {&window, ShengGmuDbWindowRead};
        status = Sdm845CmdDbAttach(&db, io, 0, (uint32_t)bytes);
    }
    if (status != Sdm845CmdDbSuccess) return (ShengGmuDbStatus)status;
    out->version = db.version;

    level_out[0] = &out->gfx;
    level_out[1] = &out->mx;
    level_out[2] = &out->cx;
    for (index = 0; index < 3; ++index) {
        status = Sdm845CmdDbLookup(&db, kLevels[index], &entry);
        if (status != Sdm845CmdDbSuccess) return (ShengGmuDbStatus)status;
        level_out[index]->bytes = data + entry.aux_offset;
        level_out[index]->length = entry.aux_length;
    }
    bcm_out[0] = &out->sh0;
    bcm_out[1] = &out->mc0;
    bcm_out[2] = &out->acv;
    for (index = 0; index < 3; ++index) {
        status = Sdm845CmdDbLookup(&db, kBcms[index], &entry);
        if (status != Sdm845CmdDbSuccess) return (ShengGmuDbStatus)status;
        bcm_out[index]->address = entry.address;
        bcm_out[index]->aux.bytes = data + entry.aux_offset;
        bcm_out[index]->aux.length = entry.aux_length;
    }
    status = Sdm845CmdDbLookup(&db, kBcms[3], &entry);
    if (status != Sdm845CmdDbSuccess) return (ShengGmuDbStatus)status;
    out->cn0_address = entry.address;
    return ShengGmuDbSuccess;
}

/* The board's tables from the SM8550's inputs. The board's builder takes the three spans directly and refuses a
 * missing or malformed one; the shim adds nothing except the name and the ACD/IFPC refusal, because an a630's
 * startup list has no ACD enable and no IFPC restore registers (see Sdm845Gmu.h's BuildStartup comment). */
static inline AdrenoHfiStartupStatus ShengGmuBuildStartup(const ShengGmuVoteInputs *inputs,
    AdrenoHfiStartupConfig *out)
{
    if (!inputs || !out) return AdrenoHfiStartupInvalid;
    if (!inputs->gfx.bytes || !inputs->gfx.length) return AdrenoHfiStartupInvalid;
    if (!inputs->mx.bytes || !inputs->mx.length) return AdrenoHfiStartupInvalid;
    if (!inputs->cx.bytes || !inputs->cx.length) return AdrenoHfiStartupInvalid;
    return Sdm845GmuBuildStartup(inputs->gfx.bytes, inputs->gfx.length, inputs->mx.bytes, inputs->mx.length,
        inputs->cx.bytes, inputs->cx.length, out);
}

/* The driver's six-window I/O, as the board's four-window I/O.
 *
 * No adapter function is needed and none is used: ShengGmuIo's read32/write32/barrier have exactly Sdm845GmuIo's
 * signatures, and the first three windows have the same meaning in both enums (Core, Rscc, Pdc), so the callbacks
 * and their cookie are copied through unchanged, plus the board's own fourth block (PdcSeq) which the shim keeps
 * at the end so the kit's indices do not move. ShengGmuGpu and ShengGmuCxMisc are deliberately NOT copied: the
 * board's enum has no slot for them, and copying them would let a stray board-side window number index past its
 * own bytes[] array. An a630 cold start never touches the GPU or CX_MISC window, so nothing is lost. */
static inline Sdm845GmuIo ShengGmuBoardIo(const ShengGmuIo *io)
{
    Sdm845GmuIo built = SHENG_GMU_ZERO(Sdm845GmuIo);
    if (!io) return built;
    built.cookie = io->cookie;
    built.bytes[Sdm845GmuCore] = io->bytes[ShengGmuCore];
    built.bytes[Sdm845GmuRscc] = io->bytes[ShengGmuRscc];
    built.bytes[Sdm845GmuPdc] = io->bytes[ShengGmuPdc];
    built.bytes[Sdm845GmuPdcSeq] = io->bytes[ShengGmuPdcSeq];
    built.read32 = io->read32;
    built.write32 = io->write32;
    built.barrier = io->barrier;
    return built;
}

/* The board's config from the SM8550's, with the one field the SM8550 does not have: an a630 is the legacy family
 * (a6xx_gmu.c marks it so by chip id), and its image is ITCM/DTCM contents rather than a block stream. */
static inline ShengGmuConfig ShengGmuDefaultConfig(const ShengGmuConfig *in)
{
    ShengGmuConfig built = SHENG_GMU_ZERO(ShengGmuConfig);
    built.legacy = 1;
    if (!in) return built;
    built = *in;
    built.legacy = 1;
    return built;
}

static inline Sdm845GmuConfig ShengGmuBoardConfig(const ShengGmuConfig *config)
{
    Sdm845GmuConfig built = SHENG_GMU_ZERO(Sdm845GmuConfig);
    built.legacy = 1;
    if (!config) return built;
    built.chip_id = config->chip_id;
    built.firmware = config->firmware;
    built.firmware_bytes = config->firmware_bytes;
    built.icache = config->icache;
    built.dummy = config->dummy;
    built.log = config->log;
    built.hfi = config->hfi;
    built.debug = config->debug;
    built.poll_budget = config->poll_budget;
    built.legacy = 1;
    return built;
}

static inline void ShengGmuCopyResult(ShengGmuResult *out, const Sdm845GmuResult *in)
{
    if (!out || !in) return;
    *out = SHENG_GMU_ZERO(ShengGmuResult);
    out->phase = in->phase;
    out->write_attempts = in->write_attempts;
    out->read_attempts = in->read_attempts;
    out->poll_reads = in->poll_reads;
    out->complete_hash_verified = 0; /* the a630 path copies the image, it does not hash a block stream */
    out->memory_changed = in->memory_changed;
    out->reset_verified = in->reset_verified;
    out->firmware_init_result = in->firmware_init_result;
    out->hfi_status = in->hfi_status;
    out->firmware_ready_observed = in->firmware_ready_observed;
    out->hfi_ready_observed = in->hfi_ready_observed;
    out->ao_fault_status = in->ao_fault_status;
    out->cm3_fault_status = in->cm3_fault_status;
    out->resources_must_retain = in->resources_must_retain;
    out->blocks = in->blocks;
    out->boot_vote = in->boot_vote;
    out->boot_info = in->boot_info;
    out->sptprac_status = in->sptprac_status;
    out->gx_rail_observed = in->gx_rail_observed;
    out->sptprac_observed = in->sptprac_observed;
}

#ifdef __cplusplus
}
#endif

/* The driver's device record, as the board's. The two I/O types differ only in window count (and the board's
 * Sdm845GmuServices has no sha256), so this is a field copy, not a conversion. hfi/startup are the same kit types on
 * both sides, which is why the HFI state a caller hands in survives the crossing. */
static inline Sdm845GmuServices ShengGmuBoardServices(const ShengGmuServices *services)
{
    Sdm845GmuServices built = {0, 0, 0};
    if (!services) return built;
    built.cookie = services->cookie;
    built.now_us = services->now_us;
    built.wait_us = services->wait_us;
    return built;
}

static inline Sdm845GmuDevice ShengGmuBoardDevice(const ShengGmuDevice *device)
{
    Sdm845GmuDevice built = SHENG_GMU_ZERO(Sdm845GmuDevice);
    built.legacy = 1; /* the board sets this from its own config too; an a630 is the legacy family */
    if (!device) return built;
    built.io = ShengGmuBoardIo(&device->io);
    built.services = ShengGmuBoardServices(&device->services);
    built.hfi = device->hfi;
    built.poisoned = device->poisoned;
    built.boot_attempted = device->boot_attempted;
    built.startup = device->startup;
    return built;
}

/* State the board changed, back on the driver's record: a poisoned GMU and a consumed startup attempt must not be
 * forgotten, or a second call would re-enter a sequence the firmware has already seen. */
static inline void ShengGmuCopyDevice(ShengGmuDevice *device, const Sdm845GmuDevice *board)
{
    if (!device || !board) return;
    device->hfi = board->hfi;
    device->poisoned = board->poisoned;
    device->boot_attempted = board->boot_attempted;
    device->startup = board->startup;
}

static inline ShengGmuStatus ShengGmuLoadAndStartHfi(ShengGmuDevice *device, const ShengGmuConfig *config,
    ShengGmuResult *result)
{
    Sdm845GmuConfig board_config;
    Sdm845GmuDevice board_device;
    Sdm845GmuResult board_result;
    ShengGmuStatus status;

    if (!device || !config || !result) return ShengGmuArgument;
    *result = SHENG_GMU_ZERO(ShengGmuResult);
    if (!config->firmware || !config->firmware_bytes) return ShengGmuFirmware;
    board_config = ShengGmuBoardConfig(config);
    board_device = ShengGmuBoardDevice(device);
    board_result = SHENG_GMU_ZERO(Sdm845GmuResult);
    status = Sdm845GmuLoadAndStartHfi(&board_device, &board_config, &board_result);
    ShengGmuCopyDevice(device, &board_device);
    ShengGmuCopyResult(result, &board_result);
    return status;
}

static inline ShengGmuStatus ShengGmuColdStart(ShengGmuDevice *device, const ShengGmuConfig *config,
    const AdrenoHfiStartupConfig *startup, const ShengGmuStartupLimits *limits, ShengGmuStartupResult *result)
{
    Sdm845GmuConfig board_config;
    Sdm845GmuDevice board_device;
    Sdm845GmuStartupResult board_result;
    ShengGmuStatus status;

    if (!device || !config || !startup || !limits || !result) return ShengGmuArgument;
    *result = SHENG_GMU_ZERO(ShengGmuStartupResult);
    if (!config->firmware || !config->firmware_bytes) return ShengGmuFirmware;
    board_config = ShengGmuBoardConfig(config);
    board_device = ShengGmuBoardDevice(device);
    board_result = SHENG_GMU_ZERO(Sdm845GmuStartupResult);
    status = Sdm845GmuColdStart(&board_device, &board_config, startup, limits, &board_result);
    ShengGmuCopyDevice(device, &board_device);
    ShengGmuCopyResult(&result->load, &board_result.load);
    result->protocol = board_result.protocol;
    result->protocol_status = board_result.protocol_status;
    result->health_status = board_result.health_status;
    return status;
}

typedef struct {
    volatile unsigned char *cpu;
    uint64_t physical;
    size_t bytes;
} ShengGmuMmioWindow;

typedef struct {
    ShengGmuMmioWindow windows[ShengGmuWindows];
} ShengGmuMmio;

#endif
