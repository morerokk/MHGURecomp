// Vulkan textures: NVN formats, images, change-detected uploads from guest memory, views and samplers. Ported from
// LAS Recomp's runtime/nvn/vulkan/textures.c (without its output scaling and texture patches); guest addresses go
// through G2H.
#include <float.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "vk.h"
#include "../astc.h"
#include "../bcn.h"

// ================================================================== formats
typedef struct { VkFormat vf; uint8_t expand_rgb, alpha_one; } VkFmt;

// DEPTH24_STENCIL8 as itself where the GPU has it for everything the game does with depth (NVIDIA, Intel); AMD has
// no D24S8 attachments: D32_SFLOAT_S8_UINT there. MHGU_VK_D24=0: always D32S8.
static VkFormat depth24_stencil8(void) {
    static VkFormat f;
    if (!f) {
        const char *e = getenv("MHGU_VK_D24");
        VkFormatProperties p;
        vkGetPhysicalDeviceFormatProperties(g_vk.phys, VK_FORMAT_D24_UNORM_S8_UINT, &p);
        VkFormatFeatureFlags want = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                    VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
                                    VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
        bool ok = (p.optimalTilingFeatures & want) == want && !(e && !atoi(e));
        f = ok ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
        LOG("[vk] depth24 stencil8: %s\n", ok ? "D24_UNORM_S8_UINT" : "D32_SFLOAT_S8_UINT");
    }
    return f;
}
VkFormat vk_depth24_stencil8(void) { return depth24_stencil8(); }

static VkFmt fmt_of(uint32_t f) {
    switch (f) {
    case 0x01: return (VkFmt){VK_FORMAT_R8_UNORM};
    case 0x02: return (VkFmt){VK_FORMAT_R8_SNORM};
    case 0x03: return (VkFmt){VK_FORMAT_R8_UINT};
    case 0x04: return (VkFmt){VK_FORMAT_R8_SINT};
    case 0x05: return (VkFmt){VK_FORMAT_R16_SFLOAT};
    case 0x06: return (VkFmt){VK_FORMAT_R16_UNORM};
    case 0x07: return (VkFmt){VK_FORMAT_R16_SNORM};
    case 0x08: return (VkFmt){VK_FORMAT_R16_UINT};
    case 0x09: return (VkFmt){VK_FORMAT_R16_SINT};
    case 0x0A: return (VkFmt){VK_FORMAT_R32_SFLOAT};
    case 0x0B: return (VkFmt){VK_FORMAT_R32_UINT};
    case 0x0C: return (VkFmt){VK_FORMAT_R32_SINT};
    case 0x0D: return (VkFmt){VK_FORMAT_R8G8_UNORM};
    case 0x0E: return (VkFmt){VK_FORMAT_R8G8_SNORM};
    case 0x0F: return (VkFmt){VK_FORMAT_R8G8_UINT};
    case 0x10: return (VkFmt){VK_FORMAT_R8G8_SINT};
    case 0x11: return (VkFmt){VK_FORMAT_R16G16_SFLOAT};
    case 0x12: return (VkFmt){VK_FORMAT_R16G16_UNORM};
    case 0x13: return (VkFmt){VK_FORMAT_R16G16_SNORM};
    case 0x14: return (VkFmt){VK_FORMAT_R16G16_UINT};
    case 0x15: return (VkFmt){VK_FORMAT_R16G16_SINT};
    case 0x16: return (VkFmt){VK_FORMAT_R32G32_SFLOAT};
    case 0x17: return (VkFmt){VK_FORMAT_R32G32_UINT};
    case 0x18: return (VkFmt){VK_FORMAT_R32G32_SINT};
    case 0x19: return (VkFmt){VK_FORMAT_R8G8B8A8_UNORM, 1, 1};  // RGB8: expanded on upload
    case 0x25: return (VkFmt){VK_FORMAT_R8G8B8A8_UNORM};
    case 0x26: return (VkFmt){VK_FORMAT_R8G8B8A8_SNORM};
    case 0x27: return (VkFmt){VK_FORMAT_R8G8B8A8_UINT};
    case 0x28: return (VkFmt){VK_FORMAT_R8G8B8A8_SINT};
    case 0x29: return (VkFmt){VK_FORMAT_R16G16B16A16_SFLOAT};
    case 0x2A: return (VkFmt){VK_FORMAT_R16G16B16A16_UNORM};
    case 0x2B: return (VkFmt){VK_FORMAT_R16G16B16A16_SNORM};
    case 0x2C: return (VkFmt){VK_FORMAT_R16G16B16A16_UINT};
    case 0x2D: return (VkFmt){VK_FORMAT_R16G16B16A16_SINT};
    case 0x2E: return (VkFmt){VK_FORMAT_R32G32B32A32_SFLOAT};
    case 0x2F: return (VkFmt){VK_FORMAT_R32G32B32A32_UINT};
    case 0x30: return (VkFmt){VK_FORMAT_R32G32B32A32_SINT};
    case 0x31: return (VkFmt){VK_FORMAT_S8_UINT};
    case 0x32: return (VkFmt){VK_FORMAT_D16_UNORM};
    case 0x33: return (VkFmt){VK_FORMAT_D32_SFLOAT};  // DEPTH24
    case 0x34: return (VkFmt){VK_FORMAT_D32_SFLOAT};
    case 0x35: return (VkFmt){depth24_stencil8()};
    case 0x36: return (VkFmt){VK_FORMAT_D32_SFLOAT_S8_UINT};
    case 0x37: return (VkFmt){VK_FORMAT_R8G8B8A8_SRGB, 0, 1};
    case 0x38: return (VkFmt){VK_FORMAT_R8G8B8A8_SRGB};
    case 0x39: return (VkFmt){VK_FORMAT_R4G4B4A4_UNORM_PACK16};
    case 0x3A: return (VkFmt){VK_FORMAT_R5G6B5_UNORM_PACK16};
    case 0x3B: return (VkFmt){VK_FORMAT_R5G5B5A1_UNORM_PACK16};
    case 0x3C: return (VkFmt){VK_FORMAT_R5G6B5_UNORM_PACK16};
    case 0x3D: return (VkFmt){VK_FORMAT_A2B10G10R10_UNORM_PACK32};
    case 0x3E: return (VkFmt){VK_FORMAT_A2B10G10R10_UINT_PACK32};
    case 0x3F: return (VkFmt){VK_FORMAT_B10G11R11_UFLOAT_PACK32};
    case 0x40: return (VkFmt){VK_FORMAT_E5B9G9R9_UFLOAT_PACK32};
    case 0x41: case 0x42: return (VkFmt){VK_FORMAT_BC1_RGBA_UNORM_BLOCK};
    case 0x43: return (VkFmt){VK_FORMAT_BC2_UNORM_BLOCK};
    case 0x44: return (VkFmt){VK_FORMAT_BC3_UNORM_BLOCK};
    case 0x45: case 0x46: return (VkFmt){VK_FORMAT_BC1_RGBA_SRGB_BLOCK};
    case 0x47: return (VkFmt){VK_FORMAT_BC2_SRGB_BLOCK};
    case 0x48: return (VkFmt){VK_FORMAT_BC3_SRGB_BLOCK};
    case 0x49: return (VkFmt){VK_FORMAT_BC4_UNORM_BLOCK};
    case 0x4A: return (VkFmt){VK_FORMAT_BC4_SNORM_BLOCK};
    case 0x4B: return (VkFmt){VK_FORMAT_BC5_UNORM_BLOCK};
    case 0x4C: return (VkFmt){VK_FORMAT_BC5_SNORM_BLOCK};
    case 0x4D: return (VkFmt){VK_FORMAT_BC7_UNORM_BLOCK};
    case 0x4E: return (VkFmt){VK_FORMAT_BC7_SRGB_BLOCK};
    case 0x4F: return (VkFmt){VK_FORMAT_BC6H_SFLOAT_BLOCK};
    case 0x50: return (VkFmt){VK_FORMAT_BC6H_UFLOAT_BLOCK};
    case 0x6D: return (VkFmt){VK_FORMAT_R8G8B8A8_UNORM, 0, 1};
    case 0x71: return (VkFmt){VK_FORMAT_R16G16B16A16_SFLOAT, 0, 1};
    case 0x76: return (VkFmt){VK_FORMAT_R32G32B32A32_SFLOAT, 0, 1};
    case 0x79: return (VkFmt){VK_FORMAT_ASTC_4x4_UNORM_BLOCK};
    case 0x7A: return (VkFmt){VK_FORMAT_ASTC_5x4_UNORM_BLOCK};
    case 0x7B: return (VkFmt){VK_FORMAT_ASTC_5x5_UNORM_BLOCK};
    case 0x7C: return (VkFmt){VK_FORMAT_ASTC_6x5_UNORM_BLOCK};
    case 0x7D: return (VkFmt){VK_FORMAT_ASTC_6x6_UNORM_BLOCK};
    case 0x7E: return (VkFmt){VK_FORMAT_ASTC_8x5_UNORM_BLOCK};
    case 0x7F: return (VkFmt){VK_FORMAT_ASTC_8x6_UNORM_BLOCK};
    case 0x80: return (VkFmt){VK_FORMAT_ASTC_8x8_UNORM_BLOCK};
    case 0x81: return (VkFmt){VK_FORMAT_ASTC_10x5_UNORM_BLOCK};
    case 0x82: return (VkFmt){VK_FORMAT_ASTC_10x6_UNORM_BLOCK};
    case 0x83: return (VkFmt){VK_FORMAT_ASTC_10x8_UNORM_BLOCK};
    case 0x84: return (VkFmt){VK_FORMAT_ASTC_10x10_UNORM_BLOCK};
    case 0x85: return (VkFmt){VK_FORMAT_ASTC_12x10_UNORM_BLOCK};
    case 0x86: return (VkFmt){VK_FORMAT_ASTC_12x12_UNORM_BLOCK};
    case 0x87: return (VkFmt){VK_FORMAT_ASTC_4x4_SRGB_BLOCK};
    case 0x88: return (VkFmt){VK_FORMAT_ASTC_5x4_SRGB_BLOCK};
    case 0x89: return (VkFmt){VK_FORMAT_ASTC_5x5_SRGB_BLOCK};
    case 0x8A: return (VkFmt){VK_FORMAT_ASTC_6x5_SRGB_BLOCK};
    case 0x8B: return (VkFmt){VK_FORMAT_ASTC_6x6_SRGB_BLOCK};
    case 0x8C: return (VkFmt){VK_FORMAT_ASTC_8x5_SRGB_BLOCK};
    case 0x8D: return (VkFmt){VK_FORMAT_ASTC_8x6_SRGB_BLOCK};
    case 0x8E: return (VkFmt){VK_FORMAT_ASTC_8x8_SRGB_BLOCK};
    case 0x8F: return (VkFmt){VK_FORMAT_ASTC_10x5_SRGB_BLOCK};
    case 0x90: return (VkFmt){VK_FORMAT_ASTC_10x6_SRGB_BLOCK};
    case 0x91: return (VkFmt){VK_FORMAT_ASTC_10x8_SRGB_BLOCK};
    case 0x92: return (VkFmt){VK_FORMAT_ASTC_10x10_SRGB_BLOCK};
    case 0x93: return (VkFmt){VK_FORMAT_ASTC_12x10_SRGB_BLOCK};
    case 0x94: return (VkFmt){VK_FORMAT_ASTC_12x12_SRGB_BLOCK};
    case 0x95: case 0x96: case 0x97: return (VkFmt){VK_FORMAT_R5G5B5A1_UNORM_PACK16};
    case 0x98: return (VkFmt){VK_FORMAT_B8G8R8A8_UNORM, 0, 1};
    case 0x99: return (VkFmt){VK_FORMAT_B8G8R8A8_UNORM};
    case 0x9A: return (VkFmt){VK_FORMAT_B8G8R8A8_SRGB, 0, 1};
    case 0x9B: return (VkFmt){VK_FORMAT_B8G8R8A8_SRGB};
    default: return (VkFmt){VK_FORMAT_R8G8B8A8_UNORM};
    }
}

