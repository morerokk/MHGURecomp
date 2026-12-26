// Village quests at the Hub's and the Hunters' Pub's quest counter (ini [Village Quests] VillageQuestsInHub), so they
// can be played together: L / R in the counter's rank menu or star menu switches between the Hub's quests and the
// Village quests.
//
// Quest numbers: group * 10000 + star * 100 + index (group 0 Village, 1 Hub, 2 Arena, 3 Village training, 4 Special
// Permit...). A counter's quests come from sQuestSelector: when an area loads, a job (main 0x5b7cf8) walks every quest
// of quest\quest_group (village\common.arc) through the filter 0x5b8090(list, quest, counter type) and loads the data
// of those it takes; categories (one per star, Training, Urgent...) are filled from that (0x5b85d8, 0x5bb318) and the
// counter UI (uUIQuestCounter) gets them through 0x5bc96c(selector, slot), which maps slots to categories by a table
// per counter type. The counter type is the area type, sGameControl +0x4c: 0 Hub, 1..6 the villages (all Village
// quests are pooled: one category row for all), 7 the G-rank Hunters' Pub. The counter UI also reads it to lay out its
// menus (which ranks, which stars: a village has Low 1-6 and High 7-10 stars, the Hub Low 1-3, High 4-7 and G).
// In Village mode, all of these see a village while the area is the Hub or the Pub: the filter gets the village
// counter type (the list job runs on a worker thread, so the type is passed, not the area changed), and the others
// run with +0x4c reading 1 for their duration (the game thread; the counter UI only in its menus, see
// as_village_menu). Quests are then accepted, posted and departed on as at the Hub's counter; the game loads a Village
// quest anywhere (its data is in its own arc, quest\q<number>).
// The switch: the list job runs again (as at the area's loading; 0.1-0.2 s, the menu waits as it is) and the UI goes
// back to its first state, which lays out the menu anew. Only in the rank menu (UI state 1) and star menu (2): in the
// quest list L / R page through a quest's details.
// Maps: a Village quest's supply box holds one Map (a Hub quest's four). Started from the Hub or the Pub (the test
// hpscale.c uses for its HP), the box gets a Map in its last 3 slots too, the bottom right. The box (sQuest +0x1a54):
// +4 cQuestData, +0xc 40 slots {u16 item, u16 count}, +0xc0 a bit per slot that is in the box now (delayed
// deliveries' slots are filled at the start and their bits set when they arrive). At a quest's start 0x5abc00 clears
// it, 0x5accbc fills it from the quest's rSupplyList (quest\supp\supp_<number>: 40 slots {item, count, group}, the
// group-0 items from slot 0 on, skipping empty ones) and then 0x5ace14 adds the deliveries' items after them (or from
// slot 32 on, for one kind). The maps go in after that, in the last empty slots: they never take a delivery's place.
// Text: a quest's rQuestData points at its name and description in each language, and the list job loads it from the
// loose files. Simplified and Traditional Chinese came with a title update and have no loose text: theirs is only in
// the area's quest bundles (loc\arc\quest\vq for the villages, gq and gq2 for the Hub and the Pub; 0x35339c picks them
// by area type), and without it the game shows English. So in those two languages, while a Hub or Pub counter shows
// Village quests, vq is held loaded as it is in a village (the other languages' text is the same in both places),
// and let go when the hunter leaves (villagehub_tick: never through a quest).
//   MHGU_VQ_TRACE=1   log the filter's verdicts (once per counter type and quest group), and the supply box
//   MHGU_VQ_ANY=1     (test) every Village quest counts as unlocked; MHGU_VQ_ACCEPT=<n>: a Village quest accepted at
//                     the Hub / Pub is quest n instead (the "Advanced:" ones aren't in the menus without the save's
//                     progress); MHGU_LANGUAGE=<n>: the game's language from the next area load (8 Simplified Chinese)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../config.h"
#include "../hle.h"
#include "../mods.h"
#include "input.h"

