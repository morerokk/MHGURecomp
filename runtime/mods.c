// Mod folders (mods.h).
#include "mods.h"
#include "modorder.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "rt.h"
#include "interp.h"

static bool is_dir(const char *p) {
    struct stat st;
    return !stat(p, &st) && S_ISDIR(st.st_mode);
}

void mods_make_dir(void) {
    if (!is_dir(mods_dir())) mkdir(mods_dir(), 0755);
}

#define MAX_MODS 256
static char *g_names[MAX_MODS];
static int g_nmods = -1;

static void list_mods(void) {
    if (g_nmods >= 0) return;
    g_nmods = 0;
    ModEntry all[MODS_MAX];
    int n = mods_installed(all, MODS_MAX);
    for (int i = 0; i < n; i++)
        if (all[i].on) g_names[g_nmods++] = strdup(all[i].name);
    char path[1100];
    snprintf(path, sizeof path, "%s/load_order.txt", mods_dir());
    struct stat st;
    if (!stat(path, &st)) LOG("[mods] %d mod(s) loading, in the order of %s\n", g_nmods, path);
}

// The mods this game runs (on in the Mods tab when it started), in load order; any thread once the game runs (the
// list is made at start and never changes: a change in the Mods tab waits for a restart).
int mods_loaded(const char **out, int max) {
    int n = __atomic_load_n(&g_nmods, __ATOMIC_ACQUIRE), k = 0;
    for (int i = 0; i < n && k < max; i++) out[k++] = g_names[i];
    return n < 0 ? 0 : n;
}

static const char *g_layer_mod[MAX_MODS];
const char *mods_layer_mod(int i) { return i >= 0 && i < MAX_MODS && g_layer_mod[i] ? g_layer_mod[i] : "?"; }

int mods_romfs_layers(const char **out, int max) {
    list_mods();
    int k = 0;
    for (int i = 0; i < g_nmods && k < max; i++) {
        char mod[1100], path[1100];
        snprintf(mod, sizeof mod, "%s/%s", mods_dir(), g_names[i]);
        if (!is_dir(mod)) { LOG("[mods] %s: no such folder in %s\n", g_names[i], mods_dir()); continue; }
        if (!mods_romfs_of(g_names[i], path, sizeof path)) continue;
        if (k < MAX_MODS) g_layer_mod[k] = g_names[i];
        out[k++] = strdup(path);
        LOG("[mods] %s: romfs %s\n", g_names[i], path);
    }
    return k;
}

// ------------------------------------------------------------------ exefs modules
const char *mods_exefs_file(const char *name, char *path, size_t n, bool (*skip)(const char *path, const char *mod)) {
    list_mods();
    const char *found = NULL;
    for (int i = 0; i < g_nmods; i++) {
        char mod[1100], ex[1100], p[1300];
        struct stat st;
        snprintf(mod, sizeof mod, "%s/%s", mods_dir(), g_names[i]);
        if (!mods_find_dir(mod, "exefs", 3, ex, sizeof ex)) continue;
        snprintf(p, sizeof p, "%s/%s", ex, name);
        if (stat(p, &st) || !S_ISREG(st.st_mode) || (skip && skip(p, g_names[i]))) continue;
        if (found) LOG("[mods] %s and %s both have exefs/%s: %s's is used\n", found, g_names[i], name, g_names[i]);
        found = g_names[i];
        snprintf(path, n, "%s", p);
    }
    return found;
}

// ------------------------------------------------------------------ exefs patches
typedef struct {
    Module *m;
    const char *mod, *file;
    int data, code, bad;
} Apply;

// Patches of main's or sdk's code, for mods_patch_code
typedef struct { Module *m; uint32_t off, len; uint8_t *bytes; const char *mod, *file; } Pending;
static Pending *pending;
static int npending, pending_cap;
// Code patches can be restored at runtime. Data patches precede relocation and
// may describe live objects, so those and replacement subsdks still need a restart.
typedef struct { uint32_t addr, len; uint8_t *before, *after, *source; } Undo;
static Undo *undo;
static int nundo;
static bool data_patched, collecting, collect_bad;
static uint8_t patch_ids[MAX_MODULES][32];
static bool patch_known[MAX_MODULES];

