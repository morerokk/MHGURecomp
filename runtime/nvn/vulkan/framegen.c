// Frame generation ([Upscaler] FrameGeneration). Light: one compute pass of our own along the game's motion vectors,
// for slow GPUs (below). FSR: AMD FidelityFX SDK 1.1.4 frame interpolation 1.1.3 + optical flow 1.1.2 through the
// portable C wrapper (third_party/fsr-vulkan). Plain Vulkan either way: any vendor, any system.
//
// Per game frame with a 3D scene the upscaler ran on:
//  - fsr.c hands over (vk_fg_frame) the picture presented (output size), the same picture without the HUD (the game's
//    final draw, brightness / gamma, done again from a copy of the upscaler's output taken before the HUD), the
//    upscaler's depth and motion vectors (render size) and the camera.
//  - At the present: prepare + dispatch make the picture between the previous frame and this one. Optical flow and the
//    interpolation see the HUD-less pictures; where the presented one differs from it (the HUD) FFX takes the
//    presented one, so the HUD does not warp.
//  - The generated picture and the real one are each drawn into a window image (the overlay over them, as over any
//    frame) and handed to the pacer thread, which presents them in order, about half a frame interval apart. The
//    game's thread goes on to the next frame; it only waits when two pairs would be outstanding.
// Frames without a 3D scene (menus, loading) are presented as always, and leave a gap in the frame ids that resets
// the history. All work is at the output size, so the window's size does not matter to it.
//
//   MHGU_FG_DUMP=<n>   every n-th generated picture is saved in shots/ with the real ones around it (at most 12 times):
//                      fg_<k>_a_prev.png, fg_<k>_b_generated.png, fg_<k>_c_current.png, fg_<k>_d_hudless.png
//   MHGU_FPS=1         every 2 s: real and generated frames a second, and how they were spaced
#include <SDL3/SDL.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <ffx_vk_portable.h>

#include "framegen.h"
#include "fsr.h"
#include "hdr.h"

bool g_fg_on;

static uint32_t rw, rh, ow, oh;
static FfxVkPortableFrameGenerationContext *ctx;
static FfxVkPortableFrameGenerationCreateInfo ctx_ci;
static TexBackend img_cur, img_src, img_out;  // output size RGBA8: the presented picture, the HUD-less one, the generated
static FgFrame frame;
static uint64_t present_no, last_prepared;    // presents seen; the one the last prepare was for
static uint64_t inflight[3];                  // the submissions of the last 3 dispatches (FFX: 3 frames in flight)
static uint32_t inflight_at;
static uint64_t gen_seq;                      // the submission of this present's dispatch
static uint64_t tick_ns;                      // the last present
static double interval_ns, dt_ns = 33.3e6;    // the game's frame interval: smoothed, the last one

// ------------------------------------------------------------------ the pacer
// Presents both pictures of a frame, in order, half a frame apart, so the game's thread does not stand still for the
// wait: it records the next frame meanwhile, and only blocks when two pairs would be outstanding (vk_fg_wait_room).
// The game's thread draws into pictures of its own (device.c pace_pic), and this one acquires a window image, copies the
// picture in and presents it, one at a time. With an image acquired while another still waited to be presented, AMD's
// Windows driver stopped for good when the window lost the focus (Alt+Tab, RX 9070 XT), at any frame rate.
// While pictures are with this thread the swapchain is its own: everybody else flushes first (vk_fg_flush).
static pthread_mutex_t pace_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pace_cond = PTHREAD_COND_INITIALIZER, pace_done = PTHREAD_COND_INITIALIZER;
typedef struct { VkImage picture; uint64_t seq, half_ns; bool gen; } Job;
#define JOBS FG_PICTURES
static Job jobs[JOBS];
static uint32_t job_head;
static atomic_int job_count;  // queued, the one being presented included
static atomic_bool stale;
// (MHGU_FPS) since the last line: pictures shown, the gaps from a generated one to its real one and back
static bool stats;
static uint64_t st_t0, st_real, st_gen, st_gap1, st_ngap1, st_gap2, st_ngap2, gen_at, real_at;  // (under pace_lock)

