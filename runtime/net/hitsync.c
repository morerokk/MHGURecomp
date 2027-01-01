// Multiplayer: melee and bow/bowgun hits count as the hunter who made them saw them ([Multiplayer] LagCompensation, env MHGU_LAGCOMP).
//
// In the original game every game checks every hunter's hits against its own copy of the monster, but only the game that
// runs the monster (its owner) applies them: a client's swing, or the arrow its copy fires on the owner's game, counts only
// if that copy also connects. Here the hunter's own game reports each weapon hit it saw, and the owner applies the report
// and ignores what its copy of that hunter does (a copy's arrows still fly and show their sparks there). Each hit is counted
// once: the owner drops its copy's hit in full, and a report travels the reliable link (ldn_send_aux, or in crossplay
// a UDP broadcast: below), once. A shot that
// hits several times (Rapid's arrows, Pierce) reports each hit. Only direct weapon hits and bow / bowgun shells on large
// monsters: kinsects, phials, gunlance shells, thrown items, cannons and Palicoes stay as they are.
//
// A hit doesn't touch the monster's HP. It adds to per-update fields of the status block (*(monster + 0x1428)), all of
// them in one place:
//   +0x3a0 u16 flags         +0x444 u8 hit this update
//   +0x484 u8 reaction kind, +0x485 u8, +0x486 s16 direction, +0x4e4 u8 attacker slot, +0x4f0 vec4 where: the strongest
//                            hit of the update (by the table behind 0x267254)
//   +0x488 s16 x38           part damage (8), its per-special copies, statuses, KO (+0x4d2)
//   +0x4d8 s16 x4            more statuses, mount    +0x4e0 u32 flags    +0x4e5 u8 who mounted    +0x4e6, +0x4e7 u8
// and the monster's update (0x297ddc, a no-op unless this game runs the monster) turns them into HP, part damage, KO.
// 0x37260c clears them at the start of the next collision update. So the report is the change a hit made to these
// fields, and the owner adds it just before 0x297ddc, where the game's own code then does everything else (flinches,
// breaks, KOs). Aggro is separate: 0x29dd40 is recorded, and called on the owner. The list of attack numbers that have
// hit (+0x448: one hit per number and swing) isn't part of a report and isn't undone on the owner.
//
// The messages reach everyone in the hub, also those in another quest; an owner applies a report only from a slot
// that has a hunter in its own quest (in_quest), so another quest's hits never land on this quest's monster.
//
// Mixed versions: no change to the link protocol. A game that has this on says so (Hello, to all, every second and when
// it changes); an owner ignores its copy of a hunter, and applies that hunter's reports, only while it hears that
// hunter's Hello and has this on itself. A game without this drops the unknown messages (the F_AUX handlers check their
// magic number), and its hits work as they always did, in either role. Shots are reported as their own message
// (M_SHOT) and announced by a flag at the end of the Hello, so a build that only knows melee reports drops them and
// goes on counting its copy's shots; and an owner counts its copy's shots from a hunter whose Hello doesn't have the flag.
//
// Crossplay (a Ryujinx LDN lobby or a suyu-style room): F_AUX doesn't travel there, so the same messages go as UDP
// broadcasts on port 47318 of the local play network, which is what the emulators' Lag Compensation Forge plugin
// (this file ported to Forge) sends and listens to: players on the port and players on an emulator with the plugin
// report to each other. Games without either never open that port. The plugin itself isn't started in the port
// (forge.c), so hits are never reported twice.
//
// Reports are the hunter's own game's word, so an owner stops using them for the rest of the quest, and counts that
// hunter's copy's hits as the original game does, from a hunter who plays something this game doesn't have (a mod it
// lacks; with the same mods on both games nothing changes) or whose reports don't fit what its copy does (trust_*):
//   - a weapon class or weapon this game has no data for (equipcheck.c stands a Great Sword in, or the game swaps the
//     weapon for an empty one), or a hunting style with no w<class>_m<style> archive here;
//   - two weapon actions within a minute that this game's code has nothing for (the weapon's action switch, player
//     vtable +0x324, or +0x7cc for 800 and up: past its last case, or a case that is its default, which ends the
//     action), that this game's own hunter hasn't run either, and that this game then ended at once. A mod's new move
//     in an empty slot shows up as such an action on its copy (netPlAction, 0x3ff308). Nothing is a fixed list: each
//     game reads its own code, so a mod that adds cases, or runs the action some other way (the copy keeps it going), or
//     hooks the switch (then that weapon isn't judged), makes those actions known on that game;
//   - damage: each report is paired with its copy's hit on the same monster within PAIR_NS (the copy hits about one
//     network delay after the hunter, the report arrives about one delay after the hit), and only a pair on the same
//     part counts: with lag the monster stands and turns differently on the two games, so an honest hunter's swing at
//     the head is a hit on a leg here, for far less damage. After PAIR_MIN such pairs, reports adding up to more than
//     PAIR_RATIO times the copy's hits, and PAIR_HIGH of the pairs each over it (a damage cheat counted only on the
//     hunter's own game raises every hit; a swing paired with the next one only some). Unpaired hits don't count.
// Autokick ([Multiplayer] AutokickCheaters, default Off): in a hub this game hosts (whoever posted the quest), the checks
// run with lag compensation off too, and a weapon class, a style or weapon actions this game has nothing for
// (TRUST_KICK: never the damage, which real lag can trip, nor an unknown weapon piece) send that hunter away from the
// hub (ldn.c ldn_autokick: a notice to that player, the link cut, a 5-minute ban). Outside a quest (the Hub) the
// copies' weapon class and style are checked twice a second, for that alone, and must stay the same unknown ones for
// TOWN_NS: back from a quest the game first makes the Hub's copies from the records it has kept, and their own games'
// data can replace those a moment later. In a quest nobody is sent away once it's over (complete, failed, the rewards).
// Two mods that use only actions the game has are told by how they use them: walking while drinking, and the moves of a
// hunting style that isn't the hunter's (autokick_action).
// Only a copy this game has is judged: a hunter in a quest the host isn't in is judged once back in the Hub (class and
// style only).
//
// Debug: MHGU_LOG_HITSYNC=1 logs each report and copy's hit and adds up per hunter what a report said against what the
// hunter's copy did on the owner (how much the original game would have lost or added). MHGU_HITSYNC_DIFF=1 instead
// logs every byte range one hit changes on the monster (for checking the list above).
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../config.h"
#include "../hle.h"
#include "../romfs.h"
#include "net.h"

// Game data (main, v1.4.0; runtime addresses)
#define FN_HIT        0x370968u   // (hit system, attack, target, ...): one attack against one target, on every game
#define FN_EN_APPLY   0x297ddcu   // (monster): this update's hits into its HP, parts, KO, on the owner
#define FN_AGGRO      0x29dd40u   // (monster, kind 0 = hunter, slot, damage, [sp] flag): the monster's aggro
#define FN_RANK       0x267254u   // (-, reaction kind): its rank: a stronger hit replaces a weaker one's reaction
#define G_SPLAYER     0x1a85b58u  // sPlayer *: +0x1c the 4 player slots
#define G_MEMBER      0x1a8ca48u  // +0x30: the local player's slot
#define EN_INFO       0x1428u     // monster: status block pointer
#define EN_REACT      0x142cu     // monster: f32 and bytes the hit sets, read by its update (reset after 0x297ddc)
#define EN_REACT_SIZE 8u
#define EN_RUNS       0x7420u     // monster: u8, this game runs it
#define INFO_ID       0x1b6u      // u16 network id: large monsters below 10000
#define INFO_HP       0x370u
#define ZAKO_FIRST    10000u
#define AT_TYPE       0x3au       // attack: u8. 8, 9, 0x45: shots
#define AT_OWNER      0xcu        // attack: its player (AT_VIA 0), or the object that made it (a shell)
#define AT_VIA        0x10u       // attack: u8, 0: the weapon itself; else made by something the player threw or fired
#define AT_KIND       0x6du       // attack: u8, 1: a hunter's
#define AT_NO_PLAYER  0x6eu       // attack: u8, 0: AT_SHOOTER is valid
#define AT_SHOOTER    0x70u       // attack: its player (with AT_VIA other than 0)
#define KIND_HUNTER   1u

// Vtables of the bow and bowgun shells (uShellPlw10_*, uShellPlw04_*; w04 serves both bowguns). The game's other shells
// (gunlance, kinsect, phials, ...) have their own classes and stay as they are.
static const uint32_t SHOT_VT[] = {0x1961870u, 0x1961a08u, 0x1960820u, 0x19609b8u, 0x1960b50u};

#define P_FIRST       0x484u      // the per-update fields: +0x484 .. +0x4ff
#define P_SIZE        0x7cu
#define P(o)          ((o) - P_FIRST)
#define P_PARTS       0x488u      // s16 x38
#define N_PARTS       38
#define P_MORE        0x4d8u      // s16 x4
#define N_MORE        4
#define P_FLAGS       0x4e0u
#define P_KIND        0x484u
#define P_DIR         0x486u
#define P_SLOT        0x4e4u
#define P_MOUNT       0x4e5u
#define P_F6          0x4e6u
#define P_F7          0x4e7u
#define P_POS         0x4f0u
#define I_FLAGS       0x3a0u
#define I_HIT         0x444u

