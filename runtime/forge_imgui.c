// Forge plugins' Dear ImGui calls. Forge exports cimgui's C API (ig* / Im*) to its plugins; here those imports run
// the host's Dear ImGui (the overlay's context, runtime/overlay.cpp). The calls themselves are generated
// (tools/imgui_thunks.py -> forge_imgui_thunks.inc, included below); this file has what they rely on.
//
// Mirrors: a plugin sees ImGui's objects (ImGuiIO, ImGuiStyle, ImDrawList...) in its own 32-bit layout, at guest
// addresses. Every host object a plugin gets hold of has a mirror: a block of guest memory in that layout, and a
// shadow of it (the values last copied in). m_out (an object handed to the plugin): its fields are copied in. m_in
// (an object from the plugin): the fields the plugin changed since (guest differs from the shadow) are copied to the
// host object first. Around every call the objects passed or returned are brought up to date, and ImGuiIO /
// ImGuiStyle / ImGuiPlatformIO (read and written at any time) both ways. Fields: bytes as they are, size_t, strings
// and other data pointers (guest memory: its host address and back; a host string the plugin reads: a copy in guest
// memory), pointers to other objects (their mirrors), function pointers (not carried over). Pointers, ImVector sizes
// and ImGui's internal fields go one way only (ro, tools/imgui_thunks.py: the host follows, frees or calls a pointer,
// and trusts a size, so what a plugin writes there is not carried over). Internal structs (imgui_internal.h) are
// opaque: their address is all that means something. An object in the plugin's own memory (a struct of its own passed
// by address) gets a host object of its own, kept in step the same way.
#include <stdarg.h>
#include <string.h>
#include <strings.h>

#define CIMGUI_DEFINE_ENUMS_AND_STRUCTS
#include "cimgui.h"
#include "config.h"  // (config_path: the port's settings file, which plugins may read)

#include "forge.h"
#include "hle.h"
#include "romfs.h"

// ------------------------------------------------------------------ argument helpers (used by the thunks)
#define GP(a) ((a) ? G2H(a) : NULL)  // guest pointer -> host pointer (NULL stays NULL)

static inline float ig_f(uint32_t w) { float f; memcpy(&f, &w, 4); return f; }
static inline double ig_d(uint32_t lo, uint32_t hi) {
    uint64_t v = (uint64_t)hi << 32 | lo;
    double d;
    memcpy(&d, &v, 8);
    return d;
}

static bool in_guest(const void *p) {
    return (uintptr_t)p >= GUEST_BASE && (uintptr_t)p < GUEST_BASE + 0x100000000ull;
}

// a host pointer the plugin gets: guest memory's own address; host memory has none (0, logged once per call site)
static uint32_t h2g_quiet(const void *p) { return in_guest(p) ? (uint32_t)((uintptr_t)p - GUEST_BASE) : 0; }
#define h2g(p) ({                                                                            \
    const void *p_ = (const void *)(p);                                                      \
    static bool told_;                                                                       \
    if (p_ && !in_guest(p_) && !told_) {                                                     \
        told_ = true;                                                                        \
        LOG("[forge] %s returns a pointer to ImGui's memory: the plugin gets NULL\n", __func__); \
    }                                                                                        \
    h2g_quiet(p_);                                                                           \
})

static __thread Cpu *t_cpu;  // the plugin's thread, during its ImGui calls (callbacks run on it)
static __thread uint32_t t_cb;  // the guest function behind the callback trampoline being passed

// printf-style text from the guest's arguments
static __thread char t_fmt[16384];
static const char *ig_fmt(Cpu *c, uint32_t fmt, int reg, uint32_t stk_off) {
    forge_format(t_fmt, sizeof t_fmt, fmt ? gstr(fmt) : "", c, reg, c->r[13] + stk_off);
    return t_fmt;
}
static const char *ig_vfmt(Cpu *c, uint32_t fmt, uint32_t ap) {  // (AAPCS va_list: the address of the next argument)
    forge_format(t_fmt, sizeof t_fmt, fmt ? gstr(fmt) : "", c, 4, ap);
    return t_fmt;
}

// const char *const items[]: the guest's array of 32-bit pointers as a host one
static const char **ig_strarr(uint32_t a, uint32_t n) {
    static __thread const char **buf;
    static __thread uint32_t cap;
    if (!a) return NULL;
    if ((int32_t)n < 0) n = 0;
    if (n > (1u << 20)) n = 1u << 20;  // (a list ImGui would draw that long is not a list)
    if (n > cap) {
        const char **grown = realloc(buf, (n + 16) * sizeof *buf);
        if (!grown) return NULL;
        buf = grown, cap = n + 16;
    }
    for (uint32_t i = 0; i < n; i++) buf[i] = GP(LD32(a + 4 * i));
    return buf;
}

// ------------------------------------------------------------------ guest memory for mirrors and string copies
#define NFREE 8192  // (as many as there can be mirrors: mirrors_sweep lets go of thousands at once)
static struct { uint32_t addr, size; } g_free[NFREE];
static int g_nfree;

static uint32_t gmem_alloc(uint32_t size) {
    size = (size + 15) & ~15u;
    for (int i = 0; i < g_nfree; i++)
        if (g_free[i].size == size) {
            uint32_t a = g_free[i].addr;
            g_free[i] = g_free[--g_nfree];
            memset(G2H(a), 0, size);
            return a;
        }
    return hle_alloc(size);
}

static void gmem_free(uint32_t addr, uint32_t size) {
    if (g_nfree < NFREE) g_free[g_nfree].addr = addr, g_free[g_nfree++].size = (size + 15) & ~15u;
}

// Host strings the plugin reads, copied into guest memory (by their host address; again if the text changed)
#define NSTR 1024
static struct { const char *host; uint32_t guest, cap; } strs[NSTR];
static int nstrs;

static uint32_t ig_str_out(const char *s) {
    if (!s) return 0;
    if (in_guest(s)) return h2g_quiet(s);
    size_t n = strlen(s) + 1;
    int i = 0;
    while (i < nstrs && strs[i].host != s) i++;
    if (i < nstrs && !strcmp(gstr(strs[i].guest), s)) return strs[i].guest;
    if (i == nstrs) {
        if (nstrs == NSTR) i = (int)((uintptr_t)s >> 4) % NSTR;  // (full: reuse a slot)
        else nstrs++;
        strs[i].host = s, strs[i].guest = 0, strs[i].cap = 0;
    }
    if (n > strs[i].cap) {
        if (strs[i].guest) gmem_free(strs[i].guest, strs[i].cap);
        strs[i].cap = (uint32_t)((n + 15) & ~15u);
        strs[i].guest = gmem_alloc(strs[i].cap);
    }
    memcpy(G2H(strs[i].guest), s, n);
    return strs[i].guest;
}

// ------------------------------------------------------------------ mirrors
enum { MF_RAW, MF_SIZE, MF_STR, MF_OBJ, MF_DATA, MF_FN };
// offsets in the guest / host layout; ro: the plugin's changes are not carried over (pull only), RO_OWN: but for an
// object the plugin made
enum { RO_OWN = 2 };
typedef struct { uint32_t g, h, n; uint8_t kind, ro; uint16_t type; } MField;
typedef struct { const char *name; uint32_t gsize, hsize; const MField *f; uint32_t nf; bool hot; } MType;

