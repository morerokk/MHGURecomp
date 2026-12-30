// Kick Player: a row of the game's own Start Menu in a hunt (page 2, under Options), for the host of the hub, whoever
// posted the quest. It opens a list of the other hunters in this quest, as Palicoes opens its own; one picked, the game's
// Yes / No window asks (No first), and Yes sends that hunter away from the hub for 5 minutes (net/ldn.c ldn_kick: an
// autokick's end and ban). The game's own Kick Players (Hub Settings) is only in the Hub. The row is there while we host the hub and
// somebody else is in the quest with us; nobody else sees it, the quest's poster included.
//
// The menu (main v1.4.0, class vtable 0x197aeb8, made at 0x877b48): +0x48 its state (0 the list, 1 the second list, 3
// the picked item runs, 4 Combine's from outside), +0x4c the item picked, +0x50 the one of the second list, +0x58 the
// step of the item that runs. The list: +0xa8 / +0xac rows and how many (8 bytes: u8 enabled, text *), +0xc0 their help
// lines (12 bytes: +4 u8, 0xff none, +6 u16 file, +8 u16 message), +0xd8 its cursor (+0xd row, +0xe rows a page, +0x10
// page, +0x14 rows in all). The second list the same: +0xb0, +0xc8, cursor +0xfc. By item, through the vtable:
// 0x878e80 fills the rows (each update of state 0), 0x8786d0 opens an item's second list (0: it has none), 0x8793d0
// fills that, 0x877ee0 runs the item (each update: 0 goes on, 2 back, 4 closes the menu), 0x878cf8 and 0x86fd7c draw
// the button guides of the first list and the help line of the second.
//
// The game's rows are 0..12 (11 End via Subquest, 12 Abandon Quest) and 14 the Melody Effect panel, which has no row.
// With ours they are 11 Kick Player, 12 and 13: the room for a 14th row is made with the menu, the rows moved after each
// fill, and for the game's own code a picked 12 or 13 is 11 or 12 while it runs. The second page had one row free.
#include <stdio.h>
#include <string.h>

#include "../config.h"
#include "../hle.h"
#include "../mods.h"
#include "../net/net.h"
#include "../settings_locale.h"

#define UI_TEXT(s) s  // (translated as the settings menu's: settings_locale.h, tests/test_settings_locale.py)

#define VT_QUEST_MENU  0x197aeb8u
#define FN_CTOR        0x877b48u  // (menu) -> menu
#define FN_FILL        0x878e80u
#define FN_OPEN_SUB    0x8786d0u  // (menu, item)
#define FN_FILL_SUB    0x8793d0u
#define FN_RUN         0x877ee0u
#define FN_GUIDES      0x878cf8u
#define FN_SUB_HELP    0x86fd7cu  // (other menus' too)

#define FN_ALLOCATOR   0x9aa47cu  // (class) -> its allocator: vtable +0x1c (size, align) alloc, +0x34 (p) free
#define LIT_CLASS      0x877cc4u  // the constructor's: the rows' class, a GOT word at this + PC_CLASS
#define PC_CLASS       0x877b84u
#define FN_HELP_NONE   0x74f9c0u  // (entry) a help entry that names nothing
#define FN_HELP_SIZE   0x825138u  // (array, count, entry) room for that many, the new ones copies of entry
#define FN_SUB_ROWS    0x870098u  // (menu, rows, pages) the second list's cursor
#define FN_HELP        0x85e5bcu  // (flags, group, file, message, [sp] 0, [sp+4] 1: [sp+8] its %s argument)
#define FN_SOUND       0x74f260u  // (0, id): 1 confirm, 3 not possible
#define FN_ASK         0x85f190u  // (4 = Yes / No, text, 1 = No first, 0, [sp] 0)
#define FN_ASK_GUIDES  0x85e794u  // (2, 1)
#define FN_ANSWER      0x85f270u  // -> 0 none yet, 1 Yes, 2 No
#define FN_ASK_CLOSE   0x85f118u