bool renderer_format_is_depth(uint32_t f) { return f >= 0x31 && f <= 0x36; }
bool renderer_format_has_stencil(uint32_t f) { return f == 0x31 || f == 0x35 || f == 0x36; }
VkFormat vk_format(uint32_t f) { return fmt_of(f).vf; }
bool vk_format_alpha_one(uint32_t f) { return fmt_of(f).alpha_one; }

static VkImageAspectFlags aspect_of(uint32_t f) {
    if (f == 0x31) return VK_IMAGE_ASPECT_STENCIL_BIT;
    if (f == 0x35 || f == 0x36) return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    if (renderer_format_is_depth(f)) return VK_IMAGE_ASPECT_DEPTH_BIT;
    return VK_IMAGE_ASPECT_COLOR_BIT;
}

static bool format_supports(VkFormat f, VkFormatFeatureFlags want) {
    if (!g_vk.bc && f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_BC7_SRGB_BLOCK) return false;  // (MHGU_NO_BC)
    // (compatibility mode: device.c; the feature off, the GPU still lists the formats)
    if (!g_vk.astc && f >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK) return false;
    VkFormatProperties p;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, f, &p);
    return (p.optimalTilingFeatures & want) == want;
}

// BC formats bcn.c decodes: its BCN_* kind and the format of the decoded image (0: none). BC6H / BC7 aren't decoded
// (the game made none in a title -> town -> hunt run: only BC1, BC3, BC4 and BC5 UNORM).
static int bcn_kind(VkFormat f, VkFormat *decoded) {
    switch (f) {
    case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: *decoded = VK_FORMAT_R8G8B8A8_UNORM; return BCN_BC1;
    case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:  *decoded = VK_FORMAT_R8G8B8A8_SRGB; return BCN_BC1;
    case VK_FORMAT_BC2_UNORM_BLOCK:      *decoded = VK_FORMAT_R8G8B8A8_UNORM; return BCN_BC2;
    case VK_FORMAT_BC2_SRGB_BLOCK:       *decoded = VK_FORMAT_R8G8B8A8_SRGB; return BCN_BC2;
    case VK_FORMAT_BC3_UNORM_BLOCK:      *decoded = VK_FORMAT_R8G8B8A8_UNORM; return BCN_BC3;
    case VK_FORMAT_BC3_SRGB_BLOCK:       *decoded = VK_FORMAT_R8G8B8A8_SRGB; return BCN_BC3;
    case VK_FORMAT_BC4_UNORM_BLOCK:      *decoded = VK_FORMAT_R8_UNORM; return BCN_BC4U;
    case VK_FORMAT_BC4_SNORM_BLOCK:      *decoded = VK_FORMAT_R8_SNORM; return BCN_BC4S;
    case VK_FORMAT_BC5_UNORM_BLOCK:      *decoded = VK_FORMAT_R8G8_UNORM; return BCN_BC5U;
    case VK_FORMAT_BC5_SNORM_BLOCK:      *decoded = VK_FORMAT_R8G8_SNORM; return BCN_BC5S;
    default: return BCN_NONE;
    }
}

uint32_t vk_tex_texel_size(const TexBackend *b) { return b->bcn ? bcn_texel_size(b->bcn) : 4; }

void vk_tex_decode(const TexBackend *b, const uint8_t *blocks, uint32_t w, uint32_t h, uint8_t *out) {
    if (b->bcn) bcn_decode(b->bcn, blocks, w, h, out);
    else astc_decode_ldr(blocks, w, h, b->astc_bw, b->astc_bh, b->astc_srgb, out);
}

// ---- wide render targets
// The game renders into RGBA8 targets only. A night sky leaves the scene pass a few codes above black (here R 5-18,
// G 12-28, B 15-32 over the whole sky) and the post passes after it (exposure, colour grading) brighten it several
// times, so the codes end up 2-5 apart on screen: bands. Render targets the game made RGBA8 are rendered as RGBA16
// UNORM instead (the same [0, 1] range, clamping and blending, 8 more bits), so only the final picture is rounded to
// 8 bits. Every RGBA8 2D texture the game renders into is re-made wide before its first pass (vk_rt_widen), except
// FSR's input (the post-processed picture: the brightening is done by then); exec.c's copies between such a target and
// guest memory convert. [Graphics] SmoothGradients (off by default: it costs GPU time), live: targets are re-made at
// their next pass.
bool vk_wide_rt_on(void) {
    static int supported = -1;
    if (supported < 0) {
        VkFormatFeatureFlags want = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
                                    VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                    VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
                                    VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
        supported = format_supports(VK_FORMAT_R16G16B16A16_UNORM, want);
        if (!supported) LOG("[vk] RGBA16 UNORM render targets not supported: SmoothGradients has no effect\n");
    }
    return supported && config_live_smooth_gradients();
}

