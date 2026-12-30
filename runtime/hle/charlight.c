// Hunters and Palicos far too dark after an area change (issue #569: Ruined Pinnacle's Harvest Tours, out of the camp).
//
// Our own hunter (its Palicos with it) has lights of its own (chardump.c), made with the quest and kept through area changes.
// They follow the area's light sets, in the uStageDataSet that the area's scheduler makes. An area change (0x89fb68) throws the
// old scheduler away in its state 1, makes the new one in state 6, and in state 7 each hunter's area start (0x4ae938) links the
// lights to the new data set (0x73d4cc, 0x73ce54): once. When the scheduler has no data set to give yet, the link stays 0 and
// the lights keep the last area's values until the next area change: a player's log showed the camp's 0.30 in area 1, which
// asks for 1.30 (monsters and scenery have other lights).
// The game runs one state per frame, and the new scheduler makes its units between 6 and 7. The Instant Area Transitions mod
// (1.22.0, merge_until = 9) runs states 2 to 10 in one frame: 7 finds nothing, and the lights are never linked. Reproduced.
//
// Here a light without a link takes the area's data set as soon as there is one; the light's own update then moves it to the
// right values, as it does between sun and shade. While an area is thrown away the stage has no scheduler: nothing to link.
// MHGU_NO_CHARLIGHT=1: off. (debug) MHGU_CHARLIGHT_MISS=1: the links the game
// makes outside the camp are dropped, as if there was no data set.
#include <stdlib.h>

#include "../hle.h"

#define FN_DIR_UPDATE 0x73d554u  // (light) every update: the hunter's directional lights, and the sky light
#define FN_SKY_UPDATE 0x73cee8u
#define FN_DIR_LINK   0x73d4ccu  // (light) at the hunter's area start: the data set linked, its first set taken
#define FN_SKY_LINK   0x73ce54u
#define G_STAGE_QUEST 0x1a977a0u // the stage object in a quest, and in a town
#define G_STAGE_TOWN  0x1a979f0u
#define ST_SCHEDULER  0x154u     // stage: the area's scheduler, 0 while the area changes
#define ST_LIGHTS     0x178u     // stage: the hunter's three lights
#define ST_DATASET    0x184u     // stage: the data set's place in the scheduler, -1 none
#define SC_UNITS      0x4cu      // scheduler: its units' entries (+8 the unit), +0x50 how many
#define LINK_DIR      0x3d8u     // light: the data set; 8 bytes before it the hunter
#define LINK_SKY      0x3e4u     // (sky light: 4 bytes before it)

static bool sane(uint32_t a) { return a >= 0x08000000u && a < 0xF0000000u && !(a & 3); }

// The data set of the area the light's stage is in, 0 none (as the game's 0x705dc0(stage, 0))
static uint32_t dataset(uint32_t light) {
    static const uint32_t stages[2] = {G_STAGE_QUEST, G_STAGE_TOWN};
    for (int t = 0; t < 2; t++) {
        uint32_t st = LD32(stages[t]);
        if (!sane(st)) continue;
        bool mine = false;
        for (uint32_t i = 0; i < 3; i++) mine |= LD32(st + ST_LIGHTS + 4 * i) == light;
        if (!mine) continue;
        uint32_t sc = LD32(st + ST_SCHEDULER), at = LD32(st + ST_DATASET);
        if (!sane(sc) || at >= LD32(sc + SC_UNITS + 4)) return 0;
        uint32_t units = LD32(sc + SC_UNITS), e = sane(units) ? LD32(units + 4 * at) : 0, u = sane(e) ? LD32(e + 8) : 0;
        uint32_t life = sane(u) ? LD32(u + 0xc) & 7 : 0;
        return life == 1 || life == 2 ? u : 0;  // (alive, the light's own test)
    }
    return 0;
}

// Every area change leaves the links empty for a moment, and the game's own comes just after ours: only a link the game missed
// or never made is logged. By light: 0, 1 directional, 2 sky.
static struct { uint64_t since; bool missed; } g_wait[3];
static int which(uint32_t light, uint32_t link) { return link == LINK_SKY ? 2 : LD8(light + 0x3d4) == 1; }

static uint32_t area(void) {  // in a quest: stage << 8 | area; -1 in a town (there the lights' first link always misses)
    uint32_t gc = LD32(0x1a8ca48u);  // sGameControl *: +0x48 stage, +0x49 area
    return sane(gc) && LD8(gc + 0x48) != 0xff ? LD8(gc + 0x48) << 8 | LD8(gc + 0x49) : ~0u;
}
static void say(const char *what, int i) {
    static int n;
    uint32_t a = area();
    if (a != ~0u && n++ < 60) LOG("[charlight] light %d, stage %u, area %u: %s\n", i + 1, a >> 8, a & 255, what);
}

static void relink(uint32_t light, uint32_t link, uint32_t hunter) {
    if (!sane(light) || !sane(LD32(light + hunter))) return;
    int i = which(light, link);
    if (LD32(light + link)) {
        if (g_wait[i].since && plat_now_ns() - g_wait[i].since > 1000000000ull) {
            g_wait[i].since = 0;
            say("the game never linked it to the area's settings, we did", i);
        }
        return;
    }
    uint32_t ds = dataset(light);
    if (!ds) return;
    ST32(light + link, ds);
    if (g_wait[i].missed) say("linked to the area's settings now", i), g_wait[i].missed = false;
    else g_wait[i].since = plat_now_ns();
}

static void dir_update(Cpu *c) { relink(c->r[0], LINK_DIR, LINK_DIR - 8); fnhook_call_original(c, FN_DIR_UPDATE); }
static void sky_update(Cpu *c) { relink(c->r[0], LINK_SKY, LINK_SKY - 4); fnhook_call_original(c, FN_SKY_UPDATE); }

static bool g_drop;  // (MHGU_CHARLIGHT_MISS)
static void game_link(Cpu *c, uint32_t fn, uint32_t link) {
    uint32_t l = c->r[0], v[3] = {LD32(l + 0x50), LD32(l + 0x54), LD32(l + 0x58)};
    fnhook_call_original(c, fn);
    if (g_drop && area() != ~0u && (area() & 255)) {
        ST32(l + link, 0);
        for (uint32_t i = 0; i < 3; i++) ST32(l + 0x50 + 4 * i, v[i]);
    }
    if (!sane(LD32(l + link - (link == LINK_SKY ? 4 : 8)))) return;  // (the area's own lights, no hunter's: they link themselves)
    int i = which(l, link);
    g_wait[i].since = 0;
    g_wait[i].missed = !LD32(l + link);
    if (g_wait[i].missed) say("the area had no settings to link it to yet", i);
}
static void dir_link(Cpu *c) { game_link(c, FN_DIR_LINK, LINK_DIR); }
static void sky_link(Cpu *c) { game_link(c, FN_SKY_LINK, LINK_SKY); }

void charlight_init(void) {
    const char *off = getenv("MHGU_NO_CHARLIGHT"), *m = getenv("MHGU_CHARLIGHT_MISS");
    g_drop = m && atoi(m);
    fnhook_set(FN_DIR_LINK, hle_register("charlight:dir_link", dir_link));
    fnhook_set(FN_SKY_LINK, hle_register("charlight:sky_link", sky_link));
    if (off && atoi(off)) return;
    fnhook_set(FN_DIR_UPDATE, hle_register("charlight:dir_update", dir_update));
    fnhook_set(FN_SKY_UPDATE, hle_register("charlight:sky_update", sky_update));
}
