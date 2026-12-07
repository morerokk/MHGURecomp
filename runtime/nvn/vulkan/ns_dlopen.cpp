// Opening a custom Vulkan driver (Android). A Turnip build is a hardware module, not a loader: it has no surface or
// swapchain code, which the system's libvulkan.so provides. So, like the emulators' driver loaders (libadrenotools, BSD-2:
// third_party/adrenotools), this opens a private copy of the system's libvulkan.so whose driver lookup is redirected to
// the custom .so, in a linker namespace that reaches the platform's libraries. arm64 only: elsewhere (the x86_64
// emulator) it reports "not available" and the caller falls back to a plain dlopen.
#include "ns_dlopen.h"

#if defined(__ANDROID__) && defined(__aarch64__)
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <adrenotools/driver.h>

extern "C" void *vk_ns_dlopen(const char *path, char *err, size_t errsz) {
    const char *hooks = getenv("MHGU_VK_HOOKDIR");  // (the hook libraries, unpacked by MHGUActivity)
    if (!hooks || !*hooks) {
        snprintf(err, errsz, "no hook libraries (MHGU_VK_HOOKDIR)");
        return nullptr;
    }
    std::string p(path);
    size_t slash = p.rfind('/');
    if (slash == std::string::npos) {
        snprintf(err, errsz, "the driver needs a full path");
        return nullptr;
    }
    std::string dir = p.substr(0, slash + 1), name = p.substr(slash + 1);
    void *h = adrenotools_open_libvulkan(RTLD_NOW, ADRENOTOOLS_DRIVER_CUSTOM, nullptr, (std::string(hooks) + "/").c_str(),
                                         dir.c_str(), name.c_str(), nullptr, nullptr);
    if (!h) snprintf(err, errsz, "adrenotools could not open it (%s)", dlerror() ? dlerror() : "no reason given");
    return h;
}
#else
extern "C" void *vk_ns_dlopen(const char *, char *err, size_t errsz) {
    if (errsz) err[0] = 0;
    return nullptr;
}
#endif
