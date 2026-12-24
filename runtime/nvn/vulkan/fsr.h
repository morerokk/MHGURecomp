// FSR 3.1 upscaling of the game's 3D picture ([Upscaler] FSR = On): runtime/nvn/vulkan/fsr.c. The hook points in
// exec.c and device.c are marked "FSR:"; with FSR off none of them changes anything.
#pragma once
#include "shaders.h"
#include "vk.h"

struct FfxVkPortableImage;

// A draw as the game recorded it, before its render pass begins (exec.c draw()).
typedef struct {
    NvnTexture *color0, *depth;  // its render targets (colour target 0, depth / stencil)
    NvnTexture *tex[16];         // the textures its fragment stage samples
    int ntex;
    uint32_t count;              // vertices (or indices)
    bool depth_write;            // it writes depth
    bool depth_test;             // it tests depth
    const uint64_t *vubuf;       // its vertex stage's uniform buffers: (guest address, size) pairs
    int nvubuf;
    float vp_w, vp_h;            // its viewport's size (the game's pixels: the render size's)
} FsrDraw;

extern bool g_fsr_on;  // FSR is on and works (set once at start-up: vk_fsr_init)

void vk_fsr_init(void);                    // device.c, once the device exists
void vk_fsr_draw(const FsrDraw *d);        // exec.c draw(): may run FSR (the start of the HUD) before this draw
// exec.c, from the start of the HUD to the frame's present: the game's full-screen image, the window texture it is
// copied to, and the depth target drawn with them, as stand-ins at the output size (else t itself). depth: t is a
// depth target of a pass whose colour targets have stand-ins.
NvnTexture *vk_fsr_map(NvnTexture *t, bool depth);
NvnTexture *vk_fsr_present(NvnTexture *t);  // device.c backend_present: the texture to show (its stand-in)
// FG: true after the game's final draw (the full-screen image -> the window texture): exec.c draw() records it once
// more, and until vk_fsr_replay_end it reads the picture as it was before the HUD and writes one of its own.
bool vk_fsr_replay_begin(const FsrDraw *d);
void vk_fsr_replay_end(void);
// (framegen.c) an image of its own in GENERAL, and it as FFX takes it
bool vk_own_image(TexBackend *b, VkFormat f, uint32_t w, uint32_t h, VkImageUsageFlags usage);
// A compute pipeline from GLSL and a set for it (framegen.c's light method uses them too)
bool make_compute(const char *src, const char *name, const VkDescriptorType *types, uint32_t n, uint32_t push,
                  VkDescriptorSetLayout *set_layout, VkPipelineLayout *layout, VkPipeline *pipe);
typedef struct { VkDescriptorType type; TexBackend *img; VkBuffer buf; VkDeviceSize off, size; bool linear; } Bind;
VkDescriptorSet make_set(VkDescriptorSetLayout layout, const Bind *b, uint32_t n);
struct FfxVkPortableImage vk_ffx_image(TexBackend *b, VkImageUsageFlags usage);
bool vk_fsr_scene_depth(NvnTexture *t);  // t is the 3D scene's depth and the HUD has not begun (exec.c, FG)
bool vk_fsr_input(NvnTexture *t);  // t is the full-screen image FSR upscales (kept RGBA8: textures.c vk_rt_widen)

// ---- object motion ([Upscaler] ObjectMotion): a scene draw is drawn a second time through a variant of its vertex
// shader that stores each vertex's clip position (gl_Position) in a buffer, indexed by gl_VertexIndex; the next frame's
// copy of the same draw gives the previous positions (fsr.c "object motion").
#define FSR_CAP_OUT_BINDING 30   // the variant's bindings (set 0; the translator uses 0-22 and 32+): positions out
#define FSR_CAP_BASE_BINDING 31  // ivec4 x: added to gl_VertexIndex
extern bool g_fsr_objvel;        // object motion on and possible (vertexPipelineStoresAndAtomics)

typedef struct FsrCapProg {
    _Atomic int state;           // 0 not built, 1 building, 2 ready, 3 failed
    char *src;                   // the vertex shader's GLSL until the variant is built
    VkShaderModule vs;
    VkBindingInfo binds[96];
    int nbinds;
    VkDescriptorSetLayout set0;  // the variant's only descriptor set (the vertex stage's, plus the two above)
    VkPipelineLayout layout;
} FsrCapProg;

typedef struct {
    NvnTexture *color0, *depth;  // the draw's render targets
    uint64_t vs_code;            // its vertex program (guest address)
    uint64_t vbuf[16];           // its vertex buffers (guest addresses of the streams it reads, else 0)
    uint32_t used_streams;
    uint64_t iaddr;              // its index buffer (guest address; 0: not indexed)
    uint32_t mode, count, first;
    int32_t base_vertex;
    const void *idx;             // the indices as drawn (NULL: not indexed), itype, icount; read from gidx (cached guest
    const void *gidx;            // memory, the same values) where set: the transient copy is write-combined, slow to read
    VkIndexType itype;
    uint32_t icount;
    // its vertex input (exec.c PipeKey), for the capture pipeline
    uint32_t attr_mask, attr_fmt[32], attr_off[32], attr_bind[32], stride[17], divisor[17];
    uint8_t topology, restart;
    VkRenderPass rp;
    bool depth_write;            // false: a depth-tested, not depth-writing draw of a skinned mesh (blended)
    bool skinned;                // its vertex shader indexes a constant buffer with a register (bone palettes)
    const uint64_t *vubuf;       // its vertex stage's uniform buffers: 18 (guest address, size) pairs
} FsrCapture;

FsrCapProg *vk_fsr_capprog_new(const char *vs_glsl);  // exec.c compile_program (keeps a copy of the source)
// exec.c draw(), after a depth-writing scene draw: true = record it again with *pipe and the variant's set 0, whose
// FSR_CAP_BASE_BINDING gets *base.
bool vk_fsr_capture(const FsrCapture *c, FsrCapProg *cp, VkPipeline *pipe, int32_t *base);
VkDescriptorBufferInfo vk_fsr_cap_buffer(void);      // the positions buffer (FSR_CAP_OUT_BINDING)
void vk_run_job(void (*fn)(void *), void *arg);      // (exec.c: on the shader build threads)
