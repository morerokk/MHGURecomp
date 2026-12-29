// Choosing a Vulkan driver on Android (see vk_driver.c). On other platforms every call keeps the system driver.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

// Reads the choice (`MHGU_VK_DRIVER`, else vulkan_driver.txt) and opens it. False: use the system driver - no choice,
// a driver that couldn't be opened (logged, and the choice kept), or a start after one that died on the driver (the
// startup guard, driver_recovery.c: the system driver, and the choice forgotten).
bool vk_driver_init(void);
bool vk_driver_custom(void);
const char *vk_driver_name(void);

// The game's first frame was presented: the chosen driver works, so the startup guard's marker goes (device.c calls it
// with that frame).
void vk_driver_presented(void);

// The mods are being applied and the loading screen has shown a frame (device.c), or they are done (fs.c): the marker is
// away in between. That can take minutes, and an app closed by an impatient player, or by Android, is not the driver's
// doing. Back afterwards, for the game's own first frame.
void vk_driver_mods(bool applying);

PFN_vkGetInstanceProcAddr vk_driver_gipa(void);
PFN_vkGetInstanceProcAddr vk_driver_system_gipa(void);

void vk_driver_set_instance(VkInstance instance);
VkInstance vk_driver_instance(void);

// The instance extensions a custom driver needs on Android (surface + android surface), and the surface itself.
const char *const *vk_driver_instance_extensions(uint32_t *count);
bool vk_driver_create_surface(VkInstance instance, void *window, VkSurfaceKHR *surface);
void vk_driver_destroy_surface(VkInstance instance, VkSurfaceKHR surface);