// The copy of a finished picture into the window image, one per job slot; its image acquired and the copy submitted here
typedef struct { VkCommandBuffer cb; VkFence fence; VkSemaphore acquired; } Copy;
static Copy copies[JOBS];
static VkSemaphore copied[SC_MAX];  // (by window image: signalled for its present)

static VkSemaphore semaphore(void) {
    VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore s;
    VK_CHECK(vkCreateSemaphore(g_vk.dev, &si, NULL, &s));
    return s;
}

static bool copies_make(void) {
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                  .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = g_vk.qfam};
    VkCommandPool pool;
    if (vkCreateCommandPool(g_vk.dev, &pi, NULL, &pool) != VK_SUCCESS) return false;
    for (int i = 0; i < JOBS; i++) {
        VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                          .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
        if (vkAllocateCommandBuffers(g_vk.dev, &ai, &copies[i].cb) != VK_SUCCESS ||
            vkCreateFence(g_vk.dev, &fi, NULL, &copies[i].fence) != VK_SUCCESS) return false;
        copies[i].acquired = semaphore();
    }
    return true;
}

// The next window image, with the job's picture copied into it (submitted). An error: no image, nothing to present.
static VkResult copy_picture(const Job *job, Copy *c, uint32_t *image) {
    VkResult r;
    while ((r = vkWaitForFences(g_vk.dev, 1, &c->fence, VK_TRUE, 100000000ull)) == VK_TIMEOUT)
        if (vk_exiting()) return r;
    if (r != VK_SUCCESS) return r;
    while ((r = vkAcquireNextImageKHR(g_vk.dev, g_vk.swapchain, 100000000ull, c->acquired, VK_NULL_HANDLE, image)) == VK_TIMEOUT ||
           r == VK_NOT_READY) {
        if (vk_exiting()) return r;
        if (r == VK_NOT_READY) SDL_DelayNS(200000);
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return r;
    if (!copied[*image]) copied[*image] = semaphore();
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK_CHECK(vkBeginCommandBuffer(c->cb, &bi));
    // (the picture was drawn by an earlier submission, its render pass left it in TRANSFER_SRC)
    VkMemoryBarrier drawn = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                             .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .image = g_vk.sc_images[*image], .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &drawn, 0, NULL, 1, &b);
    VkImageCopy rg = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                      .extent = {g_vk.sc_extent.width, g_vk.sc_extent.height, 1}};
    vkCmdCopyImage(c->cb, job->picture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rg);
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, b.dstAccessMask = 0;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VK_CHECK(vkEndCommandBuffer(c->cb));
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1, .pWaitSemaphores = &c->acquired,
                       .pWaitDstStageMask = &stage, .commandBufferCount = 1, .pCommandBuffers = &c->cb,
                       .signalSemaphoreCount = 1, .pSignalSemaphores = &copied[*image]};
    VK_CHECK(vkResetFences(g_vk.dev, 1, &c->fence));
    vk_queue_lock();
    VkResult sr = vkQueueSubmit(g_vk.queue, 1, &si, c->fence);
    vk_queue_unlock();
    VK_CHECK(sr);
    return r;
}

static void *pacer(void *arg) {
    (void)arg;
    uint64_t last = 0;  // the last present
    pthread_mutex_lock(&pace_lock);
    for (;;) {
        while (!atomic_load(&job_count)) pthread_cond_wait(&pace_cond, &pace_lock);
        Job job = jobs[job_head];
        Copy *copy = &copies[job_head];
        pthread_mutex_unlock(&pace_lock);
        if (job.seq) vk_wait_seq(job.seq);  // (a generated picture: not timed before it exists)
        uint32_t image = 0;
        VkResult r = vk_exiting() ? VK_NOT_READY : copy_picture(&job, copy, &image);
        bool have = r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
        uint64_t now = plat_now_ns(), due = last + job.half_ns;
        if (have && due > now) SDL_DelayPrecise(due - now);
        // (the schedule, not the clock: waking late or a slow present must not add up, or the pacer limits the game)
        last = due > now ? due : now;
        if (have && !vk_exiting()) {
            VkPresentInfoKHR pi = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1,
                                   .pWaitSemaphores = &copied[image], .swapchainCount = 1, .pSwapchains = &g_vk.swapchain,
                                   .pImageIndices = &image};
            vk_queue_lock();
            r = vkQueuePresentKHR(g_vk.queue, &pi);
            vk_queue_unlock();
            if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) copied[image] = VK_NULL_HANDLE;  // (may be left signalled)
        }
