// Late join ([Multiplayer] LateJoin): a quest of the hub can be joined after its host has departed. The game closes it at
// the departure: each game keeps a record per player of the quest that player posted, and the record goes from
// "recruiting" to "departed". Here it goes back to recruiting for the players still in the hub; the newcomer boards and
// stands by at the gate as usual, the host then sends the quest's start again, and the games already in the quest let the
// new hunter in, as the quest's own setup would have:
// - the newcomer's game loads the quest alone (the games in it are long past the start handshake), with the data the
//   others sent at their start: the starting areas and the roll that picks the monsters' rows (HP, size);
// - the others give the newcomer a hunter, a row in the name list and the map colour, and send again what a game only
//   says once: loading finished, the hunter's last action, the monsters and their last action, the quest clock;
// - Palicos: with two hunters one each, with three or four none (the game's rule at a quest's start);
// - the quest's host tells the newcomer what the quest's setup can't (QuestInfo): the faints so far, the objectives'
//   progress, which later monsters are due (a hunt-a-thon's second one comes when the first one's death is counted), and how
//   many hunters it started with, which the [Monster HP] factors go by in every game for the whole quest (hpscale.c);
// - the host also sends the stage's state in the game's own messages: what is broken or moved, a siege's fort (send_stage);
//   and in one of ours what those can't say (StageInfo): the Dragonator's clock, how damaged each wall is;
// - and how far the fight with Ahtal-Ka is (AhtalInfo), which every game works out from the changes it sees.
//
// All of that takes every game in the quest: one without it never shows the newcomer. So each game says once a second
// which slot it plays and that it can do this (Hello), and the quest's host adds whether its quest is open, with the
// quest and its players. Only a quest whose host says open is shown as one to join; otherwise it stays "departed", as in
// the original game. Open: the hunt is on (not loading, not over) and every hunter in it has said Hello.
//
// Crossplay (a Ryujinx LDN lobby or a suyu-style room): F_AUX doesn't travel there, so Hello goes as a UDP broadcast on
// port 47319 of the local play network, which is what the emulators' Late Join Forge plugin (this file ported to Forge)
// sends and listens to. An emulator without the plugin says nothing: a quest with that hunter in it stays closed.
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "../config.h"
#include "../hle.h"
#include "../mods.h"
#include "../net/net.h"
#include "../settings_locale.h"

#define UI_TEXT(value) value  // a text of runtime/settings_locale.h, for tests/test_settings_locale.py

// ---- the game (1.4.0, runtime addresses)
#define FN_EVENT      0x005bdba0u  // (hall, event, u32 *data, ...): what happens to the quests of the hub's players
#define FN_START      0x005bf934u  // (hall): the host's quest starts for everybody who stands by
#define FN_SETUP      0x00205d74u  // (sQuest): one step of the quest's setup, +0xc8 = the step
#define FN_SEND       0x00dbabf4u  // (network, message, to, flags, id, ...): to = a slot, or 0x1000 / 0x1040 everybody
#define FN_LOADED     0x004197b8u  // (receiver, message, received, from): "loading finished"
#define FN_PRESENT    0x005c06b4u  // (hall, slot): is that player in the quest that starts?
#define FN_LEADER     0x005c0714u  // (hall): are we the one who leads the start handshake?
#define FN_START_MSG  0x005ad71cu  // (sQuest, message, from): a start message arrives
#define FN_EM_ACTION  0x003f4554u  // (receiver, message, received, from): a monster's action arrives
#define FN_CLOCK      0x005a57e0u  // (sQuest, slot, received 0: asked / 1: an answer, clock): the quest clock's correction
#define FN_DELIVERED  0x005b4600u  // (the delivery box, slot, item, count): so many of it from that player so far
#define FN_ARRIVED    0x005b0028u  // (the supply box, 0 or 1): that lot of later supplies is there
#define FN_END        0x005a9490u  // (sQuest, record): the quest is over, as the game that leads it says
#define FN_LIST       0x003e1c04u  // (net): the records -> the Quest Board's four entries
#define FN_BOARD      0x0081171cu  // (widget, chosen row, 4 entries): the Quest Board's list is drawn
#define FN_GAME_TEXT  0x0075bc7cu  // (texts, file, id) -> char *
#define FN_DEPARTED   0x003e29f4u  // (net, slot): that player's own record is at "departed"
#define FN_LINK       0x00da84f0u  // (the session, below) -> it, 0 while there is none
#define FN_HUD        0x00866324u  // (uUIHud): the list of who is in the quest is made anew
#define FN_MESSAGE    0x00427b3cu  // (sNetwork, kind) -> what sends that kind of message (+0x24 its id), 0: can't now
#define FN_POST       0x00bfc3d8u  // (that, its id, message, flags, to) -> FN_SEND

#define G_HALL        0x01a38d74u  // -> ->: the hub ("hall") object
#define G_SQUEST      0x01a38d28u  // (these five: pointer to a pointer)
#define G_SPLAYER     0x01a38d80u
#define G_SOTOMO      0x01a38bbcu  // the Palicos
#define G_LINKS       0x01a38bc4u
#define G_NETWORK_P   0x01a38d7cu
#define G_NETWORK     0x01a843f0u  // sNetwork *
#define G_GAMECONTROL 0x01a8ca48u  // sGameControl *
#define G_STAGE       0x01a977a0u  // the stage's objects *
#define G_ENEMIES     0x01a51fe0u  // sEnemy *: +0x1c ten monsters
#define EM_STATUS     0x1428u      //   a monster: its status block: +0x40 where it is, +0x50 three u32: how it is turned, +0x1b6 u16 its
                                   //   number, +0x370 its HP
#define G_SESSION     0x01a393c4u  // -> -> (+0x41cc: the number of its state in the net object: 24 bytes each, +0x5c 3 = up)
#define G_AHTAL       0x01a39a54u  // -> ->: the Ahtal-Ka fight, 0 in any other quest
#define G_COLOURS     0x01a38bd8u
#define G_SELECTOR    0x01a8ae38u  // sQuestSelector *
#define SEL_HUNTERS   0xd750u      //   the quest's hunters (counts the newcomers too)
#define G_HUD_BLOCK   0x01a40834u
#define G_HUD_NAMES   0x01a3ff84u  // pointer to the name window's class
#define G_ROW_PANES   0x01a402fcu

#define HALL_NET      0xd84u       // hall: the net object with the quest records
#define HALL_SIGNED   0xaf18u  // u8: we signed up for a quest at the Quest Board
#define REC_SIZE      0x2828u      // one record per player, from the net object's start
#define REC_STATE     0xb8u        //   0 none, 1 recruiting, 2 departed
#define REC_QUEST     0xbcu
#define REC_PLACES    0xc0u        //   u8 places, u8 joined (a bit per slot), u8 standing by, u8 -
#define NET_MEMBER    0xa90u       // sNetwork: u32 per slot: 1 in the hub, 3 with us in the quest, 4 in a quest without us
#define SQ_CLOCK      0x1cu        // sQuest: what is left of the quest's time, in 1/60 s
#define SQ_CLOCK_SYNC 0x30u        // sQuest: u16, the second the clock was last corrected for the others
#define SQ_STATE      0x50u        // u8: 2 = the hunt is on
#define SQ_STEP       0xc8u
#define SQ_ACTIVE     0xd0u        // not 0 in a quest
#define SQ_FREE_FAINT 0x5du        // u8: the faint that costs nothing (a food skill) is used up
#define SQ_REWARD     0xc0u        // u32: what the reward is now: each faint takes a part, at 0 the quest is failed (0x5a9934)
#define SQ_FAINTS     0x166au      // u8: the faints that cost something, then a u8 per slot: whose
#define SQ_OBJECTIVES 0xecu        // three of 12 bytes (main, main, sub): u32 flags, u16 target, u16 how many are left, u16 of how many
#define OBJ_DONE      0x60u        //   flags: 0x20 done, 0x40 can't be done any more
#define SQ_FLAGS      0xb8u        // u32: 8 = the monsters come one after another (a hunt-a-thon)
#define SQ_SPAWN_STEP 0x48u        // u8: the spawn manager (0x5a08e8): 1 waits for a monster that is due, 2-6 one is coming
#define SQ_UNITS      0x12d4u      // the five large monsters, 16 bytes each: u32 its network id: 10 x its wave + its place in it (-1: none)
#define SQ_BOX        0x1778u      // the delivery box: +4 seven {u16 item, s16 count} per slot. What is left to deliver is counted from it.
#define SQ_SUPPLIES   0x1a54u      // the supply box, one for all: 40 places, a bit each in u32s: +0xb8 [2] taken, +0xc0 [2] there;
                                   // +0xd0, +0xda u8: the two lots of later supplies (the subquest's, a delivery's) came
#define END_SIZE      52u          // that record: the clock, the three objectives, +0x28 u8 the state (3 won, 5 failed), +0x29 why,
#define END_FINAL     0x2au        //   u8: 1 = it is so (0: a game proposes it), +0x2c the countdown
#define SQ_SPAWNS     0x1514u      //   12 bytes each: u8 when it comes, u8 0 not yet / 1 due / 2 it came, u8 flags (4: an intruder)
#define SQ_WAVE       0x1560u      // u8 the wave, u8 how many of it came, u8 who of the five is to come (a bit each)
#define SQ_ARRIVAL    0x155eu      // u8: how far the next monster's arrival is, agreed on by all games: 5 waits for its place from the leader
#define SQ_ARRIVES    0x155fu      // u8: which of the five
#define SQ_PLACED     0x15e4u      // u8 per monster: its place was told
#define SQ_LOADED     0x166fu      // a byte per slot: that player's "loading finished"
#define SQ_FORT       0x1772u      // a siege: two u16, what the fort has left (phase 1, phase 3)
#define SQ_SIEGE      0x1776u      //   u8: its phase, 0 no siege
#define ST_OBJECTS    0x21cu       // the stage: its objects that break or move, 24 places, then u32 how many are used
#define ST_COUNT      24u
#define ST_FLAGS      0x1a2u       //   u16: 2 = there is a Dragonator, 4 / 8 it is being fired
#define ST_DRAGONATOR 0x36cu       //   u32: 1, 2 not yet (2: waits for the siege's phase 3), 3 gets ready the first time, 5 ready, 6 fired,
                                   //   7 gets ready again, 0 used up (0x703c7c); then a float: the frames left of 3, 6, 7
