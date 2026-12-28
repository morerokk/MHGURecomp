// Files that fail to load are loaded again, and so is a hunter's armour whose model isn't there (#573).
//
// The game loads its files (the archives of maps, monsters, weapons, armour... and the loose ones) on one thread, 0xdc74e0:
// it opens the file, has the resource read itself from it (vtable +0x2c), closes it (0xa38168) and marks the resource as
// loaded or as failed. A failed one is never tried again and nothing is said, and what needed it does without: a black
// map, a weapon without its texture. The issue has a hunter without legs in an area without its map.
//
// Here: when the loader closes a file it couldn't load, the resource is emptied (vtable +0x3c, what an archive does itself
// when it's no longer wanted) and loaded again from the file opened anew, as the loader does it, up to RETRIES times with
// a short wait before each. A file that isn't there was never open, and one nobody wants any more isn't tried again. After
// GIVE_UP files that never loaded there are no more retries: the waits (0.35 s a file) can't add up to a game that seems
// to hang when a whole disk or mod is unreadable.
//
// Then the armour:
//
// A hunter is put together from parts (the hunter's +0x2384[0..8]: 0 the chest, then the other armour and the head's,
// 7 and 8 the weapon), each a model from an archive of its own (player\mod\m\pl001\m_leg001 of
// arc/player/com/m/001/leg.arc). The parts' state machine 0x488954 waits until the part's archive is done, then 0x488d10
// looks the model up by its file id and keeps it at part +0x1384. "Done" is loaded OR failed (0x353078), and a lookup
// that finds nothing means "nothing equipped here" (state 6). So one archive that didn't load leaves a hunter without
// legs or hands, with nothing said anywhere and no way out but a restart. The chest is the worst of them: its model is
// also the hunter's skeleton (+0x494), so no body is drawn, the weapon lies on the ground where the hunter stands, and
// they can't move. Reported with an HD texture mod and MHGU Definitive Edition; what failed there isn't known (all it
// leaves is the empty lookup), but any failure of that one load ends the same way, without mods too.
//
// So an armour part whose model isn't found is logged with what is known of it, then asked for again (0x4899fc, what changing equipment calls:
// it lets the old request go and starts the part over), up to RETRIES times. Plenty of armour has no helmet, waist or
// other part, and then there's no such archive (all 5320 of the game's hold their model): those are left alone. Only
// the chest is asked for without one, as a hunter can't do without it.
// Palicos go through the same code (0 the body, then eyes, tail, ears and helmet, of arc/otomo/mod): "hunter" is either.
#include "../hle.h"
#include "../romfs.h"
#include "restable.h"

#define FN_ARC_LOAD   0xd39f58u  // rArchive::load(this, stream): 1 loaded
#define FN_FILE_OPEN  0xa2a440u  // file(this, path, mode)
#define FN_FILE_DTOR  0xa2a4c8u
#define FN_STREAM     0xa38008u  // stream(this, file)
#define FN_IS_OPEN    0xa3805cu  // (stream)
#define FN_SIZE       0xa3824cu  // (stream)
#define FN_CLOSE      0xa38168u  // (stream)
#define LOADER_CLOSED 0xdc7870u  // where the loader's call of it returns to. Its frame there (r11 the resource):
#define LOADER_OK     0x30u      // 1 loaded
#define LOADER_FILE   0x54u
#define LOADER_PATH   0x48cu
#define FN_PART_MODEL 0x488d10u  // (hunter, part number, part): the part's models looked up
#define FN_PART_SET   0x4899fcu  // (hunter, part number, armour model number): 1 asked for
#define ARC_FILES     0x64u      // cResource *[count]
#define ARC_COUNT     0x68u
#define RES_PATH      0x8u       // char[64]
#define RES_SIZE      0x54u
#define RES_FLAGS     0x50u      // 1 loaded, 0x10 failed, 0x40 given up (nobody wants it any more)
#define PART_STATE    0x1378u
#define PART_NUMBER   0x137cu    // -1: none
#define PART_MODEL    0x1384u
#define PL_REQUESTS   0x2644u    // rArchive *[35], [0x10 + part] the armour's
#define ARMOUR_PARTS 7u
#define RETRIES 3
#define GIVE_UP 20
#define SEEN 64  // (parts loaded again at once)
#define QUIET_NS 5000000000ull  // (a part given up is left alone until nobody has looked it up for this long)