#ifdef __ANDROID__  // (SUBOPTIMAL: said whenever the system turns the image, device.c frame_end)
        if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR) atomic_store(&stale, true);
#else
        if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) atomic_store(&stale, true);
#endif
        uint64_t shown = plat_now_ns();
        pthread_mutex_lock(&pace_lock);
        if (job.gen) {
            gen_at = shown;
            st_gen++;
            if (real_at) st_gap2 += gen_at - real_at, st_ngap2++, real_at = 0;
        } else {
            real_at = shown;
            st_real++;
            if (gen_at) st_gap1 += real_at - gen_at, st_ngap1++, gen_at = 0;
        }
        job_head = (job_head + 1) % JOBS;
        atomic_fetch_sub(&job_count, 1);
        pthread_cond_broadcast(&pace_done);
    }
    return NULL;
}

static void wait_jobs(int most) {
    if (atomic_load(&job_count) <= most) return;
    if (vk_exiting()) {  // (the pacer may be stuck behind a lock the exiting thread holds: not for ever)
        for (int i = 0; i < 200 && atomic_load(&job_count) > most; i++) SDL_Delay(1);
        return;
    }
    pthread_mutex_lock(&pace_lock);
    while (atomic_load(&job_count) > most) pthread_cond_wait(&pace_done, &pace_lock);
    pthread_mutex_unlock(&pace_lock);
}

void vk_fg_flush(void) { wait_jobs(0); }
bool vk_fg_idle(void) { return !atomic_load(&job_count); }
void vk_fg_wait_room(void) { wait_jobs(2); }  // (the last frame's pair may still be waiting its turn: the game keeps recording)

uint32_t vk_fg_picture(void) {
    wait_jobs(JOBS - 1);
    pthread_mutex_lock(&pace_lock);
    uint32_t i = (job_head + (uint32_t)atomic_load(&job_count)) % JOBS;
    pthread_mutex_unlock(&pace_lock);
    return i;
}

void vk_fg_pace_present(VkImage picture, uint64_t seq, bool gen) {
    // (a little under half: where the pacer is what limits, the game's interval then shrinks to what the GPU can do)
    double half = interval_ns * 0.45;
    if (half > 33e6) half = 33e6;
    pthread_mutex_lock(&pace_lock);
    jobs[(job_head + (uint32_t)atomic_load(&job_count)) % JOBS] = (Job){picture, seq, (uint64_t)half, gen};
    atomic_fetch_add(&job_count, 1);
    pthread_cond_signal(&pace_cond);
    pthread_mutex_unlock(&pace_lock);
}

bool vk_fg_swapchain_stale(void) { return atomic_exchange(&stale, false); }