// main v1.4.0, runtime addresses
#define FN_QUEST_FILTER   0x5b8090u   // (list, quest number, counter type) -> listed?
#define FN_CATEGORY_BUILD 0x5b85d8u   // sQuestSelector: categories from the list
#define FN_CATEGORY_FILL  0x5bb318u   // sQuestSelector: category contents
#define FN_CATEGORY_GET   0x5bc96cu   // (selector, slot) -> category
#define FN_UI_ROWS        0x983074u   // uUIQuestCounter: the star rows of a rank
#define FN_UI_UPDATE      0x981e34u   // uUIQuestCounter vtable slot 9
#define FN_UI_DRAW        0x981bb0u   // uUIQuestCounter vtable slot 18
#define FN_LIST_LOAD      0x5b7fd8u   // sQuestSelector: start the list job
#define FN_LIST_DONE      0x5b8070u   // sQuestSelector: the list job has finished
#define FN_CATEGORIES     0x5ba8fcu   // sQuestSelector: build the categories anew (at a stage's start)
#define FN_UNLOCK_SCRIPT  0x5b2174u   // (-, quest number) -> its unlock script's answer for this save
#define FN_QUEST_LOOKUP   0x5ba50cu   // (selector, quest number) -> its rQuestData (DLC, loaded, or in the list)
#define FN_QUEST_UNLOCKED 0x74af8cu   // (quest number, 0xff, 0) -> unlocked in this save (the counters' check)
#define G_RESOURCES       0x2326a64u  // the resource manager * (vtable +0x30: getResource(dti, path, mode))
#define DTI_QUESTDATA     0x1a8ab98u  // rQuestData
#define DTI_ARCHIVE       0x2324df0u  // rArchive
#define FN_RES_RELEASE    0xa87660u   // (resource): drops a reference
#define RES_FLAGS         0x50u       // resource: bit 0 loaded
#define QD_COUNT          0x64u       // rQuestData: its quests' number, +0x6c the quests (+0x8 quest number)
#define QD_QUESTS         0x6cu
#define GC_LANGUAGE       0xa5u       // sGameControl: the game's language (from the save)
#define LANG_CHT          7
#define LANG_CHS          8
#define SEL_LIST          0x24u       // sQuestSelector: rQuestData *[LIST_MAX], +0x28 their number
#define SEL_COUNT         0x28u
#define LIST_MAX          0x360u
#define G_GAMECONTROL     0x1a8ca48u  // sGameControl *: +0x4c area type
#define G_SELECTOR        0x1a8ae38u  // sQuestSelector *
#define GC_AREA_TYPE      0x4cu
#define UI_STATE          0x3cu       // uUIQuestCounter: 1 rank menu, 2 star menu, 5 quest list
#define UI_TARGET         0x2438u     // uUIQuestCounter: the Target panel is open
#define UI_GUIDE          0x243cu     // uUIQuestCounter: the button guide preset it set last (0x982e70)
#define UI_RANK_MENU      1
#define UI_STAR_MENU      2
#define AREA_HUB          0
#define AREA_VILLAGE      1           // (any village: they share the Village quest categories)
#define AREA_PUB          7
#define FN_SUPPLY_DELIVER 0x5ace14u   // (supply box): the delayed deliveries' items, after the box's own (0x5accbc)
#define BOX_QUEST         0x4u        // supply box: cQuestData * (+0x8 quest number)
#define BOX_SLOTS         0xcu        // supply box: 40 x {u16 item, u16 count}
#define BOX_IN            0xc0u       // supply box: a bit per slot in the box now
#define BOX_COUNT         40u
#define ITEM_MAP          0x6b3u      // Map (the supply item)
#define HUB_MAPS          3u          // added: 4 with the quest's own

static bool g_village;  // the counter shows Village quests
static int g_trace;

static bool hub_area(uint8_t a) { return a == AREA_HUB || a == AREA_PUB; }

// The setting is on, or was turned off while the counter shows Village quests: those stay whole until ui_update
// switches back, so a quest list or accept screen that is open isn't changed underneath it.
static bool village_active(void) { return g_village || config_live_village_in_hub(); }

static uint32_t area_addr(void) {
    uint32_t gc = LD32(G_GAMECONTROL);
    return gc ? gc + GC_AREA_TYPE : 0;
}

// Runs the original with the area type reading Village, in Village mode while the area is the Hub or the Pub.
static void as_village(Cpu *c, uint32_t fn) {
    uint32_t a = area_addr();
    uint8_t was = a ? LD8(a) : 0xff;
    bool flip = g_village && hub_area(was);
    if (flip) ST8(a, AREA_VILLAGE);
    fnhook_call_original(c, fn);
    if (flip) ST8(a, was);
}

// Calls a guest function from inside a hook (the hooked call's registers are kept).
static uint32_t call4(Cpu *c, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    uint32_t saved[16];
    memcpy(saved, c->r, sizeof saved);
    c->r[0] = a0, c->r[1] = a1, c->r[2] = a2, c->r[3] = a3;
    guest_call(c, fn);
    uint32_t r = c->r[0];
    memcpy(c->r, saved, sizeof saved);
    return r;
}
static uint32_t call1(Cpu *c, uint32_t fn, uint32_t a0) { return call4(c, fn, a0, 0, 0, 0); }

// Village quests (and village training / Prowler ones) this save hasn't unlocked. A village's counter lists all
// Village quests of its star ranges and only hides the locked ones in its menus (FN_QUEST_UNLOCKED); joining a posted
// quest from the Quest Board asks the list alone. A village is never online, so the game has no check for joining a
// locked Village quest - in the Hub and Pub they are kept out of the list (and out of the on-demand load below), and
// the board refuses them as it refuses a quest one doesn't meet the requirements for.
static bool locked_village_quest(Cpu *c, uint32_t q) {
    uint32_t group = q / 10000 % 100;
    if (q > 999999 || (group != 0 && group != 3 && group != 10)) return false;
    return !(call4(c, FN_QUEST_UNLOCKED, q, 0xff, 0, 0) & 0xff);
}

