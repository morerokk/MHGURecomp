// Game-action rebinding, the game side (runtime/actions.h).
//
// The engine builds two views of the pad from one word (sFestaPad::update f_5ddf1c, once per frame): f_5de064 takes
// the pad's held word (r1) and calls a translator through the button object's vtable: f_5de4b0 for mb1 (the
// gameplay view: the Player copy, the town avatar, the camera) and f_5de4f8 for mb2 (the ~320 menu readers), and
// derives cur / prev / trig / rel from what comes back. Both are pure functions of r1, so they are hooked: r1 becomes
// act_view(), the original runs, and the engine's own edge logic sees the rebound word (chords and combos come out
// right for free). The hooks are installed only with [Actions] Enable=1.
//
// The actions come from the host (runtime/hle/input.c): the set active when the game polled the pad this frame.
// The context (field / town / menu) and the weapon class come from the engine's own code running: the player's
// update f_4a79cc, the town avatar's f_48d1f0, and the 15 class mappers ([[player]+0x22C], one per weapon type).
// The gameplay word is built for one of: a hunt with the weapon out (A is AttackA), a hunt with it away (A is
// Interact), a town (the Town* actions).
//
// Pointer feed (Pointer=1, runtime-only probe P1 of the research): before f_5de064 the host's pointer is written to
// sPad+0x68DC / +0x68E0 and the pad's held word gets bit 24 while it is down; f_5de064 copies both into the button
// object's pointer block, and the 21 UI readers of that block (if any of them does anything) see a mouse.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../actions.h"
#include "../config.h"
#include "../hle.h"
#include "input.h"
#include "input_view.h"

#define FN_MB_UPDATE   0x5de064u  // (button object) cur / prev / trig / rel and the pointer block from the pad's word
#define FN_TR_MB1      0x5de4b0u  // (button object, r1 = engine word) -> the gameplay word
#define FN_TR_MB2      0x5de4f8u  // (button object, r1 = engine word) -> the menu word
#define FN_HUNT_MENU   0x86eeecu  // the hunt's pause menu handler: runs every update of a hunt except while the pause menu
                                  // (and what it opens: the item pouch...) is open. Measured in quest 101: 3 of 3 samples
                                  // idle, 0 of 3 in the Plus menu and in the pouch, 3 of 3 again once closed
#define HUNT_MENU_STALE_NS 300000000ull
#define FN_PLAYER      0x4a79ccu  // the hunter's update (r0 = the player)
#define FN_TOWN        0x48d1f0u  // the town avatar's update
#define FN_TOWN_PAD    0x992728u  // the town avatar's controls: its shortcuts (X World Map, Y Hunter Search, Plus / Minus)
                                  // are read from the MENU word's pressed bits (sPad+0x6bfc), not the gameplay word's
#define FN_PL_IS_LOCAL 0x47bcd0u  // (player) 1: ours
#define FN_KC_R        0x85f93cu  // () the R-role mask the game tests: R (mb1 0x40), or ZR (0x800) with the second Control Type
#define FN_PAD_INDEX   0xdad28cu  // (sPad) the index of the pad slot in use
#define G_SPAD         0x1a3cbfcu // GOT entry: **sPad
#define G_OPTIONS      0x1a97f78u // options object *
#define OPT_DASH_ROLE  0x446eu    // byte: 0 R is the dash button, else ZR
#define MB1_OFF        0x6b98u    // button objects inside sPad
#define MB2_OFF        0x6bf0u
#define PAD_STRIDE     0xb50u
#define PAD_HELD       0x1d0u
#define PAD_PTR_X      0x68dcu
#define PAD_PTR_Y      0x68e0u
#define STICK_L_DIRS   0xf0000u   // the left stick pushed past half way, in the engine word (INPUTS-MASTER B.1)
#define PL_ACT_ST      0x2506u    // u16: the hunter's current action (act_st, act_no; hle/movelog.c): act_st 0x10 a
#define PL_ACT_NO      0x250au    // weapon move, 1 a common one
#define PL_DRAWN       0x114cu    // u8: 1 the weapon is out, 0 put away (constant over idle, walk, roll and attacks of
                                  // either state: compared in memory snapshots of a Hammer hunt, 2026-11-10)
#define PL_TARGET      0x32b4u    // u32: the category of the interactable the hunter stands by (0: none). Found by
                                  // diffing memory snapshots by the supply box, beds, NPCs and gather points: the same
                                  // value at every gather point (1), the boxes 5 and 9, a bed 8, an NPC 13, 0 at a wall
                                  // (actions.c ConfirmTargets, the confirm key)