static const char *res_path(uint32_t res, char out[65]) {
    int n = 0;
    for (; n < 64; n++) {
        uint8_t ch = LD8(res + RES_PATH + (uint32_t)n);
        if (!ch) break;
        out[n] = ch >= 0x20 && ch < 0x7f ? (char)ch : '?';
    }
    out[n] = 0;
    return out;
}

static uint32_t call(Cpu *c, uint32_t fn, uint32_t a, uint32_t b, uint32_t d) {
    c->r[0] = a, c->r[1] = b, c->r[2] = d;
    guest_call(c, fn);
    return c->r[0];
}

// (the loader's thread only)
static void load_again(Cpu *c, uint32_t stream, uint32_t res) {
    static int given_up;
    uint32_t sp = c->r[13], file = sp + LOADER_FILE, path = sp + LOADER_PATH;
    char name[160];
    int n = 0;
    for (; n < (int)sizeof name - 1; n++) {
        uint8_t ch = LD8(path + (uint32_t)n);
        if (!ch) break;
        name[n] = ch >= 0x20 && ch < 0x7f ? (char)ch : '?';
    }
    name[n] = 0;
    if (given_up >= GIVE_UP) {
        if (given_up++ < 100) LOG("[load] %s failed to load\n", name);
        return;
    }
    for (int i = 0; i < RETRIES; i++) {
        LOG("[load] %s failed to load (%u bytes): trying again\n", name, LD32(res + RES_SIZE));
        plat_sleep_until_ns(plat_now_ns() + (50000000ull << i));  // (50, 100, 200 ms)
        if (LD32(res + RES_FLAGS) & 0x40) return;
        uint32_t vt = LD32(res);
        call(c, LD32(vt + 0x3c), res, 0, 0);
        call(c, FN_CLOSE, stream, 0, 0);
        call(c, FN_FILE_DTOR, file, 0, 0);
        call(c, FN_FILE_OPEN, file, path, 0x12);
        call(c, FN_STREAM, stream, file, 0);
        if (call(c, FN_IS_OPEN, stream, 0, 0) != 1) continue;
        uint32_t size = call(c, FN_SIZE, stream, 0, 0);
        ST32(res + RES_SIZE, size);
        if (size && call(c, LD32(vt + 0x2c), res, stream, 0) == 1 && call(c, LD32(vt + 0x28), res, 0, 0)) {
            ST32(sp + LOADER_OK, 1);
            LOG("[load] %s: loaded at try %d\n", name, i + 2);
            return;
        }
        if (LD32(res + RES_FLAGS) & 0x40) return;
    }
    given_up++;
    LOG("[load] %s: given up%s\n", name, given_up == GIVE_UP ? " (so many that no other is tried again)" : "");
}

static void stream_close(Cpu *c) {
    uint32_t stream = c->r[0], res = c->r[11];
    if (c->r[14] == LOADER_CLOSED) {
        uint32_t lr = c->r[14];
        restable_watch();
        if (LD32(c->r[13] + LOADER_OK) != 1) {
            if (!(LD32(res + RES_FLAGS) & 0x40) && call(c, FN_IS_OPEN, stream, 0, 0) == 1 && LD32(res + RES_SIZE))
                load_again(c, stream, res);
        } else if (LD32(LD32(res) + 0x2c) == FN_ARC_LOAD) {
            static int told;  // (an archive that loaded, but not all that's in it)
            char name[65], in[65];
            uint32_t files = LD32(res + ARC_FILES), n = LD32(res + ARC_COUNT);
            for (uint32_t i = 0; files && i < n && i < 0x10000 && told < 100; i++) {
                uint32_t r = LD32(files + 4 * i);
                if (!r || !(LD32(r + RES_FLAGS) & 0x10)) continue;
                told++;
                LOG("[load] %s.arc: its %s failed to load (flags %x)\n", res_path(res, name), res_path(r, in),
                    LD32(r + RES_FLAGS));
            }
        }
        c->r[0] = stream, c->r[14] = lr;
    }
    fnhook_call_original(c, FN_CLOSE);
}