static _Thread_local bool g_in_filter;  // on the list job's thread: see category_get
static uint32_t g_list_also;  // (debug) MHGU_VQ_LIST, see villagehub_init
static void quest_filter(Cpu *c) {
    uint32_t q = c->r[1], type = c->r[2];
    if (g_list_also && q == g_list_also) { RET(1); return; }
    if (!village_active()) { fnhook_call_original(c, FN_QUEST_FILTER); return; }
    if (g_village && hub_area((uint8_t)type)) c->r[2] = AREA_VILLAGE;
    fnhook_call_original(c, FN_QUEST_FILTER);
    g_in_filter = true;
    if ((c->r[0] & 1) && hub_area((uint8_t)type) && locked_village_quest(c, q)) c->r[0] = 0;
    g_in_filter = false;
    if (g_trace) {
        static uint8_t seen[8][10][2];
        uint32_t ok = c->r[0] & 1, group = q / 10000 % 10;
        if (type < 8 && !seen[type][group][ok]) {
            seen[type][group][ok] = 1;
            LOG("[vqhub] filter: counter type %u%s, quest %07u (group %u): %s\n", type,
                g_village && hub_area((uint8_t)type) ? " as a village" : "", q, group, ok ? "listed" : "no");
        }
    }
}

// While the categories are built, quest_lookup loads nothing (see there); MHGU_VQ_TRACE counts what it left out.
static int g_in_categories;
static uint32_t g_skipped;
static void category_build(Cpu *c) {
    if (!g_in_categories) g_skipped = 0;
    g_in_categories++;
    as_village(c, FN_CATEGORY_BUILD);
    if (!--g_in_categories && g_trace && g_skipped)
        LOG("[vqhub] categories built: %u quest(s) asked for that the list lacks, not loaded\n", g_skipped);
}
static void category_fill(Cpu *c) { as_village(c, FN_CATEGORY_FILL); }
// (Definitive Edition asks from the list job's thread too: not changing the area type there, the game is running)
static void category_get(Cpu *c) {
    if (g_in_filter) fnhook_call_original(c, FN_CATEGORY_GET);
    else as_village(c, FN_CATEGORY_GET);
}
static void ui_rows(Cpu *c) { as_village(c, FN_UI_ROWS); }

// The counter UI sees a village only while it lays out and shows the rank and star menus (states 0-2). In the quest
// list and while accepting (state 5) it stays the Hub's / Pub's, which posts the quest to the hub like any other.
static void as_village_menu(Cpu *c, uint32_t fn) {
    if (LD8(c->r[0] + UI_STATE) <= UI_STAR_MENU) as_village(c, fn);
    else fnhook_call_original(c, fn);
}
static void ui_draw(Cpu *c) { as_village_menu(c, FN_UI_DRAW); }

// A quest someone else posted in the hub may be from the other list (a Village quest while this counter shows the
// Hub's, or the other way round): joining looks its data up in the list (0x5ba50c(selector, quest number)) and says
// "You do not meet the requirements" when it isn't there. So a quest missing from the list is loaded as the list job
// loads each (the resource loc\quest\questData\questData_<number>) and added to the list, which has room for 864.
// Only a quest the list it belongs to would hold for this save: the game's own filter, with the Hub's / Pub's counter
// type or a village's (see listed_for_save). Missing for any other reason, it stays missing, as without the setting.
// And never while the categories are built (0x5b85d8, departures included): that walks every quest number of
// quest_group and looks each up (0x5b9430), so at each departure everything the list lacked was loaded and appended
// until the list was full. Issue #452's log: 230 G-rank quests (never in the Hub's list, whatever the save) loaded
// at the first departure from the Hub; a Pub run here filled its list to 864 with 50 Village quests.
static uint32_t g_path;  // (guest memory for the resource path)

static bool village_group(uint32_t q) {
    uint32_t group = q / 10000 % 100;
    return group == 0 || group == 3 || group == 10 || group == 13;
}

// Would the list q belongs to hold it in this save: the Village list for a Village quest (the filter with a village's
// counter type, then not locked, as quest_filter does at the Hub), otherwise the list of this area's own counter type
// (Hub or Pub). The filter only compares the quest's number with the save's star ranges (the list argument goes
// unread), so it can be asked at any time; called as the original, past quest_filter's Village switch.
static bool listed_for_save(Cpu *c, uint32_t sel, uint32_t q, uint8_t area) {
    bool village = village_group(q);
    uint32_t saved[16];
    memcpy(saved, c->r, sizeof saved);
    c->r[0] = sel, c->r[1] = q, c->r[2] = village ? AREA_VILLAGE : area;
    fnhook_call_original(c, FN_QUEST_FILTER);
    bool ok = c->r[0] & 1;
    memcpy(c->r, saved, sizeof saved);
    return ok && !(village && locked_village_quest(c, q));
}

