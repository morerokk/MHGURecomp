// Where the GPU was when the device was lost (VK_ERROR_DEVICE_LOST: "vkQueueSubmit failed: -4"), in the log.
//
// The driver only says that it gave up, one or more submissions after the one that hung. So, with Compatibility mode on
// (the setting such players are asked to try; MHGU_GPU_STEPS=1 / 0 alone), each step of a submission - a render pass, a
// dispatch, a copy, the window picture - is numbered, and the GPU writes its number into host memory as it gets there.
// The renderer has a full barrier before every step already (vk.h, "Synchronisation model"), and the write sits right
// behind it: a number that arrived means everything before that step is finished. The small barrier after the write only
// makes the driver flush it to memory (a hang right after it would leave it in a GPU cache), nothing waits for it. So
// the markers add no ordering between steps that could hide a hang. The memory stays readable once the device is lost.
// The report names the last step that started, and for a pass its programs by the hashes of the game's shader code
// (Prog.chash, the same on every computer: chash in cache/programs.bin finds the source).
//
// MHGU_GPU_LOST_TEST=<frame>,<step>: a device loss made up at that frame, as if the GPU stopped in that step of the
// submission (1 the first; 0: after it had finished everything). To test the report; the GPU itself is fine.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../log.h"
#include "../../platform.h"
#include "../../rt.h"
#include "vk.h"

#define STEPS 2048u     // (~60 a frame; more than the submissions in flight can hold)
#define STEP_PROGS 40
#define SENT 64u

typedef struct {
    uint32_t id;  // what the GPU writes (0: never used)
    uint64_t seq;
    enum { KIND_WORK, KIND_UPLOAD, KIND_END } kind;
    char label[80];
    uint32_t draws, max_inst, nprog;
    uint64_t verts;
    struct { uint64_t vs, fs; uint32_t n; } prog[STEP_PROGS];
} Step;

uint64_t vk_frame_counter(void);  // (device.c: frames presented)

bool g_vk_steps;
static Step *steps;
static uint32_t last_id;
static Step *cur;  // the step draws are counted into
static VkBuffer mark_buf;
static VmaAllocation mark_mem;
static volatile uint32_t *marks;
static uint64_t sent_ns[SENT], sent_seq[SENT];

static int test_step = -1, test_countdown;
static uint64_t test_frame, test_seq;
static uint32_t test_n;
static bool test_cut;

void vk_steps_init(bool on) {
    uint64_t ram = 0, ram_free = 0, commit_free = 0;
    if (plat_memory_status(&ram, &ram_free, &commit_free))
        LOG("[vk] memory: %.1f GB RAM, %.1f GB of it free\n", ram / 1073741824.0, ram_free / 1073741824.0);
    if (!on) return;
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = STEPS * 4, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST, .requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                  .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
    VmaAllocationInfo info;
    steps = calloc(STEPS, sizeof *steps);
    if (!steps || vmaCreateBuffer(g_vk.vma, &bi, &ai, &mark_buf, &mark_mem, &info) != VK_SUCCESS) {
        LOG("[gpu] no memory for the step markers: off\n");
        return;
    }
    marks = info.pMappedData;
    memset((void *)marks, 0, STEPS * 4);
    const char *t = getenv("MHGU_GPU_LOST_TEST");
    unsigned long long f;
    int n;
    if (t && sscanf(t, "%llu,%d", &f, &n) == 2) test_frame = f, test_step = n;
    g_vk_steps = true;
    LOG("[gpu] step markers on: if the device is lost, the log says in which step\n");
}

