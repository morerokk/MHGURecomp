// Vulkan instance, device, swapchain and presentation (on the game window from runtime/ui.c).
//   MHGU_VK_VALIDATION=1   Khronos validation layer (MSYS2 package vulkan-validation-layers)
//   MHGU_GPU=<index>       which Vulkan device (default: the first discrete GPU)
//   MHGU_VSYNC=0|1         0: no vsync (tearing possible, lowest latency), 1: classic vsync (FIFO). Default: the
//                          settings' VSync - On (Low latency): mailbox (no tearing; the game paces itself), FIFO where
//                          there is none (the R9's driver), Smooth: FIFO, Off: immediate (mailbox where there is none,
//                          as in gamescope). MHGU_VK_PRESENT=fifo|mailbox|immediate picks the present mode directly.
//   MHGU_SHOT_AT=<frame>[,<frame>...]   save the window image at those presented frames as shots/frame_N.png
//   MHGU_FPS=1             frames per second in the log every 2 s
//   MHGU_NO_BC=1           act as if the GPU had no BC textures, as phone GPUs (they are decoded on the CPU then)
//   MHGU_VK11=1            take the path for Vulkan 1.1 devices on any device (g_vk.api11), to test it on a PC
//   MHGU_VK_NO_POLL=1|0    no driver completion checks (fences waited for by a thread: on by itself for Turnip on Android)
//   MHGU_NO_LOADING_SCREEN=1   no loading indicator before the game's first frame (a black window, as before)
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../config.h"
#include "../../engine_module.h"
#include "../../overlay.h"
#include "../../romfs.h"
#include "../../settings_locale.h"
#include "framegen.h"
#include "fsr.h"
#include "hdr.h"
#include "vk.h"
#include "vk_driver.h"
#ifdef __ANDROID__
#include <android/native_window.h>
#include <vulkan/vulkan_android.h>
#endif
#ifdef MHGU_DUAL_SCREEN
#include "bottom_hud.h"
#include "second_display.h"
#endif

VkG g_vk;
static VkDebugUtilsMessengerEXT messenger;
// Windows: the swapchain says it never wants exclusive full screen (VK_EXT_full_screen_exclusive). Otherwise NVIDIA's
// driver takes a borderless window covering the screen into exclusive mode, and alt-tab or F11 then blacks out the
// monitor until its "Vulkan/OpenGL present method" is set to "Prefer layered on DXGI Swapchain" (issue #100).
// VkSurfaceFullScreenExclusiveInfoEXT and its enum live in vulkan_win32.h, which needs windows.h: the same layout here.
typedef struct {
    VkStructureType sType;
    void *pNext;
    int32_t fullScreenExclusive;  // VkFullScreenExclusiveEXT
} FullScreenExclusiveInfo;
enum { FULL_SCREEN_EXCLUSIVE_DISALLOWED = 2 };  // VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT
static bool surface_caps2, no_exclusive;  // VK_KHR_get_surface_capabilities2 (instance), VK_EXT_full_screen_exclusive
// HDR ([HDR] HDR, hdr.c): VK_EXT_swapchain_colorspace (instance; without it no surface lists HDR formats) and
// VK_EXT_hdr_metadata (device; the display is told the peak brightness)
static bool colorspace_ext;
static PFN_vkSetHdrMetadataEXT set_hdr_metadata;

static pthread_mutex_t g_vk_mutex = PTHREAD_MUTEX_INITIALIZER;
static __thread bool vk_held;     // this thread holds it: exit() may run inside a submission, from the guest's own code
static volatile bool exiting;     // exit() has begun: the driver's own teardown may be one step away
static pthread_t vk_exit_thread;  // the thread running exit(): it may still enter here (the atexit handler drains)

bool vk_exiting(void) { return exiting; }

void vk_lock(void) {
    pthread_mutex_lock(&g_vk_mutex);
    if (exiting && pthread_self() != vk_exit_thread) {  // a late guest thread: park it away from the driver
        pthread_mutex_unlock(&g_vk_mutex);
        for (;;) sleep(3600);  // (not pause(): mingw-w64 has no pause, sleep is in both unistd.h)
    }
    vk_held = true;
}

void vk_unlock(void) {
    vk_held = false;
    pthread_mutex_unlock(&g_vk_mutex);
}

// The queue's own lock: FG's pacer thread presents on it without the Vulkan lock (framegen.c)
static pthread_mutex_t g_queue_mutex = PTHREAD_MUTEX_INITIALIZER;
void vk_queue_lock(void) { pthread_mutex_lock(&g_queue_mutex); }
void vk_queue_unlock(void) { pthread_mutex_unlock(&g_queue_mutex); }

// ================================================================== instance / device
static VKAPI_ATTR VkBool32 VKAPI_CALL debug_cb(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type,
                                               const VkDebugUtilsMessengerCallbackDataEXT *d, void *user) {
    (void)type, (void)user;
    static int n;
    if (sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT && n++ < 500) LOG("[vk] %s\n", d->pMessage);
    return VK_FALSE;
}

// Overwolf's implicit Vulkan layers hook vkCreateDevice and crash the process on startup, so switch them off for
// this process (the loader reads these when the instance is created). MHGU_KEEP_VK_OVERLAYS=1 leaves them alone.
static void disable_overwolf_layers(void) {
    if (getenv("MHGU_KEEP_VK_OVERLAYS")) return;
    static const char *const vars[] = {"DISABLE_VULKAN_OW_OVERLAY_LAYER", "DISABLE_VULKAN_OW_OBS_CAPTURE"};
    for (size_t i = 0; i < sizeof vars / sizeof *vars; i++)
        if (!getenv(vars[i])) SDL_setenv_unsafe(vars[i], "1", 0);
}

#if defined(__linux__) && !defined(__ANDROID__)
// A Steam Deck (LCD "Jupiter", OLED "Galileo"), from the machine's DMI identity.
static bool steam_deck(void) {
    char vendor[64] = "", product[64] = "";
    FILE *f = fopen("/sys/class/dmi/id/board_vendor", "r");
    if (f) { if (!fgets(vendor, sizeof vendor, f)) vendor[0] = 0; fclose(f); }
    f = fopen("/sys/class/dmi/id/product_name", "r");
    if (f) { if (!fgets(product, sizeof product, f)) product[0] = 0; fclose(f); }
    vendor[strcspn(vendor, "\r\n")] = product[strcspn(product, "\r\n")] = 0;
    return !strcmp(vendor, "Valve") && (!strcmp(product, "Jupiter") || !strcmp(product, "Galileo"));
}

// [Graphics] SteamDeckFixes (Auto by default: on on a Steam Deck; MHGU_DECK_FIXES=0|1|2): RADV's NGG culling off
// (RADV_DEBUG=nonggc, read when the instance is created). On the Deck's GPU (Van Gogh) it drops triangles of indexed
// triangle strips with primitive restart now and then: a triangle in the Ruined Pinnacle sky, a dark patch on a rock in
// Desert area 7 (a player's RenderDoc replays: the same captured frame came out clean with culling bypassed, not with
// hierarchical depth off). MHGU's meshes are light, so the culling saves little. Other drivers ignore the variable;
// whatever the player put in RADV_DEBUG stays. A restart.
static void deck_fixes(void) {
    bool deck = steam_deck();
    int mode = g_config.deck_fixes;
    if (!(mode == 1 || (mode == 2 && deck))) {
        LOG("[vk] Steam Deck fixes: off (%s%s)\n", mode == 2 ? "Auto, " : "", deck ? "a Steam Deck" : "not a Steam Deck");
        return;
    }
    const char *old = getenv("RADV_DEBUG");
    if (old && strstr(old, "nonggc")) {
        LOG("[vk] Steam Deck fixes: on (RADV_DEBUG=%s already)\n", old);
        return;
    }
    char v[512];
    snprintf(v, sizeof v, "%s%snonggc", old && *old ? old : "", old && *old ? "," : "");
    SDL_setenv_unsafe("RADV_DEBUG", v, 1);
    LOG("[vk] Steam Deck fixes: on (%s%s): RADV_DEBUG=%s, RADV's NGG culling off\n", mode == 2 ? "Auto, " : "",
        deck ? "a Steam Deck" : "not a Steam Deck", v);
}
#endif

static void create_instance(void) {
    disable_overwolf_layers();
#if defined(__linux__) && !defined(__ANDROID__)
    deck_fixes();
#endif
#ifdef VK_NO_PROTOTYPES
    vk_globals_resolve();
#endif
    const char *ext[16];
    uint32_t n_ext = 0;
    if (vk_driver_custom()) {  // (SDL's Vulkan is the system loader's; a chosen driver has to be asked itself)
        uint32_t n = 0;
        const char *const *own = vk_driver_instance_extensions(&n);
        for (uint32_t i = 0; i < n && n_ext < 13; i++) ext[n_ext++] = own[i];
    } else {
        Uint32 n_sdl = 0;
        const char *const *sdl_ext = SDL_Vulkan_GetInstanceExtensions(&n_sdl);
        if (!sdl_ext) FATAL("SDL_Vulkan_GetInstanceExtensions: %s (is the window a Vulkan window?)\n", SDL_GetError());
        for (Uint32 i = 0; i < n_sdl && n_ext < 13; i++) ext[n_ext++] = sdl_ext[i];
    }
    uint32_t ni = 0;  // VK_EXT_full_screen_exclusive (create_device) needs this one
    vkEnumerateInstanceExtensionProperties(NULL, &ni, NULL);
    VkExtensionProperties *ip = calloc(ni ? ni : 1, sizeof *ip);
    vkEnumerateInstanceExtensionProperties(NULL, &ni, ip);
    for (uint32_t i = 0; i < ni; i++) {
        if (!strcmp(ip[i].extensionName, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME)) surface_caps2 = true;
        else if (!strcmp(ip[i].extensionName, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME)) colorspace_ext = true;
    }
    free(ip);
    if (surface_caps2) ext[n_ext++] = VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME;
    if (colorspace_ext) ext[n_ext++] = VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME;  // (HDR window images)
    bool validate = getenv("MHGU_VK_VALIDATION") != NULL;
    if (validate) ext[n_ext++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    const char *layers[] = {"VK_LAYER_KHRONOS_validation"};
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "MHGURecomp",
                             .pEngineName = "MHGURecomp",
                             .apiVersion = VK_API_VERSION_1_2};
    VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
                               .enabledExtensionCount = n_ext, .ppEnabledExtensionNames = ext,
                               .enabledLayerCount = validate ? 1 : 0, .ppEnabledLayerNames = layers};
    VkResult r = vkCreateInstance(&ci, NULL, &g_vk.inst);
    if (r != VK_SUCCESS && validate) {
        LOG("[vk] validation layer unavailable (%d); continuing without\n", r);
        ci.enabledLayerCount = 0;
        ci.enabledExtensionCount--;
        validate = false;
        r = vkCreateInstance(&ci, NULL, &g_vk.inst);
    }
    if (r != VK_SUCCESS) {
        rt_blame(EXIT_CANT_START);
        FATAL("vkCreateInstance: %d (is a Vulkan 1.1 driver installed?)\n", r);
    }
#ifdef VK_NO_PROTOTYPES
    vk_globals_resolve_instance(g_vk.inst);
#endif
    if (validate) {
        PFN_vkCreateDebugUtilsMessengerEXT f =
            (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(g_vk.inst, "vkCreateDebugUtilsMessengerEXT");
        VkDebugUtilsMessengerCreateInfoEXT mi = {
            .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
            .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT,
            .pfnUserCallback = debug_cb};
        if (f) f(g_vk.inst, &mi, NULL, &messenger);
    }
}

static bool has_ext(VkExtensionProperties *e, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, name)) return true;
    return false;
}

