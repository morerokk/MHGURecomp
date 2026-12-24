// (debug) MHGU_EMTRACE=1: logs every large monster action of the loaded zone with how long it lasted, in real time and
// in game updates, for comparing a monster's moves at different frame rates. MHGU_EMTRACE=2 also logs the monster's
// position every update. MHGU_CONTROL's "emact <group> <index> [mode]" starts that action on the zone's first large
// monster (as its AI does: f_276154). MHGU_EMTRACE_ZAKO=1 logs small monsters: every new action and, twice a second,
// each one's distance to the hunter and current targets; MHGU_EMTRACE_ZAKO=2 also each one's species, action, position
// and velocity every update ("[emz]") and the zone's enemy list every 2 s. MHGU_EMACT_SPECIES=<hex> (monster +0xb5f0:
// 0x1000 + the ems number for small monsters) points emact / emsweep at the first monster of that species instead.
// Hooked: the engine's frame function (0xda5824: the limiter, which also measures the frame step), after it runs.
// Hunter Arts (for testing them, e.g. Critical Juncture; these need MHGU_EMTRACE set too): MHGU_ART_FULL=1 keeps our hunter's three Art gauges full
// (player +0x2758 + 2n, maximum +0x275e + 2n); the control file's "art <n>" asks for Art n. MHGU_CJTRACE=1 logs every
// update our hunter's action and motion speed (+0x50c) and the large monster's ("[cj]"). MHGU_MOTRACE=1 logs a large
// monster's motion update (0x271a40: position before and after, root motion; the first motion layer's fields that
// changed: +0x4fc its frame, +0x500 / +0x514 the frame before, +0x4f4 a blend-in's frames left) ("[mot]"), and every
// motion set on it (0xb54640: layer, motion, flags, blend frames, start; the frame and length it replaced; lr) ("[setmo]").
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"

#define FN_FRAME      0xda5824u   // engine frame start: sleeps to the target, sets the step (+0x68)
#define FN_SET_ACTION 0x276154u   // (monster, group, index, mode): starts a monster action
#define G_SYSTEM      0x2326764u  // engine system object *: +0x68 the frame step in 60 fps frames
#define G_SENEMY      0x1a51fe0u  // sEnemy *: +0x1c: the 10 live enemies of the loaded zone
#define EN_INFO       0x1428u     // enemy: status block pointer (+0x40 position, +0x1b6 network id)
#define EN_ACTION     0x73e0u     // enemy: the current action (group, index, ...)
#define MAX_EN        10

static int g_level, g_zako;
static struct { uint32_t en, act; uint64_t start_ns; uint32_t updates; float x0, y0, z0, rise, dist; } g_seen[MAX_EN];
static volatile int g_req;  // emact request from the control file
static uint32_t g_req_group, g_req_index, g_req_mode;
// emsweep <group> <first> <last>: each action of the group in turn, the next one a second after the last one ended
static volatile int g_sweep;
static uint32_t g_sweep_group, g_sweep_next, g_sweep_last, g_sweep_act;
static uint64_t g_sweep_wait_ns, g_sweep_end_ns;
static uint32_t g_forced = ~0u;  // the last action started from the control file (group | index << 8)

// "art <n>": our hunter asks for Hunter Art n (0..2) at the next frame, as its buttons would (player +0x143c bit n)
static volatile int g_art_req = -1;
void emtrace_art(int n) { g_art_req = n; }

void emtrace_request(uint32_t group, uint32_t index, uint32_t mode) {
    g_req_group = group, g_req_index = index, g_req_mode = mode;
    __atomic_store_n(&g_req, 1, __ATOMIC_RELEASE);
}

void emtrace_sweep(uint32_t group, uint32_t first, uint32_t last) {
    g_sweep_group = group, g_sweep_next = first, g_sweep_last = last, g_sweep_act = 0, g_sweep_wait_ns = 0;
    __atomic_store_n(&g_sweep, 1, __ATOMIC_RELEASE);
}

static bool large(uint32_t en) {
    uint32_t info = LD32(en + EN_INFO);
    if (!info) return false;
    uint32_t id = LD16(info + 0x1b6);
    return id != 0xffff && id < 10000;
}