// Holds the Village quest bundle while it is wanted, in the languages whose text is only there (see the top).
static uint32_t g_vq_arc;
static void village_text(Cpu *c, bool want) {
    uint32_t gc = LD32(G_GAMECONTROL), mgr = LD32(G_RESOURCES);
    uint8_t lang = gc ? LD8(gc + GC_LANGUAGE) : 0;
    want = want && (lang == LANG_CHT || lang == LANG_CHS);
    if (want && !g_vq_arc && mgr) {
        uint64_t t0 = plat_now_ns();
        snprintf((char *)G2H(g_path), 64, "loc\\arc\\quest\\vq");
        g_vq_arc = call4(c, LD32(LD32(mgr) + 0x30), mgr, DTI_ARCHIVE, g_path, 2);  // (getResource: starts the load)
        // it must be in before the list job asks for the quests, or those would come from the loose files again
        while (g_vq_arc && !(LD32(g_vq_arc + RES_FLAGS) & 1) && plat_now_ns() - t0 < 5000000000ull)
            plat_sleep_until_ns(plat_now_ns() + 1000000);
        LOG("[vqhub] Village quest text bundle: %s (%.0f ms)\n",
            !g_vq_arc ? "not found" : LD32(g_vq_arc + RES_FLAGS) & 1 ? "loaded" : "still loading",
            (plat_now_ns() - t0) / 1e6);
    } else if (!want && g_vq_arc) {
        call1(c, FN_RES_RELEASE, g_vq_arc);
        g_vq_arc = 0;
    }
}

// Every list job starts here, at a switch and when an area loads (the counter may still be on the Village list). A
// Village list made while an area loads comes out nearly empty (8 quests instead of 402, probably the unlock check
// not being ready), so it is made again the first time the counter's menu is up (ui_update).
static bool g_reloading, g_list_stale;
static void list_load(Cpu *c) {
    // (debug) MHGU_LANGUAGE=<n>: the game's language from this area load on (sGameControl +0xa5: 1 English, 7
    // Traditional Chinese, 8 Simplified Chinese); travel to another area for it to load its text. Saved with the game.
    const char *lang = ENV("MHGU_LANGUAGE");
    uint32_t gc = LD32(G_GAMECONTROL);
    if (lang && *lang && gc && LD8(gc + GC_LANGUAGE) != (uint8_t)atoi(lang)) {
        LOG("[vqhub] MHGU_LANGUAGE: language %u -> %d\n", LD8(gc + GC_LANGUAGE), atoi(lang));
        ST8(gc + GC_LANGUAGE, (uint8_t)atoi(lang));
    }
    uint32_t a = area_addr();
    bool village = g_village && a && hub_area(LD8(a));
    village_text(c, village);
    if (!g_reloading) g_list_stale = village;
    fnhook_call_original(c, FN_LIST_LOAD);
}

// The bundle is let go as soon as the area type leaves the Hub / Pub (0xff from the start of a departure, before the
// quest's files load), not at the next town's list job: a quest must load without vq, as from a village (the game
// drops a village's bundles before its quests too). Held through a quest started from the Hub or the Pub, it broke
// the hunt: Palicos drawn white and see-through at the start, terrain black later, then a crash freeing an area
// bundle at a zone change (0x352d84 -> pc 0 from 0xd0ba68), only in Chinese (report 2026-11-13, quest 1044; English
// fine). (Holding it through a quest started from a village didn't show it: why only the Hub's quests is not known.)
static void switch_prompt(Cpu *c, bool want);
static uint64_t g_prompt_ns;
static bool g_prompt_on;
void villagehub_tick(Cpu *c) {
    if (g_prompt_on && plat_now_ns() - g_prompt_ns > 200000000ull) switch_prompt(c, false);  // (the counter closed)
    if (!g_vq_arc) return;
    uint32_t a = area_addr();
    if (a && hub_area(LD8(a))) return;
    village_text(c, false);
    LOG("[vqhub] Village quest text bundle let go: left the Hub / Pub (area type %u)\n", a ? LD8(a) : 0xffu);
}

