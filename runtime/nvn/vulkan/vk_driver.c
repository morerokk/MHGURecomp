// Loading a Vulkan driver the player put in the app's drivers/ folder (Android).
//
// The driver is chosen by `MHGU_VK_DRIVER` (a .so path, from env.txt: the Drivers screen writes it) or, if that is
// unset, by the first line of `vulkan_driver.txt` in the files folder. Without a choice the system driver is used
// exactly as before, through SDL. With one, it is opened through libadrenotools (ns_dlopen.cpp: the system loader with
// the driver behind it, which a Mesa Turnip build needs) or, failing that, with a plain dlopen, and every Vulkan entry
// point is resolved from its `vkGetInstanceProcAddr` / `vk_icdGetInstanceProcAddr`. See docs/CUSTOM-DRIVERS.md.
//
// A driver that cannot be opened is logged and ignored: the game then starts on the system driver instead of not
// starting at all.
#include "vk_driver.h"
#include "ns_dlopen.h"
#include "../../rt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __ANDROID__
#include <dlfcn.h>
#include <vulkan/vulkan_android.h>
#include "../../android_files.h"   // (android_home: the app's files folder, where the choice lives)
#endif

#define DRIVER_FILE "vulkan_driver.txt"

static void *driver_handle;
static void *system_handle;
static PFN_vkGetInstanceProcAddr driver_gipa;
static PFN_vkGetInstanceProcAddr system_gipa;
static VkInstance known_instance;
static char chosen[1024];

static PFN_vkGetInstanceProcAddr load_gipa(void *handle) {
#ifdef __ANDROID__
    PFN_vkGetInstanceProcAddr f = (PFN_vkGetInstanceProcAddr)dlsym(handle, "vkGetInstanceProcAddr");
    if (!f) f = (PFN_vkGetInstanceProcAddr)dlsym(handle, "vk_icdGetInstanceProcAddr");
    return f;
#else
    (void)handle;
    return NULL;
#endif
}

bool vk_driver_init(void) {
#ifdef __ANDROID__
    chosen[0] = 0;
    const char *path = getenv("MHGU_VK_DRIVER");
    if (path && *path) {
        snprintf(chosen, sizeof chosen, "%s", path);
    } else {
        char file[1200];
#ifdef __ANDROID__
        snprintf(file, sizeof file, "%s/%s", android_home(), DRIVER_FILE);
#else
        snprintf(file, sizeof file, "%s", DRIVER_FILE);
#endif
        FILE *f = fopen(file, "r");
        if (f) {
            if (fgets(chosen, sizeof chosen, f)) chosen[strcspn(chosen, "\r\n")] = 0;
            fclose(f);
        }
    }
    if (!chosen[0]) return false;
    // (in a linker namespace that reaches the platform's libraries, where this build can; a plain dlopen otherwise)
    char nserr[512] = "";
    driver_handle = vk_ns_dlopen(chosen, nserr, sizeof nserr);
    if (!driver_handle) {
        if (nserr[0]) LOG("[vk] driver %s in its own namespace: %s (trying a plain dlopen)\n", chosen, nserr);
        driver_handle = dlopen(chosen, RTLD_NOW | RTLD_LOCAL);
    }
    if (!driver_handle) {
        LOG("[vk] driver %s: %s (using the system driver)\n", chosen, dlerror());
        chosen[0] = 0;
        return false;
    }
    driver_gipa = load_gipa(driver_handle);
    if (!driver_gipa) {
        LOG("[vk] driver %s has no vkGetInstanceProcAddr or vk_icdGetInstanceProcAddr (using the system driver)\n", chosen);
        dlclose(driver_handle);
        driver_handle = NULL;
        chosen[0] = 0;
        return false;
    }
    LOG("[vk] custom driver: %s\n", chosen);
    return true;
#else
    return false;
#endif
}

bool vk_driver_custom(void) { return driver_handle != NULL; }

const char *vk_driver_name(void) { return vk_driver_custom() ? chosen : ""; }

PFN_vkGetInstanceProcAddr vk_driver_gipa(void) { return driver_gipa; }

PFN_vkGetInstanceProcAddr vk_driver_system_gipa(void) {
#ifdef __ANDROID__
    if (!system_gipa) {
        if (!system_handle) system_handle = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        if (system_handle) system_gipa = load_gipa(system_handle);
    }
#endif
    return system_gipa;
}

void vk_driver_set_instance(VkInstance instance) { known_instance = instance; }

VkInstance vk_driver_instance(void) { return known_instance; }

const char *const *vk_driver_instance_extensions(uint32_t *count) {
    static const char *const ext[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
#ifdef __ANDROID__
    *count = 2;
    return ext;
#else
    (void)ext;
    *count = 0;
    return NULL;
#endif
}

bool vk_driver_create_surface(VkInstance instance, void *window, VkSurfaceKHR *surface) {
#ifdef __ANDROID__
    PFN_vkCreateAndroidSurfaceKHR create =
        (PFN_vkCreateAndroidSurfaceKHR)vk_driver_gipa()(instance, "vkCreateAndroidSurfaceKHR");
    if (!create) {
        LOG("[vk] driver %s lacks VK_KHR_android_surface\n", vk_driver_name());
        return false;
    }
    VkAndroidSurfaceCreateInfoKHR ci = {.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
                                        .window = (struct ANativeWindow *)window};
    return create(instance, &ci, NULL, surface) == VK_SUCCESS;
#else
    (void)instance, (void)window, (void)surface;
    return false;
#endif
}

void vk_driver_destroy_surface(VkInstance instance, VkSurfaceKHR surface) {
#ifdef __ANDROID__
    PFN_vkDestroySurfaceKHR destroy = (PFN_vkDestroySurfaceKHR)vk_driver_gipa()(instance, "vkDestroySurfaceKHR");
    if (destroy) destroy(instance, surface, NULL);
#else
    (void)instance, (void)surface;
#endif
}
