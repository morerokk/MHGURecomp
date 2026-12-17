/* SPDX-License-Identifier: MIT AND BSL-1.0 AND Apache-2.0
 * Copyright (c) 2026 cerroverb
 *
 * A VK_KHR_display surface on a leased connector. Ported from:
 * - Monado (BSL-1.0, Copyright 2019, Collabora, Ltd.), https://gitlab.freedesktop.org/monado/monado, commit
 *   94407f6679c6760b4e10be4429c569e994ed40f8 (read from the GitHub mirror shinyquagsire23/monado):
 *   src/xrt/compositor/main/comp_window_direct_wayland.c (vkGetDrmDisplayEXT, vkAcquireDrmDisplayEXT) and
 *   comp_window_direct.c (choose_best_vk_mode_auto). LICENSES/BSL-1.0.txt.
 * - vkcube (Apache-2.0, Copyright (c) 2015-2019 The Khronos Group Inc., Valve Corporation, LunarG, Inc.),
 *   https://github.com/KhronosGroup/Vulkan-Tools, cube/cube.c demo_create_display_surface, commit
 *   f1598c17c9e3ad6375e03f44425281dac635df55: the plane search, the alpha mode, the surface's create info.
 *   LICENSES/Apache-2.0.txt. Changed: errors returned instead of asserts and exit, every mode listed (vkcube takes the
 *   first), entry points from the caller's vkGetInstanceProcAddr. */
#include "dslease_vulkan.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#define LOG(...) fprintf(stderr, "dslease: " __VA_ARGS__)

struct display_calls {
	PFN_vkGetDrmDisplayEXT get_drm_display;
	PFN_vkAcquireDrmDisplayEXT acquire_drm_display;
	PFN_vkGetDisplayModePropertiesKHR get_mode_properties;
	PFN_vkGetPhysicalDeviceDisplayPlanePropertiesKHR get_plane_properties;
	PFN_vkGetDisplayPlaneSupportedDisplaysKHR get_plane_supported_displays;
	PFN_vkGetDisplayPlaneCapabilitiesKHR get_plane_capabilities;
	PFN_vkCreateDisplayPlaneSurfaceKHR create_display_plane_surface;
};

static bool load_calls(VkInstance instance, PFN_vkGetInstanceProcAddr get_proc, struct display_calls *vk)
{
	vk->get_drm_display = (PFN_vkGetDrmDisplayEXT)get_proc(instance, "vkGetDrmDisplayEXT");
	vk->acquire_drm_display = (PFN_vkAcquireDrmDisplayEXT)get_proc(instance, "vkAcquireDrmDisplayEXT");
	vk->get_mode_properties = (PFN_vkGetDisplayModePropertiesKHR)get_proc(instance, "vkGetDisplayModePropertiesKHR");
	vk->get_plane_properties = (PFN_vkGetPhysicalDeviceDisplayPlanePropertiesKHR)get_proc(
		instance, "vkGetPhysicalDeviceDisplayPlanePropertiesKHR");
	vk->get_plane_supported_displays =
		(PFN_vkGetDisplayPlaneSupportedDisplaysKHR)get_proc(instance, "vkGetDisplayPlaneSupportedDisplaysKHR");
	vk->get_plane_capabilities =
		(PFN_vkGetDisplayPlaneCapabilitiesKHR)get_proc(instance, "vkGetDisplayPlaneCapabilitiesKHR");
	vk->create_display_plane_surface =
		(PFN_vkCreateDisplayPlaneSurfaceKHR)get_proc(instance, "vkCreateDisplayPlaneSurfaceKHR");
	return vk->get_drm_display && vk->acquire_drm_display && vk->get_mode_properties && vk->get_plane_properties &&
	       vk->get_plane_supported_displays && vk->get_plane_capabilities && vk->create_display_plane_surface;
}

/* Monado choose_best_vk_mode_auto: the most pixels, then the highest refresh rate. */
static int choose_best_mode(const VkDisplayModePropertiesKHR *mode_properties, int mode_count)
{
	int best_index = 0;
	for (int i = 1; i < mode_count; i++) {
		const VkDisplayModeParametersKHR *current = &mode_properties[i].parameters;
		const VkDisplayModeParametersKHR *best = &mode_properties[best_index].parameters;
		uint64_t best_pixels = (uint64_t)best->visibleRegion.width * best->visibleRegion.height;
		uint64_t pixels = (uint64_t)current->visibleRegion.width * current->visibleRegion.height;
		if (pixels > best_pixels || (pixels == best_pixels && current->refreshRate > best->refreshRate))
			best_index = i;
	}
	return best_index;
}

static VkResult find_mode(const struct display_calls *vk, VkPhysicalDevice physical, VkDisplayKHR display,
			  VkDisplayModePropertiesKHR *mode)
{
	uint32_t mode_count = 0;
	VkResult ret = vk->get_mode_properties(physical, display, &mode_count, NULL);
	if (ret != VK_SUCCESS || mode_count == 0)
		return ret != VK_SUCCESS ? ret : VK_ERROR_INITIALIZATION_FAILED;
	VkDisplayModePropertiesKHR *modes = calloc(mode_count, sizeof(*modes));
	if (!modes)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	ret = vk->get_mode_properties(physical, display, &mode_count, modes);
	if (ret == VK_SUCCESS || ret == VK_INCOMPLETE) {
		*mode = modes[choose_best_mode(modes, (int)mode_count)];
		ret = VK_SUCCESS;
	}
	free(modes);
	return ret;
}