// ------------------------------------------------------------------ the light method
// For slow GPUs: one pass, no optical flow. Each pixel of the middle picture is looked up half a step back in the
// current picture and half a step on in the previous one along the game's own motion vectors. The vector wanted is that
// of what will be at the pixel, not of what is there now, so it is searched for in three steps, each from where the last
// one leads; twice: with the closest surface around each place (an object's edge moves with the object), and with the
// place itself. The second is taken where its two samples agree better. Where they still differ something is covered in
// one picture: the current one is shown, or the previous one if what the vector leads to in the current does not move
// that way (it is what covers). The HUD is taken from the presented picture.
// (Chosen by scoring variants against real middle frames, 28 of them; the obvious "nearest or farthest vector, whichever
// the current picture confirms" had half again the error at edges.)
static const char *const LIGHT_GLSL =
    "#version 450\n"
    "layout(local_size_x = 8, local_size_y = 8) in;\n"
    "layout(binding = 0) uniform sampler2D cur;\n"      // presented (with the HUD)
    "layout(binding = 1) uniform sampler2D hud;\n"      // the same without the HUD
    "layout(binding = 2) uniform sampler2D prev;\n"     // the last one without the HUD
    "layout(binding = 3) uniform sampler2D depth;\n"
    "layout(binding = 4) uniform sampler2D motion;\n"   // render pixels, to the previous position
    "layout(binding = 5, rgba8) uniform writeonly image2D o;\n"
    "layout(push_constant) uniform PC { vec2 jitter; } pc;\n"  // render pixels: depth and motion lie on the jittered picture
    "vec2 rs = vec2(textureSize(depth, 0));\n"
    "ivec2 texel(vec2 uv) { return clamp(ivec2(floor(uv * rs + pc.jitter)), ivec2(0), ivec2(rs) - 1); }\n"
    "vec2 vector(vec2 uv) { return texelFetch(motion, texel(uv), 0).rg / rs; }\n"
    "vec2 closest(vec2 uv) {\n"                         // the vector of the closest surface around uv
    "  ivec2 p = texel(uv), best = p;\n"
    "  float z = texelFetch(depth, p, 0).r;\n"
    "  const ivec2 at[4] = ivec2[4](ivec2(-2, -2), ivec2(2, -2), ivec2(-2, 2), ivec2(2, 2));\n"
    "  for (int i = 0; i < 4; i++) {\n"
    "    ivec2 q = clamp(p + at[i], ivec2(0), ivec2(rs) - 1);\n"
    "    float d = texelFetch(depth, q, 0).r;\n"
    "    if (d < z) z = d, best = q;\n"
    "  }\n"
    "  return texelFetch(motion, best, 0).rg / rs;\n"
    "}\n"
    "bool inside(vec2 p) { return all(greaterThanEqual(p, vec2(0.0))) && all(lessThanEqual(p, vec2(1.0))); }\n"
    "float look(vec2 uv, vec2 m, out vec3 a, out vec3 b) {\n"  // both samples along m; how much they differ
    "  vec2 ua = uv + 0.5 * m, ub = uv - 0.5 * m;\n"
    "  a = textureLod(prev, ua, 0.0).rgb, b = textureLod(hud, ub, 0.0).rgb;\n"
    "  if (!inside(ua)) a = b;\n"
    "  if (!inside(ub)) b = a;\n"
    "  vec3 d = abs(a - b);\n"
    "  return max(d.r, max(d.g, d.b));\n"
    "}\n"
    "void main() {\n"
    "  ivec2 px = ivec2(gl_GlobalInvocationID.xy), size = imageSize(o);\n"
    "  if (any(greaterThanEqual(px, size))) return;\n"
    "  vec3 c = texelFetch(cur, px, 0).rgb, h = texelFetch(hud, px, 0).rgb;\n"
    "  bool ui = any(greaterThan(abs(c - h), vec3(1.5 / 255.0)));\n"
    "  const ivec2 near[4] = ivec2[4](ivec2(-2, -1), ivec2(1, -2), ivec2(2, 1), ivec2(-1, 2));\n"  // (a dark window over
    "  for (int i = 0; i < 4 && !ui; i++) {\n"  // something dark: the same colour with and without it, here and there)
    "    ivec2 q = clamp(px + near[i], ivec2(0), size - 1);\n"
    "    ui = any(greaterThan(abs(texelFetch(cur, q, 0).rgb - texelFetch(hud, q, 0).rgb), vec3(1.5 / 255.0)));\n"
    "  }\n"
    "  if (ui) { imageStore(o, px, vec4(c, 1.0)); return; }\n"
    "  vec2 uv = (vec2(px) + 0.5) / vec2(size), m = closest(uv), m2 = vector(uv);\n"
    "  for (int i = 0; i < 2; i++) m = closest(uv - 0.5 * m), m2 = vector(uv - 0.5 * m2);\n"
    "  vec3 a, b, a2, b2;\n"
    "  float d = look(uv, m, a, b), d2 = look(uv, m2, a2, b2);\n"
    "  if (d2 + 0.04 < d) m = m2, a = a2, b = b2, d = d2;\n"
    "  float off = length((vector(uv - 0.5 * m) - m) * rs);\n"
    "  vec3 one = off > max(1.0, 0.15 * length(m * rs)) ? a : b;\n"
    "  imageStore(o, px, vec4(mix(mix(a, b, 0.5), one, smoothstep(0.12, 0.35, d)), 1.0));\n"
    "}\n";

