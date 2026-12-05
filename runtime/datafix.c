// Built-in fixes of the game's own data (datafix.h), made at start from the player's files: nothing of the game's is
// shipped. A fix names an archive entry; its data is read from the game's RomFS and changed only when it is exactly
// the data the fix was made for (its size and FNV-1a hash), and the result must hash to what was tested. The changed
// entries go into partial archives (one entry each, arcmerge.h) under cache/datafix/romfs, which services/fs.c layers
// over the game's files before the mods: the RomFS merges a partial archive into the game's, and a mod that changes
// the same entry still wins. Made once; a stamp file (the fixes' version, which are on, the sources' sizes and times)
// tells a later start to take them as they are.
//
// The village walk (lco_3 motion 2, player\mot\co\lco_3 in arc/player/lobby/com.arc; [Graphics] FixWalkCycle, on by
// default; MHGU_FIX_WALK=0|1 overrides). Its root motion (the root bone's translation, codec 4: per key 16-bit x, y, z
// scaled by the track's bounds and a 16-bit count of the frames to the next key) moves the hunter, and the camera that
// follows them, 2.73 units a frame until frame 103 of the loop (36..110), then 2.87 3.15 4.71 3.89 2.56 2.56 2.38: a
// lurch forward once every stride (every 1.23 s of game time, at any frame rate), the keys from frame 103 to 109
// being dense and uneven (measured: the hunter's +0x40 per update from player snapshots matched the decoded keys to
// 0.05). The fix puts those keys (103, 104, 105, 106, 107, 109) on the straight line between the keys at frames 96
// and 110, which are kept: 2.95 a frame through to the loop's end, the loop's displacement (212.3) and so the walking
// speed unchanged, the same number of keys and bytes. Checked in the game: no lurch left (16 in 600 updates before).
#include "datafix.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <zlib.h>

#include "config.h"
#include "rt.h"

#define DF_VERSION 1
#define DF_DIR     "cache/datafix"
#define DF_ROMFS   DF_DIR "/romfs"
#define ARC_HEAD   12u
#define ARC_ENTRY  80u
#define SIZE_MASK  0x1FFFFFFFu
#define LMT_TRACK  0x24u

static uint64_t fnv1a(const uint8_t *p, size_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = v, p[1] = v >> 8, p[2] = v >> 16, p[3] = v >> 24; }

// ------------------------------------------------------------------ the fixes
// lco_3 motion 2: the root translation's keys strictly between the keys at frames f0 and f1 onto their line.
static bool even_root_keys(uint8_t *d, size_t n, int motion, int f0, int f1) {
    if (n < 8 || memcmp(d, "LMT", 4) || (d[4] | d[5] << 8) != 67) return false;
    int count = d[6] | d[7] << 8;
    if (motion >= count || 8 + 4u * (unsigned)count > n) return false;
    uint32_t o = rd32(d + 8 + 4 * motion);
    if (!o || o + 16 > n) return false;
    uint32_t toff = rd32(d + o), ntr = rd32(d + o + 4);
    for (uint32_t t = 0; t < ntr; t++) {
        uint32_t e = toff + t * LMT_TRACK;
        if (e + LMT_TRACK > n) return false;
        uint8_t codec = d[e], usage = d[e + 1], bone = d[e + 3];
        if (bone != 255 || (usage != 1 && usage != 4)) continue;
        if (codec != 4) return false;
        uint32_t size = rd32(d + e + 8), buf = rd32(d + e + 12), bounds = rd32(d + e + 32);
        if (buf + size > n || bounds + 32 > n) return false;
        float mult[3], add[3];
        for (int a = 0; a < 3; a++) memcpy(&mult[a], d + bounds + 4 * a, 4), memcpy(&add[a], d + bounds + 16 + 4 * a, 4);
        int nk = (int)(size / 8), k0 = -1, k1 = -1, frame = 0;
        int frames[256];
        if (nk > 256) return false;
        for (int k = 0; k < nk; k++) {
            frames[k] = frame;
            if (frame == f0) k0 = k;
            if (frame == f1) k1 = k;
            frame += d[buf + 8 * k + 6] | d[buf + 8 * k + 7] << 8;
        }
        if (k0 < 0 || k1 <= k0) return false;
        for (int k = k0 + 1; k < k1; k++) {
            double s = (double)(frames[k] - f0) / (f1 - f0);
            for (int a = 0; a < 3; a++) {
                if (mult[a] == 0.0f) continue;
                const uint8_t *q0 = d + buf + 8 * k0 + 2 * a, *q1 = d + buf + 8 * k1 + 2 * a;
                double v0 = add[a] + mult[a] * (q0[0] | q0[1] << 8) / 65535.0;
                double v1 = add[a] + mult[a] * (q1[0] | q1[1] << 8) / 65535.0;
                double q = ((v0 + (v1 - v0) * s) - add[a]) / mult[a] * 65535.0;
                long r = lrint(q);  // (round half to even, as the tool that made the tested data)
                if (r < 0) r = 0;
                if (r > 65535) r = 65535;
                d[buf + 8 * k + 2 * a] = (uint8_t)r, d[buf + 8 * k + 2 * a + 1] = (uint8_t)(r >> 8);
            }
        }
        return true;
    }
    return false;
}
static bool fix_village_walk(uint8_t *d, size_t n) { return even_root_keys(d, n, 2, 96, 110); }

