/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 cerroverb
 *
 * A Vulkan VK_KHR_display surface on a leased connector, for callers that draw the panel with Vulkan instead of
 * dsl_panel_present: src/dsl_vulkan.c. The instance needs VK_KHR_display, VK_EXT_direct_mode_display and
 * VK_EXT_acquire_drm_display. Link the connector first (dsl_kms_link_connector). */
#ifndef DSLEASE_VULKAN_H
#define DSLEASE_VULKAN_H

#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Acquires the connector's display, picks its mode and a plane, and makes the surface. *display and *mode tell what
 * was used (release the display with dsl_vulkan_release_display after the surface is gone). */
VkResult dsl_vulkan_create_surface(VkInstance instance, VkPhysicalDevice physical, PFN_vkGetInstanceProcAddr get_proc,
				   int lease_fd, uint32_t connector_id, VkDisplayKHR *display,
				   VkDisplayModeParametersKHR *mode, VkSurfaceKHR *surface);
void dsl_vulkan_release_display(VkInstance instance, VkPhysicalDevice physical, PFN_vkGetInstanceProcAddr get_proc,
				VkDisplayKHR display);

#ifdef __cplusplus
}
#endif

#endif