static bool g_in_list_order;  // the categories are built from the list
static void quest_lookup(Cpu *c) {
    uint32_t sel = c->r[0], q = c->r[1], args[2] = {c->r[0], c->r[1]};
    // (the game looks through the list from its start for each quest of it: from the last one found on, it's the next)
    static uint32_t at;
    uint32_t listed = LD32(sel + SEL_LIST), count = g_in_list_order ? LD32(sel + SEL_COUNT) : 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t k = (at + i) % count, r = LD32(listed + 4 * k);
        if (!(LD8(r + RES_FLAGS) & 1) || !LD32(r + QD_COUNT) || LD32(LD32(r + QD_QUESTS) + 8) != q) continue;
        at = k;
        RET(r);
        return;
    }
    fnhook_call_original(c, FN_QUEST_LOOKUP);
    uint32_t a = area_addr();
    if (!c->r[0] && g_in_categories) g_skipped++;
    if (c->r[0] || g_in_categories || !village_active() || !sel || !q || q > 9999999 || !a || !hub_area(LD8(a))) return;
    static uint32_t failed[16];  // (asked every frame for what the board shows: don't load what isn't there again)
    for (int i = 0; i < 16; i++) if (failed[i] == q) return;
    if (!listed_for_save(c, sel, q, LD8(a))) {  // (asked again each frame while the board shows it: logged once)
        static uint32_t said[16];
        static int next_said;
        for (int i = 0; i < 16; i++) if (said[i] == q) return;
        said[next_said++ % 16] = q;
        LOG("[vqhub] quest %07u asked for: %s, not loaded\n", q,
            village_group(q) ? "a Village quest this save hasn't unlocked" : "not in this save's quest list");
        return;
    }
    // (while the list job still runs, it may list the quest yet, and an entry added now
    // races its own: with Definitive Edition's ~520 Village quests on a cold start, a 9-star quest the counter asked
    // for went in 84 times, as the job went on writing the list. Asked again every frame: added once it's done.)
    if (!call1(c, FN_LIST_DONE, sel)) return;
    uint32_t list = LD32(sel + SEL_LIST), n = LD32(sel + SEL_COUNT), mgr = LD32(G_RESOURCES);
    if (!list || n >= LIST_MAX || !mgr) return;
    if (village_group(q)) village_text(c, true);  // (posted from the Village list)
    snprintf((char *)G2H(g_path), 64, "loc\\quest\\questData\\questData_%07u", q);
    uint32_t res = call4(c, LD32(LD32(mgr) + 0x30), mgr, DTI_QUESTDATA, g_path, 2);  // (getResource, loading now)
    if (!res) {
        static int next;
        failed[next++ % 16] = q;
        return;
    }
    // (asked twice in one frame, the second lookup can come before the first load is done and not see that entry:
    // the same resource again, so its extra reference is dropped instead of a second entry going in)
    for (uint32_t i = 0; i < n; i++)
        if (LD32(list + 4 * i) == res) {
            call1(c, FN_RES_RELEASE, res);
            return;
        }
    ST32(list + 4 * n, res);
    ST32(sel + SEL_COUNT, n + 1);
    LOG("[vqhub] quest %07u added to the counter's list (posted in the hub)\n", q);
    c->r[0] = args[0], c->r[1] = args[1];
    fnhook_call_original(c, FN_QUEST_LOOKUP);
}

// Lets the counter's list go, as the game does when an area is left (0x5b651c). The list job frees only the array: the
// quests in it stayed loaded until the game was closed, 8 files each (its data and its text in 7 languages). After a few
// switches with Definitive Edition's quests they filled the game's table of loaded files (15360): a file that finds no
// place there loads but is never found, so hunters had no body and areas no map (#573).
static void release_list(Cpu *c, uint32_t sel) {
    uint32_t list = LD32(sel + SEL_LIST), n = LD32(sel + SEL_COUNT);
    ST32(sel + SEL_COUNT, 0);
    for (uint32_t i = 0; i < n; i++) call1(c, FN_RES_RELEASE, LD32(list + 4 * i));
}

// The counter's rank menu asks for up to 240 quests whether they are unlocked, a script each: 45 ms for the Hub's. The
// answers are kept from the counter's opening on (nothing is unlocked while it is open), for its menus alone.
static _Thread_local bool g_in_menu;  // (the list job asks too, on its thread)
static uint32_t g_unlock[2048], g_unlocks;  // quest number << 1 | unlocked
static void unlock_script(Cpu *c) {
    uint32_t q = c->r[1];
    for (uint32_t i = 0; g_in_menu && i < g_unlocks; i++)
        if (g_unlock[i] >> 1 == q) { RET(g_unlock[i] & 1); return; }
    fnhook_call_original(c, FN_UNLOCK_SCRIPT);
    if (g_in_menu && g_unlocks < 2048) g_unlock[g_unlocks++] = q << 1 | (c->r[0] & 1);
}

// The quests take 50 ms to 1 s to load, on the job's own thread: the game goes on, and ui_update holds the counter's
// menu as it is until they are in, for up to 5 s. A quest whose file fails to load never counts as loaded, so its job
// never ends: the menu then goes on with what is there (g_list_late), and L / R wait for the job, as starting it again
// waits for the old one to end, for ever. A job that is only slow gets the menu made again when it is done.
#define LIST_WAIT_NS 5000000000ull
static bool g_list_pending, g_list_late;
static uint64_t g_list_ns;
static void reload_list(Cpu *c, uint32_t sel) {
    g_list_ns = plat_now_ns();
    g_reloading = true;
    if (call1(c, FN_LIST_DONE, sel)) release_list(c, sel);  // (a job still running is using it)
    if (g_list_stale) {
        // Definitive Edition unlocks a quest of its own when its star's category has an unlocked one of the game's. The
        // area load's short list has few of those, so its categories kept 66 quests out: empty ones lock nothing.
        call1(c, FN_CATEGORIES, sel);
        g_unlocks = 0;
        g_list_stale = false;
    }
    call1(c, FN_LIST_LOAD, sel);
    g_reloading = false;
    g_list_pending = true;
}

