// Boxes whose items are sent to the Item Box one at a time, with A on a slot of a grid: the quest rewards screen, the
// Palico Trader's (the Trade Center's) cargo and the Meownster Hunters' rewards.
//
// The quest rewards screen (after a quest: the Quest Rewards menu, "Send to the Item Box", the Reward Box grid).
// Its update is main 0x588ee8 (r0 the screen, r1 its mode 0..5): a state machine on +0x44 (2 the menu, 4 the grid
// where the rewards are picked to go to the box) with a cCursor and, at +0xc4, a cBoxCursor: x +0xd8, y +0xd9, cols
// +0xda, rows +0xdb, page +0xdc (u16). The grid's slots are u16 id + u16 count, from the array at +0x5c / +0x64 /
// +0x6c / +0x74 by mode (modes 4 and 5 use mode 0's, as the game's jump table at 0x588fb0 does). In state 4 an A on
// a slot sends it (its entry becomes 0) and the state stays, the cursor where it was.
//
// The Palico Trader's cargo (uUITradeCenter: Take Items / Send to Item Box / Sell All, the goods its 3 ships brought):
// 0x9a3480(r0 the screen, called from two of its menus, 0x99fc38 and 0x9a1140), a state machine on the top byte of
// +4 (0 the menu, 1 Take Items, 2 Send to Item Box, 3 Sell All's Yes / No) with its cBoxCursor at +0x298. It reads the
// pad from the screen, copied there by the screen's update 0x99e83c: +0x80 pressed, +0x84 pressed | stick directions,
// +0x88 held (0x6bf4). Row y of the grid is ship y / 3's row y % 3; a ship's record is the save's +0xea4 + ship * 0x88
// (0x395448), its rows of 10 slots (u16 id + u16 count) from +0x10, 40 bytes apart (the page is never used). In state
// 2 an A on a slot sends the whole stack if the box takes it all (0x3990dc), else it buzzes and leaves it; the state
// stays while any ship holds goods. After the cursor moves the game calls 0x9a0b74(screen, 1) and 0x9a53f0(screen, x,
// y) (the item's name and count).
//
// The Meownster Hunters' rewards (0x3b607c(r0 the screen)): a state machine on +0x10 (1 the menu, 3 Take Items, 4
// Send to the Item Box) with its cBoxCursor at +0x44 and the slots (u16 id + u16 count) at [[+0x14]], [+0x14] + 4
// the number of them. In state 4 an A sends what the box takes of the slot (the rest stays) and the state stays while
// any slot holds an item. After the cursor moves the game calls 0x3b5ef0(screen, 6) (the item's details).
//
// [Quest Rewards] HoldASend: A held in the sending state repeats like a key. The game sends the item under the cursor
// at the press, the cursor goes on to the next filled slot (SELECT_NS), then that one is sent after INITIAL_NS and the
// next every REPEAT_NS, until none is left or A is let go (a tap is one item, as before). Each send is the game's own
// A, so a full box or an item that can't go is left as the game leaves it.
#include "../config.h"
#include "../hle.h"

#define PAD_ON     0x6bf4u  // sFestaPad: held / pressed this update
#define PAD_TRG    0x6bfcu
#define PAD_DIRS   0x6c34u  // its bits 0xf0 are added to PAD_TRG by the screens (the stick's directions)
#define B_A        0x2000u
// A held this long: the cursor goes to the next item. A tap must stay well under it: at 100 ms an ordinary tap on a
// controller (often 100-150 ms, and the game samples A once an update) moved the cursor on after its send, so the next
// d-pad press seemed to skip a slot (issue #386)
#define SELECT_NS  300000000ull
#define INITIAL_NS 500000000ull  // from the press to the second item's send (a key's first delay)
#define REPEAT_NS  70000000ull   // between the sends after it

// A cBoxCursor's fields
#define CUR_X    0x14u
#define CUR_Y    0x15u
#define CUR_COLS 0x16u
#define CUR_ROWS 0x17u
#define CUR_PAGE 0x18u