// Every patch of the module being patched (mods_patch_module), in the order applied: two mods that change the same
// bytes differently are logged (report_overlaps), the later one's bytes are the ones used.
typedef struct { uint32_t off, len, seq; const char *mod; uint8_t *bytes; } Seen;
static Seen *seen;
static int nseen, seen_cap;

static void remember(const char *mod, uint32_t off, const uint8_t *bytes, uint32_t len) {
    if (nseen == seen_cap) {
        seen_cap = seen_cap ? 2 * seen_cap : 256;
        seen = realloc(seen, seen_cap * sizeof *seen);
    }
    Seen *s = &seen[nseen];
    s->off = off, s->len = len, s->seq = (uint32_t)nseen, s->mod = mod, s->bytes = malloc(len);
    memcpy(s->bytes, bytes, len);
    nseen++;
}

static int by_off(const void *x, const void *y) {
    const Seen *a = x, *b = y;
    return a->off != b->off ? (a->off < b->off ? -1 : 1) : (a->seq < b->seq ? -1 : a->seq > b->seq);
}

static void report_overlaps(const Module *m) {
    enum { PAIRS = 32, SHOWN = 3 };
    struct { const char *first, *later; int n; uint32_t at[SHOWN]; } pair[PAIRS];
    int npair = 0;
    qsort(seen, nseen, sizeof *seen, by_off);
    for (int i = 0; i < nseen; i++) {
        const Seen *a = &seen[i];
        for (int j = i + 1; j < nseen && seen[j].off < a->off + a->len; j++) {
            const Seen *b = &seen[j];
            if (b->mod == a->mod) continue;
            uint32_t lo = b->off, hi = a->off + a->len < b->off + b->len ? a->off + a->len : b->off + b->len;
            if (!memcmp(a->bytes + (lo - a->off), b->bytes, hi - lo)) continue;  // (the same change: no conflict)
            const Seen *first = a->seq < b->seq ? a : b, *later = a->seq < b->seq ? b : a;
            int k = 0;
            while (k < npair && !(pair[k].first == first->mod && pair[k].later == later->mod)) k++;
            if (k == npair) {
                if (npair == PAIRS) continue;
                pair[npair].first = first->mod, pair[npair].later = later->mod, pair[npair++].n = 0;
            }
            if (pair[k].n < SHOWN) pair[k].at[pair[k].n] = lo;
            pair[k].n++;
        }
    }
    for (int k = 0; k < npair; k++) {
        LOG("[mods] %s changes %d place(s) of %s that %s changes too (", pair[k].later, pair[k].n, m->name,
            pair[k].first);
        for (int i = 0; i < pair[k].n && i < SHOWN; i++) LOG("%s%s+%x", i ? ", " : "", m->name, pair[k].at[i]);
        LOG("%s): %s's changes are used there (it loads later). Fine if it was made to go with %s; if not, one of the "
            "two may not work right\n", pair[k].n > SHOWN ? ", ..." : "", pair[k].later, pair[k].first);
    }
    for (int i = 0; i < nseen; i++) free(seen[i].bytes);
    nseen = 0;
}

// One patch: `len` bytes at offset `off` of the module's memory image.
static void apply(Apply *a, uint32_t off, const uint8_t *bytes, uint32_t len) {
    Module *m = a->m;
    if (!len) return;
    if ((uint64_t)off + len > m->size) { a->bad++; return; }
    if (collecting && (m > &g_modules[1] || off < m->text_off ||
                       (uint64_t)off + len > (uint64_t)m->text_off + m->text_size)) {
        collect_bad = true; return;
    }
    remember(a->mod, off, bytes, len);
    bool compiled = m == &g_modules[0] || m == &g_modules[1];  // (a subsdk's code is interpreted: it just changes)
    if (compiled && off < m->text_off + m->text_size && off + len > m->text_off) {  // code: see mods_patch_code
        if (npending == pending_cap) {
            pending_cap = pending_cap ? 2 * pending_cap : 256;
            pending = realloc(pending, pending_cap * sizeof *pending);
        }
        if (!a->code) a->file = strdup(a->file);  // Keep the name until the last code patch is logged.
        Pending *p = &pending[npending++];
        p->m = m, p->off = off, p->len = len, p->bytes = malloc(len), p->mod = a->mod, p->file = a->file;
        memcpy(p->bytes, bytes, len);
        a->code++;
        return;
    }
    data_patched = true;
    memcpy(G2H(m->base + off), bytes, len);
    a->data++;
}

