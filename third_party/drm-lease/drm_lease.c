// The lease of the second panel, its Vulkan surface and its touchscreen (drm_lease.h), on dslease (dslease/, MIT): the
// lease, the connector's mode and panel orientation, the connector linked to the leased CRTC before the surface is made,
// the VK_KHR_display surface, and the touchscreen read on a thread of its own.
#include "drm_lease.h"

#include <dslease.h>
#include <dslease_vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct {
    struct dsl_lease *lease;
    struct dsl_touch_thread *touch;
    uint32_t width, height;
    VkInstance instance;
    VkDisplayKHR display;
} lease_state;

static const char *non_empty(const char *value) { return value && value[0] ? value : NULL; }

// a touch in 0..1 of the device's axes, which run as the panel scans out, as the panel's pixel
static void on_touch(const struct dsl_touch_point *point, void *data) {
    (void)data;
    second_display_touch(point->down, (unsigned)(point->x * (lease_state.width - 1)),
                         (unsigned)(point->y * (lease_state.height - 1)));
}

bool drm_lease_acquire(const char *connector, int rotation, const char *touch_device, DrmLeaseOutput *out) {
    lease_state.lease = dsl_lease_request(non_empty(getenv("GAMESCOPE_WAYLAND_DISPLAY")), non_empty(connector));
    if (!lease_state.lease) return false;
    int fd = dsl_lease_fd(lease_state.lease);
    struct dsl_kms_target target;
    if (dsl_kms_find_target(fd, dsl_lease_connector_id(lease_state.lease), &target) != 0 ||
        dsl_kms_link_connector(fd, &target) != 0) {
        drm_lease_release();
        return false;
    }
    lease_state.width = target.width;
    lease_state.height = target.height;
    out->fd = fd;
    out->connector_id = target.connector_id;
    out->width = target.width;
    out->height = target.height;
    out->rotation = rotation >= 0 ? rotation : target.rotation;
    const char *device = non_empty(touch_device);
    if (device) lease_state.touch = dsl_touch_thread_start(strcmp(device, "auto") ? device : "bottom_touchscreen", on_touch, NULL);
    fprintf(stderr, "drm-lease: second display %ux%u, rotation %d\n", out->width, out->height, out->rotation);
    return true;
}

bool drm_lease_offered(const char *connector) {
    return dsl_lease_offered(non_empty(getenv("GAMESCOPE_WAYLAND_DISPLAY")), non_empty(connector));
}

bool drm_lease_alive(void) { return lease_state.lease && dsl_lease_alive(lease_state.lease); }

void drm_lease_release(void) {
    dsl_touch_thread_stop(lease_state.touch);
    dsl_lease_release(lease_state.lease);
    memset(&lease_state, 0, sizeof(lease_state));
}

VkSurfaceKHR drm_lease_create_surface(VkInstance instance, VkPhysicalDevice phys, const DrmLeaseOutput *output) {
    VkDisplayModeParametersKHR mode;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    lease_state.instance = instance;
    if (dsl_vulkan_create_surface(instance, phys, vkGetInstanceProcAddr, output->fd, output->connector_id,
                                  &lease_state.display, &mode, &surface) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    return surface;
}

void drm_lease_release_display(VkPhysicalDevice phys) {
    dsl_vulkan_release_display(lease_state.instance, phys, vkGetInstanceProcAddr, lease_state.display);
    lease_state.display = VK_NULL_HANDLE;
}