#define VF_BAR_OPEN    0x25cu     // vfunc (player, 1) 1: the item bar is open (L held; hle/itembar.c)
#define PL_LOCAL_FLAG  0x13ccu    // u8: bit 0 the local player's (hle/combowin.c)
// The Hunter Arts (pl_no_input): the hunter's update f_4a79cc copies the gameplay word's cur / trig into the player
// (+0x13f4...), then f_47eccc (at 0x4a7b7c) wipes that copy while the game takes no hunt input (a menu open, the map...;
// it also clears request 6, `bl 0x485ec4` returning to 0x47ee08), then a switch on the Control Type turns the Art's
// buttons into a request: f_485ea0(pl, 0x40 + n) at 0x4a7cfc, bit n of +0x143c, which the Art's code takes up if the Art
// can be used. Before all that, with the quest in state 5 (f_5a5ed0(quest, 5), quest +0x50), the input and the
// requests are cleared.
#define PL_ART_REQ     0x143cu    // u32: bits 0..2, Hunter Art 1..3 asked for
#define FN_PL_NO_INPUT 0x47ecccu  // (player) the copy wiped while the hunt takes no input
#define PL_NO_INPUT_LR 0x4a7b80u  // (its call in the hunter's update)
#define FN_REQ_CLEAR   0x485ec4u  // (player, request) clear a request bit
#define REQ_CLEAR_WIPE_LR 0x47ee08u  // (the one in the wipe)
#define FN_QUEST_STATE 0x5a5ed0u  // (quest, kind) 1: the quest's state +0x50 is of that kind
#define G_QUEST        0x1a38d28u // GOT entry: *quest (as the update reads it)
#define CLS_PROWLER    14        // (no weapon to put away: its A button attacks and gathers)
// SprintSheathes and Sheathe (docs/GAME-ACTIONS.md). f_47ca28 sets the hunter's logical keys, the command tables start
// moves from them. A Y press holds 0xd / 0xe (sheathe 0001:002, walking 0001:003) and, in any style, 0x5c. Valor's
// tables have no 0xd / 0xe sheathe: they start the Valor sheathe stance (0001:276, about 2.2 s) on held 0x5c, and only
// they read it (Valor's Sword and Shield not even that: its own mapper's key, so a Valor hunter still idle or walking
// after the keys gets the stance started directly). The stance then plays out as after a Y tap, the shortest Valor
// sheathe real inputs give (holding Y into 0001:277 and letting go is ~0.06 s shorter, not worth faking a held Y).
// SheatheRun asks for the same sheathe, and holds the stance while its input is held: the stance's state function reads
// one key for that, 0x56 (0x4e2950 as it starts, 0x4e29fc in each update), which f_47ca28 raises in every update Y is not
// held; the first one seen lets the stance go on to the sheathe. Kept down, with the keys a held Y holds (0x55, 0x5b,
// 0x5c; the Sword and Shield's own 0x27), the stance stays, and starts again after a move out of it, when the tables allow
// it, as it does with Y held.
#define FN_PL_INPUT    0x47ca28u  // (player) input update: logical keys from the buttons
#define FN_DO_ACTION   0x4ab670u  // (player, act_st, act_no, act_param): start a player action (as hle/movelog.c)
#define PL_KEYS_HELD   0x1414u    // u32[4]: held logical keys
#define KEY_SHEATHE    0xdu       // standing sheathe
#define KEY_SHEATHE_MV 0xeu       // walking sheathe (stick pushed)
#define PL_INPUT_FLAGS 0x2500u
#define INPUT_FLAG_SHEATHE 0x20000u  // set by the game on a Y press, kept while Y is held: its condition for key 0x5c
#define KEY_VALOR      0x5cu      // Valor sheathe stance
#define KEY_Y_HELD     0x55u      // held with Y (L3 too, where that sheathes)
#define KEY_Y_HELD2    0x5bu      // held with Y
#define KEY_SNS_VALOR  0x27u      // the Sword and Shield's own (pressed set): its mapper raises it in every update Y is held
                                  // without the guard (0x13698b8)
#define CLS_SNS        1
#define PL_KEYS_NEW    0x1424u    // u32[4]: pressed logical keys
#define PL_WORD_HELD   0x13f4u    // u16: the hunter's copy of the gameplay word
#define KEY_Y_UP       0x56u      // held while Y is not: ends the Valor stance's hold
#define PL_ACT_ST      0x2506u    // u16 act_st, then u16 act_no at +0x250a: the current action
#define PL_ACT_NO      0x250au
#define ACT_SHEATHE_STAND 2u      // 0001:002 standing sheathe
#define ACT_SHEATHE_WALK  3u      // 0001:003 walking sheathe
#define ACT_VALOR_STANCE  276u    // 0001:276 Valor sheathe stance (2.2 s standing; 1.6 s, then 0002:047, moving)
#define PL_WEAPON_INFO 0x13c4u    // *: the hunter's equipment info
#define INFO_STYLE     0x4d9u     // u8 there: the hunting style, 0 Guild .. 5 Valor (the _m<style> archives; f_6d0788
#define STYLE_VALOR    5u         // checks it is <= 5 and tells 2 / 3 apart; 5 on the Valor saves here)
// ChordRXA (docs/GAME-ACTIONS.md). f_47ca28's two-button window resolves R + X + A pressed together into bit 0x400 of the
// player's input bits (+0x1444; 0x80 is R + X, 0x40 X + A, bit 0 a window running) in one update, and in that update
// holds logical keys 0xf, 0x10, 0x12 and 0x13 for it (0x47d3a4; R + X gives only 0xf and 0x10: 0x12 / 0x13 are what
// make it R + X + A, also when R is held and X + A comes). The class mappers then read the bit: the Lance's raises its
// charge key (0x13775ac), the Hammer's another (0x136f48c). The next update clears bits 1..12 (0x47d524).
#define PL_INPUT_BITS  0x1444u
#define BITS_WINDOW    0x1u
#define BITS_RXA       0x400u
static const uint8_t rxa_keys[] = {0xf, 0x10, 0x12, 0x13};