// ================================================================== images
void vk_image_init_layout(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect) {
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_ALL,
                              .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .image = img, .subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_STAGES_ALL, 0, 0, NULL, 0, NULL, 1, &b);
}

// Objects destroyed by the guest (or replaced) are kept until the submissions that may use them have completed.
typedef struct { VkImage img; VmaAllocation mem; VkImageView view; VkFramebuffer fb; VkBuffer buf; uint64_t seq; } Dead;
static Dead *dead;
static int ndead, cap_dead;
static void views_forget(TexBackend *b);

void vk_collect_dead(void) {
    uint64_t done = vk_completed_seq();
    int k = 0;
    for (int i = 0; i < ndead; i++) {
        if (dead[i].seq > done) { dead[k++] = dead[i]; continue; }
        if (dead[i].fb) vkDestroyFramebuffer(g_vk.dev, dead[i].fb, NULL);
        else if (dead[i].buf) vmaDestroyBuffer(g_vk.vma, dead[i].buf, dead[i].mem);
        else if (dead[i].view) vkDestroyImageView(g_vk.dev, dead[i].view, NULL);
        else vmaDestroyImage(g_vk.vma, dead[i].img, dead[i].mem);
    }
    ndead = k;
}

static void defer(Dead d) {
    if (ndead == cap_dead) { cap_dead = cap_dead ? cap_dead * 2 : 256; dead = realloc(dead, cap_dead * sizeof *dead); }
    d.seq = vk_pending_seq();
    dead[ndead++] = d;
}

void vk_defer_image(VkImage img, VmaAllocation mem) { defer((Dead){.img = img, .mem = mem}); }
void vk_defer_view(VkImageView v) { vk_framebuffers_forget_view(v); defer((Dead){.view = v}); }
void vk_defer_framebuffer(VkFramebuffer f) { defer((Dead){.fb = f}); }
void vk_defer_buffer(VkBuffer b, VmaAllocation mem) { defer((Dead){.buf = b, .mem = mem}); }

// ---- resolution scaling (config.c: g_rscale above 1)
// The game renders at g_render_size; its screen-sized render targets are made g_rscale times larger here, and exec.c
// maps the guest's pixel units onto them (viewports, scissors, copies, the shaders' texel coordinates and FragCoord
// through the rscale table). Scaled: 2D render targets (NVN's COMPRESSIBLE flag, which every target the game makes has
// and its loaded textures don't) of the render size or a halving of it (1920x1080, 960x540 ... 60x33 in the game's
// bloom chain: rounded down, or up). Not the shadow maps (their own sizes) nor the handheld-size twins the game makes
// at the same storage (1280x720 and its halvings: never rendered to while docked).
static bool tex_scalable(const NvnTexture *t) {
    if (g_rscale[0] <= 1.0f && g_rscale[1] <= 1.0f) return false;
    if (t->target != 1 || t->samples > 1 || !(t->flags & 8) || !t->width || !t->height) return false;
    for (int k = 0; k < 8; k++) {
        uint32_t m = (1u << k) - 1, w0 = g_render_size[0] >> k, h0 = g_render_size[1] >> k;
        uint32_t w1 = (g_render_size[0] + m) >> k, h1 = (g_render_size[1] + m) >> k;
        if (!w0 || !h0) break;
        if ((t->width == w0 || t->width == w1) && (t->height == h0 || t->height == h1)) return true;
    }
    return false;
}

static void create_image(NvnTexture *t, TexBackend *b) {
    VkFmt mf = fmt_of(t->format);
    uint32_t tw = t->width ? t->width : 1, th = t->height ? t->height : 1;
    b->sx = b->sy = 1.0f;
    if (tex_scalable(t)) {
        tw = (uint32_t)lroundf((float)tw * g_rscale[0]), th = (uint32_t)lroundf((float)th * g_rscale[1]);
        if (!tw) tw = 1;
        if (!th) th = 1;
        b->sx = (float)tw / (float)t->width, b->sy = (float)th / (float)t->height;
        static int nlog;
        if (nlog++ < 24 || getenv("MHGU_TEX_LOG"))
            LOG("[vk] render target %ux%u (format %#x) made %ux%u (resolution scaling)\n", t->width, t->height, t->format, tw, th);
    }
    VkImageType type = VK_IMAGE_TYPE_2D;
    uint32_t layers = 1, depth = 1;
    switch (t->target) {
    case 0: type = VK_IMAGE_TYPE_1D; th = 1; break;
    case 2: type = VK_IMAGE_TYPE_3D; depth = t->depth ? t->depth : 1; break;
    case 3: type = VK_IMAGE_TYPE_1D; layers = t->height ? t->height : 1; th = 1; break;
    case 4: case 6: layers = t->depth ? t->depth : 1; break;
    case 8: layers = 6; break;
    case 9: layers = t->depth ? t->depth : 6; break;
    default: break;
    }
    uint32_t levels = t->levels ? t->levels : 1;
    {   // never more levels than the size allows (odd guest values)
        uint32_t m = 1, sz = tw > th ? tw : th;
        if (depth > sz) sz = depth;
        while (sz > 1) { sz >>= 1; m++; }
        if (levels > m) levels = m;
    }
    uint32_t samples = t->samples > 1 ? t->samples : 1;
    if (samples > 1) levels = 1;
    VkFormat vf = mf.vf;
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    b->astc_bw = b->astc_bh = 0;
    b->bcn = BCN_NONE;
    if (!format_supports(vf, need)) {
        bool astc = vf >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && vf <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK;
        const FormatInfo *fi = t->layout.fmt;
        VkFormat decoded = VK_FORMAT_UNDEFINED;
        int bcn = bcn_kind(vf, &decoded);
        if (astc && fi && fi->bpb == 16) {  // decoded on the CPU into an RGBA8 image of the same colour space
            b->astc_bw = fi->bw;
            b->astc_bh = fi->bh;
            b->astc_srgb = t->format >= 0x87;
            vf = b->astc_srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        } else if (bcn && fi && fi->bw == 4 && fi->bh == 4) {  // likewise, into RGBA8 / R8 / RG8 (bcn_kind)
            b->bcn = (uint8_t)bcn;
            vf = decoded;
        } else {
            static uint8_t logged[256];
            if (!logged[t->format & 0xFF]++) LOG("[vk] format %d (nvn %#x) not supported: RGBA8 instead\n", vf, t->format);
            vf = VK_FORMAT_R8G8B8A8_UNORM;
        }
    }
    if (b->wide) vf = vk_wide_format(b->wide);
    bool depthfmt = renderer_format_is_depth(t->format);
    VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (depthfmt) usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    else if (format_supports(vf, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkImageCreateFlags flags = 0;
    if (!depthfmt) flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;  // format views (NVN texture views, raw sRGB views)
    if (type == VK_IMAGE_TYPE_2D && layers >= 6 && tw == th && samples == 1) flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = flags, .imageType = type, .format = vf,
                            .extent = {tw, th, depth}, .mipLevels = levels, .arrayLayers = layers,
                            .samples = (VkSampleCountFlagBits)samples, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VkResult r = vmaCreateImage(g_vk.vma, &ci, &ai, &b->image, &b->mem, NULL);
    if (r != VK_SUCCESS) {
        LOG("[vk] image creation failed (%d): nvn fmt %#x %ux%ux%u target %u\n", r, t->format, t->width, t->height, t->depth, t->target);
        ci.format = vf = VK_FORMAT_R8G8B8A8_UNORM;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        ci.flags &= ~VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &b->image, &b->mem, NULL));
        depthfmt = false;
    }
    b->format = vf;
    b->width = tw; b->height = th; b->depth = depth; b->layers = layers; b->levels = levels; b->samples = samples;
    b->aspect = depthfmt ? aspect_of(t->format) : VK_IMAGE_ASPECT_COLOR_BIT;
    b->base_type = type == VK_IMAGE_TYPE_1D ? (layers > 1 ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D)
                 : type == VK_IMAGE_TYPE_3D ? VK_IMAGE_VIEW_TYPE_3D
                 : t->target == 8 ? VK_IMAGE_VIEW_TYPE_CUBE : t->target == 9 ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY
                 : layers > 1 || t->target == 4 || t->target == 6 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    VkCommandBuffer cb = vk_upload_cmd();
    vk_image_init_layout(cb, b->image, b->aspect);
    // new images start zeroed (fresh memory on the Switch reads as whatever; zero is stable and matches the GPU
    // clears the game expects for never-written stencil)
    VkImageSubresourceRange rg = {b->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    if (depthfmt) {
        VkClearDepthStencilValue zero = {0.0f, 0};
        vkCmdClearDepthStencilImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rg);
    } else if (!(vf >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && vf <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK)) {
        VkClearColorValue zero = {{0, 0, 0, 0}};
        vkCmdClearColorImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rg);
    }
    vk_full_barrier(cb);
}

