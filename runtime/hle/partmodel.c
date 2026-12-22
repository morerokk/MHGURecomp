// Archives that fail to load are logged, and a hunter whose body model isn't there gets it loaded again (#573).
//
// A hunter's skeleton is the equipped chest armour's model (player\mod\m\pl001\m_body001 of arc/player/com/m/001/body.arc):
// the parts' state machine 0x488954 waits until the part's archive is done, then 0x488d10 looks the model up by its file
// id and keeps it at part +0x1384 (part: the hunter's +0x2384[0..8], 0 the chest). "Done" is loaded OR failed
// (0x353078), and a lookup that finds nothing means "nothing equipped here" (state 6), chest included. So one archive
// that didn't load leaves a hunter without joints (+0x494): no body is drawn, the weapon lies on the ground where the
// hunter stands, and they can't move, with nothing said anywhere and no way out but a restart. Reported with an HD
// texture mod and MHGU Definitive Edition; what failed there isn't known (all it leaves is the empty lookup), but any
// failure of that one load ends the same way, without mods too.
//
// Here: every archive whose load fails, or that has a file which failed, is named in the log; and a chest whose model
// isn't found is logged with what is known of it, then asked for again (0x4899fc, what changing equipment calls: it lets
// the old request go and starts the part over), up to RETRIES times.
#include "../hle.h"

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
#define PL_DATA       0x13c4u    // (+0x4d8: 1 female)
#define PL_REQUESTS   0x2644u    // rArchive *[35], [0x10 + part] the armour's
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

static void part_model(Cpu *c) {
    uint32_t pl = c->r[0], no = c->r[1], part = c->r[2];
    fnhook_call_original(c, FN_PART_MODEL);
    if (no != 0) return;
    static struct { uint32_t pl; int tries; } seen[8];  // (hunters whose chest wasn't found)
    static int next;
    int k = 0;
    while (k < 8 && seen[k].pl != pl) k++;
    uint32_t number = LD32(part + PART_NUMBER);
    if (number == 0xffffffffu || LD32(part + PART_MODEL)) {
        if (k < 8 && LD32(part + PART_MODEL)) {
            LOG("[load] hunter %08x: the body is there now\n", pl);
            seen[k].pl = 0;
        }
        return;
    }
    if (k == 8) k = next++ & 7, seen[k].pl = pl, seen[k].tries = 0;
    if (seen[k].tries > RETRIES) return;
    uint32_t arc = LD32(pl + PL_REQUESTS + 4 * 0x10), data = LD32(pl + PL_DATA);
    char name[65] = "-", file[65];
    LOG("[load] hunter %08x: no body model for chest armour %d (%s): archive %s flags %x, %s\n", pl, (int)number,
        data && LD8(data + 0x4d8) ? "female" : "male", arc ? res_path(arc, name) : "never asked for",
        arc ? LD32(arc + RES_FLAGS) : 0, seen[k].tries < RETRIES ? "loading it again" : "given up");
    if (arc && LD32(arc + ARC_FILES))
        for (uint32_t i = 0, n = LD32(arc + ARC_COUNT); i < n && i < 16; i++) {
            uint32_t r = LD32(LD32(arc + ARC_FILES) + 4 * i);
            if (r) LOG("[load]   %u: %s flags %x\n", i, res_path(r, file), LD32(r + RES_FLAGS));
            else LOG("[load]   %u: not made\n", i);
        }
    if (seen[k].tries++ == RETRIES) return;
    ST32(part + PART_STATE, 1);  // (as before it was asked for: FN_PART_SET refuses a part on its way)
    c->r[0] = pl, c->r[1] = 0, c->r[2] = number;
    guest_call(c, FN_PART_SET);
}

void partmodel_init(void) {
    fnhook_set(FN_ARC_LOAD, hle_register("partmodel:arc_load", arc_load));
    fnhook_set(FN_PART_MODEL, hle_register("partmodel:part_model", part_model));
}