#define MAGIC         0xE7u        // aux message (emsync.c's claims are 0xE5, hpscale.c's settings 0xE6)
enum { M_HELLO, M_REPORT, M_SHOT };
#define HELLO_NS      1000000000ull
#define HELLO_STALE   3500000000ull
#define HELLO_SHOTS   1u          // Hello's caps: this hunter reports its shots
#define QUEUE         128
#define QUEUE_STALE   3000000000ull
#define MAX_ADD       16000       // a part's damage or the like from one hit: more is a damaged or hostile message
#define UDP_PORT      HITSYNC_UDP_PORT  // crossplay: the Forge plugin's port (lagcomp.nro)

typedef struct { uint8_t magic, kind, slot, on, caps; } Hello;  // (older builds send the first 4 bytes, and read only those)

typedef struct {
    uint8_t magic, kind, slot, has_kind;
    uint16_t id, seq;
    int16_t parts[N_PARTS], more[N_MORE];
    uint32_t flags, react_f;
    uint16_t info_flags;
    uint8_t react_kind, react_b, mount, f6, f7, react_b0;
    int16_t dir;
    uint8_t react_b1, att;
    int32_t aggro, aggro_flag;
    float pos[4];
} Report;

static volatile uint64_t g_hello[4];
static volatile uint8_t g_caps[4];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { Report r; uint64_t at; } g_q[QUEUE];
static volatile int g_nq;
static uint16_t g_seq;

// What the hit being run does with aggro: 1 add it up for the report, 2 drop it (the owner's copy of a reporting hunter).
static __thread int t_aggro;
static __thread int t_aggro_sum, t_aggro_flag;

static struct { uint32_t sent, sent_dmg, applied, applied_dmg, copy, copy_dmg; } g_st[4];
static bool g_log;

static bool sane(uint32_t a) { return a >= 0x08000000u && a < 0xF0000000u && !(a & 3); }
static bool active(void) { return config_live_lag_compensation() && ldn_net_up(); }
// [Multiplayer] AutokickCheaters in a hub we host: the trust checks' sure signs of a mod we lack send that hunter away
// (ldn_autokick), with lag compensation on or off.
static bool autokicking(void) { return config_live_autokick() && ldn_hosting(); }
static bool judging(void) { return ldn_net_up() && (config_live_lag_compensation() || autokicking()); }

// A message to every other game: the link's F_AUX, or in crossplay a UDP broadcast on UDP_PORT (as the plugin sends).
static void hs_send(const void *m, uint32_t len) {
    if (!ldn_crossplay()) { ldn_send_aux(m, len); return; }
    VPacket p = {ldn_own_ip(), ldn_broadcast_ip(), UDP_PORT, UDP_PORT, VPROTO_UDP, 0, 0};
    ldn_send(&p, m, len);
}

static volatile uint8_t g_distrust[4];  // TRUST_* reasons: this quest, that hunter's reports aren't used
static bool reports(int slot, uint64_t now) { return g_hello[slot] && now - g_hello[slot] < HELLO_STALE && !g_distrust[slot]; }
static bool reports_shots(int slot, uint64_t now) { return reports(slot, now) && (g_caps[slot] & HELLO_SHOTS); }

// A bow or bowgun shell's attack, from a hunter: fills *player with that hunter.
static bool shot_of(uint32_t at, uint32_t *player) {
    if (LD8(at + AT_NO_PLAYER)) return false;
    uint32_t shell = LD32(at + AT_OWNER);
    if (!sane(shell)) return false;
    uint32_t vt = LD32(shell);
    for (unsigned i = 0; i < sizeof SHOT_VT / sizeof SHOT_VT[0]; i++)
        if (vt == SHOT_VT[i]) { *player = LD32(at + AT_SHOOTER); return true; }
    return false;
}

static int local_slot(void) {
    uint32_t mem = LD32(G_MEMBER);
    int s = sane(mem) ? (int)LD32(mem + 0x30) : -1;
    return s >= 0 && s < 4 ? s : -1;
}

// That slot has a hunter in this game's quest. The messages go to the whole hub and a hunter keeps its hub slot in
// any quest, so a report can come from a hunter in another quest, about that quest's monster with the same network id
// (0 for the first large one of any quest): sPlayer's slots hold only this quest's hunters.
static bool in_quest(int slot) {
    uint32_t sp = LD32(G_SPLAYER);
    return sane(sp) && slot >= 0 && slot < 4 && sane(LD32(sp + 0x1c + 4u * (uint32_t)slot));
}

static int slot_of(uint32_t player) {
    uint32_t sp = LD32(G_SPLAYER);
    if (!sane(sp) || !sane(player)) return -1;
    for (int i = 0; i < 4; i++)
        if (LD32(sp + 0x1c + 4u * (uint32_t)i) == player) return i;
    return -1;
}

static bool large(uint32_t en, uint32_t *info) {
    if (!sane(en)) return false;
    uint32_t in = LD32(en + EN_INFO);
    if (!sane(in)) return false;
    *info = in;
    return LD16(in + INFO_ID) < ZAKO_FIRST;
}

// ---- Whose reports to use (the header's list). All of it on the game's thread, apart from trust_tick.
#define FN_PL_ACTION  0x3ff308u   // netPlAction's apply (message r0, the copy r1): sets the copy's action through "do"
#define PL_ACT_ST     0x2506u     // u16 the current action's group, u16 its number at +0x250a
#define PL_ACT_NO     0x250au
#define PL_INFO       0x13c4u     // *: the hunter's equipment record
#define REC_CLASS     0x4d4u      // u8 weapon class (15: a Prowler)
#define REC_STYLE     0x4d9u      // u8 hunting style (0 Guild .. 5 Valor in the original game)
#define REC_WEAPON    0x18u       // the weapon piece: u16 kind (& 0x1f) at +4, u16 id at +6
#define PL_NAME       0x514u      // (in the record) the hunter's name, 32 bytes
#define CLASS_PALICO  15u
#define KIND_WEAPON_FIRST 7u
#define KIND_WEAPON_LAST  21u
#define ACT_WEAPON    0x10u       // the weapon's own actions (0x4b8178: below 800 vtable +0x324, else +0x7cc)
#define VT_ACTS       0x324u
#define VT_ACTS_HI    0x7ccu
#define ACTS_HI       800u
#define FN_EQ_LOOKUP  0x33c208u   // (manager, piece kind, id): the piece's data, 0 if this game has none
#define EQ_MGR_LIT    0x46ee4cu   // f_46ec84's literal: from 0x46ece8, the GOT entry of the manager's pointer
#define G_SQUEST      0x1a8ad90u  // sQuest *: +0xa4 the quest being played (cQuestData, +8 its number)
#define SQ_STATE      0x50u       // u8 there: 2 the hunt is on, 3 complete, 4 the rewards
#define TOWN_NS       10000000000ull  // Hub: an unknown class or style, the same all this time, before an autokick
#define TOWN_GAP_NS   2000000000ull   // ... with no more than this between two looks (a loading screen starts it anew)
#define BAD_MOVE_NS   60000000000ull
#define PAIR_NS       1500000000ull
#define PAIR_MIN      20
#define PAIR_RATIO_X10 13         // 1.3
#define PAIR_HIGH_X4  3           // 3/4
enum { TRUST_WEAPON = 1, TRUST_STYLE = 2, TRUST_MOVES = 4, TRUST_DAMAGE = 8, TRUST_CLASS = 16 };
// What an autokick acts on: only the signs nothing but a mod gives. Not the damage check (real lag can trip it) nor an
// unknown weapon piece (id 0 can also be the game taking a weapon off).
#define TRUST_KICK (TRUST_CLASS | TRUST_STYLE | TRUST_MOVES)

uint32_t equipcheck_panel_class(uint32_t rec);  // (equipcheck.c) the class a Great Sword stands in for
bool equipcheck_class_known(uint32_t cls);

static bool g_trust_log;  // (debug) MHGU_LOG_TRUST=1: every copy action checked, the action switches read
static volatile int g_trust_reset;
static uint32_t g_slot_pl[4];  // the copy the state below is about
static uint64_t g_bad_at[4];
static struct { uint32_t pl, st, no; uint64_t at; } g_pend[4];  // a copy's action with no case here, until it's clear
typedef struct { uint64_t at; uint16_t id; int part, dmg; } PHit;
#define PQ 24
static struct { PHit rep[PQ], copy[PQ]; int nrep, ncopy, pairs, high; int64_t rep_dmg, copy_dmg; } g_pair[4];

// Autokick (autokick_action): a hunter drinking, and per quest and slot the drinks it walked in, another style's moves
typedef struct { uint32_t pl; uint64_t at; float x, z, lx, lz; uint16_t face, lface; uint8_t steps; bool gulp; } Drink;  // pl 0: not
static Drink g_drink[4], g_own_drink;
static uint8_t g_drinks[4], g_swaps[4];

static uint32_t quest_no(void) {
    uint32_t q = LD32(G_SQUEST);
    if (!sane(q)) return 0;
    uint32_t qd = LD32(q + 0xa4);
    return sane(qd) ? LD32(qd + 8) : 0;
}

