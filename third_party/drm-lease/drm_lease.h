// The lease and the surface on the leased panel, for runtime/nvn/vulkan/second_display_drmlease.c: drm_lease.c, on dslease
// (dslease/, MIT).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int fd;                 // the lease: stays open until drm_lease_release
    uint32_t connector_id;
    uint32_t width, height; // the panel's mode, as the panel scans it out
    int rotation;           // degrees: MHGU_SECOND_DISPLAY_ROTATION, else the connector's panel orientation
} DrmLeaseOutput;

// Asks the compositor at GAMESCOPE_WAYLAND_DISPLAY (else WAYLAND_DISPLAY) for a connector (NULL or "": the first one it
// offers). Waits up to 2 s for each of the compositor's answers, so it runs on second_display_drmlease.c's thread.
// rotation: -1 for the connector's panel orientation. touch_device: NULL or "" reads no touch, otherwise an evdev device name or
// "auto" (bottom_touchscreen).
bool drm_lease_acquire(const char *connector, int rotation, const char *touch_device, DrmLeaseOutput *out);
// Would drm_lease_acquire find that connector? Asks the compositor without leasing (blocks as drm_lease_acquire can).
bool drm_lease_offered(const char *connector);
bool drm_lease_alive(void);  // reads the compositor's events without waiting, false once the lease has ended
void drm_lease_release(void);

// The VK_KHR_display surface on the leased connector: VK_NULL_HANDLE on failure (logged). The instance has VK_KHR_display,
// VK_EXT_direct_mode_display and VK_EXT_acquire_drm_display.
VkSurfaceKHR drm_lease_create_surface(VkInstance instance, VkPhysicalDevice phys, const DrmLeaseOutput *output);
void drm_lease_release_display(VkPhysicalDevice phys);  // gives back what drm_lease_create_surface acquired

// The touch reader's thread: a finger at panel pixel x, y, or lifted. Defined by the caller (second_display_drmlease.c).
void second_display_touch(bool down, unsigned x, unsigned y);

#ifdef __cplusplus
}
#endif