static uint32_t ror32(uint32_t v, unsigned r) { return r ? v >> r | v << (32 - r) : v; }
// An ARM data-processing immediate (8 bits rotated right by an even amount) for v
static bool arm_imm(uint32_t v, uint32_t *enc) {
    for (unsigned rot = 0; rot < 16; rot++) {
        uint32_t x = rot ? v << (2 * rot) | v >> (32 - 2 * rot) : v;
        if (x < 256) { *enc = rot << 8 | x; return true; }
    }
    return false;
}

// A patched word at a that leads into a mod's subsdk the loader placed elsewhere than the game's layout (loader_moved):
// a B / BL, an `add` / `sub pc, pc, #imm` (MH4U Port's hooks) or a pc-relative offset (a literal the code adds to
// pc, from up to 4 KiB before it) moved by the same difference. 1: a jump moved, 2: an offset moved, 0: not one of
// those, -1: can't be encoded.
static int retarget(uint32_t a, uint32_t *w) {
    uint32_t v = *w, enc;
    int32_t shift;
    if (v >> 28 != 0xF && (v & 0x0E000000) == 0x0A000000) {
        uint32_t t = a + 8 + (uint32_t)((int32_t)(v << 8) >> 6);
        if (!loader_moved(t, 0, &shift)) return 0;
        int32_t d = (int32_t)(t + (uint32_t)shift - (a + 8));
        if (d < -0x2000000 || d >= 0x2000000) return -1;
        *w = (v & 0xFF000000) | ((uint32_t)d >> 2 & 0xFFFFFF);
        return 1;
    }
    if ((v & 0x0FFFF000) == 0x028FF000 || (v & 0x0FFFF000) == 0x024FF000) {
        uint32_t imm = ror32(v & 0xFF, 2 * (v >> 8 & 15));
        uint32_t t = a + 8 + ((v & 0x0FFFF000) == 0x028FF000 ? imm : 0u - imm);
        if (!loader_moved(t, 0, &shift)) return 0;
        int32_t d = (int32_t)(t + (uint32_t)shift - (a + 8));
        if (!arm_imm(d < 0 ? 0u - (uint32_t)d : (uint32_t)d, &enc)) return -1;
        *w = (v & 0xF0000000) | (d < 0 ? 0x024FF000 : 0x028FF000) | enc;
        return 1;
    }
    if (!loader_moved(a + v, 0x1000, &shift)) return 0;
    *w = v + (uint32_t)shift;
    return 2;
}

// The moved jumps (retarget 1) stay in memory as the mod wrote them, the bytes it has on the console and in emulators:
// a Forge plugin that checks the game's code before it hooks it (WishFinder accepts MHGU Definitive Edition's own
// `add pc, pc, #imm` words at the places DE patches) sees what it sees there. The interpreter and the JIT, which run
// every patched function, decode them moved (interp.c code_word), while memory still has the mod's word (a hook or
// cheat writing over it after is run as it is). Offsets (retarget 2) are data the code loads, so they are moved in
// memory: no plugin checks those words, and a load can't tell them apart.
typedef struct { uint32_t addr, mem, run; } MovedWord;
static MovedWord *moved_words;
static int nmoved_words, moved_cap;

static void moved_word_add(uint32_t addr, uint32_t mem, uint32_t run) {
    for (int i = 0; i < nmoved_words; i++)  // (a later mod's patch of the same word replaces it)
        if (moved_words[i].addr == addr) {
            moved_words[i].mem = mem, moved_words[i].run = run;
            return;
        }
    if (nmoved_words == moved_cap) {
        moved_cap = moved_cap ? moved_cap * 2 : 256;
        moved_words = realloc(moved_words, moved_cap * sizeof *moved_words);
        if (!moved_words) FATAL("mods: no memory for the moved jumps\n");
    }
    moved_words[nmoved_words++] = (MovedWord){addr, mem, run};
}

static int moved_word_cmp(const void *a, const void *b) {
    uint32_t x = ((const MovedWord *)a)->addr, y = ((const MovedWord *)b)->addr;
    return x < y ? -1 : x > y;
}