/* vkcube demo_create_display_surface: the first plane not bound to another display that supports this one. */
static VkResult find_plane(const struct display_calls *vk, VkPhysicalDevice physical, VkDisplayKHR display,
			   uint32_t *plane_index, uint32_t *stack_index)
{
	uint32_t plane_count = 0;
	VkResult ret = vk->get_plane_properties(physical, &plane_count, NULL);
	if (ret != VK_SUCCESS || plane_count == 0)
		return ret != VK_SUCCESS ? ret : VK_ERROR_INITIALIZATION_FAILED;
	VkDisplayPlanePropertiesKHR *plane_props = calloc(plane_count, sizeof(*plane_props));
	if (!plane_props)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	ret = vk->get_plane_properties(physical, &plane_count, plane_props);
	bool found_plane = false;
	for (uint32_t i = 0; ret == VK_SUCCESS && i < plane_count && !found_plane; i++) {
		if (plane_props[i].currentDisplay != VK_NULL_HANDLE && plane_props[i].currentDisplay != display)
			continue;
		uint32_t supported_count = 0;
		if (vk->get_plane_supported_displays(physical, i, &supported_count, NULL) != VK_SUCCESS || !supported_count)
			continue;
		VkDisplayKHR *supported_displays = calloc(supported_count, sizeof(*supported_displays));
		if (supported_displays &&
		    vk->get_plane_supported_displays(physical, i, &supported_count, supported_displays) == VK_SUCCESS) {
			for (uint32_t j = 0; j < supported_count && !found_plane; j++)
				found_plane = supported_displays[j] == display;
		}
		free(supported_displays);
		if (found_plane) {
			*plane_index = i;
			*stack_index = plane_props[i].currentStackIndex;
		}
	}
	free(plane_props);
	if (ret == VK_SUCCESS && !found_plane) {
		LOG("no plane is compatible with the leased display\n");
		ret = VK_ERROR_INITIALIZATION_FAILED;
	}
	return ret;
}

/* vkcube demo_create_display_surface: the first supported alpha mode in its order. */
static VkDisplayPlaneAlphaFlagBitsKHR choose_alpha(VkDisplayPlaneAlphaFlagsKHR supported)
{
	static const VkDisplayPlaneAlphaFlagBitsKHR alpha_modes[4] = {
		VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR,
		VK_DISPLAY_PLANE_ALPHA_GLOBAL_BIT_KHR,
		VK_DISPLAY_PLANE_ALPHA_PER_PIXEL_BIT_KHR,
		VK_DISPLAY_PLANE_ALPHA_PER_PIXEL_PREMULTIPLIED_BIT_KHR,
	};
	for (int i = 0; i < 4; i++)
		if (supported & alpha_modes[i])
			return alpha_modes[i];
	return VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR;
}

VkResult dsl_vulkan_create_surface(VkInstance instance, VkPhysicalDevice physical, PFN_vkGetInstanceProcAddr get_proc,
				   int lease_fd, uint32_t connector_id, VkDisplayKHR *display,
				   VkDisplayModeParametersKHR *mode, VkSurfaceKHR *surface)
{
	struct display_calls vk;
	if (!load_calls(instance, get_proc, &vk)) {
		LOG("the Vulkan instance lacks VK_KHR_display or VK_EXT_acquire_drm_display\n");
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	}
	/* Monado comp_window_direct_wayland_create_surface */
	VkResult ret = vk.get_drm_display(physical, lease_fd, connector_id, display);
	if (ret != VK_SUCCESS) {
		LOG("vkGetDrmDisplayEXT failed: %d\n", ret);
		return ret;
	}
	ret = vk.acquire_drm_display(physical, lease_fd, *display);
	if (ret != VK_SUCCESS) {
		LOG("vkAcquireDrmDisplayEXT failed: %d\n", ret);
		return ret;
	}
	VkDisplayModePropertiesKHR mode_props;
	uint32_t plane_index = 0, stack_index = 0;
	if ((ret = find_mode(&vk, physical, *display, &mode_props)) != VK_SUCCESS ||
	    (ret = find_plane(&vk, physical, *display, &plane_index, &stack_index)) != VK_SUCCESS)
		return ret;
	VkDisplayPlaneCapabilitiesKHR plane_caps = {0};
	vk.get_plane_capabilities(physical, mode_props.displayMode, plane_index, &plane_caps);
	VkDisplaySurfaceCreateInfoKHR create_info = {
		.sType = VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR,
		.displayMode = mode_props.displayMode,
		.planeIndex = plane_index,
		.planeStackIndex = stack_index,
		.transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
		.alphaMode = choose_alpha(plane_caps.supportedAlpha),
		.globalAlpha = 1.0f,
		.imageExtent = mode_props.parameters.visibleRegion,
	};
	*mode = mode_props.parameters;
	ret = vk.create_display_plane_surface(instance, &create_info, NULL, surface);
	if (ret != VK_SUCCESS)
		LOG("vkCreateDisplayPlaneSurfaceKHR failed: %d\n", ret);
	return ret;
}

/* No source: VK_EXT_direct_mode_display's release of what vkAcquireDrmDisplayEXT took. */
void dsl_vulkan_release_display(VkInstance instance, VkPhysicalDevice physical, PFN_vkGetInstanceProcAddr get_proc,
				VkDisplayKHR display)
{
	PFN_vkReleaseDisplayEXT release = (PFN_vkReleaseDisplayEXT)get_proc(instance, "vkReleaseDisplayEXT");
	if (release && display != VK_NULL_HANDLE)
		release(physical, display);
}