typedef struct {
    const char *what;         // for the log
    const char *arc;          // RomFS path of the archive
    const char *entry;        // its entry (no extension)
    uint32_t type;            // the entry's resource type
    uint32_t size;            // the data the fix was made for: its size and hash
    uint64_t hash, fixed;     // and the hash of the fix's result (the data that was tested)
    bool (*apply)(uint8_t *d, size_t n);
    int (*on)(void);          // the setting
} Fix;

static int walk_on(void) { return g_config.fix_walk_cycle; }  // (MHGU_FIX_WALK overrides it: config.c)

static const Fix g_fixes[] = {
    {"the village walk's root motion (lco_3 motion 2, keys 103-109)", "nativeNX/arc/player/lobby/com.arc",
     "player\\mot\\co\\lco_3", 0x76820D81u, 889772u, 0xd9361f2bd8e90965ull, 0x939406efa1b6d666ull, fix_village_walk,
     walk_on},
};
#define NFIXES (int)(sizeof g_fixes / sizeof g_fixes[0])

// ------------------------------------------------------------------ archives
static uint8_t *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = n > 0 ? malloc((size_t)n) : NULL;
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) free(b), b = NULL;
    fclose(f);
    if (b) *len = (size_t)n;
    return b;
}

// The entry's data, decompressed (malloc'd), its archive's version and the entry's flags; NULL if it isn't there.
static uint8_t *arc_entry(const char *path, const char *name, uint32_t type, size_t *len, uint16_t *version, uint32_t *flags) {
    size_t n;
    uint8_t *a = read_file(path, &n), *out = NULL;
    if (!a) return NULL;
    if (n >= ARC_HEAD && !memcmp(a, "ARC", 4)) {
        int count = a[6] | a[7] << 8;
        *version = (uint16_t)(a[4] | a[5] << 8);
        for (int i = 0; i < count && ARC_HEAD + (size_t)(i + 1) * ARC_ENTRY <= n; i++) {
            const uint8_t *e = a + ARC_HEAD + (size_t)i * ARC_ENTRY;
            if (strncmp((const char *)e, name, 64) || rd32(e + 64) != type) continue;
            uint32_t csize = rd32(e + 68), sf = rd32(e + 72), off = rd32(e + 76), size = sf & SIZE_MASK;
            if ((size_t)off + csize > n || !(out = malloc(size ? size : 1))) break;
            uLongf got = size;
            if (csize == size) memcpy(out, a + off, size);
            else if (uncompress(out, &got, a + off, csize) != Z_OK || got != size) { free(out); out = NULL; break; }
            *len = size, *flags = sf & ~SIZE_MASK;
            break;
        }
    }
    free(a);
    return out;
}

static bool make_dirs(const char *path) {  // the folders of a file's path
    char p[1100];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++) {
        if (*s != '/') continue;
        *s = 0;
        mkdir(p, 0755);
        *s = '/';
    }
    return true;
}

