// What a frame that filled the command memory was drawing (cmdbuf.c, #537): the log can't tell from the backtrace, as
// the game queues its draws and its render thread records them later, so whoever queued them is long gone. But the
// frame's records are all still there. Each draw's commands (its bindings and constants, then the draw) are counted for
// the model whose vertex buffer it uses, or else for the texture bound for it (effects, menus and terrain made by the
// game have vertices of their own), and the model or texture is looked up in the game's list of loaded files: its
// name, the archive it came in, and the mods that changed that archive. An archive of another size than the file of its
// name was swapped as it loaded (Skin Loader keeps its skins in the save folder): that is said instead.
//
// That names what was drawn, not who asked for it: a plugin that makes the game draw one of its own models thousands
// of times shows up as that model, from the game.
//
// The game's side (checked on a running game, 2026-12-23):
//   the resource manager (*0x2326a64) holds a hash table of cResource * (in its 0x33cf0 bytes)
//   cResource: +4 u16 0x5253, +8 char path[64] (no extension)
//   rArchive   +0x54 the size of the file it was read from, +0x64 its files, cResource *[+0x68 count]
//   rModel     +0xa4 its vertex buffer: +0x14 u32 size, +0x20 NVNbuffer * (objects.c: its address first)
//   rTexture   +0xd0 its texture: +0x3c NVNtexture *
#include <stdlib.h>
#include <string.h>

#include "../mods.h"
#include "../romfs.h"
#include "nvn.h"

#define G_RESOURCES  0x2326a64u
#define MANAGER_SIZE 0x33cf0u
#define VT_ARCHIVE   0x1992808u
#define VT_MODEL     0x1992f34u
#define VT_TEXTURE   0x19936dcu
#define RES_MAGIC    0x5253u
#define TOP 10  // (lines)

typedef struct { uint64_t key, end; uint32_t res; } Loaded;  // a model's vertices [key, end), or a texture (host object)
typedef struct { Loaded *v; int n, cap; } LoadedList;
typedef struct { uint32_t res; uint32_t draws; uint64_t bytes; } Group;  // res 0: neither a model nor a texture file
typedef struct { Group *v; int n, cap; } Groups;

// (a crash report must not crash: the game may be changing these as they are read)
static uint32_t rd32(uint32_t a) { return !(a & 3) && kernel_mapped(a, 4) ? LD32(a) : 0; }
static uint64_t rd64(uint32_t a) { return (uint64_t)rd32(a + 4) << 32 | rd32(a); }

static bool is_res(uint32_t r) { return r && (rd32(r + 4) & 0xFFFF) == RES_MAGIC && kernel_mapped(r, 0x6c); }

static void res_name(uint32_t r, char out[65]) {
    int n = 0;
    for (; n < 64; n++) {
        uint8_t ch = LD8(r + 8 + (uint32_t)n);
        if (!ch) break;
        out[n] = ch >= 0x20 && ch < 0x7f ? (char)ch : '?';
    }
    out[n] = 0;
}

static void loaded_add(LoadedList *l, uint64_t key, uint64_t size, uint32_t res) {
    if (!key) return;
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 1024;
        Loaded *v = realloc(l->v, (size_t)cap * sizeof *v);
        if (!v) return;
        l->v = v, l->cap = cap;
    }
    l->v[l->n++] = (Loaded){key, key + size, res};
}
static int by_key(const void *a, const void *b) {
    uint64_t x = ((const Loaded *)a)->key, y = ((const Loaded *)b)->key;
    return x < y ? -1 : x > y;
}
static uint32_t loaded_find(const LoadedList *l, uint64_t key) {
    int lo = 0, hi = l->n;  // (the last one that starts at or before key)
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (l->v[mid].key <= key) lo = mid + 1; else hi = mid;
    }
    return lo && key < l->v[lo - 1].end ? l->v[lo - 1].res : 0;
}

