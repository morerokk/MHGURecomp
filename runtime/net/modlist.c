// Mod lists (modlist.h): this game's mods and cheat codes as the bytes other games get, and reading another game's.
// Sending and keeping them: runtime/net/ldn.c ("mod lists").
#include "modlist.h"

#include <stdlib.h>
#include <string.h>

#include "../cheats.h"
#include "../mods.h"
#include "../platform.h"

#define MODS_ASKED 256     // (mods.c keeps at most 256)
#define CHEATS_ASKED 2048  // (a list of MODLIST_MAX bytes holds fewer: 3 bytes a cheat at least)

static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

// A name's length in the list: at most 255 bytes, cut at a whole UTF-8 character
static size_t name_len(const char *s) {
    size_t n = strlen(s);
    if (n <= 255) return n;
    n = 255;
    while (n && ((unsigned char)s[n] & 0xC0) == 0x80) n--;  // (s[n]: the first byte left out)
    return n;
}

uint32_t modlist_build(uint8_t *out, uint32_t max) {
    if (max < MODLIST_HEADER) return 0;
    const char *folders[MODS_ASKED];
    int mrun = mods_loaded(folders, MODS_ASKED), nm = mrun < MODS_ASKED ? mrun : MODS_ASKED;
    char (*mods)[512] = malloc(sizeof *mods * MODS_ASKED);  // (folder names as UTF-8: Windows gives them in its code
    // page; 127 bytes of it fit in 512 as UTF-8, so name_len, not this, cuts them)
    char (*cheats)[96] = malloc(sizeof *cheats * CHEATS_ASKED);
    bool *master = malloc(sizeof *master * CHEATS_ASKED);
    if (!mods) nm = 0;
    for (int i = 0; i < nm; i++) plat_utf8_path(folders[i], mods[i], sizeof mods[i]);
    int crun = cheats && master ? cheats_running(cheats, master, CHEATS_ASKED) : 0, nc = crun < CHEATS_ASKED ? crun : CHEATS_ASKED;
    // When it all doesn't fit, the cheats get up to half the room first (a long mod list mustn't crowd them out), the
    // mods what's left, then the cheats any room the mods left.
    uint32_t room = max - MODLIST_HEADER, need_m = 0, need_c = 0;
    for (int i = 0; i < nm; i++) need_m += 1 + (uint32_t)name_len(mods[i]);
    for (int i = 0; i < nc; i++) need_c += 2 + (uint32_t)name_len(cheats[i]);
    uint32_t for_mods = need_m + need_c <= room ? room : room - (need_c < room / 2 ? need_c : room / 2);
    uint32_t at = MODLIST_HEADER, end_m = MODLIST_HEADER + for_mods;
    int lm = 0, lc = 0;
    for (; lm < nm; lm++) {
        size_t l = name_len(mods[lm]);
        if (at + 1 + l > end_m) break;
        out[at] = (uint8_t)l;
        memcpy(out + at + 1, mods[lm], l);
        at += 1 + (uint32_t)l;
    }
    for (; lc < nc; lc++) {
        size_t l = name_len(cheats[lc]);
        if (at + 2 + l > max) break;
        out[at] = master[lc] ? MODLIST_MASTER : 0;
        out[at + 1] = (uint8_t)l;
        memcpy(out + at + 2, cheats[lc], l);
        at += 2 + (uint32_t)l;
    }
    free(mods);
    free(cheats);
    free(master);
    out[0] = MODLIST_FORMAT, out[1] = 0;
    wr16(out + 2, (uint16_t)lm);
    wr16(out + 4, (uint16_t)(mrun > 0xFFFF ? 0xFFFF : mrun));
    wr16(out + 6, (uint16_t)lc);
    wr16(out + 8, (uint16_t)(crun > 0xFFFF ? 0xFFFF : crun));
    return at;
}

// A name from another game: control characters left out, bytes that aren't UTF-8 as '?'
static void clean(char *dst, const uint8_t *s, size_t n) {
    size_t k = 0;
    for (size_t i = 0; i < n;) {
        uint8_t c = s[i];
        size_t len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 && c >= 0xC2 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 && c <= 0xF4 ? 4 : 0;
        bool ok = len && i + len <= n;
        for (size_t j = 1; ok && j < len; j++) ok = (s[i + j] & 0xC0) == 0x80;
        if (ok && len == 3) {  // (no overlong forms, no surrogates)
            uint32_t u = (uint32_t)(c & 0x0F) << 12 | (uint32_t)(s[i + 1] & 0x3F) << 6 | (s[i + 2] & 0x3F);
            ok = u >= 0x800 && (u < 0xD800 || u > 0xDFFF);
        } else if (ok && len == 4) {
            uint32_t u = (uint32_t)(c & 0x07) << 18 | (uint32_t)(s[i + 1] & 0x3F) << 12;
            ok = u >= 0x10000 && u <= 0x10FFFF;
        }
        if (!ok) {
            dst[k++] = '?', i++;
            continue;
        }
        if (len == 1 && (c < 0x20 || c == 0x7F)) { i++; continue; }
        memcpy(dst + k, s + i, len);
        k += len, i += len;
    }
    dst[k] = 0;
}

int modlist_parse(const uint8_t *b, uint32_t n, ModListItem *out, int max, ModListCounts *counts) {
    if (!b || n < MODLIST_HEADER || b[0] != MODLIST_FORMAT) return -1;
    int nm = rd16(b + 2), nc = rd16(b + 6);
    uint32_t at = MODLIST_HEADER;
    int k = 0;
    for (int i = 0; i < nm + nc; i++) {
        bool cheat = i >= nm;
        uint32_t head = cheat ? 2 : 1;
        if (at + head > n || at + head + b[at + head - 1] > n) return -1;
        uint32_t len = b[at + head - 1];
        if (k < max) {
            out[k].cheat = cheat;
            out[k].master = cheat && (b[at] & MODLIST_MASTER);
            clean(out[k].name, b + at + head, len);
            k++;
        }
        at += head + len;
    }
    if (counts) {
        int rm = rd16(b + 4), rc = rd16(b + 8);
        counts->mods = nm, counts->mods_running = rm > nm ? rm : nm;
        counts->cheats = nc, counts->cheats_running = rc > nc ? rc : nc;
    }
    return k;
}