static bool hunt_on(void) {
    uint32_t q = LD32(G_SQUEST);
    return quest_no() && LD8(q + SQ_STATE) == 2;
}

static void trust_clear(int s) {
    g_distrust[s] = 0, g_bad_at[s] = 0, g_slot_pl[s] = 0, g_pend[s].pl = 0;
    memset(&g_pair[s], 0, sizeof g_pair[s]);
    g_drink[s].pl = 0, g_drinks[s] = 0, g_swaps[s] = 0;
}

// Each time before the state is used: a new quest (trust_tick saw none being played), or another copy in that slot.
static void trust_sync(int slot, uint32_t pl) {
    if (__atomic_exchange_n(&g_trust_reset, 0, __ATOMIC_ACQ_REL))
        for (int s = 0; s < 4; s++) trust_clear(s);
    if (slot >= 0 && slot < 4 && g_slot_pl[slot] != pl) {
        trust_clear(slot);
        g_slot_pl[slot] = pl;
    }
}

// Autokick: that slot's hunter (its copy pl) sent away from our hub, for a TRUST_KICK reason.
static void send_away(int slot, int why, uint32_t pl) {  // (why: LDN_KICK_*)
    char name[33] = "";
    uint32_t rec = sane(pl) ? LD32(pl + PL_INFO) : 0;
    if (sane(rec)) memcpy(name, G2H(rec + PL_NAME), 32);
    ldn_autokick(slot, why, name);
}
static void kick(int slot, int why, uint32_t pl) {
    if (!(why & TRUST_KICK) || !autokicking()) return;
    send_away(slot, why & TRUST_CLASS ? LDN_KICK_CLASS : why & TRUST_STYLE ? LDN_KICK_STYLE : LDN_KICK_MOVES, pl);
}