#define FORGE_IMGUI_TABLES
#include "forge_imgui_thunks.inc"
#undef FORGE_IMGUI_TABLES

// the guest block is ours / the host object is ours (plugin's object) / a constructor the plugin called made it
enum { M_OWN_GUEST = 1, M_OWN_HOST = 2, M_MADE = 4 };
typedef struct { void *host; uint32_t guest; uint16_t type; uint8_t flags; uint8_t *shadow; } Mirror;

#define MAXM 8192   // mirrors (slots of the two hash tables: twice that)
static Mirror mir[MAXM];
static int nmir, mfree_list[MAXM], nmfree;
static int hidx[2 * MAXM], gidx[2 * MAXM];  // open addressing: index + 1, 0 empty, -1 deleted
static int hot[64], nhot;

static uint32_t hash_ptr(uintptr_t p) { return (uint32_t)((p >> 3) * 0x9E3779B1u ^ (p >> 35)); }

static Mirror *find_host(const void *h, int type) {
    for (uint32_t k = hash_ptr((uintptr_t)h + (uintptr_t)type * 0x10001), n = 0; n < 2 * MAXM; n++, k++) {
        int i = hidx[k % (2 * MAXM)];
        if (!i) return NULL;
        if (i > 0 && mir[i - 1].host == h && mir[i - 1].type == type) return &mir[i - 1];
    }
    return NULL;
}

static Mirror *find_guest(uint32_t g) {
    for (uint32_t k = hash_ptr(g), n = 0; n < 2 * MAXM; n++, k++) {
        int i = gidx[k % (2 * MAXM)];
        if (!i) return NULL;
        if (i > 0 && mir[i - 1].guest == g) return &mir[i - 1];
    }
    return NULL;
}

static void table_put(int *t, uint32_t k, int v) {
    for (;; k++)
        if (t[k % (2 * MAXM)] <= 0) { t[k % (2 * MAXM)] = v; return; }
}

static void table_del(int *t, uint32_t k, int v) {
    for (uint32_t n = 0; n < 2 * MAXM; n++, k++) {
        int *e = &t[k % (2 * MAXM)];
        if (!*e) return;
        if (*e == v) { *e = -1; return; }
    }
}

static uint32_t mtype_gsize(int type) { return mtypes[type].f ? mtypes[type].gsize : 16; }

static void mirror_drop(Mirror *m) {
    int i = (int)(m - mir);
    table_del(hidx, hash_ptr((uintptr_t)m->host + (uintptr_t)m->type * 0x10001), i + 1);
    table_del(gidx, hash_ptr(m->guest), i + 1);
    for (int k = 0; k < nhot; k++)
        if (hot[k] == i) hot[k--] = hot[--nhot];
    if (m->flags & M_OWN_GUEST) gmem_free(m->guest, mtype_gsize(m->type));
    free(m->shadow);
    memset(m, 0, sizeof *m);
    mfree_list[nmfree++] = i;
}

// Objects ImGui frees on its own, which no call tells us about: a font size's glyphs (moved when the size gets another
// glyph, freed when ImGui drops the size) and the font atlas's textures (a new one each time it grows or is repacked).
// Their mirrors stayed, so a plugin drawing at ever new sizes (damage numbers) filled the table over some hours, and
// every plugin got NULL for any object it had not asked for before: overlays gone until a restart (#603). The mirrors
// whose object ImGui no longer has are dropped here; one still there keeps its address, however old.
static bool glyph_alive(const ImFontAtlas *atlas, const void *h) {
    const ImStableVector_ImFontBaked__32 *pool = &atlas->Builder->BakedPool;
    for (int i = 0; i < pool->Size; i++) {
        const ImFontBaked *b = &pool->Blocks.Data[i / 32][i % 32];
        if ((uintptr_t)h - (uintptr_t)b->Glyphs.Data < (size_t)b->Glyphs.Size * sizeof(ImFontGlyph)) return true;
    }
    return false;
}

static bool texture_alive(const ImFontAtlas *atlas, const void *h) {
    for (int i = 0; i < atlas->TexList.Size; i++)
        if (atlas->TexList.Data[i] == h) return true;
    const ImVector_ImTextureDataPtr *all = &igGetPlatformIO_Nil()->Textures;  // (plugins' registered ones too)
    for (int i = 0; i < all->Size; i++)
        if (all->Data[i] == h) return true;
    return false;
}

static int sweep_at = 512;  // mirrors in use at which the next sweep is due (twice what the last one left)
static bool swept_full;     // swept for a full table already, this frame
static void mirrors_sweep(void) {
    const ImFontAtlas *atlas = igGetIO_Nil()->Fonts;
    if (!atlas || !atlas->Builder) return;
    int dropped = 0;
    for (int i = 0; i < nmir; i++) {
        Mirror *m = &mir[i];
        if (!m->host || (m->flags & (M_MADE | M_OWN_HOST))) continue;  // (a plugin's own: it destroys them)
        if (m->type == T_ImFontGlyph ? glyph_alive(atlas, m->host) : m->type != T_ImTextureData || texture_alive(atlas, m->host)) continue;
        mirror_drop(m);
        dropped++;
    }
    if (dropped) {  // (the tables made again: deleted slots make every search for something new longer)
        memset(hidx, 0, sizeof hidx);
        memset(gidx, 0, sizeof gidx);
        for (int i = 0; i < nmir; i++) {
            if (!mir[i].host) continue;
            table_put(hidx, hash_ptr((uintptr_t)mir[i].host + (uintptr_t)mir[i].type * 0x10001), i + 1);
            table_put(gidx, hash_ptr(mir[i].guest), i + 1);
        }
    }
    int live = nmir - nmfree;
    sweep_at = live * 2 > 512 ? live * 2 : 512;
}

static void mirrors_full(void) {  // (once: which types, for the report)
    static bool told;
    if (told) return;
    told = true;
    int n[MTYPES] = {0};
    for (int i = 0; i < nmir; i++) n[mir[i].type]++;
    LOG("[forge] too many ImGui objects for plugins: they get no new ones, and overlays may stop showing\n");
    for (int i = 0; i < MTYPES; i++)
        if (n[i] >= MAXM / 20) LOG("[forge]   %d x %s\n", n[i], mtypes[i].name);
}

static Mirror *mirror_new(void *h, int type, uint32_t g, int flags) {
    int i;
    if (!nmfree && nmir == MAXM && !swept_full) swept_full = true, mirrors_sweep();
    if (nmfree) i = mfree_list[--nmfree];
    else if (nmir < MAXM) i = nmir++;
    else {
        mirrors_full();
        return NULL;
    }
    Mirror *m = &mir[i];
    m->host = h, m->type = (uint16_t)type, m->flags = (uint8_t)flags;
    m->guest = g ? g : gmem_alloc(mtype_gsize(type));
    if (!g) m->flags |= M_OWN_GUEST;
    m->shadow = mtypes[type].f ? calloc(1, mtypes[type].gsize) : NULL;
    table_put(hidx, hash_ptr((uintptr_t)h + (uintptr_t)type * 0x10001), i + 1);
    table_put(gidx, hash_ptr(m->guest), i + 1);
    if (mtypes[type].hot && nhot < 64) hot[nhot++] = i;
    return m;
}

static void pull(Mirror *m);
static int pull_depth;