// A partial archive holding one entry (arcmerge.h: it goes over the game's, the rest of which stays)
static bool write_partial_arc(const char *path, uint16_t version, const char *name, uint32_t type, uint32_t flags,
                              const uint8_t *data, size_t len) {
    uLongf clen = compressBound(len);
    uint8_t *c = malloc(clen);
    if (!c || compress2(c, &clen, data, len, 9) != Z_OK) { free(c); return false; }
    uint8_t head[ARC_HEAD + ARC_ENTRY] = {'A', 'R', 'C', 0};
    head[4] = (uint8_t)version, head[5] = (uint8_t)(version >> 8), head[6] = 1;
    strncpy((char *)head + ARC_HEAD, name, 63);
    wr32(head + ARC_HEAD + 64, type);
    wr32(head + ARC_HEAD + 68, (uint32_t)clen);
    wr32(head + ARC_HEAD + 72, ((uint32_t)len & SIZE_MASK) | flags);
    wr32(head + ARC_HEAD + 76, sizeof head);
    make_dirs(path);
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    bool ok = f && fwrite(head, 1, sizeof head, f) == sizeof head && fwrite(c, 1, clen, f) == clen;
    if (f) ok = !fclose(f) && ok;
    free(c);
    remove(path);  // (Windows' rename won't replace a file)
    if (!ok || rename(tmp, path)) { remove(tmp); return false; }
    return true;
}

// ------------------------------------------------------------------ the layer
const char *datafix_layer(const char *romfs_dir) {
    // What this start wants: the fixes on, and their sources as they are now
    char want[2048];
    int w = snprintf(want, sizeof want, "datafix %d\n", DF_VERSION), any = 0;
    for (int i = 0; i < NFIXES; i++) {
        char src[1100];
        struct stat st;
        snprintf(src, sizeof src, "%s/%s", romfs_dir, g_fixes[i].arc);
        bool on = g_fixes[i].on() != 0;
        any |= on;
        w += snprintf(want + w, sizeof want - (size_t)w, "%d %s %lld %lld\n", on, g_fixes[i].arc,
                      on && !stat(src, &st) ? (long long)st.st_size : -1LL, on && !stat(src, &st) ? (long long)st.st_mtime : -1LL);
    }
    if (!any) return NULL;
    char stamp_path[] = DF_DIR "/stamp.txt", have[2048] = "";
    size_t hn;
    uint8_t *h = read_file(stamp_path, &hn);
    if (h) snprintf(have, sizeof have, "%.*s", (int)hn, (const char *)h), free(h);
    int made = 0;
    if (!strcmp(have, want)) {
        for (int i = 0; i < NFIXES; i++) {
            char out[1100];
            struct stat st;
            snprintf(out, sizeof out, "%s/%s", DF_ROMFS, g_fixes[i].arc);
            if (g_fixes[i].on() && !stat(out, &st)) made++;
        }
        if (made) {
            LOG("[datafix] %d fix(es) from an earlier start (%s)\n", made, DF_ROMFS);
            return DF_ROMFS;
        }
    }
    made = 0;
    // Make them again
    for (int i = 0; i < NFIXES; i++) {
        const Fix *fx = &g_fixes[i];
        char src[1100], out[1100];
        snprintf(src, sizeof src, "%s/%s", romfs_dir, fx->arc);
        snprintf(out, sizeof out, "%s/%s", DF_ROMFS, fx->arc);
        remove(out);
        if (!fx->on()) continue;
        size_t len = 0;
        uint16_t version = 0;
        uint32_t flags = 0;
        uint8_t *d = arc_entry(src, fx->entry, fx->type, &len, &version, &flags);
        if (!d) { LOG("[datafix] %s: %s has no %s, left out\n", fx->what, fx->arc, fx->entry); continue; }
        if (len != fx->size || fnv1a(d, len) != fx->hash) {
            LOG("[datafix] %s: not the data this fix was made for (%zu bytes, hash %016llx), left as it is\n", fx->what,
                len, (unsigned long long)fnv1a(d, len));
        } else if (!fx->apply(d, len) || fnv1a(d, len) != fx->fixed) {
            LOG("[datafix] %s: the fix didn't give the tested data, left out\n", fx->what);
        } else if (!write_partial_arc(out, version, fx->entry, fx->type, flags, d, len)) {
            LOG("[datafix] %s: could not write %s\n", fx->what, out);
        } else {
            LOG("[datafix] %s: fixed (%s)\n", fx->what, out);
            made++;
        }
        free(d);
    }
    make_dirs(stamp_path);
    FILE *f = fopen(stamp_path, "wb");
    if (f) fputs(want, f), fclose(f);
    return made ? DF_ROMFS : NULL;
}