// Discrete GPU first (MHGU_GPU=<index> picks one), every Vulkan 1.2 device before any 1.1 one, a GPU's own
// driver before Windows' D3D12 one; needs a queue that can
// draw, compute and present.
// The device can't run the game: the player sees why, not "the details are in log.txt" (which a phone can't easily open)
static void no_vulkan(const char *why) {
    LOG("[vk] %s (Vulkan 1.1 required)\n", why);
    plat_error_box("This device's GPU driver does not support Vulkan 1.1, which the game needs. A system or GPU driver "
                   "update may help.");
    rt_exit(EXIT_CANT_START);
}

static void pick_device(void) {
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(g_vk.inst, &n, NULL);
    if (!n) {
        rt_blame(EXIT_CANT_START);
        FATAL("no Vulkan device\n");
    }
    VkPhysicalDevice *pd = calloc(n, sizeof *pd);
    vkEnumeratePhysicalDevices(g_vk.inst, &n, pd);
    int want = getenv("MHGU_GPU") ? atoi(getenv("MHGU_GPU")) : -1, best = -1, best_score = -100;
    for (uint32_t i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd[i], &p);
        LOG("[vk] gpu %u: %s (api %u.%u.%u)\n", i, p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion),
            VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion));
        if (p.apiVersion < VK_API_VERSION_1_1) continue;
        int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        if (p.apiVersion < VK_API_VERSION_1_2) score -= 3;
        // Windows' "OpenCL, OpenGL, and Vulkan Compatibility Pack" (Mesa's Dozen) lists each GPU a second time, as
        // "Microsoft Direct3D12 (...)": Vulkan run over D3D12, and listed first. It crashes inside D3D12Core.dll when
        // a quest loads, so the GPU's own driver goes first whenever there is one.
        if (!strncmp(p.deviceName, "Microsoft Direct3D12", 20)) score -= 4;
        if ((int)i == want) score = 100;
        if (score > best_score) { best_score = score; best = (int)i; }
    }
    if (best < 0) no_vulkan("no Vulkan 1.1 device");
    g_vk.phys = pd[best];
    free(pd);
    vkGetPhysicalDeviceProperties(g_vk.phys, &g_vk.props);
    g_vk.api11 = g_vk.props.apiVersion < VK_API_VERSION_1_2 || (getenv("MHGU_VK11") && atoi(getenv("MHGU_VK11")));
    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &nq, NULL);
    VkQueueFamilyProperties *qp = calloc(nq, sizeof *qp);
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &nq, qp);
    g_vk.qfam = UINT32_MAX;
    for (uint32_t i = 0; i < nq; i++) {
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(g_vk.phys, i, g_vk.surface, &present);
        if ((qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && present) { g_vk.qfam = i; break; }
    }
    free(qp);
    if (g_vk.qfam == UINT32_MAX) FATAL("no graphics+present queue\n");
    LOG("[vk] using %s, driver %#x\n", g_vk.props.deviceName, g_vk.props.driverVersion);
}

// [Graphics] CompatibilityMode (off by default; MHGU_COMPAT=0|1): for drivers that lose the device on what other GPUs
// run fine (issues #502, #535, #541: Intel UHD), optional features that have a fallback of their own are left off, and
// the stricter out-of-bounds rules are taken where the GPU has them:
//   - native ASTC textures: decoded on the CPU (textures.c), as on GPUs without ASTC
//   - VK_EXT_custom_border_color: the nearest standard border colour (textures.c vk_sampler)
//   - timeline semaphores: a fence per submission (exec.c), the Vulkan 1.1 devices' way
//   - VK_EXT_robustness2 (robustBufferAccess2, robustImageAccess2), where offered: reads past a buffer's or an image's
//     end give zeros, writes there are dropped
//   - 64-bit integers in shaders: the translator does carries, funnel shifts and global memory addresses in 32-bit
//     words (maxwell_no_int64; issue #535's GPU has no shaderInt64), and shaderInt64 is not enabled. These programs
//     have cache keys of their own (exec.c prog_content_key): the ones translated with it off stay for later.
//     A GPU without shaderInt64 gets this part with the mode off too (create_device)
// Each part has a variable of its own that wins over the setting (1 on, 0 off), to find which one a driver needs:
// MHGU_VK_NO_ASTC, MHGU_VK_NO_CUSTOM_BORDER, MHGU_VK_FENCES, MHGU_VK_ROBUST2, MHGU_VK_NO_INT64. Device creation only:
// a restart. The mode also turns on the step markers (gpusteps.c, MHGU_GPU_STEPS): no workaround, the log then says
// where the GPU was when the device was lost.
static bool vk_compat(const char *env) {
    const char *e = getenv(env);
    return e && *e ? atoi(e) != 0 : g_config.compat_mode != 0;
}

static void create_device(void) {
    uint32_t ne = 0;
    vkEnumerateDeviceExtensionProperties(g_vk.phys, NULL, &ne, NULL);
    VkExtensionProperties *ep = calloc(ne, sizeof *ep);
    vkEnumerateDeviceExtensionProperties(g_vk.phys, NULL, &ne, ep);
    const char *ext[16];
    uint32_t n_ext = 0;
    ext[n_ext++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    bool no_astc = vk_compat("MHGU_VK_NO_ASTC"), no_border = vk_compat("MHGU_VK_NO_CUSTOM_BORDER");
    bool fences = vk_compat("MHGU_VK_FENCES"), robust2 = false;
#ifdef VK_EXT_robustness2
    robust2 = vk_compat("MHGU_VK_ROBUST2") && has_ext(ep, ne, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
    VkPhysicalDeviceRobustness2FeaturesEXT r2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
    if (robust2) {
        VkPhysicalDeviceFeatures2 q = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &r2};
        vkGetPhysicalDeviceFeatures2(g_vk.phys, &q);
        r2.nullDescriptor = VK_FALSE;  // (what the backend never needs: only the two out-of-bounds rules)
        robust2 = r2.robustBufferAccess2 || r2.robustImageAccess2;
    }
    if (robust2) ext[n_ext++] = VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;
#endif
    g_vk.custom_border = has_ext(ep, ne, VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME) && !no_border;
    if (g_vk.custom_border) ext[n_ext++] = VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME;
    g_vk.divisor = has_ext(ep, ne, VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME);
    if (g_vk.divisor) ext[n_ext++] = VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME;
    g_vk.stencil_export = has_ext(ep, ne, VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME);  // (MSAA stencil resolve)
    if (g_vk.stencil_export) ext[n_ext++] = VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME;
    no_exclusive = surface_caps2 && has_ext(ep, ne, "VK_EXT_full_screen_exclusive") && !getenv("MHGU_VK_EXCLUSIVE");
    if (no_exclusive) ext[n_ext++] = "VK_EXT_full_screen_exclusive";
    // (only where DEPTH24_STENCIL8 is made as D32S8: textures.c; MHGU_VK_NO_BIAS_CONTROL=1 leaves it off)
#ifdef VK_EXT_depth_bias_control
    bool bias_ctl = vk_depth24_stencil8() == VK_FORMAT_D32_SFLOAT_S8_UINT &&
                    has_ext(ep, ne, VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME) && !getenv("MHGU_VK_NO_BIAS_CONTROL");
    if (bias_ctl) {
        VkPhysicalDeviceDepthBiasControlFeaturesEXT bc = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_BIAS_CONTROL_FEATURES_EXT};
        VkPhysicalDeviceFeatures2 q = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &bc};
        vkGetPhysicalDeviceFeatures2(g_vk.phys, &q);
        bias_ctl = bc.depthBiasControl && bc.leastRepresentableValueForceUnormRepresentation;
    }
    if (bias_ctl) ext[n_ext++] = VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME;
#endif
    bool hdr_meta = has_ext(ep, ne, VK_EXT_HDR_METADATA_EXTENSION_NAME);  // (HDR: hdr.c)
    if (hdr_meta) ext[n_ext++] = VK_EXT_HDR_METADATA_EXTENSION_NAME;
    if (g_vk.api11) {  // (Vulkan 1.2 has it as the feature samplerMirrorClampToEdge)
        g_vk.no_mirror_clamp = !has_ext(ep, ne, VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME);
        if (!g_vk.no_mirror_clamp) ext[n_ext++] = VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME;
    }
    free(ep);

    // optional features: whatever the GPU has of what the backend can use
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT div_have = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT};
    VkPhysicalDeviceCustomBorderColorFeaturesEXT cbc_have = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT,
                                                             .pNext = g_vk.divisor ? &div_have : NULL};
    VkPhysicalDeviceVulkan12Features f12_have = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                                 .pNext = g_vk.custom_border ? (void *)&cbc_have : g_vk.divisor ? (void *)&div_have : NULL};
    VkPhysicalDeviceVulkan11Features f11_have = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &f12_have};
    // (a Vulkan 1.1 device doesn't know the Vulkan11 / Vulkan12 structures: f12_have stays all off there)
    VkPhysicalDevice16BitStorageFeatures s16_have = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES,
                                                     .pNext = f12_have.pNext};
    VkPhysicalDeviceFeatures2 have = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                      .pNext = g_vk.api11 ? (void *)&s16_have : (void *)&f11_have};
    vkGetPhysicalDeviceFeatures2(g_vk.phys, &have);
    // No shaderInt64 (Intel Gen11, issue #535): a shader with 64-bit integers isn't valid there, so the translator does
    // without them whatever the setting (MHGU_VK_NO_INT64=0 still wins). MHGU_VK_FAKE_NO_INT64=1: as on such a GPU.
    if (getenv("MHGU_VK_FAKE_NO_INT64") && atoi(getenv("MHGU_VK_FAKE_NO_INT64"))) have.features.shaderInt64 = VK_FALSE;
    const char *int64_env = getenv("MHGU_VK_NO_INT64");
    bool int64_missing = !have.features.shaderInt64 && !(int64_env && *int64_env);
    maxwell_no_int64 = vk_compat("MHGU_VK_NO_INT64") || int64_missing;
    g_vk.fences = !f12_have.timelineSemaphore || fences;
    // Turnip (Mesa's Adreno driver) on Android's KGSL: a completion check can wait for the GPU there, so none are made
    // (exec.c "No status polls", issue #444). MHGU_VK_NO_POLL=1 / 0 turns that on / off on any device.
#ifdef __ANDROID__
    if (!g_vk.api11) {
        VkPhysicalDeviceDriverProperties dp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &dp};
        vkGetPhysicalDeviceProperties2(g_vk.phys, &p2);
        g_vk.no_poll = dp.driverID == VK_DRIVER_ID_MESA_TURNIP;
    }