static bool zako(uint32_t en) {
    uint32_t info = LD32(en + EN_INFO);
    if (!info) return false;
    uint32_t id = LD16(info + 0x1b6);
    return id != 0xffff && id >= 10000;
}

// The monster emact / emsweep drive: the first large one, or with MHGU_EMACT_SPECIES=<hex> (monster +0xb5f0, 0x1000 + the
// ems number for small ones) the first one of that species.
static bool target(uint32_t en) {
    static int sp = -1;
    if (sp < 0) sp = getenv("MHGU_EMACT_SPECIES") ? (int)strtol(getenv("MHGU_EMACT_SPECIES"), NULL, 16) : 0;
    return sp ? LD32(en + EN_INFO) && LD32(en + 0xb5f0) == (uint32_t)sp : large(en);
}

// The hunter's distance from a monster (sPlayer +0x1c: the 4 player slots, position at +0x40).
static float slot0_dist(uint32_t info) {
    uint32_t spl = LD32(0x1a85b58u), p = spl ? LD32(spl + 0x1c) : 0;
    if (!p) return -1;
    float dx = LDF(p + 0x40) - LDF(info + 0x40), dz = LDF(p + 0x48) - LDF(info + 0x48);
    return sqrtf(dx * dx + dz * dz);
}

// The attention rates (f_2bb828: how much a target's score rises per update), last value per monster.
#define FN_HATE_RATE 0x2bb828u
static struct { uint32_t en; int pl, ot; } g_rate[32];

static void hate_rate(Cpu *c) {
    uint32_t en = c->r[0], mode = LD32(c->r[13]);
    fnhook_call_original(c, FN_HATE_RATE);
    int s = 0;
    while (s < 32 && g_rate[s].en && g_rate[s].en != en) s++;
    if (s == 32) return;
    g_rate[s].en = en;
    if (mode == 1) g_rate[s].pl = (int)c->r[0];
    else if (mode == 2) g_rate[s].ot = (int)c->r[0];
}

// A species' attention tables (monster +0x75ec -> +0x88: player table, Palico table; each: distance limits, rates, bonuses).
static void hate_tables(uint32_t en) {
    static uint32_t seen[16];
    uint32_t vt = LD32(en);
    int s = 0;
    while (s < 16 && seen[s] && seen[s] != vt) s++;
    if (s == 16 || seen[s]) return;
    uint32_t par = LD32(en + 0x75ec), sb = par ? LD32(par + 0x88) : 0;
    if (!sb) return;
    seen[s] = vt;
    LOG("[ems] tables vt %08x: at %08x, zone list %08x\n", vt, sb, LD32(en + 0x75f0));
    for (int t = 0; t < 2; t++) {
        uint32_t tb = LD32(sb + 4u * (uint32_t)t);
        if (!tb) { LOG("[ems]   %s: none (defaults)\n", t ? "palico" : "player"); continue; }
        uint32_t lim = LD32(tb), rate = LD32(tb + 4), bon = LD32(tb + 8);
        LOG("[ems]   %s: limits %.0f %.0f %.0f %.0f\n", t ? "palico" : "player", lim ? LDF(lim) : -1, lim ? LDF(lim + 4) : -1,
            lim ? LDF(lim + 8) : -1, lim ? LDF(lim + 12) : -1);
        if (rate)
            LOG("[ems]   rates %d %d %d %d %d %d %d %d\n", (int)LD32(rate), (int)LD32(rate + 4), (int)LD32(rate + 8),
                (int)LD32(rate + 12), (int)LD32(rate + 16), (int)LD32(rate + 20), (int)LD32(rate + 24), (int)LD32(rate + 28));
        if (bon)
            LOG("[ems]   bonuses %d %d %d %d %d %d %d %d %d\n", (int)LD32(bon), (int)LD32(bon + 4), (int)LD32(bon + 8),
                (int)LD32(bon + 12), (int)LD32(bon + 16), (int)LD32(bon + 20), (int)LD32(bon + 24), (int)LD32(bon + 28),
                (int)LD32(bon + 32));
    }
}

