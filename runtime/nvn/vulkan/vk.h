// Vulkan 1.2 backend for the NVN layer (with a path for Vulkan 1.1 devices: g_vk.api11). Baseline: what an AMD GCN card with a 2020 driver offers (see
// docs/STATUS.md): no dynamic rendering, no synchronization2, no extended dynamic state, no push descriptors.
// Files: device.c (instance, device, swapchain, presentation), textures.c (images, change-detected uploads from
// guest memory, views, samplers), shaders.c (GLSL -> SPIR-V, reflection, built-in shaders), exec.c (command lists:
// render passes, draws, clears, copies, compute). Structure and behaviour follow LAS Recomp's Vulkan backend.
//
// Synchronisation model: every image lives in VK_IMAGE_LAYOUT_GENERAL, and a full memory barrier separates render
// passes, copies and dispatches. Render passes are VkRenderPass objects (cached by attachment formats; LOAD / STORE,
// GENERAL in and out) with framebuffers cached by their views. Pipelines bake all state but viewport, scissor, depth
// bias, blend constants and stencil masks / reference. Submissions are numbered; a timeline semaphore signals each
// number, which is what NVN fences (renderer_fence_seq / renderer_wait_seq) wait for. Without timeline semaphores a
// fence per submission keeps the same numbers (g_vk.fences, exec.c).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#ifdef VK_NO_PROTOTYPES
#include "vk_globals.h"   // (vk_globals.c: the entry points, from the system driver or the chosen one)
#endif
#if __has_include(<vma/vk_mem_alloc.h>)
#include <vma/vk_mem_alloc.h>
#else
#include <vk_mem_alloc.h>
#endif

#include "../../config.h"
#include "../nvn.h"
#include "../maxwell/shader.h"

// The most window images a swapchain may have. Android's swapchain makes more than asked for (it adds the compositor's
// spare buffers to minImageCount): 8 was too few on a Mali-G57 (Helio G100), whose image 8 then had no framebuffer.
#define SC_MAX 16