// the mirror of a host object (made if new; its fields copied in when it is made, or when refresh)
static uint32_t mirror_of(const void *h, int type, bool refresh) {
    if (!h) return 0;
    Mirror *m = find_host(h, type);
    bool made = !m;
    if (!m && !(m = mirror_new((void *)h, type, 0, 0))) return 0;
    if (mtypes[type].f && (made || refresh) && pull_depth < 8) {
        pull_depth++;
        pull(m);
        pull_depth--;
    }
    return m->guest;
}

// host -> guest: every field
static void pull(Mirror *m) {
    const MType *t = &mtypes[m->type];
    uint8_t *g = G2H(m->guest), *h = m->host, *s = m->shadow;
    for (uint32_t i = 0; i < t->nf; i++) {
        const MField *f = &t->f[i];
        uint32_t v;
        switch (f->kind) {
        case MF_RAW:
            memcpy(g + f->g, h + f->h, f->n);
            memcpy(s + f->g, h + f->h, f->n);
            continue;
        case MF_SIZE: { size_t x; memcpy(&x, h + f->h, sizeof x); v = (uint32_t)x; break; }
        case MF_STR: { const char *p; memcpy(&p, h + f->h, sizeof p); v = ig_str_out(p); break; }
        case MF_DATA: { void *p; memcpy(&p, h + f->h, sizeof p); v = h2g_quiet(p); break; }
        case MF_OBJ: { void *p; memcpy(&p, h + f->h, sizeof p); v = mirror_of(p, f->type, false); break; }
        default: continue;  // (function pointers: not carried over)
        }
        memcpy(g + f->g, &v, 4);
        memcpy(s + f->g, &v, 4);
    }
}

// A read-only field the plugin changed: logged once per field, as the plugin may count on it. (Not the text input
// callback's, whose changes are taken elsewhere, nor ImGuiIO and the like, looked at in every call.)
static void ro_ignored(const Mirror *m, uint32_t i) {
    static uint64_t told[MTYPES];
    const MType *t = &mtypes[m->type];
    const MField *f = &t->f[i];
    if (t->hot || i >= 64 || f->kind == MF_FN || (m->flags & M_OWN_HOST) || m->type == T_ImGuiInputTextCallbackData) return;
    if ((told[m->type] >> i & 1) || !memcmp((uint8_t *)G2H(m->guest) + f->g, m->shadow + f->g, f->kind == MF_RAW ? f->n : 4)) return;
    told[m->type] |= 1ull << i;
    LOG("[forge] a plugin changed %s at +%u, which plugins can only read: ignored\n", t->name, f->g);
}

// guest -> host: the fields the plugin changed (not the read-only ones)
static void push(Mirror *m) {
    const MType *t = &mtypes[m->type];
    uint8_t *g = G2H(m->guest), *h = m->host, *s = m->shadow;
    for (uint32_t i = 0; i < t->nf; i++) {
        const MField *f = &t->f[i];
        if (f->ro && !(f->ro == RO_OWN && (m->flags & (M_MADE | M_OWN_HOST)))) {
            ro_ignored(m, i);
            continue;
        }
        if (f->kind == MF_RAW) {
            if (!memcmp(g + f->g, s + f->g, f->n)) continue;
            for (uint32_t k = 0; k < f->n; k++)  // (byte by byte: the host may have changed its neighbours since)
                if (g[f->g + k] != s[f->g + k]) h[f->h + k] = s[f->g + k] = g[f->g + k];
            continue;
        }
        if (f->kind == MF_FN || !memcmp(g + f->g, s + f->g, 4)) continue;
        uint32_t v;
        memcpy(&v, g + f->g, 4);
        memcpy(s + f->g, &v, 4);
        switch (f->kind) {
        case MF_SIZE: { size_t x = v; memcpy(h + f->h, &x, sizeof x); break; }
        case MF_STR: case MF_DATA: { void *p = GP(v); memcpy(h + f->h, &p, sizeof p); break; }
        case MF_OBJ: {  // (io.FontDefault: one of the host's own objects of the field's type, or NULL)
            Mirror *o = v ? find_guest(v) : NULL;
            void *p = o ? o->host : NULL;
            if (v && (!o || o->type != f->type || (o->flags & M_OWN_HOST))) break;  // (else left as it is)
            memcpy(h + f->h, &p, sizeof p);
            break;
        }
        }
    }
}

static void hot_push(void) {
    for (int i = 0; i < nhot; i++) push(&mir[hot[i]]);
}
static void hot_pull(void) {
    for (int i = 0; i < nhot; i++) pull(&mir[hot[i]]);
}

#define IG_ENTER(c) (t_cpu = (c), hot_push())
// A method called on a null object (the thunks, tools/imgui_thunks.py): ImGui would read through the null pointer and
// the game would close (c0000005 / SIGSEGV, as with a plugin's draw list that was never set). Skipped instead, its
// result zero (size: a struct returned through r0's pointer, zeroed there); logged once per function, with the
// plugin's code that called it (lr), so the plugin's author can find it.
static void ig_skip(Cpu *c, const char *fn, uint32_t size, const char *why) {
    static const char *told[128];
    static int ntold;
    bool seen = false;
    for (int i = 0; i < ntold; i++) seen |= told[i] == fn;
    if (!seen) {
        if (ntold < 128) told[ntold++] = fn;
        LOG("[forge] a plugin called %s %s (code at %08x): skipped\n", fn, why, c->r[14]);
    }
    if (size) memset(G2H(c->r[0]), 0, size);
    else c->r[0] = c->r[1] = 0;
}
static void ig_null_self(Cpu *c, const char *fn, uint32_t size) { ig_skip(c, fn, size, "on a null object"); }
#define IG_LEAVE(c) hot_pull()

// Argument rules (tools/imgui_thunks.py RULES_PRE / RULES_POST / ENUM_RANGES): ImGui takes indices, counts and sizes
// as they come, and some of them pick memory it then writes (a colour index into the style, a channel into the
// splitter's list, a buffer's size). A call that breaks one is skipped as above.
static void ig_bad_arg(Cpu *c, const char *fn, uint32_t size) { ig_skip(c, fn, size, "with an argument out of range"); }

// a buffer [a, a + n) inside guest memory (the 4 GB window has nothing of the guest's after it)
static bool ig_span(uint32_t a, uint64_t n) { return a && (uint64_t)a + n <= 0x100000000ull; }

// ImGuiKey: none, a named key, or one modifier (ImGuiMod_Ctrl...) as GetKeyData takes them
static bool ig_key_ok(uint32_t k) {
    return k == ImGuiKey_None || (k >= ImGuiKey_NamedKey_BEGIN && k < ImGuiKey_NamedKey_END) || k == ImGuiMod_Ctrl ||
           k == ImGuiMod_Shift || k == ImGuiMod_Alt || k == ImGuiMod_Super;
}

// PlotLines / PlotHistogram's float array: values[((i + offset) % count) * stride bytes] for i below count
static bool ig_plot_ok(uint32_t values, uint32_t count, uint32_t offset, uint32_t stride) {
    int32_t n = (int32_t)count, o = (int32_t)offset, st = (int32_t)stride;
    if (n <= 0) return n == 0;  // (ImGui draws nothing)
    return o >= 0 && o < n && st >= 4 && ig_span(values, (uint64_t)(n - 1) * (uint32_t)st + 4);
}