static void zako_log(uint32_t sen, uint64_t now) {
    static uint64_t last;
    if (now - last < 500000000ull) return;
    last = now;
    for (int k = 0; k < MAX_EN; k++) {
        uint32_t en = LD32(sen + 0x1c + 4u * (uint32_t)k);
        if (!en || !zako(en)) continue;
        uint32_t info = LD32(en + EN_INFO);
        hate_tables(en);
        for (int s = 0; s < 32; s++)
            if (g_rate[s].en == en) LOG("[ems] %08x rate pl %d ot %d\n", en, g_rate[s].pl, g_rate[s].ot);
        LOG("[ems] %08x vt %08x id %u act %08x flags %02x d %.0f t1 %u/%u/%u/%u t2 %u/%u/%u/%u at %.0f,%.0f hate min %d pl %d ot %d %d mask %02x %02x step %.3f\n", en, LD32(en),
            LD16(info + 0x1b6), LD32(en + EN_ACTION), LD8(en + 0x1408), slot0_dist(info), LD8(info + 0x230), LD8(info + 0x232),
            LD8(info + 0x234), LD8(info + 0x236), LD8(info + 0x231), LD8(info + 0x233), LD8(info + 0x235), LD8(info + 0x237),
            LDF(info + 0x1d0), LDF(info + 0x1d8), (int)LD32(info + 0x250), (int)LD32(info + 0x254), (int)LD32(info + 0x264),
            (int)LD32(info + 0x268), LD8(info + 0x24d), LD8(info + 0x24f), LDF(en + 0x1c));
    }
}

// MHGU_EMTRACE_CMD=1: each step of the AI script's interpreter (0x282f80, rEnemyCmd), for large monsters: the action now, the
// script position and the command's first bytes. tools/gen.py PATCHES, the store of the position in its loop (r8: the monster).
void emtrace_cmd(Cpu *c) {
    static int on = -1;
    if (on < 0) on = getenv("MHGU_EMTRACE_CMD") != NULL;
    uint32_t en = c->r[8], pc = c->r[0];
    if (!on || !large(en)) return;
    LOG("[cmd] %08x act %08x pc %08x op %08x %08x\n", en, LD32(en + EN_ACTION), pc, LD32(pc), LD32(pc + 4));
}