// The callers of the R-role getter (return addresses; f_XXXXXX = main + 0x200000) that are the weapon's R-action
// (guard, charge, aim, special), found with the PadRemap mod (getter log + play) and the research's P16: the
// 15 weapon mappers and their state functions, and these sites of the input update (f_47ca28 builds the intent word,
// f_4a79cc converts the events). The dash tests (f_47ca28 +0x80 .. +0x1fc) are not here. Nor is f_47e774, the R-role
// hold timer (+0x144c, the HBG's quick aim...): it doesn't test the mask, it compares it with 0x40 to pick R's or ZR's
// bit from a table, so the virtual bit read as ZR there and the timer never ran; it gets the real mask and reads the
// held word as the weapon sees it (input_view_weapon_held, tools/gen.py PATCHES).
static const uint32_t kcr_weapon_sites[] = {0x4a7bb0, 0x47d480, 0x47d508, 0x47d530, 0x47d564, 0x47cc58, 0x47d2fc, 0x47d3f8};
#define MAPPER_LO 0x1360000u  // the weapon classes' code: mappers and states of the 15 classes
#define MAPPER_HI 0x13f0000u
static const uint32_t mappers[ACT_WEAPONS] = {0x1360058, 0x1369554, 0x136f404, 0x137731c, 0x137eb58, 0x138c920, 0x1399114,
                                              0x13a03a8, 0x13aa60c, 0x13b1dc8, 0x13baef0, 0x13c2d54, 0x13cbd88, 0x13d42b0,
                                              0x13e426c};

static ActSnap g_snap;          // latched at the first f_5de064 of a frame
static int g_var;               // weapon variant: 0 none seen, 1..15 the class + 1
static uint64_t g_frame;        // frames the pad was updated
static uint64_t g_var_frame, g_pl_frame, g_town_frame;
static volatile bool g_dash_zr;
static volatile int g_weapon_pub = -1;
static uint32_t g_act_st, g_act_no, g_player;
static bool g_drawn;
static uint32_t g_target_class;      // the interactable's category, held a few frames (the prompt flickers at the edge)
static uint64_t g_target_frame;
static uint32_t g_bar_raw;
static bool g_bar;              // the item bar was open at the hunter's last update
static uint32_t g_arts;         // the Hunter Art actions held at the hunter's last update (bits 0..2)
static int g_view;              // the context the gameplay word was last built for
static bool g_log;
static uint32_t g_in[2], g_out[2];  // the words last given to / from the translators of each view
static bool g_menus, g_pointer;
static bool g_split;           // Dash and the weapon R-action are two inputs: the getter answers the virtual bit to weapon callers
static bool g_kclog;           // MHGU_ACTION_KCLOG=1: log each return address the R-role getter is called from (once)
static uint32_t g_kc_seen[256];
static uint32_t g_kc_real = 0x40;  // the R-role getter's own answer (R 0x40, or ZR 0x800 with the second Control Type)
static int g_kc_n;
static bool g_on;      // the layer is on this frame ([Actions] Enable; the settings menu can turn it on and off)
static volatile uint64_t g_hunt_menu_ns;  // when that handler last ran (0: not in this hunt yet)
static uint64_t g_sheathe_frame;  // frame of a pending sheathe press (0: none)
static int g_sheathe_by = ACT_DASH;  // ... the action it is from: Sheathe, SheatheRun or Dash (SprintSheathes)
static bool g_sheathe_held;       // ... its input held at the last gameplay translation
static bool g_run_held;           // SheatheRun's input held at the last gameplay translation
static bool g_stance_hold;        // SheatheRun was pressed with a Valor hunter's weapon out and is held since
static bool g_hooked;  // the hooks are in (from the first time it was on)

static bool sane(uint32_t a) { return a >= 0x08000000u && a < 0xF0000000u && !(a & 3); }

static uint32_t call4(Cpu *c, uint32_t fn, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    uint32_t saved[16];
    for (int i = 0; i < 16; i++) saved[i] = c->r[i];
    c->r[0] = r0, c->r[1] = r1, c->r[2] = r2, c->r[3] = r3;
    guest_call(c, fn);
    uint32_t v = c->r[0];
    for (int i = 0; i < 16; i++) c->r[i] = saved[i];
    return v;
}
static uint32_t call(Cpu *c, uint32_t fn, uint32_t r0, uint32_t r1, uint32_t r2) {
    return call4(c, fn, r0, r1, r2, c->r[3]);
}

static uint32_t spad(void) {
    uint32_t g = LD32(G_SPAD);  // (the address of the global that holds sPad: in the image)
    if (!g || (g & 3)) return 0;
    uint32_t p = LD32(g);
    return sane(p) ? p : 0;
}

bool input_view_dash_zr(void) { return g_dash_zr; }
int input_view_weapon(void) { return g_weapon_pub; }
const char *input_view_context(void) {
    if (g_frame - g_pl_frame <= 3 && g_pl_frame) return "FIELD";
    if (g_frame - g_town_frame <= 3 && g_town_frame) return "TOWN";
    return "MENU";
}
static const char *view_tag(int view) {
    return view == ACT_VIEW_MB1 ? "hunt, weapon out" : view == ACT_VIEW_SHEATHED ? "hunt, weapon away" : view == ACT_VIEW_TOWN ? "town" : "hunt";
}
void input_view_status(void) {
    ActMask act = g_snap.hold[g_var] | g_snap.pulse[g_var];
    char names[400] = "";
    for (int i = 0; i < ACT_COUNT; i++)
        if (act >> i & 1) snprintf(names + strlen(names), sizeof names - strlen(names), "%s ", act_name(i));
    LOG("[actions] frame %llu ctx %s (%s) weapon %d (%s) player %08x act %x:%x %s dash %s active: %s\n",
        (unsigned long long)g_frame, input_view_context(), view_tag(g_view), g_weapon_pub,
        g_weapon_pub >= 0 ? act_weapon_name(g_weapon_pub) : "-", g_player, g_act_st, g_act_no, g_drawn ? "drawn" : "sheathed",
        g_dash_zr ? "ZR" : "R", names);
}

