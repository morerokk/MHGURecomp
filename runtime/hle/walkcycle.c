// The village walk's lurch ([Graphics] FixWalkCycle, on by default; MHGU_FIX_WALK=0|1 overrides it). Walking in the
// village, the hunter, and the camera that follows them, lurched forward once every stride (every 1.23 s of game time,
// at any frame rate). The cause is the game's data: the root motion of lco_3 motion 2 (player\mot\co\lco_3 in
// arc/player/lobby/com.arc; the root bone's translation, codec 4: per key 16-bit x, y, z scaled by the track's bounds
// and a 16-bit count of the frames to the next key) moves the hunter 2.73 units a frame until frame 103 of the loop
// (36..110), then 2.87 3.15 4.71 3.89 2.56 2.56 2.38: the keys from frame 103 to 109 are dense and uneven (measured:
// the hunter's +0x40 per update from player snapshots matched the decoded keys to 0.05).
//   The fix puts those keys (103, 104, 105, 106, 107, 109) on the straight line between the keys at frames 96 and 110,
// which are kept: 2.95 a frame through to the loop's end, the loop's displacement (212.3) and so the walking speed
// unchanged. It is made in memory as the game loads the motion list (rMotionList::load), and only to a track whose keys
// and bounds hash to the game's data (FNV-1a over the 30 keys then the bounds); the result must hash to the data that
// was tested in the game (no lurch left in 600 updates, 16 before), or the keys are put back. A mod that changes the
// track is left as it is. Same result as the first version (PR #532), which rewrote the archive entry at start.
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../config.h"
#include "../hle.h"

#define FN_LMT_LOAD 0xd49e78u  // rMotionList::load(this, MtStream *) -> bool: the file at this+0x64, offsets made pointers
#define LMT_DATA    0x64u
#define LMT_MAGIC   0x00544d4cu  // "LMT", version 67
#define LMT_TRACK   0x24u        // a track: codec, usage, -, bone (255: root); size +8, keys +0xc, bounds +0x20

#define WALK_MOTION 2
#define WALK_SIZE   240u  // 30 keys of 8 bytes
#define WALK_F0     96
#define WALK_F1     110
#define WALK_HASH   0xd2488a6a996a7ab8ull  // the game's keys + bounds
#define WALK_FIXED  0x74c8c2d855449497ull  // after the fix (the tested data)

static uint64_t fnv1a(const uint8_t *p, size_t n, uint64_t h) {
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}
static uint64_t track_hash(uint32_t keys, uint32_t bounds) {
    return fnv1a(G2H(bounds), 32, fnv1a(G2H(keys), WALK_SIZE, 0xcbf29ce484222325ull));
}

// The keys strictly between the keys at frames f0 and f1 onto their line (as the tool that made the tested data:
// float x int, the rest in double, rounded half to even)
static bool even_keys(uint32_t keys, uint32_t bounds, int f0, int f1) {
    float mult[3], add[3];
    for (int a = 0; a < 3; a++) mult[a] = LDF(bounds + 4 * a), add[a] = LDF(bounds + 16 + 4 * a);
    int nk = (int)(WALK_SIZE / 8), k0 = -1, k1 = -1, frame = 0, frames[WALK_SIZE / 8];
    for (int k = 0; k < nk; k++) {
        frames[k] = frame;
        if (frame == f0) k0 = k;
        if (frame == f1) k1 = k;
        frame += LD16(keys + 8 * k + 6);
    }
    if (k0 < 0 || k1 <= k0) return false;
    for (int k = k0 + 1; k < k1; k++) {
        double s = (double)(frames[k] - f0) / (f1 - f0);
        for (int a = 0; a < 3; a++) {
            if (mult[a] == 0.0f) continue;
            double v0 = add[a] + mult[a] * LD16(keys + 8 * k0 + 2 * a) / 65535.0;
            double v1 = add[a] + mult[a] * LD16(keys + 8 * k1 + 2 * a) / 65535.0;
            long r = lrint(((v0 + (v1 - v0) * s) - add[a]) / mult[a] * 65535.0);
            ST16(keys + 8 * k + 2 * a, r < 0 ? 0 : r > 65535 ? 65535 : r);
        }
    }
    return true;
}

static void fix_walk(uint32_t lmt) {
    if (lmt < 0x1000u || LD32(lmt) != LMT_MAGIC || LD16(lmt + 4) != 67 || LD16(lmt + 6) <= WALK_MOTION) return;
    uint32_t mot = LD32(lmt + 8 + 4 * WALK_MOTION);
    if (mot < 0x1000u) return;
    uint32_t tracks = LD32(mot), ntr = LD32(mot + 4);
    for (uint32_t t = 0; t < ntr && tracks >= 0x1000u; t++) {
        uint32_t e = tracks + t * LMT_TRACK;
        uint8_t codec = LD8(e), usage = LD8(e + 1), bone = LD8(e + 3);
        if (bone != 255 || (usage != 1 && usage != 4)) continue;
        uint32_t keys = LD32(e + 0xc), bounds = LD32(e + 0x20);
        if (codec != 4 || LD32(e + 8) != WALK_SIZE || keys < 0x1000u || bounds < 0x1000u) return;
        if (track_hash(keys, bounds) != WALK_HASH) return;  // (another motion list, or a mod's walk)
        uint8_t was[WALK_SIZE];
        memcpy(was, G2H(keys), WALK_SIZE);
        if (!even_keys(keys, bounds, WALK_F0, WALK_F1) || track_hash(keys, bounds) != WALK_FIXED) {
            memcpy(G2H(keys), was, WALK_SIZE);
            LOG("[walkcycle] the village walk: the fix didn't give the tested data, left as it is\n");
            return;
        }
        LOG("[walkcycle] the village walk's root motion evened out (lco_3 motion 2, keys 103-109)\n");
        return;
    }
}

static void lmt_load(Cpu *c) {
    uint32_t self = c->r[0];
    fnhook_call_original(c, FN_LMT_LOAD);
    if (c->r[0]) fix_walk(LD32(self + LMT_DATA));
}

void walkcycle_init(void) {
    if (g_config.fix_walk_cycle) fnhook_set(FN_LMT_LOAD, hle_register("walkcycle:lmt_load", lmt_load));
}