static void frame(Cpu *c) {
    fnhook_call_original(c, FN_FRAME);
    uint32_t sen = LD32(G_SENEMY), sys = LD32(G_SYSTEM);
    if (!sen) return;
    uint64_t now = plat_now_ns();
    if (g_zako) zako_log(sen, now);
    float step = sys ? LDF(sys + 0x68) : 0;
    {  // Hunter Arts: MHGU_ART_FULL, "art <n>", MHGU_CJTRACE (see the top)
        static int art = -1, cj = -1;
        if (art < 0) art = getenv("MHGU_ART_FULL") != NULL, cj = getenv("MHGU_CJTRACE") != NULL;
        uint32_t gc = LD32(0x1a8ca48u), sp = LD32(0x1a85b58u), slot = gc ? LD32(gc + 0x30) : 4;
        uint32_t pl = sp && slot < 4 ? LD32(sp + 0x1c + 4 * slot) : 0;
        if (pl && art)
            for (uint32_t n = 0; n < 3; n++) ST16(pl + 0x2758 + 2 * n, LD16(pl + 0x275e + 2 * n));
        // (our hunter's area: each change, and its position twice a second, "[ez]")
        static int zone_last = -1;
        static uint64_t zone_ns;
        if (pl && ((int)LD8(pl + 0x1054) != zone_last || now - zone_ns >= 500000000ull)) {
            if ((int)LD8(pl + 0x1054) != zone_last) LOG("[ez] hunter area %d -> %u\n", zone_last, LD8(pl + 0x1054));
            zone_last = LD8(pl + 0x1054), zone_ns = now;
            LOG("[ez] hunter in %u at %.1f %.1f %.1f act %04x:%u step %.3f\n", LD8(pl + 0x1054), (double)LDF(pl + 0x40),
                (double)LDF(pl + 0x44), (double)LDF(pl + 0x48), LD16(pl + 0x2506), LD16(pl + 0x250a), (double)step);
        }
        if (pl && g_art_req >= 0 && g_art_req < 3) {
            ST32(pl + 0x143c, LD32(pl + 0x143c) | 1u << g_art_req);
            LOG("[cj] art %d asked for (gauge %u/%u)\n", g_art_req, LD16(pl + 0x2758 + 2 * g_art_req), LD16(pl + 0x275e + 2 * g_art_req));
            g_art_req = -1;
        }
        if (pl && cj) {
            uint32_t en = 0;
            for (int k = 0; k < MAX_EN && !en; k++) {
                uint32_t e = LD32(sen + 0x1c + 4u * (uint32_t)k);
                if (e && large(e)) en = e;
            }
            LOG("[cj] %llu step %.3f pl %08x act %04x:%u spd %.3f | em act %08x spd %.3f\n", (unsigned long long)(now / 1000000),
                (double)step, pl, LD16(pl + 0x2506), LD16(pl + 0x250a), (double)LDF(pl + 0x50c), en ? LD32(en + EN_ACTION) : 0,
                en ? (double)LDF(en + 0x50c) : 0.0);
        }
    }
    static uint64_t list_last;
    if (g_zako >= 2 && now - list_last > 2000000000ull) {
        list_last = now;
        char buf[256];
        int n = 0;
        for (int k = 0; k < MAX_EN; k++) {
            uint32_t en = LD32(sen + 0x1c + 4u * (uint32_t)k), info = en ? LD32(en + EN_INFO) : 0;
            n += snprintf(buf + n, sizeof buf - (size_t)n, " %08x:%u", en, info ? LD16(info + 0x1b6) : 0u);
        }
        LOG("[emz] list%s\n", buf);
    }
    if (g_zako >= 2)  // MHGU_EMTRACE_ZAKO=2: every small monster's action and position every update
        for (int k = 0; k < MAX_EN; k++) {
            uint32_t en = LD32(sen + 0x1c + 4u * (uint32_t)k);
            if (!en || large(en) || !LD32(en + EN_INFO)) continue;
            uint32_t info = LD32(en + EN_INFO);
            LOG("[emz] %llu %08x id %u sp %x act %08x pos %.1f %.1f %.1f vel %.2f %.2f %.2f step %.3f\n",
                (unsigned long long)(now / 1000000), en, LD16(info + 0x1b6), LD32(en + 0xb5f0), LD32(en + EN_ACTION), LDF(info + 0x40), LDF(info + 0x44),
                LDF(info + 0x48), LDF(info + 0x10), LDF(info + 0x14), LDF(info + 0x18), step);
        }
    // MHGU_EMTRACE_POS=1: 10 times a second, each large monster and the hunter. "at" / "t": the monster's target point
    // (status +0x1d0 / +0x1d8) and target kind (+0x230 / +0x232 / +0x234: 1 a hunter, 2 a Palico, 5 a patrol or area
    // change route point (an area's exit among them), 7 meat bait); "fl" ... "c": the stall timers' flags (+0x1408) and
    // fields (+0x140c, +0x1414, +0x1418, +0x141c, runtime/hle/emstall.c)
    static bool pos_log, pos_read;
    static uint64_t pos_last;
    if (!pos_read) pos_read = true, pos_log = getenv("MHGU_EMTRACE_POS") != NULL;
    if (pos_log && now - pos_last >= 100000000ull) {
        pos_last = now;
        uint32_t spl = LD32(0x1a85b58u), p = spl ? LD32(spl + 0x1c) : 0;
        for (int k = 0; p && k < MAX_EN; k++) {
            uint32_t en = LD32(sen + 0x1c + 4u * (uint32_t)k);
            if (!en || !large(en)) continue;
            uint32_t info = LD32(en + EN_INFO);
            LOG("[emp] %llu %08x z %u act %08x pos %.0f %.0f yaw %d hunter %.0f %.0f hz %u at %.0f %.0f t %u/%u/%u mask %02x step %.3f"
                " fl %x mv %.2f stall %.0f %.0f c %.1f\n",
                (unsigned long long)(now / 1000000), en, LD8(en + 0x1054), LD32(en + EN_ACTION), LDF(info + 0x40), LDF(info + 0x48),
                (int)LD32(info + 0x54), LDF(p + 0x40), LDF(p + 0x48), LD8(p + 0x1054), LDF(info + 0x1d0), LDF(info + 0x1d8),
                LD8(info + 0x230), LD8(info + 0x232), LD8(info + 0x234), LD8(info + 0x24d), LDF(en + 0x1c),
                LD32(en + 0x1408), LDF(en + 0x140c), LDF(en + 0x1414), LDF(en + 0x1418), LDF(en + 0x141c));
        }
    }
    for (int k = 0; k < MAX_EN; k++) {
        uint32_t en = LD32(sen + 0x1c + 4u * (uint32_t)k);
        if (!en || !large(en)) continue;
        int s = 0;
        while (s < MAX_EN && g_seen[s].en && g_seen[s].en != en) s++;
        if (s == MAX_EN) continue;
        uint32_t act = LD32(en + EN_ACTION), info = LD32(en + EN_INFO);
        float x = LDF(info + 0x40), y = LDF(info + 0x44), z = LDF(info + 0x48);
        bool restart = false;
        if (g_seen[s].en != en) {
            g_seen[s].en = en, restart = true;
            LOG("[em] %08x (vtable %08x) in the zone, action %08x\n", en, LD32(en), act);
        } else if (act != g_seen[s].act) {
            LOG("[em] %08x action %08x -> %08x after %.0f ms, %u updates (step %.3f), rose %.1f, moved %.1f\n", en,
                g_seen[s].act, act, (double)(now - g_seen[s].start_ns) / 1e6, g_seen[s].updates, step, g_seen[s].rise,
                g_seen[s].dist);
            restart = true;
        }
        // (debug) MHGU_EMDUMP=1: 10 s after the first large monster shows up, its object (0xd000 bytes) and status block
        // (0x6000) to <MHGU_HOME>/emdump_obj.bin and emdump_st.bin, once: two runs' dumps diffed find a field
        static int dump_on = -1;
        static uint64_t dump_first;
        if (dump_on < 0) dump_on = getenv("MHGU_EMDUMP") != NULL;
        if (dump_on && dump_first != ~0ull) {
            if (!dump_first) dump_first = now;
            else if (now - dump_first > 10000000000ull) {
                dump_first = ~0ull;
                const char *home = getenv("MHGU_HOME");
                char path[512];
                snprintf(path, sizeof path, "%s/emdump_obj.bin", home ? home : ".");
                FILE *f = fopen(path, "wb");
                if (f) fwrite(G2H(en), 1, 0xd000, f), fclose(f);
                snprintf(path, sizeof path, "%s/emdump_st.bin", home ? home : ".");
                f = fopen(path, "wb");
                if (f) fwrite(G2H(info), 1, 0x6000, f), fclose(f);
                LOG("[em] dumped %08x (status %08x)\n", en, info);
            }
        }
        if (restart) {
            g_seen[s].act = act, g_seen[s].start_ns = now, g_seen[s].updates = 0;
            g_seen[s].x0 = x, g_seen[s].y0 = y, g_seen[s].z0 = z, g_seen[s].rise = 0, g_seen[s].dist = 0;
        }
        if (y - g_seen[s].y0 > g_seen[s].rise) g_seen[s].rise = y - g_seen[s].y0;
        static int dumps;  // level 3: the monster object on 4 updates in a row once it is 200 units up in the air
        if (g_level >= 3 && dumps < 4 && (act & 0xffff) == g_forced && (dumps || y - g_seen[s].y0 > 200)) {
            char path[512];
            const char *home = getenv("MHGU_HOME");
            snprintf(path, sizeof path, "%s%semair_%d.bin", home ? home : "", home ? "/" : "", dumps++);
            FILE *f = fopen(path, "wb");
            if (f) fwrite(G2H(en), 1, 0xd000, f), fclose(f);
            LOG("[em] %s: %08x at height %.1f, step %.3f\n", path, en, y - g_seen[s].y0, step);
        }
        float dx = x - g_seen[s].x0, dz = z - g_seen[s].z0;
        g_seen[s].dist = sqrtf(dx * dx + dz * dz);
        g_seen[s].updates++;
        if (g_level >= 2) {
            // (and our hunter's position, x z: for how an action aims at the hunter)
            uint32_t gc = LD32(0x1a8ca48u), sp = LD32(0x1a85b58u), slot = gc ? LD32(gc + 0x30) : 4;
            uint32_t pl = sp && slot < 4 ? LD32(sp + 0x1c + 4 * slot) : 0;
            // (then the ground height under it, status +0x5b4; the action's sub-state +0x1a1; vertical speed +0x14; our hunter's
            // action and height; "fl": status flags +0x1a8; "wall": the walls it touches, +0x7a4; "nw": +0x918 no wall check at
            // all / +0x919 / +0x91a other wall masks; "rem": what is left of its run, +0x1f0; "t": its target point and "k" the
            // kind, +0x1d0 / +0x230; "z": its area)
            LOG("[em] %08x %.1f ms act %08x pos %.1f %.1f %.1f yaw %d spd %.3f step %.3f pl %.1f %.1f gnd %.1f sub %u vy %.2f pa %04x:%u py %.1f fl %08x wall %x nw %u/%u/%u rem %.0f t %.0f %.0f k %u z %u\n", en,
                (double)(now - g_seen[s].start_ns) / 1e6, act, x, y, z, (int)(LD32(info + 0x54) & 0xffff), LDF(info + 0x398), step,
                pl ? (double)LDF(pl + 0x40) : 0.0, pl ? (double)LDF(pl + 0x48) : 0.0, (double)LDF(info + 0x5b4), LD8(info + 0x1a1),
                (double)LDF(info + 0x14), pl ? LD16(pl + 0x2506) : 0u, pl ? LD16(pl + 0x250a) : 0u, pl ? (double)LDF(pl + 0x44) : 0.0,
                LD32(info + 0x1a8), LD32(info + 0x7a4), LD8(info + 0x918), LD8(info + 0x919), LD8(info + 0x91a), (double)LDF(info + 0x1f0),
                (double)LDF(info + 0x1d0), (double)LDF(info + 0x1d8), LD8(info + 0x230), LD8(en + 0x1054));
        }
    }
    if (__atomic_load_n(&g_sweep, __ATOMIC_ACQUIRE) && !g_req) {
        uint32_t en = 0;
        for (int k = 0; k < MAX_EN && !en; k++) {
            uint32_t e = LD32(sen + 0x1c + 4u * (uint32_t)k);
            if (e && target(e)) en = e;
        }
        uint32_t cur = en ? (LD32(en + EN_ACTION) & 0xffff) : 0;
        if (g_sweep_act && (cur != g_sweep_act || now >= g_sweep_end_ns)) {  // the swept action ended (or ran 12 s)
            if (cur == g_sweep_act) LOG("[em] sweep: %u:%u still running after 12 s, next\n", cur & 0xff, cur >> 8);
            g_sweep_act = 0;
            g_sweep_wait_ns = now + 1500000000ull;
        } else if (!g_sweep_act && now >= g_sweep_wait_ns) {
            if (g_sweep_next > g_sweep_last) {
                g_sweep = 0;
                LOG("[em] sweep done\n");
            } else {
                g_req_group = g_sweep_group, g_req_index = g_sweep_next++, g_req_mode = 0, g_req = 1;
                g_sweep_act = g_req_group | g_req_index << 8;
                g_sweep_end_ns = now + 12000000000ull;
            }
        }
    }
    if (__atomic_load_n(&g_req, __ATOMIC_ACQUIRE)) {
        g_req = 0;
        uint32_t en = 0;
        for (int k = 0; k < MAX_EN && !en; k++) {
            uint32_t e = LD32(sen + 0x1c + 4u * (uint32_t)k);
            if (e && target(e)) en = e;
        }
        if (!en) { LOG("[em] emact: no large monster in the zone\n"); return; }
        LOG("[em] emact %08x %u:%u mode %u (status %08x, scale %.4f)\n", en, g_req_group, g_req_index, g_req_mode, LD32(en + 0x1428u),
            (double)LDF(en + 0x60));
        g_forced = g_req_group | g_req_index << 8;
        // MHGU_HB_BLACK=1: Hellblade Glavenus' black tail before each emact (status +0x1bb bit 3, copied to monster +0xcac8 so
        // the action-start callback leaves it; its countdown is monster +0xcafc; the game's own way in is 7:248, the black-tail
        // tail slam 7:247: from the reporter's plugin, 2026-11-27); MHGU_HB_RAGE=1: and enraged (status +0x518 = 1, timer +0x514)
        if (getenv("MHGU_HB_BLACK")) {
            uint32_t st = LD32(en + 0x1428u);
            if (st) {
                uint8_t t = (uint8_t)(LD8(st + 0x1bb) | 8);
                ST8(st + 0x1bb, t), ST8(en + 0xcac8, t);
                if (getenv("MHGU_HB_RAGE")) {  // (and enraged, as the plugin keeps it: +0x518 = 1, its f32 timer +0x514)
                    ST8(st + 0x518, 1);
                    if (!(LDF(st + 0x514) > 600.0f)) STF(st + 0x514, 3600.0f);
                }
                LOG("[em] emact: black tail set (%02x, countdown %08x)\n", t, LD32(en + 0xcafc));
            }
        }
        // MHGU_EMACT_PLACE="<cm> <degrees>" (or <cm>_<degrees>): first the monster put that far from our hunter (on the hunter's +z side), turned
        // so the hunter is that many degrees off its facing (0 ahead, + as its yaw grows): every forced action from the
        // same start. Several "<cm> <degrees>" pairs separated by ';' are used in turn, one per emact.
        const char *pe = getenv("MHGU_EMACT_PLACE");
        static unsigned placed;
        float pd, pr;
        if (pe) {
            unsigned n = 1;
            for (const char *q = pe; *q; q++) n += *q == ';';
            unsigned want = placed++ % n;
            for (unsigned i = 0; i < want && pe; i++) pe = strchr(pe, ';'), pe = pe ? pe + 1 : NULL;
        }
        char *pe_end;  // (the two numbers may be separated by a space or '_')
        if (pe && (pd = strtof(pe, &pe_end), pe_end != pe) && (*pe_end == ' ' || *pe_end == '_') &&
            (pr = strtof(pe_end + 1, NULL), 1)) {
            uint32_t gc = LD32(0x1a8ca48u), sp = LD32(0x1a85b58u), slot = gc ? LD32(gc + 0x30) : 4;
            uint32_t pl = sp && slot < 4 ? LD32(sp + 0x1c + 4 * slot) : 0, info = LD32(en + 0x1428u);
            if (pl && info) {
                void dummy_walk_reset(uint32_t);  // (MHGU_SUMMON_WALK starts over: dummy.c)
                dummy_walk_reset(pl);
                STF(info + 0x40, LDF(pl + 0x40)), STF(info + 0x44, LDF(pl + 0x44)), STF(info + 0x48, LDF(pl + 0x48) + pd);
                float h = 3.14159265f - pr * 0.0174532925f;  // (the bearing to the hunter is pi, along -z)
                ST32(info + 0x54, (uint32_t)(int32_t)(h / 6.28318531f * 65536.0f) & 0xffffu);
                LOG("[em] emact: placed %.0f cm from the hunter, hunter %.0f degrees off its facing\n", (double)pd, (double)pr);
            }
        }
        uint32_t saved[16];
        for (int i = 0; i < 16; i++) saved[i] = c->r[i];
        c->r[0] = en, c->r[1] = g_req_group, c->r[2] = g_req_index, c->r[3] = g_req_mode;
        guest_call(c, FN_SET_ACTION);
        for (int i = 0; i < 16; i++) c->r[i] = saved[i];
    }
}