static uint32_t level_w(const TexBackend *b, uint32_t lv) { uint32_t v = b->width >> lv; return v ? v : 1; }
static uint32_t level_h(const TexBackend *b, uint32_t lv) { uint32_t v = b->height >> lv; return v ? v : 1; }

static void destroy_image(TexBackend *b) {
    if (b->ms) { destroy_image(b->ms); free(b->ms); b->ms = NULL; }
    b->ms_valid = b->ms_dirty = false;
    views_forget(b);
    if (b->image || b->mem) defer((Dead){.img = b->image, .mem = b->mem});
    b->image = VK_NULL_HANDLE;
    b->mem = VK_NULL_HANDLE;
}

// A multisampled image of b's format and size (one level, one layer), in `layout`. NULL: could not be created.
static TexBackend *ms_image(TexBackend *b, VkFormat format, VkImageAspectFlags aspect, uint32_t samples,
                            VkImageUsageFlags usage, VkImageLayout layout) {
    bool depth = aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = depth ? 0 : VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
                            .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {b->width, b->height, 1},
                            .mipLevels = 1, .arrayLayers = 1, .samples = (VkSampleCountFlagBits)samples,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    TexBackend *m = calloc(1, sizeof *m);
    VkResult r = vmaCreateImage(g_vk.vma, &ci, &ai, &m->image, &m->mem, NULL);
    if (r != VK_SUCCESS) {
        static int nlog;
        if (nlog++ < 5) LOG("[vk] MSAA image %ux%u x%u failed (%d)\n", b->width, b->height, samples, r);
        free(m);
        return NULL;
    }
    m->format = format;
    m->width = b->width; m->height = b->height; m->depth = m->layers = m->levels = 1; m->samples = samples;
    m->aspect = aspect;
    m->base_type = VK_IMAGE_VIEW_TYPE_2D;
    m->gpu_owned = true;
    VkImageMemoryBarrier ib = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_ALL,
                               .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = layout,
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .image = m->image, .subresourceRange = {m->aspect, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(vk_upload_cmd(), VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_STAGES_ALL, 0, 0, NULL, 0, NULL, 1, &ib);
    return m;
}

// MSAA (exec.c begin_pass): the multisampled image b's 3D scene passes render into. Only ever a render target (and a
// transfer source for its resolve: exec.c vk_ms_resolve), kept in the attachment layout: on GCN1 a multisampled image
// that shaders may read loses its compression (the scene passes took several times longer). NULL: not created.
TexBackend *vk_tex_ms(TexBackend *b, uint32_t samples) {
    bool depth = b->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
    TexBackend *m = b->ms;
    if (m && m->samples == samples && m->width == b->width && m->height == b->height && m->format == b->format) return m;
    if (m) { destroy_image(m); free(m); b->ms = NULL; }
    b->ms_valid = b->ms_dirty = false;
    b->ms = ms_image(b, b->format, b->aspect, samples, VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                     (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT),
                     depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    return b->ms;
}

// A shader-readable copy of the multisampled depth image m (exec.c vk_ms_resolve copies it there to resolve it).
TexBackend *vk_tex_ms_readable(TexBackend *m) {
    if (!m->ms) m->ms = ms_image(m, m->format, m->aspect, m->samples, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                 VK_IMAGE_LAYOUT_GENERAL);
    return m->ms;
}

static TexBackend *tex_backend(NvnTexture *t) {
    TexBackend *b = t->backend;
    if (b) return b;
    vk_collect_dead();
    b = calloc(1, sizeof *b);
    create_image(t, b);
    t->backend = b;
    return b;
}

void backend_texture_destroyed(NvnTexture *t) {
    vk_lock();
    // The texture pools' slots still naming it are emptied: a real pool holds a copy of the descriptor, so the game may
    // finalize a texture whose slot a later draw still samples (an area change), and here that slot would point at freed
    // memory (0.17.6 report: a crash in upload_pending, a 2D slot turned 1D once the memory was reused). An empty slot
    // draws the black stand-in. (Under vk_lock: the render thread reads the slots while executing.)
    extern NvnDescPool *g_texture_pools[64];
    int emptied = 0;
    for (int p = 0; p < 64 && g_texture_pools[p]; p++) {
        NvnTexEntry *e = g_texture_pools[p]->entries;
        for (int i = 0, n = g_texture_pools[p]->count; i < n; i++)
            if (e[i].tex == t) e[i].tex = NULL, emptied++;
    }
    static bool logged;
    if (emptied && !logged) {
        logged = true;
        LOG("[tex] a texture finalized while in %d texture pool slot(s): emptied (logged once)\n", emptied);
    }
    TexBackend *b = t->backend;
    if (b) {
        destroy_image(b);
        free(b->pending_rgba);
        free(b);
    }
    t->backend = NULL;
    vk_unlock();
}

// ================================================================== page write tracking
// Generations per guest heap page: each write tracking query (the OS resets its bits) stamps the pages it saw written
// with a new generation; a texture compares against the generation of its last check.
#define PT_PAGE 4096ull
static uint32_t *pt_gen;
static uint32_t pt_cur = 1;
static int pt_state = -1;  // 1 tracking, 0 none

static bool pt_init(void) {
    if (pt_state >= 0) return pt_state;
    uint64_t pg = PT_PAGE, one;
    int n = plat_written_pages((uint64_t)(uintptr_t)G2H(HEAP_BASE), PT_PAGE, &one, 1, &pg);
    pt_state = n >= 0 && pg == PT_PAGE;
    if (!pt_state) { LOG("[vk] no page write tracking (%d): textures are checked by hashing\n", n); return false; }
    LOG("[vk] page write tracking on (%s): textures and buffers are checked by the pages written\n", plat_write_watch_mode());
    pt_gen = calloc(HEAP_MAX / PT_PAGE, sizeof *pt_gen);
    pt_gen[0] = ++pt_cur;
    return true;
}

// Generation of the heap page holding guest address addr (as of the last vk_pages_changed over it); 0: unknown.
uint32_t vk_page_gen(uint64_t addr) {
    if (!pt_gen || addr < HEAP_BASE || addr - HEAP_BASE >= HEAP_MAX) return 0;
    return pt_gen[(addr - HEAP_BASE) / PT_PAGE];
}

int vk_pages_changed(uint64_t addr, uint64_t size, uint32_t since, uint32_t *now) {
    if (!size || addr < HEAP_BASE || addr - HEAP_BASE + size > HEAP_MAX || !pt_init()) return -1;
    uint64_t lo = (addr - HEAP_BASE) & ~(PT_PAGE - 1), hi = (addr - HEAP_BASE + size + PT_PAGE - 1) & ~(PT_PAGE - 1);
    static uint64_t pages[4096];
    uint64_t pg = PT_PAGE, host0 = (uint64_t)(uintptr_t)G2H(HEAP_BASE);
    int n = plat_written_pages(host0 + lo, hi - lo, pages, 4096, &pg);
    if (n < 0) return -1;
    uint32_t g = ++pt_cur;
    if (n >= 4096) for (uint64_t p = lo / PT_PAGE; p < hi / PT_PAGE; p++) pt_gen[p] = g;
    else for (int k = 0; k < n; k++) pt_gen[(pages[k] - host0) / PT_PAGE] = g;
    *now = g;
    for (uint64_t p = lo / PT_PAGE; p < hi / PT_PAGE; p++)
        if (pt_gen[p] > since) return 1;
    return 0;
}

// ================================================================== uploads (change detected)
// Four independent lanes (dynamic textures are hashed every frame). Values are only compared within a run.
static uint64_t hash_full(const uint8_t *p, uint64_t n) {
    uint64_t h0 = 0x9E3779B97F4A7C15ull ^ n, h1 = 0xC2B2AE3D27D4EB4Full, h2 = 0x165667B19E3779F9ull, h3 = 0x27D4EB2F165667C5ull;
    uint64_t i = 0;
    for (; i + 32 <= n; i += 32) {
        uint64_t v[4];
        memcpy(v, p + i, 32);
        h0 = (h0 ^ v[0]) * 0x100000001B3ull; h0 ^= h0 >> 29;
        h1 = (h1 ^ v[1]) * 0x100000001B3ull; h1 ^= h1 >> 29;
        h2 = (h2 ^ v[2]) * 0x100000001B3ull; h2 ^= h2 >> 29;
        h3 = (h3 ^ v[3]) * 0x100000001B3ull; h3 ^= h3 >> 29;
    }
    uint64_t h = h0 ^ (h1 * 0x9E3779B97F4A7C15ull) ^ (h2 * 0xC2B2AE3D27D4EB4Full) ^ (h3 * 0x165667B19E3779F9ull);
    for (; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h ^ (h >> 31);
}

static uint64_t fnv_sample(const uint8_t *p, uint64_t n) {
    uint64_t h = 1469598103934665603ull;
    uint64_t step = n > 4096 ? n / 4096 : 1;
    for (uint64_t i = 0; i < n; i += step) { h ^= p[i]; h *= 1099511628211ull; }
    return h ^ n;
}

static pthread_mutex_t pending_lock = PTHREAD_MUTEX_INITIALIZER;

static void upload_pending(TexBackend *b) {
    pthread_mutex_lock(&pending_lock);
    void *px = b->pending_rgba;
    uint32_t w = b->pending_w, h = b->pending_h, stride = b->pending_stride;
    b->pending_rgba = NULL;
    pthread_mutex_unlock(&pending_lock);
    if (!px) return;
    b->ms_valid = false;
    if (w > b->width) w = b->width;
    if (h > b->height) h = b->height;
    VkSpan s = vk_staging_copy(px, (uint64_t)stride * h, 16);
    free(px);
    VkBufferImageCopy rg = {.bufferOffset = s.off, .bufferRowLength = stride / 4,
                            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    vkCmdCopyBufferToImage(vk_upload_cmd(), s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
}

static uint64_t full_hash_budget, full_hash_budget_frame;

static void upload_texture(NvnTexture *t, TexBackend *b) {
    if (!t->addr || t->target == 10) return;
    uint64_t frame = vk_frame_counter();
    if (b->uploaded && b->checked_frame == frame + 1) return;
    if (b->uploaded && !b->dynamic && ((frame + ((uintptr_t)b >> 6)) & 7)) return;  // static ones: every 8th frame
    const FormatInfo *fi = t->layout.fmt;
    if (!fi || !fi->bpb) return;
    VkFmt mf = fmt_of(t->format);
    // The storage is hashed, deswizzled and copied from guest memory with the builder's sizes: it must lie inside the
    // guest window (vk_pages_changed's test, over the whole window: textures need not be in the heap). Dimensions past
    // any real texture's are refused first, so the sizes below cannot wrap.
    // (A linear texture's rows are read stride apart after its layers' offsets: bounded generously, as real ones sit
    // far below the window's end.)
    const TexLayout *tl = &t->layout;
    bool bad = tl->width > 65536 || tl->height > 65536 || tl->depth > 65536 || tl->layers > 65536 || tl->levels > 32 ||
               t->addr >= GUEST_SPACE;
    if (!bad) {
        typedef unsigned __int128 u128;
        u128 span = (u128)tegra_layer_size(tl) * (tl->layers ? tl->layers : 1);
        if (t->stride) span += (u128)t->stride * tl->height + (u128)tl->width * 16;
        bad = span > GUEST_SPACE - t->addr;
    }
    if (bad) {
        static bool logged;
        if (!logged) {
            logged = true;
            LOG("[vk] texture at %llx (%ux%ux%u, %u layers, %u levels) outside the guest window: not uploaded (logged once)\n",
                (unsigned long long)t->addr, tl->width, tl->height, tl->depth, tl->layers, tl->levels);
        }
        return;
    }
    uint64_t total = tegra_total_size(&t->layout);
    b->checked_frame = frame + 1;
    if (t->flags & 0x10) b->dynamic = true;
    if (full_hash_budget_frame != frame + 1) { full_hash_budget_frame = frame + 1; full_hash_budget = 4 << 20; }
    const uint8_t *mem = (const uint8_t *)G2H((uint32_t)t->addr);
    // MHGU_WW_VERIFY=1 (tests of the page write tracking): every texture hashed in full, and one the tracking calls
    // unchanged whose data changed anyway is logged as a missed write (and uploaded)
    static int verify = -1;
    if (verify < 0) verify = getenv("MHGU_WW_VERIFY") != NULL;
    static uint64_t vf_t0, vf_missed, vf_checked;
    if (verify) {
        uint64_t tn = plat_now_ns();
        if (!vf_t0) vf_t0 = tn;
        if (tn - vf_t0 > 2000000000ull) {
            LOG("[ww] 2s: %llu unchanged textures verified, %llu missed writes, %llu write faults so far\n",
                (unsigned long long)vf_checked, (unsigned long long)vf_missed, (unsigned long long)plat_write_watch_faults());
            vf_t0 = tn, vf_checked = 0;
        }
    }
    bool full = b->dynamic || !b->uploaded || verify;
    bool periodic = frame - b->full_frame >= 120 && full_hash_budget >= total;  // (safety net: a full hash now and then)
    if (!full && periodic) { full = true; full_hash_budget -= total; }
    // page write tracking: texture memory the CPU hasn't written since the last check is not hashed at all
    uint32_t now = 0;
    int ch = vk_pages_changed(t->addr, total, b->wgen, &now);
    if (ch >= 0) {
        b->wgen = now;
        if (!ch && b->uploaded && !periodic) {
            if (!verify) return;
            vf_checked++;
            if (hash_full(mem, total) == b->data_hash) return;
            if (vf_missed++ < 20)
                LOG("[ww] missed write: texture at %08llx (%llu bytes) changed with no page written\n",
                    (unsigned long long)t->addr, (unsigned long long)total);
        }
    }
    if (!full) {
        uint64_t sh = fnv_sample(mem, total);
        if (sh == b->sample_hash) return;
    }
    uint64_t h = hash_full(mem, total);
    b->full_frame = frame;
    b->sample_hash = fnv_sample(mem, total);
    if (b->uploaded && h == b->data_hash) return;
    // (hle/prompts.c: the button glyphs' textures, by their data - a backend is reused for a quest's textures, so not
    // only its first upload)
    { void prompts_texture_seen(uint32_t, const uint8_t *, uint64_t); prompts_texture_seen((uint32_t)t->addr, mem, total); }
    if (b->uploaded && h != b->data_hash) b->dynamic = true;
    b->data_hash = h;
    b->uploaded = true;
    if (b->format != mf.vf && !vk_tex_decoded(b)) return;  // unsupported format: nothing sensible to copy
    VkCommandBuffer cb = vk_upload_cmd();
    uint32_t layers = t->layout.layers ? t->layout.layers : 1;
    if (layers > b->layers && b->depth == 1) layers = b->layers;
    uint64_t layer_size = tegra_layer_size(&t->layout);
    bool linear = (t->flags & 0x10) != 0;
    uint32_t levels = t->layout.levels < b->levels ? t->layout.levels : b->levels;
    for (uint32_t layer = 0; layer < layers; layer++) {
        for (uint32_t lv = 0; lv < levels; lv++) {
            LevelLayout l = tegra_level(&t->layout, lv);
            const uint8_t *src = mem + layer * layer_size + l.offset;
            if (vk_tex_decoded(b)) {  // blocks -> linear block rows -> decoded texels
                uint32_t bpb = fi->bpb;
                uint8_t *blocks = malloc((uint64_t)l.wb * l.hb * bpb);
                if (linear) for (uint32_t y = 0; y < l.hb; y++) memcpy(blocks + (uint64_t)y * l.wb * bpb, src + (uint64_t)y * t->stride, l.wb * bpb);
                else tegra_deswizzle(src, blocks, l.wb, l.hb, 1, bpb, l.block_height_log2, l.block_depth_log2);
                VkSpan s = vk_staging((uint64_t)l.w * l.h * vk_tex_texel_size(b), 16);
                vk_tex_decode(b, blocks, l.w, l.h, s.ptr);
                free(blocks);
                VkBufferImageCopy rg = {.bufferOffset = s.off, .bufferRowLength = l.w, .bufferImageHeight = l.h,
                                        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, layer, 1},
                                        .imageExtent = {l.w < level_w(b, lv) ? l.w : level_w(b, lv), l.h < level_h(b, lv) ? l.h : level_h(b, lv), 1}};
                vkCmdCopyBufferToImage(cb, s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
                continue;
            }
            uint32_t row = l.wb * fi->bpb;
            uint64_t sz = (uint64_t)row * l.hb * l.d;
            bool expand = mf.expand_rgb && fi->bpb == 3;
            uint32_t out_row = expand ? l.wb * 4 : row;
            VkSpan s = vk_staging((uint64_t)out_row * l.hb * l.d, 16);
            uint8_t *lin = expand ? malloc(sz) : s.ptr;
            if (linear) {
                for (uint32_t y = 0; y < l.hb; y++) memcpy(lin + (uint64_t)y * row, src + (uint64_t)y * t->stride, row);
            } else {
                tegra_deswizzle(src, lin, l.wb, l.hb, l.d, fi->bpb, l.block_height_log2, l.block_depth_log2);
            }
            if (expand) {  // RGB8 -> RGBA8
                uint8_t *o = s.ptr;
                uint64_t n = (uint64_t)l.wb * l.hb * l.d;
                for (uint64_t i = 0; i < n; i++) { o[i * 4] = lin[i * 3]; o[i * 4 + 1] = lin[i * 3 + 1]; o[i * 4 + 2] = lin[i * 3 + 2]; o[i * 4 + 3] = 255; }
                free(lin);
            }
            uint32_t w = l.w, hh = l.h, d = l.d;
            if (w > level_w(b, lv)) w = level_w(b, lv);
            if (hh > level_h(b, lv)) hh = level_h(b, lv);
            if (b->aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) continue;  // packed D/S: no CPU layout
            VkBufferImageCopy rg = {.bufferOffset = s.off, .bufferRowLength = l.wb * fi->bw, .bufferImageHeight = l.hb * fi->bh,
                                    .imageSubresource = {b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : b->aspect, lv,
                                                         b->depth > 1 ? 0 : layer, 1},
                                    .imageExtent = {w, b->base_type == VK_IMAGE_VIEW_TYPE_1D || b->base_type == VK_IMAGE_VIEW_TYPE_1D_ARRAY ? 1 : hh,
                                                    b->depth > 1 ? d : 1}};
            vkCmdCopyBufferToImage(cb, s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
        }
    }
}

TexBackend *vk_tex(NvnTexture *t, bool for_render) {
    TexBackend *b = tex_backend(t);
    if (b->pending_rgba) upload_pending(b);
    if (for_render) b->gpu_owned = true;
    else if (!b->gpu_owned) {
        // (timed for MHGU_VK_STATS only: this runs for every texture of every draw)
        static int stats = -1;
        if (stats < 0) stats = getenv("MHGU_VK_STATS") != NULL;
        extern uint64_t stat_upload_ns;
        uint64_t t0 = stats ? plat_now_ns() : 0;
        upload_texture(t, b);
        if (stats) stat_upload_ns += plat_now_ns() - t0;
    }
    return b;
}

// (exec.c begin_pass, outside a render pass, before t is rendered to) An RGBA8 2D target re-made wide or back to
// RGBA8 (SmoothGradients turned off, or it turns out to be FSR's input), its contents blitted over.
void vk_rt_widen(NvnTexture *t, int on) {
    if (t->format != 0x25 || t->target != 1) return;
    TexBackend *b = tex_backend(t);
    if (b->wide == on || b->format != vk_wide_format(b->wide)) return;
    if (b->pending_rgba) upload_pending(b);
    vk_ms_resolve(b);
    if (b->ms) { destroy_image(b->ms); free(b->ms); b->ms = NULL; }
    b->ms_valid = b->ms_dirty = false;
    views_forget(b);
    TexBackend old = *b;
    b->wide = (uint8_t)on;
    create_image(t, b);
    if (b->format != vk_wide_format(on)) b->wide = WIDE_NONE;  // (creation failed: RGBA8 after all)
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    VkImageBlit r[16];
    uint32_t n = b->levels < 16 ? b->levels : 16;
    for (uint32_t lv = 0; lv < n; lv++) {
        int32_t w = (int32_t)level_w(b, lv), h = (int32_t)level_h(b, lv);
        r[lv] = (VkImageBlit){.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, 0, b->layers}, .srcOffsets = {{0, 0, 0}, {w, h, 1}},
                              .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, 0, b->layers}, .dstOffsets = {{0, 0, 0}, {w, h, 1}}};
    }
    vkCmdBlitImage(cb, old.image, VK_IMAGE_LAYOUT_GENERAL, b->image, VK_IMAGE_LAYOUT_GENERAL, n, r, VK_FILTER_NEAREST);
    vk_full_barrier(cb);
    defer((Dead){.img = old.image, .mem = old.mem});
    static int nlog;
    if (nlog++ < 40)
        LOG("[vk] render target %ux%u (%u levels) %s\n", b->width, b->height, b->levels,
            b->wide == WIDE_FLOAT16 ? "RGBA16F (HDR)" : b->wide ? "wide" : "RGBA8");
}

void renderer_mark_gpu_owned(NvnTexture *t) { tex_backend(t)->gpu_owned = true; }
void renderer_mark_dynamic(NvnTexture *t) { tex_backend(t)->dynamic = true; }
void backend_pool_written(uint64_t addr, uint64_t size) { (void)addr; (void)size; }

// Host-produced texel data (decoded video, any thread): applied on the render thread at the texture's next use.
void renderer_upload_rgba(NvnTexture *t, const void *rgba, uint32_t w, uint32_t h, uint32_t stride) {
    TexBackend *b = t->backend;
    if (!b) return;
    void *copy = malloc((size_t)stride * h);
    memcpy(copy, rgba, (size_t)stride * h);
    pthread_mutex_lock(&pending_lock);
    free(b->pending_rgba);
    b->pending_rgba = copy;
    b->pending_w = w; b->pending_h = h; b->pending_stride = stride;
    b->gpu_owned = true;
    pthread_mutex_unlock(&pending_lock);
}

// ================================================================== views
#define VIEW_TAB 16384
typedef struct { TexBackend *b; uint64_t k1, k2; VkImageView view; } ViewEnt;
static ViewEnt view_tab[VIEW_TAB];

// Views may still be referenced by submitted or pending work: destroyed once that has completed.
void vk_views_forget(TexBackend *b) { views_forget(b); }
static void views_forget(TexBackend *b) {
    for (int i = 0; i < VIEW_TAB; i++)
        if (view_tab[i].b == b) { vk_defer_view(view_tab[i].view); view_tab[i].b = NULL; view_tab[i].view = VK_NULL_HANDLE; }
}

VkImageView vk_image_view(TexBackend *b, VkImageViewType type, VkFormat fmt, uint32_t lv0, uint32_t nlv, uint32_t ly0,
                          uint32_t nly, VkComponentMapping sw, VkImageAspectFlags aspect) {
    uint64_t k1 = (uint64_t)type | (uint64_t)fmt << 8 | (uint64_t)lv0 << 40 | (uint64_t)nlv << 48 | (uint64_t)aspect << 56;
    uint64_t k2 = (uint64_t)ly0 | (uint64_t)nly << 16 | (uint64_t)sw.r << 32 | (uint64_t)sw.g << 40 | (uint64_t)sw.b << 48 | (uint64_t)sw.a << 56;
    uint64_t h = ((uint64_t)(uintptr_t)b * 0x9E3779B97F4A7C15ull) ^ (k1 * 0xC2B2AE3D27D4EB4Full) ^ (k2 * 0x165667B19E3779F9ull);
    uint32_t slot = (uint32_t)(h ^ (h >> 32)) & (VIEW_TAB - 1);
    for (int probe = 0; probe < 16; probe++, slot = (slot + 1) & (VIEW_TAB - 1)) {
        ViewEnt *e = &view_tab[slot];
        if (e->b == b && e->k1 == k1 && e->k2 == k2) return e->view;
        if (!e->b) break;
    }
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = b->image, .viewType = type,
                                .format = fmt, .components = sw, .subresourceRange = {aspect, lv0, nlv, ly0, nly}};
    VkImageView v;
    if (vkCreateImageView(g_vk.dev, &vi, NULL, &v) != VK_SUCCESS) {
        static int nfail;
        if (nfail++ < 20) LOG("[vk] view failed: type %d fmt %d (image fmt %d) levels %u+%u layers %u+%u\n", type, fmt, b->format, lv0, nlv, ly0, nly);
        return VK_NULL_HANDLE;
    }
    ViewEnt *e = &view_tab[slot];
    if (e->b) vk_defer_view(e->view);  // evict (16 probes taken)
    *e = (ViewEnt){b, k1, k2, v};
    return v;
}

static VkImageViewType view_type_for(int textype) {
    switch (textype) {
    case TEXTYPE_1D: return VK_IMAGE_VIEW_TYPE_1D;
    case TEXTYPE_3D: return VK_IMAGE_VIEW_TYPE_3D;
    case TEXTYPE_CUBE: return VK_IMAGE_VIEW_TYPE_CUBE;
    case TEXTYPE_2D_ARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case TEXTYPE_CUBE_ARRAY: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    case TEXTYPE_1D_ARRAY: return VK_IMAGE_VIEW_TYPE_1D_ARRAY;
    default: return VK_IMAGE_VIEW_TYPE_2D;
    }
}

static const VkComponentMapping IDENTITY = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                                            VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};

// render: attachment view (one level, one layer). Otherwise a sampled view of type want_textype (TEXTYPE_*),
// with the NVN component swizzle, converting between compatible types.
VkImageView vk_view(NvnTexture *t, const NvnTextureView *v, bool has_view, bool render, int want_textype) {
    TexBackend *b = vk_tex(t, render);
    if (!has_view) v = NULL;
    VkFormat fmt = b->format;
    if (v && (v->setmask & 4) && !(b->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))) {
        VkFormat vf = fmt_of(v->format).vf;
        if (vk_format(t->format) == b->format) fmt = vf;  // (fallback images keep their own format)
        else if (b->wide && vf != VK_FORMAT_R8G8B8A8_UNORM) {
            static int nlog;
            if (nlog++ < 10) LOG("[vk] wide render target %ux%u read as nvn fmt %#x: as RGBA16 instead\n", b->width, b->height, v->format);
        }
    }
    uint32_t lv0 = v && (v->setmask & 1) ? v->base_level : 0;
    uint32_t nlv = v && (v->setmask & 1) && v->num_levels ? v->num_levels : b->levels - (lv0 < b->levels ? lv0 : 0);
    uint32_t ly0 = v && (v->setmask & 2) ? v->min_layer : 0;
    uint32_t nly = v && (v->setmask & 2) && v->num_layers ? v->num_layers : b->layers - (ly0 < b->layers ? ly0 : 0);
    if (lv0 >= b->levels) lv0 = b->levels - 1;
    if (lv0 + nlv > b->levels) nlv = b->levels - lv0;
    if (ly0 >= b->layers) ly0 = b->layers - 1;
    if (ly0 + nly > b->layers) nly = b->layers - ly0;
    if (render) {
        if (b->base_type == VK_IMAGE_VIEW_TYPE_3D) return VK_NULL_HANDLE;  // (3D render targets: not supported)
        return vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, fmt, lv0, 1, ly0, 1, IDENTITY, b->aspect);
    }
    VkImageAspectFlags aspect = b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : b->aspect;
    VkComponentMapping sw = IDENTITY;
    if (!(b->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) && b->samples == 1) {
        const uint8_t *s = v && (v->setmask & 8) ? v->swizzle : t->swizzle;
        uint8_t c[4];
        for (int i = 0; i < 4; i++) c[i] = s[i] <= 5 ? s[i] : (uint8_t)(2 + i);
        if (c[0] || c[1] || c[2] || c[3]) {  // never set: identity
            if (fmt_of(t->format).alpha_one)
                for (int i = 0; i < 4; i++) if (c[i] == 5) c[i] = 1;
            // NVN swizzle 0 zero, 1 one, 2..5 r,g,b,a == VkComponentSwizzle - 1
            sw = (VkComponentMapping){(VkComponentSwizzle)(c[0] + 1), (VkComponentSwizzle)(c[1] + 1), (VkComponentSwizzle)(c[2] + 1),
                                      (VkComponentSwizzle)(c[3] + 1)};
        } else if (fmt_of(t->format).alpha_one) {
            sw.a = VK_COMPONENT_SWIZZLE_ONE;
        }
    }
    VkImageViewType want = view_type_for(want_textype);
    VkImageViewType have = b->base_type;
    if (b->samples > 1) return vk_dummy_view(want_textype);  // multisampled images can't be sampled as 2D
    if (want == have) {
        if (have == VK_IMAGE_VIEW_TYPE_CUBE) nly = 6;
        return vk_image_view(b, want, fmt, lv0, nlv, ly0, nly, sw, aspect);
    }
    if (want == VK_IMAGE_VIEW_TYPE_2D && (have == VK_IMAGE_VIEW_TYPE_2D_ARRAY || have == VK_IMAGE_VIEW_TYPE_CUBE))
        return vk_image_view(b, want, fmt, lv0, nlv, ly0, 1, sw, aspect);
    if (want == VK_IMAGE_VIEW_TYPE_2D_ARRAY && (have == VK_IMAGE_VIEW_TYPE_2D || have == VK_IMAGE_VIEW_TYPE_CUBE))
        return vk_image_view(b, want, fmt, lv0, nlv, ly0, have == VK_IMAGE_VIEW_TYPE_CUBE ? nly : 1, sw, aspect);
    if (want == VK_IMAGE_VIEW_TYPE_CUBE && have == VK_IMAGE_VIEW_TYPE_2D_ARRAY && b->layers >= 6 && b->width == b->height)
        return vk_image_view(b, want, fmt, lv0, nlv, ly0 + 6 <= b->layers ? ly0 : 0, 6, sw, aspect);
    if (want == VK_IMAGE_VIEW_TYPE_1D_ARRAY && have == VK_IMAGE_VIEW_TYPE_1D)
        return vk_image_view(b, want, fmt, lv0, nlv, 0, 1, sw, aspect);
    static int nlog;
    if (nlog++ < 30) LOG("[tex] type mismatch: want %d have %d (%ux%ux%u target %u fmt %#x layers %u)\n", want, have, t->width,
                         t->height, t->depth, t->target, t->format, b->layers);
    return vk_dummy_view(want_textype);
}