#endif
    if (getenv("MHGU_VK_NO_POLL")) g_vk.no_poll = atoi(getenv("MHGU_VK_NO_POLL")) != 0;
    // RADV (Mesa's AMD driver: the Steam Deck): the draws of a depth-only pass (shadow cascades, depth pre-pass) overlap
    // where the polygon offset changes between them, and a shadow cascade at a time came out wrong: terrain and its
    // decals flickering black (Deserted Island area 6, exec.c draw). MHGU_VK_BIAS_SYNC=1 / 0 turns it on / off anywhere.
    if (!g_vk.api11) {
        VkPhysicalDeviceDriverProperties dp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &dp};
        vkGetPhysicalDeviceProperties2(g_vk.phys, &p2);
        g_vk.bias_sync = dp.driverID == VK_DRIVER_ID_MESA_RADV;
    }
    if (getenv("MHGU_VK_BIAS_SYNC")) g_vk.bias_sync = atoi(getenv("MHGU_VK_BIAS_SYNC")) != 0;
    if (g_vk.bias_sync) LOG("[vk] depth-only passes: a barrier where the program or polygon offset changes (RADV)\n");
    if (g_vk.no_poll) {
        g_vk.fences = true;
        LOG("[vk] no completion checks: a fence per submission, waited for by a thread of its own\n");
    }
    g_vk.divisor = g_vk.divisor && div_have.vertexAttributeInstanceRateDivisor;
    g_vk.custom_border = g_vk.custom_border && cbc_have.customBorderColors && cbc_have.customBorderColorWithoutFormat;

    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT div = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT, .vertexAttributeInstanceRateDivisor = VK_TRUE};
    VkPhysicalDeviceCustomBorderColorFeaturesEXT cbc = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT, .customBorderColors = VK_TRUE,
        .customBorderColorWithoutFormat = VK_TRUE, .pNext = g_vk.divisor ? &div : NULL};
    VkPhysicalDeviceVulkan12Features f12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                            .timelineSemaphore = f12_have.timelineSemaphore, .shaderInt8 = f12_have.shaderInt8,
                                            .samplerMirrorClampToEdge = f12_have.samplerMirrorClampToEdge,
                                            .uniformAndStorageBuffer8BitAccess = f12_have.uniformAndStorageBuffer8BitAccess,
                                            .storageBuffer8BitAccess = f12_have.storageBuffer8BitAccess,
                                            .scalarBlockLayout = f12_have.scalarBlockLayout,
                                            .pNext = g_vk.custom_border ? (void *)&cbc : g_vk.divisor ? (void *)&div : NULL};
    VkPhysicalDeviceVulkan11Features f11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
                                            .storageBuffer16BitAccess = f11_have.storageBuffer16BitAccess, .pNext = &f12};
    VkPhysicalDevice16BitStorageFeatures s16 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES,
                                                .storageBuffer16BitAccess = s16_have.storageBuffer16BitAccess, .pNext = f12.pNext};
    VkPhysicalDeviceFeatures2 f = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                   .pNext = g_vk.api11 ? (void *)&s16 : (void *)&f11};
    VkPhysicalDeviceFeatures *b = &f.features, *h = &have.features;
    b->independentBlend = h->independentBlend;
    b->dualSrcBlend = h->dualSrcBlend;
    b->logicOp = h->logicOp;
    b->fillModeNonSolid = h->fillModeNonSolid;
    b->samplerAnisotropy = h->samplerAnisotropy;
    g_vk.max_aniso = h->samplerAnisotropy ? fmaxf(1, g_vk.props.limits.maxSamplerAnisotropy) : 1;
    b->textureCompressionBC = g_vk.bc = h->textureCompressionBC && !(getenv("MHGU_NO_BC") && atoi(getenv("MHGU_NO_BC")));
    b->textureCompressionASTC_LDR = g_vk.astc = h->textureCompressionASTC_LDR && !no_astc;
    b->shaderInt64 = h->shaderInt64;
    b->depthBiasClamp = h->depthBiasClamp;
    b->depthClamp = h->depthClamp;
    g_vk.depth_clamp = h->depthClamp;
    b->largePoints = h->largePoints;
    b->wideLines = h->wideLines;
    b->imageCubeArray = h->imageCubeArray;
    b->sampleRateShading = g_vk.sample_shading = h->sampleRateShading;
    b->fragmentStoresAndAtomics = h->fragmentStoresAndAtomics;
    b->vertexPipelineStoresAndAtomics = h->vertexPipelineStoresAndAtomics;
    b->robustBufferAccess = h->robustBufferAccess;  // guest shaders index cbufs freely: keep OOB reads harmless
    b->shaderClipDistance = h->shaderClipDistance;
    b->multiViewport = h->multiViewport;
    if (g_config.fsr && !g_vk.api11) {  // FSR: its shaders write images declared without a format, and have 16-bit float variants
        b->shaderStorageImageWriteWithoutFormat = g_vk.fsr_storage_wo_format = h->shaderStorageImageWriteWithoutFormat;
        b->shaderStorageImageReadWithoutFormat = h->shaderStorageImageReadWithoutFormat;
        // (both, or neither; MHGU_FSR_FP16=0: neither, FSR's 32-bit float shaders, for A/B tests)
        bool fp16_off = getenv("MHGU_FSR_FP16") && !atoi(getenv("MHGU_FSR_FP16"));
        f12.shaderFloat16 = b->shaderInt16 = g_vk.fsr_fp16 = f12_have.shaderFloat16 && h->shaderInt16 && !fp16_off;
        if (g_config.framegen) {  // FG (framegen.c): its shaders also use subgroup operations and more storage formats
            VkPhysicalDeviceSubgroupProperties sg = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
            VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &sg};
            vkGetPhysicalDeviceProperties2(g_vk.phys, &p2);
            VkSubgroupFeatureFlags need = VK_SUBGROUP_FEATURE_QUAD_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT;
            b->shaderStorageImageExtendedFormats = h->shaderStorageImageExtendedFormats;
            g_vk.fg_features = (sg.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) && (sg.supportedOperations & need) == need &&
                               h->shaderStorageImageExtendedFormats && h->shaderStorageImageReadWithoutFormat &&
                               h->shaderStorageImageWriteWithoutFormat;
        }
    }
    if (!h->shaderInt64)
        LOG(maxwell_no_int64 ? "[vk] no shaderInt64: shaders in 32-bit integers\n"
                             : "[vk] warning: no shaderInt64 (64-bit address math in shaders)\n");
#ifdef VK_EXT_depth_bias_control
    VkPhysicalDeviceDepthBiasControlFeaturesEXT bias = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_BIAS_CONTROL_FEATURES_EXT, .depthBiasControl = VK_TRUE,
        .leastRepresentableValueForceUnormRepresentation = VK_TRUE, .pNext = f.pNext};
    if (bias_ctl) f.pNext = &bias;
#endif
#ifdef VK_EXT_robustness2
    if (robust2) {
        r2.robustBufferAccess2 = r2.robustBufferAccess2 && b->robustBufferAccess;  // (it needs robustBufferAccess on)
        r2.pNext = f.pNext;
        f.pNext = &r2;
    }
#endif
    if (maxwell_no_int64) b->shaderInt64 = VK_FALSE;  // (the shaders have no 64-bit integers)
    if (no_astc || no_border || fences || robust2 || (maxwell_no_int64 && !int64_missing) || g_config.compat_mode) {
        bool rb2 = false, ri2 = false;
#ifdef VK_EXT_robustness2
        rb2 = robust2 && r2.robustBufferAccess2, ri2 = robust2 && r2.robustImageAccess2;
#endif
        LOG("[vk] compatibility mode: native ASTC %s, custom border colours %s, %s, robustness2 %s, %s\n",
            no_astc ? "off" : "as the GPU offers", no_border ? "off" : "as the GPU offers",
            fences ? "fences for submissions" : "timeline semaphores as the GPU offers",
            rb2 && ri2 ? "buffers and images" : rb2 ? "buffers" : ri2 ? "images" : "not used",
            maxwell_no_int64 ? "shaders in 32-bit integers" : "64-bit integers in shaders as the GPU offers");
    }
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = g_vk.qfam,
                                  .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f, .queueCreateInfoCount = 1,
                             .pQueueCreateInfos = &qi, .enabledExtensionCount = n_ext, .ppEnabledExtensionNames = ext};
    VK_CHECK(vkCreateDevice(g_vk.phys, &di, NULL, &g_vk.dev));
#ifdef VK_NO_PROTOTYPES
    vk_globals_resolve_device(g_vk.dev);
#endif
#ifdef VK_EXT_depth_bias_control
    if (bias_ctl) g_vk.set_depth_bias2 = (PFN_vkCmdSetDepthBias2EXT)vkGetDeviceProcAddr(g_vk.dev, "vkCmdSetDepthBias2EXT");
#endif
    if (hdr_meta) set_hdr_metadata = (PFN_vkSetHdrMetadataEXT)vkGetDeviceProcAddr(g_vk.dev, "vkSetHdrMetadataEXT");
    LOG("[vk] polygon offsets on the D32S8 made for D24S8: %s\n",
        vk_depth24_stencil8() != VK_FORMAT_D32_SFLOAT_S8_UINT ? "not needed (D24S8)"
        : g_vk.set_depth_bias2                               ? "in D24 steps (VK_EXT_depth_bias_control)"
                                                             : "as given (no VK_EXT_depth_bias_control)");
    if (!g_vk.fences) {
        g_vk.get_semaphore_counter = (PFN_vkGetSemaphoreCounterValue)vkGetDeviceProcAddr(g_vk.dev, "vkGetSemaphoreCounterValue");
        g_vk.wait_semaphores = (PFN_vkWaitSemaphores)vkGetDeviceProcAddr(g_vk.dev, "vkWaitSemaphores");
        g_vk.fences = !g_vk.get_semaphore_counter || !g_vk.wait_semaphores;
    }
    if (g_vk.api11 || g_vk.fences)
        LOG("[vk] Vulkan 1.1 path: api11 %d, fences %d, no mirror clamp %d\n", g_vk.api11, g_vk.fences, g_vk.no_mirror_clamp);
    vkGetDeviceQueue(g_vk.dev, g_vk.qfam, 0, &g_vk.queue);
    LOG("[vk] features: divisor %d, custom border %d, BC %d, ASTC %d, exclusive full screen off %d\n", g_vk.divisor,
        g_vk.custom_border, g_vk.bc, g_vk.astc, no_exclusive);

    // MSAA (settings): as many samples as asked for that colour and depth attachments both support and shaders can
    // read from depth (its resolve is a shader: exec.c vk_ms_resolve)
    const VkPhysicalDeviceLimits *lim = &g_vk.props.limits;
    VkSampleCountFlags counts = lim->framebufferColorSampleCounts & lim->framebufferDepthSampleCounts &
                                lim->framebufferStencilSampleCounts & lim->sampledImageDepthSampleCounts;
    if (g_vk.stencil_export) counts &= lim->sampledImageStencilSampleCounts;
    g_vk.msaa = 1;
    g_vk.msaa_counts = counts & (VK_SAMPLE_COUNT_2_BIT | VK_SAMPLE_COUNT_4_BIT | VK_SAMPLE_COUNT_8_BIT);
    for (uint32_t s = (uint32_t)g_config.msaa; s > 1 && g_vk.msaa == 1; s >>= 1)
        if (g_vk.msaa_counts & s) g_vk.msaa = s;
    if (g_vk.msaa != (uint32_t)g_config.msaa) LOG("[vk] MSAA %dx not supported: %ux\n", g_config.msaa, g_vk.msaa);

    VmaAllocatorCreateInfo ai = {.physicalDevice = g_vk.phys, .device = g_vk.dev, .instance = g_vk.inst,
                                 .vulkanApiVersion = g_vk.api11 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_2};
    VK_CHECK(vmaCreateAllocator(&ai, &g_vk.vma));
    vk_steps_init(vk_compat("MHGU_GPU_STEPS"));

    VkSemaphoreTypeCreateInfo st = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                    .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE, .initialValue = 0};
    VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &st};
    if (!g_vk.fences) VK_CHECK(vkCreateSemaphore(g_vk.dev, &si, NULL, &g_vk.timeline));
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                  .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = g_vk.qfam};
    VK_CHECK(vkCreateCommandPool(g_vk.dev, &pi, NULL, &g_vk.pool));

    // pipeline cache: cache/vk_pipelines.bin (written at exit)
    size_t sz = 0;
    void *data = NULL;
    FILE *fp = fopen("cache/vk_pipelines.bin", "rb");
    if (fp) {
        fseek(fp, 0, SEEK_END);
        sz = (size_t)ftell(fp);
        fseek(fp, 0, SEEK_SET);
        data = malloc(sz);
        if (fread(data, 1, sz, fp) != sz) sz = 0;
        fclose(fp);
    }
    VkPipelineCacheCreateInfo pc = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = sz, .pInitialData = data};
    if (vkCreatePipelineCache(g_vk.dev, &pc, NULL, &g_vk.pcache) != VK_SUCCESS) {
        pc.initialDataSize = 0;
        VK_CHECK(vkCreatePipelineCache(g_vk.dev, &pc, NULL, &g_vk.pcache));
    }
    free(data);
}

