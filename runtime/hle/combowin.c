// Two-button inputs (the Hunting Horn's X+A, the Lance's X+A+R...) at high frame rates. The player's input update
// (0x47ca28, every weapon) holds a press for a moment to see whether another button joins it: it sets bit 0 of the
// player's input bits (+0x1444) and a countdown (+0x1448 = 2.0, 0x47d558), takes 1.0 off the countdown each update
// (0x47ca84: `vmov.f32 s2, #-1.0`, then `vadd`) and gives the press on its own when it reaches 0. Two updates: 67 ms at
// the Switch's 30 updates a second, 17 ms at 120 fps, 8 ms at 240, so both buttons had to go down almost together.
// The patched constant takes s = step / 2 updates off instead (step: the engine's frame step in 60 fps frames, s = 1
// at 30 fps; at most 1, below 30 fps as the original): the window lasts 67 ms at any frame rate (tools/gen.py PATCHES,
// "Two-button input window"). [Controls] ComboInputWindow = Strict keeps 1.0 per update.
//
// Three buttons (R+X+A: the Lance's charge, the Gunlance's Wyvern's Fire) at high frame rates. The window ends on the
// second press and resolves what it has (0x47cb44): the third button had to come in that same update, 33 ms wide on
// the Switch and 7 ms at 150 fps, or R+X (a guard thrust) came out. The longer window made it worse: R pressed just
// before X and A used to be alone and held by then. And a mod that reports held buttons as pressed every update (Better
// Inputs, for its hold-to-repeat: the pad's new-press word, 0x5de064) ended every window after one update, and turned
// R held for a while + X into R+X at once. So for the local player, between 30 and any higher frame rate, in Lenient:
// combowin_begin (0x47ca38) gives the code that decides (up to 0x47cc58, combowin_end puts the word back) a corrected
// new-press word: R / ZR is new only when it really went down, a running window sees only real presses (a held button
// repeats once per window: 67 ms, as on the Switch), and a press that makes two of R, X and A, with the third not
// held, waits for it, one 30 fps update at most and with the window stopped. A lone press isn't delayed. And a button
// left over from a two-button input, when the other was let go first, doesn't repeat until it goes up: Better Inputs
// went on repeating X alone after X+A, which read as an X tap and, with R held, a poke instead of the charge.
//
// R / ZR with X or A (#557: the Charge Blade's R+X, sword to axe, gave a guard at 120 fps). The window doesn't cover R:
// the guard (and the other R-holds: the hold timer f_47e774, the weapons' mappers) reads R in the held word, so it
// starts in the update R goes down. R+X had to land in one update, as on the Switch, but that is 33 ms there and 4 ms
// at 240 fps: R a moment before X gave the guard and the guard's own morph (0010:011) instead of the Morph Slash
// (0010:006, R and X in one update). And with X a moment before R, the wait for A above kept R's press from the window
// while R was already held: the guard came up first, and no morph at all (at 30 fps X first by 67 ms still morphs). So
// combowin_pad (0x4a7b68, where the hunter's update has just copied the gameplay word into the player: held, held the
// update before, newly pressed) holds a new R back, from all three, for one 30 fps update at most, for X or A to join
// it: shown at once when they both are held (R+X+A), when one of the held-back buttons goes up (a tap: shown for one
// update), when another button goes down, or when the time is up. X or A pressed in the meantime is held back with it,
// so R+X comes out in one update, then R+X+A if A came too. A running window doesn't count down meanwhile. This wait
// replaces the one above for every pair with R (it was the one that let the guard in); X+A still waits for R there.
// Measured at 240 fps (scratch-i557, Guild Charge Blade, three tries each): R 8..33 ms before X gave the guard morph,
// X 8 or 17 ms before R a guard; at 30 fps R one update before X the guard morph, X first the Morph Slash. The cost: a
// lone R (a guard, the HBG's aim) comes 33 ms late, as it could on the Switch. Strict, 30 fps: as the game.
#include <stdlib.h>

#include "../config.h"
#include "../hle.h"