static Step *mark(VkCommandBuffer cb, int kind) {
    uint32_t id = ++last_id ? last_id : ++last_id;
    Step *s = &steps[id % STEPS];
    s->id = 0;
    s->seq = vk_pending_seq();
    s->kind = kind;
    s->label[0] = 0;
    s->draws = s->max_inst = s->nprog = 0;
    s->verts = 0;
    s->id = id;
    if (test_step > 0 && vk_frame_counter() >= test_frame && kind != KIND_UPLOAD && !test_cut) {  // (debug)
        if (test_seq != s->seq) test_seq = s->seq, test_n = 0;
        if (++test_n > (uint32_t)test_step) test_cut = true;
    }
    if (test_cut) return s;
    VkDeviceSize off = (VkDeviceSize)(id % STEPS) * 4;
    vkCmdFillBuffer(cb, mark_buf, off, 4, id);
    VkBufferMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                               .dstAccessMask = VK_ACCESS_HOST_READ_BIT, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .buffer = mark_buf, .offset = off, .size = 4};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &b, 0, NULL);
    return s;
}

// A step begins (outside a render pass, after a full barrier).
void vk_step_(VkCommandBuffer cb, const char *fmt, ...) {
    Step *s = mark(cb, KIND_WORK);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->label, sizeof s->label, fmt, ap);
    va_end(ap);
    cur = s;
}

// The upload command buffer begins: it runs before the submission's other steps, whenever it was recorded.
void vk_step_upload_(VkCommandBuffer cb) { snprintf(mark(cb, KIND_UPLOAD)->label, sizeof cur->label, "uploads of textures and buffers"); }

void vk_step_draw_(const uint64_t chash[2], uint32_t count, uint32_t inst) {
    Step *s = cur;
    if (!s) return;
    s->draws++;
    s->verts += (uint64_t)count * inst;
    if (inst > s->max_inst) s->max_inst = inst;
    for (uint32_t i = 0; i < s->nprog && i < STEP_PROGS; i++)
        if (s->prog[i].vs == chash[0] && s->prog[i].fs == chash[1]) { s->prog[i].n++; return; }
    if (s->nprog < STEP_PROGS) s->prog[s->nprog].vs = chash[0], s->prog[s->nprog].fs = chash[1], s->prog[s->nprog].n = 1;
    s->nprog++;  // (past STEP_PROGS: only counted, a draw at a time)
}

// The submission's last command.
void vk_steps_end_(VkCommandBuffer cb) {
    vk_full_barrier(cb);
    snprintf(mark(cb, KIND_END)->label, sizeof cur->label, "end of the submission");
    cur = NULL;
}

void vk_steps_sent_(uint64_t seq) { sent_seq[seq % SENT] = seq, sent_ns[seq % SENT] = plat_now_ns(); }

bool vk_steps_lost_test_(void) {  // (debug) is this vkQueueSubmit the one to fail?
    if (test_step < 0 || vk_frame_counter() < test_frame || (test_step > 0 && !test_cut)) return false;
    if (++test_countdown < 3) return false;
    vkQueueWaitIdle(g_vk.queue);
    return true;
}

static int step_order(const void *pa, const void *pb) {
    const Step *a = *(Step *const *)pa, *b = *(Step *const *)pb;
    if (a->seq != b->seq) return a->seq < b->seq ? -1 : 1;
    if ((a->kind == KIND_UPLOAD) != (b->kind == KIND_UPLOAD)) return a->kind == KIND_UPLOAD ? -1 : 1;
    return a->id < b->id ? -1 : a->id > b->id;
}

static void log_programs(const Step *s) {
    uint32_t n = s->nprog < STEP_PROGS ? s->nprog : STEP_PROGS;
    for (uint32_t i = 0; i < n; i += 3) {
        char l[240];
        int o = 0;
        for (uint32_t k = i; k < n && k < i + 3; k++)
            o += snprintf(l + o, sizeof l - o, "  %016llx/%016llx x%u", (unsigned long long)s->prog[k].vs,
                          (unsigned long long)s->prog[k].fs, s->prog[k].n);
        LOG("[gpu]     programs%s\n", l);
    }
    if (s->nprog > n) LOG("[gpu]     and %u more draws with other programs\n", s->nprog - n);
}