// 1x1 black textures for unbound slots, per type
VkImageView vk_dummy_view(int textype) {
    static TexBackend dummies[10];
    static VkImageView views[10];
    if (textype < 0 || textype >= 10) textype = TEXTYPE_2D;
    if (views[textype]) return views[textype];
    TexBackend *b = &dummies[textype];
    VkImageViewType vt = view_type_for(textype);
    bool cube = vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0,
                            .imageType = vt == VK_IMAGE_VIEW_TYPE_3D ? VK_IMAGE_TYPE_3D
                                       : vt == VK_IMAGE_VIEW_TYPE_1D || vt == VK_IMAGE_VIEW_TYPE_1D_ARRAY ? VK_IMAGE_TYPE_1D : VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {1, 1, 1}, .mipLevels = 1, .arrayLayers = cube ? 6 : 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &b->image, &b->mem, NULL));
    VkCommandBuffer cb = vk_upload_cmd();
    vk_image_init_layout(cb, b->image, VK_IMAGE_ASPECT_COLOR_BIT);
    VkClearColorValue zero = {{0, 0, 0, 0}};
    VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, cube ? 6 : 1};
    vkCmdClearColorImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
    b->format = VK_FORMAT_R8G8B8A8_UNORM;
    b->levels = 1;
    b->layers = cube ? 6 : 1;
    views[textype] = vk_image_view(b, vt, b->format, 0, 1, 0, cube ? 6 : 1, IDENTITY, VK_IMAGE_ASPECT_COLOR_BIT);
    return views[textype];
}

