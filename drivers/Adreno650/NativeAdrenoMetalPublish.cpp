/* SPDX-License-Identifier: MIT */
/* Publishes the staged accelerator for the original Metal discovery.
 *
 * The original stack finds a GPU like this: it matches IOServiceMatching("IOAcceleratorES"),
 * reads MetalPluginName from the service it finds, and loads
 * /System/Library/Extensions/<that name>.bundle. So this driver needs one registry object whose
 * class derives from the original IOAcceleratorES. That class is AGXAccelerator
 * (NativeAdrenoAccelerator.cpp), and it cannot register itself: its parent metaclass exists only
 * after com.apple.iokit.IOGPUFamily has been loaded, which is much later than this kernel's own
 * static initializers run. The build therefore stages the class's static initializer out of
 * __DATA,__mod_init_func (scripts/build-adreno650-accelerator.py) and this file runs it by hand,
 * after the kext load, exactly as the sheng board probe does.
 *
 * Opt-in: -gpu-metal 1. Absent or any other value leaves the registry untouched, so a kernel that
 * carries no IOGPUFamily cannot be made to register a class with no parent. The stage/status
 * globals are read by the boot probe: 0 idle, 1 kext load attempted, 2 parent metaclass found,
 * 3 own class registered, 4 object created and initialised, 5 published.
 *
 * No Apple device identity is claimed: the plugin name is this port's own bundle name, the bundle
 * itself arrives through the boot-time addon mount, and the class is named after the original base
 * only so the original sandbox profiles that name that class accept the plugin's open. */
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>

/* Declared here, not through a header: the kext-load C function lives in OSKextLib, whose include path the board
 * archive does not carry, and the kernel's own kmod_info is a global that the sources reference by hand. */
extern "C" kern_return_t OSKextLoadKextWithIdentifier(const char *identifier);
extern kmod_info_t g_kernel_kmod_info;

extern "C" void native_adreno_accelerator_static_init(void) __asm__("__GLOBAL__sub_I_NativeAdrenoAccelerator.cpp") __attribute__((weak));
extern "C" IOService *native_adreno_accelerator_allocate(void) __attribute__((weak));
extern "C" unsigned native_adreno_accelerator_instance_size(void) __attribute__((weak));

volatile uint32_t native_adreno_metal_publish_stage = 0;
volatile uint32_t native_adreno_metal_publish_registered = 0;
volatile int native_adreno_metal_publish_kext = -99;
volatile int native_adreno_metal_publish_status = 0;

/* Returns 0 when the accelerator is published, a kern_return_t otherwise, and 0 without doing
 * anything when -gpu-metal is absent. */
extern "C" int native_adreno_publish_metal(void)
{
    unsigned enabled = 0;

    if (!PE_parse_boot_argn("gpu-metal", &enabled, (int)sizeof(enabled)) || enabled != 1u) {
        return 0;
    }
    native_adreno_metal_publish_stage = 1;
    if (!native_adreno_accelerator_static_init || !native_adreno_accelerator_allocate ||
        !native_adreno_accelerator_instance_size) {
        native_adreno_metal_publish_status = kIOReturnUnsupported;
        return native_adreno_metal_publish_status;
    }
    /* On a prelinked iOS kernel the family is already inside the kernelcache and the load call
     * answers "already loaded" or "not a kext on disk"; the parent class is what decides, so the
     * load result is recorded and not required. */
    native_adreno_metal_publish_kext = OSKextLoadKextWithIdentifier("com.apple.iokit.IOGPUFamily");
    const OSSymbol *name = OSSymbol::withCString("IOAcceleratorES");
    const OSMetaClass *parent = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    OSSafeReleaseNULL(name);
    if (!parent || parent->getClassSize() != 136) {
        native_adreno_metal_publish_status = kIOReturnNotFound;
        return native_adreno_metal_publish_status;
    }
    native_adreno_metal_publish_stage = 2;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        native_adreno_metal_publish_status = kIOReturnNoResources;
        return native_adreno_metal_publish_status;
    }
    native_adreno_accelerator_static_init();
    native_adreno_metal_publish_status = OSMetaClass::postModLoad(handle);
    if (native_adreno_metal_publish_status) {
        return native_adreno_metal_publish_status;
    }
    if (native_adreno_accelerator_instance_size() != 136) {
        native_adreno_metal_publish_status = kIOReturnInvalid;
        return native_adreno_metal_publish_status;
    }
    native_adreno_metal_publish_stage = 3;
    IOService *accelerator = native_adreno_accelerator_allocate();
    if (!accelerator) {
        native_adreno_metal_publish_status = kIOReturnNoMemory;
        return native_adreno_metal_publish_status;
    }
    if (!accelerator->init()) {
        accelerator->release();
        native_adreno_metal_publish_status = kIOReturnError;
        return native_adreno_metal_publish_status;
    }
    /* The two keys the original discovery reads, plus the render server's name: the original
     * sandbox profiles name no class of this driver, so the open path grants that one process in
     * place of the sandbox verdict. */
    accelerator->setProperty("MetalPluginName", "NativeAdrenoMetal");
    accelerator->setProperty("NativeSandboxGrantProcess",
                             "backboardd,iconservicesagent,WidgetRenderer_Default,PosterBoard");
    accelerator->setProperty("MetalPluginClassName", "NativeAdrenoMetalDevice");
    native_adreno_metal_publish_stage = 4;
    if (!accelerator->attach(IOService::getPlatform())) {
        accelerator->release();
        native_adreno_metal_publish_status = kIOReturnNotAttached;
        return native_adreno_metal_publish_status;
    }
    accelerator->registerService();
    native_adreno_metal_publish_registered = 1;
    native_adreno_metal_publish_stage = 5;
    return 0;
}