static void group_add(Groups *g, uint32_t res, uint32_t draws, uint64_t bytes) {
    int i = 0;
    while (i < g->n && g->v[i].res != res) i++;
    if (i == g->n) {
        if (g->n == g->cap) {
            int cap = g->cap ? g->cap * 2 : 256;
            Group *v = realloc(g->v, (size_t)cap * sizeof *v);
            if (!v) return;
            g->v = v, g->cap = cap;
        }
        g->v[g->n++] = (Group){res, 0, 0};
    }
    g->v[i].draws += draws, g->v[i].bytes += bytes;
}
static int by_bytes(const void *a, const void *b) {
    uint64_t x = ((const Group *)a)->bytes, y = ((const Group *)b)->bytes;
    return x > y ? -1 : x < y;
}

typedef struct {
    const LoadedList *models, *textures;
    Groups groups;
    uint64_t vertices, since;  // vertex buffer 0; the bytes recorded since the last draw
    const NvnDescPool *pool;
    uint32_t tex;              // the file of the texture bound first since the last draw (none bound: as before it)
    bool tex_new;
    uint32_t draws;
    uint64_t bytes;
} Walk;

// The records of one piece of command memory, in the order they were recorded
static void walk(Walk *w, uint64_t at, uint64_t used) {
    for (uint64_t p = 0; p + sizeof(CmdRec) <= used;) {
        const CmdRec *r = cmd_rec(at + p);
        if (!r) return;
        w->since += r->size, w->bytes += r->size;
        uint64_t room = r->size - sizeof *r;
        switch (r->op) {
        case CMD_SET_TEXTURE_POOL: w->pool = (const NvnDescPool *)(uintptr_t)r->x[0]; break;
        case CMD_BIND_VERTEX_BUFFERS:
            if (r->x[0] == 0 && r->x[1] && room >= 8) memcpy(&w->vertices, r->extra, 8);
            break;
        case CMD_BIND_TEXTURES:  // (stage, first, count): the fragment stage's
            for (uint64_t i = 0; r->x[0] == 1 && !w->tex_new && i < r->x[2] && i < room / 8; i++) {
                uint64_t h;
                memcpy(&h, r->extra + i * 8, 8);
                uint32_t id = h & 0xFFFFF;
                if (!h || !w->pool || id >= (uint32_t)w->pool->count) continue;
                uint32_t res = loaded_find(w->textures, (uintptr_t)((const NvnTexEntry *)w->pool->entries)[id].tex);
                if (res) w->tex = res, w->tex_new = true;
            }
            break;
        case CMD_DRAW_ARRAYS: case CMD_DRAW_ELEMENTS: case CMD_DRAW_ARRAYS_INDIRECT: case CMD_DRAW_ELEMENTS_INDIRECT: {
            uint32_t model = loaded_find(w->models, w->vertices);
            group_add(&w->groups, model ? model : w->tex, 1, w->since);
            w->draws++, w->since = 0, w->tex_new = false;
            break;
        }
        }
        p += r->size;
    }
}

static void mod_names(uint64_t mods, char *out, size_t size) {
    size_t n = 0;
    out[0] = 0;
    for (int i = 0; i < 64; i++) {
        if (!(mods >> i & 1)) continue;
        int k = snprintf(out + n, size - n, "%s%s", n ? " + " : "", mods_layer_mod(i));
        if (k < 0 || (n += (size_t)k) >= size) return;
    }
}

static bool holds(uint32_t arc, uint32_t res) {
    uint32_t files = rd32(arc + 0x64), n = rd32(arc + 0x68);
    if (!files || n > 0x10000 || !kernel_mapped(files, n * 4)) return false;
    for (uint32_t k = 0; k < n; k++)
        if (LD32(files + 4 * k) == res) return true;
    return false;
}