static bool light;                    // [Upscaler] FrameGeneration = Light
static TexBackend img_hist[2];        // the pictures without the HUD: this frame's and the last one's, in turn
static uint32_t hist_at;
static VkDescriptorSetLayout light_set_layout;
static VkPipelineLayout light_layout;
static VkPipeline light_pipe;

static bool light_init(VkFormat f, VkImageUsageFlags u) {
    const VkDescriptorType s = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorType types[6] = {s, s, s, s, s, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    return vk_own_image(&img_hist[0], f, ow, oh, u) && vk_own_image(&img_hist[1], f, ow, oh, u) &&
           make_compute(LIGHT_GLSL, "fg_light.comp", types, 6, 8, &light_set_layout, &light_layout, &light_pipe);
}

static void light_dispatch(VkCommandBuffer cb, TexBackend *hud, TexBackend *prev, TexBackend *depth, TexBackend *motion,
                           const float jitter[2]) {
    const VkDescriptorType s = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const Bind b[6] = {{.type = s, .img = &img_cur}, {.type = s, .img = hud, .linear = true},
                       {.type = s, .img = prev, .linear = true}, {.type = s, .img = depth}, {.type = s, .img = motion},
                       {.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .img = &img_out}};
    VkDescriptorSet set = make_set(light_set_layout, b, 6);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, light_pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, light_layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(cb, light_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, jitter);
    vkCmdDispatch(cb, (ow + 7) / 8, (oh + 7) / 8, 1);
}

// ------------------------------------------------------------------ setup
static void ffx_log(const char *msg) { LOG("[fg] %s\n", msg); }

static void off(const char *why, int rc) {
    LOG("[fg] %s (%d): frame generation is off\n", why, rc);
    g_fg_on = false;
}

void vk_fg_init(uint32_t render_w, uint32_t render_h, uint32_t out_w, uint32_t out_h) {
    if (!g_config.framegen) return;
    rw = render_w, rh = render_h, ow = out_w, oh = out_h;
    light = g_config.framegen == FG_LIGHT;
    if (!light && g_vk.api11) { LOG("[fg] FSR 3.1 frame generation needs Vulkan 1.2: off (Light does not)\n"); return; }
    if (!light && !g_vk.fg_features) {
        LOG("[fg] this GPU lacks what frame generation needs (subgroup quad and arithmetic operations in compute, extended "
            "storage image formats, storage reads and writes without a format): off\n");
        return;
    }
    VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkFormat f = VK_FORMAT_R8G8B8A8_UNORM;
    if (!vk_own_image(&img_cur, f, ow, oh, u) || !vk_own_image(&img_src, f, ow, oh, u) ||
        !vk_own_image(&img_out, f, ow, oh, u | VK_IMAGE_USAGE_STORAGE_BIT)) {
        off("its images could not be made", 0);
        return;
    }
    if (light && !light_init(f, u)) { off("the light method could not be set up", 0); return; }
    ffxVkPortableSetLog(ffx_log);
    FfxVkPortableDeviceInfo di = {.structSize = sizeof di, .instance = g_vk.inst, .physicalDevice = g_vk.phys,
                                  .device = g_vk.dev, .getDeviceProcAddr = vkGetDeviceProcAddr, .queue = g_vk.queue,
                                  .queueFamilyIndex = g_vk.qfam, .shaderFloat16Enabled = g_vk.fsr_fp16,
                                  .shaderStorageImageWriteWithoutFormatEnabled = g_vk.fsr_storage_wo_format};
    ctx_ci = (FfxVkPortableFrameGenerationCreateInfo){.structSize = sizeof ctx_ci, .maxRenderSize = {rw, rh},
                                                      .displaySize = {ow, oh}, .interpolationSourceFormat = f, .outputFormat = f};
    uint64_t t0 = plat_now_ns();
    if (!light) {  // (the light method needs none of AMD's passes or their memory)
        FfxVkPortableResult r = ffxVkPortableFrameGenerationContextCreate(&di, &ctx_ci, &ctx);
        if (r != FFX_VK_PORTABLE_OK) { ctx = NULL; off("the context could not be created", r); return; }
    }
    if (!copies_make()) { off("the pacer could not be set up", 0); return; }
    pthread_t th;
    if (pthread_create(&th, NULL, pacer, NULL) != 0) { off("the pacer thread could not be started", 0); return; }
    pthread_detach(th);
    stats = getenv("MHGU_FPS") != NULL;
    g_fg_on = true;
    LOG("[fg] frame generation on (%s): %ux%u (depth and motion %ux%u), ready in %.1f s\n", light ? "Light" : "FSR 3.1", ow, oh,
        rw, rh, (plat_now_ns() - t0) / 1e9);
}

void vk_fg_frame(const FgFrame *f) { frame = *f; }

void vk_fg_tick(void) {
    uint64_t now = plat_now_ns();
    if (tick_ns) {
        double d = (double)(now - tick_ns);
        if (d < 100e6) {  // (longer: a load or a stall, not the game's pace)
            dt_ns = d;
            interval_ns = interval_ns ? interval_ns * 0.9 + d * 0.1 : d;
        }
    }
    tick_ns = now;
    present_no++;
}

// ------------------------------------------------------------------ MHGU_FG_DUMP
static struct { VkSpan span; char name[64]; } dump[4];
static int ndump, dump_every = -1, dump_sets;
static bool dump_ready;  // a set is complete (saved at once: writing a PNG between two of its frames would stall the game)
static uint64_t dump_count;

static void dump_copy(VkCommandBuffer cb, TexBackend *b, const char *what, uint64_t k) {
    if (ndump >= 4) return;
    uint64_t size = (uint64_t)ow * oh * 4;
    VkSpan s = vk_readback(4 * size);  // (one buffer for all: a part each)
    s.off += (uint64_t)ndump * size;
    s.ptr = (uint8_t *)s.ptr + (uint64_t)ndump * size;
    VkBufferImageCopy rg = {.bufferOffset = s.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {ow, oh, 1}};
    vkCmdCopyImageToBuffer(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, s.buf, 1, &rg);
    dump[ndump].span = s;
    snprintf(dump[ndump++].name, sizeof dump[0].name, "shots/fg_%02llu_%s.png", (unsigned long long)k, what);
}

static void dump_save(void) {
    if (!dump_ready) return;
    dump_ready = false;
    vk_wait_seq(gen_seq);
    mkdir("shots", 0755);
    uint8_t *px = malloc((size_t)ow * oh * 4);
    for (int i = 0; px && i < ndump; i++) {
        memcpy(px, dump[i].span.ptr, (size_t)ow * oh * 4);
        for (size_t p = 0; p < (size_t)ow * oh; p++) px[p * 4 + 3] = 255;  // (the generated picture's alpha is 0)
        vk_save_png(dump[i].name, px, ow, oh);
    }
    free(px);
    ndump = 0;
}

// ------------------------------------------------------------------ the frame
// The pictures' bytes as they are (the game's RGBA8, sRGB or not); another format is converted.
static void take(VkCommandBuffer cb, TexBackend *from, TexBackend *to) {
    if (from->format == VK_FORMAT_R8G8B8A8_UNORM || from->format == VK_FORMAT_R8G8B8A8_SRGB) {
        VkImageCopy c = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                         .extent = {ow, oh, 1}};
        vkCmdCopyImage(cb, from->image, VK_IMAGE_LAYOUT_GENERAL, to->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    } else {
        VkImageBlit r = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{0, 0, 0}, {(int32_t)ow, (int32_t)oh, 1}},
                         .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffsets = {{0, 0, 0}, {(int32_t)ow, (int32_t)oh, 1}}};
        vkCmdBlitImage(cb, from->image, VK_IMAGE_LAYOUT_GENERAL, to->image, VK_IMAGE_LAYOUT_GENERAL, 1, &r, VK_FILTER_NEAREST);
    }
}

