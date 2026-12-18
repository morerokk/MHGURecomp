// Body pushes at high frame rates: hunters and monsters push each other apart where the 30 fps game does it.
//
// Every update the body-push pass (0x37c518, from the system's update) first clears each character's push (0x37c540:
// hunter +0x1040 vector, +0x1050 flag; monster status +0x530), then tests the bodies against each other: each hunter
// against each large monster (0x37c9d0 -> 0x37cf40: the hunter's sphere, radius 50, against the monster's body shapes)
// and other objects, hunters against hunters (0x37cbf0), monsters against monsters (0x37ce14). Where two overlap, the
// push is the whole overlap (the sum of the shape tests' directions at the deepest one's length), given to the lighter
// of the two by their weight classes (0x2aa278; 0x37f188 and its three twins), or half each. A hunter's push is added to
// its position in its next update (0x49c644). There is no frame step anywhere in it: it is a test of where the bodies
// are, once an update.
//
// So the 30 fps game samples the bodies' overlap 30 times a second, and a monster's body part that sweeps through a
// hunter in a few of its 2-frame steps (a spin, a tail) mostly passes by between two samples: the hunter is pushed on
// the one or two updates that catch it, by that overlap. At 240 fps the part moves an eighth as far between samples,
// the hunter is caught on every update of the sweep and pushed out by the little it moved, and so it is carried along
// with the part. Reported (issue #23, 2026-12-04, yuzu at 60 fps and this port at 120 fps against Boltreaver Astalos,
// move 7:160): attacks put the hunter far from where it stood, and rolling into a monster changes where the roll ends.
// Measured (scratch-push rig: Boltreaver Astalos, quest 41611, 7:160 forced 400 cm from the hunter): the hunter, hit and
// thrown (0040:25), was pushed 46-93 units in all at 30 fps (2 updates) and 240-1232 at 240 fps (up to 45 updates of
// 5-11 units while the spinning body kept meeting it in the air).
//
// Here, below a step of 2 (above 30 fps), the clearing runs every update, as the game's does, and the tests only on the
// updates that end one of the 30 fps game's 2-frame steps (the step summed over updates), so the bodies are sampled as
// on the Switch. In the updates between, a hunter walking or rolling into a monster can stand up to a 30 fps step deep
// in it before it is pushed out, as on the Switch between two of its frames. At 30 fps and below nothing changes.
// MHGU_NO_PUSHSTEP=1: the original; MHGU_LOG_PUSHSTEP=1: logs the passes run and skipped once a second.
#include <math.h>
#include <stdlib.h>

#include "../hle.h"

#define FN_PUSH_PASS  0x37c518u   // (system): the body-push pass, every update
#define FN_PUSH_CLEAR 0x37c540u   // (system): its first part: every character's push cleared
#define G_SYS         0x2326764u  // the engine's system object: +0x68 the step (60 fps frames)
#define SWITCH_STEP   2.0f
#define EPS           0.001f

static float g_t = SWITCH_STEP;  // the step summed since the last 30 fps update ended
static int g_log;
static unsigned g_ran, g_skipped;
static uint64_t g_log_ns;

static void pass(Cpu *c) {
    uint32_t sys = LD32(G_SYS);
    float step = sys ? LDF(sys + 0x68) : SWITCH_STEP;
    bool run = true;
    if (step > 0.0f && step < SWITCH_STEP - EPS) {
        g_t += step;
        run = g_t >= SWITCH_STEP - EPS;
        if (run) g_t = g_t >= 2 * SWITCH_STEP ? 0.0f : g_t - SWITCH_STEP;
    } else {
        g_t = 0.0f;
    }
    if (run) {
        g_ran++;
        fnhook_call_original(c, FN_PUSH_PASS);
    } else {
        g_skipped++;
        guest_call(c, FN_PUSH_CLEAR);
    }
    if (g_log) {
        uint64_t now = plat_now_ns();
        if (now - g_log_ns >= 1000000000ull) {
            LOG("[pushstep] %u passes run, %u skipped (step %.3f)\n", g_ran, g_skipped, (double)step);
            g_log_ns = now, g_ran = g_skipped = 0;
        }
    }
}

void pushstep_init(void) {
    const char *e = getenv("MHGU_NO_PUSHSTEP");
    if (e && *e == '1') return;
    e = getenv("MHGU_LOG_PUSHSTEP");
    g_log = e && *e == '1';
    fnhook_set(FN_PUSH_PASS, hle_register("pushstep:pass", pass));
}
