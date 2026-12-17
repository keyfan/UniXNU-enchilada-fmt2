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

/*
 * ---------------------------------------------------------------------------
 * The kernel's way in: native_gpu_kernel_start().
 *
 * The six hooks above are answers to symbols other people's code asks for.  This
 * one is the other direction -- the board asking the kernel to map its own
 * device windows -- and it exists because the GPU package's entry
 * (Sdm845GpuAttach) expects mapped windows, and only the kernel knows what it
 * mapped.  The mapping is the part that can be proved in isolation, so it is the
 * part this file does: seven ml_io_map calls and one line each.  No register is
 * read: the PDC block hangs the interconnect on any access while its rail is
 * down, and the GMU core and GPUCC are in the CX domain.
 *
 * The cold start is deliberately NOT attempted here, for two reasons.  First, the
 * windows it needs are not powered yet: the GCC and GPUCC votes that make the GMU
 * block readable are the first two stages of Sdm845GpuBringUp, so a cold start
 * driven from bsd_init would have to run the whole sequence, not just the map.
 * Second, the arena the GMU reads through its SMMU needs physical addresses,
 * while Sdm845GmuSmmuTableFromConfig takes a span's CPU address as its physical
 * address -- true only where the image is identity mapped (the payload path).
 * ml_static_vtop() exists to teach it otherwise, and wiring that up is the next
 * level, not this one.  So this entry stops at the windows and says so.
 *
 * Opt-in: -native-gpu-bringup 1.  Absent or any other value leaves the GPU
 * untouched, so a stray boot-arg cannot power a rail before the image address is
 * known.  Returns 0 (not requested / refused), 1 (every window mapped), 2 (a
 * window did not map) -- the caller does not branch on it yet.
 *
 * Compiled only when the board build says SDM845_GPU_KERNEL=1
 * (scripts/build-enchilada-gmu.py); the host tests compile this same file without
 * it, because they have no ml_io_map and must not grow one to test a hook.
 */
#if defined(SDM845_GPU_KERNEL) && SDM845_GPU_KERNEL

/* Declared with their ABI instead of by including XNU headers: the board archive
 * is compiled from the XNU build record, whose include paths do not carry
 * osfmk/pexpert, and these four are the whole contract.  On arm64 vm_offset_t and
 * vm_size_t are uintptr_t (unsigned long), boolean_t is int. */
extern unsigned long ml_io_map(unsigned long phys_addr, unsigned long size);
extern int kprintf(const char *format, ...);
extern int PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_len);
/* drivers/Adreno650/NativeAdrenoMetalPublish.cpp, in the Adreno650 archive: the
 * staged Metal accelerator's publish entry (gated on its own -gpu-metal argument). */
extern int native_adreno_publish_metal(void);

#define SDM845_GPU_KERNEL_ARG "native-gpu-bringup"

typedef struct {
    unsigned long phys;
    unsigned long bytes;
    const char *name;
} Sdm845GpuKernelWindow;

/* dts/sdm845.dtsi, in Sdm845GpuAttach.h's window order: gmu reg[0], reg[1],
 * reg[2], gpu reg[0], gcc, gpucc, adreno_smmu.  The sizes are the minimums
 * Sdm845GpuAttach enforces, not round numbers, so a mapping that is right here is
 * one the attach gate will accept.  RSCC is not a window: it is core + 0x23000. */
static const Sdm845GpuKernelWindow sdm845_gpu_kernel_windows[] = {
    { 0x0506a000ul, 0x30000ul,  "gmu" },
    { 0x0b280000ul, 0x10000ul,  "gmu_pdc" },
    { 0x0b480000ul, 0x10000ul,  "gmu_pdc_seq" },
    { 0x05000000ul, 0x40000ul,  "kgsl_3d0" },
    { 0x00100000ul, 0x1f0000ul, "gcc" },
    { 0x05090000ul, 0x9000ul,   "gpucc" },
    { 0x05040000ul, 0x10000ul,  "adreno_smmu" }
};

#define SDM845_GPU_KERNEL_WINDOW_COUNT \
    (unsigned)(sizeof(sdm845_gpu_kernel_windows) / sizeof(sdm845_gpu_kernel_windows[0]))

int native_gpu_kernel_start(void)
{
    unsigned level = 0;
    unsigned mapped = 0;
    unsigned i;

    if (!PE_parse_boot_argn(SDM845_GPU_KERNEL_ARG, &level, (int)sizeof(level))) {
        return 0;
    }
    if (level != 1u) {
        kprintf("NATIVE_GPU: -%s %u refused: only 1 (map and report) is implemented, "
                "because the cold start needs the firmware image's physical address\n",
                SDM845_GPU_KERNEL_ARG, level);
        return 0;
    }

    kprintf("NATIVE_GPU: begin, %u windows\n", SDM845_GPU_KERNEL_WINDOW_COUNT);
    for (i = 0; i < SDM845_GPU_KERNEL_WINDOW_COUNT; i++) {
        const Sdm845GpuKernelWindow *window = &sdm845_gpu_kernel_windows[i];
        unsigned long base = ml_io_map(window->phys, window->bytes);

        if (!base) {
            kprintf("NATIVE_GPU: window %u %s pa 0x%lx bytes 0x%lx map failed\n",
                    i, window->name, window->phys, window->bytes);
            continue;
        }
        mapped++;
        /* No register is read here on purpose.  ml_io_map only builds page
         * tables; touching a window is what faults.  The PDC block at
         * 0x0b280000 hangs the interconnect on any access, a single read
         * included, while its rail is down (porting.toml, the window note), and
         * GMU core and GPUCC sit in the CX domain.  So this level proves the
         * mapping, not the block, and the addresses are printed for the next
         * level -- the cold start -- to use after the clocks are voted. */
        kprintf("NATIVE_GPU: window %u %s pa 0x%lx bytes 0x%lx -> 0x%lx\n",
                i, window->name, window->phys, window->bytes, base);
    }

    kprintf("NATIVE_GPU: mapped %u of %u windows\n", mapped,
            SDM845_GPU_KERNEL_WINDOW_COUNT);
    if (mapped != SDM845_GPU_KERNEL_WINDOW_COUNT) {
        return 2;
    }
    kprintf("NATIVE_GPU: windows ready; cold start not attempted "
            "(it needs the clock votes first, and the arena's physical addresses)\n");
    /* The staged AGXAccelerator class is linked from the Adreno650 archive
     * (scripts/build-adreno650-accelerator.py) but cannot register itself: its
     * IOAcceleratorES parent exists only after com.apple.iokit.IOGPUFamily
     * loads.  Try that load here, after the windows are mapped.  The entry has
     * its own -gpu-metal gate and records a stage/status for the probe. */
    (void)native_adreno_publish_metal();
    return 1;
}

#endif /* SDM845_GPU_KERNEL */