#define M_STATE    0x48u
#define M_ITEM     0x4cu
#define M_SUBITEM  0x50u
#define M_STEP     0x58u
#define M_ROWS     0xa8u
#define M_NROWS    0xacu
#define M_SUB      0xb0u
#define M_HELP     0xc0u
#define M_SUB_HELP 0xc8u
#define M_CUR      0xd8u
#define M_SUB_CUR  0xfcu
#define CUR_ROW    0xdu
#define CUR_PER    0xeu
#define CUR_PAGE   0x10u
#define CUR_TOTAL  0x14u

#define GAME_ROWS  13u
#define OUR_ROW    11u
#define BAN_MIN    5  // (ldn.c AK_BAN_NS)

#define G_SPLAYER     0x1a85b58u  // sPlayer *: +0x1c the four player slots' hunters
#define SP_RECORDS    0x1b5cu     //   the records it keeps of the hub's players, 0x560 each (docs/STATUS.md, "Autokick")
#define SP_RECORD     0x560u
#define PL_INFO       0x13c4u     // a hunter: its record
#define REC_CLASS     0x4d4u      //   u8 the weapon type (15 a Prowler)
#define REC_NAME      0x514u      //   the name, 32 bytes
#define VT_COLOUR     0x1a0u      // a hunter's vtable: (hunter) -> its colour in the hunter list and on the map, 0..3
#define G_COLOURS     0x1a3f1c4u  // the four of them * (0x760f80): red, green, blue, alpha bytes
#define G_GAMECONTROL 0x1a8ca48u  // sGameControl *: +0x30 our slot
#define G_NETWORK     0x1a843f0u  // sNetwork *
#define NET_MEMBER    0xa90u      //   u32 a slot: 0 nobody, 1 in the hub, 3 with us in the quest, 4 in a quest without us

typedef struct { int slot, can; uint32_t ip; char name[40], icon[64]; } Other;
static struct {
    Other list[3];         // the second list as it was opened
    int n;
    uint32_t members;      // the slots with a player, a bit each
    Other pick;            // whom the window asks about
    uint32_t label, help, ask, names[3], entry;  // guest strings; a help entry
} g;

static bool sane(uint32_t p) { return p && !(p & 3); }

static uint32_t call4(Cpu *c, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    uint32_t saved[16];
    memcpy(saved, c->r, sizeof saved);
    c->r[0] = a0, c->r[1] = a1, c->r[2] = a2, c->r[3] = a3;
    guest_call(c, fn);
    uint32_t v = c->r[0];
    memcpy(c->r, saved, sizeof saved);
    return v;
}
// ... with three arguments on the stack
static uint32_t call7(Cpu *c, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t s0, uint32_t s1, uint32_t s2) {
    uint32_t sp = c->r[13];
    c->r[13] = sp - 16;
    ST32(sp - 16, s0), ST32(sp - 12, s1), ST32(sp - 8, s2), ST32(sp - 4, 0);
    uint32_t v = call4(c, fn, a0, a1, a2, a3);
    c->r[13] = sp;
    return v;
}

static void put_str(uint32_t at, const char *s) {  // (hle_alloc'd 512 bytes)
    size_t n = strlen(s);
    if (n > 511) n = 511;
    memcpy(G2H(at), s, n);
    ST8(at + (uint32_t)n, 0);
}
static const char *text(const char *s) { return settings_text(game_text_language(), s); }

// ---- who is here
static void name_of(uint32_t sp, int slot, char out[40]) {
    uint32_t pl = LD32(sp + 0x1c + 4u * (uint32_t)slot), rec = sane(pl) ? LD32(pl + PL_INFO) : 0;
    if (!sane(rec)) rec = sp + SP_RECORDS + SP_RECORD * (uint32_t)slot;  // (still loading: no hunter yet)
    memcpy(out, G2H(rec + REC_NAME), 32), out[32] = 0;
    for (char *p = out; *p; p++) {  // (the game's texts have tags: <COL ...>, and names come from other games)
        if (*p == '<') *p = '(';
        else if (*p == '>') *p = ')';
        else if ((unsigned char)*p < 0x20) *p = ' ';
    }
    if (!*out) snprintf(out, 40, text(UI_TEXT("Player %d")), slot + 1);
}