#define KOBJ_AREA     0x182u       //   u8
#define KOBJ_DAMAGE   0x183u       //   u8: how many times its HP ran out. The next time's action is made from it (0x715d7c)
#define KOBJ_ACTION   0x185u       //   u8: the last action played, kept for good; 0xff none yet
#define KOBJ_NUMBER   0x188u       //   u8: which one of the area
#define FN_AH_PHASE   0x012b1a00u  // (the fight, phase)
#define FN_AH_JUNK    0x012b1a84u  // (the fight, which, where, how it is turned, 1: at once): a piece of junk lies there
#define AH_STATE      0x31u        //   u8: 2 = it runs (its first update sets the phase to 1, before that it is anything)
#define AH_PHASE      0x32u        //   u8: 1 Ahtal-Ka, 2 Ahtal-Neset, 3 Ahtal-Ka, 4 Ahtal-Neset, 6 Ahtal-Ka
#define AH_NO_NESET   0x33u        //   u8: Ahtal-Neset has fallen apart for good
#define AH_NESET      0x34u        //   the two monsters *, there from the quest's start
#define AH_KA         0x38u
#define AH_JUNK       0x3cu        //   u8 [3], the junk she throws: 0 -, 1 lies there, 2 held, 3 flies; +0x50 where, +0x80 how it is turned (16 bytes each)
#define NE_PARTS      0xcd34u      //   Ahtal-Neset: u8 its parts that are there (a bit each), +2 seven u16: their HP
#define NE_STAGE      0xcdb7u      //     u8: which parts it can have (5; 6 from phase 4 on; 8 none)
#define NE_TIMER      0xcdc4u      //     float
#define NE_DOWN       0xd4c8u      //     u8
#define ST_PHASE_HP   0x380u       //   a monster's status block: float, the share of its HP where its phase ends; +0x394 float, a part's
#define BOARD_ENTRY   0x2858u      // a quest of the board: +0 its id (0 none), +8 u32 seconds since the departure
#define BOARD_SLOT    0x2828u      //   whose
#define BOARD_GONE    0x282du      //   u8: departed: the ribbon "In Progress", and it can't be joined
#define TXT_FILE      1u
#define TXT_PROGRESS  0x23u        // "In Progress"
#define UNITS         0x1cu        // sPlayer / sOtomo: the four slots' hunters / Palicos
#define INFO          0x560u       // a hunter's (Palico's) data, one per slot
#define UNIT_SLOT     0x1051u

#define VT_START      0x01944228u  // messages, by their vtable: a start message (+8 u8 type)
#define VT_LOADED     0x01944390u
#define VT_EM_SET     0x01944318u  // the monsters: three messages the leader sends once
#define VT_EM_CONTACT 0x01944430u
#define VT_EM_ARRIVE  0x019443e0u
#define VT_EM_ACTION  0x01941484u  // +0xc u16: the monster, +0x24 where it is, +0x3c its HP, +0x4c three u16: how it is turned
#define VT_PL_ACTION  0x019421a4u
#define VT_FORT       0x019444f8u  // kind 102: +8 u8 0-3 the phase / 4: +0xa two u16, the fort (0x5aea24)
#define VT_OBJECT     0x01944e04u  // kind 112: +8 u8 area, number, action, the u8 that goes with it (0x41d3b4)

#define MAGIC     0xEDu            // aux message (net/ldn.c lists the others)
#define VERSION   1u               // of how a newcomer is let in: games with another one don't mix
#define HELLO_NS  1000000000ull
#define STALE_NS  20000000000ull   // (a game says nothing while it loads)
#define MS        1000000ull

typedef struct { uint8_t magic, slot, version, open; uint32_t quest, places, seconds; } Hello;  // (seconds: since its departure)
// From the quest's host, when somebody needs it (say_quest): once a second while a newcomer stands by, loads, and for TELL_NS
// after that; when it changes, while somebody who came late is in the quest; and when one of those asks (Ask). Nobody comes
// late: none of it. (A game that only knows Hello drops it by its size.)
#define TELL_NS  10000000000ull
typedef struct {
    uint8_t magic, slot, version, hunters;
    uint32_t quest, reward;
    uint8_t faints[5], free_faint, spawns[5], units[5];
    uint32_t flags[3];  // the objectives'
    uint16_t left[3], pad2;
} QuestInfo;
// ... and what the quest's two boxes hold. Each player's deliveries go out as that player's own
// count so far, which the others put in the box: a newcomer needs the box also for its own slot (whoever left it, or left
// and came back: its next delivery would count as the first, in every game). The supply box's state goes to everybody each
// time somebody takes something; until then a newcomer still saw what was gone.
typedef struct {
    uint8_t magic, slot, version, came;  // came: the later supplies (a bit each)
    uint32_t quest;
    struct { uint16_t item; int16_t n; } in[4][7];
    uint32_t taken[2];
} BoxInfo;
_Static_assert(sizeof(BoxInfo) == 128, "sent as it is");
// The quest is over: its record, from every game in it while somebody let in may still be loading. That game heard it too,
// and then set its quest up as a new one: its hunter stayed behind in a quest that was over for the others.
typedef struct { uint8_t magic, slot, version, pad; uint32_t quest; uint8_t record[END_SIZE]; } EndInfo;
_Static_assert(sizeof(EndInfo) == 60, "sent as it is");
// What the stage's own messages (send_stage) don't say. Every game runs the Dragonator's clock itself, from the siege's phase 3 (or
// the quest's start) on: a newcomer's began anew, so it was ready there when it was not for the others, or the other way round.
// And the game ignores the damage in an object's message: the newcomer's next hit on a wall at its second stage put it back to
// the first for everybody.
typedef struct { uint8_t magic, slot, version, dragonator; uint32_t quest, frames; uint8_t damage[ST_COUNT]; } StageInfo;
_Static_assert(sizeof(StageInfo) == 36, "sent as it is");
// The fight with Ahtal-Ka goes through phases, with her or with the machine she drives, and each game moves on by the action that
// ends one. Whoever came after it stayed in the first: the cocoon on top of Ahtal-Neset wasn't drawn, and Ahtal-Ka, who waits
// unseen in there, never came out.
typedef struct {
    uint8_t magic, slot, version, phase;
    uint32_t quest;
    uint8_t no_neset, junk[3];
    uint32_t place[3][6];                 // where, how it is turned
    uint8_t stage, parts, down, pad;
    uint16_t hp[7], pad2;
    uint32_t timer, phase_hp[2], part_hp; // (phase_hp: Ahtal-Neset's, Ahtal-Ka's)
} AhtalInfo;
_Static_assert(sizeof(AhtalInfo) == 120, "sent as it is");
#define END_NS    1500000000ull  // our hunt goes on this long after hearing it (the game's own word comes sooner)
// From a newcomer whose game waits for a monster that came to the others long ago: tell again (let_in). Monster ASK_QUEST: whose
// quest isn't as the host last said, which was a while ago: QuestInfo again.
typedef struct { uint8_t magic, slot, version, monster; } Ask;
#define ASK_QUEST 0xffu
#define FRESH_NS  2500000000ull  // (only what the host says now counts: it can have left)
#define ASK_NS    3000000000ull
#define BEHIND_NS 3000000000ull  // another count there than here for so long: theirs (what is new arrives by itself, sooner)
typedef struct { uint32_t mgr, flags, id, n, body[48]; uint64_t at; } Msg;  // one of our own messages, kept to be sent again; when it went out

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static Hello g_hello[4];           // the others' last (g_lock)
static uint64_t g_heard[4];        // when; 0: never
static QuestInfo g_info[4];        // the others' last (g_lock)
static uint64_t g_info_at[4];      //   when; 0: never
static BoxInfo g_box;              // the last one heard (g_lock)
static bool g_box_new;
static EndInfo g_end;              // the last one heard (g_lock); quest 0: our own game heard it, loading
static uint64_t g_end_at;          //   when; 0: never
static StageInfo g_stage;          // the last one heard (g_lock)
static uint64_t g_stage_at;        //   when; 0: never
static AhtalInfo g_ahtal;          // the last one heard (g_lock)
static uint64_t g_ahtal_at;        //   when; 0: never
static bool g_asked_quest;         // somebody asked for QuestInfo (g_lock)
static bool g_asked[4];            // that slot asked for the monsters again (g_lock)

static bool g_was_quest;
static bool g_we_late;             // we are the newcomer, until our quest's setup is done
static uint32_t g_step = 99;       // the setup's step
static uint32_t g_late, g_rebuild; // players let in after the departure; those whose data must be set up here (a bit per slot)
static uint64_t g_start_at, g_spawn_at[4], g_again_at[4];
static int g_again[4];             // rounds left of what the newcomer has to hear again
static uint32_t g_own_quest, g_own_places;  // our own record while it was recruiting; quest 0: we posted none
static uint32_t g_opened;          // the others' records open here because their host says so (a bit per slot)
static uint32_t g_signed;          //   ... that we signed up for
static bool g_restart;             // the host: the start was just sent again (the record closes for a moment)
static uint32_t g_touched;         //   ... that were, since the quest was posted
static uint32_t g_recolour;        // whose row in the list still has the old colour: hunters (bits 0-3), Palicos (4-7)
static Msg g_loaded, g_action, g_start[2], g_em[24], g_em_action[8];
static uint32_t g_ems;
static uint32_t g_their[4][4], g_block[4];  // newcomer: the others' start data (the message's words 2-5)
static bool g_have_their[4], g_have_block;
static uint32_t g_msg, g_hud_block, g_ribbon[2];  // guest memory
static int g_came_to = -1;         // we came late: the slot of the quest's host
static uint32_t g_came_quest;      //   ... and the quest (REC_QUEST; 0: its host said nothing of it)
static uint32_t g_came_with;       //   ... and the hunters it started with
static uint64_t g_came_at;         //   ... when we were let in
static uint8_t g_record[END_SIZE]; // our quest's end, as our game heard it
static bool g_have_record;
static uint64_t g_behind;          //   ... since when it counts something else than we do
static uint32_t g_started_with;    // the hunters the quest started with; 0: not known
static bool g_had_late;            // somebody came late to the quest we are in (or we did)
static bool g_clock_asked;         // newcomer: the others asked for our quest clock, which hasn't started yet
static uint64_t g_stage_from;      //   ... StageInfo counts from here on (the objects' messages are here by then); 0: our hunt isn't on yet
static bool g_stage_done;          //   ... and was taken: once, from there on it is the game's own
static uint64_t g_ahtal_from;      //   ... AhtalInfo counts from here on (our hunt is on); 0: not yet
static bool g_ahtal_done;          //   ... and was taken once
static bool g_reopened;            // host: our quest is on and its record is back at "recruiting", by us
static uint64_t g_departed;        // when our quest began
static int g_drawn = -1, g_ribbons;  // while the board is drawn: the next row with a ribbon; which of them are open (a bit each)