// ================================================================== samplers
static VkCompareOp compare_op(uint32_t f) {
    switch (f) {
    case 1: return VK_COMPARE_OP_NEVER;
    case 2: return VK_COMPARE_OP_LESS;
    case 3: return VK_COMPARE_OP_EQUAL;
    case 4: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case 5: return VK_COMPARE_OP_GREATER;
    case 6: return VK_COMPARE_OP_NOT_EQUAL;
    case 7: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    default: return VK_COMPARE_OP_ALWAYS;
    }
}

// The anisotropy a sampler gets: the game's own, raised to [Graphics] AnisotropicFiltering on mipmapped textures with a
// linear minifying filter (never lowered; shadow-map compares and point-sampled lookups stay as the game has them), within
// what the GPU allows. (The game asks for it on very few samplers: in a quest one of about 14 has 16x, the rest 1x.)
// Not raised for a flat draw (raise false: no depth test, the HUD, menus, the loading screen): a screen-facing picture
// gains nothing from it, and the loading backdrop's tiles (one 1024x1024 mipmapped atlas through the game's trilinear
// repeat sampler, slightly minified) showed light seams where they meet with it, flickering as they scroll.
static float sampler_aniso(const NvnSamplerDesc *d, bool raise) {
    int af = config_live_aniso();
    if (!af) return 1;  // (debug, the control file's "af 0": none at all, to compare)
    float a = d->max_aniso > 1 ? d->max_aniso : 1;
    if (raise && af > a && (d->min_filter == 3 || d->min_filter == 5) && !d->compare_mode) a = (float)af;
    return fminf(a, g_vk.max_aniso);
}