bool mods_code_word(uint32_t pc, uint32_t *w) {
    int lo = 0, hi = nmoved_words - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        const MovedWord *m = &moved_words[mid];
        if (m->addr == pc) {
            if (*w != m->mem) return false;
            *w = m->run;
            return true;
        }
        if (m->addr < pc) lo = mid + 1;
        else hi = mid - 1;
    }
    return false;
}

// Where the word at a jumps, if it is a B / BL or an `add` / `sub pc, pc, #imm` (the jumps mods' hooks use)
static bool jump_target(uint32_t a, uint32_t v, uint32_t *t) {
    if (v >> 28 != 0xF && (v & 0x0E000000) == 0x0A000000) {
        *t = a + 8 + (uint32_t)((int32_t)(v << 8) >> 6);
        return true;
    }
    if ((v & 0x0FFFF000) == 0x028FF000 || (v & 0x0FFFF000) == 0x024FF000) {
        uint32_t imm = ror32(v & 0xFF, 2 * (v >> 8 & 15));
        *t = a + 8 + ((v & 0x0FFFF000) == 0x028FF000 ? imm : 0u - imm);
        return true;
    }
    return false;
}

static bool in_code(uint32_t t) {
    for (int i = 0; i < g_nexefs; i++) {
        const Module *m = &g_modules[i];
        if (t >= m->base + m->text_off && t < m->base + m->text_off + m->text_size) return true;
    }
    return false;
}

// Mods' jumps that lead where no module's code is (a build of the mod made for another set of mods' subsdks, which
// puts its own elsewhere): logged at start, and named if the game gets there (mods_jump_note)
typedef struct { uint32_t target, from; const char *mod, *module; } BadJump;
#define MAX_BAD_JUMPS 256
static BadJump bad_jumps[MAX_BAD_JUMPS];
static int nbad_jumps;

bool mods_jump_note(uint32_t pc, char *buf, size_t n) {
    for (int i = 0; i < nbad_jumps; i++) {
        const BadJump *b = &bad_jumps[i];
        if (b->target != pc) continue;
        snprintf(buf, n, "%x is where the mod %s jumps from %s+%x, where no code is: the mod doesn't fit the other mods "
                 "installed (see its [mods] warning at the start of log.txt)", pc, b->mod, b->module, b->from);
        return true;
    }
    return false;
}

static void report_bad_jumps(const char *mod, const char *file, int first, int count) {
    LOG("[mods] %s: %s: %d jump(s) lead where no module's code is (", mod, file, count);
    for (int i = first; i < nbad_jumps && i < first + 3; i++)
        LOG("%s%s+%x -> %08x", i > first ? ", " : "", bad_jumps[i].module, bad_jumps[i].from, bad_jumps[i].target);
    LOG("%s): the game crashes when it gets to one. ", count > 3 ? ", ..." : "");
    const Module *own = NULL;
    for (int i = 2; i < g_nexefs; i++)
        if (g_modules[i].mod && !strcmp(g_modules[i].mod, mod)) own = &g_modules[i];
    if (own)
        LOG("This build of the mod was likely made for other mods' subsdks before its %s (the layout of the mods "
            "installed puts it at %08x): install the mods it was built with, or get its build for the mods you have\n",
            own->name, own->expected ? own->expected : own->base);
    else
        LOG("This build of the mod may be for another version of the game or for other mods\n");
}