// With VSync, two pictures a frame on a display slower than that are no use: FIFO shows each and slows the game down,
// mailbox drops some, so motion turns uneven for the GPU time. (VSync Off: what the player asked for.)
static _Atomic float refresh_hz;
static void read_refresh(void *unused) {  // (on the main thread: SDL's display calls belong there)
    (void)unused;
    const SDL_DisplayMode *m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(ui_window()));
    if (m) atomic_store(&refresh_hz, m->refresh_rate);
}

static bool display_too_slow(void) {
    if (!config_live_vsync() || !interval_ns) return false;
    static uint64_t asked;
    uint64_t now = plat_now_ns();
    if (!asked || now - asked > 2000000000ull) asked = now, SDL_RunOnMainThread(read_refresh, NULL, false);
    float hz = atomic_load(&refresh_hz);
    if (hz <= 0) return false;
    // (mailbox only loses pictures, so it has more leeway than FIFO; a lower bound to turn back on, not to flicker)
    double made = 2e9 / interval_ns, most = vk_present_is_fifo() ? 1.1 : 1.5;
    static bool slow, told;
    if (made > hz * most) slow = true;
    else if (made < hz * (most - 0.15)) slow = false;
    if (slow && !told) {
        told = true;
        LOG("[fg] VSync on a %.0f Hz display: it cannot show two pictures for each of the game's %.0f a second, so none are "
            "generated (turn VSync off, or cap the frame rate at half the display's)\n", hz, 1e9 / interval_ns);
    }
    return slow;
}

