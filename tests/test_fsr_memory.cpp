// Memory type selection of the FidelityFX Vulkan backend, on RADV's type list for a TMZ-capable APU (#529).
#include <cassert>
#include <cstdlib>
#include <vulkan/vulkan.h>

uint32_t findMemoryTypeIndex(VkPhysicalDevice, VkMemoryRequirements, VkMemoryPropertyFlags, VkBool32, VkMemoryPropertyFlags&);

static constexpr VkMemoryPropertyFlags LOCAL = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, PROT = VK_MEMORY_PROPERTY_PROTECTED_BIT,
    HOST = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
    CACHED = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
// Mesa 26.3 radv_physical_device_init_mem_types (every second of a pair is 32-bit only)
static constexpr VkMemoryPropertyFlags types[] = {LOCAL, LOCAL, HOST, LOCAL | HOST, LOCAL | HOST, HOST | CACHED, HOST | CACHED,
                                                  LOCAL | PROT, LOCAL | PROT, LOCAL | PROT, LOCAL | PROT, PROT, PROT};
static constexpr uint32_t bits_32 = 1u << 1 | 1u << 4 | 1u << 6 | 1u << 8 | 1u << 10 | 1u << 12;

extern "C" VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* p) {
    *p = {};
    for (VkMemoryPropertyFlags flags : types) p->memoryTypes[p->memoryTypeCount++].propertyFlags = flags;
}

#ifdef _WIN32
// MinGW's linker wants every function the backend names, also in the parts --gc-sections then drops: stand-ins, never called.
#define UNUSED(name) extern "C" void unused_##name() __asm__(#name); extern "C" void unused_##name() { abort(); }
UNUSED(ffxBreadcrumbsAppendList) UNUSED(ffxGetPermutationBlobByIndex) UNUSED(ffxIsWave64) UNUSED(ffxVkPortableNoteError)
UNUSED(vkCreateBuffer) UNUSED(vkEnumerateDeviceExtensionProperties) UNUSED(vkGetDeviceProcAddr) UNUSED(vkGetPhysicalDeviceFeatures)
UNUSED(vkGetPhysicalDeviceFeatures2) UNUSED(vkGetPhysicalDeviceProperties) UNUSED(vkGetPhysicalDeviceProperties2)
#endif

int main() {
    int device;
    VkMemoryRequirements req{};
    req.memoryTypeBits = ((1u << (sizeof types / sizeof *types)) - 1) & ~bits_32;
    VkMemoryPropertyFlags got = 0;
    auto find = [&](VkMemoryPropertyFlags want) {
        return findMemoryTypeIndex(reinterpret_cast<VkPhysicalDevice>(&device), req, want, VK_FALSE, got);
    };
    assert(find(LOCAL) == 0 && got == LOCAL);
    assert(find(LOCAL | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 3);
    assert(find(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 2);
    req.memoryTypeBits = 1u << 7;
    assert(find(LOCAL) == UINT32_MAX);
}
