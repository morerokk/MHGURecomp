// More room for loaded files than the game has (#573).
//
// The game's resource manager (0x2326a64) finds a loaded file by its path and type in a table inside the manager, +0x4034:
// 3072 buckets of 5. A file goes into the first free slot of up to 33 buckets, and where all of them are taken it isn't
// put in at all, without a word: the file loads, but nothing ever finds it. A hunter or Palico then has no body and can't
// move, areas miss parts, and more of the same. The game itself stays far below its 15360 (a Hub's quests take 8 each,
// up to 864 quests), but Definitive Edition loads 1106 quests in the Hub, 8848 files, next to the 2400 of any town:
// whatever else a set of mods loads, or never lets go, has what is left.
//
// So the table is 12288 buckets of 5 (61440 files), behind the manager's own data: the manager is made larger for it
// (0x2c458 bytes, now 0x69000), and the code that uses the table, all of it in 0xdc6b44 - 0xdcbbf0, has the new offset
// and size (restable.inc). The old table's place in the manager stays empty.
//
// What fills it is still worth knowing, so the log names the kinds of files when there are more than the game has room
// for, and when a hunter's armour isn't found (partmodel.c).
#include <string.h>

#include "../hle.h"
#include "../mods.h"
#include "restable.h"

#define G_RESOURCES 0x2326a64u  // sResource *
#define TABLE       0x2d000u    // cResource *[SLOTS] (the game's: +0x4034, 15360)
#define SLOTS       61440u
#define GAME_SLOTS  15360u
#define RES_PATH    0x8u        // char[64]
#define STEP        5000u       // a report each time this many more are loaded than at the last one

typedef struct { uint32_t at, was, is; } Word;
static const Word words[] = {
#define R(at, was, is) {at, was, is},
#include "restable.inc"
#undef R
};

void restable_init(void) {
    for (size_t i = 0; i < sizeof words / sizeof *words; i++)
        if (LD32(words[i].at) != words[i].was) {
            LOG("[load] the table of loaded files: %08x at %x, not the game's %08x\n", LD32(words[i].at), words[i].at,
                words[i].was);
            return;
        }
    for (size_t i = 0; i < sizeof words / sizeof *words; i++) ST32(words[i].at, words[i].is);
}

static uint32_t used(uint32_t mgr) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < SLOTS; i++) n += LD32(mgr + TABLE + 4 * i) != 0;
    return n;
}

// The kind of a file: its path's first three parts with # for each number (eng\quest\questData_#).
static void kind_of(uint32_t res, char out[65]) {
    int n = 0, parts = 0;
    for (uint32_t i = 0; i < 64; i++) {
        uint8_t ch = LD8(res + RES_PATH + i);
        if (!ch || (ch == '\\' && ++parts == 3)) break;
        if (ch >= '0' && ch <= '9') {
            if (n && out[n - 1] == '#') continue;
            ch = '#';
        }
        out[n++] = ch >= 0x20 && ch < 0x7f ? (char)ch : '?';
    }
    out[n] = 0;
}

void restable_report(const char *why) {
    static struct { char kind[65]; uint32_t n; } kinds[1024];
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    uint32_t mgr = LD32(G_RESOURCES), nk = 0;
    if (!mgr) return;
    pthread_mutex_lock(&lock);
    // (the game's lock isn't taken: a file let go of meanwhile leaves a wrong name in the log at worst)
    for (uint32_t i = 0; i < SLOTS; i++) {
        uint32_t res = LD32(mgr + TABLE + 4 * i), k = 0;
        if (!res) continue;
        char kind[65];
        kind_of(res, kind);
        while (k < nk && strcmp(kinds[k].kind, kind)) k++;
        if (k == nk) {
            if (nk == sizeof kinds / sizeof *kinds) continue;
            strcpy(kinds[nk].kind, kind), kinds[nk++].n = 0;
        }
        kinds[k].n++;
    }
    LOG("[load] %s: %u files loaded (room for %u, the game's own table has %u). Most of them:\n", why, used(mgr), SLOTS,
        GAME_SLOTS);
    for (int t = 0; t < 24; t++) {
        uint32_t most = 0;
        for (uint32_t k = 1; k < nk; k++)
            if (kinds[k].n > kinds[most].n) most = k;
        if (!nk || kinds[most].n < 20) break;
        LOG("[load]   %u: %s\n", kinds[most].n, kinds[most].kind);
        kinds[most].n = 0;
    }
    pthread_mutex_unlock(&lock);
}

// After each file the loader's thread is done with.
void restable_watch(void) {
    static uint32_t files, next = GAME_SLOTS;
    if (++files % 512) return;  // (counting takes some 30 us)
    uint32_t mgr = LD32(G_RESOURCES), n = mgr ? used(mgr) : 0;
    if (n <= next) return;
    next = n + STEP;
    restable_report("more files than the game has room for");
}
