// A monster held in place for the update (issue #571: Khezu falls off the wall as soon as it clings at 144 fps).
// 0x2c0644 (monster) sets monster +0x13a0 to 1 (frames, 60 fps ones). The monster's motion update (0x271d6c) then holds
// its root motion for that update and counts the timer down by the monster's step (+0x1c, 2 at 30 fps): 1 - 2 and
// 1 - 1 end it in the same update, so at 30 and 60 fps it holds the update that set it. Its callers set it again every
// update while they want the hold (Khezu's wall cling, action 3:36: while its motion is before frame 3), so there it
// holds exactly the updates they ask for. Above 60 fps 1 frame outlasts the update: the hold goes on 1 - step frames
// after the last one asked for it (0.5 at 120 fps, 0.83 at 144, 0.75 at 240), and the root motion of those frames is
// lost. Khezu's slide from its leap onto the wall (68 a frame from motion frame ~3 to ~8.5: 340 at 60 and 120 fps)
// ended ~55 short at 144 fps, more than the 50 its wall test (0x2a62d4: the monster moved 50 into the wall and back)
// reaches, so the test failed every update and 8 frames later it dropped (request 41: action 10:178).
// Here, above 60 fps, the timer is the monster's step instead, so the hold ends with the update that set it, as at
// 30 and 60 fps. MHGU_NO_POSLOCK=1: the original.
#include <stdlib.h>

#include "../hle.h"

#define FN_HOLD   0x2c0644u   // (monster): monster +0x13a0 = 1
#define EN_HOLD   0x13a0u     // monster: the hold's frames left
#define EN_STEP   0x1cu       // monster: its step (the frame step x its speed)
#define G_SYSTEM  0x2326764u  // engine system object *: +0x68 the frame step in 60 fps frames

static void hold(Cpu *c) {
    uint32_t en = c->r[0];
    fnhook_call_original(c, FN_HOLD);
    uint32_t sys = LD32(G_SYSTEM);
    float step = sys ? LDF(sys + 0x68) : 1.0f, t = LDF(en + EN_STEP);
    if (step > 0.0f && step < 1.0f && t > 0.0f && t < 1.0f) STF(en + EN_HOLD, t);
}

void poslock_init(void) {
    if (getenv("MHGU_NO_POSLOCK") && *getenv("MHGU_NO_POSLOCK") == '1') return;
    fnhook_set(FN_HOLD, hle_register("poslock:hold", hold));
}