typedef struct Box {
    uint32_t fn;    // the screen's update
    uint32_t cur;   // its cBoxCursor
    uint32_t send;  // the state that sends to the box
    bool own_pad;   // the pad is read from the screen (+0x80 / +0x84 / +0x88), not from sFestaPad
    uint32_t (*state)(uint32_t o);
    uint32_t (*slot)(uint32_t o, uint32_t mode, uint32_t x, uint32_t y);  // the slot's address, 0: none
    void (*moved)(Cpu *c, uint32_t o);  // after the cursor was moved, as the game's own move does (NULL: nothing)
    uint64_t a_since, next_ns;  // A went down in the grid (0: not held); the next send's time
    bool selected;              // the cursor has gone on to the second item
} Box;

static uint32_t festa_pad(void) { return LD32(LD32(0x588f24u + 0x14b03f8u)); }  // (as 0x588ee8 finds it)

static uint32_t call(Cpu *c, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2) {
    c->r[0] = a0, c->r[1] = a1, c->r[2] = a2;
    guest_call(c, fn);
    return c->r[0];
}

// ---- the quest rewards
static uint32_t quest_state(uint32_t o) { return LD32(o + 0x44); }

static uint32_t quest_slot(uint32_t o, uint32_t mode, uint32_t x, uint32_t y) {
    static const uint8_t off[6] = {0x5c, 0x64, 0x6c, 0x74, 0x5c, 0x5c};
    uint32_t base = mode < 6 ? LD32(o + off[mode]) : 0, cols = LD8(o + 0xda), rows = LD8(o + 0xdb);
    return base ? base + (LD16(o + 0xdc) * rows * cols + y * cols + x) * 4 : 0;
}

// ---- the Palico Trader's cargo
static uint32_t trade_state(uint32_t o) { return LD32(o + 4) >> 24; }

static uint32_t trade_slot(uint32_t o, uint32_t mode, uint32_t x, uint32_t y) {
    (void)o, (void)mode;
    uint32_t save = LD32(LD32(0x9a3cd4u + 0x1094efcu));  // (as 0x9a3480 finds it)
    if (!save || y / 3 >= 3 || x >= 10) return 0;
    return save + 0xea4 + y / 3 * 0x88 + 0x10 + y % 3 * 40 + x * 4;
}

static void trade_moved(Cpu *c, uint32_t o) {
    call(c, 0x9a0b74u, o, 1, 0);
    call(c, 0x9a53f0u, o, LD8(o + 0x298 + CUR_X), LD8(o + 0x298 + CUR_Y));
}

// ---- the Meownster Hunters' rewards
static uint32_t meow_state(uint32_t o) { return LD32(o + 0x10); }

static uint32_t meow_slot(uint32_t o, uint32_t mode, uint32_t x, uint32_t y) {
    (void)mode;
    uint32_t list = LD32(o + 0x14), base = list ? LD32(list) : 0;
    uint32_t cols = LD8(o + 0x44 + CUR_COLS), rows = LD8(o + 0x44 + CUR_ROWS);
    uint32_t i = LD16(o + 0x44 + CUR_PAGE) * rows * cols + y * cols + x;
    return base && i < LD32(list + 4) ? base + i * 4 : 0;
}

static void meow_moved(Cpu *c, uint32_t o) { call(c, 0x3b5ef0u, o, 6, 0); }

static Box g_quest = {0x588ee8u, 0xc4, 4, false, quest_state, quest_slot, NULL, 0, 0, false};
static Box g_trade = {0x9a3480u, 0x298, 2, true, trade_state, trade_slot, trade_moved, 0, 0, false};
static Box g_meow = {0x3b607cu, 0x44, 4, false, meow_state, meow_slot, meow_moved, 0, 0, false};

// The slot at (x, y) holds an item (false too when there is no such slot)
static bool filled(const Box *b, uint32_t o, uint32_t mode, uint32_t x, uint32_t y) {
    uint32_t s = b->slot(o, mode, x, y);
    return s && LD16(s);
}

// The pad's words the screen reads: held, pressed, and the one its stick directions are in
static void pad_words(const Box *b, uint32_t o, uint32_t *on, uint32_t *trg, uint32_t *dirs) {
    uint32_t p = b->own_pad ? 0 : festa_pad();
    *on = b->own_pad ? o + 0x88 : p + PAD_ON;
    *trg = b->own_pad ? o + 0x80 : p + PAD_TRG;
    *dirs = b->own_pad ? o + 0x84 : p + PAD_DIRS;
}