#define G_SYSTEM  0x2326764u  // engine system object *: +0x68 the frame step in 60 fps frames
#define G_OPTIONS 0x1a97f78u  // options object *: +0x446e 0: R is the modifier button, else ZR (0x85f93c)
#define PL_LOCAL  0x13ccu     // player: bit 0 the local player's
#define PL_HELD   0x13f4u     // player: u16 buttons held (the low half of +0x13fc)
#define PL_PREV   0x13f6u     // player: u16 buttons held the update before (the low half of +0x1400)
#define PL_NEW    0x13f8u     // player: u16 buttons newly pressed (the low half of +0x1404)
#define PL_HELD32 0x13fcu     // player: u32 the same three as the pad's button object has them (sPad +0x6b9c, +0x6ba0,
#define PL_PREV32 0x1400u     //   +0x6ba4: f_5de064's cur, prev, trig), copied by the hunter's update f_4a79cc
#define PL_NEW32  0x1404u
#define PL_FLAGS  0x1444u     // player: bit 0 a window is running, bits 13+ the presses it holds
#define PAD_R     0x40u
#define PAD_ZR    0x800u
#define PAD_FACE  0x1b0u      // A, B, X, Y
#define PAD_XA    0x120u
#define VBIT_WEAPON_R 0x8000u // the weapon R-action split from Dash (actions.h ACT_VBIT_WEAPON_R): no pad button
#define WAIT_STEP 2.0f        // the longest a press waits for the third button: one 30 fps update, in 60 fps frames

static _Thread_local bool g_stop;      // this update's window doesn't count down
static _Thread_local uint32_t g_pl;    // the player whose new-press word is changed until combowin_end ...
static _Thread_local uint16_t g_word;  // ... and the word
static _Thread_local uint32_t g_pad_stop;  // the player whose window this update's held-back R stops
static int g_log = -1;                     // MHGU_LOG_COMBOWIN=1: log R held back and each input resolved

static float frame_step(void) {
    uint32_t sys = LD32(G_SYSTEM);
    return sys ? LDF(sys + 0x68) : 0.0f;
}
static uint16_t r_role(void) {
    uint32_t opt = LD32(G_OPTIONS);
    return opt && LD8(opt + 0x446e) ? PAD_ZR : PAD_R;
}

void combowin_pad(uint32_t pl) {
    static uint32_t last_pl;
    static uint16_t last_real, last_shown;  // the held word the update before: as copied, and as shown
    static uint16_t held_back;
    static float waited;
    if (g_log < 0) g_log = getenv("MHGU_LOG_COMBOWIN") != NULL;
    g_pad_stop = 0;
    if (!(LD8(pl + PL_LOCAL) & 1)) return;
    uint16_t held = LD16(pl + PL_HELD);
    float step = frame_step();
    if (pl != last_pl || config_live_combo_window() == COMBO_STRICT || !(step > 0.0f && step < 2.0f)) {
        last_pl = pl, last_real = last_shown = held, held_back = 0, waited = 0.0f;
        return;
    }
    uint16_t rbits = r_role() | VBIT_WEAPON_R, three = rbits | PAD_XA;
    uint16_t press = held & ~last_real;  // (a real press: a mod's repeat is in the new-press word only)
    if (held_back) {
        held_back |= press & three;
        waited += step;
    } else if ((press & rbits) && (held & PAD_XA) != PAD_XA) {
        held_back = press & three;
        waited = 0.0f;
    }
    uint16_t shown = held;
    if (held_back) {
        const char *why = (held & PAD_XA) == PAD_XA ? "R+X+A" : (held_back & ~held) ? "let go" : (press & ~three) ? "other button"
                        : waited >= WAIT_STEP ? "time" : NULL;
        if (why) {
            if (g_log) LOG("[combowin] R held back %.1f frames, shown %x (%s)\n", waited, held_back, why);
            shown |= held_back;  // (one let go already: pressed for this update)
            held_back = 0;
        } else {
            shown &= ~held_back;
            g_pad_stop = pl;
        }
    }
    uint16_t m = (held ^ shown) | (last_real ^ last_shown);  // the bits shown otherwise, now or the update before
    if (m) {
        uint16_t prev = (LD16(pl + PL_PREV) & ~m) | (last_shown & m);
        uint16_t trig = (LD16(pl + PL_NEW) & ~m) | (shown & ~last_shown & m);
        ST16(pl + PL_HELD, (held & ~m) | (shown & m)), ST16(pl + PL_PREV, prev), ST16(pl + PL_NEW, trig);
        ST32(pl + PL_HELD32, (LD32(pl + PL_HELD32) & ~(uint32_t)m) | (shown & m));
        ST32(pl + PL_PREV32, (LD32(pl + PL_PREV32) & ~(uint32_t)m) | prev);
        ST32(pl + PL_NEW32, (LD32(pl + PL_NEW32) & ~(uint32_t)m) | (trig & m));
    }
    last_real = held, last_shown = shown;
}