static bool sane(uint32_t a) { return a >= 0x10000 && !(a & 3); }
static uint32_t global(uint32_t at) { uint32_t p = LD32(at); return sane(p) ? LD32(p) : 0; }
static uint32_t own(void) { uint32_t g = LD32(G_GAMECONTROL); return sane(g) ? LD32(g + 0x30) : 9; }
static uint32_t member(uint32_t i) { uint32_t n = LD32(G_NETWORK); return sane(n) && i < 4 ? LD32(n + NET_MEMBER + 4 * i) : 99; }
static bool in_quest(void) { uint32_t q = global(G_SQUEST); return sane(q) && LD32(q + SQ_ACTIVE) != 0; }
static uint32_t record(uint32_t i) {
    uint32_t h = global(G_HALL), n = sane(h) ? LD32(h + HALL_NET) : 0;
    return sane(n) && i < 4 ? n + REC_SIZE * i : 0;
}
static uint32_t hunters(void) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < 4; i++) n += i == own() || member(i) == 3;
    return n;
}

static uint32_t call5(Cpu *c, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4) {
    uint32_t saved[16];
    memcpy(saved, c->r, sizeof saved);
    c->r[13] = (c->r[13] - 32) & ~7u;
    for (int i = 0; i < 8; i++) ST32(c->r[13] + 4 * i, i ? 0 : a4);
    c->r[0] = a0, c->r[1] = a1, c->r[2] = a2, c->r[3] = a3;
    guest_call(c, fn);
    uint32_t r = c->r[0];
    memcpy(c->r, saved, sizeof saved);
    return r;
}
#define CALL(fn, a0, a1, a2, a3) call5(c, fn, a0, a1, a2, a3, 0)
#define VCALL(obj, slot, a1) CALL(LD32(LD32(obj) + (slot)), obj, a1, 0, 0)

// ---- who can do this
static bool active(void) { return config_live_late_join() && ldn_net_up(); }
static bool can(uint32_t i, Hello *out) {
    if (i > 3 || !active()) return false;
    pthread_mutex_lock(&g_lock);
    bool ok = g_heard[i] && plat_now_ns() - g_heard[i] < STALE_NS && g_hello[i].version == VERSION;
    if (ok && out) *out = g_hello[i];
    pthread_mutex_unlock(&g_lock);
    return ok;
}
// We are in a quest, and everybody in it can let a newcomer in.
static bool quest_able(void) {
    if (!active() || !in_quest()) return false;
    for (uint32_t i = 0; i < 4; i++)
        if (i != own() && member(i) == 3 && !can(i, NULL)) return false;
    return true;
}
static bool quest_open(void) {
    uint32_t q = global(G_SQUEST);
    return quest_able() && LD8(q + SQ_STATE) == 2;
}

static bool info_of(int i, QuestInfo *out) {
    if (i < 0 || i > 3) return false;
    pthread_mutex_lock(&g_lock);
    bool ok = g_info_at[i] && plat_now_ns() - g_info_at[i] < STALE_NS && g_info[i].version == VERSION;
    if (ok) *out = g_info[i];
    pthread_mutex_unlock(&g_lock);
    return ok;
}
// The last QuestInfo of that slot however old; how old.
static bool last_info(int i, QuestInfo *out, uint64_t now, uint64_t *age) {
    pthread_mutex_lock(&g_lock);
    bool ok = i >= 0 && i < 4 && g_info_at[i] > g_came_at && g_info[i].version == VERSION;  // (said since we were let in)
    if (ok) *out = g_info[i], *age = now > g_info_at[i] ? now - g_info_at[i] : 0;
    pthread_mutex_unlock(&g_lock);
    return ok;
}
// hpscale.c: the hunters to go by once somebody came late (0: the game's own count, which counts the newcomers).
int latejoin_started_with(void) { return g_had_late && g_started_with <= 4 ? (int)g_started_with : 0; }