static void pipeline_cache_save(void) {
    size_t sz = 0;
    if (vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &sz, NULL) != VK_SUCCESS || !sz) return;
    void *data = malloc(sz);
    if (vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &sz, data) == VK_SUCCESS) {
        mkdir("cache", 0755);
        FILE *f = fopen("cache/vk_pipelines.bin.tmp", "wb");
        if (f) {
            bool ok = fwrite(data, 1, sz, f) == sz;
            fclose(f);
            if (ok) { remove("cache/vk_pipelines.bin"); rename("cache/vk_pipelines.bin.tmp", "cache/vk_pipelines.bin"); }
        }
    }
    free(data);
}

// F7 (host_input.c): MSAA off -> 2x -> 4x -> 8x (those the GPU has) -> off, from the next pass on.
void vk_cycle_msaa(void) {
    if (g_fsr_on) { LOG("[vk] MSAA stays off while FSR is on\n"); return; }
    uint32_t s = g_vk.msaa;
    do s = s >= 8 ? 1 : s * 2; while (s > 1 && !(g_vk.msaa_counts & s));
    g_vk.msaa = s;
    LOG("[vk] MSAA %ux\n", s);
}

// MHGU_CONTROL "msaa <n>": as many samples as the GPU allows up to n (test runs).
void vk_set_msaa(uint32_t n) {
    if (g_fsr_on) { LOG("[vk] MSAA stays off while FSR is on\n"); return; }
    uint32_t s = 1;
    for (uint32_t c = 2; c <= 8; c *= 2) if (c <= n && (g_vk.msaa_counts & c)) s = c;
    g_vk.msaa = s;
    LOG("[vk] MSAA %ux\n", s);
}

// ================================================================== swapchain
static int swapchain_vsync = -1;
static int configured_msaa = -1;
static const char *present_name = "?";  // the swapchain's present mode, for the log
static bool offers_present_mode(const VkPresentModeKHR *modes, uint32_t n, VkPresentModeKHR mode) {
    for (uint32_t i = 0; i < n; i++)
        if (modes[i] == mode) return true;
    return false;
}
static VkPresentModeKHR present_mode(void) {
    swapchain_vsync = config_live_vsync();
    // MAILBOX by default: no tearing, and the game paces itself (its own 30 fps vsync waits); with FIFO the game's frames
    // also queued behind the display's, dropping to ~26 fps on the R9. FIFO where there is no mailbox.
    // VSync = Smooth is FIFO (issue #558): with the FPS cap at the refresh rate, mailbox frames timed by the game's clock
    // drift across the display's latch point every ~40 s and for some seconds land on either side of it (frames never
    // shown, others shown twice: 33 ms hitches); FIFO shows each one, so crossing it costs one repeated frame.
    const char *e = getenv("MHGU_VK_PRESENT"), *v = getenv("MHGU_VSYNC");
    if (!e && v) e = atoi(v) ? "fifo" : "immediate";
    if (!e) e = swapchain_vsync == VSYNC_SMOOTH ? "fifo" : swapchain_vsync ? "mailbox" : "immediate";  // (mhgurecomp.ini VSync)
    VkPresentModeKHR want = !strcmp(e, "fifo") ? VK_PRESENT_MODE_FIFO_KHR
                          : !strcmp(e, "immediate") ? VK_PRESENT_MODE_IMMEDIATE_KHR : VK_PRESENT_MODE_MAILBOX_KHR;
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.phys, g_vk.surface, &n, NULL);
    VkPresentModeKHR m[16];
    if (n > 16) n = 16;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.phys, g_vk.surface, &n, m);
    if (offers_present_mode(m, n, want)) {
        present_name = want == VK_PRESENT_MODE_FIFO_KHR ? "fifo" : want == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate" : "mailbox";
        return want;
    }
    // Without vsync, MAILBOX before FIFO: gamescope offers no IMMEDIATE (Mesa's Wayland WSI has it only with the
    // compositor's tearing-control protocol) and treats MAILBOX as a mode that may tear when tearing is allowed.
    if (want == VK_PRESENT_MODE_IMMEDIATE_KHR && offers_present_mode(m, n, VK_PRESENT_MODE_MAILBOX_KHR)) {
        LOG("[vk] present mode immediate not available: mailbox\n");
        present_name = "mailbox";
        return VK_PRESENT_MODE_MAILBOX_KHR;
    }
    LOG("[vk] present mode %s not available: FIFO (vsync)\n", e);
    present_name = "fifo";
    return VK_PRESENT_MODE_FIFO_KHR;
}

static VkRenderPass sc_pass;
static VkFramebuffer sc_fb[SC_MAX];

// HDR ([HDR] HDR = On, hdr.c): the game and the overlay draw into the composition image (sc_pass, RGBA16F, ends in
// GENERAL) instead of the window image; hdr_pass then draws it into the HDR10 / scRGB window image (hdr.c
// vk_hdr_encode). Everything that draws "into the window" (the present, the overlay, the loading screen) is unchanged.
#define COMPOSE_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT
static int swapchain_hdr = -1;  // the setting the swapchain was made for: 0 off, else HDRFormat + 1
static TexBackend compose;
static VkImageView compose_view;  // (its own: a cached view can be evicted while the framebuffer still uses it)
static VkFramebuffer compose_fb;
static VkRenderPass hdr_pass;
static VkRenderPass hdr_clear_pass;  // (hdr_pass cleared first: a frame drawn straight into the window image, frame_begin)
static VkFramebuffer hdr_fb[SC_MAX];

static bool hdr_broken;  // the composition image could not be made: SDR
static int hdr_wanted(void) { return config_live_hdr() && !hdr_broken ? config_live_hdr_format() + 1 : 0; }

static void compose_free(void) {
    if (compose_fb) vkDestroyFramebuffer(g_vk.dev, compose_fb, NULL);
    if (compose_view) vkDestroyImageView(g_vk.dev, compose_view, NULL);
    compose_fb = VK_NULL_HANDLE;
    compose_view = VK_NULL_HANDLE;
    if (compose.image) {
        vk_views_forget(&compose);
        vk_defer_image(compose.image, compose.mem);
    }
    memset(&compose, 0, sizeof compose);
}

static bool compose_make(VkExtent2D ext) {
    if (compose.image && compose.width == ext.width && compose.height == ext.height && compose_fb) return true;
    compose_free();
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = COMPOSE_FORMAT,
                            .extent = {ext.width, ext.height, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &compose.image, &compose.mem, NULL) != VK_SUCCESS) {
        memset(&compose, 0, sizeof compose);
        return false;
    }
    compose.format = COMPOSE_FORMAT, compose.base_type = VK_IMAGE_VIEW_TYPE_2D;
    compose.width = ext.width, compose.height = ext.height;
    compose.depth = compose.layers = compose.levels = compose.samples = 1;
    compose.aspect = VK_IMAGE_ASPECT_COLOR_BIT, compose.gpu_owned = true;
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = compose.image,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = COMPOSE_FORMAT,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (vkCreateImageView(g_vk.dev, &vi, NULL, &compose_view) != VK_SUCCESS) compose_view = VK_NULL_HANDLE;
    VkFramebufferCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = sc_pass, .attachmentCount = 1,
                                  .pAttachments = &compose_view, .width = ext.width, .height = ext.height, .layers = 1};
    if (!compose_view || vkCreateFramebuffer(g_vk.dev, &fi, NULL, &compose_fb) != VK_SUCCESS) {
        compose_fb = VK_NULL_HANDLE;
        compose_free();
        return false;
    }
    return true;
}

// The window format for HDR: HDR10 (A2B10G10R10 / A2R10G10B10 + ST.2084) or scRGB (RGBA16F + extended sRGB linear),
// as HDRFormat asks and the surface offers. -1: none (SDR).
static int hdr_surface_format(const VkSurfaceFormatKHR *fmts, uint32_t nf, int want, int *out) {
    int pq = -1, lin = -1;
    for (uint32_t i = 0; i < nf; i++) {
        if (fmts[i].colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT &&
            (fmts[i].format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || fmts[i].format == VK_FORMAT_A2R10G10B10_UNORM_PACK32) && pq < 0)
            pq = (int)i;
        if (fmts[i].colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT && fmts[i].format == VK_FORMAT_R16G16B16A16_SFLOAT && lin < 0)
            lin = (int)i;
    }
    int fmt = want - 1;  // HDR_FORMAT_*
    if (fmt == HDR_FORMAT_SCRGB && lin >= 0) return *out = HDR_OUT_SCRGB, lin;
    if (pq >= 0) return *out = HDR_OUT_PQ, pq;
    if (lin >= 0) return *out = HDR_OUT_SCRGB, lin;
    return *out = HDR_OUT_NONE, -1;
}

static void hdr_send_metadata(bool force) {
    static float sent_peak = -1, sent_avg = -1;
    if (!set_hdr_metadata || !g_hdr_out || !g_vk.swapchain) return;
    float peak, avg;
    vk_hdr_metadata_values(&peak, &avg);
    if (!force && peak == sent_peak && avg == sent_avg) return;
    VkHdrMetadataEXT md = {.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT,
                           .displayPrimaryRed = {0.708f, 0.292f}, .displayPrimaryGreen = {0.170f, 0.797f},
                           .displayPrimaryBlue = {0.131f, 0.046f}, .whitePoint = {0.3127f, 0.3290f},
                           .maxLuminance = peak, .minLuminance = 0.0f, .maxContentLightLevel = peak,
                           .maxFrameAverageLightLevel = avg};
    set_hdr_metadata(g_vk.dev, 1, &g_vk.swapchain, &md);
    sent_peak = peak, sent_avg = avg;
}

// Android takes the app's window away when it leaves the screen (minimised, a file picker over it) and makes a new one
// when it comes back. A surface dies with its window: everything on it says VK_ERROR_SURFACE_LOST_KHR from then on, so
// frame_begin makes a new surface (surface_ready). The window can also go while a swapchain is being made: not fatal.
#ifdef __ANDROID__
static bool surface_lost;
#define SURFACE_CHECK(x) do { VkResult sr_ = (x); \
        if (sr_ == VK_ERROR_SURFACE_LOST_KHR || sr_ == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR) { surface_lost = true; return; } \
        VK_CHECK(sr_); } while (0)
#else
#define SURFACE_CHECK(x) VK_CHECK(x)
#endif

// The window's render passes, one per (format, load, final layout), kept for good: the overlay and the present
// pipeline are remade when the pass they were made for changes, which a destroyed pass's handle, reused, would hide.
// clear: cleared first (the game's picture is drawn into it), else every pixel is drawn (HDR: hdr.c).
static VkRenderPass window_pass(VkFormat fmt, bool clear, VkImageLayout final) {
    typedef struct { VkFormat fmt; bool clear; VkImageLayout final; VkRenderPass rp; } Made;
    static Made made[8];
    static int nmade;
    for (int i = 0; i < nmade; i++)
        if (made[i].fmt == fmt && made[i].clear == clear && made[i].final == final) return made[i].rp;
    VkAttachmentDescription a = {.format = fmt, .samples = VK_SAMPLE_COUNT_1_BIT,
                                 .loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                 .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                 .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                 .finalLayout = final};
    VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &ref};
    // (the second: the change to the final layout is done before the picture is copied from, by a screenshot or the pacer)
    VkSubpassDependency dep[2] = {
        {.srcSubpass = VK_SUBPASS_EXTERNAL, .dstSubpass = 0,
         .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
         .srcAccessMask = VK_ACCESS_ALL_WRITES,
         .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT},
        {.srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
         .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
         .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT}};
    VkRenderPassCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1, .pAttachments = &a,
                                 .subpassCount = 1, .pSubpasses = &sp, .dependencyCount = 2, .pDependencies = dep};
    VkRenderPass rp;
    VK_CHECK(vkCreateRenderPass(g_vk.dev, &ci, NULL, &rp));
    if (nmade < 8) made[nmade++] = (Made){fmt, clear, final, rp};
    return rp;
}