// ---- context and weapon
static void player_update(Cpu *c) {
    uint32_t pl = c->r[0];
    if (sane(pl) && call(c, FN_PL_IS_LOCAL, pl, 0, 0) == 1) {
        g_pl_frame = g_frame;
        g_player = pl, g_act_st = LD16(pl + PL_ACT_ST), g_act_no = LD16(pl + PL_ACT_NO);
        g_drawn = LD8(pl + PL_DRAWN) != 0;
        // (0: nothing to interact with; kept a few frames so a prompt at the edge of its range does not flicker)
        uint32_t cls = LD32(pl + PL_TARGET);
        if (cls) g_target_class = cls, g_target_frame = g_frame;
        else if (!g_target_frame || g_frame - g_target_frame > 3) g_target_class = 0;
        act_set_target(g_target_class);
        // (TargetLog=1: one line per change, the way ConfirmTargets is filled in: walk up to each kind of interactable
        //  once and the log has its number)
        static uint32_t logged;
        if (act_target_log() && g_target_class != logged) LOG("[target] category %u\n", g_target_class), logged = g_target_class;
        uint32_t vt = LD32(pl), fn = vt ? LD32(vt + VF_BAR_OPEN) : 0;  // (vtables are in main's image, below the heap: not sane())
        g_bar_raw = fn ? call(c, fn, pl, 1, 0) : 0;
        g_bar = (g_bar_raw & 0xff) != 0;
    }
    fnhook_call_next(c, FN_PLAYER);
}
// The Arts' own keys (HunterArtKeys): a new press asks for that Art as the Control Type's buttons do, by its request
// bit, where the update has just decided whether the hunt takes input (wiped: a menu open...; or the quest's state 5
// check: then the press is dropped, as the buttons would be). No button is pressed, so an Art that can't be used now
// does nothing (the buttons did: A alone attacked or rolled). Checked in quest 101 with types 0-3: each key starts its
// Art, nothing with an empty gauge or with the start menu open (2026-11-24)
static uint32_t g_wiped;  // the player whose input the wipe cleared, this call
static void req_clear(Cpu *c) {
    if (c->r[14] == REQ_CLEAR_WIPE_LR) g_wiped = c->r[0];
    fnhook_call_next(c, FN_REQ_CLEAR);
}
static void pl_no_input(Cpu *c) {
    uint32_t pl = c->r[0];
    bool ours = c->r[14] == PL_NO_INPUT_LR && pl == g_player && g_pl_frame == g_frame && act_art_keys();
    g_wiped = 0;
    fnhook_call_next(c, FN_PL_NO_INPUT);
    if (!ours) return;
    uint32_t arts = (uint32_t)((g_snap.hold[g_var] | g_snap.pulse[g_var]) >> ACT_ART1) & 7u, fresh = arts & ~g_arts;
    g_arts = arts;
    if (!fresh || g_wiped == pl) return;
    uint32_t q = LD32(G_QUEST);
    if (q && sane(LD32(q)) && call(c, FN_QUEST_STATE, LD32(q), 5, 0) == 1) return;
    ST32(pl + PL_ART_REQ, LD32(pl + PL_ART_REQ) | fresh);
}
static void key_held(uint32_t pl, uint32_t key, bool on) {
    uint32_t a = pl + PL_KEYS_HELD + (key >> 5) * 4, bit = 1u << (key & 31);
    ST32(a, on ? LD32(a) | bit : LD32(a) & ~bit);
}
static bool g_sheathe_wait;    // asking each update until a sheathe starts (after a move's recovery), while held
static uint64_t g_sheathe_asked;  // the update the keys were last raised in (0: none)
static uint64_t g_rxa_frame;   // frame of a pending ChordRXA press (0: none)
// ChordRXA: what f_47ca28 leaves when it reads R + X + A, without the buttons: the bit for the mapper that runs next and
// the four keys, for this one update (as the buttons: a move that takes no input now lets it go). A window a real press
// opened is closed: left running it would keep the bit for another update. Dropped where a button press would be.
static void chord_rxa(Cpu *c, uint32_t pl) {
    bool fresh = g_frame - g_rxa_frame <= 1;
    g_rxa_frame = 0;
    if (!fresh || g_wiped == pl || g_bar) return;
    uint32_t q = LD32(G_QUEST);
    if (q && sane(LD32(q)) && call(c, FN_QUEST_STATE, LD32(q), 5, 0) == 1) return;
    ST32(pl + PL_INPUT_BITS, (LD32(pl + PL_INPUT_BITS) & ~BITS_WINDOW) | BITS_RXA);
    for (unsigned i = 0; i < sizeof rxa_keys; i++) key_held(pl, rxa_keys[i], true);
    if (g_log)
        LOG("[actions] f%llu R+X+A (weapon %s)\n", (unsigned long long)g_frame, LD8(pl + PL_DRAWN) ? "out" : "away");
}
// SprintSheathes and the Sheathe action: the sheathe keys a Y press gives, without Y (in Valor the stance, played out
// as after a Y tap; with SheatheRun held, held). Dropped where a button press would be: input wiped, quest state 5,
// weapon away, bar open.
static bool valor_hunter(uint32_t pl) {
    uint32_t info = LD32(pl + PL_WEAPON_INFO);
    return sane(info) && LD8(info + INFO_STYLE) == STYLE_VALOR;
}
static void pl_input(Cpu *c) {
    uint32_t pl = c->r[0];
    fnhook_call_next(c, FN_PL_INPUT);
    if (!g_on) g_sheathe_frame = 0, g_sheathe_wait = false, g_sheathe_asked = 0, g_rxa_frame = 0, g_stance_hold = false;  // (no translator)
    if (pl != g_player || g_pl_frame != g_frame) return;
    if (g_rxa_frame) chord_rxa(c, pl);
    if (!g_sheathe_frame && !g_sheathe_wait && !g_sheathe_asked && !g_stance_hold) return;
    bool blocked = g_wiped == pl, drawn = LD8(pl + PL_DRAWN) != 0;
    if (!blocked) {
        uint32_t q = LD32(G_QUEST);
        blocked = q && sane(LD32(q)) && call(c, FN_QUEST_STATE, LD32(q), 5, 0) == 1;
    }
    if (blocked || !drawn || !g_run_held) g_stance_hold = false;  // (the bar opened in the stance does not end it, as with Y)
    blocked |= g_bar;
    uint32_t st = LD16(pl + PL_ACT_ST) & 0x7fff, no = LD16(pl + PL_ACT_NO);
    if (g_sheathe_asked) {  // (what the keys of the last update started)
        bool ours = g_frame - g_sheathe_asked <= 1;
        g_sheathe_asked = 0;
        // A Valor hunter still drawn and idle or walking: nothing started, a table with no stance on these keys (Valor's
        // Sword and Shield starts it from a key of its own mapper). The stance then, as a Y tap gives it.
        bool neutral = (st == 1 || st == 2) && no == 0 && g_sheathe_wait;  // (0001:000 idle, 0002:000 walking)
        if (ours && neutral && !blocked && drawn && valor_hunter(pl)) {
            call4(c, FN_DO_ACTION, pl, 1, ACT_VALOR_STANCE, 0);
            if (g_log) LOG("[actions] f%llu no sheathe -> 0001:%03u\n", (unsigned long long)g_frame, ACT_VALOR_STANCE);
            g_sheathe_wait = false;
        }
    }
    if (g_sheathe_wait) {
        bool started = st == 1 && (no == ACT_SHEATHE_STAND || no == ACT_SHEATHE_WALK || no == ACT_VALOR_STANCE);
        g_sheathe_wait = !started && !blocked && drawn && g_sheathe_held;
    }
    if (g_sheathe_frame) {
        bool fresh = g_frame - g_sheathe_frame <= 1;
        g_sheathe_frame = 0;
        if (fresh && !blocked && drawn) {
            g_sheathe_wait = true;
            if (g_sheathe_by == ACT_SHEATHE_RUN && g_run_held) g_stance_hold = valor_hunter(pl);
            if (g_log)
                LOG("[actions] f%llu %s sheathe%s\n", (unsigned long long)g_frame,
                    g_sheathe_by == ACT_SHEATHE ? "key" : g_sheathe_by == ACT_SHEATHE_RUN ? "run" : "sprint", g_stance_hold ? ", stance held" : "");
        }
    }
    if (g_sheathe_wait) {  // (0xd / 0xe for the tables of every style but Valor, 0x5c for Valor's: as a Y press)
        key_held(pl, KEY_SHEATHE, true);
        key_held(pl, KEY_SHEATHE_MV, true);
        key_held(pl, KEY_VALOR, true);
        ST32(pl + PL_INPUT_FLAGS, LD32(pl + PL_INPUT_FLAGS) | INPUT_FLAG_SHEATHE);
        g_sheathe_asked = g_frame;
    }
    if (g_stance_hold) {  // (what f_47ca28 leaves in the updates after a Y press while Y is held)
        key_held(pl, KEY_Y_UP, false);
        key_held(pl, KEY_Y_HELD, true);
        key_held(pl, KEY_Y_HELD2, true);
        key_held(pl, KEY_VALOR, true);
        ST32(pl + PL_INPUT_FLAGS, LD32(pl + PL_INPUT_FLAGS) | INPUT_FLAG_SHEATHE);
        uint32_t guard = g_split ? ACT_VBIT_WEAPON_R : g_kc_real, keys = pl + PL_KEYS_NEW + (KEY_SNS_VALOR >> 5) * 4;
        if (g_weapon_pub == CLS_SNS && !(LD16(pl + PL_WORD_HELD) & guard)) ST32(keys, LD32(keys) | 1u << (KEY_SNS_VALOR & 31));
    }
}
static void town_update(Cpu *c) {
    g_town_frame = g_frame;
    fnhook_call_next(c, FN_TOWN);
}
static void mapper_seen(Cpu *c, int cls, uint32_t fn) {
    uint32_t pl = c->r[0];
    if (sane(pl) && call(c, FN_PL_IS_LOCAL, pl, 0, 0) == 1) g_var = cls + 1, g_var_frame = g_frame, g_weapon_pub = cls;
    fnhook_call_next(c, fn);
}
#define MAPPER(n) static void mapper##n(Cpu *c) { mapper_seen(c, n, mappers[n]); }
MAPPER(0) MAPPER(1) MAPPER(2) MAPPER(3) MAPPER(4) MAPPER(5) MAPPER(6) MAPPER(7) MAPPER(8) MAPPER(9) MAPPER(10) MAPPER(11)
MAPPER(12) MAPPER(13) MAPPER(14)
static const HostFn mapper_fn[ACT_WEAPONS] = {mapper0, mapper1, mapper2, mapper3, mapper4, mapper5, mapper6, mapper7,
                                              mapper8, mapper9, mapper10, mapper11, mapper12, mapper13, mapper14};