// The hunter's weapon in its colour, as in the hunter list at the left of the screen: two with the same name can be told
// apart. The game's texts have the icons as tags (LobbyMsg: "<ICON GreatSword>%s"). "" when it isn't known (a new weapon
// type of a mod's, a Prowler: no such tag); no colour for a player still loading.
static void icon_of(Cpu *c, uint32_t sp, int slot, char out[64]) {
    static const char *const tags[15] = {"GreatSword", "SwordShield", "Hammer", "Lance", "HeavyBowgun", NULL, "LightBowgun", "TACHI",
                                         "SwitchAxe", "Gunlance", "Bow", "DualBlades", "HuntingHorn", "InsectGlaive", "ChargeBlade"};
    *out = 0;
    uint32_t pl = LD32(sp + 0x1c + 4u * (uint32_t)slot), rec = sane(pl) ? LD32(pl + PL_INFO) : 0, class;
    if (!sane(rec)) rec = sp + SP_RECORDS + SP_RECORD * (uint32_t)slot;
    class = LD8(rec + REC_CLASS);
    const char *tag = class < 15 ? tags[class] : NULL;
    uint32_t col = sane(pl) ? call4(c, LD32(LD32(pl) + VT_COLOUR), pl, 0, 0, 0) : 4, table = LD32(G_COLOURS);
    if (col < 4 && sane(table)) {
        uint32_t at = table + 4 * col;
        snprintf(out, 64, tag ? "<COL %02X%02X%02XFF><ICON %s></COL> " : "<COL %02X%02X%02XFF>", LD8(at), LD8(at + 1), LD8(at + 2), tag);
    } else if (tag) {
        snprintf(out, 64, "<ICON %s> ", tag);
    }
}
// ... and the name after it (a coloured name where there is no icon)
static void show_name(char *out, size_t n, const Other *o) {
    snprintf(out, n, "%s%s%s", o->icon, o->name, *o->icon && !strstr(o->icon, "ICON") ? "</COL>" : "");
}

// The other hunters in this quest, those whose game is still there; members: every slot of the hub with a player
static int others(Cpu *c, Other *out, uint32_t *members) {
    *members = 0;
    if (!ldn_hosting()) return 0;
    uint32_t sp = LD32(G_SPLAYER), gc = LD32(G_GAMECONTROL), net = LD32(G_NETWORK);
    if (!sane(sp) || !sane(gc) || !sane(net)) return 0;
    uint32_t me = LD32(gc + 0x30);
    if (me > 3) return 0;
    for (uint32_t s = 0; s < 4; s++)
        if (LD32(net + NET_MEMBER + 4 * s)) *members |= 1u << s;
    int n = 0;
    for (uint32_t s = 0; s < 4 && n < 3; s++) {
        if (s == me || LD32(net + NET_MEMBER + 4 * s) != 3) continue;
        Other o = {.slot = (int)s};
        o.can = ldn_kick_target(o.slot, *members, &o.ip);
        if (o.can == LDN_KICK_GONE) continue;
        name_of(sp, o.slot, o.name);
        icon_of(c, sp, o.slot, o.icon);
        out[n++] = o;
    }
    return n;
}

// ---- the menu
static bool has_room(uint32_t m) { return LD32(m) == VT_QUEST_MENU && LD32(m + M_NROWS) == GAME_ROWS + 1; }
static bool shown(uint32_t m) { return has_room(m) && LD16(m + M_CUR + CUR_TOTAL) == GAME_ROWS + 1; }
static uint32_t cursor_at(uint32_t cur) { return LD16(cur + CUR_PAGE) * LD8(cur + CUR_PER) + LD8(cur + CUR_ROW); }