// The prompt for the switch: "(R) Village Quests" / "(R) Hub Quests" in the bottom right button guide while the
// counter's rank or star menu is up (the R icon shows the key with the keyboard and mouse, prompts.c). The guide
// (cUIOUnderKeyAssign, 0x85e758) shows a preset of the game's prompts (0x8439ec(guide, preset, flags, redraw); the
// counter's menus set theirs, 0xc4 Back / Confirm / Target, through 0x85e794, which also empties the extras) and up
// to 4 extra prompts {buttonName icon index, label text *} (+0x228; 0x85e8cc(icon, label) adds one and redraws,
// as the game adds "Help"). The label is a string of our own; the counter's menus empty the extras when they change,
// and it is added again the next frame. Taken out when the menus are left (ui_update) or the counter is closed
// (villagehub_tick: no update for a moment).
#define FN_GUIDE_GET     0x85e758u  // () -> the bottom right button guide (cUIOUnderKeyAssign) or 0
#define FN_GUIDE_ADD     0x85e8ccu  // (icon, label): an extra prompt, then redraw
#define FN_GUIDE_SHOW    0x8439ecu  // (guide, preset, flags, 1): redraw
#define GUIDE_PRESET     0x4cu
#define GUIDE_FLAGS      0x50u
#define GUIDE_EXTRA      0x228u     // 4 x {u32 icon (-1 empty), u32 label}
#define ICON_PAD_R       5u         // buttonName: <ICON PAD_R>
static uint32_t g_label[2];         // guest strings: [0] "Village Quests", [1] "Hub Quests"
// (g_prompt_on: our extra prompt is in the guide; g_prompt_ns: when the counter's menu last wanted it)

// want: show the prompt for the switch as it is now (Village quests next when the counter shows the Hub's).
static void switch_prompt(Cpu *c, bool want) {
    if (!want && !g_prompt_on) return;
    uint32_t kg = call1(c, FN_GUIDE_GET, 0);
    g_prompt_on = false;
    if (!kg) return;
    uint32_t label = want ? g_label[g_village] : 0;
    bool have = false, gone = false, room = false;
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t e = kg + GUIDE_EXTRA + 8 * i, l = LD32(e + 4);
        if (LD32(e) == 0xffffffffu) { room = true; continue; }
        if (l != g_label[0] && l != g_label[1]) continue;
        if (l == label) { have = true; continue; }
        ST32(e, 0xffffffffu), ST32(e + 4, 0);  // (the other label, or not wanted)
        gone = room = true;
    }
    if (label && !have && room) call4(c, FN_GUIDE_ADD, ICON_PAD_R, label, 0, 0), have = true;
    else if (gone) call4(c, FN_GUIDE_SHOW, kg, LD32(kg + GUIDE_PRESET), LD32(kg + GUIDE_FLAGS), 1);
    g_prompt_on = have;
}

static void ui_update(Cpu *c) {
    static uint64_t held;
    uint64_t b;
    int32_t sticks[4];
    input_get(&b, sticks);
    uint64_t pressed = b & ~held;
    held = b;
    uint32_t ui = c->r[0], a = area_addr();
    uint8_t st = LD8(ui + UI_STATE);
    bool on = config_live_village_in_hub();
    // (not under the Target panel: state 0 waits for it to close, and only the menu's own states close it)
    if (a && hub_area(LD8(a)) && (st == UI_RANK_MENU || st == UI_STAR_MENU) && !LD8(ui + UI_TARGET)) {
        bool swap = on ? (pressed & ((1ull << BTN_L) | (1ull << BTN_R))) != 0 : g_village;  // (off: back to the Hub's quests)
        uint32_t sel = LD32(G_SELECTOR);
        if (g_list_late && call1(c, FN_LIST_DONE, sel)) g_list_late = false, g_list_pending = true;
        if (!g_list_pending && !g_list_late && (swap || g_list_stale)) {
            if (swap) g_village = !g_village;
            reload_list(c, sel);
        }
        if (g_list_pending) {
            g_prompt_ns = plat_now_ns();
            bool done = call1(c, FN_LIST_DONE, sel);
            if (!done && plat_now_ns() - g_list_ns < LIST_WAIT_NS) return;
            g_list_pending = false;
            g_list_late = !done;
            // the categories (quest numbers per star...) are built anew too, as when a stage starts, for the new mode
            g_in_list_order = true;
            call1(c, FN_CATEGORIES, sel);
            g_in_list_order = false;
            ST8(ui + UI_STATE, 0);  // (lays the menu out again)
            // state 0's own guide preset: a preset change skips the state's step, so the menu was gone for a frame
            ST32(ui + UI_GUIDE, 2);
            LOG("[vqhub] quest counter: %s quests, %u listed (loaded in %.0f ms)%s\n", g_village ? "Village" : "Hub",
                LD32(sel + SEL_COUNT), (plat_now_ns() - g_list_ns) / 1e6, done ? "" : ", still loading");
        }
    }
    if (st == 0) g_unlocks = 0;  // (the counter opens)
    g_in_menu = true;
    as_village_menu(c, FN_UI_UPDATE);
    g_in_menu = false;
    st = LD8(ui + UI_STATE);
    bool want = on && a && hub_area(LD8(a)) && (st == UI_RANK_MENU || st == UI_STAR_MENU);
    if (want) g_prompt_ns = plat_now_ns();
    if (st != 0) switch_prompt(c, want);  // (state 0 lays the menu out again: the prompt stays through a switch)
}