// The patches of main's and sdk's code: the bytes go into memory now (offsets into a moved subsdk retargeted, jumps
// into it as written and run retargeted: MovedWord), and every function they touch runs in the interpreter from now
// on (dispatch_interpret, as a cheat's changes do), which reads them there.
void mods_patch_code(void) {
    int words = 0, fns = 0, moved = 0, failed = 0, bad = 0, bad_first = nbad_jumps;
    if (npending) {
        undo = realloc(undo, ((size_t)nundo + npending) * sizeof *undo);
        if (!undo) FATAL("mods: no memory for patch records\n");
    }
    for (int i = 0; i < npending; i++) {
        Pending *p = &pending[i];
        const Module *m = p->m;
        uint32_t a = m->base + p->off;
        Undo *u = &undo[nundo++];
        *u = (Undo){a, p->len, malloc(p->len), p->bytes, malloc(p->len)};
        if (!u->before || !u->source) FATAL("mods: no memory for patch bytes\n");
        memcpy(u->source, p->bytes, p->len);
        for (uint32_t k = (4 - (a & 3)) & 3; k + 4 <= p->len; k += 4) {
            uint32_t w, mem;
            memcpy(&w, p->bytes + k, 4);
            mem = w;
            int r = retarget(a + k, &w);
            if (r < 0) LOG("[mods] %s: %s: the jump at %s+%x into a moved subsdk can't be encoded there (left as it is)\n",
                           p->mod, p->file, m->name, a + k - m->base);
            uint32_t to;
            int32_t shift;
            if (r < 0 && (w >> 25) == 0x75 && jump_target(a + k, w, &to) && loader_moved(to, 0, &shift) &&
                to + (uint32_t)shift >= PLUGIN_BASE) {  // (a B / BL to a subsdk at SUBSDK2_BASE: it would run sdk's code)
                rt_blame(EXIT_CRASH_SUBSDK);
                FATAL("mod %s: %s: the branch at %s+%x can't reach the mod's subsdk, which is too big to be loaded nearer "
                      "(`add pc, pc, #imm` jumps reach it)\n", p->mod, p->file, m->name, a + k - m->base);
            }
            moved += r > 0, failed += r < 0;
            if (r == 1) moved_word_add(a + k, mem, w);
            else memcpy(p->bytes + k, &w, 4);
            uint32_t t;
            if (r >= 0 && jump_target(a + k, w, &t) && !in_code(t)) {
                if (nbad_jumps < MAX_BAD_JUMPS)
                    bad_jumps[nbad_jumps++] = (BadJump){t, a + k - m->base, p->mod, m->name};
                bad++;
            }
        }
        memcpy(u->before, G2H(a), p->len);
        memcpy(G2H(a), p->bytes, p->len);
        uint32_t last = 0;
        for (uint32_t w = a & ~3u; w < a + p->len; w += 4, words++) {
            uint32_t next, entry = dispatch_function_at(w, &next);
            if (!entry || entry == last) continue;
            last = entry;
            int r = dispatch_interpret(entry, next ? next : m->base + m->text_off + m->text_size);
            fns += r > 0;
            if (r < 0) LOG("[mods] %s: %s: the function at %s+%x can't run in the interpreter: the patch at %s+%x has no effect\n",
                           p->mod, p->file, m->name, entry - m->base, m->name, a - m->base);
        }
        bool last_of_file = i + 1 == npending || pending[i + 1].file != p->file;
        if (!last_of_file) continue;
        LOG("[mods] %s: %s: %d word(s) of code patched, %d function(s) run in the interpreter now", p->mod, p->file,
            words, fns);
        if (moved || failed) LOG(", %d jump(s) / offset(s) into a moved subsdk retargeted%s", moved, failed ? " (some failed)" : "");
        LOG("\n");
        if (bad) report_bad_jumps(p->mod, p->file, bad_first, bad);
        free((char *)p->file);
        words = fns = moved = failed = bad = 0, bad_first = nbad_jumps;
    }
    if (nmoved_words) qsort(moved_words, nmoved_words, sizeof *moved_words, moved_word_cmp);
    free(pending);
    pending = NULL, npending = pending_cap = 0;
}

static int hexval(int c) { return isdigit(c) ? c - '0' : isxdigit(c) ? (tolower(c) - 'a' + 10) : -1; }

// Leading hex digits of `s` as a build id prefix: does it match `id`? (Patches name or tag a shortened id.)
static bool id_matches(const char *s, const uint8_t id[32]) {
    int n = 0;
    for (; hexval(s[n]) >= 0 && n < 64; n++)
        if (hexval(s[n]) != ((id[n / 2] >> (n & 1 ? 0 : 4)) & 15)) return false;
    return n >= 16;  // (at least 8 bytes of the id)
}

