/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Sdm845KernelHooks.c - the platform answers the generic drivers ask for by name.
 *
 * The kernel link of 2026-11-30 (CI run 46382749313) reached `ld` for the first
 * time and then stopped on symbols that no archive in this port defined:
 *
 *   _arm64_platform_sleep_hook        from libArmCpu.a(ArmCpu.o)
 *   _boot_log_export_put              from libAdreno740.a(NativeAdrenoPublish.o)
 *   _native_gop_handoff_call          from libAdreno740.a(NativeAdrenoPublish.o)
 *   _native_gop_handoff_memory        from libAdreno740.a(NativeAdrenoPublish.o)
 *   _native_gpu_dcvs                  from libAdreno740.a(NativeAdrenoSubmit.o)
 *   _native_pmap_user_mappings        from libAdreno740.a(NativeAdrenoMemory.o)
 *
 * Each one is a hook the component expects its PLATFORM to provide.  The
 * components are shared by every board; this file is the enchilada's answers.
 * None of them pretends the feature exists:
 *
 *   - native_pmap_user_mappings is the diagnostic that counts how many pages a
 *     freed buffer still has mapped in a user task (NativeAdrenoMemory.cpp:371
 *     declares it weak_import; a static kernel link still wants it).  This board
 *     has no read-only pmap walk, so it answers 0, which every caller reads as
 *     "no mapping to report" - the same answer the driver gives for a buffer
 *     whose spans it does not own.
 *
 *   - native_gpu_dcvs is the 15-word report slot of a GPU frequency governor
 *     (ShengGmu's package writes level, busy percentage and transitions there).
 *     No governor runs on this board yet: the array exists so a submit can read
 *     its level, and stays zero until a governor writes it.
 *
 *   - boot_log_export_put is the writer the render server's pipeline caches go
 *     through when CONFIG_XNU_BOOT_PROGRESS is on (package/BootLog.c in the
 *     sheng tree).  That instrument is off here, so the call is a no-op that
 *     reports "not stored" (0), not a silent success (non-zero would tell the
 *     plugin its piece was kept).
 *
 *   - native_gop_handoff_call/native_gop_handoff_memory are the display
 *     hand-off (drivers/GopFramebuffer).  This board builds no presenter, so the
 *     call reports kIOReturnUnsupported (0xE00002C7) and the memory query
 *     answers NULL.  The plugin sees a closed door, not a half-open one.
 *
 *   - arm64_platform_sleep_hook is a function pointer ArmCpu declares weak_import
 *     and installs its own armcpuPlatformSleep into when the platform has not
 *     (ArmCpu.cpp:600).  A defined pointer initialised to NULL is what lets that
 *     install happen; a missing symbol is a link error instead.
 *
 * The file is C, not C++: the board archive is compiled as C (see
 * scripts/build-enchilada-gmu.py), and every symbol above has C linkage in the
 * component that declares it.  The signatures here are the ABI the callers use;
 * a parameter type that differs only by a typedef (boolean_t is unsigned int,
 * ppnum_t is unsigned int, task_t is a pointer, IOReturn is int) does not change
 * the symbol or the call.
 */

#include <stddef.h>
#include <stdint.h>

/* The IOKit return code the callers compare against (kIOReturnUnsupported). */
#define SDM845_KERNEL_HOOKS_UNSUPPORTED 0xE00002C7u

/*
 * ArmCpu.cpp:65 declares this weak_import and ArmCpu.cpp:600 installs its own
 * fallback when the pointer is present.  A definition with a NULL value is the
 * difference between "no platform sleep path yet" and "no such symbol".
 */
void (*arm64_platform_sleep_hook)(unsigned int boot_cpu) = NULL;

/*
 * 0 = "no user mapping found".  Callers loop over up to 64 spans and only
 * report a page when this answers non-zero.
 */
unsigned int native_pmap_user_mappings(unsigned int ppnum, void **pmap,
                                       uint64_t *va, char *name)
{
    (void)ppnum;
    (void)pmap;
    (void)va;
    (void)name;
    return 0u;
}

/* The governor's report slot: level, busy percentage, transitions, per-level
 * percentages.  Zero until a governor exists on this board. */
volatile uint32_t native_gpu_dcvs[15];

/* 0 = the piece was not stored (the instrument is off; see CONFIG_XNU_BOOT_PROGRESS). */
int boot_log_export_put(uint32_t generation, uint32_t total, uint32_t offset,
                        const void *data, uint32_t size)
{
    (void)generation;
    (void)total;
    (void)offset;
    (void)data;
    (void)size;
    return 0;
}

/* No display presenter is built: the hand-off is not merely idle, it is absent. */
int native_gop_handoff_call(uint32_t op, void *task, const void *in,
                            size_t in_size, void *out, size_t out_size)
{
    (void)op;
    (void)task;
    (void)in;
    (void)in_size;
    (void)out;
    (void)out_size;
    return (int)SDM845_KERNEL_HOOKS_UNSUPPORTED;
}

void *native_gop_handoff_memory(void)
{
    return NULL;
}