// The archive a file came in and whose that is, as text ("": no loaded archive has it). A file can be in several: one
// that isn't the game's own goes first.
static void archive_of(uint32_t res, const uint32_t *arcs, int narcs, char *out, size_t size) {
    char best[65] = "", whose[320] = "";
    int held = 0;
    bool changed = false;
    for (int i = 0; i < narcs; i++) {
        if (!holds(arcs[i], res) || (held++ && changed)) continue;
        // (an archive can come in another: arc\stage\quest\shell\st000 in loc\arc\stage\map_com\m04. That one is the file)
        uint32_t arc = arcs[i];
        for (int up = 0, k = 0; up < 4 && k < narcs; k++)
            if (arcs[k] != arc && holds(arcs[k], arc)) arc = arcs[k], k = -1, up++;
        char name[65], path[96], by[300];
        res_name(arc, name);
        snprintf(path, sizeof path, "nativeNX/%s.arc", name);
        for (char *p = path; *p; p++)
            if (*p == '\\') *p = '/';
        uint64_t fsize = 0, mods = 0;
        bool there = romfs_file_info(path, &fsize, &mods), swapped = !there || fsize != rd32(arc + 0x54);
        changed = mods || swapped;
        if (best[0] && !changed) continue;
        strcpy(best, name);
        mod_names(mods, by, sizeof by);
        if (swapped) snprintf(whose, sizeof whose, "another file, loaded by a plugin (a skin?)");
        else if (mods) snprintf(whose, sizeof whose, "from mod %s", by);
        else snprintf(whose, sizeof whose, "the game's own");
    }
    out[0] = 0;
    char more[32] = "";
    if (held > 1) snprintf(more, sizeof more, " and %d more", held - 1);
    if (held) snprintf(out, size, ", of %s.arc%s: %s", best, more, whose);
}

// The records in the pieces of command memory (address, bytes used) one frame was recorded into, to the log
void nvn_frame_report(const uint64_t (*pieces)[2], int npieces) {
    LoadedList models = {0}, textures = {0};
    uint32_t mgr = rd32(G_RESOURCES), *arcs = NULL;
    int narcs = 0, cap = 0;
    for (uint32_t o = 0x40; mgr && kernel_mapped(mgr, MANAGER_SIZE) && o < MANAGER_SIZE; o += 4) {
        uint32_t r = LD32(mgr + o);
        if (r < HEAP_BASE || !is_res(r)) continue;
        uint32_t vt = LD32(r);
        if (vt == VT_MODEL) {
            uint32_t vb = rd32(r + 0xa4), buf = vb ? rd32(vb + 0x20) : 0;
            if (buf) loaded_add(&models, rd64(buf), rd32(vb + 0x14), r);
        } else if (vt == VT_TEXTURE) {
            uint32_t t = rd32(r + 0xd0), nvn = t ? rd32(t + 0x3c) : 0;
            if (nvn) loaded_add(&textures, rd64(nvn), 1, r);
        } else if (vt == VT_ARCHIVE) {
            if (narcs == cap) {
                uint32_t *a = realloc(arcs, (size_t)(cap = cap ? cap * 2 : 256) * sizeof *a);
                if (!a) break;
                arcs = a;
            }
            arcs[narcs++] = r;
        }
    }
    if (models.n) qsort(models.v, (size_t)models.n, sizeof *models.v, by_key);
    if (textures.n) qsort(textures.v, (size_t)textures.n, sizeof *textures.v, by_key);

    Walk w = {.models = &models, .textures = &textures};
    for (int i = 0; i < npieces; i++) walk(&w, pieces[i][0], pieces[i][1]);
    if (w.since) group_add(&w.groups, 0, 0, w.since);
    if (w.groups.n) qsort(w.groups.v, (size_t)w.groups.n, sizeof *w.groups.v, by_bytes);
    double total = w.bytes ? (double)w.bytes : 1;
    LOG("[nvn] that frame: %.1f MB for %u draws. What it was drawing, the most first:\n", w.bytes / 1048576.0, w.draws);
    for (int i = 0; i < w.groups.n && i < TOP; i++) {
        const Group *g = &w.groups.v[i];
        if (i >= 3 && g->bytes * 100 < w.bytes) break;  // (the small ones say nothing)
        char name[65] = "", from[480] = "";
        if (g->res && is_res(g->res)) {
            res_name(g->res, name);
            archive_of(g->res, arcs, narcs, from, sizeof from);
        }
        LOG("[nvn]   %5.1f%% %6u draws  %s%s%s\n", g->bytes * 100 / total, g->draws,
            !g->res ? "no file's model or texture" : LD32(g->res) == VT_MODEL ? "model " : "texture ", name, from);
    }
    free(models.v), free(textures.v), free(arcs), free(w.groups.v);
}