// ImBitArray functions: bits [lo, hi) of the guest's array of 32-bit words (ClearAllBits clears (bits + 31) / 8 bytes)
static bool ig_bits_ok(uint32_t arr, uint32_t lo, uint32_t hi) {
    int32_t l = (int32_t)lo, h = (int32_t)hi;
    return l >= 0 && h >= l && ig_span(arr, ((uint64_t)h + 31) / 8 + 4);
}

// ImDrawList's Prim* writes: room for them between the write cursors and the buffers' ends (PrimReserve made it)
static bool ig_prim_room(void *dl, int vtx, int idx) {
    ImDrawList *d = dl;
    return d && d->_VtxWritePtr >= d->VtxBuffer.Data && d->_VtxWritePtr + vtx <= d->VtxBuffer.Data + d->VtxBuffer.Size &&
           d->_IdxWritePtr >= d->IdxBuffer.Data && d->_IdxWritePtr + idx <= d->IdxBuffer.Data + d->IdxBuffer.Size;
}
static bool ig_unreserve_ok(void *dl, int idx, int vtx) {
    ImDrawList *d = dl;
    return d && d->CmdBuffer.Size > 0 && idx >= 0 && vtx >= 0 && idx <= d->IdxBuffer.Size && vtx <= d->VtxBuffer.Size &&
           (unsigned)idx <= d->CmdBuffer.Data[d->CmdBuffer.Size - 1].ElemCount;
}

// A plugin's number format (SliderFloat's "%.1f m", InputInt's...). ImGui prints the one value with it (vsnprintf) and
// reads it back with it (sscanf), the value the only argument. A second conversion, %s / %n / %p, '*' or '$', or one
// of the wrong kind would have the host's C library read or write through whatever the registers hold, so a format
// with any of those is replaced with ImGui's default (NULL), logged once. kind: 'f' a float / double, 'i' an integer,
// 0 neither (no conversion allowed).
static int ig_dtkind(uint32_t data_type) {
    return data_type <= ImGuiDataType_U64 || data_type == ImGuiDataType_Bool ? 'i'
         : data_type == ImGuiDataType_Float || data_type == ImGuiDataType_Double ? 'f' : 0;
}
static const char *ig_numfmt(uint32_t g, int kind) {
    if (!g) return NULL;
    const char *f = G2H(g);
    uint32_t avail = (uint32_t)(0x100000000ull - g) < 512 ? (uint32_t)(0x100000000ull - g) : 512;
    int convs = 0;
    bool ok = true;
    uint32_t i = 0;
#define AT(k) ((k) < avail ? f[k] : '\0')
    for (; ok && i < avail && f[i]; i++) {
        if (f[i] != '%') continue;
        if (AT(i + 1) == '%') { i++; continue; }
        i++;
        while (AT(i) && strchr("-+ #0'", AT(i))) i++;  // flags
        while (AT(i) >= '0' && AT(i) <= '9') i++;      // width
        if (AT(i) == '.')
            for (i++; AT(i) >= '0' && AT(i) <= '9';) i++;  // precision
        bool int_len = false;  // length: l (either kind); h, hh, ll and MSVC's I32 / I64 (integers only)
        if (AT(i) == 'h') i += AT(i + 1) == 'h' ? 2 : 1, int_len = true;
        else if (AT(i) == 'l' && AT(i + 1) == 'l') i += 2, int_len = true;
        else if (AT(i) == 'l') i++;
        else if (AT(i) == 'I' && ((AT(i + 1) == '3' && AT(i + 2) == '2') || (AT(i + 1) == '6' && AT(i + 2) == '4'))) i += 3, int_len = true;
        char conv = AT(i);
        convs++;
        ok = conv && (kind == 'f' ? strchr("fFeEgGaA", conv) && !int_len : kind == 'i' && strchr("diouxXc", conv));
    }
#undef AT
    if (ok && convs <= 1 && i < avail) return f;
    static bool told;
    if (!told) told = true, LOG("[forge] a plugin's number format \"%.*s\": not used (ImGui's default instead)\n", (int)(avail < 40 ? avail : 40), f);
    return NULL;
}

// an object handed to the plugin / a new one it asked for (constructors)
static uint32_t m_out(const void *h, int type) { return mirror_of(h, type, true); }
static uint32_t m_out_new(const void *h, int type) {
    uint32_t g = mirror_of(h, type, true);
    Mirror *m = g ? find_guest(g) : NULL;
    if (m) m->flags |= M_MADE;
    return g;
}

// an object from the plugin: its host object, brought up to date
// A mirror of another type at that address: the host's object is not handed over as this one (ImGui would use it with
// the wrong layout). The plugin's own object of another type (its memory used again, a struct on its stack): that one's
// mirror goes and a new one is made; the old host object is left allocated, as ImGui may still hold it.
static void *m_in(uint32_t g, int type) {
    if (!g) return NULL;
    Mirror *m = find_guest(g);
    if (m && m->type != type) {
        if (!(m->flags & M_OWN_HOST)) {
            static bool told[MTYPES];
            if (!told[type]) told[type] = true, LOG("[forge] plugin passed ImGui's %s as a %s: refused\n", mtypes[m->type].name, mtypes[type].name);
            return NULL;
        }
        mirror_drop(m);
        m = NULL;
    }
    if (m) {
        if (m->shadow) push(m);
        return m->host;
    }
    if (!mtypes[type].f) {  // (an internal struct the plugin made itself: nothing to go by)
        static bool told[MTYPES];
        if (!told[type]) told[type] = true, LOG("[forge] plugin passed its own %s: not supported\n", mtypes[type].name);
        return NULL;
    }
    // the plugin's own object (in its memory, its layout): a host object for it, all fields copied over
    void *h = igMemAlloc(mtypes[type].hsize);
    memset(h, 0, mtypes[type].hsize);
    if (!(m = mirror_new(h, type, g, M_OWN_HOST))) return NULL;
    for (uint32_t i = 0; i < mtypes[type].gsize; i++) m->shadow[i] = (uint8_t)~LD8(g + i);  // (all differ)
    push(m);
    return h;
}

static void m_after(uint32_t g) {  // (after a call: the object's fields as ImGui left them)
    Mirror *m = g ? find_guest(g) : NULL;
    if (m && m->shadow) pull(m);
}

static void m_destroy(uint32_t g) {  // (the host object was deleted by the call)
    Mirror *m = g ? find_guest(g) : NULL;
    if (m) mirror_drop(m);
}

// A file name a plugin gives ImGui (fonts, ImFileOpen, the ini): a console path. On the console Forge's ImGui opens it
// through the mounts; here one in the RomFS ("app:/nativeNX/...", forge_fs_getRomFsMountPoint, or "rom:/") is the host
// file behind it (a mod's copy if one replaces it), read only (the RomFS is on the console). Anything else would be a
// path on the player's computer (the console has none), so it is refused (NULL), logged once, as is a file the RomFS
// doesn't have. One more, to read only (igImFileOpen refuses writing, and ImGui's ini and log saves are no-ops for
// plugins): "mhgurecomp.ini", the port's own settings file (config_path: MHGU_CONFIG or the one beside the game), which
// plugins made for the port read for its settings (Better Monster Information). (The host path in UTF-8, as ImGui opens
// files: on Windows it is in the ANSI code page, and a mod folder named in Chinese would not open.)
const char *plat_utf8_path(const char *path, char *buf, size_t size);  // (runtime/platform.h)
static const char *ig_path(uint32_t g) {
    static _Thread_local char buf[1400];
    const char *p = GP(g);
    if (!p) return NULL;
    if (!strncmp(p, "app:/", 5) || !strncmp(p, "rom:/", 5)) {
        const char *h = romfs_host_path(p + 5);
        if (h) return plat_utf8_path(h, buf, sizeof buf);
        return NULL;
    }
    if (!strncmp(p, "./", 2)) p += 2;
    if (!strcasecmp(p, "mhgurecomp.ini")) {
        char cfg[1100];
        config_path(cfg, sizeof cfg);
        return plat_utf8_path(cfg, buf, sizeof buf);
    }
    static bool told;
    if (!told) told = true, LOG("[forge] a plugin opens \"%.200s\" through ImGui: only app:/ and rom:/ files open\n", p);
    return NULL;
}