// ---- the pad update: once per frame (the first of its two f_5de064 calls, mb1), latch the actions
static void mb_update(Cpu *c) {
    uint32_t mb = c->r[0], sp = spad();
    bool first = sp && mb == sp + MB1_OFF;
    if (first) {
        // (the settings menu's Save replaces the profile from the UI thread, unlocked to this one: only these flags are
        // read, and a frame with the old ones is harmless)
        const ActProfile *p = act_profile();
        g_on = act_enabled(), g_menus = p->menus, g_log = p->log, g_pointer = p->pointer;
        g_split = act_split();
    }
    if (!g_on) {  // (turned off in the settings menu: the game reads the pad as it is)
        fnhook_call_next(c, FN_MB_UPDATE);
        return;
    }
    if (first) {
        g_frame++;
        input_act_latch(&g_snap);
        if (g_var && g_frame - g_var_frame > 3) g_var = 0, g_weapon_pub = -1;  // (no hunter for a while)
        if (g_target_class && (!g_pl_frame || g_frame - g_pl_frame > 3)) g_target_class = 0, act_set_target(0);
        uint32_t opt = LD32(G_OPTIONS);
        g_dash_zr = sane(opt) && LD8(opt + OPT_DASH_ROLE) != 0;
    }
    if (g_pointer && sp && g_snap.ptr_valid) {
        uint32_t idx = call(c, FN_PAD_INDEX, sp, 0, 0);
        if (idx < 8) {
            ST32(sp + PAD_PTR_X, (uint32_t)g_snap.ptr_x);
            ST32(sp + PAD_PTR_Y, (uint32_t)g_snap.ptr_y);
            uint32_t held = sp + idx * PAD_STRIDE + PAD_HELD;
            if (g_snap.ptr_down) ST32(held, LD32(held) | 0x1000000u);
        }
    }
    fnhook_call_next(c, FN_MB_UPDATE);
    if (g_log && first) {
        LOG("[actions] f%llu %s w%d mb1 in %08x out %08x cur %08x | mb2 in %08x out %08x cur %08x | act %llx:%016llx v%d st %x:%x lock %x bar %x\n",
            (unsigned long long)g_frame, input_view_context(), g_weapon_pub, g_in[0], g_out[0], LD32(mb + 4), g_in[1],
            g_out[1], LD32(sp + MB2_OFF + 4), (unsigned long long)((g_snap.hold[g_var] | g_snap.pulse[g_var]) >> 64),
            (unsigned long long)(g_snap.hold[g_var] | g_snap.pulse[g_var]), g_view, g_act_st, g_act_no,
            g_player ? LD32(g_player + 0x2540) : 0, g_bar_raw);
    }
}