// MHGU_MOTRACE=1: a large monster's motion update 0x271a40, position and the first motion layer before / after
static void motion(Cpu *c) {
    uint32_t en = c->r[0];
    if (!large(en)) { fnhook_call_original(c, 0x271a40u); return; }
    float b[3] = {LDF(en + 0x40), LDF(en + 0x44), LDF(en + 0x48)}, s0 = LDF(en + 0x1370), s2 = LDF(en + 0x1378);
    uint32_t L0[12];
    for (int i = 0; i < 12; i++) L0[i] = LD32(en + 0x4e8 + 4u * (uint32_t)i);
    fnhook_call_original(c, 0x271a40u);
    char buf[400];
    int n = 0;
    for (int i = 0; i < 12; i++) {
        uint32_t w = LD32(en + 0x4e8 + 4u * (uint32_t)i);
        float f, g;
        memcpy(&f, &L0[i], 4), memcpy(&g, &w, 4);
        if (w != L0[i]) n += snprintf(buf + n, sizeof buf - (size_t)n, " +%x %.3f>%.3f", 0x4e8 + 4 * i, (double)f, (double)g);
    }
    LOG("[mot] %llu act %08x pos %.1f %.1f (%.1f %.1f) -> %.1f %.1f +1c %.2f +50c %.3f |%s\n", (unsigned long long)(plat_now_ns() / 100000ull),
        LD32(en + EN_ACTION), (double)b[0], (double)b[2], (double)s0, (double)s2, (double)LDF(en + 0x40), (double)LDF(en + 0x48),
        (double)LDF(en + 0x1c), (double)LDF(en + 0x50c), buf);
}