// The device is lost, or a submission isn't finished after 10 s: what is known about it. From any thread.
void vk_lost_report(const char *what) {
    static int told;
    if (__atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) >= 2) return;  // (a wait that timed out, then the loss)
    uint64_t now = plat_now_ns(), ram = 0, ram_free = 0, commit_free = 0;
    VkDeviceSize used = 0;
    if (g_vk.vma) {
        VmaBudget bud[VK_MAX_MEMORY_HEAPS];
        memset(bud, 0, sizeof bud);
        vmaGetHeapBudgets(g_vk.vma, bud);
        for (int i = 0; i < VK_MAX_MEMORY_HEAPS; i++) used += bud[i].statistics.blockBytes;
    }
    if (plat_memory_status(&ram, &ram_free, &commit_free))
        LOG("[gpu] %s: %.1f GB RAM, %.1f GB free, %.1f GB more can be allocated; the game has %.0f MB of GPU memory\n", what,
            ram / 1073741824.0, ram_free / 1073741824.0, commit_free / 1073741824.0, used / 1048576.0);
    else LOG("[gpu] %s: the game has %.0f MB of GPU memory\n", what, used / 1048576.0);
    if (!g_vk_steps) {
        LOG("[gpu] where the GPU stopped is not known: with Compatibility mode on (settings, Graphics) the next log says it\n");
        return;
    }
    static Step *order[STEPS];
    uint32_t n = 0;
    for (uint32_t i = 0; i < STEPS; i++)
        if (steps[i].id) order[n++] = &steps[i];
    qsort(order, n, sizeof order[0], step_order);
    int at = -1;
    for (uint32_t i = 0; i < n; i++)
        if (marks[order[i]->id % STEPS] == order[i]->id) at = (int)i;
    if (at < 0) { LOG("[gpu] no step marker arrived\n"); return; }
    const Step *s = order[at], *next = (uint32_t)at + 1 < n ? order[at + 1] : NULL;
#define WAS_SENT(q) (sent_seq[(q) % SENT] == (q))
    if (s->kind == KIND_END) {
        if (!next || !WAS_SENT(next->seq))
            LOG("[gpu] the GPU had finished everything it was given (submission %llu the last): not stopped in the game's work\n",
                (unsigned long long)s->seq);
        else
            LOG("[gpu] the GPU finished submission %llu and never started %llu (sent %.0f ms ago)\n", (unsigned long long)s->seq,
                (unsigned long long)next->seq, (now - sent_ns[next->seq % SENT]) / 1e6);
        return;
    }
    uint32_t first = (uint32_t)at, last = (uint32_t)at, newer = 0;
    while (first > 0 && order[first - 1]->seq == s->seq) first--;
    while (last + 1 < n && order[last + 1]->seq == s->seq) last++;
    for (uint64_t q = s->seq + 1; q < s->seq + SENT && WAS_SENT(q); q++) newer++;
    LOG("[gpu] the GPU stopped in step %u of %u of submission %llu (sent %.0f ms ago, %u sent after it): %s\n", (uint32_t)at - first + 1,
        last - first + 1, (unsigned long long)s->seq, WAS_SENT(s->seq) ? (now - sent_ns[s->seq % SENT]) / 1e6 : 0.0, newer, s->label);
    if (s->draws) {
        LOG("[gpu]     %u draws, %llu vertices, at most %u instances in one\n", s->draws, (unsigned long long)s->verts, s->max_inst);
        log_programs(s);
    }
    for (uint32_t i = (uint32_t)at >= first + 3 ? (uint32_t)at - 3 : first; i < (uint32_t)at; i++)
        LOG("[gpu]   finished: step %u: %s, %u draws\n", i - first + 1, order[i]->label, order[i]->draws);
    for (uint32_t i = (uint32_t)at + 1; i <= last && i <= (uint32_t)at + 2; i++)
        LOG("[gpu]   not started: step %u: %s, %u draws\n", i - first + 1, order[i]->label, order[i]->draws);
}