// ---- the translators
// The hunter's action right now (the player's own fields: not the copy taken when its update began)
static uint32_t live_action(void) { return g_player ? ((uint32_t)LD16(g_player + PL_ACT_ST) << 16 | LD16(g_player + PL_ACT_NO)) : 0; }
static void tr_view(Cpu *c, int view, int slot, uint32_t fn) {
    uint32_t in = c->r[1];
    ActMask active = g_snap.hold[g_var] | g_snap.pulse[g_var];
    bool bar = g_bar && g_pl_frame && g_frame - g_pl_frame <= 3 && view != ACT_VIEW_MB2 && view != ACT_VIEW_TOWN;
    if (bar) view |= ACT_VIEW_BAR;  // (the bar's own state: A and B are the bar's, whatever else is bound to them)
    if (view == ACT_VIEW_SHEATHED) {  // an input for Interact and for other hunt actions: Interact first (actions.h)
        static ActGate gate;
        static uint32_t base;
        static bool moving;  // the press began with the left stick pushed: the roll wins at once, nothing is tried first
        uint32_t now = live_action();
        ActMask share = act_interact_share(g_var);
        bool amb = (active >> ACT_INTERACT & 1) && (active & share);
        if (!amb) moving = false;
        else if (!gate.phase) moving = (in & STICK_L_DIRS) != 0;
        if (moving && amb) active &= ~ACT_BIT(ACT_INTERACT);  // (standing still, Interact goes first and only the crouch waits)
        else {
            if (!gate.phase) base = now;
            bool changed = now != base && (now >> 16 & 0x10) == 0;  // (a weapon move is not an interaction)
            active = act_gate(&gate, active, share, changed, g_frame, act_shared_frames());
        }
    }
    uint32_t out = act_view(view, in, active, g_dash_zr);  // (the Hunter Arts' keys press nothing: pl_no_input)
    if (slot == 0) {  // (SprintSheathes, Sheathe and SheatheRun: pl_input raises it)
        static ActSprintSheathe sprint;
        static ActSheatheKey key, run;
        if (act_sprint_sheathe(&sprint, view, active, g_frame)) g_sheathe_frame = g_frame, g_sheathe_by = ACT_DASH;
        if (act_sheathe_key(&key, view, active, g_frame)) g_sheathe_frame = g_frame, g_sheathe_by = ACT_SHEATHE;
        if (act_sheathe_run_key(&run, view, active, g_frame)) g_sheathe_frame = g_frame, g_sheathe_by = ACT_SHEATHE_RUN;
        static ActSheatheKey rxa;  // (ChordRXA: pl_input sets what the game does for it)
        if (act_chord_rxa(&rxa, view, active, g_frame)) g_rxa_frame = g_frame;
        g_sheathe_held = view != ACT_VIEW_TOWN && (active >> g_sheathe_by & 1);
        g_run_held = view != ACT_VIEW_TOWN && (active >> ACT_SHEATHE_RUN & 1);
    }
    g_in[slot] = in, g_out[slot] = out;
    c->r[1] = out;
    fnhook_call_next(c, fn);
    // the weapon's R-action, apart from Dash: a bit no pad button gives, in the gameplay word the hunter reads
    if (view != ACT_VIEW_MB2 && view != ACT_VIEW_TOWN) c->r[0] |= act_virtual_bits(active);
}
// The context of the gameplay word: a hunter updated in the last frames (weapon out or away; the Prowler has neither),
// else the town avatar, else no one (a screen that reads the gameplay word with nobody playing: the hunt's actions)
static int gameplay_view(void) {
    if (g_pl_frame && g_frame - g_pl_frame <= 3)
        return g_weapon_pub == CLS_PROWLER ? ACT_VIEW_HUNT_ANY : g_drawn ? ACT_VIEW_MB1 : ACT_VIEW_SHEATHED;
    if (g_town_frame && g_frame - g_town_frame <= 3) return ACT_VIEW_TOWN;
    return ACT_VIEW_HUNT_ANY;
}
// The town avatar's controls read some buttons from the menu word (its shortcuts: X World Map, Y Hunter Search) and the
// rest from the gameplay word. The menu word the town's actions would give is kept beside the real one (tr_mb2: the
// menu translator f_5de4f8 only adds the left stick's directions to the D-pad bits), and for this call the menu word's
// buttons that the town's actions own are those; it is put back right after, so the menus never see them.
static uint32_t g_town_mw, g_town_mw_prev;  // (game thread)
static uint32_t menu_word_of(uint32_t ew) { return ew | ((ew >> 16) & 0xf0u); }
static void town_pad(Cpu *c) {
    uint32_t sp = spad();
    if (!g_on || !sp || gameplay_view() != ACT_VIEW_TOWN) {
        fnhook_call_next(c, FN_TOWN_PAD);
        return;
    }
    uint32_t m = act_view_managed(ACT_VIEW_TOWN, g_dash_zr), saved[4];
    uint32_t mine[4] = {g_town_mw, g_town_mw_prev, g_town_mw & ~g_town_mw_prev, g_town_mw_prev & ~g_town_mw};
    for (int k = 0; k < 4; k++) {  // cur, prev, pressed, released (+4 .. +0x10)
        uint32_t a = sp + MB2_OFF + 4 + 4 * k;
        saved[k] = LD32(a);
        ST32(a, (saved[k] & ~m) | (mine[k] & m));
    }
    fnhook_call_next(c, FN_TOWN_PAD);
    for (int k = 0; k < 4; k++) ST32(sp + MB2_OFF + 4 + 4 * k, saved[k]);
}
static void tr_mb1(Cpu *c) {
    if (g_on) tr_view(c, g_view = gameplay_view(), 0, FN_TR_MB1);
    else fnhook_call_next(c, FN_TR_MB1);
}
static void hunt_menu_seen(Cpu *c) {
    g_hunt_menu_ns = plat_now_ns();
    fnhook_call_next(c, FN_HUNT_MENU);
}
// A hunt's pause menu is open: the handler has not run for a moment although it ran before in this hunt (any thread; only
// meaningful while a hunt's camera is the mouse's: host_input.c). Villages run the same function always.
bool input_view_hunt_menu_open(void) {
    uint64_t seen = g_hunt_menu_ns;
    return seen && plat_now_ns() - seen > HUNT_MENU_STALE_NS;
}
void input_view_hunt_menu_reset(void) { g_hunt_menu_ns = 0; }
// The menus' Cancel as they see it (game thread): while the layer has the menus it is MenuCancel, whatever that is bound
// to (with Confirm put on the pad's B position, that button is Confirm and Cancel is elsewhere); else the pad's own B
bool input_view_menu_cancel(bool pad_b) {
    if (!g_on || !g_menus) return pad_b;
    return ((g_snap.hold[g_var] | g_snap.pulse[g_var]) >> ACT_MENU_CANCEL) & 1;
}
// CameraLeft / Right / Up / Down as held now (mousecam.c turns the hunt camera by them)
unsigned input_view_camera_keys(void) {
    if (!g_on) return 0;
    return (unsigned)((g_snap.hold[g_var] | g_snap.pulse[g_var]) >> ACT_CAM_LEFT) & 0xfu;
}
static void tr_mb2(Cpu *c) {
    if (g_on) {  // (once a frame: the menu word the town's actions give, for town_pad)
        g_town_mw_prev = g_town_mw;
        g_town_mw = menu_word_of(act_view(ACT_VIEW_TOWN, c->r[1], g_snap.hold[g_var] | g_snap.pulse[g_var], g_dash_zr));
    }
    if (g_on && g_menus) tr_view(c, ACT_VIEW_MB2, 1, FN_TR_MB2);
    else fnhook_call_next(c, FN_TR_MB2);
}