// Samplers by their settings: a desc's backend is its entry, and a desc whose anisotropy (the setting, live) or FSR LOD
// bias changed takes another entry. VkSamplers are never destroyed (few kinds; a change of the setting reuses them).
// Only the render thread (exec.c) calls vk_sampler.
typedef struct {
    NvnSamplerDesc key;  // (up to border: backend and the padding before it are not compared)
    float aniso, bias;
    VkSampler s;
} SamplerEntry;
#define SAMPLER_KEY_SIZE (offsetof(NvnSamplerDesc, border) + sizeof(((NvnSamplerDesc *)0)->border))
static SamplerEntry **sampler_cache;
static int sampler_count, sampler_cap;
static VkSampler create_sampler(const NvnSamplerDesc *d, float aniso);

VkSampler vk_sampler(NvnSamplerDesc *d, bool raise_aniso) {
    float aniso = sampler_aniso(d, raise_aniso);
    SamplerEntry *e = d->backend;
    if (e && e->aniso == aniso && e->bias == g_fsr_lod_bias) return e->s;
    for (int i = 0; i < sampler_count; i++) {
        e = sampler_cache[i];
        if (e->aniso == aniso && e->bias == g_fsr_lod_bias && !memcmp(&e->key, d, SAMPLER_KEY_SIZE)) {
            d->backend = e;
            return e->s;
        }
    }
    if (sampler_count == sampler_cap) {
        sampler_cap = sampler_cap ? sampler_cap * 2 : 64;
        sampler_cache = realloc(sampler_cache, sampler_cap * sizeof *sampler_cache);
    }
    e = calloc(1, sizeof *e);
    memcpy(&e->key, d, SAMPLER_KEY_SIZE);
    e->aniso = aniso, e->bias = g_fsr_lod_bias;
    e->s = create_sampler(d, aniso);
    sampler_cache[sampler_count++] = e;
    d->backend = e;
    return e->s;
}

