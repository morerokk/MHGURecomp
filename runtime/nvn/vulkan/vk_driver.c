// Loading a Vulkan driver the player imported (Android).
//
// The driver is chosen by `MHGU_VK_DRIVER` (a .so path in the app's private drivers folder), which MHGUActivity sets
// from the choice made in the Drivers screen, and only while the file's SHA-256 is the one approved there. Without a
// choice the system driver is used
// exactly as before, through SDL. With one, it is opened through libadrenotools (ns_dlopen.cpp: the system loader with
// the driver behind it, which a Mesa Turnip build needs) or, failing that, with a plain dlopen, and every Vulkan entry
// point is resolved from its `vkGetInstanceProcAddr` / `vk_icdGetInstanceProcAddr`. See docs/CUSTOM-DRIVERS.md.
//
// A driver that cannot be opened is logged and ignored: the game then starts on the system driver instead of not
// starting at all. One that opens but then fails is caught by the startup guard in driver_recovery.c: a marker written
// before the open and removed once the game has shown a frame, so that a start that died on the driver is recovered
// from (the system driver, the choice forgotten) instead of dying at every start with no menu to change it from.
#include "vk_driver.h"
#include "driver_recovery.h"
#include "ns_dlopen.h"
#include "../../rt.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __ANDROID__
#include <dlfcn.h>
#include <SDL3/SDL_system.h>  // (SDL_GetAndroidInternalStoragePath: where the app's own copies of drivers are)
#include <vulkan/vulkan_android.h>
#include "../../android_files.h"   // (android_home: the app's files folder, where the startup guard's marker lives)
#endif

static void *driver_handle;
static PFN_vkGetInstanceProcAddr driver_gipa;
static PFN_vkGetInstanceProcAddr system_gipa;
static VkInstance known_instance;
static char chosen[1024];
#ifdef __ANDROID__
static void *system_handle;
static bool armed;  // (this start wrote the guard's marker: driver_recovery.c)
#endif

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
    const char *home = android_home();
    // This is checked before the choice is read, either place it comes from: a start that armed the guard and then
    // ended before the game's first frame left the marker behind, and that was this driver failing at what comes after
    // the load (the instance, the device, its own initialisation, a lock-up). This start runs on the system driver, and
    // the choice goes: MHGUActivity saw the same marker before this and forgot its private choice (so it didn't set
    // MHGU_VK_DRIVER), and the old places a choice was kept, env.txt's line and vulkan_driver.txt, are cleared here.
    // env.txt keeps every other line. docs/CUSTOM-DRIVERS.md.
    char pending[1024] = "", cleared[256] = "";
    if (driver_recovery_interrupted(home, pending, sizeof pending)) {
        unsetenv("MHGU_VK_DRIVER");  // (this process's too: the settings' Android tab reads it for the row)
        bool clean = driver_recovery_forget_choice(home, cleared, sizeof cleared);
        LOG("[vk] the last start was on %s and never showed a frame: this one runs on the system driver\n",
            pending[0] ? pending : "a custom driver");
        if (cleared[0])
            LOG("[vk] the choice is forgotten (%s): a driver can be picked again in the settings' Android tab\n", cleared);
        if (!clean) LOG("[vk] the choice couldn't be forgotten: the next start tries again\n");
        return false;
    }
    // The choice is MHGUActivity's alone: it sets MHGU_VK_DRIVER to the app's private copy of a driver the player
    // imported or approved in the Drivers screen, and only while that copy's SHA-256 is still the one approved. env.txt
    // and vulkan_driver.txt are in the files folder, which other apps can write: neither decides it any more
    // (android_load_env leaves env.txt's MHGU_VK_DRIVER out). And only a file in the app's own drivers folder.
    // (Compared resolved, never as text: SDL gives the folder as /data/data/<package>, Java as /data/user/0/<package>,
    // and where the second is a link to the first a text compare turned every driver down: #601.)
    const char *path = getenv("MHGU_VK_DRIVER");
    if (path && *path) snprintf(chosen, sizeof chosen, "%s", path);
    if (!chosen[0]) return false;  // (the system driver: the guard is never armed for it)
    const char *internal = SDL_GetAndroidInternalStoragePath();
    char own[1100];
    snprintf(own, sizeof own, "%s/drivers", internal ? internal : "/nonexistent");
    if (!driver_path_inside(chosen, own)) {
        LOG("[vk] driver %s isn't in %s: not opened, the game starts on the system driver\n", chosen, own);
        chosen[0] = 0;
        return false;
    }
    // The guard goes down before the driver is opened, and stays until the game's first frame is on the screen
    // (vk_driver_presented): a driver that takes the process down while initialising leaves it there, so the next start
    // recovers rather than dying there again.
    // Without the marker there is no guard, so the chosen driver is not opened at all: the system driver is the safe
    // start, and the choice stays for the next one.
    armed = driver_recovery_arm(home, chosen);
    if (!armed) {
        LOG("[vk] couldn't write %s/%s: not opening %s, the game starts on the system driver\n", home,
            DRIVER_RECOVERY_MARKER, chosen);
        chosen[0] = 0;
        return false;
    }
    // (in a linker namespace that reaches the platform's libraries, where this build can; a plain dlopen otherwise)
    char nserr[512] = "";
    driver_handle = vk_ns_dlopen(chosen, nserr, sizeof nserr);
    if (!driver_handle) {
        if (nserr[0]) LOG("[vk] driver %s in its own namespace: %s (trying a plain dlopen)\n", chosen, nserr);
        driver_handle = dlopen(chosen, RTLD_NOW | RTLD_LOCAL);
    }
    if (!driver_handle) {
        LOG("[vk] driver %s: %s (using the system driver)\n", chosen, dlerror());
        goto system;
    }
    driver_gipa = load_gipa(driver_handle);
    if (!driver_gipa) {
        LOG("[vk] driver %s has no vkGetInstanceProcAddr or vk_icdGetInstanceProcAddr (using the system driver)\n", chosen);
        dlclose(driver_handle);
        driver_handle = NULL;
        goto system;
    }
    LOG("[vk] custom driver: %s\n", chosen);
    return true;
system:
    // (opened and turned down cleanly, so not a crash: the marker goes and the choice stays, for a driver that is fixed
    // later or another that is picked. Only a start that died on the driver keeps the marker.)
    chosen[0] = 0;
    if (armed) armed = false, driver_recovery_disarm(home);
    return false;
#else
    return false;
#endif
}

// The game's first frame is on the screen: the chosen driver got that far, so a later start has nothing to recover
// from. (From backend_present, device.c, with a game frame whose present succeeded; a system start never armed it.)
void vk_driver_presented(void) {
#ifdef __ANDROID__
    if (!armed) return;
    armed = false;
    driver_recovery_disarm(android_home());
#endif
}

void vk_driver_mods(bool applying) {
#ifdef __ANDROID__
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;  // (the loading screen's thread and the game's)
    static bool over, away;
    pthread_mutex_lock(&lock);
    if (applying && armed && !over && !away) {
        away = true;
        driver_recovery_disarm(android_home());
    } else if (!applying) {
        if (away && !driver_recovery_arm(android_home(), chosen)) armed = false;  // (no marker: none to take away either)
        over = true, away = false;
    }
    pthread_mutex_unlock(&lock);
#else
    (void)applying;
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
#ifdef __ANDROID__
    static const char *const ext[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
    *count = 2;
    return ext;
#else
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