// FG: the pictures the pacer takes to the window (framegen.c), of the window's size and format. Made with the swapchain,
// when neither the GPU nor the pacer uses the old ones.
static struct { VkImage image; VmaAllocation mem; VkImageView view; VkFramebuffer fb; } pace_pic[FG_PICTURES];
static VkRenderPass pace_pass;  // (compatible with sc_pass: the same pipelines)
static bool pace_ready;

static void pace_free(void) {
    pace_ready = false;
    for (int i = 0; i < FG_PICTURES; i++) {
        if (pace_pic[i].fb) vkDestroyFramebuffer(g_vk.dev, pace_pic[i].fb, NULL);
        if (pace_pic[i].view) vkDestroyImageView(g_vk.dev, pace_pic[i].view, NULL);
        if (pace_pic[i].image) vmaDestroyImage(g_vk.vma, pace_pic[i].image, pace_pic[i].mem);
    }
    memset(pace_pic, 0, sizeof pace_pic);
}

static void pace_make(VkFormat fmt, VkExtent2D ext) {
    pace_pass = window_pass(fmt, true, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    pace_ready = true;
    for (int i = 0; i < FG_PICTURES && pace_ready; i++) {
        VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = fmt,
                                .extent = {ext.width, ext.height, 1}, .mipLevels = 1, .arrayLayers = 1,
                                .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                    .format = fmt, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VkFramebufferCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = pace_pass,
                                      .attachmentCount = 1, .pAttachments = &pace_pic[i].view, .width = ext.width,
                                      .height = ext.height, .layers = 1};
        pace_ready = vmaCreateImage(g_vk.vma, &ci, &ai, &pace_pic[i].image, &pace_pic[i].mem, NULL) == VK_SUCCESS &&
                     (vi.image = pace_pic[i].image, vkCreateImageView(g_vk.dev, &vi, NULL, &pace_pic[i].view)) == VK_SUCCESS &&
                     vkCreateFramebuffer(g_vk.dev, &fi, NULL, &pace_pic[i].fb) == VK_SUCCESS;
    }
    if (pace_ready) return;
    LOG("[fg] no memory for the pictures between the game and the window: only the game's own are shown\n");
    pace_free();
}

// A retained handle is not usable when creation was deferred for a zero-sized surface.
static bool swapchain_ready;

static void create_swapchain(void) {
    swapchain_ready = false;
    VkSurfaceCapabilitiesKHR caps;
    SURFACE_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.phys, g_vk.surface, &caps));
    int w, h;
    SDL_GetWindowSizeInPixels(ui_window(), &w, &h);
    VkExtent2D ext = caps.currentExtent.width != UINT32_MAX ? caps.currentExtent : (VkExtent2D){(uint32_t)w, (uint32_t)h};
    if (!ext.width || !ext.height) return;  // minimised
    uint32_t nf = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &nf, NULL);
    VkSurfaceFormatKHR fmts[64];
    if (nf > 64) nf = 64;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &nf, fmts);
#ifdef __ANDROID__
    if (!nf) { surface_lost = true; return; }
#endif
    // scanout shows the bytes the game wrote: a UNORM swapchain (sRGB game images are read through UNORM views)
    VkSurfaceFormatKHR sf = fmts[0];
    for (uint32_t i = 0; i < nf; i++)
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM && fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { sf = fmts[i]; break; }
    // HDR: an HDR10 / scRGB window image where the surface offers one (hdr.c draws the composition into it)
    int want_hdr = hdr_wanted(), out = HDR_OUT_NONE;
    if (want_hdr) {
        int i = hdr_surface_format(fmts, nf, want_hdr, &out);
        if (i >= 0) sf = fmts[i];
        if (want_hdr != swapchain_hdr) {
            if (out) {
                LOG("[hdr] on: %s window image (format %d, colour space %d)\n", out == HDR_OUT_PQ ? "HDR10 (PQ)" : "scRGB",
                    sf.format, sf.colorSpace);
            } else {
                LOG("[hdr] the display offers no HDR format (%s): SDR\n",
                    colorspace_ext ? "is HDR on in the system's display settings?" : "no VK_EXT_swapchain_colorspace");
                overlay_notice("HDR", "This display offers no HDR output. Turn HDR on in the system's display settings, "
                                      "then turn HDR off and on again here.");
            }
        }
    } else if (swapchain_hdr > 0) {
        LOG("[hdr] off\n");
    }
    swapchain_hdr = want_hdr;
    uint32_t count = caps.minImageCount + 1 < 3 ? 3 : caps.minImageCount + 1;
    bool pace = g_fg_on && !out && (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT);  // (copied into)
    if (caps.maxImageCount && count > caps.maxImageCount) count = caps.maxImageCount;
    if (count > SC_MAX) count = SC_MAX;
    // The window image is drawn upright and the system turns it to the screen (a phone's screen is portrait at
    // heart: in landscape currentTransform is a quarter turn, which would show the upright image squashed).
    VkSurfaceTransformFlagBitsKHR xf = caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                           ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
#ifdef __ANDROID__
    // (the image then has the window's shape: some drivers give currentExtent in the screen's own portrait shape)
    if (xf == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR && (w > h) != (ext.width > ext.height))
        ext = (VkExtent2D){ext.height, ext.width};
    LOG("[vk] window %dx%d, screen turned %#x\n", w, h, caps.currentTransform);
#endif
    VkSwapchainKHR old = g_vk.swapchain;
    VkSwapchainCreateInfoKHR ci = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = g_vk.surface, .minImageCount = count,
        .imageFormat = sf.format, .imageColorSpace = sf.colorSpace, .imageExtent = ext, .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                      (pace ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0),
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE, .preTransform = xf,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, .presentMode = present_mode(), .clipped = VK_TRUE,
        .oldSwapchain = old};
    FullScreenExclusiveInfo fse = {.sType = VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT,
                                   .fullScreenExclusive = FULL_SCREEN_EXCLUSIVE_DISALLOWED};
    if (no_exclusive) ci.pNext = &fse;
    SURFACE_CHECK(vkCreateSwapchainKHR(g_vk.dev, &ci, NULL, &g_vk.swapchain));
    for (uint32_t i = 0; i < g_vk.sc_count; i++) {
        vkDestroyFramebuffer(g_vk.dev, sc_fb[i], NULL);
        vkDestroyFramebuffer(g_vk.dev, hdr_fb[i], NULL);
        sc_fb[i] = hdr_fb[i] = VK_NULL_HANDLE;
        vkDestroyImageView(g_vk.dev, g_vk.sc_views[i], NULL);
        g_vk.sc_views[i] = VK_NULL_HANDLE;
    }
    g_vk.sc_count = 0;
    if (old) vkDestroySwapchainKHR(g_vk.dev, old, NULL);
    g_hdr_out = out;
    // (HDR: the game draws into the composition image, which stays in GENERAL to be sampled)
    VkFormat wfmt = out ? COMPOSE_FORMAT : sf.format;
    VkRenderPass pass = window_pass(wfmt, true, out ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    if (pass != sc_pass || !out) compose_free();  // (its framebuffer was made for the old pass)
    sc_pass = pass;
    if (out) {
        hdr_pass = window_pass(sf.format, false, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        hdr_clear_pass = window_pass(sf.format, true, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);  // (compatible: hdr_fb serves both)
    }
    g_vk.sc_format = sf.format;
    g_vk.sc_extent = ext;
    if (out && !compose_make(ext)) {  // (no memory for it: SDR from now on, the swapchain made again)
        LOG("[hdr] could not create the %ux%u composition image: SDR\n", ext.width, ext.height);
        hdr_broken = true;
        create_swapchain();
        return;
    }
    // (all of them: a capped list leaves images the swapchain can still hand out, with no framebuffer)
    uint32_t n = 0;
    vkGetSwapchainImagesKHR(g_vk.dev, g_vk.swapchain, &n, NULL);
    if (n > SC_MAX) FATAL("the window's swapchain has %u images (asked for %u): at most %d are supported\n", n, count, SC_MAX);
    g_vk.sc_count = n;
    vkGetSwapchainImagesKHR(g_vk.dev, g_vk.swapchain, &g_vk.sc_count, g_vk.sc_images);
    for (uint32_t i = 0; i < g_vk.sc_count; i++) {
        VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_vk.sc_images[i],
                                    .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = sf.format,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VK_CHECK(vkCreateImageView(g_vk.dev, &vi, NULL, &g_vk.sc_views[i]));
        VkFramebufferCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = g_hdr_out ? hdr_pass : sc_pass,
                                      .attachmentCount = 1, .pAttachments = &g_vk.sc_views[i], .width = ext.width,
                                      .height = ext.height, .layers = 1};
        VK_CHECK(vkCreateFramebuffer(g_vk.dev, &fi, NULL, g_hdr_out ? &hdr_fb[i] : &sc_fb[i]));
    }
    pace_free();
    if (pace) pace_make(sf.format, ext);
    if (g_hdr_out) hdr_send_metadata(true);
    swapchain_ready = true;
    LOG("[vk] swapchain %ux%u, %u images (asked for %u), format %d%s, %s\n", ext.width, ext.height, g_vk.sc_count, count,
        sf.format, g_hdr_out == HDR_OUT_PQ ? " (HDR10)" : g_hdr_out == HDR_OUT_SCRGB ? " (scRGB)" : "", present_name);
}

static void recreate_swapchain(void) {
    vk_fg_flush();
    vk_fg_swapchain_stale();  // (the old one's: dealt with here)
    vk_wait_seq(vk_pending_seq() - 1);
    vkDeviceWaitIdle(g_vk.dev);
    create_swapchain();
}

VkRenderPass vk_window_pass(void) { return sc_pass; }
bool vk_present_is_fifo(void) { return !strcmp(present_name, "fifo"); }

// ================================================================== frames
// Acquire semaphores rotate per frame in flight; a slot is reused once the submission that waited on it is done.
#define FRAMES 3
static VkSemaphore acquire_sem[FRAMES], done_sem[SC_MAX];
static uint64_t slot_seq[FRAMES];
static int slot;

static VkSemaphore binary_semaphore(void) {
    VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore s;
    VK_CHECK(vkCreateSemaphore(g_vk.dev, &si, NULL, &s));
    return s;
}

#ifdef __ANDROID__
static void *surface_window;  // the window g_vk.surface was made for, held (ANativeWindow_acquire) while it is

static void *android_window(void) {
    return SDL_GetPointerProperty(SDL_GetWindowProperties(ui_window()), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, NULL);
}

// The window the game's picture goes on, held for the caller (ANativeWindow_release it): the second display's while
// [Dual Screen] SwapScreens has the game there (second_display_android.c), else SDL's. NULL: none now (the app away).
static void *game_window_hold(void) {
#ifdef MHGU_DUAL_SCREEN
    void *w = second_display_game_window();
    if (w) return w;
#endif
    void *s = android_window();
    if (s) ANativeWindow_acquire((ANativeWindow *)s);
    return s;
}
#endif