// The R-role getter: with the weapon R-action split from Dash, the weapon's callers are told the virtual bit instead
static bool kcr_weapon_caller(uint32_t lr) {
    lr &= ~1u;
    if (lr >= MAPPER_LO && lr < MAPPER_HI) return true;
    for (unsigned i = 0; i < sizeof kcr_weapon_sites / sizeof *kcr_weapon_sites; i++)
        if (kcr_weapon_sites[i] == lr) return true;
    return false;
}
static void kc_r(Cpu *c) {
    uint32_t lr = c->r[14];
    fnhook_call_next(c, FN_KC_R);
    if (g_kclog) {
        bool seen = false;
        for (int i = 0; i < g_kc_n; i++) seen |= g_kc_seen[i] == lr;
        if (!seen && g_kc_n < 256) {
            g_kc_seen[g_kc_n++] = lr;
            LOG("[actions] kcr caller %08x: %s (mask %x)\n", lr, kcr_weapon_caller(lr) ? "weapon R-action" : "dash / other", c->r[0]);
        }
    }
    g_kc_real = c->r[0];
    if (g_on && g_split && kcr_weapon_caller(lr)) c->r[0] = ACT_VBIT_WEAPON_R;
}
// The two-button input window keeps the press that opened it in 12 bits (0x47d564: `(R-role | A B X Y) & new`,
// shifted to bits 13..24 of the player's +0x1444), and every one of gameplay bits 0..11 is a pad button: the virtual
// bit fell off there, and with WeaponR split from Dash no R-action came out of the window (the HBG never aimed, a
// guard never raised). The press is kept as the real R-role bit, the one the code that closes the window tests for
// (its getter callers are not the weapon's). (game thread: tools/gen.py PATCHES)
uint32_t input_view_window_press(uint32_t press) {
    if (press & ACT_VBIT_WEAPON_R) press = (press & ~ACT_VBIT_WEAPON_R) | g_kc_real;
    return press;
}
// The held word (+0x13f4) the R-role hold timer f_47e774 reads (its two `ldrh r1, [r6]`): with the weapon out the
// R-role is the weapon's, so for the local hunter the real bit there is WeaponR (the virtual bit) and Dash's R doesn't
// count; with it away the R-role is Dash, as it was. The Prowler counts as weapon out: it has no weapon to draw (its
// drawn byte stays 0), and its mapper reads the timer with the weapon's R (f_13e426c at 0x13e47d8: R held past 18
// frames, the boomerang's aim), as does the tap test at 0x47cc58; Dash's R left in the timer never aimed (#499).
// (game thread: tools/gen.py PATCHES)
uint32_t input_view_weapon_held(uint32_t pl, uint32_t held) {
    if (!g_on || !g_split || !(LD8(pl + PL_LOCAL_FLAG) & 1)) return held;
    if (!LD8(pl + PL_DRAWN) && g_weapon_pub != CLS_PROWLER) return held;
    return (held & ~(g_kc_real | ACT_VBIT_WEAPON_R)) | (held & ACT_VBIT_WEAPON_R ? g_kc_real : 0);
}