static void light_dump(VkCommandBuffer cb, bool reset, TexBackend *hud) {  // (MHGU_FG_DUMP, both methods)
    if (dump_every < 0) dump_every = getenv("MHGU_FG_DUMP") ? atoi(getenv("MHGU_FG_DUMP")) : 0;
    if (dump_every == 1) dump_every = 2;  // (a set takes two frames)
    if (dump_every > 0 && !reset && dump_sets < 12) {
        uint64_t at = ++dump_count % (uint64_t)dump_every;
        if (at == (uint64_t)dump_every - 1) ndump = 0, dump_copy(cb, &img_cur, "a_prev", (uint64_t)dump_sets);
        else if (at == 0 && ndump == 1) {
            dump_copy(cb, &img_out, "b_generated", (uint64_t)dump_sets);
            dump_copy(cb, &img_cur, "c_current", (uint64_t)dump_sets);
            dump_copy(cb, hud, "d_hudless", (uint64_t)dump_sets);
            dump_sets++;
            dump_ready = true;
        }
        vk_full_barrier(cb);
    }
}

TexBackend *vk_fg_generate(void) {
    FgFrame f = frame;
    frame.valid = false;
    if (!g_fg_on || !f.valid || g_hdr_out || !interval_ns || f.rw != rw || f.rh != rh || f.color->width != ow ||
        f.color->height != oh || f.hudless->width != ow || f.hudless->height != oh || display_too_slow())
        return NULL;
    vk_wait_seq(inflight[inflight_at]);
    vk_end_pass();
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);  // (the pictures' draws, the upscaler's inputs)
    take(cb, f.color, &img_cur);
    if (light) {
        hist_at ^= 1;
        take(cb, f.hudless, &img_hist[hist_at]);
        vk_full_barrier(cb);
        bool fresh = f.reset || last_prepared + 1 != present_no;
        last_prepared = present_no;
        if (!fresh) light_dispatch(cb, &img_hist[hist_at], &img_hist[hist_at ^ 1], f.depth, f.motion, f.jitter);
        vk_full_barrier(cb);
        gen_seq = inflight[inflight_at] = vk_pending_seq();
        inflight_at = (inflight_at + 1) % 3;
        light_dump(cb, fresh, &img_hist[hist_at]);
        return fresh ? NULL : &img_out;
    }
    take(cb, f.hudless, &img_src);
    vk_full_barrier(cb);

    bool reset = f.reset || last_prepared + 1 != present_no;
    float dt = (float)(dt_ns / 1e6);
    if (dt < 1.0f) dt = 1.0f;
    float n = f.cam_near, far = f.cam_far;
    if (!(n > 0.0f) || !(far > n)) n = 8.0f, far = 50000.0f;
    float fovy = f.fovy > 0.05f && f.fovy < 3.0f ? f.fovy : 1.0f;
    VkImageUsageFlags su = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    FfxVkPortableImage src = vk_ffx_image(&img_src, su), cur = vk_ffx_image(&img_cur, su);

    FfxVkPortableFrameGenerationPrepareInfo p = {.structSize = sizeof p, .commandBuffer = cb, .renderSize = {rw, rh},
        .jitterOffset = {f.jitter[0], f.jitter[1]}, .motionVectorScale = {1.0f, 1.0f}, .frameTimeMilliseconds = dt,
        .cameraNear = n, .cameraFar = far, .cameraVerticalFovRadians = fovy, .viewSpaceToMeters = 0.01f,
        .minLuminance = 0.0f, .maxLuminance = 1000.0f, .transferFunction = FFX_VK_PORTABLE_TRANSFER_FUNCTION_SRGB,
        .cameraPosition = {f.eye[0], f.eye[1], f.eye[2]}, .cameraUp = {f.up[0], f.up[1], f.up[2]},
        .cameraRight = {f.right[0], f.right[1], f.right[2]}, .cameraForward = {f.forward[0], f.forward[1], f.forward[2]},
        .reset = reset, .frameId = present_no};
    p.depth = vk_ffx_image(f.depth, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT);
    p.motionVectors = vk_ffx_image(f.motion, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT);
    FfxVkPortableResult r = ffxVkPortableFrameGenerationContextPrepare(ctx, &p, &src);
    if (r != FFX_VK_PORTABLE_OK) { off("the prepare pass failed", r); return NULL; }
    last_prepared = present_no;
    vk_full_barrier(cb);

    FfxVkPortableFrameGenerationDispatchInfo d = {.structSize = sizeof d, .commandBuffer = cb, .currentColor = cur,
        .hudlessColor = src, .distortionField = {.structSize = sizeof d.distortionField}, .displaySize = {ow, oh},
        .interpolationRect = {0, 0, ow, oh}, .frameTimeMilliseconds = dt, .cameraNear = n, .cameraFar = far,
        .cameraVerticalFovRadians = fovy, .viewSpaceToMeters = 0.01f, .minLuminance = 0.0f, .maxLuminance = 1000.0f,
        .transferFunction = FFX_VK_PORTABLE_TRANSFER_FUNCTION_SRGB, .reset = reset, .frameId = present_no};
    d.output = vk_ffx_image(&img_out, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT);
    r = ffxVkPortableFrameGenerationContextRecordDispatch(ctx, &d);
    if (r != FFX_VK_PORTABLE_OK) { off("the generation pass failed", r); return NULL; }
    vk_full_barrier(cb);
    gen_seq = inflight[inflight_at] = vk_pending_seq();
    inflight_at = (inflight_at + 1) % 3;

    static bool logged;
    if (!logged) {
        logged = true;
        LOG("[fg] first frame: near %.1f far %.1f fov %.3f, %.1f ms, camera at %.0f %.0f %.0f, forward %.2f %.2f %.2f, up "
            "%.2f %.2f %.2f\n", n, far, fovy, dt, f.eye[0], f.eye[1], f.eye[2], f.forward[0], f.forward[1], f.forward[2],
            f.up[0], f.up[1], f.up[2]);
    }
    light_dump(cb, reset, &img_src);
    return reset ? NULL : &img_out;  // (after a reset it is only a copy of this frame's)
}

void vk_fg_after_present(void) {
    dump_save();
    if (!stats) return;
    uint64_t now = plat_now_ns();
    if (!st_t0) st_t0 = now;
    if (now - st_t0 < 2000000000ull) return;
    pthread_mutex_lock(&pace_lock);
    double s = (now - st_t0) / 1e9;
    if (st_gen)
        LOG("[fg] %.1f real + %.1f generated frames a second shown after them; generated -> real %.1f ms, real -> next "
            "generated %.1f ms (game's frame %.1f ms)\n", st_real / s, st_gen / s,
            st_ngap1 ? st_gap1 / 1e6 / st_ngap1 : 0.0, st_ngap2 ? st_gap2 / 1e6 / st_ngap2 : 0.0, interval_ns / 1e6);
    st_t0 = now, st_real = st_gen = st_gap1 = st_ngap1 = st_gap2 = st_ngap2 = 0;
    pthread_mutex_unlock(&pace_lock);
}