// (every platform: backend_init makes the first surface with it. win: Android's window for it, SDL's or the second
// display's (game_window_hold); elsewhere unused. A chosen driver is Android's only)
static bool make_surface(void *win) {
#ifdef __ANDROID__
    if (vk_driver_custom()) return vk_driver_create_surface(g_vk.inst, win, &g_vk.surface);
    if (win != android_window()) {  // (not SDL's window: made here as SDL would make it)
        PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr();
        PFN_vkCreateAndroidSurfaceKHR create = gipa ? (PFN_vkCreateAndroidSurfaceKHR)gipa(g_vk.inst, "vkCreateAndroidSurfaceKHR") : NULL;
        VkAndroidSurfaceCreateInfoKHR ci = {.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
                                            .window = (struct ANativeWindow *)win};
        VkResult r = create ? create(g_vk.inst, &ci, NULL, &g_vk.surface) : VK_ERROR_EXTENSION_NOT_PRESENT;
        if (r != VK_SUCCESS) SDL_SetError("vkCreateAndroidSurfaceKHR: %d", (int)r);
        return r == VK_SUCCESS;
    }
#else
    (void)win;
#endif
    return SDL_Vulkan_CreateSurface(ui_window(), g_vk.inst, NULL, &g_vk.surface);
}

#ifdef __ANDROID__
static void surface_destroy(void) {
    vk_fg_flush();
    vk_wait_seq(vk_pending_seq() - 1);
    vkDeviceWaitIdle(g_vk.dev);
    for (uint32_t i = 0; i < g_vk.sc_count; i++) {
        vkDestroyFramebuffer(g_vk.dev, sc_fb[i], NULL);
        vkDestroyFramebuffer(g_vk.dev, hdr_fb[i], NULL);
        sc_fb[i] = hdr_fb[i] = VK_NULL_HANDLE;
        vkDestroyImageView(g_vk.dev, g_vk.sc_views[i], NULL);
        g_vk.sc_views[i] = VK_NULL_HANDLE;
    }
    g_vk.sc_count = 0;
    for (int i = 0; i < SC_MAX; i++) {  // (a present that failed may have left these signalled)
        if (done_sem[i]) vkDestroySemaphore(g_vk.dev, done_sem[i], NULL);
        done_sem[i] = VK_NULL_HANDLE;
    }
    if (g_vk.swapchain) vkDestroySwapchainKHR(g_vk.dev, g_vk.swapchain, NULL);
    g_vk.swapchain = VK_NULL_HANDLE;
    if (vk_driver_custom()) vk_driver_destroy_surface(g_vk.inst, g_vk.surface);
    else SDL_Vulkan_DestroySurface(g_vk.inst, g_vk.surface, NULL);
    g_vk.surface = VK_NULL_HANDLE;
    if (surface_window) ANativeWindow_release((ANativeWindow *)surface_window);
    surface_window = NULL;
#ifdef MHGU_DUAL_SCREEN
    second_display_game_window_using(NULL);  // (the second display's window, if it was that, may go now)
#endif
}

// Is there a surface to draw on? Lets go of a dead one (a window can only have one surface, and the memory is better
// given back while the app is away) and makes one on the window Android has now: SDL's, or with [Dual Screen]
// SwapScreens the second display's (the game moves between the two at once: second_display_android.c).
static bool surface_ready(void) {
    void *win = game_window_hold();
    if (win && win == surface_window && !surface_lost) {
        ANativeWindow_release((ANativeWindow *)win);  // (surface_window holds it already)
        return true;
    }
    if (g_vk.swapchain) LOG("[vk] the window went away: surface closed\n");
    if (g_vk.surface) surface_destroy();
    surface_lost = false;
    if (!win) return false;
    if (!make_surface(win)) {
        if (!vk_driver_custom()) LOG("[vk] no new surface yet: %s\n", SDL_GetError());
        else LOG("[vk] no new surface yet (driver %s)\n", vk_driver_name());
        g_vk.surface = VK_NULL_HANDLE;
        ANativeWindow_release((ANativeWindow *)win);
        return false;
    }
    surface_window = win;  // (keeps the hold)
#ifdef MHGU_DUAL_SCREEN
    second_display_game_window_using(win);
#endif
    create_swapchain();
    return !surface_lost;
}
#endif

typedef struct { uint32_t image; VkSemaphore acquired; bool ok, direct, paced; } Frame;  // (direct: HDR, no composition
// image; paced: FG, image is one of pace_pic, not the window's)
static Frame cur_frame;

// A stuck present, logged: the window calls that can block with no timeout of their own (vk_wait_seq logs after 10 s by
// itself). The step the presenting thread is in (written under vk_lock) and since when; stall_watch looks twice a
// second and logs once per stall after 5 s, and the call logs again when it returns. (A full screen window on an
// RX 9070 hung before the game's first frames with nothing in the log.)
enum { STEP_NONE, STEP_ACQUIRE, STEP_SWAPCHAIN, STEP_SUBMIT, STEP_PRESENT };
static const char *const step_names[] = {"", "getting a window image (vkAcquireNextImageKHR)", "making the swapchain again",
                                         "submitting the frame (vkQueueSubmit)", "presenting (vkQueuePresentKHR)"};
static int step_now;                // (__atomic)
static uint64_t step_t0, step_seq;  // (__atomic)
static const uint64_t STUCK_NS = 5000000000ull;

static void step_begin(int s) {
    __atomic_store_n(&step_t0, plat_now_ns(), __ATOMIC_RELAXED);
    __atomic_add_fetch(&step_seq, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&step_now, s, __ATOMIC_RELEASE);
}

static void step_end(void) {
    int s = __atomic_load_n(&step_now, __ATOMIC_RELAXED);
    uint64_t dt = plat_now_ns() - __atomic_load_n(&step_t0, __ATOMIC_RELAXED);
    __atomic_store_n(&step_now, STEP_NONE, __ATOMIC_RELEASE);
    if (s && dt >= STUCK_NS) LOG("[vk] %s returned after %.1f s\n", step_names[s], dt / 1e9);
}

// Acquire the next window image and begin its render pass (cleared to black). false: nothing to draw into.
// direct (HDR): the HDR window image's own pass instead of the composition image's, for a frame nothing is drawn over
// (cur_frame.direct says whether it is: not once HDR turned off here).
// paced (FG): into a picture for the pacer instead of a window image; no window image is acquired here.
static bool frame_begin(bool direct, bool paced) {
    cur_frame.ok = cur_frame.direct = cur_frame.paced = false;
    int w, h;
    SDL_GetWindowSizeInPixels(ui_window(), &w, &h);
    if (!w || !h || ui_window_away() || (SDL_GetWindowFlags(ui_window()) & SDL_WINDOW_MINIMIZED)) {
        swapchain_ready = false;
        return false;
    }
#ifdef __ANDROID__
    if (!surface_ready()) return false;
#endif
    // All GPU mutations happen here under vk_lock(), after resolving the old
    // scene. Existing attachment caches defer old image destruction safely.
    int msaa = config_live_msaa();
    if (configured_msaa < 0) configured_msaa = g_config.msaa;
    if (msaa != configured_msaa) { vk_set_msaa((uint32_t)msaa); configured_msaa = msaa; }
    if (!swapchain_ready || !g_vk.swapchain || (uint32_t)w != g_vk.sc_extent.width || (uint32_t)h != g_vk.sc_extent.height ||
        config_live_vsync() != swapchain_vsync || hdr_wanted() != swapchain_hdr || vk_fg_swapchain_stale()) {
        step_begin(STEP_SWAPCHAIN);
        recreate_swapchain();
        step_end();
    }
    if (!swapchain_ready || !g_vk.swapchain) return false;
    VkFramebuffer fb;
    if (paced) {
        if (!pace_ready) return false;
        cur_frame.image = vk_fg_picture();
        cur_frame.paced = true;
        fb = pace_pic[cur_frame.image].fb;
        goto draw;
    }
    slot = (slot + 1) % FRAMES;
    if (!acquire_sem[slot]) acquire_sem[slot] = binary_semaphore();
    vk_wait_seq(slot_seq[slot]);
    step_begin(STEP_ACQUIRE);
    VkResult r = vkAcquireNextImageKHR(g_vk.dev, g_vk.swapchain, UINT64_MAX, acquire_sem[slot], VK_NULL_HANDLE, &cur_frame.image);
    step_end();
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        step_begin(STEP_SWAPCHAIN);
        recreate_swapchain();
        step_end();
        if (!swapchain_ready) return false;
        step_begin(STEP_ACQUIRE);
        r = vkAcquireNextImageKHR(g_vk.dev, g_vk.swapchain, UINT64_MAX, acquire_sem[slot], VK_NULL_HANDLE, &cur_frame.image);
        step_end();
    }
#ifdef __ANDROID__
    if (r == VK_ERROR_SURFACE_LOST_KHR) { surface_lost = true; return false; }
#endif
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { LOG("[vk] acquire failed: %d\n", r); return false; }
    cur_frame.acquired = acquire_sem[slot];
    slot_seq[slot] = vk_pending_seq();
    fb = g_hdr_out ? compose_fb : sc_fb[cur_frame.image];
draw:;
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);  // (the game's image is complete before it is sampled)
    vk_step(cb, "the window picture, %ux%u", g_vk.sc_extent.width, g_vk.sc_extent.height);
    VkClearValue black = {.color.float32 = {0, 0, 0, 1}};
    cur_frame.direct = direct && g_hdr_out;
    VkRenderPassBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = cur_frame.direct ? hdr_clear_pass : paced ? pace_pass : sc_pass,
                                .framebuffer = cur_frame.direct ? hdr_fb[cur_frame.image] : fb,
                                .renderArea = {{0, 0}, g_vk.sc_extent}, .clearValueCount = 1, .pClearValues = &black};
    vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp = {0, 0, (float)g_vk.sc_extent.width, (float)g_vk.sc_extent.height, 0, 1};
    VkRect2D sc = {{0, 0}, g_vk.sc_extent};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    cur_frame.ok = true;
    return true;
}

// A screenshot being written: the window image's pixels (B8G8R8A8 or R8G8B8A8), made RGBA and saved as PNG.
// notify: the screenshot key's, "Screenshot saved" shown when it is written.
typedef struct { char path[300]; uint8_t *px; uint32_t w, h; bool bgr, notify; uint16_t *half; } ShotJob;
static float half_to_float(uint16_t h) {
    uint32_t e = (h >> 10) & 31, m = h & 1023;
    float v = e == 0 ? ldexpf((float)m, -24) : e == 31 ? 65504.0f : ldexpf((float)(m | 1024), (int)e - 25);
    return h & 0x8000 ? -v : v;
}
static void *shot_thread(void *arg) {
    ShotJob *j = arg;
    if (j->half && j->px) {  // (HDR: the composition image, RGBA16F holding the SDR picture)
        uint64_t n = (uint64_t)j->w * j->h * 4;
        for (uint64_t i = 0; i < n; i++) {
            float v = half_to_float(j->half[i]);
            j->px[i] = (uint8_t)(v <= 0.0f ? 0 : v >= 1.0f ? 255 : lrintf(v * 255.0f));
        }
    }
    free(j->half);
    if (j->px) {
        uint64_t n = (uint64_t)j->w * j->h;
        for (uint64_t i = 0; j->bgr && i < n; i++) { uint8_t t = j->px[i * 4]; j->px[i * 4] = j->px[i * 4 + 2]; j->px[i * 4 + 2] = t; }
        for (uint64_t i = 0; i < n; i++) j->px[i * 4 + 3] = 255;
        if (vk_save_png(j->path, j->px, j->w, j->h) && j->notify) {
            int lang = config_language();
            overlay_notice_replace(settings_text(lang, "Screenshot saved"), j->path, 3000);  // (path: shots/<name>.png)
        }
    } else {
        LOG("[vk] saving %s failed: out of memory\n", j->path);
    }
    free(j->px);
    free(j);
    return NULL;
}

