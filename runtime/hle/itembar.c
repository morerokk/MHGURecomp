// The mouse wheel turns the item bar directly: one item left or right per notch, without holding L (host_input.c). The
// HUD's bar opens for a moment then, with the turn's sound (issue 621).
//
// The player keeps the selected pouch slot at +0x3298 (u16: 0x28 the empty "(No Item)" place, else the slot: in a test
// save 0 Potion, 1 Mega Potion). Its item bar handler (0x4f7f38, r0 = the player; called every update from 0x49baf4)
// returns early unless f_47bcd0(player) == 1, f_47b918(player) == 0 and vfunc +0x230(player, 1) == 1 (the player may
// pick an item now). Then, while the bar is open (L held: vfunc +0x25c(player, 1)) or for the player's actions 0x43 /
// 0x44 (vfunc +0x2e8, "action pressed": an item to the left / right without L), it moves the selection: actions 0xa /
// 0x44 right, 9 / 0x43 left: +0x3298 = f_4880fc(player, slot, 0 right / 1 left), which skips the empty slots (and
// stops at the empty place, the bar's left end), and sets bit 1 (right) or 2 (left) of +0x253c for the bar's turn
// animation. The handler is hooked: after it, a notch of
// the wheel does the same, past the same checks. One notch per update, at most a few waiting; notches while the
// handler doesn't run (towns, menus, cutscenes) or while the player may not pick an item are dropped.
//
// A Prowler (uOtomo) has a bar of its own: slot u16 at +0x3336 (0-8, wrapping around), turn bits at +0x3338, moved by
// 0x1417d68 (r0 = the Palico; uOtomo's vtable +0x5c4, called right after the hunters' handler): the same logic without
// the f_47b918 check, with vfunc +0x230(player, 0x10) and with actions 0x47 / 0x48 instead of 0x43 / 0x44. The hunters'
// handler still runs for a Palico and its checks pass, so it is told apart there (a hunter's pouch slot means nothing
// on a Palico).
//
// The HUD's item bar (0x762f60, r0 = the widget; a Prowler's 0x83c0e8) has a state at +0x4c: 0 closed, 1 opening, 2
// open, 3 closing. It opens while the player's bar is open (vfunc +0x25c = 0x4a3018(player, 1)), and only an open one
// shows the turn bits and plays the turn's sound (0x74f260(0, 7); 6 opens, 2 closes), so a notch without L was silent
// and showed nothing but the new item. After a notch the widget - only it, by its call's return address - is therefore
// told that the bar is open, for PEEK_NS: it opens as with L, while A and Y still do what they do with it closed. The
// opening and closing sounds are left out then, and the turn's is played here for a notch that comes before the widget
// is open (the first one always does). MHGU_ITEMBAR_LOG=1 logs the widget's states and sounds.
//
// The selected item's icon above the hunter is one of the balloons that also show "gather" and the like: 0x500424 (r0 =
// the player, hunters and Palicoes, right after the item bar handlers) picks the balloon, +0x32b4 / +0x32b8, and takes
// 7, the item, while the bar is open. Its call is told so too, for the player who turned the bar. The HUD draws the
// balloon; what A does doesn't depend on it.
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

#include "../hle.h"
#include "itembar.h"

#define FN_ITEM_BAR      0x4f7f38u  // the player's item bar handler (r0 = the player)
#define FN_PL_IS_LOCAL   0x47bcd0u  // (player) 1: the handler goes on
#define FN_PL_BUSY       0x47b918u  // (player) 0: the handler goes on
#define FN_ITEM_NEXT     0x4880fcu  // (player, slot, 0 right / 1 left): the next slot holding an item
#define VF_CAN_SELECT    0x230u     // vfunc (player, 1) 1: may pick an item now
#define PL_ITEM_SLOT     0x3298u    // u16: the selected pouch slot
#define PL_ITEM_FLAGS    0x253cu    // bit 1: turned right, bit 2: turned left (the bar's animation)
#define FN_PROWLER_BAR   0x1417d68u // a Prowler's item bar handler (r0 = the Palico)
#define FN_PROWLER_NEXT  0x1417efcu // (Palico, slot, 0 right / 1 left): the next slot holding something
#define VF_PROWLER_BAR   0x5c4u     // holds FN_PROWLER_BAR in uOtomo's vtable only
#define OT_ITEM_SLOT     0x3336u    // u16: a Prowler's selected slot
#define OT_ITEM_FLAGS    0x3338u    // as PL_ITEM_FLAGS
#define FN_BAR_OPEN      0x4a3018u  // vfunc +0x25c of hunters and Palicoes (player, 1): 1 the bar is open (L held)
#define FN_HUD_BAR       0x762f60u  // the HUD's item bar, every update (r0 = the widget)
#define HUD_BAR_OPEN_LR  0x762fc8u  // (its call of FN_BAR_OPEN)
#define FN_HUD_PROWLER   0x83c0e8u  // a Prowler's
#define HUD_PROWLER_OPEN_LR 0x83c1e4u
#define BALLOON_OPEN_LR  0x500644u  // (the call of FN_BAR_OPEN that picks the balloon above the player)
#define FN_UI_SOUND      0x74f260u  // (0, sound)
#define HUD_BAR_SOUND_LR 0x76314cu  // (the widgets' calls of it)
#define HUD_PROWLER_SOUND_LR 0x83c538u
#define HUD_STATE        0x4cu      // u32: 0 closed, 1 opening, 2 open, 3 closing
#define SOUND_TURN       7
#define PEEK_NS          500000000ull  // the bar stays open this long after the last notch
#define TURN_NS          100000000ull   // a notch the widget hasn't seen by then (the HUD hidden) stays silent
#define MAX_WAITING      4
#define ACTIVE_NS        200000000ull  // notches older than the handler's last run by this much are dropped

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_steps;                  // notches waiting: < 0 left, > 0 right
static volatile uint64_t g_seen_ns;  // when the handler last ran