static void distrust(int slot, int why, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void distrust(int slot, int why, const char *fmt, ...) {
    if (g_distrust[slot] & why) {  // (known already: an autokick that couldn't be done then, e.g. before the hunt was on)
        if (hunt_on()) kick(slot, why, g_slot_pl[slot]);
        return;
    }
    char what[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(what, sizeof what, fmt, ap);
    va_end(ap);
    bool first = !g_distrust[slot];
    g_distrust[slot] |= (uint8_t)why;
    LOG("[hitsync] slot %d: %s%s\n", slot, what,
        first && active() ? ": its hit reports aren't used for the rest of this quest (its copy's hits count, as in the original game)" : "");
    if (hunt_on()) kick(slot, why, g_slot_pl[slot]);
    else if ((why & TRUST_KICK) && autokicking()) LOG("[hitsync] slot %d: not autokicked, the hunt isn't on\n", slot);
}

// -- gear
static bool piece_known(Cpu *c, uint32_t kind, uint32_t id) {
    uint32_t got = LD32(0x46ece8u + LD32(EQ_MGR_LIT)), mgr = got ? LD32(got) : 0;
    if (!sane(mgr)) return true;  // (can't tell)
    uint32_t saved[16];
    memcpy(saved, c->r, sizeof saved);
    c->r[0] = mgr, c->r[1] = kind, c->r[2] = id;
    guest_call(c, FN_EQ_LOOKUP);
    uint32_t data = c->r[0];
    memcpy(c->r, saved, sizeof saved);
    return data != 0;
}

static bool style_known(uint32_t cls, uint32_t style) {
    static int8_t known[32][8];  // 0 not looked up, 1 yes, -1 no
    int8_t *k = style < 8 ? &known[cls & 31][style] : NULL;
    if (k && *k) return *k > 0;
    char path[64];
    snprintf(path, sizeof path, "nativeNX/arc/player/quest/w%02u_m%u.arc", cls, style);
    bool yes = romfs_host_path(path) != NULL;
    if (k) *k = yes ? 1 : -1;
    return yes;
}

static void check_gear(Cpu *c, int slot, uint32_t pl) {
    uint32_t rec = LD32(pl + PL_INFO);
    if (!sane(rec)) return;
    uint32_t cls = equipcheck_panel_class(rec);
    if (cls == CLASS_PALICO) return;
    if (!equipcheck_class_known(cls)) { distrust(slot, TRUST_CLASS, "weapon class %u isn't in this game", cls); return; }
    uint32_t w = rec + REC_WEAPON, kind = LD16(w + 4u) & 0x1fu, id = LD16(w + 6u);
    if (kind >= KIND_WEAPON_FIRST && kind <= KIND_WEAPON_LAST && (!id || !piece_known(c, kind, id)))  // (0: the game took it off)
        distrust(slot, TRUST_WEAPON, "its weapon (kind %u, id %u) isn't in this game", kind, id);
    uint32_t style = LD8(rec + REC_STYLE);
    if (!style_known(cls, style)) distrust(slot, TRUST_STYLE, "hunting style %u of weapon class %u isn't in this game", style, cls);
}

// Outside a quest (the Hub): only for an autokick, the weapon type and style its copy shows (no trust state there).
// From hitsync_tick (the Hub's copies get no netPlAction). One look proves nothing: a copy can be made from a record that
// is about to be replaced (seen: back from a quest, a copy with an unknown class, made again with the right one 1 ms later).
static void check_gear_town(int slot, uint32_t pl) {
    static struct { uint32_t pl, cls, style; uint64_t since, seen, said; } g[4];  // the unknown gear that slot shows
    uint32_t rec = sane(pl) ? LD32(pl + PL_INFO) : 0;
    uint32_t cls = sane(rec) ? equipcheck_panel_class(rec) : CLASS_PALICO, style = sane(rec) ? LD8(rec + REC_STYLE) : 0;
    int why = cls == CLASS_PALICO ? 0 : !equipcheck_class_known(cls) ? TRUST_CLASS : !style_known(cls, style) ? TRUST_STYLE : 0;
    uint64_t now = plat_now_ns();
    if (!why) {
        if (g[slot].pl && sane(rec)) LOG("[hitsync] slot %d in town: gear this game has after all\n", slot);
        g[slot].pl = 0;
        return;
    }
    if (g[slot].pl != pl || g[slot].cls != cls || g[slot].style != style || now - g[slot].seen > TOWN_GAP_NS) {
        g[slot].pl = pl, g[slot].cls = cls, g[slot].style = style, g[slot].since = now;
        if (!g[slot].said || now - g[slot].said > 10000000000ull) {
            g[slot].said = now;
            LOG("[hitsync] slot %d in town: %s %u isn't in this game (sent away if it stays so)\n", slot,
                why == TRUST_CLASS ? "weapon class" : "hunting style", why == TRUST_CLASS ? cls : style);
        }
    }
    g[slot].seen = now;
    if (now - g[slot].since >= TOWN_NS) kick(slot, why, pl);
}

static void town_tick(void) {
    static uint64_t next;
    uint64_t now = plat_now_ns();
    if (now < next) return;
    next = now + 500000000ull;
    uint32_t sp = LD32(G_SPLAYER);
    int me = local_slot();
    for (int s = 0; sane(sp) && me >= 0 && s < 4; s++) {
        uint32_t pl = LD32(sp + 0x1c + 4u * (uint32_t)s);
        if (s != me) check_gear_town(s, pl);  // (0: nobody there)
    }
}

// -- actions: the weapon's action switch, as this game's code has it
#define SW_MAX 24
typedef struct { uint32_t fn, bias, count, base, def; bool ok; uint8_t ran[128]; } Sw;  // ran: this game's hunter (n < 1024)
static Sw g_sw[SW_MAX];
static int g_nsw;
static pthread_mutex_t g_swlock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t arm_imm(uint32_t w) {
    uint32_t r = ((w >> 8) & 0xfu) * 2u, v = w & 0xffu;
    return r ? (v >> r) | (v << (32u - r)) : v;
}

// `movw rX, #0x250a; ldrh rX, [r4, rX]; [sub rX, rX, #bias;] cmp rX, #last; bhi default; add rY, pc, #4;
// ldr rX, [rX, rY]; add pc, rX, rY; .word case offsets from the table...` within its first 16 words.
static bool sw_parse(uint32_t fn, Sw *s) {
    uint32_t w;
    if (fnhook_get(fn) || fnhook_entry_word(fn, &w) || fnhook_entry_word(fn + 4u, &w)) return false;  // (hooked here)
    bool num = false;
    for (uint32_t i = 0; i < 16; i++) {
        uint32_t a = fn + 4u * i;
        w = LD32(a);
        if ((w & 0x0ff00000u) == 0x03000000u && (((w >> 4) & 0xf000u) | (w & 0xfffu)) == PL_ACT_NO) {
            num = true;
        } else if (num && !s->count && (w & 0x0ff00000u) == 0x02400000u) {  // sub rd, rn, #imm
            s->bias = arm_imm(w);
        } else if (num && !s->count && (w & 0x0ff0f000u) == 0x03500000u) {  // cmp rn, #imm
            uint32_t b = LD32(a + 4u);
            if ((b & 0xff000000u) != 0x8a000000u) return false;  // bhi
            s->count = arm_imm(w) + 1u;
            s->def = a + 12u + (uint32_t)((int32_t)(b << 8) >> 6);
        } else if (s->count && (w & 0x0fe0f000u) == 0x0080f000u) {  // add pc, rn, rm
            s->base = a + 4u;
            return s->count < 4096u;
        }
    }
    return false;
}

static Sw *sw_of(uint32_t fn) {
    for (int i = 0; i < g_nsw; i++)
        if (g_sw[i].fn == fn) return &g_sw[i];
    Sw *s = &g_sw[g_nsw < SW_MAX ? g_nsw++ : SW_MAX - 1];
    memset(s, 0, sizeof *s);
    s->fn = fn;
    s->ok = sw_parse(fn, s);
    if (g_trust_log) {
        int empty = 0;
        for (uint32_t k = 0; s->ok && k < s->count; k++) empty += s->base + LD32(s->base + 4u * k) == s->def;
        LOG("[trust] action switch %08x: %s, %u cases from %u, %d of them the default %08x\n", fn, s->ok ? "read" : "not judged (hooked or unknown)",
            s->count, s->bias, empty, s->def);
    }
    return s;
}

// 1: the player's weapon has nothing for that action number (0: it has, -1: can't tell). mark: this game's own hunter
// runs it (a mod here gives it a meaning), so it never counts against another's.
static int move_empty(uint32_t pl, uint32_t no, bool mark) {
    uint32_t vt = LD32(pl);
    if (vt < 0x200000u || (vt & 3u)) return -1;
    uint32_t fn = LD32(vt + (no < ACTS_HI ? VT_ACTS : VT_ACTS_HI));
    if (!fn) return -1;
    pthread_mutex_lock(&g_swlock);
    Sw *s = sw_of(fn);
    int r = -1;
    if (s->ok && no >= s->bias) {
        uint32_t k = no - s->bias;
        bool empty = k >= s->count || s->base + LD32(s->base + 4u * k) == s->def;
        bool ran = k < 1024u && (s->ran[k >> 3] >> (k & 7u) & 1u);
        if (empty && mark && k < 1024u && !ran) {
            s->ran[k >> 3] |= (uint8_t)(1u << (k & 7u));
            LOG("[hitsync] this game's hunter ran weapon action %u, which the weapon's code has no case for (a mod's): "
                "other hunters may too\n", no);
        }
        r = empty && !ran && !mark;
    }
    pthread_mutex_unlock(&g_swlock);
    return r;
}

// A copy's action the switch has no case for counts only once this game itself ended it (the default case swaps it for
// another through vtable +0x2f4 on the copy's next update), before any new action arrived for it: a mod here that runs
// that action some other way keeps it going, and then it never counts.
#define KEPT_NS 300000000ull  // still running after this: something here runs it

static void bad_move(int slot, uint32_t no) {
    uint64_t now = plat_now_ns();
    LOG("[hitsync] slot %d's copy started weapon action %u, which this game has nothing for (it ended it at once)\n", slot, no);
    if (g_bad_at[slot] && now - g_bad_at[slot] < BAD_MOVE_NS)
        distrust(slot, TRUST_MOVES, "two weapon actions this game has nothing for within a minute (the last %u)", no);
    g_bad_at[slot] = now;
}

// The pending action of that slot: ended by this game (counts), still running (doesn't), or not yet known.
static void pend_check(int slot, uint64_t now, bool replaced) {
    if (!g_pend[slot].pl) return;
    trust_sync(-1, 0);  // (one from the last quest: its copy's address can be another's now)
    uint32_t pl = g_pend[slot].pl;
    if (!pl) return;
    if (slot_of(pl) != slot) { g_pend[slot].pl = 0; return; }  // (that copy is gone)
    bool same = LD16(pl + PL_ACT_ST) == g_pend[slot].st && LD16(pl + PL_ACT_NO) == g_pend[slot].no;
    if (same && !replaced && now - g_pend[slot].at < KEPT_NS) return;
    if (!same) bad_move(slot, g_pend[slot].no);
    else if (g_trust_log) LOG("[trust] slot %d's copy kept action %u running: something here runs it\n", slot, g_pend[slot].no);
    g_pend[slot].pl = 0;
}

// -- Autokick only: two mods that send nothing unknown. Both are read from what that hunter's game says (its messages),
// never from this game's copy moving on by itself, and only a kick follows: its hit reports stay in use.
//
// Walking while drinking (a "Rise" style potion mod): the mod keeps the game's own drinking actions (0001:085, then 0001:087;
// only drinks, pills and the like use them) and moves the hunter during them. The original game takes no input there and
// never turns the hunter: 0.0 degrees in some 200 drinks with the stick held every way, under a monster's attacks and
// pushes (one moved a hunter 161 units), with Speed Eating, and with lag and lost packets; a hit ends the drink with an action of
// its own (group 0040) before the first position after it. So being moved says nothing. A drink counts only when the
// hunter walks: from one position its game sends to the next (~7.5 a second) a step of a walk's length (the mod's: 14-22),
// the way it faces, while it faces another way than when the drink began; DRINK_STEPS of those, and DRINK_MANY such drinks
// in a quest. Looked at only until DRINK_TO_NS, before the fastest honest drink is over: its hunter can walk off
// then, and the message that says so can come late. Speed Eating plays it 1.7 times as fast (2.1 s), a Guild hunter's SP
// State cuts both halves short (2.6 s, its second half 0001:312, which isn't looked at anyway), both together 1.53 s. Not Prowlers, whose actions are numbered their own way.
//
// Changing the hunting style in a hunt (Flex Style): the style is changed in that hunter's own game only, so its record here
// keeps the old one, and its moves are the new style's. The game's archives say which styles have a command for an action
// (one file per command, plcmd_com_0x<group>_<number>, in w<class>_m<style> and com_m<style>): an action that exactly one
// style has, and not the hunter's, can't come from its buttons. SWAP_ACTS: the ones looked at, which every weapon's archives
// give to one style only and the game's code never starts by itself. Still read from the archives, so a mod in this game
// that gives another style such a command makes it known. Alchemy has such actions too, but the code starts some of them:
// there it is the barrel taken out (ACT_BARREL), which no command starts, only using item 246 (0x4f8190's case for it), the
// Alchemy Barrel. Hunter Arts are actions of their own (group 0x4000, or the weapon's): Absolute Evasion isn't Adept's evade.
// A change to Guild or Striker doesn't show.
//
// Not judged when this game has the mod too, whatever else the player runs: a plugin here hooks the drinking (FN_DRINK) or
// has given the item box's style menu a seventh row (STYLE_ROW7: Flex Style does as it loads, chosen or not), or this
// game's own hunter has done it. Nor when the player's mods are all in this game (ldn.c only_our_mods).
#define FN_PL_POS     0x3ffff4u   // netPlPositionQuest's apply (message r0, the copy r1): where it goes, its heading, HP
#define FN_DRINK      0x4fafc4u   // (player): the end of a drink, what the item does (0001:087)
#define FN_PL_STYLE   0x468818u   // (player): the hunting style in its record: vtable +0x168 of an ordinary hunter
#define VT_STYLE      0x168u
#define PL_TO_X       0x1480u     // a copy: f32 where its game last said it is (x, y, z), and u16 its heading there
#define PL_TO_Z       0x1488u
#define PL_TO_FACE    0x14a0u
#define PL_X          0x40u       // a hunter: f32 x, y, z, and u16 its heading (65536: a full turn)
#define PL_Z          0x48u
#define PL_FACE       0xfecu
#define ACT_COMMON    1u
#define ACT_DRINK     85u         // taking the item out (1.4 s; the mod: 0.6 s)
#define ACT_DRINK_END 87u         // drinking (2.2 s; the mod: up to 3.9 s)
#define DRINK_TO_NS   1400000000ull  // since its start (the original's end: 3.5 s; at its fastest 1.53)
#define DRINK_TURN    4551           // 25 degrees, from the heading it began with
#define DRINK_STEP_MIN 4.0f
#define DRINK_STEP_MAX 60.0f         // (a lost position or two makes one step of several)
#define DRINK_AHEAD   8192           // 45 degrees either side of the heading
#define DRINK_STEPS   3
#define DRINK_MANY    2
#define SWAP_MANY     3
#define COMMON_ACTS   512u
static const uint16_t SWAP_ACTS[] = {166, 169,        // Aerial: the hop
                                     171, 172, 173,   // Adept: its evade
                                     276, 277, 278};  // Valor: the sheathe stance
#define STYLE_ROW7    0x182c5b8u  // u32 after the style menu's six (row -> style: 0 1 2 3 5 4), here another table's start
#define STYLE_ROW7_IS 0x000e0013u
#define ACT_BARREL    270u
#define STYLE_ALCHEMY 4u
static volatile bool g_have_drink, g_have_swap;  // this game's own hunter has done it

static int turned(uint32_t a, uint32_t b) { return abs((int)(int16_t)(uint16_t)(a - b)); }

static void drink_start(Drink *d, uint32_t pl, uint32_t x, uint32_t z, uint32_t face) {
    *d = (Drink){.pl = pl, .at = plat_now_ns(), .x = LDF(pl + x), .z = LDF(pl + z), .face = LD16(pl + face)};
    d->lx = d->x, d->lz = d->z, d->lface = d->face;
}

// A position from that drinking hunter's game: true once per drink, at its DRINK_STEPS-th step.
static bool drink_step(Drink *d) {
    float x = LDF(d->pl + PL_TO_X), z = LDF(d->pl + PL_TO_Z), dx = x - d->lx, dz = z - d->lz, len = sqrtf(dx * dx + dz * dz);
    uint16_t face = LD16(d->pl + PL_TO_FACE), was = d->lface;
    d->lx = x, d->lz = z, d->lface = face;
    if (!d->gulp || LD16(d->pl + PL_ACT_ST) != ACT_COMMON || LD16(d->pl + PL_ACT_NO) != ACT_DRINK_END) return false;
    if (plat_now_ns() - d->at > DRINK_TO_NS || turned(face, d->face) < DRINK_TURN) return false;
    if (!(len >= DRINK_STEP_MIN && len <= DRINK_STEP_MAX)) return false;  // (also not a number)
    uint32_t way = (uint32_t)(int32_t)(atan2f(dx, dz) * (65536.0f / 6.28318531f));
    if (turned(way, face) > DRINK_AHEAD && turned(way, was) > DRINK_AHEAD) return false;
    return d->steps < 255 && ++d->steps == DRINK_STEPS;
}

static bool drink_hooked(void) {
    uint32_t w;
    return fnhook_get(FN_DRINK) || fnhook_entry_word(FN_DRINK, &w) || fnhook_entry_word(FN_DRINK + 4u, &w);
}

static bool swap_mod_here(void) { return LD32(STYLE_ROW7) != STYLE_ROW7_IS; }

static void pl_pos(Cpu *c) {
    uint32_t pl = c->r[1];
    fnhook_call_next(c, FN_PL_POS);
    int slot = autokicking() && hunt_on() ? slot_of(pl) : -1;
    if (slot < 0 || slot == local_slot() || g_drink[slot].pl != pl) return;
    Drink *d = &g_drink[slot];
    bool walked = drink_step(d);
    if (g_trust_log)
        LOG("[drink] slot %d age %4llu ms msg87 %d copy %04x:%u at %.1f %.1f face %u from %.1f %.1f %u steps %u\n", slot,
            (unsigned long long)((plat_now_ns() - d->at) / 1000000), d->gulp, LD16(pl + PL_ACT_ST), LD16(pl + PL_ACT_NO), (double)d->lx,
            (double)d->lz, d->lface, (double)d->x, (double)d->z, d->face, d->steps);
    if (!walked || g_have_drink || drink_hooked()) return;
    if (g_drinks[slot] < 255) g_drinks[slot]++;
    LOG("[hitsync] slot %d walked around while drinking (%d of %d)\n", slot, g_drinks[slot], DRINK_MANY);
    if (g_drinks[slot] >= DRINK_MANY) send_away(slot, LDN_KICK_DRINK, pl);
}

// Adds the common actions that archive has commands for to has[] (bit: the style). False: it can't be read.
static bool cmds_read(const char *rpath, uint32_t style, uint8_t *has) {
    const char *path = romfs_host_path(rpath);
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f) return false;
    uint8_t head[12];
    bool ok = fread(head, 1, sizeof head, f) == sizeof head && !memcmp(head, "ARC", 4);
    int n = ok ? head[6] | head[7] << 8 : 0;
    for (int i = 0; ok && i < n; i++) {
        char e[80];
        ok = fread(e, 1, sizeof e, f) == sizeof e;
        if (!ok) break;
        e[63] = 0;  // (the entry's path)
        const char *cmd = strstr(e, "\\plcmd_com_0x0001_");
        unsigned long no = cmd ? strtoul(cmd + 18, NULL, 10) : COMMON_ACTS;
        if (no < COMMON_ACTS) has[no] |= (uint8_t)(1u << style);
    }
    fclose(f);
    return ok && n > 0;
}

// The one style that has a command for that common action (or the barrel), when it isn't this hunter's own; else -1 (its own, several
// styles', none's, or it can't be told).
static int other_style(uint32_t pl, uint32_t no) {
    static struct { int8_t read; uint8_t has[COMMON_ACTS]; } cls_acts[16];  // read: 0 not yet, 1 yes, -1 can't be
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    uint32_t vt = LD32(pl), rec = LD32(pl + PL_INFO);
    if (vt < 0x200000u || (vt & 3u) || LD32(vt + VT_STYLE) != FN_PL_STYLE || !sane(rec) || no >= COMMON_ACTS) return -1;
    uint32_t cls = LD8(rec + REC_CLASS), own = LD8(rec + REC_STYLE);
    if (cls >= CLASS_PALICO || own > 5 || !equipcheck_class_known(cls)) return -1;
    if (no == ACT_BARREL) return own == STYLE_ALCHEMY ? -1 : (int)STYLE_ALCHEMY;
    bool look = false;
    for (unsigned i = 0; i < sizeof SWAP_ACTS / sizeof SWAP_ACTS[0]; i++) look |= no == SWAP_ACTS[i];
    if (!look) return -1;
    pthread_mutex_lock(&mu);
    if (!cls_acts[cls].read) {
        bool ok = true;
        for (uint32_t s = 0; ok && s < 6; s++) {
            char path[64];
            snprintf(path, sizeof path, "nativeNX/arc/player/quest/w%02u_m%u.arc", cls, s);
            ok = cmds_read(path, s, cls_acts[cls].has);
            snprintf(path, sizeof path, "nativeNX/arc/player/quest/com_m%u.arc", s);
            ok = ok && cmds_read(path, s, cls_acts[cls].has);
        }
        cls_acts[cls].read = ok ? 1 : -1;
        if (!ok) LOG("[hitsync] the hunting styles' commands of weapon class %u can't be read: other styles' moves aren't judged\n", cls);
    }
    uint32_t has = cls_acts[cls].read > 0 ? cls_acts[cls].has[no] : 0;
    pthread_mutex_unlock(&mu);
    if (!has || (has & (has - 1u)) || (has >> own & 1u)) return -1;
    int s = 0;
    while (!(has >> s & 1u)) s++;
    return s;
}

// A copy's new action, as its game sent it.
static void autokick_action(int slot, uint32_t pl, uint32_t st, uint32_t no) {
    if (st != ACT_COMMON || (no != ACT_DRINK && no != ACT_DRINK_END)) g_drink[slot].pl = 0;
    if (st != ACT_COMMON || !autokicking() || !hunt_on()) return;
    uint32_t rec = LD32(pl + PL_INFO);
    if (no == ACT_DRINK && sane(rec) && LD8(rec + REC_CLASS) != CLASS_PALICO) drink_start(&g_drink[slot], pl, PL_TO_X, PL_TO_Z, PL_TO_FACE);
    if (no == ACT_DRINK_END && g_drink[slot].pl == pl) g_drink[slot].gulp = true;
    int s = other_style(pl, no);
    if (s < 0 || g_have_swap || swap_mod_here()) return;
    if (g_swaps[slot] < 255) g_swaps[slot]++;
    LOG("[hitsync] slot %d (hunting style %u) used common action %u, which only style %d has (%d of %d)\n", slot,
        LD8(LD32(pl + PL_INFO) + REC_STYLE), no, s, g_swaps[slot], SWAP_MANY);
    if (g_swaps[slot] >= SWAP_MANY) send_away(slot, LDN_KICK_SWAP, pl);
}

// This game's own hunter (trust_tick, each frame): what it does, others may too.
static void autokick_own(uint32_t pl) {
    static uint32_t last;
    uint32_t st = LD16(pl + PL_ACT_ST), no = LD16(pl + PL_ACT_NO), act = st << 16 | no;
    if (st != ACT_COMMON || (no != ACT_DRINK && no != ACT_DRINK_END)) g_own_drink.pl = 0;
    else if (!g_have_drink && no == ACT_DRINK && act != last) drink_start(&g_own_drink, pl, PL_X, PL_Z, PL_FACE);
    float ox = LDF(pl + PL_X) - g_own_drink.x, oz = LDF(pl + PL_Z) - g_own_drink.z;
    if (g_own_drink.pl == pl && !g_have_drink && turned(LD16(pl + PL_FACE), g_own_drink.face) >= DRINK_TURN && ox * ox + oz * oz >= 900.0f) {
        g_have_drink = true;
        LOG("[hitsync] this game's hunter walks while drinking (a mod's): other hunters may too\n");
    }
    if (act != last && st == ACT_COMMON && !g_have_swap && other_style(pl, no) >= 0) {
        g_have_swap = true;
        LOG("[hitsync] this game's hunter used common action %u, which only another hunting style has (a mod's): other hunters may too\n", no);
    }
    last = act;
}

static void pl_action(Cpu *c) {
    uint32_t pl = c->r[1];
    int slot = judging() && quest_no() ? slot_of(pl) : -1;
    if (slot >= 0 && slot != local_slot()) pend_check(slot, plat_now_ns(), true);  // (before the new action replaces it)
    fnhook_call_next(c, FN_PL_ACTION);
    if (slot < 0 || slot == local_slot()) return;
    trust_sync(slot, pl);
    check_gear(c, slot, pl);
    uint32_t st = LD16(pl + PL_ACT_ST), no = LD16(pl + PL_ACT_NO);
    autokick_action(slot, pl, st, no);
    int e = st == ACT_WEAPON ? move_empty(pl, no, false) : -1;
    if (g_trust_log) LOG("[trust] slot %d's copy: action %04x:%u%s\n", slot, st, no, e > 0 ? " (no case for it here)" : e < 0 ? "" : " (known)");
    if (e > 0) g_pend[slot].pl = pl, g_pend[slot].st = st, g_pend[slot].no = no, g_pend[slot].at = plat_now_ns();
}

// From hitsync_tick (each frame, not the game's thread): a new quest resets the state; our own hunter's action marks
// a slot its weapon's switch has no case for.
static void trust_tick(void) {
    if (!quest_no()) { __atomic_store_n(&g_trust_reset, 1, __ATOMIC_RELEASE); return; }
    int me = local_slot();
    uint32_t sp = LD32(G_SPLAYER), pl = sane(sp) && me >= 0 ? LD32(sp + 0x1c + 4u * (uint32_t)me) : 0;
    if (sane(pl) && LD16(pl + PL_ACT_ST) == ACT_WEAPON) move_empty(pl, LD16(pl + PL_ACT_NO), true);
    if (sane(pl) && autokicking()) autokick_own(pl);
}

// -- damage: a report against its copy's hit
static void pair_drop_old(PHit *q, int *n, uint64_t now) {
    int k = 0;
    for (int i = 0; i < *n; i++)
        if (now - q[i].at <= PAIR_NS) q[k++] = q[i];
    *n = k;
}

// (parts: the damage to each of the monster's 8 parts; a hit does it to one)
static void pair_add(int slot, bool report, uint16_t id, const int16_t *parts) {
    int dmg = 0, part = 0;
    for (int i = 0; i < 8; i++) {
        dmg += parts[i];
        if (parts[i] > parts[part]) part = i;
    }
    if (slot < 0 || slot > 3 || g_distrust[slot]) return;
    uint64_t now = plat_now_ns();
    typeof(g_pair[0]) *p = &g_pair[slot];
    pair_drop_old(p->rep, &p->nrep, now), pair_drop_old(p->copy, &p->ncopy, now);
    PHit *other = report ? p->copy : p->rep, *mine = report ? p->rep : p->copy;
    int *nother = report ? &p->ncopy : &p->nrep, *nmine = report ? &p->nrep : &p->ncopy;
    for (int i = 0; i < *nother; i++) {
        if (other[i].id != id) continue;
        int r = report ? dmg : other[i].dmg, cp = report ? other[i].dmg : dmg, opart = other[i].part;
        memmove(&other[i], &other[i + 1], sizeof *other * (size_t)(*nother - i - 1));
        (*nother)--;
        if (part != opart) {
            if (g_log) LOG("[hitsync] slot %d: report %d paired with its copy's %d, on another part (%d, %d): not compared\n", slot, r, cp,
                           report ? part : opart, report ? opart : part);
            return;
        }
        p->pairs++, p->rep_dmg += r, p->copy_dmg += cp;
        p->high += r * 10 > cp * PAIR_RATIO_X10;
        if (g_log) LOG("[hitsync] slot %d: report %d paired with its copy's %d, part %d (%d pairs: %lld against %lld, %d too high)\n", slot, r,
                       cp, part, p->pairs, (long long)p->rep_dmg, (long long)p->copy_dmg, p->high);
        if (p->pairs >= PAIR_MIN && p->rep_dmg * 10 > p->copy_dmg * PAIR_RATIO_X10 && p->high * 4 >= p->pairs * PAIR_HIGH_X4)
            distrust(slot, TRUST_DAMAGE, "its reports did %lld damage where its copy did %lld, in %d hits both made on the same part",
                     (long long)p->rep_dmg, (long long)p->copy_dmg, p->pairs);
        return;
    }
    if (*nmine == PQ) memmove(mine, mine + 1, sizeof *mine * (PQ - 1)), (*nmine)--;
    mine[(*nmine)++] = (PHit){now, id, part, dmg};
}

typedef struct { uint8_t p[P_SIZE], react[EN_REACT_SIZE], hit; uint16_t info_flags; } Snap;

static void snap_take(Snap *s, uint32_t en, uint32_t info) {
    memcpy(s->p, G2H(info + P_FIRST), P_SIZE);
    memcpy(s->react, G2H(en + EN_REACT), EN_REACT_SIZE);
    s->hit = LD8(info + I_HIT);
    s->info_flags = LD16(info + I_FLAGS);
}

static void snap_restore(const Snap *s, uint32_t en, uint32_t info) {
    memcpy(G2H(info + P_FIRST), s->p, P_SIZE);
    memcpy(G2H(en + EN_REACT), s->react, EN_REACT_SIZE);
    ST8(info + I_HIT, s->hit);
    ST16(info + I_FLAGS, s->info_flags);
}

static int16_t at16(const uint8_t *p, uint32_t o) { int16_t v; memcpy(&v, p + P(o), 2); return v; }

static int damage_of(const int16_t *parts) {
    int d = 0;
    for (int i = 0; i < 8; i++) d += parts[i];
    return d;
}

static int g_fake_x;  // (debug) MHGU_HITSYNC_FAKE_X=<n>: our reports say n times the damage (tests the damage check)

// The change this hit made (s: the fields before it), to the other games.
static void report_send(const Snap *s, uint32_t en, uint32_t info, int slot, bool shot) {
    const uint8_t *now = G2H(info + P_FIRST);
    Report r;
    memset(&r, 0, sizeof r);
    r.magic = MAGIC, r.kind = shot ? M_SHOT : M_REPORT, r.slot = (uint8_t)slot;
    r.id = LD16(info + INFO_ID), r.seq = ++g_seq;
    bool any = t_aggro_sum != 0;
    for (int i = 0; i < N_PARTS; i++) {
        r.parts[i] = (int16_t)(at16(now, P_PARTS + 2u * (uint32_t)i) - at16(s->p, P_PARTS + 2u * (uint32_t)i));
        any |= r.parts[i] != 0;
    }
    for (int i = 0; i < N_MORE; i++) {
        r.more[i] = (int16_t)(at16(now, P_MORE + 2u * (uint32_t)i) - at16(s->p, P_MORE + 2u * (uint32_t)i));
        any |= r.more[i] != 0;
    }
    uint32_t f0, f1;
    memcpy(&f0, s->p + P(P_FLAGS), 4), memcpy(&f1, now + P(P_FLAGS), 4);
    r.flags = f1 & ~f0;
    r.info_flags = LD16(info + I_FLAGS) & (uint16_t)~s->info_flags;
    r.mount = now[P(P_MOUNT)] != s->p[P(P_MOUNT)] ? now[P(P_MOUNT)] : 0xff;
    r.f6 = now[P(P_F6)] & (uint8_t)~s->p[P(P_F6)];
    r.f7 = now[P(P_F7)] & (uint8_t)~s->p[P(P_F7)];
    any |= r.flags || r.info_flags || r.mount != 0xff || r.f6 || r.f7;
    if (memcmp(now, s->p, 4) || memcmp(now + P(P_POS), s->p + P(P_POS), 16) || now[P(P_SLOT)] != s->p[P(P_SLOT)]) {  // (this hit's reaction won)
        r.has_kind = 1;
        r.react_kind = now[P(P_KIND)], r.react_b = now[P(P_KIND) + 1];
        memcpy(&r.dir, now + P(P_DIR), 2);
        r.att = now[P(P_SLOT)];
        memcpy(r.pos, now + P(P_POS), 16);
        any = true;
    }
    if (memcmp(G2H(en + EN_REACT), s->react, EN_REACT_SIZE)) {
        r.has_kind |= 2;
        memcpy(&r.react_f, G2H(en + EN_REACT), 4);
        r.react_b0 = LD8(en + EN_REACT + 4), r.react_b1 = LD8(en + EN_REACT + 5);
    }
    r.aggro = t_aggro_sum, r.aggro_flag = t_aggro_flag;
    if (!any) return;
    if (g_fake_x > 1)  // (debug) a damage cheat's reports
        for (int i = 0; i < 8; i++) r.parts[i] = (int16_t)(r.parts[i] * g_fake_x);
    hs_send(&r, sizeof r);
    int d = damage_of(r.parts);
    __atomic_add_fetch(&g_st[slot].sent, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_st[slot].sent_dmg, (uint32_t)d, __ATOMIC_RELAXED);
    if (g_log) LOG("[hitsync] %s %u sent: monster %u, damage %d, KO %d, aggro %d\n", shot ? "shot" : "report", r.seq, r.id, d, r.parts[(0x4d2 - P_PARTS) / 2], r.aggro);
}

static bool g_shotpos;  // (debug) MHGU_LOG_SHOTPOS=1: every bow / bowgun shell hit logged with the shell's position

static bool g_plhits;  // (debug) MHGU_LOG_PLHITS=1: every attack this game runs against our own hunter logged

static void hit(Cpu *c) {
    if (g_plhits) {
        uint32_t gc = LD32(0x1a8ca48u), sp = LD32(0x1a85b58u), slot = gc ? LD32(gc + 0x30) : 4;
        uint32_t pl = sp && slot < 4 ? LD32(sp + 0x1c + 4 * slot) : 0, at = c->r[1];
        if (pl && c->r[2] == pl)
            LOG("[plhit] attack %08x by %08x kind %u type 0x%x number %u, words %08x %08x %08x %08x\n", at, LD32(at + AT_OWNER),
                LD8(at + AT_KIND), LD8(at + AT_TYPE), LD16(at + 0x34), LD32(at + 0x30), LD32(at + 0x34), LD32(at + 0x38), LD32(at + 0x3c));
    }
    if (g_shotpos) {
        uint32_t at = c->r[1], p, s = LD32(at + AT_OWNER);
        if (LD8(at + AT_VIA) && shot_of(at, &p))
            LOG("[shotpos] shell %08x at %.1f %.1f %.1f, target %08x, age %.3f %.3f\n", s, (double)LDF(s + 0x40), (double)LDF(s + 0x44),
                (double)LDF(s + 0x48), c->r[2], (double)LDF(s + 0x1378), (double)LDF(s + 0x137c));
    }
    if (!active()) { fnhook_call_original(c, FN_HIT); return; }
    uint32_t at = c->r[1], en = c->r[2], info, player;
    if (LD8(at + AT_KIND) != KIND_HUNTER || !large(en, &info)) { fnhook_call_original(c, FN_HIT); return; }
    bool shot = LD8(at + AT_VIA) != 0;
    if (shot) {
        if (!shot_of(at, &player)) { fnhook_call_original(c, FN_HIT); return; }
    } else {
        uint8_t type = LD8(at + AT_TYPE);
        if (type == 8 || type == 9 || type == 0x45) { fnhook_call_original(c, FN_HIT); return; }
        player = LD32(at + AT_OWNER);
    }
    int slot = slot_of(player), me = local_slot();
    bool owner = LD8(en + EN_RUNS) != 0;
    if (slot < 0 || me < 0) { fnhook_call_original(c, FN_HIT); return; }
    Snap s;
    uint64_t now = plat_now_ns();
    if (owner && slot != me) trust_sync(slot, player);
    if (owner && slot != me && (shot ? reports_shots(slot, now) : reports(slot, now))) {  // our copy of a hunter who reports: its hit doesn't count
        snap_take(&s, en, info);
        t_aggro = 2;
        fnhook_call_original(c, FN_HIT);
        t_aggro = 0;
        int16_t parts[8];
        const uint8_t *now = G2H(info + P_FIRST);
        for (int i = 0; i < 8; i++) parts[i] = (int16_t)(at16(now, P_PARTS + 2u * (uint32_t)i) - at16(s.p, P_PARTS + 2u * (uint32_t)i));
        snap_restore(&s, en, info);
        int d = damage_of(parts);
        __atomic_add_fetch(&g_st[slot].copy, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_st[slot].copy_dmg, (uint32_t)d, __ATOMIC_RELAXED);
        if (g_log) LOG("[hitsync] slot %d's copy %s monster %u: damage %d, ignored\n", slot, shot ? "shot" : "hit", LD16(info + INFO_ID), d);
        pair_add(slot, false, LD16(info + INFO_ID), parts);
        return;
    }
    if (!owner && slot == me) {  // our hunter's hit on a monster someone else runs: to the owner
        snap_take(&s, en, info);
        t_aggro = 1, t_aggro_sum = 0, t_aggro_flag = 0;
        fnhook_call_original(c, FN_HIT);
        t_aggro = 0;
        report_send(&s, en, info, slot, shot);
        return;
    }
    fnhook_call_original(c, FN_HIT);
}

static void aggro(Cpu *c) {
    if (t_aggro && c->r[1] == 0) {
        if (t_aggro == 2) return;  // (r0 isn't read by the hit code)
        t_aggro_sum += (int32_t)c->r[3], t_aggro_flag = (int32_t)LD32(c->r[13]);
    }
    fnhook_call_original(c, FN_AGGRO);
}

static uint32_t rank_of(Cpu *c, uint32_t kind) {
    c->r[1] = kind;
    guest_call(c, FN_RANK);
    return c->r[0];
}

// a + d in an s16 field, held at its ends (up to QUEUE reports can land in one update: a sum must not wrap around)
static void add16(uint32_t a, int d) {
    int v = (int16_t)LD16(a) + d;
    ST16(a, (uint16_t)(int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v));
}

// One report into the fields (on the game's thread, just before 0x297ddc reads them).
static void report_apply(Cpu *c, const Report *r, uint32_t en, uint32_t info) {
    for (int i = 0; i < N_PARTS; i++) add16(info + P_PARTS + 2u * (uint32_t)i, r->parts[i]);
    for (int i = 0; i < N_MORE; i++) add16(info + P_MORE + 2u * (uint32_t)i, r->more[i]);
    ST32(info + P_FLAGS, LD32(info + P_FLAGS) | r->flags);
    ST16(info + I_FLAGS, LD16(info + I_FLAGS) | r->info_flags);
    ST8(info + I_HIT, 1);
    if (r->mount != 0xff && LD8(info + P_MOUNT) == 0xff) ST8(info + P_MOUNT, r->mount);
    ST8(info + P_F6, LD8(info + P_F6) | r->f6);
    ST8(info + P_F7, LD8(info + P_F7) | r->f7);
    if (r->has_kind & 1) {
        uint32_t new_rank = rank_of(c, r->react_kind), cur_rank = rank_of(c, LD8(info + P_KIND));
        if (new_rank >= cur_rank) {
            ST8(info + P_KIND, r->react_kind), ST8(info + P_KIND + 1, r->react_b);
            ST16(info + P_DIR, (uint16_t)r->dir);
            ST8(info + P_SLOT, r->att);
            memcpy(G2H(info + P_POS), r->pos, 16);
        }
    }
    if (r->has_kind & 2) {
        ST32(en + EN_REACT, r->react_f);
        ST8(en + EN_REACT + 4, r->react_b0), ST8(en + EN_REACT + 5, r->react_b1);
    }
    if (r->aggro) {
        uint32_t sp = c->r[13];
        c->r[13] = sp - 8;
        ST32(c->r[13], (uint32_t)r->aggro_flag);
        c->r[0] = en, c->r[1] = 0, c->r[2] = r->slot, c->r[3] = (uint32_t)r->aggro;
        guest_call(c, FN_AGGRO);
        c->r[13] = sp;
    }
}

static void en_apply(Cpu *c) {
    uint32_t en = c->r[0], info;
    if (g_pend[0].pl | g_pend[1].pl | g_pend[2].pl | g_pend[3].pl) {  // (every update, every large monster: the game's thread)
        uint64_t now = plat_now_ns();
        for (int s = 0; s < 4; s++) pend_check(s, now, false);
    }
    if (__atomic_load_n(&g_nq, __ATOMIC_ACQUIRE) && large(en, &info)) {
        uint32_t saved[16];
        memcpy(saved, c->r, sizeof saved);
        float s0 = c->v.f[0];
        uint16_t id = LD16(info + INFO_ID);
        bool owner = LD8(en + EN_RUNS) != 0 && config_live_lag_compensation();
        uint64_t now = plat_now_ns();
        trust_sync(-1, 0);
        static Report take[QUEUE];  // (one game thread runs the monsters)
        int n = 0;
        pthread_mutex_lock(&g_lock);
        int k = 0;
        for (int i = 0; i < g_nq; i++) {
            if (now - g_q[i].at > QUEUE_STALE) continue;  // (its monster never came: another zone, or gone)
            if (g_q[i].r.id == id) {
                if (!in_quest(g_q[i].r.slot)) {  // (another quest's hunter: dropped)
                    if (g_log) LOG("[hitsync] report %u from slot %d dropped: not in this quest\n", g_q[i].r.seq, g_q[i].r.slot);
                    continue;
                }
                if (owner && (g_q[i].r.kind == M_SHOT ? reports_shots(g_q[i].r.slot, now) : reports(g_q[i].r.slot, now))) take[n++] = g_q[i].r;
                continue;
            }
            if (k != i) g_q[k] = g_q[i];
            k++;
        }
        __atomic_store_n(&g_nq, k, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&g_lock);
        for (int i = 0; i < n; i++) {
            report_apply(c, &take[i], en, info);
            int d = damage_of(take[i].parts), s = take[i].slot;
            __atomic_add_fetch(&g_st[s].applied, 1, __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_st[s].applied_dmg, (uint32_t)d, __ATOMIC_RELAXED);
            if (g_log) LOG("[hitsync] report %u from slot %d applied: monster %u, damage %d, HP now %d\n", take[i].seq, s, id, d, (int)LD32(info + INFO_HP));
            pair_add(s, true, id, take[i].parts);
        }
        memcpy(c->r, saved, sizeof saved);
        c->v.f[0] = s0;
    }
    fnhook_call_original(c, FN_EN_APPLY);
}

static void hello_send(int me, bool on) {
    Hello m = {MAGIC, M_HELLO, (uint8_t)me, on, HELLO_SHOTS};
    hs_send(&m, sizeof m);
}

// From the game's input polling (each frame).
void hitsync_tick(void) {
    static uint64_t last, last_log;
    static bool was;
    uint64_t now = plat_now_ns();
    bool on = active();
    int me = ldn_net_up() ? local_slot() : -1;
    if (me >= 0 && (on != was || (on && now - last >= HELLO_NS))) {
        if (on != was) LOG("[hitsync] lag compensation %s\n", on ? "on" : "off");
        hello_send(me, on);
        last = now, was = on;
    } else if (me < 0) {
        was = false;
    }
    if (judging()) trust_tick();
    if (autokicking() && ldn_net_up() && !quest_no()) town_tick();
    ldn_autokick_tick(me);
    if (g_log && now - last_log >= 10000000000ull) {
        last_log = now;
        for (int i = 0; i < 4; i++)
            if (g_st[i].sent || g_st[i].applied || g_st[i].copy)
                LOG("[hitsync] slot %d so far: reports sent %u (damage %u), applied %u (damage %u); its copy hit %u times (damage %u)\n", i, g_st[i].sent,
                    g_st[i].sent_dmg, g_st[i].applied, g_st[i].applied_dmg, g_st[i].copy, g_st[i].copy_dmg);
    }
}

// Crossplay: a datagram to UDP_PORT. Nothing vouches for the slot it names (in our own hubs the host lets a station's
// F_AUX through only for that station's slot: ldn.c aux_from), so here a slot belongs to the address whose Hello named
// it first (the servers set the sender's address: nobody can send as another's), for as long as it keeps saying so;
// a Hello or report for that slot from any other address is dropped, and an address has one slot. Outside crossplay
// such a datagram (a station's, which the host passes on like any other) is no report at all.
static struct { uint32_t ip; uint64_t seen; } g_udp_slot[4];
void hitsync_udp_received(uint32_t src_ip, const void *data, uint32_t len) {
    const uint8_t *m = data;
    if (!ldn_crossplay() || len < 4 || m[0] != MAGIC || m[2] > 3 || !src_ip) return;
    int slot = m[2];
    uint64_t now = plat_now_ns();
    bool ok;
    pthread_mutex_lock(&g_lock);
    if (m[1] == M_HELLO) {
        bool other = false;  // (this address holds another slot)
        for (int i = 0; i < 4; i++)
            other |= i != slot && g_udp_slot[i].ip == src_ip && now - g_udp_slot[i].seen < HELLO_STALE;
        ok = !other && (g_udp_slot[slot].ip == src_ip || now - g_udp_slot[slot].seen >= HELLO_STALE);
        if (ok) g_udp_slot[slot].ip = src_ip, g_udp_slot[slot].seen = now;
    } else {
        ok = g_udp_slot[slot].ip == src_ip && now - g_udp_slot[slot].seen < HELLO_STALE;
    }
    pthread_mutex_unlock(&g_lock);
    if (!ok) {
        static int said;
        if (!said++) LOG("[hitsync] a crossplay message for slot %d from an address that isn't that slot's: dropped (logged once)\n", slot);
        return;
    }
    hitsync_aux_received(data, len);
}

void hitsync_aux_received(const void *data, uint32_t len) {
    const uint8_t *m = data;
    if (len < 2 || m[0] != MAGIC) return;
    if (m[1] == M_HELLO && len >= 4) {
        Hello h = {0};
        memcpy(&h, data, len < sizeof h ? len : sizeof h);
        if (h.slot < 4 && (int)h.slot != local_slot()) {  // (in crossplay a broadcast can come back to its sender)
            if (g_log && h.on && !g_hello[h.slot]) LOG("[hitsync] slot %u reports its hits (%s)\n", h.slot, ldn_crossplay() ? "crossplay, UDP" : "link");
            g_caps[h.slot] = h.caps, g_hello[h.slot] = h.on ? plat_now_ns() : 0;
        }
        return;
    }
    if ((m[1] != M_REPORT && m[1] != M_SHOT) || len < sizeof(Report)) return;
    Report r;
    memcpy(&r, data, sizeof r);
    if (r.slot > 3 || r.id >= ZAKO_FIRST || (int)r.slot == local_slot()) return;
    for (int i = 0; i < N_PARTS; i++) if (r.parts[i] > MAX_ADD || r.parts[i] < -MAX_ADD) return;
    for (int i = 0; i < N_MORE; i++) if (r.more[i] > MAX_ADD || r.more[i] < -MAX_ADD) return;
    if (r.aggro < 0 || r.aggro > MAX_ADD) return;
    // Who mounted (0x29dbf8, 0x29dc98): the hunter whose hit it was, else 0xff. The game indexes its four player slots
    // with it and calls through what it finds there (0x476748 from 0x2c7318), so no other value may reach it.
    if (r.mount != 0xff && r.mount != r.slot) {
        static int said;
        if (!said++) LOG("[hitsync] slot %u reported a mount by slot %u: dropped (logged once)\n", r.slot, r.mount);
        return;
    }
    // The rest within what the game's own hits write: a reaction kind its rank table has (0x267254: 0..0x4b), the
    // attacker its own hunter (or none), f7 a flag the hit code only ever sets to 1, and finite floats (where the
    // monster turns or is thrown to).
    float react;
    memcpy(&react, &r.react_f, 4);
    bool bad = ((r.has_kind & 1) && (r.react_kind > 0x4b || (r.att != r.slot && r.att != 0xff))) || r.f7 > 1 ||
               ((r.has_kind & 2) && !isfinite(react));
    for (int i = 0; i < 4 && !bad; i++) bad = (r.has_kind & 1) && !isfinite(r.pos[i]);
    if (bad) {
        static int said;
        if (!said++) LOG("[hitsync] slot %u sent a report with values no hit makes: dropped (logged once)\n", r.slot);
        return;
    }
    pthread_mutex_lock(&g_lock);
    if (g_nq < QUEUE) {
        g_q[g_nq].r = r, g_q[g_nq].at = plat_now_ns();
        __atomic_store_n(&g_nq, g_nq + 1, __ATOMIC_RELEASE);
    } else if (g_log) {
        LOG("[hitsync] queue full: report %u dropped\n", r.seq);
    }
    pthread_mutex_unlock(&g_lock);
}

// ---- (debug) MHGU_HITSYNC_DIFF=1
#define INFO_SIZE 0x6000u
#define EN_SIZE   0xc000u
static uint8_t g_info[INFO_SIZE], g_en[EN_SIZE];

static void log_diff(const char *what, const uint8_t *before, uint32_t guest, uint32_t size) {
    const uint8_t *now = G2H(guest);
    for (uint32_t i = 0; i < size;) {
        if (before[i] == now[i]) { i++; continue; }
        uint32_t e = i + 1;
        while (e < size && (before[e] != now[e] || (e + 1 < size && before[e + 1] != now[e + 1]))) e++;
        char a[40] = "", b[40] = "";
        for (uint32_t k = i, n = 0; k < e && n < 12; k++, n++) {
            snprintf(a + n * 2, 3, "%02x", before[k]);
            snprintf(b + n * 2, 3, "%02x", now[k]);
        }
        LOG("[hitsync]   %s +0x%x (%u): %s -> %s\n", what, i, e - i, a, b);
        i = e;
    }
}

static void hit_trace(Cpu *c) {
    uint32_t at = c->r[1], en = c->r[2], info = LD32(en + EN_INFO);
    uint8_t kind = LD8(at + AT_KIND), type = LD8(at + AT_TYPE), via = LD8(at + AT_VIA);
    memcpy(g_info, G2H(info), INFO_SIZE);
    memcpy(g_en, G2H(en), EN_SIZE);
    fnhook_call_original(c, FN_HIT);
    uint32_t by = LD32(at + AT_OWNER), who = LD32(at + AT_SHOOTER);
    LOG("[hitsync] hit: kind %u type 0x%x via %u, by %08x (vt %08x, slot %d) shooter %08x (slot %d), me %d, target %08x id %u, runs it %u\n", kind, type, via, by,
        sane(by) ? LD32(by) : 0, slot_of(by), who, slot_of(who), local_slot(), en, LD16(info + INFO_ID), LD8(en + EN_RUNS));
    log_diff("info", g_info, info, INFO_SIZE);
    log_diff("enemy", g_en, en, EN_SIZE);
}

void hitsync_init(void) {
    g_log = getenv("MHGU_LOG_HITSYNC") && atoi(getenv("MHGU_LOG_HITSYNC"));
    g_shotpos = getenv("MHGU_LOG_SHOTPOS") && atoi(getenv("MHGU_LOG_SHOTPOS"));
    g_plhits = getenv("MHGU_LOG_PLHITS") && atoi(getenv("MHGU_LOG_PLHITS"));
    const char *e = getenv("MHGU_HITSYNC_DIFF");
    if (e && *e && atoi(e)) {
        fnhook_set(FN_HIT, hle_register("hitsync:trace", hit_trace));
        return;
    }
    g_trust_log = getenv("MHGU_LOG_TRUST") && atoi(getenv("MHGU_LOG_TRUST"));
    g_fake_x = getenv("MHGU_HITSYNC_FAKE_X") ? atoi(getenv("MHGU_HITSYNC_FAKE_X")) : 0;
    fnhook_set(FN_HIT, hle_register("hitsync:hit", hit));
    fnhook_set(FN_AGGRO, hle_register("hitsync:aggro", aggro));
    fnhook_set(FN_EN_APPLY, hle_register("hitsync:apply", en_apply));
    fnhook_set_outer(FN_PL_ACTION, hle_register("hitsync:plaction", pl_action));
    fnhook_set_outer(FN_PL_POS, hle_register("hitsync:plpos", pl_pos));
}