static void set_motion(Cpu *c) {
    uint32_t en = c->r[0];
    if (large(en)) {
        uint32_t ly = en + c->r[1] * 0x140u;
        LOG("[setmo] %llu act %08x layer %u motion %x flags %x blend %.2f start %.3f | frame %.3f len %.3f res %.3f lr %08x\n",
            (unsigned long long)(plat_now_ns() / 100000ull), LD32(en + EN_ACTION), c->r[1], c->r[2], c->r[3], (double)c->v.f[0],
            (double)c->v.f[1], (double)LDF(ly + 0x4fc), (double)LDF(ly + 0x504), (double)LDF(ly + 0x4c4), c->r[14]);
    }
    fnhook_call_original(c, 0xb54640u);
}

static void set_action(Cpu *c) {
    if (large(c->r[0]))
        LOG("[em] %08x set action %u:%u mode %u (was %08x) lr %08x\n", c->r[0], c->r[1] & 0xff, c->r[2] & 0xff, c->r[3],
            LD32(c->r[0] + EN_ACTION), c->r[14]);
    else if (g_zako && zako(c->r[0]))
        LOG("[ems] %08x set action %u:%u mode %u (was %08x) d %.0f lr %08x\n", c->r[0], c->r[1] & 0xff, c->r[2] & 0xff, c->r[3],
            LD32(c->r[0] + EN_ACTION), slot0_dist(LD32(c->r[0] + EN_INFO)), c->r[14]);
    fnhook_call_original(c, FN_SET_ACTION);
}

void emtrace_init(void) {
    const char *e = getenv("MHGU_EMTRACE");
    const char *z = getenv("MHGU_EMTRACE_ZAKO");
    g_zako = z ? (atoi(z) > 1 ? atoi(z) : 1) : 0;
    if ((!e || !*e || !(g_level = atoi(e))) && !g_zako) return;
    fnhook_set(FN_FRAME, hle_register("emtrace:frame", frame));
    fnhook_set(FN_SET_ACTION, hle_register("emtrace:set_action", set_action));
    if (getenv("MHGU_MOTRACE")) fnhook_set(0x271a40u, hle_register("emtrace:motion", motion));
    if (getenv("MHGU_MOTRACE")) fnhook_set(0xb54640u, hle_register("emtrace:set_motion", set_motion));
    if (g_zako) fnhook_set(FN_HATE_RATE, hle_register("emtrace:hate_rate", hate_rate));
    LOG("[em] tracing large monster actions (level %d)\n", g_level);
}