bool itembar_active(void) {
    uint64_t seen = g_seen_ns;
    return seen && plat_now_ns() - seen < ACTIVE_NS;
}

void itembar_scroll(int steps) {
    uint64_t seen = g_seen_ns;
    if (!seen || plat_now_ns() - seen >= ACTIVE_NS) return;  // (no item bar now)
    pthread_mutex_lock(&g_lock);
    g_steps += steps;
    if (g_steps > MAX_WAITING) g_steps = MAX_WAITING;
    if (g_steps < -MAX_WAITING) g_steps = -MAX_WAITING;
    pthread_mutex_unlock(&g_lock);
}

static uint32_t call(Cpu *c, uint32_t fn, uint32_t r0, uint32_t r1, uint32_t r2) {
    uint32_t saved[16];
    for (int i = 0; i < 16; i++) saved[i] = c->r[i];
    c->r[0] = r0, c->r[1] = r1, c->r[2] = r2;
    guest_call(c, fn);
    uint32_t v = c->r[0];
    for (int i = 0; i < 16; i++) c->r[i] = saved[i];
    return v;
}

static bool sane(uint32_t a) { return a >= 0x08000000u && a < 0xF0000000u && !(a & 3); }

typedef struct {
    uint32_t next, slot, flags;  // FN_*_NEXT, then the offsets of the selected slot and of the turn bits
    uint32_t select_arg;         // vfunc +0x230's argument
    bool busy_check;             // f_47b918 has to answer 0
    uint32_t hud, open_lr, sound_lr;  // its widget in the HUD
} Bar;
static const Bar HUNTER = {FN_ITEM_NEXT, PL_ITEM_SLOT, PL_ITEM_FLAGS, 1, true,
                           FN_HUD_BAR, HUD_BAR_OPEN_LR, HUD_BAR_SOUND_LR};
static const Bar PROWLER = {FN_PROWLER_NEXT, OT_ITEM_SLOT, OT_ITEM_FLAGS, 0x10, false,
                            FN_HUD_PROWLER, HUD_PROWLER_OPEN_LR, HUD_PROWLER_SOUND_LR};

// A notch for the HUD: whose bar it turned, and when (0: none)
static _Atomic(const Bar *) g_peek_bar;
static atomic_uint g_peek_pl;    // the player who turned it
static atomic_ullong g_peek_ns;  // the last notch: the widget is open until PEEK_NS after it
static atomic_ullong g_turn_ns;  // a notch whose sound hasn't been played
static bool g_log;
static __thread const Bar *t_hud;     // the widget updating now on this thread
static __thread bool t_turn_sounded;  // it played the turn's sound itself
static bool g_quiet;                  // the widget was opened by a notch, not by L (only its own update uses this)

