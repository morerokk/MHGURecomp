// Frame generation ([Upscaler] FrameGeneration = Light or FSR, with FSR on): runtime/nvn/vulkan/framegen.c. The hook points
// in fsr.c, exec.c and device.c are marked "FG:"; with it off the game is drawn as without them.
#pragma once
#include "vk.h"

extern bool g_fg_on;  // on and possible (vk_fg_init; off again only if something fails): blended 3D draws write no depth

// What one presented frame gives frame generation (fsr.c vk_fsr_present).
typedef struct {
    bool valid;                  // a 3D scene went through the upscaler and every picture below is this frame's
    bool reset;                  // the upscaler reset its history (a cut, the first scene frame)
    TexBackend *color;           // the picture presented (output size)
    TexBackend *hudless;         // the same picture without the HUD (the game's final draw done again without it)
    TexBackend *depth, *motion;  // render size: R32F depth, RG32F motion vectors (render pixels, without jitter)
    uint32_t rw, rh;
    float jitter[2], cam_near, cam_far, fovy, eye[3], right[3], up[3], forward[3];
} FgFrame;

void vk_fg_init(uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh);  // fsr.c vk_fsr_init: FSR is on
void vk_fg_frame(const FgFrame *f);  // fsr.c, at each present

// device.c backend_present, in this order:
void vk_fg_tick(void);                   // once per present, as it arrives: the game's frame interval
void vk_fg_set_spare(int n);              // the swapchain's images beyond its minimum (device.c create_swapchain)
bool vk_fg_idle(void);                   // no picture is with the pacer
void vk_fg_flush(void);                  // waits until every paced picture is presented (before the swapchain is remade)
void vk_fg_wait_room(void);              // waits until at most one paced pair is left (before a generated frame)
TexBackend *vk_fg_generate(void);        // records the generated picture; NULL: none to show this frame
void vk_fg_after_present(void);          // (MHGU_FG_DUMP, the log)
// Hands a finished window image to the pacer (generated: with its submission; else 0).
void vk_fg_pace_present(VkSwapchainKHR swapchain, uint32_t image, VkSemaphore wait, uint64_t seq, bool generated);
// vkAcquireNextImageKHR, sharing the swapchain with the pacer.
VkResult vk_fg_acquire(VkSwapchainKHR swapchain, VkSemaphore signal, uint32_t *image);
bool vk_fg_swapchain_stale(void);        // a paced present found the swapchain out of date (read once)
