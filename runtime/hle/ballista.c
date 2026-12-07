// Ballista aim at high frame rates. On a ballista (the common action 0x4d9720, its weapon-class copy 0x140fa1c) the
// hunter's aim reader 0x4a07a8 runs with mode 2 and hands the turn to 0x4a1738: the yaw (r2) is already scaled by the
// player's step there (`* step * 0.5`, so left / right was right at every frame rate), but mode 2's pitch adds the
// stick's step s0 straight to the aim (player +0x14b8, a float -100..100, 0x4a1894 `vadd.f32 s0, s2, s0`) once per
// update, tuned for the Switch's 30 updates a second: at 240 fps up / down was 8x as fast. The aim is then truncated to
// a whole number (`vcvt.s32.f32`) and stored, and +0x2714 (16-bit units: 45 degrees up at 100, 35 down at -100) is
// made from it.
// Here the step is scaled by the player's step (+0x1c, 60 fps frames: 2.0 at 30 fps) / 2, so the aim moves as far a
// second as at 30 fps. A step of a few tenths would be lost to the truncation every update, so the fraction is carried
// to the next update (per player) and the aim adds up to the 30 fps one; at the limits and with the stick let go the
// fraction is dropped. At 30 fps and below it is the original. tools/gen.py PATCHES. MHGU_NO_BALLISTA=1: the original
// (for comparing). MHGU_BALLISTA_LOG=1: each second on a ballista, the aim and how far it moved; =2 also every update
// the stick moves it. (Measured, Grave Peril: the stick's step is the same at 30 and 240 fps, 4.2 an update at full
// tilt, 2.3 at half; the aim moves 126 / 70 a second at both rates, was 1008 a second at 240 fps.) The mouse on a
// ballista: mousecam.c ballista_pitch.
#include <math.h>
#include <stdlib.h>

#include "../hle.h"

#define AIM_MAX 100.0f

static int g_off = -1, g_log = -1;

// (the fraction of a step left over, one slot per player seen)
static struct { uint32_t pl; float frac; } g_carry[4];
static unsigned g_carry_next;

static float *carry_of(uint32_t pl, bool make) {
    for (int s = 0; s < 4; s++)
        if (g_carry[s].pl == pl) return &g_carry[s].frac;
    if (!make) return NULL;
    unsigned s = g_carry_next++ & 3;
    g_carry[s].pl = pl, g_carry[s].frac = 0;
    return &g_carry[s].frac;
}

// The aim after this update's step (aim: the hunter's aim, a whole number; add: the stick's step; pl: the player).
float ballista_aim_add(uint32_t pl, float aim, float add) {
    if (g_off < 0) {
        const char *e = getenv("MHGU_NO_BALLISTA");
        g_off = e && *e == '1';
        g_log = getenv("MHGU_BALLISTA_LOG") != NULL;
    }
    float step = LDF(pl + 0x1c);
    float to;
    if (g_off || !(step > 0.0f && step < 2.0f)) {
        to = aim + add;
    } else {
        float *frac = carry_of(pl, add != 0.0f);
        to = aim + add * step / 2.0f;
        if (frac) {
            to += *frac;
            *frac = (add == 0.0f || to >= AIM_MAX || to <= -AIM_MAX) ? 0.0f : to - truncf(to);
        }
    }
    if (g_log && add != 0.0f && getenv("MHGU_BALLISTA_LOG")[0] == '2')
        LOG("[ballista] %llu ms: step %.3f stick %+.3f aim %.0f -> %.2f\n", (unsigned long long)(plat_now_ns() / 1000000ull), step, add, aim, to);
    if (g_log) {
        static uint64_t t0;
        static float moved, steps;
        static int n;
        uint64_t now = plat_now_ns();
        float lim = to > AIM_MAX ? AIM_MAX : to < -AIM_MAX ? -AIM_MAX : to;
        moved += truncf(lim) - aim, steps += add, n++;
        if (!t0) t0 = now;
        if (now - t0 >= 1000000000ull) {
            LOG("[ballista] %d updates, step %.3f: aim %.0f, moved %+.0f a second (stick steps %+.1f)%s\n", n, step, truncf(lim),
                moved * 1e9f / (float)(now - t0), steps, g_off ? " (original)" : "");
            t0 = now, moved = steps = 0, n = 0;
        }
    }
    return to;
}
