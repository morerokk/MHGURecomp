// Archives that fail to load are logged, and a hunter's armour whose model isn't there gets loaded again (#573).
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
// Here: every archive whose load fails, or that has a file which failed, is named in the log; and an armour part whose
// model isn't found is logged with what is known of it, then asked for again (0x4899fc, what changing equipment calls:
// it lets the old request go and starts the part over), up to RETRIES times. Plenty of armour has no helmet, waist or
// other part, and then there's no such archive (all 5320 of the game's hold their model): those are left alone. Only
// the chest is asked for without one, as a hunter can't do without it.
// Palicos go through the same code (0 the body, then eyes, tail, ears and helmet, of arc/otomo/mod): "hunter" is either.
#include "../hle.h"
#include "../romfs.h"

#define FN_ARC_LOAD   0xd39f58u  // rArchive::load(this, stream): 1 loaded
#define FN_PART_MODEL 0x488d10u  // (hunter, part number, part): the part's models looked up
#define FN_PART_SET   0x4899fcu  // (hunter, part number, armour model number): 1 asked for
#define ARC_FILES     0x64u      // cResource *[count]
#define ARC_COUNT     0x68u
#define RES_PATH      0x8u       // char[64]
#define RES_FLAGS     0x50u      // 1 loaded, 0x10 failed, 0x40 given up (nobody wants it any more)
#define PART_STATE    0x1378u
#define PART_NUMBER   0x137cu    // -1: none
#define PART_MODEL    0x1384u
#define PL_REQUESTS   0x2644u    // rArchive *[35], [0x10 + part] the armour's
#define ARMOUR_PARTS 7u
#define RETRIES 3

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

static void arc_load(Cpu *c) {
    uint32_t arc = c->r[0];
    fnhook_call_original(c, FN_ARC_LOAD);
    static int told;  // (the loader's thread only)
    if (told >= 100) return;
    char name[65], file[65];
    uint32_t flags = LD32(arc + RES_FLAGS), files = LD32(arc + ARC_FILES), n = LD32(arc + ARC_COUNT);
    if (flags & 0x40) return;
    if (!(c->r[0] & 1)) {
        told++;
        LOG("[load] %s.arc failed to load (flags %x, %u files)\n", res_path(arc, name), flags, n);
    }
    for (uint32_t i = 0; files && i < n && i < 0x10000 && told < 100; i++) {
        uint32_t r = LD32(files + 4 * i);
        if (!r || !(LD32(r + RES_FLAGS) & 0x10)) continue;
        told++;
        LOG("[load] %s.arc: its %s failed to load (flags %x)\n", res_path(arc, name), res_path(r, file), LD32(r + RES_FLAGS));
    }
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
    static struct { uint32_t pl, no, number; int tries; } seen[32];  // (parts being loaded again)
    static unsigned next;
    uint32_t number = LD32(part + PART_NUMBER), arc = LD32(pl + PL_REQUESTS + 4 * (0x10 + no));
    int k = 0;
    while (k < 32 && !(seen[k].pl == pl && seen[k].no == no)) k++;
    if (k < 32 && seen[k].number != number) seen[k].pl = 0, k = 32;  // (other equipment since)
    if (number == 0xffffffffu) return;
    char name[65] = "-", file[65];
    if (LD32(part + PART_MODEL)) {
        if (k < 32) {
            LOG("[load] hunter %08x: part %u is there now (%s)\n", pl, no, arc ? res_path(arc, name) : "-");
            seen[k].pl = 0;
        }
        return;
    }
    if (no != 0 && (!arc || !in_romfs(arc))) return;  // (this armour has no such part)
    if (k == 32) k = (int)(next++ % 32), seen[k].pl = pl, seen[k].no = no, seen[k].number = number, seen[k].tries = 0;
    bool again = seen[k].tries++ < RETRIES;
    LOG("[load] hunter %08x: no model for part %u%s, armour %d: archive %s flags %x, %s\n", pl, no,
        no == 0 ? " (chest)" : "", (int)number, arc ? res_path(arc, name) : "never asked for",
        arc ? LD32(arc + RES_FLAGS) : 0, again ? "loading it again" : "given up");
    if (arc && LD32(arc + ARC_FILES))
        for (uint32_t i = 0, n = LD32(arc + ARC_COUNT); i < n && i < 16; i++) {
            uint32_t r = LD32(LD32(arc + ARC_FILES) + 4 * i);
            if (r) LOG("[load]   %u: %s flags %x\n", i, res_path(r, file), LD32(r + RES_FLAGS));
            else LOG("[load]   %u: not made\n", i);
        }
    if (!again) {  // (the part isn't looked up any more until something is equipped or a quest starts: then from 0)
        seen[k].pl = 0;
        return;
    }
    ST32(part + PART_STATE, 1);  // (as before it was asked for: FN_PART_SET refuses a part on its way)
    c->r[0] = pl, c->r[1] = no, c->r[2] = number;
    guest_call(c, FN_PART_SET);
}

void partmodel_init(void) {
    fnhook_set(FN_ARC_LOAD, hle_register("partmodel:arc_load", arc_load));
    fnhook_set(FN_PART_MODEL, hle_register("partmodel:part_model", part_model));
}