// End the window image's render pass and present it. shot_path: also save the window image as PNG (shot_notify:
// with a notice on screen once it is written). True: the image was presented (vkQueuePresentKHR succeeded, or
// SUBOPTIMAL, which still presents); false: nothing reached the screen (out of date, surface lost, other errors).
// A paced picture (FG, frame_begin) goes to the pacer, which presents it: the generated one, then the real one.
static bool frame_end(const char *shot_path, bool shot_notify, bool generated) {
    if (!cur_frame.ok) return false;
    VkCommandBuffer cb = vk_cmd();
    vkCmdEndRenderPass(cb);
    VkSpan shot = {0};
    uint32_t img = cur_frame.image;
    bool hdr = g_hdr_out != HDR_OUT_NONE, paced = cur_frame.paced;
    VkImage drawn = paced ? pace_pic[img].image : g_vk.sc_images[img];
    VkImageLayout left = paced ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;  // (by its pass)
    if (shot_path && hdr) {  // (HDR) the composition image (GENERAL): the SDR picture with the overlay
        uint32_t w = compose.width, h = compose.height;
        shot = vk_readback((uint64_t)w * h * 8);
        VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        VkBufferImageCopy rg = {.bufferOffset = shot.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
        vkCmdCopyImageToBuffer(cb, compose.image, VK_IMAGE_LAYOUT_GENERAL, shot.buf, 1, &rg);
    }
    if (hdr && cur_frame.direct) {
        hdr_send_metadata(false);
    } else if (hdr) {  // (HDR) the composition -> the window image (hdr.c)
        vk_full_barrier(cb);
        VkRenderPassBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = hdr_pass,
                                    .framebuffer = hdr_fb[img], .renderArea = {{0, 0}, g_vk.sc_extent}};
        vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
        vk_hdr_encode(cb, hdr_pass, &compose);
        vkCmdEndRenderPass(cb);
        hdr_send_metadata(false);
    }
    if (shot_path && !hdr) {  // -> TRANSFER_SRC, copy, back
        uint32_t w = g_vk.sc_extent.width, h = g_vk.sc_extent.height;
        shot = vk_readback((uint64_t)w * h * 4);
        VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                  .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT, .oldLayout = left,
                                  .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                  .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = drawn,
                                  .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        VkBufferImageCopy rg = {.bufferOffset = shot.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
        vkCmdCopyImageToBuffer(cb, drawn, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, shot.buf, 1, &rg);
        b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b.dstAccessMask = 0;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.newLayout = left;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    }
    if (!paced && !done_sem[img]) done_sem[img] = binary_semaphore();
    uint64_t seq = vk_pending_seq();
    step_begin(STEP_SUBMIT);
    if (paced) vk_submit_extra(VK_NULL_HANDLE, VK_NULL_HANDLE);
    else vk_submit_extra(cur_frame.acquired, done_sem[img]);
    step_end();
    VkPresentInfoKHR pi = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1, .pWaitSemaphores = &done_sem[img],
                           .swapchainCount = 1, .pSwapchains = &g_vk.swapchain, .pImageIndices = &img};
    VkResult r = VK_SUCCESS;
    if (paced) {
        vk_fg_pace_present(drawn, generated ? seq : 0, generated);
    } else {
        step_begin(STEP_PRESENT);
        vk_queue_lock();
        r = vkQueuePresentKHR(g_vk.queue, &pi);
        vk_queue_unlock();
        step_end();
    }
    bool presented = r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
    // (Android says SUBOPTIMAL whenever the system turns the image: a new swapchain would be no better. A new
    // window size is caught in frame_begin.)
#ifdef __ANDROID__
    if (r == VK_ERROR_OUT_OF_DATE_KHR) recreate_swapchain();
    if (r == VK_ERROR_SURFACE_LOST_KHR) surface_lost = true;
#else
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) {
        step_begin(STEP_SWAPCHAIN);
        recreate_swapchain();
        step_end();
    }
#endif
    cur_frame.ok = false;
    if (shot_path) {  // (the copy is taken here; the PNG is made on a thread of its own: encoding the window's size
                      // stalled the game ~0.8 s on a Retina Mac)
        vk_wait_seq(seq);
        ShotJob *j = malloc(sizeof *j);
        if (!j) { LOG("[vk] saving %s failed: out of memory\n", shot_path); return presented; }
        j->w = hdr ? compose.width : g_vk.sc_extent.width, j->h = hdr ? compose.height : g_vk.sc_extent.height;
        j->bgr = !hdr && (g_vk.sc_format == VK_FORMAT_B8G8R8A8_UNORM || g_vk.sc_format == VK_FORMAT_B8G8R8A8_SRGB);
        j->px = malloc((size_t)j->w * j->h * 4);
        j->half = hdr ? malloc((size_t)j->w * j->h * 8) : NULL;
        snprintf(j->path, sizeof j->path, "%s", shot_path);
        j->notify = shot_notify;
        pthread_t th;
        if (hdr && !j->half) { free(j->px); j->px = NULL; }
        if (j->half) memcpy(j->half, shot.ptr, (size_t)j->w * j->h * 8);
        else if (j->px) memcpy(j->px, shot.ptr, (size_t)j->w * j->h * 4);
        if (!j->px || pthread_create(&th, NULL, shot_thread, j) != 0) shot_thread(j);
        else pthread_detach(th);
    }
    return presented;
}

bool vk_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    SDL_Surface *s = SDL_CreateSurfaceFrom((int)w, (int)h, SDL_PIXELFORMAT_ABGR8888, (void *)rgba, (int)w * 4);
#ifdef __ANDROID__
    char abs[1400], cwd[1024];  // (Android's SDL opens a relative path inside the APK's assets: from the app's folder)
    if (path[0] != '/' && getcwd(cwd, sizeof cwd)) snprintf(abs, sizeof abs, "%s/%s", cwd, path), path = abs;
#endif
    bool ok = s && SDL_SavePNG(s, path);
    if (!ok) LOG("[vk] saving %s failed: %s\n", path, SDL_GetError());
    else LOG("[vk] saved %s (%ux%u)\n", path, w, h);
    SDL_DestroySurface(s);
    return ok;
}

// ================================================================== presentation (nvnQueuePresentTexture)
void vk_present_draw(VkCommandBuffer cb, TexBackend *b, float vx, float vy, float vw, float vh);  // (exec.c)
void vk_present_draw_hdr(VkCommandBuffer cb, VkRenderPass rp, TexBackend *b, float vx, float vy, float vw, float vh);

static uint64_t g_frames;
uint64_t vk_frame_counter(void) { return g_frames; }

// The MHGU_SHOT_AT list: is this frame one of them?
static bool shot_frame(uint64_t f) {
    static const char *list = (const char *)1;
    if (list == (const char *)1) list = getenv("MHGU_SHOT_AT");
    for (const char *p = list; p && *p;) {
        if ((uint64_t)strtoull(p, (char **)&p, 10) == f) return true;
        if (*p == ',') p++; else break;
    }
    return false;
}

// A Forge plugin's registered texture (overlay_user_texture_add) as ImGui samples it: current (uploaded, or resolved
// from its multisampled image), a 2D view with the registered NVNtextureView. Outside a render pass.
static VkImageView user_tex_view(uint32_t tex, const void *view) {
    if (!tex || !kernel_mapped(tex, 8)) return VK_NULL_HANDLE;
    NvnTexture *t = HOST(NvnTexture, tex);  // (0 once nvnTextureFinalize ran)
    if (!t) return VK_NULL_HANDLE;
    vk_ms_resolve(vk_tex(t, false));
    return vk_view(t, (const NvnTextureView *)view, view != NULL, false, TEXTYPE_2D);
}