// IPSwitch text patches: "@nsobid-<id>", "@flag offset_shift <n>", "@little-endian" / "@big-endian",
// "@enabled" / "@disabled" blocks of "<hex offset> <hex bytes | "string">" lines, "@stop", // comments.
// Offsets + offset_shift are IPS offsets (the NSO file's 0x100-byte header included).
static void pchtxt(Apply *a, const char *path, const uint8_t id[32]) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[4096];
    bool ours = false, on = false, le = false;
    long shift = 0;
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        while (isspace((unsigned char)*s)) s++;
        char *cm = strstr(s, "//");
        if (cm) *cm = 0;
        s[strcspn(s, "\r\n")] = 0;
        if (!*s) continue;
        if (!strncasecmp(s, "@nsobid-", 8)) { ours = id_matches(s + 8, id); continue; }
        if (!strncasecmp(s, "@flag", 5)) {
            char key[64];
            long v;
            if (sscanf(s + 5, "%63s %li", key, &v) == 2 && !strcasecmp(key, "offset_shift")) shift = v;
            continue;
        }
        if (!strncasecmp(s, "@little-endian", 14)) { le = true; continue; }
        if (!strncasecmp(s, "@big-endian", 11)) { le = false; continue; }
        if (!strncasecmp(s, "@enabled", 8)) { on = true; continue; }
        if (!strncasecmp(s, "@disabled", 9)) { on = false; continue; }
        if (!strncasecmp(s, "@stop", 5)) break;
        if (*s == '@' || !ours || !on) continue;
        char *end;
        unsigned long off = strtoul(s, &end, 16);
        if (end == s || !isspace((unsigned char)*end)) continue;
        while (isspace((unsigned char)*end)) end++;
        uint8_t buf[2048];
        uint32_t n = 0;
        if (*end == '"') {  // a string, written without its terminator
            for (char *q = end + 1; *q && *q != '"' && n < sizeof buf; q++) {
                if (*q == '\\' && q[1]) {
                    q++;
                    buf[n++] = *q == 'n' ? '\n' : *q == 't' ? '\t' : *q == '0' ? 0 : (uint8_t)*q;
                } else {
                    buf[n++] = (uint8_t)*q;
                }
            }
        } else {
            for (char *q = end; hexval(q[0]) >= 0 && hexval(q[1]) >= 0 && n < sizeof buf; q += 2)
                buf[n++] = (uint8_t)(hexval(q[0]) << 4 | hexval(q[1]));
            if (le)
                for (uint32_t i = 0; i < n / 2; i++) { uint8_t t = buf[i]; buf[i] = buf[n - 1 - i]; buf[n - 1 - i] = t; }
        }
        long ips = (long)off + shift;
        if (ips < 0x100) { a->bad++; continue; }
        apply(a, (uint32_t)(ips - 0x100), buf, n);
    }
    fclose(f);
}

// IPS ("PATCH", 24-bit offsets, "EOF") and IPS32 ("IPS32", 32-bit offsets, "EEOF"); offsets include the NSO's
// 0x100-byte header. A size of 0 is a run of one byte.
static void ips(Apply *a, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = len >= 0 ? malloc(len > 0 ? (size_t)len : 1) : NULL;  // (ftell's -1: no size, read as a bad patch)
    long got = b ? (long)fread(b, 1, (size_t)len, f) : 0;
    fclose(f);
    bool i32 = got >= 5 && !memcmp(b, "IPS32", 5);
    if (!i32 && (got < 5 || memcmp(b, "PATCH", 5))) { a->bad++; free(b); return; }
    int ow = i32 ? 4 : 3;
    long p = 5;
    while (p + ow <= got) {
        if (!memcmp(b + p, i32 ? "EEOF" : "EOF", ow)) break;
        uint32_t off = 0;
        for (int i = 0; i < ow; i++) off = off << 8 | b[p + i];
        p += ow;
        if (p + 2 > got) break;
        uint32_t size = (uint32_t)b[p] << 8 | b[p + 1];
        p += 2;
        uint8_t *data = b + p, run[0x10000];
        if (!size) {
            if (p + 3 > got) break;
            size = (uint32_t)b[p] << 8 | b[p + 1];
            memset(run, b[p + 2], size);
            data = run;
            p += 3;
        } else {
            if (p + size > got) break;
            p += size;
        }
        if (off < 0x100) { a->bad++; continue; }
        apply(a, off - 0x100, data, size);
    }
    if (p + ow > got || memcmp(b + p, i32 ? "EEOF" : "EOF", ow)) a->bad++;
    free(b);
}