static void ctor(Cpu *c) {
    fnhook_call_next(c, FN_CTOR);
    uint32_t m = c->r[0], rows = LD32(m + M_ROWS), size = 8 * (GAME_ROWS + 1);
    if (LD32(m) != VT_QUEST_MENU || LD32(m + M_NROWS) != GAME_ROWS || LD32(m + M_HELP + 4) != GAME_ROWS || !rows) {
        LOG("[questkick] a Start Menu this doesn't know (a mod's?): no Kick Player row\n");
        return;
    }
    // (allocated and freed as the constructor and the menu's end do: the arrays are the game's)
    call4(c, FN_HELP_NONE, g.entry, 0, 0, 0);
    call4(c, FN_HELP_SIZE, m + M_HELP, GAME_ROWS + 1, g.entry, 0);
    if (LD32(m + M_HELP + 4) != GAME_ROWS + 1) return;
    uint32_t a = call4(c, FN_ALLOCATOR, LD32(PC_CLASS + LD32(LIT_CLASS)), 0, 0, 0);
    uint32_t more = a ? call4(c, LD32(LD32(a) + 0x1c), a, size, 16, 0) : 0;
    if (!more) return;
    memset(G2H(more), 0, size);
    memcpy(G2H(more), G2H(rows), 8 * GAME_ROWS);
    ST32(m + M_ROWS, more), ST32(m + M_NROWS, GAME_ROWS + 1);
    call4(c, LD32(LD32(a) + 0x34), a, rows, 0, 0);
}

static void fill(Cpu *c) {
    uint32_t m = c->r[0], cur = m + M_CUR;
    fnhook_call_next(c, FN_FILL);
    if (!has_room(m)) return;
    Other o[3];
    uint32_t members;
    int n = others(c, o, &members), can = 0;
    for (int i = 0; i < n; i++) can |= o[i].can == LDN_KICK_READY;
    if (shown(m) != (n > 0)) {  // the row comes or goes: the cursor stays on the item it was on
        uint32_t at = cursor_at(cur);
        ST16(cur + CUR_TOTAL, (uint16_t)(GAME_ROWS + (n > 0)));
        if (n > 0 && at >= OUR_ROW) ST8(cur + CUR_ROW, LD8(cur + CUR_ROW) + 1);
        if (n == 0 && at > OUR_ROW) ST8(cur + CUR_ROW, LD8(cur + CUR_ROW) - 1);
    }
    if (n == 0) return;
    uint32_t rows = LD32(m + M_ROWS), help = LD32(m + M_HELP);
    for (uint32_t i = GAME_ROWS; i > OUR_ROW; i--) {
        memcpy(G2H(rows + 8 * i), G2H(rows + 8 * (i - 1)), 8);
        memcpy(G2H(help + 12 * i + 4), G2H(help + 12 * (i - 1) + 4), 8);
    }
    put_str(g.label, text(UI_TEXT("Kick Player")));
    ST8(rows + 8 * OUR_ROW, can != 0);
    ST32(rows + 8 * OUR_ROW + 4, g.label);
    ST8(help + 12 * OUR_ROW + 4, 0xff);  // (none of the game's: guides draws ours)
}

static void open_sub(Cpu *c) {
    uint32_t m = c->r[0], item = c->r[1];
    fnhook_call_next(c, FN_OPEN_SUB);
    if (item != OUR_ROW || !shown(m)) return;
    g.n = others(c, g.list, &g.members);
    if (g.n) call4(c, FN_SUB_ROWS, m, (uint32_t)g.n, 1, 0);
    c->r[0] = g.n > 0;
}

static void fill_sub(Cpu *c) {
    uint32_t m = c->r[0];
    fnhook_call_next(c, FN_FILL_SUB);
    if (LD32(m + M_ITEM) != OUR_ROW || !shown(m)) return;
    uint32_t rows = LD32(m + M_SUB), help = LD32(m + M_SUB_HELP);
    for (uint32_t i = 0; i < (uint32_t)g.n; i++) {
        char s[160];
        show_name(s, sizeof s, &g.list[i]);
        put_str(g.names[i], s);
        ST8(rows + 8 * i, g.list[i].can == LDN_KICK_READY);
        ST32(rows + 8 * i + 4, g.names[i]);
        ST8(help + 12 * i + 4, 0xff);
    }
}