static VkSampler create_sampler(const NvnSamplerDesc *d, float aniso) {
    VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = d->mag_filter == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    uint32_t mf = d->min_filter;
    si.minFilter = (mf == 1 || mf == 3 || mf == 5) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.mipmapMode = mf == 4 || mf == 5 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    VkSamplerAddressMode modes[3];
    bool border = false;
    for (int i = 0; i < 3; i++) {
        switch (d->wrap[i]) {
        case 0: case 7: modes[i] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; break;
        case 1: modes[i] = VK_SAMPLER_ADDRESS_MODE_REPEAT; break;
        case 2: case 3: modes[i] = g_vk.no_mirror_clamp ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT : VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE; break;
        case 4: case 5: modes[i] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER; border = true; break;
        case 6: modes[i] = VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT; break;
        default: modes[i] = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        }
    }
    si.addressModeU = modes[0]; si.addressModeV = modes[1]; si.addressModeW = modes[2];
    si.minLod = d->lod_min;
    si.maxLod = d->lod_max > 1000 ? VK_LOD_CLAMP_NONE : d->lod_max;
    if (mf <= 1) si.maxLod = si.minLod + 0.25f;  // not mipmapped: stay on the base level
    if (si.maxLod < si.minLod) si.maxLod = si.minLod;
    si.mipLodBias = d->lod_bias;
    if (mf > 1) si.mipLodBias += g_fsr_lod_bias;  // (FSR: config.c fsr_lod_bias)
    if (si.mipLodBias < -g_vk.props.limits.maxSamplerLodBias) si.mipLodBias = -g_vk.props.limits.maxSamplerLodBias;
    const char *force = getenv("MHGU_TEX_LOD");  // (debug) mipmapped samplers: only this level (shows mip contents)
    if (force && mf > 1) { si.minLod = si.maxLod = (float)atof(force); si.mipLodBias = 0; }
    if (aniso > 1) { si.anisotropyEnable = VK_TRUE; si.maxAnisotropy = aniso; }
    if (d->compare_mode) { si.compareEnable = VK_TRUE; si.compareOp = compare_op(d->compare_func); }
    VkSamplerCustomBorderColorCreateInfoEXT cb = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT};
    if (border) {  // the standard colours; others need VK_EXT_custom_border_color (else the nearest standard one)
        const float *c = d->border;
        if (c[0] == 0 && c[1] == 0 && c[2] == 0 && c[3] == 0) si.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        else if (c[0] == 0 && c[1] == 0 && c[2] == 0 && c[3] == 1) si.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
        else if (c[0] == 1 && c[1] == 1 && c[2] == 1 && c[3] == 1) si.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
        else if (g_vk.custom_border) {
            memcpy(cb.customBorderColor.float32, c, 16);
            si.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
            si.pNext = &cb;
        } else {
            float l = (c[0] + c[1] + c[2]) / 3;
            si.borderColor = c[3] < 0.5f ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK
                           : l < 0.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
        }
    }
    VkSampler s;
    VK_CHECK(vkCreateSampler(g_vk.dev, &si, NULL, &s));
    if (getenv("MHGU_SAMPLER_LOG"))
        LOG("[sampler] min %u mag %u wrap %u,%u,%u lod %g..%g bias %g aniso %g (used %g) compare %u\n", mf, d->mag_filter,
            d->wrap[0], d->wrap[1], d->wrap[2], d->lod_min, d->lod_max, d->lod_bias, d->max_aniso, aniso, d->compare_mode);
    return s;
}

VkSampler vk_default_sampler(bool linear) {
    static VkSampler s[2];
    if (!s[linear]) {
        VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                  .magFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
                                  .minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
                                  .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f};
        VK_CHECK(vkCreateSampler(g_vk.dev, &si, NULL, &s[linear]));
    }
    return s[linear];
}