// The hooks are set whatever the setting: each follows [Village Quests] VillageQuestsInHub as it is now (a Save in the
// settings menu turns it on or off; when off, the counter goes back to the Hub's quests at its rank or star menu).
// A Village quest started from the Hub or the Pub: a Map for each hunter, as in a Hub quest (see the top).
static void supply_deliver(Cpu *c) {
    uint32_t box = c->r[0];
    fnhook_call_original(c, FN_SUPPLY_DELIVER);
    uint32_t qd = box ? LD32(box + BOX_QUEST) : 0, q = qd ? LD32(qd + 8) : 0;
    bool maps = q && village_active() && hpscale_village_from_hub(q);
    uint32_t added = 0;
    for (uint32_t i = BOX_COUNT; maps && i-- > 0 && added < HUB_MAPS;) {
        uint32_t slot = box + BOX_SLOTS + 4 * i, in = box + BOX_IN + 4 * (i / 32);
        if (LD16(slot)) continue;
        ST16(slot, ITEM_MAP);
        ST16(slot + 2, 1);
        ST32(in, LD32(in) | 1u << (i % 32));
        added++;
    }
    if (added) LOG("[vqhub] Village quest %07u from the Hub: %u Map(s) added to the supply box\n", q, added);
    if (g_trace && box) {
        char s[BOX_COUNT * 16] = "", *p = s;
        for (uint32_t i = 0; i < BOX_COUNT; i++) {
            uint32_t slot = box + BOX_SLOTS + 4 * i, in = LD32(box + BOX_IN + 4 * (i / 32)) >> (i % 32) & 1;
            if (LD16(slot))
                p += snprintf(p, (size_t)(s + sizeof s - p), " %u:%x x%u%s", i, LD16(slot), LD16(slot + 2), in ? "" : "(later)");
        }
        LOG("[vqhub] quest %07u supply box:%s\n", q, s);
    }
}

// Quest demos in a session. A quest's monster demo (event table 0x17a06fc, type 1 entries: event ev\NNN, area, quest)
// plays when a hunter first enters its area (lookup 0x34cad8, from the area's update). When it ends, the game releases
// the spawn slots that wait for it (0x5a3ecc(sQuest, 1): condition type 4 with parameter 0 -> status 1, spawned by the
// spawn manager on its next update). In a session the lookup answers "no demo" at once (sNetwork +0x63e), so nothing
// is released: Hub quests are made without such slots, but Village quests have them. "A Forest Fracas" (329): the
// Mizutsune demo (event049, area 5) releases the Bulldrome, the quest's target, so the quest couldn't be finished.
// For a Village quest in a session, every game in it releases those slots once any hunter is in a demo's area (the
// players' zones are synced), so the monster appears for all of them at about the same time, as after the demo.
#define FN_SPAWN_UPDATE   0x5a08e8u   // sQuest: the spawn manager's update (every game, every frame in a quest)
#define FN_SPAWN_RELEASE  0x5a3eccu   // (sQuest, 1): type 4 slots with parameter 0 -> ready (what a demo's end calls)
#define G_SNETWORK        0x1a843f0u  // sNetwork *: +0x63e in a session
#define NET_IN_SESSION    0x63eu
#define G_SPLAYER         0x1a85b58u  // sPlayer *: +0x1c the 4 player slots
#define PL_ZONE           0x1054u     // player: its area (u8, 0 the camp)
#define SQ_STATE          0x50u       // sQuest: u8 2 = in the hunt
#define SQ_QUEST          0xe0u       // sQuest: the quest's number
#define SQ_SLOT_COND      0x1514u     // sQuest: 5 spawn slots of 12 bytes: u8 condition type, u8 status (0 waiting), ...
#define SQ_SLOT_PARAM     0x151cu     //   ... u32 the condition's parameter
#define EVENT_TABLE       0x17a06fcu  // 0x6b x 12 bytes: u8 type, u8 event, u8 stage, u8 area, u32, u32 quest
#define EVENT_COUNT       0x6bu

static bool g_demo_released;
static bool g_demo_test;  // (debug) MHGU_VQ_DEMO_TEST=1: also alone and for any quest (to test the release solo)

static bool slots_wait_for_demo(uint32_t sq) {
    for (uint32_t i = 0; i < 5; i++) {
        uint32_t s = sq + SQ_SLOT_COND + 12 * i;
        if (LD8(s) == 4 && LD8(s + 1) == 0 && LD32(sq + SQ_SLOT_PARAM + 12 * i) == 0) return true;
    }
    return false;
}

static void spawn_update(Cpu *c) {
    uint32_t sq = c->r[0], net = LD32(G_SNETWORK);
    if (sq && LD8(sq + SQ_STATE) != 2) {
        g_demo_released = false;  // (between quests)
    } else if (sq && !g_demo_released &&
               (g_demo_test || (net && LD8(net + NET_IN_SESSION) && hpscale_village_from_hub(LD32(sq + SQ_QUEST)))) &&
               slots_wait_for_demo(sq)) {
        uint32_t q = LD32(sq + SQ_QUEST), spl = LD32(G_SPLAYER);
        for (uint32_t e = EVENT_TABLE; e < EVENT_TABLE + 12 * EVENT_COUNT && !g_demo_released; e += 12) {
            if (LD8(e) != 1 || LD32(e + 8) != q) continue;
            for (uint32_t k = 0; k < 4 && spl; k++) {
                uint32_t p = LD32(spl + 0x1c + 4 * k);
                if (!p || LD8(p + PL_ZONE) != LD8(e + 3)) continue;
                call4(c, FN_SPAWN_RELEASE, sq, 1, 0, 0);
                g_demo_released = true;
                LOG("[vqhub] Village quest %07u in a session: no demo online (event%03u, area %u); hunter %u is there, "
                    "releasing the monsters it would have\n", q, LD8(e + 1), LD8(e + 3), k);
                break;
            }
        }
    }
    fnhook_call_original(c, FN_SPAWN_UPDATE);
}