void combowin_begin(uint32_t pl) {
    static uint32_t last_pl;
    static uint16_t last_held, waiting;  // (waiting: presses kept from the code that decides)
    static uint16_t combo, leftover;     // the buttons of the last input of two or more; those still held after it broke up
    static float waited;
    if (g_pad_stop == pl) g_stop = true;
    if (!(LD8(pl + PL_LOCAL) & 1)) return;
    uint32_t sys = LD32(G_SYSTEM);
    float step = sys ? LDF(sys + 0x68) : 0.0f;
    uint16_t held = LD16(pl + PL_HELD);
    if (pl != last_pl || config_live_combo_window() == COMBO_STRICT || !(step > 0.0f && step < 2.0f)) {
        last_pl = pl, last_held = held, waiting = 0, waited = 0.0f, combo = leftover = 0;
        return;
    }
    uint32_t opt = LD32(G_OPTIONS);
    uint16_t mod = opt && LD8(opt + 0x446e) ? PAD_ZR : PAD_R;
    uint16_t attack = mod | PAD_FACE, three = mod | PAD_XA;
    uint16_t word = LD16(pl + PL_NEW);
    uint32_t flags = LD32(pl + PL_FLAGS);
    uint16_t real = word & ~last_held;
    last_held = held;
    bool window = flags & 1;
    uint16_t saved = window ? (flags >> 13) & 0xfff : 0;
    uint16_t press = word & attack & (real | (uint16_t)~mod);
    if (window) press &= real;
    if (combo & ~held) leftover |= combo & held, combo = 0;
    leftover &= held;
    press &= real | (uint16_t)~leftover;
    if (waiting) {
        waiting |= real & three;
        waited += step;
        if (((held | saved | waiting) & three) == three || (real & attack & ~three) || (waiting & ~held) || waited >= WAIT_STEP) {
            press |= waiting;
            waiting = 0, waited = 0.0f;
        } else {
            press = 0;
            g_stop = true;
        }
    } else {
        uint16_t got = (saved | press) & three;  // (a pair with R waited in combowin_pad: only X+A waits here)
        if (__builtin_popcount(got) == 2 && !(got & mod) && (press & three & real) && !(press & ~three) && !(three & ~got & held)) {
            waiting = press;
            press = 0;
            g_stop = true;
        }
    }
    if (press && __builtin_popcount((saved | press) & attack) >= 2) combo = (saved | press) & attack;
    g_pl = pl, g_word = word;
    ST16(pl + PL_NEW, (word & ~attack) | press);
}

void combowin_end(uint32_t pl) {
    if (g_pl == pl) ST16(pl + PL_NEW, g_word);
    if (g_log > 0 && (LD8(pl + PL_LOCAL) & 1)) {  // (the input this update resolved: the bits live one update)
        uint32_t f = LD32(pl + PL_FLAGS);
        if (f & 0x4e6)
            LOG("[combowin] input %s%s%s%s%s%s\n", f & 0x400 ? "R+X+A " : "", f & 0x80 ? "R+X " : "", f & 0x40 ? "X+A " : "",
                f & 0x20 ? "R " : "", f & 2 ? "X " : "", f & 4 ? "A " : "");
    }
    g_pl = 0, g_stop = false;
}

float combowin_tick(void) {
    if (g_stop) return 0.0f;
    if (config_live_combo_window() == COMBO_STRICT) return 1.0f;
    uint32_t sys = LD32(G_SYSTEM);
    float s = sys ? LDF(sys + 0x68) * 0.5f : 1.0f;
    return s > 0.0f && s < 1.0f ? s : 1.0f;
}