// After a bar's handler has run: turns the bar a notch if one is waiting and the player may pick an item now.
static void turn(Cpu *c, uint32_t pl, const Bar *b) {
    uint64_t now = plat_now_ns(), seen = g_seen_ns;
    g_seen_ns = now;
    pthread_mutex_lock(&g_lock);
    if (seen && now - seen >= ACTIVE_NS) g_steps = 0;  // (scrolled while it didn't run)
    int dir = g_steps > 0 ? 1 : g_steps < 0 ? -1 : 0;
    pthread_mutex_unlock(&g_lock);
    if (!dir || !sane(pl) || call(c, FN_PL_IS_LOCAL, pl, 0, 0) != 1) return;  // (another player's: not ours)
    uint32_t vt = LD32(pl);
    uint32_t can_select = vt ? LD32(vt + VF_CAN_SELECT) : 0;  // (vtables are in main's image: not heap addresses)
    bool may = (!b->busy_check || call(c, FN_PL_BUSY, pl, 0, 0) == 0) && can_select &&
               call(c, can_select, pl, b->select_arg, 0) == 1;
    pthread_mutex_lock(&g_lock);
    g_steps = may ? g_steps - dir : 0;  // (not now: dropped, not kept for when the attack is over)
    pthread_mutex_unlock(&g_lock);
    if (!may) return;
    uint32_t slot = call(c, b->next, pl, LD16(pl + b->slot), dir > 0 ? 0 : 1);
    ST16(pl + b->slot, slot);
    ST32(pl + b->flags, LD32(pl + b->flags) | (dir > 0 ? 2u : 4u));
    atomic_store(&g_peek_bar, b);
    atomic_store(&g_peek_pl, pl);
    atomic_store(&g_peek_ns, now);
    atomic_store(&g_turn_ns, now);
}

static bool peeking(void) {
    uint64_t at = atomic_load(&g_peek_ns);
    return at && plat_now_ns() - at < PEEK_NS;
}

static void bar_open(Cpu *c) {
    uint32_t lr = c->r[14], pl = c->r[0];
    fnhook_call_next(c, FN_BAR_OPEN);
    if (lr == BALLOON_OPEN_LR) {
        if (!c->r[0] && peeking() && atomic_load(&g_peek_pl) == pl) c->r[0] = 1;
        return;
    }
    const Bar *b = t_hud;
    if (!b || lr != b->open_lr) return;
    if (c->r[0]) {  // (L is held: the game's own, with its sounds, and it closes when L is let go)
        g_quiet = false;
        atomic_store(&g_peek_ns, 0);
        return;
    }
    if (!peeking() || atomic_load(&g_peek_bar) != b) return;
    g_quiet = true;
    c->r[0] = 1;
}

static void ui_sound(Cpu *c) {
    const Bar *b = t_hud;
    if (b && c->r[14] == b->sound_lr) {
        bool turn_sound = c->r[1] == SOUND_TURN;
        if (g_log) LOG("[itembar] sound %u%s\n", c->r[1], g_quiet && !turn_sound ? " left out" : "");
        if (turn_sound) t_turn_sounded = true;
        else if (g_quiet) return;
    }
    fnhook_call_next(c, FN_UI_SOUND);
}

static void hud_bar(Cpu *c, const Bar *b) {
    uint32_t w = c->r[0], was = LD32(w + HUD_STATE);
    t_hud = b;
    t_turn_sounded = false;
    fnhook_call_next(c, b->hud);
    t_hud = NULL;
    uint32_t state = LD32(w + HUD_STATE);
    if (g_log && state != was) LOG("[itembar] widget %u -> %u\n", was, state);
    if (atomic_load(&g_peek_bar) != b) return;
    uint64_t at = atomic_exchange(&g_turn_ns, 0);
    if (!at || t_turn_sounded || plat_now_ns() - at >= TURN_NS) return;
    if (g_log) LOG("[itembar] sound %u (not open yet)\n", SOUND_TURN);
    call(c, FN_UI_SOUND, 0, SOUND_TURN, 0);
}
static void hud_hunter(Cpu *c) { hud_bar(c, &HUNTER); }
static void hud_prowler(Cpu *c) { hud_bar(c, &PROWLER); }

static void item_bar(Cpu *c) {
    uint32_t pl = c->r[0];
    fnhook_call_original(c, FN_ITEM_BAR);
    uint32_t vt = sane(pl) ? LD32(pl) : 0;
    if (vt && LD32(vt + VF_PROWLER_BAR) == FN_PROWLER_BAR) return;  // (a Palico: prowler_bar's, right after this)
    turn(c, pl, &HUNTER);
}

static void prowler_bar(Cpu *c) {
    uint32_t pl = c->r[0];
    fnhook_call_original(c, FN_PROWLER_BAR);
    turn(c, pl, &PROWLER);
}

void itembar_init(void) {
    fnhook_set(FN_ITEM_BAR, hle_register("itembar:item_bar", item_bar));
    fnhook_set(FN_PROWLER_BAR, hle_register("itembar:prowler_bar", prowler_bar));
    const char *log = getenv("MHGU_ITEMBAR_LOG");
    g_log = log && atoi(log);
    fnhook_set_outer(FN_BAR_OPEN, hle_register("itembar:bar_open", bar_open));
    fnhook_set_outer(FN_UI_SOUND, hle_register("itembar:ui_sound", ui_sound));
    fnhook_set_outer(FN_HUD_BAR, hle_register("itembar:hud_hunter", hud_hunter));
    fnhook_set_outer(FN_HUD_PROWLER, hle_register("itembar:hud_prowler", hud_prowler));
}