static void help_line(Cpu *c, const char *s) {
    put_str(g.help, text(s));
    call7(c, FN_HELP, 4, 0, 1, 14, 0, 1, g.help);  // (CommonMsg 14: "%s")
}
static void guides(Cpu *c) {
    uint32_t m = c->r[0];
    if (shown(m) && LD32(m + M_STATE) == 0 && cursor_at(m + M_CUR) == OUR_ROW)
        help_line(c, LD8(LD32(m + M_ROWS) + 8 * OUR_ROW) ? UI_TEXT("Kick a player out of the quest and your Hub.\r\n(Only the Hub's host can do this.)")
                                                         : UI_TEXT("Can't tell which player is which in this Hub,\r\nso this player can't be kicked."));
    fnhook_call_next(c, FN_GUIDES);
}
static void sub_help(Cpu *c) {
    uint32_t m = c->r[0], i;
    if (shown(m) && LD32(m + M_ITEM) == OUR_ROW && (i = cursor_at(m + M_SUB_CUR)) < (uint32_t)g.n)
        help_line(c, g.list[i].can == LDN_KICK_READY ? UI_TEXT("Choose a player to kick.")
                                                     : UI_TEXT("Can't tell which player is which in this Hub,\r\nso this player can't be kicked."));
    fnhook_call_next(c, FN_SUB_HELP);
}

// A player picked: the window, then the kick. As Abandon Quest's (0x877ee0's item 12).
static uint32_t run_kick(Cpu *c, uint32_t m) {
    uint32_t i = LD32(m + M_SUBITEM);
    if (LD32(m + M_STEP) == 0) {
        if (i >= (uint32_t)g.n) return 2;
        g.pick = g.list[i];
        char s[512], who[160];
        show_name(who, sizeof who, &g.pick);
        int n = snprintf(s, sizeof s, "<COL 0080FFFF>%s</COL>\r\n\r\n%s\r\n%s\r\n\r\n", text(UI_TEXT("Kick Player")),
                         text(UI_TEXT("Kick this player from your Hub?")), who);
        if (n > 0 && n < (int)sizeof s) snprintf(s + n, sizeof s - (size_t)n, text(UI_TEXT("They can't rejoin for %d minutes.")), BAN_MIN);
        put_str(g.ask, s);
        ST32(m + M_STEP, 1);
        call7(c, FN_ASK, 4, g.ask, 1, 0, 0, 0, 0);
        call4(c, FN_ASK_GUIDES, 2, 1, 0, 0);
        return 0;
    }
    uint32_t answer = call4(c, FN_ANSWER, 0, 0, 0, 0);
    if (answer != 1 && answer != 2) return 0;
    call4(c, FN_ASK_CLOSE, 0, 0, 0, 0);
    if (answer == 2) return 2;
    Other now[3];
    others(c, now, &g.members);  // (the members as they are now; ldn_kick checks that the slot is still the same player's)
    if (!ldn_kick(g.pick.slot, g.members, g.pick.ip, g.pick.name)) call4(c, FN_SOUND, 0, 3, 0, 0);
    return 4;
}

static void run(Cpu *c) {
    uint32_t m = c->r[0], item = LD32(m + M_ITEM);
    if (!shown(m) || item < OUR_ROW || item > GAME_ROWS) {
        fnhook_call_next(c, FN_RUN);
        return;
    }
    if (item == OUR_ROW) {
        c->r[0] = run_kick(c, m);
        return;
    }
    ST32(m + M_ITEM, item - 1);
    fnhook_call_next(c, FN_RUN);
    if (LD32(m + M_ITEM) == item - 1) ST32(m + M_ITEM, item);
}

void questkick_init(void) {
    g.label = hle_alloc(512), g.help = hle_alloc(512), g.ask = hle_alloc(512), g.entry = hle_alloc(16);
    for (int i = 0; i < 3; i++) g.names[i] = hle_alloc(512);
    fnhook_set_outer(FN_CTOR, hle_register("questkick:ctor", ctor));
    fnhook_set_outer(FN_FILL, hle_register("questkick:fill", fill));
    fnhook_set_outer(FN_OPEN_SUB, hle_register("questkick:open_sub", open_sub));
    fnhook_set_outer(FN_FILL_SUB, hle_register("questkick:fill_sub", fill_sub));
    fnhook_set_outer(FN_RUN, hle_register("questkick:run", run));
    fnhook_set_outer(FN_GUIDES, hle_register("questkick:guides", guides));
    fnhook_set_outer(FN_SUB_HELP, hle_register("questkick:sub_help", sub_help));
}