// A once, as the game takes it: A the only button pressed (no stick direction), the cursor where it is. Called again
// within an update
static void press_a(Cpu *c, const Box *b, uint32_t o, uint32_t mode) {
    uint32_t on_at, trg_at, dirs_at, saved[16];
    pad_words(b, o, &on_at, &trg_at, &dirs_at);
    uint32_t trg = LD32(trg_at), dirs = LD32(dirs_at);
    for (int i = 0; i < 16; i++) saved[i] = c->r[i];
    ST32(trg_at, B_A);
    ST32(dirs_at, b->own_pad ? B_A : dirs & ~0xf0u);  // (the screen's own word is pressed | directions)
    c->r[0] = o, c->r[1] = mode;
    fnhook_call_original(c, b->fn);
    ST32(trg_at, trg);
    ST32(dirs_at, dirs);
    for (int i = 0; i < 16; i++) c->r[i] = saved[i];
}

// The cursor on the next filled slot after the one it is on (this page, row by row); false: none
static bool select_next(Cpu *c, const Box *b, uint32_t o, uint32_t mode) {
    uint32_t k = o + b->cur, cols = LD8(k + CUR_COLS), rows = LD8(k + CUR_ROWS);
    uint32_t here = LD8(k + CUR_Y) * cols + LD8(k + CUR_X);
    for (uint32_t i = here + 1; i < cols * rows; i++)
        if (filled(b, o, mode, i % cols, i / cols)) {
            ST8(k + CUR_X, i % cols), ST8(k + CUR_Y, i / cols);
            if (b->moved) {
                uint32_t saved[16];
                for (int j = 0; j < 16; j++) saved[j] = c->r[j];
                b->moved(c, o);
                for (int j = 0; j < 16; j++) c->r[j] = saved[j];
            }
            return true;
        }
    return false;
}

// A held in the grid, once per update after the game's own
static void hold_step(Cpu *c, Box *b, uint32_t o, uint32_t mode, uint64_t now) {
    uint32_t k = o + b->cur;
    if (!b->selected) {
        if (now - b->a_since < SELECT_NS) return;
        b->selected = true;
        b->next_ns = b->a_since + INITIAL_NS;
        if (!select_next(c, b, o, mode)) b->next_ns = ~0ull;  // (nothing more to send)
        return;
    }
    if (now < b->next_ns) return;
    if (filled(b, o, mode, LD8(k + CUR_X), LD8(k + CUR_Y))) press_a(c, b, o, mode);
    if (b->state(o) != b->send || !select_next(c, b, o, mode)) b->next_ns = ~0ull;
    else b->next_ns = now + REPEAT_NS;
}

static void update(Cpu *c, Box *b) {
    uint32_t o = c->r[0], mode = c->r[1], on, trg, dirs;
    uint64_t now = plat_now_ns();
    pad_words(b, o, &on, &trg, &dirs);
    bool held = config_live_quest_hold_send() && b->state(o) == b->send && (LD32(on) & B_A);
    if (!held) b->a_since = 0;
    else if (!b->a_since && (LD32(trg) & B_A)) b->a_since = now, b->selected = false;  // (a hold begins with a press in the
                                                                                    // grid: the A that chose Send to the
                                                                                    // Item Box, held on, is none)
    fnhook_call_original(c, b->fn);
    if (b->a_since && b->state(o) == b->send) {
        uint32_t ret = c->r[0];  // (the trader's update returns 2 when left with B)
        hold_step(c, b, o, mode, now);
        c->r[0] = ret;
    }
}

static void quest_update(Cpu *c) { update(c, &g_quest); }
static void trade_update(Cpu *c) { update(c, &g_trade); }
static void meow_update(Cpu *c) { update(c, &g_meow); }

void rewardbox_init(void) {
    fnhook_set(g_quest.fn, hle_register("rewardbox:update", quest_update));
    fnhook_set(g_trade.fn, hle_register("rewardbox:trade", trade_update));
    fnhook_set(g_meow.fn, hle_register("rewardbox:meownster", meow_update));
}