// A file through ImGui's file functions (at most max bytes; NULL if larger or not there): igMemFree it
static void *ig_load(const char *path, uint64_t max, size_t *n) {
    ImFileHandle f = path ? igImFileOpen(path, "rb") : NULL;
    if (!f) return NULL;
    uint64_t size = igImFileGetSize(f);
    void *data = size <= max ? igMemAlloc(size ? (size_t)size : 1) : NULL;
    if (data && igImFileRead(data, 1, size, f) != size) igMemFree(data), data = NULL;
    igImFileClose(f);
    *n = (size_t)size;
    return data;
}

// ------------------------------------------------------------------ callbacks (trampolines: the guest's function)
static uint32_t cb_call(uint32_t fn, uint32_t a0, uint32_t a1) {
    Cpu *c = t_cpu;
    hot_pull();
    c->r[0] = a0, c->r[1] = a1;
    guest_call(c, fn);
    hot_push();
    return c->r[0];
}

// The buffer and its sizes are read-only in the mirror (ImGui writes the text with them): what a plugin may change there
// is taken here, checked. A resize (CallbackResize) hands ImGui the plugin's own new buffer, which must be guest memory;
// the text's length stays inside the buffer, and the cursor and selection inside the text.
static int clamp_i(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int tr_input_text(ImGuiInputTextCallbackData *d) {
    uint32_t fn = t_cb, g = m_out(d, T_ImGuiInputTextCallbackData);
    int r = (int)cb_call(fn, g, 0);
    Mirror *m = find_guest(g);
    if (!m) return r;
    push(m);
    if (d->EventFlag == ImGuiInputTextFlags_CallbackResize && in_guest(d->Buf)) {
        uint32_t buf = LD32(g + GOFF_ImGuiInputTextCallbackData_Buf);
        int32_t size = (int32_t)LD32(g + GOFF_ImGuiInputTextCallbackData_BufSize);
        if (size > 0 && ig_span(buf, (uint32_t)size)) d->Buf = G2H(buf), d->BufSize = size;
    }
    d->BufTextLen = clamp_i((int32_t)LD32(g + GOFF_ImGuiInputTextCallbackData_BufTextLen), 0, d->BufSize > 0 ? d->BufSize - 1 : 0);
    d->CursorPos = clamp_i(d->CursorPos, 0, d->BufTextLen);
    d->SelectionStart = clamp_i(d->SelectionStart, 0, d->BufTextLen);
    d->SelectionEnd = clamp_i(d->SelectionEnd, 0, d->BufTextLen);
    mirror_drop(m);  // (the data lives on ImGui's stack: gone after this)
    return r;
}

static void tr_size(ImGuiSizeCallbackData *d) {
    uint32_t fn = t_cb, g = m_out(d, T_ImGuiSizeCallbackData);
    cb_call(fn, g, 0);
    Mirror *m = find_guest(g);
    if (m) push(m), mirror_drop(m);
}

static const char *tr_getter_str(void *user, int idx) {
    return GP(cb_call(t_cb, h2g_quiet(user), (uint32_t)idx));
}

static float tr_getter_float(void *user, int idx) {
    uint32_t r = cb_call(t_cb, h2g_quiet(user), (uint32_t)idx);  // (softfp, as Forge's plugins: the float in r0)
    return ig_f(r);
}

// ------------------------------------------------------------------ the calls (generated)
#include "forge_imgui_thunks.inc"

// ------------------------------------------------------------------ the calls written by hand
// Allocators: plugins' ImGui memory is guest memory (the guest's malloc / free, as Forge's own alloc functions do)
static uint32_t g_alloc_fn, g_free_fn;  // what the plugins get as Forge's (forge_onImGuiInit), and set
static void imgui_alloc(Cpu *c) {  // (size, user)
    guest_call(c, guest_sym("malloc"));
}
static void imgui_free(Cpu *c) {  // (ptr, user)
    guest_call(c, guest_sym("free"));
}

HLE_FUNC("igMemAlloc", ig_igMemAlloc) { imgui_alloc(c); }
HLE_FUNC("igMemFree", ig_igMemFree) { imgui_free(c); }
HLE_FUNC("igSetAllocatorFunctions", ig_igSetAllocatorFunctions) {}  // (plugins pass on Forge's: guest malloc / free)
HLE_FUNC("igGetAllocatorFunctions", ig_igGetAllocatorFunctions) {
    if (ARG(0)) ST32(ARG(0), g_alloc_fn);
    if (ARG(1)) ST32(ARG(1), g_free_fn);
    if (ARG(2)) ST32(ARG(2), 0);
}
// One context, the overlay's: a plugin asking for another gets that one
HLE_FUNC("igCreateContext", ig_igCreateContext) {
    LOG("[forge] a plugin creates an ImGui context: it gets the overlay's\n");
    RET(m_out(igGetCurrentContext(), T_ImGuiContext));
}
HLE_FUNC("igDestroyContext", ig_igDestroyContext) {}
// ImFont::CalcTextSizeA: the generator leaves it out (its const char** out argument). Plugins that lay text out by its
// width call it (the FF14 damage text: with it missing the move name was placed on top of the number).
// AAPCS (softfp): r0 the ImVec2 result's address, r1 the font, r2 size, r3 max_width, then on the stack wrap_width,
// text_begin, text_end, out_remaining.
HLE_FUNC("ImFont_CalcTextSizeA", ig_ImFont_CalcTextSizeA) {
    uint32_t ret = c->r[0], gfont = c->r[1];
    float size = ig_f(c->r[2]), max_width = ig_f(c->r[3]), wrap = ig_f(STK(0));
    uint32_t tb = STK(1), te = STK(2), rem = STK(3);
    IG_ENTER(c);
    void *font = m_in(gfont, 11);
    const char *hb = GP(tb), *hrem = NULL;
    ImVec2_c r = font ? ImFont_CalcTextSizeA(font, size, max_width, wrap, hb, GP(te), rem ? &hrem : NULL) : (ImVec2_c){0, 0};
    m_after(gfont);
    IG_LEAVE(c);
    if (rem) ST32(rem, hrem ? tb + (uint32_t)(hrem - hb) : 0);
    memcpy(G2H(ret), &r, sizeof r);
    c->r[0] = ret;
}
// The frame is the overlay's (a plugin's NewFrame / Render would break it)
static void frame_call(Cpu *c, const char *what) {
    static bool told;
    if (!told) told = true, LOG("[forge] a plugin calls ImGui %s: ignored (the overlay runs the frame)\n", what);
    RET(0);
}
// ImGui's file functions: an ImFileHandle is the host's FILE *, which can't reach the plugin, so it gets a number
// (1..MAX_FILES, an index into this table) as an opaque handle. ImFileRead / Write: (data, ImU64 size in r2:r3, ImU64
// count on the stack, handle after it), ImU64 results in r0:r1.
#define MAX_FILES 32
static ImFileHandle ig_files[MAX_FILES];
static pthread_mutex_t ig_files_lock = PTHREAD_MUTEX_INITIALIZER;
static ImFileHandle ig_file(uint32_t h) { return h && h <= MAX_FILES ? ig_files[h - 1] : NULL; }
static void ret64(Cpu *c, uint64_t v) { c->r[0] = (uint32_t)v, c->r[1] = (uint32_t)(v >> 32); }

HLE_FUNC("igImFileOpen", ig_igImFileOpen) {  // (read only: see ig_path)
    const char *path = ig_path(ARG(0)), *mode = GP(ARG(1));
    if (path && (!mode || strpbrk(mode, "wa+"))) {
        static bool told;
        if (!told) told = true, LOG("[forge] a plugin opens a file through ImGui to write it: refused\n");
        path = NULL;
    }
    ImFileHandle f = path ? igImFileOpen(path, mode) : NULL;
    uint32_t h = 0;
    pthread_mutex_lock(&ig_files_lock);
    for (int i = 0; f && !h && i < MAX_FILES; i++)
        if (!ig_files[i]) ig_files[i] = f, h = i + 1;
    pthread_mutex_unlock(&ig_files_lock);
    if (f && !h) LOG("[forge] a plugin has %d files open through ImGui: no more\n", MAX_FILES), igImFileClose(f);
    RET(h);
}
HLE_FUNC("igImFileClose", ig_igImFileClose) {
    ImFileHandle f = ig_file(ARG(0));
    if (f) ig_files[ARG(0) - 1] = NULL;
    RET(f && igImFileClose(f));
}
HLE_FUNC("igImFileGetSize", ig_igImFileGetSize) {
    ImFileHandle f = ig_file(ARG(0));
    ret64(c, f ? igImFileGetSize(f) : (uint64_t)-1);
}
HLE_FUNC("igImFileRead", ig_igImFileRead) {
    ImFileHandle f = ig_file(STK(2));
    uint64_t size = ARG64(2), count = (uint64_t)STK(1) << 32 | STK(0);
    ret64(c, f && ARG(0) ? igImFileRead(G2H(ARG(0)), size, count, f) : 0);
}
HLE_FUNC("igImFileWrite", ig_igImFileWrite) {
    ImFileHandle f = ig_file(STK(2));
    uint64_t size = ARG64(2), count = (uint64_t)STK(1) << 32 | STK(0);
    ret64(c, f && ARG(0) ? igImFileWrite(G2H(ARG(0)), size, count, f) : 0);
}

// Settings: forge_imgui.ini is the overlay's (runtime/overlay.cpp). A plugin's settings text goes through the same check
// as the file does there (overlay_ini_load); its own settings file, read as ig_path allows; nothing is written.
void overlay_ini_load(const char *data, size_t n);  // (runtime/overlay.cpp)
#define INI_MAX (1u << 20)
HLE_FUNC("igLoadIniSettingsFromMemory", ig_igLoadIniSettingsFromMemory) {
    uint32_t a = ARG(0), n = ARG(1);
    if (a && !n) {  // (0: up to the NUL)
        uint64_t room = 0x100000000ull - a;
        const char *z = memchr(G2H(a), 0, room < INI_MAX + 1 ? (size_t)room : INI_MAX + 1);
        n = z ? (uint32_t)(z - (const char *)G2H(a)) : INI_MAX + 1;
    }
    if (!ig_span(a, n)) return;
    IG_ENTER(c);
    overlay_ini_load(G2H(a), n);
    IG_LEAVE(c);
}
HLE_FUNC("igLoadIniSettingsFromDisk", ig_igLoadIniSettingsFromDisk) {
    size_t n = 0;
    void *data = ig_load(ig_path(ARG(0)), INI_MAX + 1, &n);
    if (!data) return;
    IG_ENTER(c);
    overlay_ini_load(data, n);
    IG_LEAVE(c);
    igMemFree(data);
}
static void no_write(const char *what) {
    static bool told;
    if (!told) told = true, LOG("[forge] a plugin calls ImGui %s: nothing written (plugins' ImGui files are read only)\n", what);
}
HLE_FUNC("igSaveIniSettingsToDisk", ig_igSaveIniSettingsToDisk) { no_write("SaveIniSettingsToDisk"); }
HLE_FUNC("igLogToFile", ig_igLogToFile) { no_write("LogToFile"); }

// Fonts: what a plugin gives ImGui as a font goes to stb_truetype, which follows the offsets in it unchecked. Checked
// first as a mod's font is (runtime/overlay.cpp overlay_font_copy), and ImGui gets its own copy: the atlas frees a font's
// data with the host's allocator, which a plugin's memory is not from. A file: read as ig_path allows.
void *overlay_font_copy(const void *data, size_t n, int font_no, const char *what);  // (runtime/overlay.cpp)
static ImFont *ig_add_font(ImFontAtlas *atlas, void *copy, size_t n, float size, const ImFontConfig *cfg, uint32_t ranges) {
    if (!atlas || !copy) {
        if (copy) igMemFree(copy);
        return NULL;
    }
    ImFontConfig *own = ImFontConfig_ImFontConfig();
    if (cfg) *own = *cfg;
    own->FontData = NULL;
    own->FontDataOwnedByAtlas = true;  // (the copy is ImGui's memory)
    ImFont *f = ImFontAtlas_AddFontFromMemoryTTF(atlas, copy, (int)n, size, own, GP(ranges));
    ImFontConfig_destroy(own);
    return f;
}
HLE_FUNC("ImFontAtlas_AddFontFromFileTTF", ig_ImFontAtlas_AddFontFromFileTTF) {
    uint32_t a0 = c->r[0], a1 = c->r[1], a3 = c->r[3], a4 = STK(0);
    float size = ig_f(c->r[2]);
    if (!a0) { ig_null_self(c, "ImFontAtlas_AddFontFromFileTTF", 0); return; }
    IG_ENTER(c);
    ImFontAtlas *atlas = m_in(a0, T_ImFontAtlas);
    ImFontConfig *cfg = m_in(a3, T_ImFontConfig);
    const char *path = ig_path(a1);
    size_t n = 0;
    void *file = ig_load(path, 64u << 20, &n), *copy = NULL;
    if (file) copy = overlay_font_copy(file, n, cfg ? cfg->FontNo : 0, path), igMemFree(file);
    else LOG("[forge] a plugin's font %.200s: not loaded (no such file, or larger than 64 MB)\n", a1 ? (const char *)G2H(a1) : "(null)");
    ImFont *f = ig_add_font(atlas, copy, n, size, cfg, a4);
    m_after(a0);
    m_after(a3);
    IG_LEAVE(c);
    c->r[0] = m_out(f, T_ImFont);
}
HLE_FUNC("ImFontAtlas_AddFontFromMemoryTTF", ig_ImFontAtlas_AddFontFromMemoryTTF) {
    uint32_t a0 = c->r[0], a1 = c->r[1], a2 = c->r[2], a4 = STK(0), a5 = STK(1);
    float size = ig_f(c->r[3]);
    if (!a0) { ig_null_self(c, "ImFontAtlas_AddFontFromMemoryTTF", 0); return; }
    IG_ENTER(c);
    ImFontAtlas *atlas = m_in(a0, T_ImFontAtlas);
    ImFontConfig *cfg = m_in(a4, T_ImFontConfig);
    void *copy = (int32_t)a2 > 0 && ig_span(a1, a2) ? overlay_font_copy(G2H(a1), a2, cfg ? cfg->FontNo : 0, "(from memory)") : NULL;
    ImFont *f = ig_add_font(atlas, copy, a2, size, cfg, a5);
    m_after(a0);
    m_after(a4);
    IG_LEAVE(c);
    c->r[0] = m_out(f, T_ImFont);
}

// Texture pixels: a plugin fills an ImTextureData's pixels itself (GetPixels), which are in ImGui's host memory, so
// it gets a copy of them in guest memory (the guest's malloc) instead. The copy goes over ImGui's when the texture is
// registered and whenever ImGui is about to upload it (Status WantCreate / WantUpdates, after the plugins' frame
// callbacks: tex_sync).
typedef struct { ImTextureData *tex; uint32_t g, size; } TexPixels;
#define MAX_TEXPIX 32
static TexPixels texpix[MAX_TEXPIX];

static uint32_t guest_alloc(Cpu *c, uint32_t n) {
    c->r[0] = n;
    guest_call(c, guest_sym("malloc"));
    return c->r[0];
}
static void guest_free(Cpu *c, uint32_t p) {
    c->r[0] = p;
    guest_call(c, guest_sym("free"));
}

// Point lists (ImDrawList_AddPolyline, AddConvexPolyFilled, AddConcavePolyFilled): the plugin's array of num_points
// ImVec2, two floats each as on the host, read where it is. The generator mirrors one ImVec2, so ImGui read the rest
// past it: lines to points all over the screen, or a crash (the DPS meter's graph: MHGURecomp issue 151).
static const ImVec2_c *points(uint32_t a, int n) {
    return a && n > 0 && n <= (1 << 20) && kernel_mapped(a, (uint32_t)n * sizeof(ImVec2_c)) ? (const ImVec2_c *)G2H(a) : NULL;
}
HLE_FUNC("ImDrawList_AddPolyline", ig_ImDrawList_AddPolyline) {
    uint32_t a0 = c->r[0], a1 = c->r[1], a2 = c->r[2], a3 = c->r[3];
    float a4 = ig_f(STK(0));
    uint32_t a5 = STK(1);
    IG_ENTER(c);
    void *ha0 = m_in(a0, T_ImDrawList);
    const ImVec2_c *p = points(a1, (int)a2);
    if (ha0 && p) ImDrawList_AddPolyline(ha0, p, (int)a2, a3, a4, a5);
    m_after(a0);
    IG_LEAVE(c);
}
HLE_FUNC("ImDrawList_AddConvexPolyFilled", ig_ImDrawList_AddConvexPolyFilled) {
    uint32_t a0 = c->r[0], a1 = c->r[1], a2 = c->r[2], a3 = c->r[3];
    IG_ENTER(c);
    void *ha0 = m_in(a0, T_ImDrawList);
    const ImVec2_c *p = points(a1, (int)a2);
    if (ha0 && p) ImDrawList_AddConvexPolyFilled(ha0, p, (int)a2, a3);
    m_after(a0);
    IG_LEAVE(c);
}
HLE_FUNC("ImDrawList_AddConcavePolyFilled", ig_ImDrawList_AddConcavePolyFilled) {
    uint32_t a0 = c->r[0], a1 = c->r[1], a2 = c->r[2], a3 = c->r[3];
    IG_ENTER(c);
    void *ha0 = m_in(a0, T_ImDrawList);
    const ImVec2_c *p = points(a1, (int)a2);
    if (ha0 && p) ImDrawList_AddConcavePolyFilled(ha0, p, (int)a2, a3);
    m_after(a0);
    IG_LEAVE(c);
}

// Glyph ranges: ImGui's own list is host memory, so a plugin gets a copy of it in guest memory (the guest's malloc),
// made at the first call. BuildRanges: the generator leaves it out (its ImVector<ImWchar> out argument, the plugin's:
// 32-bit Size, Capacity, Data). The ranges are appended to it as ImGui does, its Data grown with the guest's malloc /
// free (what the plugin's ImVector frees it with: Forge's allocators). A plugin that builds CJK ranges for its font
// drew nothing with them left empty (the HP overlay of MHGURecomp-mods issue 30).
HLE_FUNC("ImFontAtlas_GetGlyphRangesDefault", ig_ImFontAtlas_GetGlyphRangesDefault) {
    static uint32_t copy;
    uint32_t a0 = c->r[0];
    IG_ENTER(c);
    void *ha0 = m_in(a0, T_ImFontAtlas);
    const ImWchar *r = ImFontAtlas_GetGlyphRangesDefault(ha0);
    m_after(a0);
    IG_LEAVE(c);
    if (!copy && r) {
        uint32_t n = 1;  // (with the 0 at its end)
        while (r[n - 1]) n++;
        if ((copy = guest_alloc(c, n * (uint32_t)sizeof *r))) memcpy(G2H(copy), r, n * sizeof *r);
    }
    c->r[0] = copy;
}
HLE_FUNC("ImFontGlyphRangesBuilder_BuildRanges", ig_ImFontGlyphRangesBuilder_BuildRanges) {
    uint32_t a0 = c->r[0], out = c->r[1];
    ImVector_ImWchar r = {0};
    IG_ENTER(c);
    void *ha0 = m_in(a0, T_ImFontGlyphRangesBuilder);
    if (ha0) ImFontGlyphRangesBuilder_BuildRanges(ha0, &r);
    m_after(a0);
    IG_LEAVE(c);
    if (out && r.Size > 0) {
        int32_t size = (int32_t)LD32(out), cap = (int32_t)LD32(out + 4);
        uint32_t data = LD32(out + 8);
        if (size < 0 || !data) size = 0;
        if (size + r.Size > cap || !data) {
            int32_t want = size + r.Size, grown = cap + cap / 2;
            int32_t ncap = grown > want ? grown : want;
            uint32_t g = guest_alloc(c, (uint32_t)ncap * (uint32_t)sizeof(ImWchar));
            if (g) {
                if (size) memcpy(G2H(g), G2H(data), (size_t)size * sizeof(ImWchar));
                if (data) guest_free(c, data);
                data = g, cap = ncap;
                ST32(out + 4, (uint32_t)cap);
                ST32(out + 8, data);
            }
        }
        if (data && size + r.Size <= cap) {
            memcpy((ImWchar *)G2H(data) + size, r.Data, (size_t)r.Size * sizeof(ImWchar));
            ST32(out, (uint32_t)(size + r.Size));
        }
    }
    igMemFree(r.Data);
}

static TexPixels *tex_find(const ImTextureData *t) {
    for (int i = 0; i < MAX_TEXPIX; i++)
        if (texpix[i].tex == t) return &texpix[i];
    return NULL;
}

static uint32_t tex_pixels(Cpu *c, ImTextureData *t) {
    if (!t || !t->Pixels) return 0;
    uint32_t size = (uint32_t)(t->Width * t->Height * t->BytesPerPixel);
    TexPixels *e = tex_find(t);
    if (e && e->size != size) guest_free(c, e->g), e->g = 0;  // (created again at another size)
    if (!e && !(e = tex_find(NULL))) {
        LOG("[forge] plugins have %d textures with pixels of their own: no more\n", MAX_TEXPIX);
        return 0;
    }
    if (!e->g) {
        uint32_t g = guest_alloc(c, size);
        if (!g) return 0;
        memcpy(G2H(g), t->Pixels, size);
        e->tex = t, e->g = g, e->size = size;
    }
    return e->g;
}

static void tex_copy(TexPixels *e) {
    ImTextureData *t = e->tex;
    if (t->Pixels && (uint32_t)(t->Width * t->Height * t->BytesPerPixel) == e->size) memcpy(t->Pixels, G2H(e->g), e->size);
}

static void tex_sync(void) {
    for (int i = 0; i < MAX_TEXPIX; i++)
        if (texpix[i].tex && (texpix[i].tex->Status == ImTextureStatus_WantCreate ||
                              texpix[i].tex->Status == ImTextureStatus_WantUpdates))
            tex_copy(&texpix[i]);
}

HLE_FUNC("ImTextureData_GetPixels", ig_ImTextureData_GetPixels) {
    uint32_t a0 = c->r[0];
    IG_ENTER(c);
    ImTextureData *t = m_in(a0, T_ImTextureData);
    uint32_t g = tex_pixels(c, t);
    m_after(a0);
    IG_LEAVE(c);
    c->r[0] = g;
}
HLE_FUNC("ImTextureData_GetPixelsAt", ig_ImTextureData_GetPixelsAt) {
    uint32_t a0 = c->r[0], x = c->r[1], y = c->r[2];
    IG_ENTER(c);
    ImTextureData *t = m_in(a0, T_ImTextureData);
    uint32_t g = tex_pixels(c, t);
    if (g) g += (x + y * (uint32_t)t->Width) * (uint32_t)t->BytesPerPixel;
    m_after(a0);
    IG_LEAVE(c);
    c->r[0] = g;
}
HLE_FUNC("igRegisterUserTexture", ig_igRegisterUserTexture) {
    uint32_t a0 = c->r[0];
    IG_ENTER(c);
    ImTextureData *t = m_in(a0, T_ImTextureData);
    TexPixels *e = t ? tex_find(t) : NULL;
    if (e) tex_copy(e);
    igRegisterUserTexture(t);
    m_after(a0);
    IG_LEAVE(c);
}
HLE_FUNC("ImTextureData_destroy", ig_ImTextureData_destroy) {
    uint32_t a0 = c->r[0];
    IG_ENTER(c);
    ImTextureData *t = m_in(a0, T_ImTextureData);
    TexPixels *e = t ? tex_find(t) : NULL;
    if (e) guest_free(c, e->g), *e = (TexPixels){0};
    ImTextureData_destroy(t);
    m_destroy(a0);
    IG_LEAVE(c);
}

// Context hooks: the plugin's ImGuiContextHook is its own struct (HookId, Type, Owner, Callback, UserData: 5 words),
// kept in a copy of ours in guest memory (the plugin's may be on its stack). ImGui gets a hook whose callback runs the
// plugin's on the thread building the frame (overlay_frame: the game's), with that copy, as ImGui would pass its own.
typedef struct { ImGuiContext *ctx; ImGuiID id; uint32_t guest; } ContextHook;
static ContextHook *context_hooks;  // (for forge_imgui_unload; guest 0: free)
static unsigned ncontext_hooks;

void forge_imgui_unload(uint32_t base, uint32_t size) {
    for (unsigned i = 0; i < ncontext_hooks; i++) {
        uint32_t g = context_hooks[i].guest;
        if (!g || LD32(g + 12) < base || (uint64_t)LD32(g + 12) >= (uint64_t)base + size) continue;
        igRemoveContextHook(context_hooks[i].ctx, context_hooks[i].id);
        context_hooks[i].guest = 0;
        gmem_free(g, 20);
    }
}

static void tr_context_hook(ImGuiContext *ctx, ImGuiContextHook *h) {
    uint32_t g = (uint32_t)(uintptr_t)h->UserData;
    if (!t_cpu) return;  // (not a plugin's thread: ImGui shutting down at exit)
    ST32(g, h->HookId);
    cb_call(LD32(g + 12), m_out(ctx, T_ImGuiContext), g);
}
HLE_FUNC("igAddContextHook", ig_igAddContextHook) {
    uint32_t a0 = c->r[0], a1 = c->r[1];
    IG_ENTER(c);
    ImGuiContext *ctx = m_in(a0, T_ImGuiContext);
    ImGuiID id = 0;
    unsigned slot = 0;
    while (slot < ncontext_hooks && context_hooks[slot].guest) slot++;
    if (slot == ncontext_hooks) {
        ContextHook *grown = realloc(context_hooks, (ncontext_hooks + 16) * sizeof *grown);
        if (grown) {
            memset(grown + ncontext_hooks, 0, 16 * sizeof *grown);
            context_hooks = grown, ncontext_hooks += 16;
        }
    }
    if (ctx && a1 && LD32(a1 + 12) && slot < ncontext_hooks) {
        uint32_t g = gmem_alloc(20);
        memcpy(G2H(g), G2H(a1), 20);
        ImGuiContextHook h = {0};
        h.Type = (ImGuiContextHookType)LD32(a1 + 4);
        h.Owner = LD32(a1 + 8);
        h.Callback = tr_context_hook;
        h.UserData = (void *)(uintptr_t)g;
        id = igAddContextHook(ctx, &h);
        ST32(g, id);
        context_hooks[slot].ctx = ctx; context_hooks[slot].id = id; context_hooks[slot].guest = g;
    }
    m_after(a0);
    IG_LEAVE(c);
    c->r[0] = id;
}

HLE_FUNC("igNewFrame", ig_igNewFrame) { frame_call(c, "NewFrame"); }
HLE_FUNC("igEndFrame", ig_igEndFrame) { frame_call(c, "EndFrame"); }
HLE_FUNC("igRender", ig_igRender) { frame_call(c, "Render"); }
HLE_FUNC("igGetDrawData", ig_igGetDrawData) { frame_call(c, "GetDrawData"); }

// ------------------------------------------------------------------ the plugins' entry points (overlay.cpp)
void forge_imgui_init(void *cpu) {
    Cpu *c = cpu;
    if (!g_alloc_fn) {
        g_alloc_fn = hle_register("forge:imgui_alloc", imgui_alloc);
        g_free_fn = hle_register("forge:imgui_free", imgui_free);
    }
    t_cpu = c;
    uint32_t ctx = m_out(igGetCurrentContext(), T_ImGuiContext);
    forge_plugins_imgui(c, FORGE_IMGUI_INIT, ctx, g_alloc_fn, g_free_fn);
    hot_push();
}

void forge_imgui_run(void *cpu, int which) {
    Cpu *c = cpu;
    t_cpu = c;
    hot_pull();
    forge_plugins_imgui(c, which, 0, 0, 0);
    hot_push();
    tex_sync();
    if (nmir - nmfree >= sweep_at) mirrors_sweep();
    swept_full = false;
}