void mods_patch_module(Module *m, const uint8_t build_id[32]) {
    int index = (int)(m - g_modules);
    if (index >= 0 && index < MAX_MODULES) {
        memcpy(patch_ids[index], build_id, 32);
        patch_known[index] = true;
    }
    list_mods();
    for (int i = 0; i < g_nmods; i++) {
        char mod[1100], ex[1100];
        snprintf(mod, sizeof mod, "%s/%s", mods_dir(), g_names[i]);
        if (!mods_find_dir(mod, "exefs", 3, ex, sizeof ex)) continue;
        DIR *d = opendir(ex);
        if (!d) continue;
        struct dirent *e;
        while ((e = readdir(d))) {
            const char *dot = strrchr(e->d_name, '.');
            if (!dot) continue;
            char path[1300];
            snprintf(path, sizeof path, "%s/%s", ex, e->d_name);
            Apply a = {m, g_names[i], e->d_name, 0, 0, 0};
            if (!strcasecmp(dot, ".pchtxt")) pchtxt(&a, path, build_id);
            else if (!strcasecmp(dot, ".ips") && id_matches(e->d_name, build_id)) ips(&a, path);
            if (!a.data && !a.code && !a.bad) continue;  // (for another module or version)
            LOG("[mods] %s: %s for %s: %d data patch(es) applied", a.mod, a.file, m->name, a.data);
            if (a.code) LOG(", %d code patch(es) (applied once the game's code is set up)", a.code);
            if (collecting && a.bad) collect_bad = true;
            if (a.bad) LOG(", %d outside the module (ignored)", a.bad);
            LOG("\n");
        }
        closedir(d);
    }
    report_overlaps(m);
}

static void discard_pending(void) {
    for (int i = 0; i < npending; i++) {
        free(pending[i].bytes);
        if (i + 1 == npending || pending[i + 1].file != pending[i].file) free((char *)pending[i].file);
    }
    free(pending); pending = NULL; npending = pending_cap = 0;
}

int mods_reload_patches(void) {
    if (data_patched) { LOG("[mods] patches touch live data: restart needed\n"); return -1; }
    collecting = true; collect_bad = false;
    for (int i = 0; i < g_nexefs; i++)
        if (patch_known[i]) mods_patch_module(&g_modules[i], patch_ids[i]);
    collecting = false;
    if (collect_bad) {
        discard_pending();
        LOG("[mods] invalid patch or replacement touches live data: restart needed\n");
        return -1;
    }
    // Leave unchanged patches alone, including any hooks installed over them.
    if (npending == nundo) {
        int i = 0;
        for (; i < nundo; i++) {
            Pending *p = &pending[i];
            if (p->m->base + p->off != undo[i].addr || p->len != undo[i].len ||
                memcmp(p->bytes, undo[i].source, p->len)) break;
        }
        if (i == nundo) { discard_pending(); return 0; }
    }
    // Extending a patch to a new address could overwrite an unjournalled hook
    // or live object. This development path updates the already patched sites.
    for (int i = 0; i < npending; i++)
        for (uint32_t k = 0; k < pending[i].len; k++) {
            uint32_t addr = pending[i].m->base + pending[i].off + k;
            bool covered = false;
            for (int j = 0; j < nundo && !covered; j++)
                covered = addr >= undo[j].addr && addr - undo[j].addr < undo[j].len;
            if (!covered) { discard_pending(); LOG("[mods] new patch site needs a restart\n"); return -1; }
        }
    // Validate the final, layered bytes before touching anything. A Forge hook
    // or a cheat that covers a patch must not be erased by restoring it.
    for (int i = 0; i < nundo; i++) {
        Undo *u = &undo[i];
        for (uint32_t k = 0; k < u->len; k++) {
            uint32_t addr = u->addr + k;
            uint8_t expected = u->after[k];
            for (int j = i + 1; j < nundo; j++)
                if (addr >= undo[j].addr && addr - undo[j].addr < undo[j].len) expected = undo[j].after[addr - undo[j].addr];
            if (LD8(addr) != expected) { discard_pending(); LOG("[mods] patch at %08x was changed by another owner: restart needed\n", addr); return -1; }
        }
    }
    for (int i = nundo; i--;) {
        memcpy(G2H(undo[i].addr), undo[i].before, undo[i].len);
        free(undo[i].before); free(undo[i].after); free(undo[i].source);
    }
    free(undo); undo = NULL; nundo = 0;
    nmoved_words = nbad_jumps = 0;
    mods_patch_code();
    interp_code_changed();
    LOG("[mods] code patches refreshed\n");
    return nundo;
}