void backend_present(NvnTexture *t) {
    extern void vi_apply_framerate(void);
    vi_apply_framerate();
    if (g_fg_on) vk_fg_tick();  // FG: the game's frame interval, as its presents arrive
    vk_lock();
    if (vk_hdr_tracking()) vk_hdr_present(t);  // (HDR: learns the frame's full-screen image, hdr.c)
    if (g_fsr_on) t = vk_fsr_present(t);  // FSR: its output-size picture with the HUD (fsr.c)
    TexBackend *b = vk_tex(t, true);
    b->presented = true;
    vk_end_pass();
    vk_ms_resolve(b);
    overlay_user_textures_prepare(user_tex_view);  // (Forge plugins' textures for ImGui, drawn by overlay_draw)
    if (g_hdr_out) vk_hdr_analyze(vk_cmd(), b);  // ([HDR] Analysis: measured before it is drawn, hdr.c)
    extern char g_shot_request[256];  // (runtime/host_input.c: MHGU_CONTROL "shot <name>")
    extern bool g_shot_notify;        // (runtime/host_input.c: the screenshot key's)
    extern char g_burst_name[200];
    extern int g_burst_left, g_burst_index;
    // FG: the picture between the last frame and this one, presented first; this one follows half a frame later
    bool paced = false;
    bool fg = g_fg_on;  // (as it was: a pass that fails turns FG off, with pictures still with the pacer)
    TexBackend *gen = fg ? vk_fg_generate() : NULL;
    if (fg) {
        // This frame's GPU work goes off first. Then, before a generated frame, the pacer may still hold the last pair
        // (the game goes on recording while it waits its turn). Else everything is presented first.
        vk_submit_extra(VK_NULL_HANDLE, VK_NULL_HANDLE);
        if (gen) vk_fg_wait_room();
        else vk_fg_flush();
    }
    if (gen) {
        if (frame_begin(false, true)) {
            double ww = g_vk.sc_extent.width, wh = g_vk.sc_extent.height, s = fmin(ww / t->width, wh / t->height);
            double vw = t->width * s, vh = t->height * s;
            vk_present_draw(vk_cmd(), gen, (float)((ww - vw) / 2), (float)((wh - vh) / 2), (float)vw, (float)vh);
            OverlayTarget ot = {g_vk.inst, g_vk.phys, g_vk.dev, g_vk.qfam, g_vk.queue, g_vk.pcache, sc_pass,
                                g_vk.sc_extent.width, g_vk.sc_extent.height};
            overlay_draw(vk_cmd(), &ot);
            paced = frame_end(NULL, false, true);
        }
    }
    if (gen && !paced) vk_fg_flush();  // (the generated picture was not queued: the real one is presented from here)
    // HDR: a frame nothing is drawn over (no overlay, no screenshot, which reads the composition image) goes straight
    // into the window image (hdr.c vk_hdr_out_params). MHGU_HDR_COMPOSE=1: always through the composition image.
    static int force_compose = -1;
    if (force_compose < 0) force_compose = getenv("MHGU_HDR_COMPOSE") && atoi(getenv("MHGU_HDR_COMPOSE"));
    bool direct = g_hdr_out && !force_compose && !overlay_busy() && !g_shot_request[0] && g_burst_left <= 0 &&
                  !shot_frame(g_frames + 1);
    if (frame_begin(direct, paced)) {
        static int last_direct = -1, nlog;
        if (g_hdr_out && last_direct != (int)cur_frame.direct && nlog < 20) {
            nlog++;
            LOG("[hdr] window image: %s\n", cur_frame.direct ? "the game drawn straight into it"
                                                             : "through the composition image (overlay or screenshot)");
        }
        last_direct = g_hdr_out ? cur_frame.direct : -1;
        // the game's image, as large as fits with its aspect ratio, centred
        double ww = g_vk.sc_extent.width, wh = g_vk.sc_extent.height, s = fmin(ww / t->width, wh / t->height);
        double vw = t->width * s, vh = t->height * s;
        if (cur_frame.direct) {
            vk_present_draw_hdr(vk_cmd(), hdr_clear_pass, b, (float)((ww - vw) / 2), (float)((wh - vh) / 2), (float)vw, (float)vh);
        } else {
            vk_present_draw(vk_cmd(), b, (float)((ww - vw) / 2), (float)((wh - vh) / 2), (float)vw, (float)vh);
            OverlayTarget ot = {g_vk.inst, g_vk.phys, g_vk.dev, g_vk.qfam, g_vk.queue, g_vk.pcache, sc_pass,
                                g_vk.sc_extent.width, g_vk.sc_extent.height};
            overlay_draw(vk_cmd(), &ot);  // (Forge plugins' ImGui overlay, over the game: runtime/overlay.cpp)
        }
        char path[300];
        if (!g_shot_request[0] && g_burst_left > 0) {
            g_burst_left--;
            snprintf(g_shot_request, sizeof g_shot_request, "shots/%s_%d.png", g_burst_name, g_burst_index++);
        }
        // The screenshot key's: not while a notice is drawn (the last one's "Screenshot saved"), as the window shows
        // it. Held until a frame built without notices (a few frames at most, then taken as it is).
        static int shot_held;
        bool hold = g_shot_request[0] && g_shot_notify && shot_held < 8 && overlay_notice_drawn();
        if (hold) shot_held++, overlay_notice_hold(true);
        bool shot = !hold && (shot_frame(g_frames + 1) || g_shot_request[0]), notify = false;
        if (shot) {
            mkdir("shots", 0755);
            if (g_shot_request[0]) {
                snprintf(path, sizeof path, "%s", g_shot_request);
                g_shot_request[0] = 0;
                notify = g_shot_notify, g_shot_notify = false;
                if (shot_held) shot_held = 0, overlay_notice_hold(false);
            } else snprintf(path, sizeof path, "shots/frame_%05llu.png", (unsigned long long)(g_frames + 1));
        }
        // A frame that reached the screen: the startup guard's marker goes (vk_driver_presented, vk_driver.c). Not when
        // the present failed (out of date, surface lost): that frame never showed, so the guard stays.
        if (frame_end(shot ? path : NULL, notify, false)) vk_driver_presented();
    } else {
        vk_submit_extra(VK_NULL_HANDLE, VK_NULL_HANDLE);
    }
    if (g_fg_on) vk_fg_after_present();
    g_frames++;
    g_present_count = g_frames;
    { void vk_latewrite_frame(void); vk_latewrite_frame(); }  // (debug) MHGU_LATE_WRITES (exec.c)
    {   // (debug) MHGU_CONTROL "dump": the next whole frame's passes (exec.c dump_pass)
        extern volatile int g_dump_active, g_dump_request;
        extern int g_dump_no, g_dump_frame;
        static int left;
        if (g_dump_active) {
            LOG("[dump] frame %d done\n", g_dump_frame);
            if (--left > 0) { g_dump_frame++; g_dump_no = 0; }
            else g_dump_active = 0;
        } else if (g_dump_request) { left = g_dump_request; g_dump_request = 0; g_dump_no = 0; g_dump_frame = 0; g_dump_active = 1;
            { void chardump_log(void); chardump_log(); }  // (hle/chardump.c)
        }
    }
    {   // (debug) MHGU_CONTROL "hudtrace": the next whole frame's HUD quads (exec.c cbuf_info)
        extern volatile int g_hudtrace_active, g_hudtrace_request;
        if (g_hudtrace_active) { LOG("[hud] frame done\n"); g_hudtrace_active--; }  // (2: the frame recorded next may run late)
        else if (g_hudtrace_request) { g_hudtrace_request = 0; g_hudtrace_active = 2; }
    }
    { void vk_gpuprof_frame(void); vk_gpuprof_frame(); }  // (debug) MHGU_CONTROL "gpuprof"
    { void menulearn_frame(void); menulearn_frame(); }  // (the frame's HUD pieces: runtime/menulearn.c)
    { void prompts_frame(void); prompts_frame(); }  // (keyboard and mouse button glyphs: runtime/hle/prompts.c)
    vk_unlock();
    static int fps = -1;
    if (fps < 0) fps = getenv("MHGU_FPS") != NULL;
    static uint64_t t0, n0;
    uint64_t now = plat_now_ns();
    if (!t0) t0 = now;
    if (now - t0 >= 2000000000ull) {
        if (fps) LOG("[vk] %.1f fps (frame %llu)\n", (g_frames - n0) * 1e9 / (double)(now - t0), (unsigned long long)g_frames);
        t0 = now, n0 = g_frames;
    }
}

// ================================================================== init
void vk_exec_init(void);
void vk_shaders_init(void);
static SDL_AtomicInt vk_up;  // backend_init has finished (the loading screen waits for it)

// exit() from any thread. The atexit chain is the danger: SDL_Quit and libnvidia's own destructors tear the
// driver down while other threads are still inside nvnQueueSubmitCommands / vkWaitSemaphores (the exit-time
// SIGSEGV in libnvidia-glcore). So: park the guest threads (vk_lock), drain what is in flight, let the GPU
// finish, keep the pipeline cache - and leave with _exit, running no further teardown.
static void exit_handler(void) {
    exiting = true;
    vk_exit_thread = pthread_self();
    if (g_vk.dev && !vk_held) {  // (inside a submission already: the holder is us, don't self-lock)
        pthread_mutex_lock(&g_vk_mutex);
        pthread_mutex_unlock(&g_vk_mutex);
    }
    if (g_vk.dev) {
        vk_fg_flush();
        if (vk_fg_idle()) vkDeviceWaitIdle(g_vk.dev);  // (else the pacer is inside a present: the queue is not ours)
        pipeline_cache_save();
    }
    engine_modules_shutdown();  // (its own atexit handler was registered before this one, so it would never run)
    fflush(stdout);
    fflush(stderr);
    _exit(rt_exit_status());  // (rt_exit's code: exit()'s own status never reaches here)
}

// The window's state for a stall's log line (SDL_GetWindowFlags only reads the window's flags: fine off its thread)
static void window_state(char *out, size_t n) {
    SDL_Window *win = ui_window();
    SDL_WindowFlags f = SDL_GetWindowFlags(win);
    snprintf(out, n, "swapchain %ux%u %s; window %s, %s%s%s", g_vk.sc_extent.width, g_vk.sc_extent.height, present_name,
             !(f & SDL_WINDOW_FULLSCREEN) ? "windowed" : SDL_GetWindowFullscreenMode(win) ? "exclusive full screen" : "borderless",
             f & SDL_WINDOW_INPUT_FOCUS ? "focused" : "not focused", f & SDL_WINDOW_MINIMIZED ? ", minimised" : "",
             f & SDL_WINDOW_OCCLUDED ? ", occluded" : "");
}

// Twice a second: a window call stuck for 5 s (once per stall), and once the game has presented, no frame for 10 s
// while no window call is stuck (once per stall: the game waits elsewhere), with whether the renderer's lock is free.
static void *stall_watch(void *arg) {
    (void)arg;
    uint64_t told_seq = 0, frames = 0, frames_t = plat_now_ns();
    bool told_frames = false;
    for (;;) {
        SDL_Delay(500);
        if (exiting) return NULL;
        uint64_t now = plat_now_ns(), f = __atomic_load_n(&g_frames, __ATOMIC_RELAXED);
        int s = __atomic_load_n(&step_now, __ATOMIC_ACQUIRE);
        uint64_t seq = __atomic_load_n(&step_seq, __ATOMIC_RELAXED), t0 = __atomic_load_n(&step_t0, __ATOMIC_RELAXED);
        char state[200];
        if (s && seq != told_seq && now > t0 && now - t0 >= STUCK_NS) {
            told_seq = seq;
            window_state(state, sizeof state);
            LOG("[vk] stuck %.0f s %s: %s\n", (now - t0) / 1e9, step_names[s], state);
        }
        if (f != frames) {
            if (told_frames) LOG("[vk] frames again after %.1f s\n", (now - frames_t) / 1e9);
            frames = f, frames_t = now, told_frames = false;
        } else if (f && !s && !told_frames && now - frames_t >= 2 * STUCK_NS) {
            told_frames = true;
            bool free = pthread_mutex_trylock(&g_vk_mutex) == 0;
            if (free) pthread_mutex_unlock(&g_vk_mutex);
            window_state(state, sizeof state);
            LOG("[vk] no frame for 10 s, not in a window call (renderer lock %s): %s\n", free ? "free" : "held", state);
        }
    }
}

void backend_init(void) {
    static bool done;
    if (done) return;
    done = true;
    if (!ui_window()) FATAL("no window\n");
    vk_driver_init();
    create_instance();
#ifdef __ANDROID__
    while (!android_window()) SDL_Delay(50);  // (minimised right at the start: no window until the app comes back)
    void *first = android_window();  // (SDL's: SwapScreens moves the game at the first frame, surface_ready)
    ANativeWindow_acquire((ANativeWindow *)first);
#else
    void *first = NULL;
#endif
    if (!make_surface(first)) {
        if (!vk_driver_custom()) FATAL("SDL_Vulkan_CreateSurface: %s\n", SDL_GetError());
        FATAL("the chosen Vulkan driver (%s) made no surface\n", vk_driver_name());
    }
#ifdef __ANDROID__
    surface_window = first;
#endif
    pick_device();
    create_device();
    vk_exec_init();
    vk_shaders_init();
    vk_fsr_init();  // ([Upscaler] FSR: fsr.c)
    create_swapchain();
#ifdef MHGU_DUAL_SCREEN
    // ([Dual Screen] SecondDisplay: the bottom screen on Android's second display, second_display_android.c; or, test,
    // MHGU_BOTTOM_HUD_TEST: its picture saved in shots/ without one)
    if (!bottom_hud_test_init()) second_display_apply();
#endif
    atexit(exit_handler);
    pthread_t watch;
    if (pthread_create(&watch, NULL, stall_watch, NULL) == 0) pthread_detach(watch);
    SDL_SetAtomicInt(&vk_up, 1);
}

// ================================================================== loading screen
// From backend_init until the game presents its first frame (its own start-up, then the first programs of the shader
// prewarm: seconds of a black window, more on a first run or a slow PC) a thread of its own presents the window image
// with the overlay's loading indicator (runtime/overlay.cpp overlay_loading), about 30 times a second, between the
// game's submissions (under the Vulkan lock; backend_execute submits all it records). Its frames are not counted as
// the game's (g_frames: MHGU_SHOT_AT, the control file's frame counts). MHGU_NO_LOADING_SCREEN=1: none. On Android
// backend_init comes with the mods (services/fs.c), or at the game's nvnDeviceInitialize without any.
static void *loading_thread(void *arg) {
    (void)arg;
    while (!SDL_GetAtomicInt(&vk_up)) SDL_Delay(20);  // (Android: the game's thread starts the renderer)
    uint64_t t0 = plat_now_ns();
    int n = 0;
    for (;;) {
        vk_lock();
        bool game = g_frames != 0;
        if (!game && frame_begin(false, false)) {
            OverlayTarget ot = {g_vk.inst, g_vk.phys, g_vk.dev, g_vk.qfam, g_vk.queue, g_vk.pcache, sc_pass,
                                g_vk.sc_extent.width, g_vk.sc_extent.height};
            overlay_loading(vk_cmd(), &ot);
            if (frame_end(NULL, false, false) && romfs_mods_progress(NULL, NULL)) vk_driver_mods(true);
            n++;
        }
        vk_unlock();
        if (game) break;
        SDL_Delay(33);
    }
    LOG("[vk] loading screen: %d frames, %.1f s until the game's first\n", n, (plat_now_ns() - t0) / 1e9);
    return NULL;
}

void backend_loading_screen(void) {
    if (!g_config.loading_indicator || getenv("MHGU_NO_LOADING_SCREEN")) return;  // ([Performance] LoadingIndicator)
    pthread_t t;
    if (pthread_create(&t, NULL, loading_thread, NULL) == 0) pthread_detach(t);
}