static bool in_romfs(uint32_t arc) {
    char name[65], path[96];
    snprintf(path, sizeof path, "nativeNX/%s.arc", res_path(arc, name));
    for (char *p = path; *p; p++)
        if (*p == '\\') *p = '/';
    return romfs_host_path(path) != NULL;
}

static void part_model(Cpu *c) {
    uint32_t pl = c->r[0], no = c->r[1], part = c->r[2];
    fnhook_call_original(c, FN_PART_MODEL);
    if (no >= ARMOUR_PARTS) return;
    static struct { uint32_t pl, no, number; int tries; uint64_t at; } seen[SEEN];  // (parts being loaded again)
    uint32_t number = LD32(part + PART_NUMBER), arc = LD32(pl + PL_REQUESTS + 4 * (0x10 + no));
    int k = 0;
    while (k < SEEN && !(seen[k].pl == pl && seen[k].no == no)) k++;
    if (k < SEEN && seen[k].number != number) seen[k].pl = 0, k = SEEN;  // (other equipment since)
    if (k < SEEN && seen[k].tries > RETRIES && plat_now_ns() - seen[k].at > QUIET_NS) seen[k].pl = 0, k = SEEN;
    if (number == 0xffffffffu) return;
    char name[65] = "-", file[65];
    if (LD32(part + PART_MODEL)) {
        if (k < SEEN) {
            LOG("[load] hunter %08x: part %u is there now (%s)\n", pl, no, arc ? res_path(arc, name) : "-");
            seen[k].pl = 0;
        }
        return;
    }
    if (no != 0 && (!arc || !in_romfs(arc))) return;  // (this armour has no such part)
    uint64_t now = plat_now_ns();
    if (k == SEEN) {  // (a slot free, or of a hunter who left while loading. None: not loaded again, as taking one in
                      // use would lose its count, and with enough parts failing at once they'd go on for ever)
        for (k = 0; k < SEEN && seen[k].pl && now - seen[k].at < 60000000000ull; k++) {}
        if (k < SEEN) seen[k].pl = pl, seen[k].no = no, seen[k].number = number, seen[k].tries = 0;
    }
    if (k < SEEN) seen[k].at = now;
    // (Given up: something asks for the part again and again, up to 60 times in a log with many mods. Three more loads
    // for each of those kept the loader busy for 14 s, with the quest list waiting behind them.)
    if (k < SEEN && seen[k].tries > RETRIES) return;
    bool again = k < SEEN && seen[k].tries++ < RETRIES;
    LOG("[load] hunter %08x: no model for part %u%s, armour %d: archive %s flags %x, %s\n", pl, no,
        no == 0 ? " (chest)" : "", (int)number, arc ? res_path(arc, name) : "never asked for",
        arc ? LD32(arc + RES_FLAGS) : 0, again ? "loading it again" : "given up");
    if (arc && LD32(arc + ARC_FILES))
        for (uint32_t i = 0, n = LD32(arc + ARC_COUNT); i < n && i < 16; i++) {
            uint32_t r = LD32(LD32(arc + ARC_FILES) + 4 * i);
            if (r) LOG("[load]   %u: %s flags %x\n", i, res_path(r, file), LD32(r + RES_FLAGS));
            else LOG("[load]   %u: not made\n", i);
        }
    static uint64_t told;
    if (!told || now - told > 60000000000ull) told = now, restable_report("a model wasn't found");
    if (!again) return;
    ST32(part + PART_STATE, 1);  // (as before it was asked for: FN_PART_SET refuses a part on its way)
    c->r[0] = pl, c->r[1] = no, c->r[2] = number;
    guest_call(c, FN_PART_SET);
}

void partmodel_init(void) {
    fnhook_set(FN_CLOSE, hle_register("partmodel:stream_close", stream_close));
    fnhook_set(FN_PART_MODEL, hle_register("partmodel:part_model", part_model));
}