#define VK_CHECK(x) do { VkResult r_ = (x); if (r_ == VK_ERROR_DEVICE_LOST) vk_lost_report("device lost"); \
                         if (r_ != VK_SUCCESS) FATAL("%s failed: %d (%s:%d)\n", #x, r_, __FILE__, __LINE__); } while (0)
void vk_lost_report(const char *what);  // (gpusteps.c)

typedef struct {
    VkInstance inst;
    VkPhysicalDevice phys;
    VkDevice dev;
    VkQueue queue;
    uint32_t qfam;
    VmaAllocator vma;
    VkPhysicalDeviceProperties props;
    VkPipelineCache pcache;
    VkSemaphore timeline;      // value = last completed submission number
    // (from the driver: Android 10 and 11's libvulkan.so has no Vulkan 1.2 functions, whatever the driver supports, and
    // importing one stops the game from starting)
    PFN_vkGetSemaphoreCounterValue get_semaphore_counter;
    PFN_vkWaitSemaphores wait_semaphores;
    bool api11;                // a device below Vulkan 1.2 (or MHGU_VK11=1): no 1.2 structures, SPIR-V 1.3, no FSR
    bool fences;               // no timeline semaphores (always with api11): exec.c numbers submissions with fences
    bool no_poll;              // (with fences) never ask the driver whether work is done: a thread waits (exec.c)
    bool bias_sync;            // RADV: a barrier where a depth-only pass's program / polygon offset / polygon state changes (exec.c draw)
    bool no_mirror_clamp;      // api11 without VK_KHR_sampler_mirror_clamp_to_edge: textures.c mirrors and repeats
    VkCommandPool pool;        // render thread only
    bool divisor, demote, custom_border, depth_clamp, stencil_export, sample_shading;
    float max_aniso;           // samplers' anisotropy limit: 1 without the samplerAnisotropy feature (textures.c vk_sampler)
    // VK_EXT_depth_bias_control (exec.c): a DEPTH24_STENCIL8 the GPU makes as D32_SFLOAT_S8_UINT (AMD) gets the game's
    // polygon offsets in D24 steps, as on the Switch; without it the float format's steps can be smaller and decals flicker
    // (a Vulkan header older than 1.3.268 has no such extension: never set then)
#ifdef VK_EXT_depth_bias_control
    PFN_vkCmdSetDepthBias2EXT set_depth_bias2;
#else
    void *set_depth_bias2;
#endif
    bool bc;                   // textureCompressionBC (MHGU_NO_BC=1: off, as phone GPUs report; textures.c decodes BC)
    bool astc;                 // textureCompressionASTC_LDR enabled (off in compatibility mode: textures.c decodes ASTC)
    volatile uint32_t msaa;    // samples for the 3D scene's passes (settings MSAA, as far as the GPU allows): 1 = off
    uint32_t msaa_counts;      // the sample counts MSAA can use (bits 2, 4, 8)
    bool fsr_fp16, fsr_storage_wo_format;  // FSR (fsr.c): shaderFloat16 / shaderStorageImageWriteWithoutFormat enabled
    bool fg_features;  // FG (framegen.c): everything its shaders declare is enabled
    // window
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkFormat sc_format;
    VkExtent2D sc_extent;
    uint32_t sc_count;
    VkImage sc_images[SC_MAX];
    VkImageView sc_views[SC_MAX];
} VkG;
extern VkG g_vk;

// One lock for everything that records or submits (the game may submit from more than one thread).
void vk_lock(void);
void vk_unlock(void);

// exit() has begun (set by device.c's atexit handler): driver calls are no longer safe, the process leaves
// through _exit. Late guest threads park at vk_lock and drop their GPU waits.
bool vk_exiting(void);

// ---- submissions (exec.c)
// Work is recorded into the current command buffer; uploads go into a separate one that runs first.
VkCommandBuffer vk_cmd(void);         // current command buffer (outside any render pass unless exec.c began one)
VkCommandBuffer vk_upload_cmd(void);  // upload command buffer of the pending submission
uint64_t vk_pending_seq(void);        // number the pending submission will get
uint64_t vk_completed_seq(void);
void vk_wait_seq(uint64_t seq);
// (FG: the pacer presents without the Vulkan lock) around every use of g_vk.queue (device.c)
void vk_queue_lock(void);
void vk_queue_unlock(void);
bool vk_present_is_fifo(void);  // (device.c) the swapchain shows every picture presented
void vk_full_barrier(VkCommandBuffer cb);
void vk_end_pass(void);

// ---- step markers: which step the GPU was in when the device was lost (gpusteps.c; on in compatibility mode)
extern bool g_vk_steps;
void vk_steps_init(bool on);
void vk_step_(VkCommandBuffer cb, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void vk_step_upload_(VkCommandBuffer cb);
void vk_step_draw_(const uint64_t chash[2], uint32_t count, uint32_t inst);
void vk_steps_end_(VkCommandBuffer cb);
void vk_steps_sent_(uint64_t seq);
bool vk_steps_lost_test_(void);
#define vk_step(cb, ...) do { if (g_vk_steps) vk_step_(cb, __VA_ARGS__); } while (0)

// Barriers name every stage and access type explicitly: AMD's 2020 Windows driver for GCN1 (R9 200) does not flush the
// colour-attachment cache for a barrier that only says ALL_COMMANDS / MEMORY_WRITE, so later passes read stale 8x8
// tiles of the image just rendered (the light-shaft "triangle" and blocky bloom shimmer).
#define VK_STAGES_ALL                                                                                                     \
    (VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |     \
     VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | \
     VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |                           \
     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT)
#define VK_ACCESS_ALL_WRITES                                                                                         \
    (VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | \
     VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT)
#define VK_ACCESS_ALL                                                                                                     \
    (VK_ACCESS_ALL_WRITES | VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |                            \
     VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT |               \
     VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT |                       \
     VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT)
void vk_submit_extra(VkSemaphore wait, VkSemaphore signal);  // submit (with binary semaphores for presentation)

// Transient GPU-visible memory that lives until the submission it was allocated for completes.
typedef struct { VkBuffer buf; uint64_t off; void *ptr; } VkSpan;
VkSpan vk_transient(uint64_t size, uint64_t align);
VkSpan vk_transient_copy(const void *data, uint64_t size, uint64_t align);
VkSpan vk_staging(uint64_t size, uint64_t align);  // the same, only for the GPU to copy from (vkCmdCopyBuffer...)
VkSpan vk_staging_copy(const void *data, uint64_t size, uint64_t align);
VkSpan vk_readback(uint64_t size);  // host-cached GPU -> CPU staging (read right after the copy completes)
VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout layout);

// Render passes / framebuffers (exec.c): all attachments LOAD / STORE in GENERAL layout (samples > 1, MSAA: in the
// attachment layouts). depth: the depth/stencil format (UNDEFINED: none).
VkRenderPass vk_render_pass(const VkFormat *color, uint32_t ncolor, VkFormat depth, uint32_t samples);
VkFormat vk_depth24_stencil8(void);  // the format DEPTH24_STENCIL8 is made as (D32_SFLOAT_S8_UINT on AMD)
VkFramebuffer vk_framebuffer(VkRenderPass rp, const VkImageView *views, uint32_t n, uint32_t w, uint32_t h);
void vk_framebuffers_forget_view(VkImageView v);  // (textures.c: a view is going away)

// ---- textures (textures.c)
typedef struct TexBackend {
    VkImage image;
    VmaAllocation mem;
    VkFormat format;
    VkImageViewType base_type;
    uint32_t width, height, depth, layers, levels, samples;
    float sx, sy;  // resolution scaling: width / the guest's width (and height), 1 for images made at the guest's size
                   // (0 for the renderer's own images: treated as 1). textures.c tex_scalable
    VkImageAspectFlags aspect;
    bool gpu_owned, uploaded, dynamic;
    uint64_t data_hash, sample_hash, checked_frame, full_frame;
    uint32_t wgen;       // page write tracking generation at the last upload check
    bool presented;
    void *pending_rgba;  // host-produced pixels waiting to be uploaded on the render thread
    uint32_t pending_w, pending_h, pending_stride;
    uint8_t astc_bw, astc_bh;  // ASTC without GPU support: decoded to RGBA8 on upload (runtime/nvn/astc.c)
    bool astc_srgb;
    uint8_t bcn;               // BC without GPU support (BCN_*): decoded on upload (runtime/nvn/bcn.c)
    struct TexBackend *ms;  // MSAA: the multisampled image this one is rendered through (textures.c vk_tex_ms)
    bool ms_valid;          // ms holds this image's contents (its last write was a pass through ms)
    bool ms_dirty;          // ms is newer than this image: resolved when this one is next read (exec.c vk_ms_resolve)
    VkFormat ms_fmt;        // the format ms is rendered as
    uint8_t wide;           // WIDE_*: RGBA16 UNORM (SmoothGradients) or RGBA16F (native HDR, hdr.c) standing in for the
                            // game's RGBA8 render target (textures.c vk_rt_widen)
    uint64_t ms_models;     // (colour) the frame 3D models (depth-writing draws) were last drawn into this image, once
                            // a pass without MSAA did (g_present_count; menus: exec.c ms_expand), 0 none lately
} TexBackend;

bool vk_wide_rt_on(void);  // (textures.c) RGBA8 render targets as RGBA16 UNORM ([Graphics] SmoothGradients)
enum { WIDE_NONE, WIDE_UNORM16, WIDE_FLOAT16 };
void vk_rt_widen(NvnTexture *t, int wide);  // WIDE_* (exec.c begin_pass, outside a render pass)
static inline VkFormat vk_wide_format(int wide) {
    return wide == WIDE_FLOAT16 ? VK_FORMAT_R16G16B16A16_SFLOAT : wide == WIDE_UNORM16 ? VK_FORMAT_R16G16B16A16_UNORM
                                                                                     : VK_FORMAT_R8G8B8A8_UNORM;
}
// Images of a compressed format the GPU lacks (ASTC on desktop, BC on phones) hold decoded texels: blocks
// (row-major, w x h texels' worth) -> w*h texels of vk_tex_texel_size bytes, tightly packed.
static inline bool vk_tex_decoded(const TexBackend *b) { return b->astc_bw || b->bcn; }
uint32_t vk_tex_texel_size(const TexBackend *b);
void vk_tex_decode(const TexBackend *b, const uint8_t *blocks, uint32_t w, uint32_t h, uint8_t *out);

TexBackend *vk_tex(NvnTexture *t, bool for_render);  // backend image (uploads CPU contents unless for_render)
// Resolution scaling (textures.c): b's image is larger than the guest's texture (b->sx / b->sy above 1)
static inline bool vk_tex_scaled(const TexBackend *b) { return b && b->sx > 1.0f; }
static inline float vk_tex_sx(const TexBackend *b) { return b && b->sx > 0.0f ? b->sx : 1.0f; }
static inline float vk_tex_sy(const TexBackend *b) { return b && b->sy > 0.0f ? b->sy : 1.0f; }
VkFormat vk_format(uint32_t nvn_format);
bool vk_format_alpha_one(uint32_t nvn_format);
bool renderer_format_is_depth(uint32_t f);
bool renderer_format_has_stencil(uint32_t f);
void renderer_mark_gpu_owned(NvnTexture *t);
void renderer_mark_dynamic(NvnTexture *t);  // its CPU-written contents change often: checked every frame
// View of t (optionally through an NVN texture view) for rendering or sampling.
VkImageView vk_view(NvnTexture *t, const NvnTextureView *v, bool has_view, bool render, int want_textype);
VkImageView vk_image_view(TexBackend *b, VkImageViewType type, VkFormat fmt, uint32_t lv0, uint32_t nlv, uint32_t ly0,
                          uint32_t nly, VkComponentMapping sw, VkImageAspectFlags aspect);
VkImageView vk_dummy_view(int textype);
TexBackend *vk_tex_ms(TexBackend *b, uint32_t samples);  // b's multisampled companion (created on first use)
TexBackend *vk_tex_ms_readable(TexBackend *m);  // a sampled copy for its resolve
void vk_ms_resolve(TexBackend *b);  // (exec.c) b up to date with its multisampled companion before b is read
VkSampler vk_sampler(NvnSamplerDesc *d, bool raise_aniso);  // raise_aniso: [Graphics] AnisotropicFiltering applies (3D draws)
VkSampler vk_default_sampler(bool linear);
void vk_image_init_layout(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect);
// Destruction once every submission that may use the object has completed.
void vk_defer_image(VkImage img, VmaAllocation mem);
void vk_defer_view(VkImageView v);
void vk_defer_framebuffer(VkFramebuffer f);
void vk_defer_buffer(VkBuffer b, VmaAllocation mem);
void vk_collect_dead(void);
void vk_views_forget(TexBackend *b);  // drop (deferred) the cached views of an image being replaced
uint64_t vk_frame_counter(void);
// Guest memory [addr, addr + size) (guest addresses) changed since generation `since`? 0 no, 1 yes, -1 unknown.
int vk_pages_changed(uint64_t addr, uint64_t size, uint32_t since, uint32_t *now);

// ---- shaders (shaders.c)
VkShaderModule vk_compile_glsl(const char *src, int stage, const char *name);  // NULL on failure (logged)
VkShaderModule vk_builtin_shader(const char *name);  // internal shaders (clear, present)
const char *vk_builtin_source(const char *name);     // (the GLSL of one)

// ---- device / window (device.c)
bool vk_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h);  // true: written