static void log_line(const char *line) { LOG("%s\n", line); }

void input_view_init(void) {
    char path[1100];
    config_path(path, sizeof path);
    act_set_log(log_line);
    act_init(path);
    // (and the hunt's pause menu handler: the mouse is free while that menu is open, host_input.c mouse_update)
    fnhook_set_outer(FN_HUNT_MENU, hle_register("inputview:hunt_menu", hunt_menu_seen));
    input_view_apply();
}

// Hooks the game the first time the layer is on: at startup with [Actions] Enable=1, or when the settings menu turns it
// on (game thread, as Forge's plugins hook while the game runs). Turned off later, the hooks stay and pass through.
void input_view_apply(void) {
    if (!act_enabled() || g_hooked) return;
    const ActProfile *p = act_profile();
    g_log = p->log, g_menus = p->menus, g_pointer = p->pointer;
    g_kclog = getenv("MHGU_ACTION_KCLOG") != NULL;
    // The layer is an outer hook (fnhook_set_outer): it runs first whenever a mod hooks the same function, before or after
    // it, so a mod's hook is given the rebound word (a mod that reads the buttons follows the player's bindings with no
    // work of its own) and the bits a mod adds on the way are not stripped again.
    fnhook_set_outer(FN_MB_UPDATE, hle_register("inputview:mb_update", mb_update));
    fnhook_set_outer(FN_TR_MB1, hle_register("inputview:tr_mb1", tr_mb1));
    fnhook_set_outer(FN_TR_MB2, hle_register("inputview:tr_mb2", tr_mb2));
    fnhook_set_outer(FN_PLAYER, hle_register("inputview:player", player_update));
    fnhook_set_outer(FN_TOWN, hle_register("inputview:town", town_update));
    fnhook_set_outer(FN_PL_NO_INPUT, hle_register("inputview:pl_no_input", pl_no_input));
    fnhook_set_outer(FN_REQ_CLEAR, hle_register("inputview:req_clear", req_clear));
    fnhook_set_outer(FN_PL_INPUT, hle_register("inputview:pl_input", pl_input));
    for (int i = 0; i < ACT_WEAPONS; i++) {
        char name[32];
        snprintf(name, sizeof name, "inputview:mapper%d", i);
        fnhook_set_outer(mappers[i], hle_register(name, mapper_fn[i]));
    }
    fnhook_set_outer(FN_TOWN_PAD, hle_register("inputview:town_pad", town_pad));
    fnhook_set_outer(FN_KC_R, hle_register("inputview:kc_r", kc_r));
    g_hooked = true;
    LOG("[actions] translators hooked\n");
}
