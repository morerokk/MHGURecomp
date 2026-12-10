"""Writes runtime/nvn/vulkan/vk_globals.{h,c}: every Vulkan entry point the Android build calls, as a function pointer.

On Android the renderer is built with VK_NO_PROTOTYPES, so the same code runs on the system driver or on a driver the
player chose (runtime/nvn/vulkan/vk_driver.c). The list is every vk* command named in runtime/, VMA and the FSR sources
the build compiles. Run it again after the renderer starts calling a new one (the Android build then fails to compile
with "use of undeclared identifier vk...").

Usage: vk_globals.py <the Vulkan headers' folder, e.g. $ANDROID_NDK/toolchains/llvm/prebuilt/*/sysroot/usr/include/vulkan>
"""
import glob
import os
import re
import sys

SOURCES = ['runtime/**/*.c', 'runtime/**/*.cpp', 'runtime/**/*.h', 'third_party/vk_mem_alloc/vk_mem_alloc.h',
           'third_party/fsr-vulkan/src/*.c', 'third_party/fsr-vulkan/src/*.cpp',
           'third_party/fsr-vulkan/upstream/ffx-1.1.4/sdk/src/backends/vk/*.cpp']
# (looked up by hand through the driver's vkGetInstanceProcAddr: vk_driver.c)
BY_HAND = {'vkCreateAndroidSurfaceKHR'}
OUT = 'runtime/nvn/vulkan/vk_globals'

HEADER = """// Vulkan entry points as function pointers, so the same code runs on the system driver or on a driver the player put
// in the app's drivers/ folder (Android; see vk_driver.c). Only the calls runtime/ and VMA make are here.
// Written by tools/vk_globals.py.
#pragma once
#include <vulkan/vulkan.h>
#ifdef __cplusplus
extern "C" {
#endif

%s
void vk_globals_resolve(void);
void vk_globals_resolve_instance(VkInstance instance);
void vk_globals_resolve_device(VkDevice device);
#ifdef __cplusplus
}
#endif
"""

SOURCE = """#ifdef VK_NO_PROTOTYPES
// See vk_globals.h (written by tools/vk_globals.py).
#include "vk_globals.h"
#include "vk_driver.h"

%s
static void *proc(VkInstance instance, VkDevice device, const char *name) {
    void *f = NULL;
    if (device && vkGetDeviceProcAddr) f = (void *)vkGetDeviceProcAddr(device, name);
    if (!f && instance && vk_driver_gipa()) f = (void *)vk_driver_gipa()(instance, name);
    if (!f && vk_driver_gipa()) f = (void *)vk_driver_gipa()(VK_NULL_HANDLE, name);
    if (!f && vk_driver_system_gipa()) f = (void *)vk_driver_system_gipa()(instance, name);
    return f;
}
#define R(n) n = (PFN_##n) proc(instance, device, #n)
static void resolve_all(VkInstance instance, VkDevice device) {
%s}

void vk_globals_resolve(void) { resolve_all(VK_NULL_HANDLE, VK_NULL_HANDLE); }
void vk_globals_resolve_instance(VkInstance instance) { vk_driver_set_instance(instance); resolve_all(instance, VK_NULL_HANDLE); }
void vk_globals_resolve_device(VkDevice device) { resolve_all(vk_driver_instance(), device); }

#endif
"""


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    headers = ''.join(open(os.path.join(sys.argv[1], h)).read() for h in ('vulkan_core.h', 'vulkan_android.h'))
    commands = set(re.findall(r'\(VKAPI_PTR \*PFN_(vk\w+)\)', headers))
    used = set()
    for pattern in SOURCES:
        for path in glob.glob(pattern, recursive=True):
            if os.path.basename(path).startswith('vk_globals'):
                continue
            used |= set(re.findall(r'\b(vk[A-Z]\w*)\b', open(path, errors='ignore').read()))
    names = sorted((used & commands) - BY_HAND)
    with open(OUT + '.h', 'w', newline='\n') as f:
        f.write(HEADER % ''.join('extern PFN_%s %s;\n' % (n, n) for n in names))
    with open(OUT + '.c', 'w', newline='\n') as f:
        f.write(SOURCE % (''.join('PFN_%s %s;\n' % (n, n) for n in names), ''.join('    R(%s);\n' % n for n in names)))
    print('vk_globals: %d entry points' % len(names))


if __name__ == '__main__':
    main()