void latejoin_aux_received(const void *data, uint32_t len) {
    Hello m;
    QuestInfo q;
    if (len == sizeof(Ask)) {
        const uint8_t *a = data;
        if (a[0] != MAGIC || a[1] > 3 || a[2] != VERSION) return;
        pthread_mutex_lock(&g_lock);
        if (a[3] == ASK_QUEST) g_asked_quest = true;
        else g_asked[a[1]] = true;
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (len == sizeof(EndInfo)) {
        EndInfo e;
        memcpy(&e, data, sizeof e);
        if (e.magic != MAGIC || e.slot > 3 || e.version != VERSION || (e.record[0x28] != 3 && e.record[0x28] != 4 && e.record[0x28] != 5)) return;
        pthread_mutex_lock(&g_lock);
        g_end = e, g_end_at = plat_now_ns();  // (over what our own game heard: the same)
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (len == sizeof(StageInfo)) {
        StageInfo t;
        memcpy(&t, data, sizeof t);
        if (t.magic != MAGIC || t.slot > 3 || t.version != VERSION || t.dragonator > 7) return;
        pthread_mutex_lock(&g_lock);
        g_stage = t, g_stage_at = plat_now_ns();
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (len == sizeof(AhtalInfo)) {
        AhtalInfo a;
        memcpy(&a, data, sizeof a);
        if (a.magic != MAGIC || a.slot > 3 || a.version != VERSION || a.phase < 1 || a.phase > 6 || a.stage > 8) return;
        pthread_mutex_lock(&g_lock);
        g_ahtal = a, g_ahtal_at = plat_now_ns();
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (len == sizeof(BoxInfo)) {
        BoxInfo b;
        memcpy(&b, data, sizeof b);
        if (b.magic != MAGIC || b.slot > 3 || b.version != VERSION) return;
        pthread_mutex_lock(&g_lock);
        g_box = b, g_box_new = true;
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (len == sizeof q) {
        memcpy(&q, data, sizeof q);
        if (q.magic != MAGIC || q.slot > 3) return;
        pthread_mutex_lock(&g_lock);
        g_info[q.slot] = q, g_info_at[q.slot] = plat_now_ns();
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (len != sizeof m) return;
    memcpy(&m, data, sizeof m);
    if (m.magic != MAGIC || m.slot > 3) return;
    pthread_mutex_lock(&g_lock);
    g_hello[m.slot] = m;
    g_heard[m.slot] = plat_now_ns();
    pthread_mutex_unlock(&g_lock);
}

// ---- crossplay
// To every other game: the link's F_AUX, or in crossplay a UDP broadcast (as the plugin sends).
static void send_all(const void *m, uint32_t len) {
    if (!ldn_crossplay()) { ldn_send_aux(m, len); return; }
    VPacket p = {ldn_own_ip(), ldn_broadcast_ip(), LATEJOIN_UDP_PORT, LATEJOIN_UDP_PORT, VPROTO_UDP, 0, 0};
    ldn_send(&p, m, len);
}
// Nothing vouches for the slot such a message names, so (as in net/hitsync.c) a slot belongs to the address that named it
// first, for as long as it keeps saying so or until the slot is empty, and an address has one slot.
static struct { uint32_t ip; uint64_t seen; } g_udp_slot[4];  // (g_lock)
void latejoin_udp_received(uint32_t src_ip, const void *data, uint32_t len) {
    const uint8_t *m = data;
    if (!ldn_crossplay() || (len != sizeof(Hello) && len != sizeof(QuestInfo) && len != sizeof(BoxInfo) && len != sizeof(EndInfo) && len != sizeof(StageInfo) && len != sizeof(AhtalInfo) && len != sizeof(Ask)) || m[0] != MAGIC || m[1] > 3) return;
    if (!src_ip || src_ip == ldn_own_ip() || m[1] == own()) return;  // (a broadcast comes back to its sender)
    uint32_t slot = m[1];
    uint64_t now = plat_now_ns();
    pthread_mutex_lock(&g_lock);
    bool other = false;  // (this address holds another slot)
    for (uint32_t i = 0; i < 4; i++) other |= i != slot && g_udp_slot[i].ip == src_ip && now - g_udp_slot[i].seen < STALE_NS;
    bool ok = !other && (g_udp_slot[slot].ip == src_ip || !g_udp_slot[slot].ip || now - g_udp_slot[slot].seen >= STALE_NS);
    if (ok) g_udp_slot[slot].ip = src_ip, g_udp_slot[slot].seen = now;
    pthread_mutex_unlock(&g_lock);
    if (ok) latejoin_aux_received(data, len);
}
static void forget(uint32_t i) {  // that slot's player is gone
    pthread_mutex_lock(&g_lock);
    g_heard[i] = 0, g_info_at[i] = 0, g_asked[i] = false, g_udp_slot[i].ip = 0;
    pthread_mutex_unlock(&g_lock);
}

// ---- who can do it
static void say_hello(uint64_t now) {
    static uint64_t last;
    static Hello was;
    uint32_t me = own(), r = record(me);
    if (me > 3 || !r) return;
    Hello m = {MAGIC, (uint8_t)me, VERSION, 0, 0, 0};
    if (quest_open() && LD32(r + REC_STATE) == 1)
        m.open = 1, m.quest = LD32(r + REC_QUEST), m.places = LD32(r + REC_PLACES), m.seconds = (uint32_t)((now - g_departed) / 1000000000ull);
    if (now - last < HELLO_NS && !memcmp(&m, &was, sizeof m)) return;
    if (m.open != was.open) LOG("[latejoin] our quest is %s for late joiners\n", m.open ? "open" : "closed");
    last = now, was = m;
    send_all(&m, sizeof m);
}

static void say_end(uint64_t now) {
    static uint64_t last;
    uint32_t me = own(), r = record(me), q = global(G_SQUEST);
    if (me > 3 || !r || !g_late || !g_have_record || !in_quest() || now - last < HELLO_NS) return;
    uint32_t st = LD8(q + SQ_STATE), id = LD32(r + REC_QUEST);
    if (st < 3 || st > 5 || !id) return;
    last = now;
    EndInfo e = {MAGIC, (uint8_t)me, VERSION, 0, id, {0}};
    memcpy(e.record, g_record, END_SIZE);
    send_all(&e, sizeof e);
}
// We came late, to a quest that ended while we loaded: it ends here too, as it did for the others.
static void hear_end(Cpu *c, uint32_t q, uint64_t now) {
    static uint64_t since;
    pthread_mutex_lock(&g_lock);
    EndInfo e = g_end;
    bool over = g_end_at > g_came_at;  // (not an earlier quest's)
    pthread_mutex_unlock(&g_lock);
    if (!over || (e.quest && e.quest != g_came_quest)) { since = 0; return; }
    if (!since) since = now;
    if (now - since < END_NS) return;
    since = 0;
    memcpy(G2H(g_msg), e.record, END_SIZE);
    ST8(g_msg + END_FINAL, 1);
    LOG("[latejoin] the quest ended while we loaded (state %u): over here too\n", e.record[0x28]);
    CALL(FN_END, q, g_msg, 0, 0);
}
static uint32_t object(uint32_t stage, uint32_t k) {  // one that breaks or moves; 0: none in that place
    uint32_t o = sane(stage) && k < ST_COUNT ? LD32(stage + ST_OBJECTS + 4 * k) : 0;
    return sane(o) ? o : 0;
}
static void say_stage(void) {
    uint32_t stage = LD32(G_STAGE);
    if (!sane(stage)) return;
    StageInfo t = {MAGIC, (uint8_t)own(), VERSION, (uint8_t)LD32(stage + ST_DRAGONATOR), g_own_quest, LD32(stage + ST_DRAGONATOR + 4), {0}};
    for (uint32_t k = 0; k < ST_COUNT; k++) if (object(stage, k)) t.damage[k] = LD8(object(stage, k) + KOBJ_DAMAGE);
    send_all(&t, sizeof t);
}
// We came late. (Every game makes the stage's objects in the same order.)
static void hear_stage(uint64_t now) {
    if (g_stage_done) return;
    if (!g_stage_from) g_stage_from = now + BEHIND_NS;
    pthread_mutex_lock(&g_lock);
    StageInfo t = g_stage;
    bool heard = g_stage_at >= g_stage_from;
    pthread_mutex_unlock(&g_lock);
    uint32_t stage = LD32(G_STAGE), worse = 0;
    if (!heard || t.slot != g_came_to || t.quest != g_came_quest || !sane(stage)) return;
    g_stage_done = true;
    for (uint32_t k = 0; k < ST_COUNT; k++) {
        uint32_t o = object(stage, k);
        if (o && t.damage[k] != LD8(o + KOBJ_DAMAGE)) ST8(o + KOBJ_DAMAGE, t.damage[k]), worse++;
    }
    uint32_t was = LD32(stage + ST_DRAGONATOR);
    bool clock = (LD16(stage + ST_FLAGS) & 2) && t.dragonator != 1 && t.dragonator != 2;
    if (clock) ST32(stage + ST_DRAGONATOR, t.dragonator), ST32(stage + ST_DRAGONATOR + 4, t.frames);
    if (worse) LOG("[latejoin] %u object(s) of the stage were damaged\n", worse);
    if (clock && was != t.dragonator) LOG("[latejoin] the Dragonator: state %u -> %u\n", was, t.dragonator);
}
// The fight with Ahtal-Ka (0: another quest, or it doesn't run yet): the two monsters.
static uint32_t ahtal(uint32_t *neset, uint32_t *ka) {
    uint32_t a = global(G_AHTAL);
    if (!sane(a) || LD8(a + AH_STATE) != 2) return 0;
    *neset = LD32(a + AH_NESET), *ka = LD32(a + AH_KA);
    return sane(*neset) && sane(*ka) && sane(LD32(*neset + EM_STATUS)) && sane(LD32(*ka + EM_STATUS)) ? a : 0;
}
static void say_ahtal(void) {
    uint32_t ne, ka, a = ahtal(&ne, &ka);
    if (!a) return;
    uint32_t sn = LD32(ne + EM_STATUS), sk = LD32(ka + EM_STATUS);
    AhtalInfo t = {MAGIC, (uint8_t)own(), VERSION, LD8(a + AH_PHASE), g_own_quest, LD8(a + AH_NO_NESET), {0}, {{0}}, LD8(ne + NE_STAGE), LD8(ne + NE_PARTS), LD8(ne + NE_DOWN), 0,
                   {0}, 0, LD32(ne + NE_TIMER), {LD32(sn + ST_PHASE_HP), LD32(sk + ST_PHASE_HP)}, LD32(sn + ST_PHASE_HP + 0x14)};
    for (uint32_t i = 0; i < 3; i++) {
        t.junk[i] = LD8(a + AH_JUNK + i);
        for (uint32_t k = 0; k < 3; k++) t.place[i][k] = LD32(a + 0x50 + 16 * i + 4 * k), t.place[i][3 + k] = LD32(a + 0x80 + 16 * i + 4 * k);
    }
    for (uint32_t i = 0; i < 7; i++) t.hp[i] = LD16(ne + NE_PARTS + 2 + 2 * i);
    send_all(&t, sizeof t);
}
// We came late. The phases only go up, and our game sees the next ones begin itself: what comes later is only for one it missed.
static void hear_ahtal(Cpu *c, uint64_t now) {
    static uint64_t behind;
    if (!g_ahtal_from) { g_ahtal_from = now, g_ahtal_done = false, behind = 0; return; }
    pthread_mutex_lock(&g_lock);
    AhtalInfo t = g_ahtal;
    bool heard = g_ahtal_at >= g_ahtal_from;
    pthread_mutex_unlock(&g_lock);
    uint32_t ne, ka, a = heard && t.slot == g_came_to && t.quest == g_came_quest ? ahtal(&ne, &ka) : 0;
    if (!a) return;
    for (uint32_t i = 0; i < 3 && !g_ahtal_done; i++) {
        if (t.junk[i] != 1 || LD8(a + AH_JUNK + i) != 1) continue;
        for (uint32_t k = 0; k < 6; k++) ST32(g_msg + 4 * k, t.place[i][k]);
        call5(c, FN_AH_JUNK, a, i, g_msg, g_msg + 12, 1);
    }
    uint32_t was = LD8(a + AH_PHASE);
    if (t.phase <= was) { g_ahtal_done = true, behind = 0; return; }
    if (!behind) behind = now;
    if (g_ahtal_done && now - behind < BEHIND_NS) return;
    g_ahtal_done = true, behind = 0;
    uint32_t sn = LD32(ne + EM_STATUS), sk = LD32(ka + EM_STATUS);
    CALL(FN_AH_PHASE, a, t.phase, 0, 0);
    ST8(a + AH_NO_NESET, t.no_neset);
    ST8(ne + NE_STAGE, t.stage), ST8(ne + NE_PARTS, t.parts), ST8(ne + NE_DOWN, t.down);
    for (uint32_t i = 0; i < 7; i++) ST16(ne + NE_PARTS + 2 + 2 * i, t.hp[i]);
    ST32(ne + NE_TIMER, t.timer);
    ST32(sn + ST_PHASE_HP, t.phase_hp[0]), ST32(sk + ST_PHASE_HP, t.phase_hp[1]), ST32(sn + ST_PHASE_HP + 0x14, t.part_hp);
    LOG("[latejoin] the fight with Ahtal-Ka: phase %u -> %u\n", was, t.phase);
}
static void say_quest(uint64_t now) {  // the host of the quest we are in
    static uint64_t last, until;
    static QuestInfo was;
    static BoxInfo was_b;
    static uint32_t was_phase;
    uint32_t me = own(), r = record(me), q = global(G_SQUEST), p = global(G_SPLAYER);
    if (me > 3 || !r || !g_own_quest || !in_quest() || LD8(q + SQ_STATE) != 2 || (!g_start_at && !g_late)) { until = 0; return; }
    QuestInfo m = {MAGIC, (uint8_t)me, VERSION, (uint8_t)g_started_with, g_own_quest, LD32(q + SQ_REWARD), {0}, LD8(q + SQ_FREE_FAINT), {0}};
    for (uint32_t i = 0; i < 5; i++) m.faints[i] = LD8(q + SQ_FAINTS + i), m.spawns[i] = LD8(q + SQ_SPAWNS + 12 * i + 1), m.units[i] = LD8(q + SQ_UNITS + 16 * i);
    for (uint32_t i = 0; i < 3; i++) m.flags[i] = LD32(q + SQ_OBJECTIVES + 12 * i), m.left[i] = LD16(q + SQ_OBJECTIVES + 12 * i + 6);
    uint32_t sup = q + SQ_SUPPLIES;
    BoxInfo b = {MAGIC, (uint8_t)me, VERSION, (uint8_t)((LD8(sup + 0xd0) != 0) | (LD8(sup + 0xda) != 0) << 1), g_own_quest, {{{0}}}, {LD32(sup + 0xb8), LD32(sup + 0xbc)}};
    for (uint32_t i = 0; i < 4; i++)
        for (uint32_t k = 0; k < 7; k++) {
            uint32_t at = q + SQ_BOX + 4 + 28 * i + 4 * k;
            b.in[i][k].item = LD16(at), b.in[i][k].n = (int16_t)LD16(at + 2);
        }
    uint32_t fight = global(G_AHTAL), phase = sane(fight) ? LD8(fight + AH_PHASE) : 0;
    bool changed = memcmp(&m, &was, sizeof m) || memcmp(&b, &was_b, sizeof b) || phase != was_phase, tell = changed || g_start_at;
    for (uint32_t i = 0; i < 4; i++) tell |= (g_late >> i & 1) && sane(p) && !LD32(p + UNITS + 4 * i);  // (let in, not here yet)
    pthread_mutex_lock(&g_lock);
    tell |= g_asked_quest, g_asked_quest = false;
    pthread_mutex_unlock(&g_lock);
    if (tell) until = now + TELL_NS;
    if (now >= until || now - last < (changed ? HELLO_NS / 5 : HELLO_NS)) return;
    last = now, was = m, was_b = b, was_phase = phase;
    send_all(&m, sizeof m);
    send_all(&b, sizeof b);
    say_stage();
    say_ahtal();
}
// We came late: the supplies taken and come before that, and the deliveries (a count only grows: the higher one is the newer).
static void hear_box(Cpu *c, uint32_t q) {
    pthread_mutex_lock(&g_lock);
    BoxInfo b = g_box;
    bool fresh = g_box_new;
    g_box_new = false;
    pthread_mutex_unlock(&g_lock);
    if (!fresh || b.slot != g_came_to || b.quest != g_came_quest) return;
    uint32_t sup = q + SQ_SUPPLIES;
    for (uint32_t i = 0; i < 2; i++) {
        uint32_t gone = b.taken[i] & ~LD32(sup + 0xb8 + 4 * i);
        if (gone) {
            ST32(sup + 0xb8 + 4 * i, LD32(sup + 0xb8 + 4 * i) | gone);
            LOG("[latejoin] supplies already taken: %08x of row %u on\n", gone, 4 * i);
        }
        if ((b.came >> i & 1) && !LD8(sup + 0xd0 + 10 * i)) {
            CALL(FN_ARRIVED, sup, i, 0, 0);
            LOG("[latejoin] the later supplies %u had come: %u\n", i, LD8(sup + 0xd0 + 10 * i));
        }
    }
    for (uint32_t i = 0; i < 4; i++)
        for (uint32_t k = 0; k < 7; k++) {
            uint32_t item = b.in[i][k].item;
            int n = b.in[i][k].n, have = 0;
            if (!item || n <= 0) continue;
            for (uint32_t j = 0; j < 7; j++) {
                uint32_t at = q + SQ_BOX + 4 + 28 * i + 4 * j;
                if (LD16(at) == item) have = (int16_t)LD16(at + 2);
            }
            if (n <= have) continue;
            CALL(FN_DELIVERED, q + SQ_BOX, i, item, (uint32_t)n);
            LOG("[latejoin] slot %u had delivered %d of item %x (%d here)\n", i, n, item, have);
        }
}
static void ask(uint32_t what) {
    Ask a = {MAGIC, (uint8_t)own(), VERSION, (uint8_t)what};
    send_all(&a, sizeof a);
}
// We came late: what happened before that. The game counts a faint or a kill when it hears of it, and loses the ones it hears
// of while loading.
static void hear_quest(Cpu *c, uint64_t now) {
    uint32_t q = global(G_SQUEST);
    QuestInfo m;
    if (g_came_to < 0 || !in_quest() || LD8(q + SQ_STATE) != 2) return;
    hear_end(c, q, now);
    if (LD8(q + SQ_STATE) != 2) return;
    static uint64_t waits, asked;  // (the next monster's arrival is agreed on by all games: the others did that before we came)
    uint32_t which = LD8(q + SQ_ARRIVES);
    if (LD8(q + SQ_ARRIVAL) != 5 || which > 4 || LD8(q + SQ_PLACED + which)) waits = 0;
    else if (!waits) waits = now;
    else if (now - waits > HELLO_NS && now - asked > ASK_NS) {
        asked = now;
        ask(which);
        LOG("[latejoin] asking where the quest's monster %u is\n", which);
    }
    uint64_t age;
    if (!last_info(g_came_to, &m, now, &age)) return;
    if (!g_came_quest) g_came_quest = m.quest;  // (not told yet when we were let in)
    if (m.quest != g_came_quest) return;
    hear_box(c, q);
    hear_stage(now);
    hear_ahtal(c, now);
    bool more = m.faints[0] > LD8(q + SQ_FAINTS), used = m.free_faint == 1 && !LD8(q + SQ_FREE_FAINT), other[3];
    uint32_t due = 0;  // monsters that came (or are due) there and not here (a bit each). Intruders come by the clock.
    for (uint32_t i = 0; i < 5; i++) {
        uint32_t at = q + SQ_SPAWNS + 12 * i;
        due |= ((m.spawns[i] == 1 || m.spawns[i] == 2) && !LD8(at + 1) && !(LD8(at + 2) & 4)) << i;
    }
    for (uint32_t i = 0; i < 3; i++) {
        uint32_t f = LD32(q + SQ_OBJECTIVES + 12 * i);
        other[i] = !((f ^ m.flags[i]) & ~OBJ_DONE) && ((m.flags[i] & ~f & OBJ_DONE) || m.left[i] != LD16(q + SQ_OBJECTIVES + 12 * i + 6));
    }
    if (!due && !more && !used && !other[0] && !other[1] && !other[2]) { g_behind = 0; return; }
    if (!g_behind) g_behind = now;
    if (age > FRESH_NS) {  // (as it was some time ago: how is it now?)
        if (now - asked > ASK_NS && member((uint32_t)g_came_to) == 3) asked = now, ask(ASK_QUEST);
        return;
    }
    if (now - g_behind < BEHIND_NS) return;
    g_behind = 0;
    // One at a time, as if its turn had just come: the game then brings it itself (at once with one other there, dead or not).
    for (uint32_t i = 0; i < 5; i++) {
        uint32_t wave = m.units[i] / 10 - (LD32(q + SQ_FLAGS) >> 3 & 1);
        if (!(due >> i & 1)) continue;
        if (m.spawns[i] == 2) {
            if (LD8(q + SQ_SPAWN_STEP) != 1 || LD8(q + SQ_WAVE + 2) || wave > 5) break;
            ST8(q + SQ_WAVE, wave), ST8(q + SQ_WAVE + 1, m.units[i] % 10), ST8(q + SQ_WAVE + 2, 1u << i);
        }
        ST8(q + SQ_SPAWNS + 12 * i + 1, 1);
        LOG("[latejoin] the quest's monster %u is due here too (number %u)\n", i, m.units[i]);
        break;
    }
    for (uint32_t i = 0; i < 3; i++) {
        uint32_t o = q + SQ_OBJECTIVES + 12 * i;
        if (!other[i]) continue;
        LOG("[latejoin] objective %u: %u left -> %u%s\n", i, LD16(o + 6), m.left[i], m.flags[i] & 0x20 ? ", done" : "");
        ST16(o + 6, m.left[i]);
        ST32(o, LD32(o) | (m.flags[i] & OBJ_DONE));
    }
    if (used) ST8(q + SQ_FREE_FAINT, 1);
    if (!more && !used) return;
    uint32_t reward = LD32(q + SQ_REWARD);
    if (more) {
        for (uint32_t i = 0; i < 5; i++) ST8(q + SQ_FAINTS + i, m.faints[i]);
        if (m.reward && m.reward < reward) ST32(q + SQ_REWARD, m.reward);
    }
    LOG("[latejoin] the quest had %u faint(s)%s: reward %u -> %u\n", m.faints[0], m.free_faint == 1 ? " and the free one" : "", reward, LD32(q + SQ_REWARD));
}

// ---- the records
static void left(uint32_t i) {  // that player is out of the quest: out of every record's joined and standing by
    for (uint32_t k = 0; k < 4; k++) {
        uint32_t r = record(k);
        if (r && LD32(r + REC_STATE) == 1) ST32(r + REC_PLACES, LD32(r + REC_PLACES) & ~(0x00010100u << i));
    }
    g_own_places &= ~(0x00010100u << i);
    g_late &= ~(1u << i);
}

// Signed up for a quest that has departed and is open (not at the gate yet): its start was sent again for somebody else.
// The game takes that for "they left without us" (event 11) and drops our sign-up, but the quest's record keeps our place:
// the gate didn't take us any more, nor the board ("full" with four).
static bool signed_up_late(void) {
    uint32_t h = global(G_HALL);
    return !in_quest() && (g_signed & g_opened) && sane(h) && LD8(h + HALL_SIGNED);
}
static void keep_records(Cpu *c) {
    uint32_t me = own();
    if (me > 3 || !record(me)) return;
    bool quest = in_quest();
    if (g_was_quest && !quest) left(me);
    g_was_quest = quest;
    // Our own quest: recruiting again for as long as it is open. Only the host's own record: every hunter who departed
    // with others has the quest in the own record too, and 0x5c0d20 takes one whose record isn't at "departed" for gone.
    uint32_t r = record(me), st = LD32(r + REC_STATE), id = LD32(r + REC_QUEST);
    if (st == 0) g_own_quest = 0;
    if (st != 1 || !quest) g_reopened = false;
    if (st == 1 && !quest) g_departed = plat_now_ns();  // (until it departs)
    if (st == 1 && quest && !quest_open()) ST32(r + REC_STATE, 2), g_reopened = false;
    else if (st == 1) g_own_quest = id, g_own_places = LD32(r + REC_PLACES);
    else if (st == 2 && id && id == g_own_quest && quest_open()) {
        // (whoever had signed up but wasn't at the gate was left behind, their game dropped it: the place is free again)
        if (!g_restart) g_own_places &= ~0xff00u | (g_own_places >> 8 & 0xff00u);
        g_restart = false;
        ST32(r + REC_PLACES, g_own_places);
        g_reopened = true;  // (first: departed() is asked on other threads)
        ST32(r + REC_STATE, 1);
    }
    if (quest || LD32(r + REC_STATE) == 2) return;
    // In the hub: the others' quests, as their hosts say.
    for (uint32_t i = 0; i < 4; i++) {
        if (i == me) continue;
        uint32_t bit = 1u << i;
        r = record(i), st = LD32(r + REC_STATE), id = LD32(r + REC_QUEST);
        Hello h;
        bool open = can(i, &h) && h.open && h.quest == id;
        if (st == 1) g_signed = (g_signed & ~bit) | (LD8(r + REC_PLACES + 1) >> me & 1 ? bit : 0);
        if (st == 0) g_opened &= ~bit, g_touched &= ~bit, g_signed &= ~bit;
        else if (open && member(i) != 1 && (st == 2 || !(g_opened & bit))) {  // (1: we came to the hub after its departure)
            ST32(r + REC_PLACES, h.places);
            ST32(r + REC_STATE, 1);
            g_opened |= bit, g_touched |= bit;
            LOG("[latejoin] slot %u's quest can be joined late (places / players %08x)\n", i, h.places);
        } else if (st == 1 && (g_opened & bit) && !open) {
            if ((g_signed & bit) && signed_up_late()) {  // over before we got to it: now they did leave without us
                uint32_t saved[16];
                memcpy(saved, c->r, sizeof saved);
                c->r[0] = global(G_HALL), c->r[1] = 11, c->r[2] = 0;
                fnhook_call_original(c, FN_EVENT);
                memcpy(c->r, saved, sizeof saved);
            }
            ST32(r + REC_STATE, 2);
            g_opened &= ~bit;
            LOG("[latejoin] slot %u's quest can't be joined any more\n", i);
        } else if (st == 2 && (g_touched & bit) && member(i) == 1) {
            // (its host is back in the hub: over. The game clears only the records it closed itself.)
            ST32(r + REC_STATE, 0), ST32(r + REC_QUEST, 0), ST32(r + REC_PLACES, 0);
            g_touched &= ~bit;
        }
    }
}

// The game asks the own record of each player whether they are in the quest: who is present, who left, and whom the monsters go
// for (sEnemy +0x25ac, made anew every update by 0x2692ac: a hunter who isn't in the quest has no attention score and is never
// a target). With our record back at "recruiting" we weren't: monsters ignored whoever had posted the quest. Here we are.
static void departed(Cpu *c) {
    uint32_t net = c->r[0], slot = c->r[1];
    fnhook_call_original(c, FN_DEPARTED);
    if (c->r[0] || !g_reopened || slot != own() || !in_quest()) return;
    uint32_t r = record(slot), up = CALL(FN_LINK, global(G_SESSION), 0, 0, 0);
    if (r && LD32(r + REC_STATE) == 1 && sane(up) && LD32(net + 24 * LD32(up + 0x41cc) + 0x5c) == 3) RET(1);
}

// The board shows a quest once: the first record at "departed" takes everybody with the same id into its entry. Whoever left
// with the host has the quest in the own record too, so with a lower number than the host the entry became theirs (no places,
// departed) and the host's open one was never shown. An id's lowest byte is the poster's number + 1.
static void list(Cpu *c) {
    uint32_t hid = 0;
    if (active() && !in_quest())
        for (uint32_t k = 0; k < 4; k++) {
            uint32_t r = record(k), id = r ? LD32(r + REC_QUEST) : 0, host = (id & 0xff) - 1, h = host != k ? record(host) : 0;
            if (r && h && LD32(r + REC_STATE) == 2 && LD32(h + REC_STATE) == 1 && LD32(h + REC_QUEST) == id)
                ST32(r + REC_STATE, 0), hid |= 1u << k;
        }
    fnhook_call_original(c, FN_LIST);
    for (uint32_t k = 0; k < 4; k++) if (hid >> k & 1) ST32(record(k) + REC_STATE, 2);
}

// ---- the Quest Board: a quest that departed has a ribbon, and one that can be joined all the same has it too; it says
// which of the two it is.
static void board(Cpu *c) {
    uint32_t e = c->r[2], put = 0;
    if (!sane(e) || !active() || in_quest()) { fnhook_call_original(c, FN_BOARD); return; }
    int n = 0;
    g_ribbons = 0;
    for (uint32_t k = 0; k < 4; k++) {
        uint32_t a = e + BOARD_ENTRY * k, slot = LD32(a + BOARD_SLOT);
        if (!LD32(a)) continue;
        Hello h;
        bool open = slot < 4 && (g_opened >> slot & 1) && can(slot, &h);
        if (open && !LD8(a + BOARD_GONE)) ST8(a + BOARD_GONE, 1), ST32(a + 8, h.seconds), put |= 1u << k;
        if (LD8(a + BOARD_GONE)) g_ribbons |= open << n++;
    }
    static const char *const text[2] = {UI_TEXT("Late Join: Closed"), UI_TEXT("Late Join: Open")};
    for (int i = 0; i < 2; i++) snprintf((char *)G2H(g_ribbon[i]), 64, "%s", settings_text(game_text_language(), text[i]));
    g_drawn = 0;
    fnhook_call_original(c, FN_BOARD);
    g_drawn = -1;
    for (uint32_t k = 0; k < 4; k++) if (put >> k & 1) ST8(e + BOARD_ENTRY * k + BOARD_GONE, 0);
}
static void game_text(Cpu *c) {
    if (g_drawn >= 0 && c->r[1] == TXT_FILE && c->r[2] == TXT_PROGRESS) { RET(g_ribbon[g_ribbons >> g_drawn++ & 1]); return; }
    fnhook_call_original(c, FN_GAME_TEXT);
}

// ---- messages kept
static void keep(Msg *m, Cpu *c, uint32_t words) {
    m->mgr = c->r[0], m->flags = c->r[3], m->id = LD32(c->r[13]), m->n = words, m->at = plat_now_ns();
    for (uint32_t k = 0; k < words; k++) m->body[k] = LD32(c->r[1] + 4 * k);
}
static void keep_em(Cpu *c) {
    Msg m;
    keep(&m, c, 12);
    for (uint32_t i = 0; i < g_ems; i++)
        if (g_em[i].id == m.id && g_em[i].body[2] == m.body[2] && g_em[i].body[3] == m.body[3]) return;
    if (g_ems < 24) g_em[g_ems++] = m;
}
static void keep_em_action(Cpu *c) {
    uint32_t em = LD16(c->r[1] + 0xc), i = 0;
    if (em >= 10000) return;  // (small monsters, net/emsync.c: they would push the large ones out)
    while (i < 7 && g_em_action[i].n && (g_em_action[i].body[3] & 0xffff) != em) i++;
    keep(&g_em_action[i], c, 44);
}
static void send_again(Cpu *c, const Msg *m, uint32_t to) {  // to this player only
    if (!m->n) return;
    for (uint32_t k = 0; k < 48; k++) ST32(g_msg + 4 * k, k < m->n ? m->body[k] : 0);
    call5(c, FN_SEND, m->mgr, g_msg, to, m->flags, m->id);
}

// The stage: a game says once that a wall broke or a gate moved, and what a siege's fort has left only when it is hit. A
// newcomer had everything whole and the fort at its full HP, and would have told everybody so with the next hit, had its game
// come to run the monster. Told twice changes nothing: an object ignores an action it already has (0x715328).
static void post(Cpu *c, uint32_t kind, uint32_t vt, uint32_t a, uint32_t b, uint32_t to) {
    uint32_t by = CALL(FN_MESSAGE, LD32(G_NETWORK), kind, 0, 0);
    if (!sane(by)) return;
    for (uint32_t k = 0; k < 48; k++) ST32(g_msg + 4 * k, 0);
    ST32(g_msg, vt), ST32(g_msg + 8, a), ST32(g_msg + 12, b);
    call5(c, FN_POST, by, LD32(by + 0x24), g_msg, 0x10, to);
}
static void send_stage(Cpu *c, uint32_t to) {  // from the quest's host, to this player only
    uint32_t q = global(G_SQUEST), stage = LD32(G_STAGE), told = 0;
    if (!g_own_quest || !sane(q)) return;
    for (uint32_t k = 0; k < ST_COUNT; k++) {
        uint32_t o = object(stage, k);
        if (!o || LD8(o + KOBJ_ACTION) == 0xff) continue;
        post(c, 112, VT_OBJECT, LD8(o + KOBJ_AREA) | LD8(o + KOBJ_NUMBER) << 8 | LD8(o + KOBJ_ACTION) << 16 | (uint32_t)LD8(o + KOBJ_DAMAGE) << 24, 0, to);
        told++;
    }
    uint32_t phase = LD8(q + SQ_SIEGE);
    if (phase) {
        post(c, 102, VT_FORT, phase | 0xffff0000u, 0xffff, to);
        post(c, 102, VT_FORT, 4 | (uint32_t)LD16(q + SQ_FORT) << 16, LD16(q + SQ_FORT + 2), to);
    }
    if (told || phase) LOG("[latejoin] slot %u told of %u objects of the stage, siege phase %u, fort %u / %u\n", to, told, phase, LD16(q + SQ_FORT), LD16(q + SQ_FORT + 2));
}

// A monster's last action says where the monster was and what HP it had as it began. Lao-Shan Lung walks through the Fortress in a
// few very long ones: a newcomer saw him set out again from there, and stay that far behind. So a long one (a walk, sleep) goes
// out from where the monster is now; a short one as it was: it ends where it does for the others.
#define LONG_ACTION_NS 5000000000ull
static void send_em_action(Cpu *c, const Msg *m, uint32_t to, uint64_t now) {
    if (!m->n) return;
    Msg t = *m;
    uint32_t all = LD32(G_ENEMIES);
    for (uint32_t k = 0; sane(all) && k < 10; k++) {
        uint32_t em = LD32(all + 0x1c + 4 * k), st = sane(em) ? LD32(em + EM_STATUS) : 0;
        if (!sane(st) || LD16(st + 0x1b6) != (t.body[3] & 0xffff)) continue;
        t.body[15] = LD32(st + 0x370);
        if (now - t.at < LONG_ACTION_NS) break;
        for (uint32_t i = 0; i < 3; i++) t.body[9 + i] = LD32(st + 0x40 + 4 * i);
        t.body[19] = LD16(st + 0x50) | (uint32_t)LD16(st + 0x54) << 16, t.body[20] = (t.body[20] & 0xffff0000u) | LD16(st + 0x58);
        break;
    }
    send_again(c, &t, to);
}

// ---- hooks: the start
static void event(Cpu *c) {
    uint32_t ev = c->r[1], who = sane(c->r[2]) ? LD32(c->r[2]) : 4;
    if (!active()) { fnhook_call_original(c, FN_EVENT); return; }
    if (ev == 20 && who < 4) {  // "this player departs with us"
        uint32_t st = member(who);
        if (quest_able() && st != 1) { RET(0); return; }  // (here already: the start was sent again for somebody else)
        if ((st == 4 || st == 0) && !in_quest() && can(who, NULL)) {  // they left before us: we are the newcomer
            ST32(LD32(G_NETWORK) + NET_MEMBER + 4 * who, 1);  // (3 is only accepted after 1)
            g_we_late = who != own();
            for (int i = 0; g_we_late && i < 4; i++) if (g_signed >> i & 1) g_came_to = i;
            QuestInfo m;  // (now: the host can be gone before our quest is set up)
            if (g_we_late) {
                bool told = info_of(g_came_to, &m);
                g_came_at = plat_now_ns(), g_came_quest = told ? m.quest : 0, g_came_with = told ? m.hunters : 0;
            }
        }
    }
    // 11: "the others left without us", every 3 to 4; 10, 17: the quest's players anew. All of them come with the start.
    if ((ev == 10 || ev == 11 || ev == 17) && quest_able()) { RET(0); return; }
    if (ev == 11 && signed_up_late()) {
        for (uint32_t i = 0; i < 4; i++) if (member(i) == 3) CALL(0x42d8f4, LD32(G_NETWORK), i, 4, 0);
        RET(0);
        return;
    }
    if (ev == 21 && who < 4) left(who);
    bool newcomer = ev == 20 && who < 4 && quest_able();
    if (newcomer && who != own()) g_had_late = true;  // (before the game counts the newcomer)
    fnhook_call_original(c, FN_EVENT);
    if (newcomer && who != own() && member(who) == 3) g_late |= 1u << who, g_rebuild |= 1u << who;
}

static bool alone(void) { return g_we_late && (g_step == 3 || g_step == 4); }
static void setup(Cpu *c) {
    uint32_t s = LD32(c->r[0] + SQ_STEP);
    if (s == 0) {
        if (!g_we_late) g_came_to = -1, g_came_quest = 0;
        g_had_late = g_we_late, g_behind = 0, g_have_record = false;
        g_stage_from = g_ahtal_from = 0, g_stage_done = false;
        g_started_with = g_we_late ? g_came_with : 0;
        g_recolour = 0, g_start[1].n = 0, g_ems = 0;
        for (int i = 0; i < 8; i++) g_em_action[i].n = 0;
    }
    if (s == 15 && !g_we_late && !g_started_with) {
        uint32_t sel = LD32(G_SELECTOR);
        g_started_with = sane(sel) ? LD32(sel + SEL_HUNTERS) : 0;
        if (g_started_with > 4) g_started_with = 0;
    }
    if (s == 15 && g_we_late) {
        g_we_late = false;
        LOG("[latejoin] we are in: quest set up (slot %d's, started with %u hunters)\n", g_came_to, g_started_with);
    }
    g_step = s;
    fnhook_call_original(c, FN_SETUP);
}
static void present(Cpu *c) {
    if (alone()) RET(c->r[1] == own());
    else fnhook_call_original(c, FN_PRESENT);
}
static void leader(Cpu *c) {
    if (alone()) RET(1);
    else fnhook_call_original(c, FN_LEADER);
}
// Start messages: type 1 each hunter's own 8 bytes, 2 the leader's block, 3 / 4 ready / go.
static void start_message(Cpu *c) {
    uint32_t sq = c->r[0], m = c->r[1], from = c->r[2];
    if (!sane(m) || from > 3 || !active()) { fnhook_call_original(c, FN_START_MSG); return; }
    uint32_t type = LD8(m + 8);
    if (from != own() && can(from, NULL) && (g_we_late || member(from) == 4)) {  // sent again for us: used at our own start
        uint32_t *to = type == 1 ? g_their[from] : type == 2 ? g_block : NULL;
        if (to) for (uint32_t k = 0; k < 4; k++) to[k] = LD32(m + 8 + 4 * k);
        if (type == 1) g_have_their[from] = true;
        if (type == 2) g_have_block = true;
        return;
    }
    if (g_we_late && from == own() && type == 2) {
        for (uint32_t i = 0; i < 4; i++) {
            if (!g_have_their[i]) continue;
            g_have_their[i] = false;
            for (uint32_t k = 0; k < 48; k++) ST32(g_msg + 4 * k, k >= 2 && k < 6 ? g_their[i][k - 2] : 0);
            uint32_t saved[16];
            memcpy(saved, c->r, sizeof saved);
            c->r[0] = sq, c->r[1] = g_msg, c->r[2] = i;
            fnhook_call_original(c, FN_START_MSG);
            memcpy(c->r, saved, sizeof saved);
        }
        if (g_have_block) for (uint32_t k = 0; k < 4; k++) ST32(m + 8 + 4 * k, g_block[k]);
        else LOG("[latejoin] the host's start data is missing: the monsters' HP may differ\n");
        g_have_block = false;
    }
    fnhook_call_original(c, FN_START_MSG);
}

static void send(Cpu *c) {
    uint32_t m = c->r[1], vt = sane(m) && active() ? LD32(m) : 0;
    switch (vt) {
    case VT_LOADED: if (LD8(m + 8) == 1) keep(&g_loaded, c, 4); break;
    case VT_EM_SET: case VT_EM_CONTACT: case VT_EM_ARRIVE: keep_em(c); break;
    case VT_EM_ACTION: keep_em_action(c); break;
    case VT_PL_ACTION: keep(&g_action, c, 44); break;
    case VT_START: {
        uint32_t type = LD8(m + 8);
        if (type == 1) keep(&g_start[0], c, 8);
        else if (alone()) c->r[2] = own();  // (our handshake with ourselves)
        else if (type == 2) keep(&g_start[1], c, 8);
        break;
    }
    }
    fnhook_call_original(c, FN_SEND);
}

static void loaded(Cpu *c) {
    uint32_t received = c->r[2], from = c->r[3];
    fnhook_call_original(c, FN_LOADED);
    if (received != 1 || from > 3 || !(g_late >> from & 1) || g_spawn_at[from]) return;
    uint64_t now = plat_now_ns();
    g_spawn_at[from] = now + 10 * MS;
    uint32_t q = global(G_SQUEST);
    if (sane(q)) ST8(q + SQ_LOADED + from, 0);  // (ours is long past waiting for it: nothing left for the next quest)
    uint32_t saved[16];
    memcpy(saved, c->r, sizeof saved);
    send_again(c, &g_loaded, from);
    memcpy(c->r, saved, sizeof saved);
    g_again_at[from] = now + 330 * MS, g_again[from] = 4;
}
// The quest clock: every 61 s (and when the host asks anew, let_in) the games tell each other theirs and all go on from the
// lowest. A newcomer still loading is already asked, and its clock is 0: time was up for everybody. It answers once its hunt is on;
// a 0 from one that doesn't know this (the emulators' plugin 1.0.0) counts as our own clock.
static void clock_message(Cpu *c) {
    if (active() && c->r[2] == 0 && LD8(c->r[0] + SQ_STATE) < 2) { g_clock_asked = true; return; }
    if (active() && c->r[2] == 1 && !c->r[3] && c->r[1] < 4 && (g_late >> c->r[1] & 1)) {
        c->r[3] = LD32(c->r[0] + SQ_CLOCK);
        LOG("[latejoin] slot %u was asked for the quest clock while loading: left out\n", c->r[1]);
    }
    fnhook_call_original(c, FN_CLOCK);
}
static void quest_end(Cpu *c) {
    uint32_t rec = c->r[1];
    if (active() && sane(rec) && LD8(rec + END_FINAL)) {
        memcpy(g_record, G2H(rec), END_SIZE), g_have_record = true;
        uint32_t st = g_record[0x28];
        if (g_we_late && st >= 3 && st <= 5) {  // (the others' game may not have EndInfo: the emulators' plugin 1.0.0)
            pthread_mutex_lock(&g_lock);
            g_end.quest = 0, g_end_at = plat_now_ns();
            memcpy(g_end.record, g_record, END_SIZE);
            pthread_mutex_unlock(&g_lock);
        }
    }
    fnhook_call_original(c, FN_END);
}
static void clock_answer(Cpu *c) {
    uint32_t q = global(G_SQUEST);
    if (!g_clock_asked || !sane(q)) return;
    if (!in_quest() && !g_we_late) { g_clock_asked = false; return; }
    if (LD8(q + SQ_STATE) != 2) return;
    g_clock_asked = false;
    CALL(FN_CLOCK, q, own(), 0, 0);
}
static void em_action(Cpu *c) {  // another player's game runs this monster now: our last word about it is old
    if (c->r[2] == 1 && sane(c->r[1]) && c->r[3] != own())
        for (int i = 0; i < 8; i++)
            if (g_em_action[i].n && (g_em_action[i].body[3] & 0xffff) == LD16(c->r[1] + 0xc)) g_em_action[i].n = 0;
    fnhook_call_original(c, FN_EM_ACTION);
}

// ---- the newcomer in the games already in the quest
static void take_info(Cpu *c, uint32_t i) {  // that player's part of 0x47745c (which starts by wiping everybody)
    uint32_t p = global(G_SPLAYER), x = global(G_LINKS), w = global(G_SOTOMO), n = global(G_NETWORK_P);
    if (!sane(p) || !sane(x) || !sane(w) || !sane(n)) return;
    uint32_t dst = p + INFO * i + 0x5dc, src = p + INFO * i + 0x1b5c;
    CALL(0x6d399c, CALL(0x6d31d0, x, i, 0, 0), CALL(0x6d31dc, x, i, 0, 0), 0, 0);
    if ((CALL(0x42d8b4, n, i, 0, 0) & 0xff) != 1 || (CALL(0x46fddc, src, 0, 0, 0) & 0xff) != 1) {
        LOG("[latejoin] no hunter data of slot %u\n", i);
        return;
    }
    CALL(0x46e600, dst, src, 0, 0);
    CALL(0x46e580, dst, 3, 0, 0);
    CALL(0x46fde8, dst, 1, 0, 0);
    ST16(p + INFO * i + 0xae2, 0);
    CALL(0x46fdb8, dst, CALL(0x6d31d0, x, i, 0, 0), 1, 0);
    CALL(0x6d399c, CALL(0x6d3200, x, i, 0, 0), CALL(0x6d320c, x, i, 0, 0), 0, 0);
    uint32_t palico = CALL(0x458ef0, w, i, 0, 0);
    if (palico) CALL(0x457514, w, i, palico, 0);
}
static void palicos_leave(Cpu *c) {
    uint32_t w = global(G_SOTOMO);
    for (uint32_t i = 0; sane(w) && i < 4; i++) {
        uint32_t u = LD32(w + UNITS + 4 * i);
        if (!sane(u)) continue;
        VCALL(u, 0x40, 0);  // (as 0x476700 does with a hunter who left)
        ST32(w + UNITS + 4 * i, 0);
    }
}
static void palico_comes(Cpu *c, uint32_t i) {  // 0x207de8
    uint32_t w = global(G_SOTOMO), info = sane(w) ? CALL(0x45952c, w, i, 0, 0) : 0;
    if (sane(info) && CALL(0x46fe44, info, 1, 0, 0) == 1) CALL(0x458f44, w, i, 1, 0);
}
// Colours in the name list and on the map (0x2078b8): a hunter's goes by the seat in the hub, then the Palicos in the
// same order.
static void colours(Cpu *c) {
    uint32_t p = global(G_SPLAYER), w = global(G_SOTOMO), hall = global(G_HALL), next = 0;
    if (!sane(p) || !sane(w) || !sane(hall)) return;
    int32_t col[4];
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t u = LD32(p + UNITS + 4 * i);
        col[i] = -1;
        if (!sane(u)) continue;
        col[i] = (int32_t)CALL(0x5bfce4, hall, LD8(u + UNIT_SLOT), 0, 0);
        if (col[i] < 0) col[i] = (int32_t)i;
        if (next <= (uint32_t)col[i]) next = (uint32_t)col[i] + 1;
        uint32_t was = VCALL(u, 0x1a0, 0);
        if (was != (uint32_t)col[i] && was < 4) g_recolour |= 1u << i;
        VCALL(u, 0x1a4, (uint32_t)col[i]);
    }
    for (int k = 0; k < 4; k++)
        for (uint32_t i = 0; i < 4; i++) {
            uint32_t u = LD32(w + UNITS + 4 * i);
            if (col[i] != k || !sane(u)) continue;
            uint32_t n = next > 3 ? 3 : next, was = VCALL(u, 0x1a0, 0);
            next++;
            if (was != n && was < 4) g_recolour |= 0x10u << i;
            VCALL(u, 0x1a4, n);
        }
}

// The list at the left has four rows (window 3: +0x50 the row objects, each with its hunter +0x4c and kind +0x50, 0 a
// hunter, 1 a Palico) filled when the quest starts: the game hides and moves them but never gives a free one to somebody
// new (0x763c68). The names over the hunters' heads (window 8) are only made at the start, and only with two or more.
static void hud(Cpu *c) {
    uint32_t h = c->r[0];
    fnhook_call_original(c, FN_HUD);
    if (!g_late && !g_recolour) return;
    uint32_t saved[16];
    memcpy(saved, c->r, sizeof saved);
    uint32_t win = CALL(0x85cb3c, h, 3, 0, 0), n = LD32(h + 0x5c), rows = sane(win) ? LD32(win + 0x50) : 0;
    for (uint32_t k = 0; sane(rows) && k < n && k < 4; k++) {
        uint32_t who = LD32(h + 0x3c + 4 * k), kind = LD32(h + 0x4c + 4 * k), row = 0, at = 0;
        bool there = false;
        for (uint32_t q = 0; q < 4 && !there; q++) {
            uint32_t o = LD32(rows + 4 * q);
            if (!sane(o)) continue;
            bool used = false;  // (a row whose hunter or Palico is gone is free too)
            for (uint32_t j = 0; j < n && j < 4; j++)
                used |= LD32(o + 0x4c) == LD32(h + 0x3c + 4 * j) && LD32(o + 0x50) == LD32(h + 0x4c + 4 * j);
            if (LD32(o + 0x4c) == who && LD32(o + 0x50) == kind) {
                there = true;
                uint32_t w = global(kind ? G_SOTOMO : G_SPLAYER), bit = who < 4 && kind < 2 ? 1u << (who + 4 * kind) : 0;
                uint32_t u = bit && sane(w) ? LD32(w + UNITS + 4 * who) : 0;
                if (!sane(u) || !(g_recolour & bit)) continue;
                g_recolour &= ~bit;  // (the end of the row's own setup, 0x834278)
                uint32_t colour = CALL(0x760f80, global(G_COLOURS), VCALL(u, 0x1a0, 0), 0, 0);
                CALL(0x76e6fc, o, LD32(o + 0x58), LD32(LD32(G_ROW_PANES) + 32 * LD32(o + 0x54)), colour);
            } else if (!used && !row) row = o, at = q;
        }
        if (there || !row) continue;
        CALL(0x833d14, row, at, 0, 0);
        CALL(0x833d08, row, who, kind, 0);
        VCALL(row, 0x48, 0);
        ST8(win + 0x58, 1);  // (place the rows anew)
    }
    if (n >= 2 && !CALL(0x85cb3c, h, 8, 0, 0)) {  // as 0x865844
        CALL(0x770688, g_hud_block, 0, 0, 0);
        ST32(g_hud_block + 0x30, global(G_HUD_BLOCK));
        CALL(0x85ca84, h, 8, LD32(G_HUD_NAMES), g_hud_block);
        CALL(0x770710, g_hud_block, 0, 0, 0);
        uint32_t names = CALL(0x85cb3c, h, 8, 0, 0);
        if (sane(names)) CALL(0x76e0f8, names, 1, 0, 0), CALL(0x76e0f8, names, 2, 0, 0);
    }
    memcpy(c->r, saved, sizeof saved);
}

static void let_in(Cpu *c, uint64_t now) {
    uint32_t me = own(), r = record(me);
    if (me > 3 || !r || !in_quest()) {
        g_late = g_rebuild = 0, g_start_at = 0;
        memset(g_spawn_at, 0, sizeof g_spawn_at), memset(g_again, 0, sizeof g_again);
        return;
    }
    // The host: somebody stands by at the gate. The start goes out again a second later (two at once come together).
    if (LD32(r + REC_STATE) == 1 && quest_open()) {
        uint32_t by = LD8(r + REC_PLACES + 2) & ~(1u << me) & ~g_late, fresh = 0;
        for (uint32_t i = 0; i < 4; i++) if ((by >> i & 1) && member(i) == 1 && can(i, NULL)) fresh |= 1u << i;
        if (!fresh) g_start_at = 0;
        else if (!g_start_at) g_start_at = now + 1000 * MS;
        else if (now >= g_start_at) {
            g_start_at = 0, g_late |= fresh, g_restart = true;
            LOG("[latejoin] letting in slots %x\n", fresh);
            CALL(FN_START, global(G_HALL), 0, 0, 0);
        }
    }
    for (uint32_t i = 0; i < 4; i++) {
        if (g_rebuild >> i & 1) {
            g_rebuild &= ~(1u << i);
            send_again(c, &g_start[0], i);
            send_again(c, &g_start[1], i);
            take_info(c, i);
            if (hunters() > 2) palicos_leave(c);
        }
        if (g_spawn_at[i] && now >= g_spawn_at[i]) {
            g_spawn_at[i] = 0;
            uint32_t p = global(G_SPLAYER);
            if (sane(p) && !LD32(p + UNITS + 4 * i)) {
                CALL(0x474cf0, p, i, 0, 0);
                if (hunters() == 2) palico_comes(c, i);
                colours(c);
                LOG("[latejoin] slot %u is in the quest, %u hunters\n", i, hunters());
            }
        }
        pthread_mutex_lock(&g_lock);
        bool ask = g_asked[i];
        g_asked[i] = false;
        pthread_mutex_unlock(&g_lock);
        if (ask && i != me && member(i) == 3 && !g_again[i]) g_again[i] = 2, g_again_at[i] = now;
        if (g_again[i] && now >= g_again_at[i]) {
            g_again[i]--, g_again_at[i] = now + 500 * MS;
            send_again(c, &g_action, i);
            if (g_again[i] == 1) {
                for (uint32_t k = 0; k < g_ems; k++) send_again(c, &g_em[k], i);
                send_stage(c, i);
                uint32_t q = global(G_SQUEST);
                ST16(q + SQ_CLOCK_SYNC, 0xffff);  // (last corrected long ago: now, 0x5a56b4)
            }
            if (g_again[i] == 0) for (int k = 0; k < 8; k++) send_em_action(c, &g_em_action[k], i, now);
        }
    }
}

void latejoin_tick(Cpu *c) {
    static bool was;
    bool on = active();
    if (!on) {
        if (was) {
            uint32_t r = record(own());  // (switched off in our open quest: departed again, as it was)
            if (g_reopened && r && in_quest() && LD32(r + REC_STATE) == 1) ST32(r + REC_STATE, 2);
            g_reopened = false;
            for (uint32_t i = 0; i < 4; i++) forget(i);
            g_we_late = g_was_quest = g_restart = false, g_late = g_rebuild = g_opened = g_touched = g_signed = g_own_quest = g_recolour = g_started_with = 0, g_start_at = 0;
            g_clock_asked = g_had_late = false, g_came_to = -1, g_behind = 0;
            memset(g_spawn_at, 0, sizeof g_spawn_at), memset(g_again, 0, sizeof g_again);
        }
        was = false;
        return;
    }
    was = true;
    for (uint32_t i = 0; i < 4; i++)  // (an empty slot: the next player in it says so itself)
        if (i != own() && !member(i)) forget(i);
    static uint32_t knew;  // (logged only while that player is in the hub or the quest)
    for (uint32_t i = 0; i < 4; i++) {
        bool ok = can(i, NULL);
        if (i == own() || !member(i) || ok == (knew >> i & 1)) continue;
        knew ^= 1u << i;
        LOG("[latejoin] slot %u %s\n", i, ok ? "can join late and let others in" : "can't join late (any more)");
    }
    uint64_t now = plat_now_ns();
    let_in(c, now);
    keep_records(c);
    clock_answer(c);
    say_hello(now);
    say_quest(now);
    say_end(now);
    hear_quest(c, now);
}

void latejoin_init(void) {
    g_msg = hle_alloc(4 * 48), g_hud_block = hle_alloc(128);
    for (int i = 0; i < 2; i++) g_ribbon[i] = hle_alloc(64);
    static const struct { uint32_t fn; HostFn to; const char *name; } hooks[] = {
        {FN_EVENT, event, "latejoin:event"},       {FN_SETUP, setup, "latejoin:setup"},
        {FN_PRESENT, present, "latejoin:present"}, {FN_LEADER, leader, "latejoin:leader"},
        {FN_START_MSG, start_message, "latejoin:start"}, {FN_SEND, send, "latejoin:send"},
        {FN_LOADED, loaded, "latejoin:loaded"},    {FN_EM_ACTION, em_action, "latejoin:em_action"},
        {FN_HUD, hud, "latejoin:hud"},             {FN_BOARD, board, "latejoin:board"},
        {FN_LIST, list, "latejoin:list"},          {FN_CLOCK, clock_message, "latejoin:clock"},
        {FN_END, quest_end, "latejoin:end"},       {FN_DEPARTED, departed, "latejoin:departed"},
        {FN_GAME_TEXT, game_text, "latejoin:text"},
    };
    for (size_t i = 0; i < sizeof hooks / sizeof *hooks; i++) fnhook_set(hooks[i].fn, hle_register(hooks[i].name, hooks[i].to));
}