// (debug) MHGU_VQ_ANY=1: every Village quest (and village training / Prowler quest) counts as unlocked, at every
// counter and in the Hub's / Pub's Village list, to test quests a save hasn't reached. The save isn't changed.
static void quest_unlocked(Cpu *c) {
    uint32_t q = c->r[0], group = q / 10000 % 100;
    fnhook_call_original(c, FN_QUEST_UNLOCKED);
    if (q <= 999999 && (group == 0 || group == 3 || group == 10)) c->r[0] = (c->r[0] & ~0xffu) | 1;
}
// (debug) MHGU_VQ_ACCEPT=<quest number>: accepting any Village quest at the Hub's / Pub's counter accepts that quest
// instead (one the menus don't show: the "Advanced:" ones have conditions of their own). The counter's accept
// 0x984e94(ui, quest number, mode) writes the number to sQuestSelector +0xd68; the quest's data is loaded on demand
// (quest_lookup) like a posted one. Use with MHGU_VQ_ANY=1 if the save hasn't unlocked it.
#define FN_COUNTER_ACCEPT 0x984e94u
static uint32_t g_accept_as;
static void counter_accept(Cpu *c) {
    uint32_t q = c->r[1], a = area_addr();
    if (q && q <= 9999 && a && hub_area(LD8(a))) {
        LOG("[vqhub] MHGU_VQ_ACCEPT: quest %07u accepted as %07u\n", q, g_accept_as);
        c->r[1] = g_accept_as;
    }
    fnhook_call_original(c, FN_COUNTER_ACCEPT);
}

void villagehub_init(void) {
    const char *acc = getenv("MHGU_VQ_ACCEPT");
    if (acc && (g_accept_as = (uint32_t)strtoul(acc, NULL, 10)) != 0) {
        fnhook_set(FN_COUNTER_ACCEPT, hle_register("villagehub:counter_accept", counter_accept));
        LOG("[vqhub] MHGU_VQ_ACCEPT: a Village quest accepted at the Hub / Pub is quest %07u\n", g_accept_as);
    }
    if (getenv("MHGU_VQ_ANY")) {
        fnhook_set(FN_QUEST_UNLOCKED, hle_register("villagehub:quest_unlocked", quest_unlocked));
        LOG("[vqhub] MHGU_VQ_ANY: every Village quest counts as unlocked\n");
    }
    // (debug) MHGU_VQ_LIST=<quest number>: that quest is in every counter's list (its data loaded), whatever the save
    // has reached, so MHGU_QUICKHUNT can depart on it (e.g. a G-rank Pub quest from the offline Hub).
    const char *lst = getenv("MHGU_VQ_LIST");
    if (lst && *lst) g_list_also = (uint32_t)strtoul(lst, NULL, 10);
    g_trace = getenv("MHGU_VQ_TRACE") != NULL;
    g_demo_test = getenv("MHGU_VQ_DEMO_TEST") != NULL;
    g_path = hle_alloc(64);
    static const char *labels[2] = {"Village Quests", "Hub Quests"};
    for (int i = 0; i < 2; i++) g_label[i] = hle_alloc(32), snprintf((char *)G2H(g_label[i]), 32, "%s", labels[i]);
    fnhook_set(FN_SPAWN_UPDATE, hle_register("villagehub:spawn_update", spawn_update));
    fnhook_set(FN_SUPPLY_DELIVER, hle_register("villagehub:supply_deliver", supply_deliver));
    fnhook_set(FN_QUEST_FILTER, hle_register("villagehub:quest_filter", quest_filter));
    fnhook_set(FN_QUEST_LOOKUP, hle_register("villagehub:quest_lookup", quest_lookup));
    fnhook_set(FN_LIST_LOAD, hle_register("villagehub:list_load", list_load));
    fnhook_set(FN_CATEGORY_BUILD, hle_register("villagehub:category_build", category_build));
    fnhook_set(FN_CATEGORY_FILL, hle_register("villagehub:category_fill", category_fill));
    fnhook_set(FN_CATEGORY_GET, hle_register("villagehub:category_get", category_get));
    fnhook_set(FN_UI_ROWS, hle_register("villagehub:ui_rows", ui_rows));
    fnhook_set(FN_UI_UPDATE, hle_register("villagehub:ui_update", ui_update));
    fnhook_set(FN_UNLOCK_SCRIPT, hle_register("villagehub:unlock_script", unlock_script));
    fnhook_set(FN_UI_DRAW, hle_register("villagehub:ui_draw", ui_draw));
}
