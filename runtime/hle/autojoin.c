// Joining an invited hub by itself: a hub found by its session code (ldn_join_code: Join by code, a friend's invite
// or hub, Discord's Join) is joined at once, from wherever the player is in a town, with no menu opened. In a quest,
// at the title screen and the like, it waits until the player is back in a town (as long as the invite lasts,
// 10 minutes). Should it fail, the hub is still first in Join Hub's list, as before.
//
// How the game joins (main v1.4.0; found by the Steam Integration mod's author, checked against the Join Hub menu):
// - sNetwork (*0x1a843f0) runs a queue of connection requests every frame, whether its menus are open or not, and
//   the multiplayer menus only queue requests and wait for them. 0x431460(net, kind, tag, params) queues one; a new
//   one cancels an older one with the same tag (8 slots of 0x88 at +0x650: +4 kind, +8 tag, +0xc state).
//   0x4317e8(net, tag, &result) reads it the way the menus do (0 not done, 1 done, 2 failed, 3 no such request;
//   it also marks the slot as read). Our tags are our own (TAG_BASE + kind), so the menus' requests are never
//   cancelled by ours, nor ours by theirs.
// - Kinds: 1 leave the network (the hunter stays where they are), 0 start local play (nn::ldn's Initialize), 3 search
//   (Scan; no params: every hub), 4 join row params[0] of the search's results (0x40 bytes of params, the rest 0).
// - The results: 0xda84f0(net), 0x21c bytes a row. Row +0x50: the hub's info as the menu keeps it (0x120 bytes);
//   +0x5c (its +0xc) the host's hub settings, whose first word is the hub's place (0 the Hub, 1 the Hunters' Pub).
// - After the join, as the menu's states after it (0x3d3f20, 0x3d416c, 0x3d7ca4): 0x42c684(net, info + 0xc, 1) keeps
//   the joined hub's settings, and the options' (*0x1a97f78) +0x366c bits 2-3 are cleared; once 0x427bb0(net) is 1
//   (the session is up), 0x42c624(net, 1) marks us in a hub, *0x1a5a5d8 goes from 3 to 1, and
//   0x5f83a0(sGameControl, 0x427ae4(net)) sets the hub's area. Then the town's area object (*0x1a979f0) is asked to
//   move: +0x2f0 the hub's place (it holds where the player last was: without it, a Pub hub's joiners land in the
//   Hub, and then in a broken area), +0x398 the request (1 the Hub, 0x11 the Pub), which the town's update acts on.
// - A Pub hub needs the Pub unlocked (0x757ac4(7)), as the menu checks (0x3d643c); its message is the game's text
//   0x75bc7c(*0x1a99220, 0x27, 0x161).
// The game's searches give only the invited hub while this runs (ldn_scan_invite_only), so row 0 is always it, and
// nothing is joined when it is gone. The player is "in a town" while the town's walking update (mode 1, 0x8bd0fc)
// runs: a host layer there notes the time.
//   MHGU_LOG_AUTOJOIN=1   log each step
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../config.h"
#include "../hle.h"
#include "../overlay.h"
#include "../settings_locale.h"
#include "../net/net.h"

#define UI_TEXT(s) s  // (translated as the settings menu's: settings_locale.h, tests/test_settings_locale.py)

#define G_SNETWORK      0x1a843f0u  // sNetwork *: the multiplayer menus' requests
#define G_GAMECONTROL   0x1a8ca48u  // sGameControl *: +0x4c the town's type (0 Hub, 1-6 villages, 7 Pub, 0xff a quest)
#define G_AREA          0x1a979f0u  // the town's area object *
#define G_OPTIONS       0x1a97f78u  // the options object *
#define G_NET_MODE      0x1a5a5d8u  // (u32: 3 -> 1 when the hub's session is up, as the menu does)
#define G_TEXT          0x1a99220u  // the game's text object *
#define FN_REQUEST      0x431460u   // (net, kind, tag, params)
#define FN_RESULT       0x4317e8u   // (net, tag, &result)
#define FN_RESULTS      0xda84f0u   // (net) -> the search's results
#define FN_HUB_INFO     0x42c684u   // (net, hub settings, 1)
#define FN_SESSION_UP   0x427bb0u   // (net) -> 1 once the session is up
#define FN_IN_HUB       0x42c624u   // (net, 1)
#define FN_HUB_AREA_ID  0x427ae4u   // (net) -> the hub's area id
#define FN_SET_HUB_AREA 0x5f83a0u   // (sGameControl, area id)
#define FN_UNLOCKED     0x757ac4u   // (7) -> the Pub is unlocked
#define FN_GAME_TEXT    0x75bc7cu   // (text object, file, id) -> char *
#define FN_TOWN_WALK    0x8bd0fcu   // town area update, mode 1
#define NET_JOIN_ROW    0x1624du    // u8: the menu sets it to 0xff as it queues a join
#define OPT_FLAGS       0x366cu
#define AREA_PLACE      0x2f0u
#define AREA_REQUEST    0x398u
#define GC_TOWN         0x4cu
#define ROW_SIZE        0x21cu
#define ROW_INFO        0x50u
#define INFO_SIZE       0x120u
#define INFO_SETTINGS   0xcu
#define TOWN_HUB        0
#define TOWN_PUB        7
#define TOWN_NONE       0xffu
#define TAG_BASE        0x4a00u
enum { K_INIT = 0, K_LEAVE = 1, K_SEARCH = 3, K_JOIN = 4 };
enum { R_PENDING = 0, R_DONE = 1, R_FAILED = 2, R_GONE = 3 };

#define SEC 1000000000ull
#define TOWN_RECENT_NS  (SEC / 4)  // the town's walking update ran this recently: in a town
#define LEAVE_PAUSE_NS  (SEC * 3 / 2)  // (local play started right after leaving failed)
#define SEARCH_PAUSE_NS (SEC * 2 / 5)
#define SEARCHES        8
#define JOINS           3
#define INIT_NS         (10 * SEC)
#define SEARCH_NS       (10 * SEC)
#define JOIN_NS         (40 * SEC)
#define SESSION_NS      (15 * SEC)
#define ARRIVE_NS       (30 * SEC)

enum { S_IDLE, S_WAIT_TOWN, S_LEAVE, S_PAUSE, S_INIT, S_SEARCH, S_JOIN, S_SESSION, S_MOVE, S_ARRIVE };
static const char *const g_step_names[] = {"idle", "waiting for a town", "leaving the network", "pause",
                                           "starting local play", "searching", "joining", "waiting for the session",
                                           "moving to the hub", "arriving"};
static struct {
    int step, next;  // next: the step after S_PAUSE
    uint32_t gen;    // the invite (ldn_invite_take)
    uint64_t since, until;  // the step's start; S_PAUSE's end
    int searches, joins;
    bool asked;      // this step's request is queued
    uint32_t place;  // the hub's place: 0 the Hub, 1 the Pub
} J;
static uint32_t g_params, g_result, g_info;  // guest memory: the join's params, a request's result, the hub's info
static uint64_t g_town_ns;  // the last time the town's walking update ran (game thread)
static bool g_log;

static uint32_t call4(struct Cpu *c, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    uint32_t saved[16];
    memcpy(saved, c->r, sizeof saved);
    c->r[0] = a0, c->r[1] = a1, c->r[2] = a2, c->r[3] = a3;
    guest_call(c, fn);
    uint32_t r = c->r[0];
    memcpy(c->r, saved, sizeof saved);
    return r;
}

static void town_walk(struct Cpu *c) {
    g_town_ns = plat_now_ns();
    fnhook_call_next(c, FN_TOWN_WALK);
}

static bool in_town(void) {
    uint32_t gc = LD32(G_GAMECONTROL);
    return gc && LD8(gc + GC_TOWN) != TOWN_NONE && plat_now_ns() - g_town_ns < TOWN_RECENT_NS;
}

static void go(int step) {
    if (g_log) LOG("[autojoin] %s\n", g_step_names[step]);
    J.step = step, J.since = plat_now_ns(), J.asked = false;
}

static void pause_then(uint64_t ns, int step) {
    J.next = step, J.until = plat_now_ns() + ns;
    go(S_PAUSE);
}

static void ask(struct Cpu *c, uint32_t net, int kind, uint32_t params) {
    call4(c, FN_REQUEST, net, (uint32_t)kind, TAG_BASE + (uint32_t)kind, params);
    J.asked = true;
}

// The request's result: R_PENDING until it is done
static uint32_t result(struct Cpu *c, uint32_t net, int kind) {
    ST32(g_result, R_PENDING);
    call4(c, FN_RESULT, net, TAG_BASE + (uint32_t)kind, g_result, 0);
    return LD32(g_result);
}

// The game's text without its tags (<COL ...>, <ICON ...>)
static void game_text(struct Cpu *c, uint32_t file, uint32_t id, char *out, size_t size) {
    uint32_t obj = LD32(G_TEXT), s = obj ? call4(c, FN_GAME_TEXT, obj, file, id, 0) : 0;
    size_t n = 0;
    bool tag = false;
    for (const char *p = s ? (const char *)G2H(s) : ""; *p && n + 1 < size; p++) {
        if (*p == '<') tag = true;
        else if (*p == '>') tag = false;
        else if (!tag) out[n++] = *p;
    }
    out[n] = 0;
}

static void stop(const char *why, bool tell) {
    LOG("[autojoin] %s (%s)\n", why, g_step_names[J.step]);
    ldn_scan_invite_only(false);
    if (tell) {
        int lang = config_language();
        overlay_notice(settings_text(lang, UI_TEXT("Could not join the hub.")),
                       settings_text(lang, UI_TEXT("Search for hubs in Join Hub: it is first in the list.")));
    }
    J.step = S_IDLE;
}

static bool timed_out(uint64_t ns) { return plat_now_ns() - J.since > ns; }

void autojoin_tick(struct Cpu *c) {
    if (J.step == S_IDLE || J.step == S_WAIT_TOWN) {  // (a newer invite replaces one waiting for a town)
        uint32_t gen = ldn_invite_take();
        if (gen) {
            int lang = config_language();
            bool town = in_town();
            overlay_notice(settings_text(lang, UI_TEXT("Hub found")),
                           settings_text(lang, town ? UI_TEXT("Joining it now.")
                                                    : UI_TEXT("You'll join it once you're back in a town.")));
            LOG("[autojoin] invited hub found: joining it%s\n", town ? "" : " once back in a town");
            J.gen = gen, J.searches = J.joins = 0;
            go(S_WAIT_TOWN);
        }
    }
    if (J.step == S_IDLE) return;
    uint32_t net = LD32(G_SNETWORK);
    if (!net) return;
    if (J.step <= S_SEARCH && !ldn_invite_current(J.gen)) {  // (gone, too old, or another code asked for)
        stop("the invite ran out or was replaced", false);
        return;
    }
    uint64_t now = plat_now_ns();
    switch (J.step) {
    case S_WAIT_TOWN:
        if (in_town()) go(ldn_net_up() ? S_LEAVE : S_INIT);  // (hosting a hub or in one: leave it first)
        break;
    case S_LEAVE:
        if (!J.asked) ask(c, net, K_LEAVE, 0);
        if (result(c, net, K_LEAVE) != R_PENDING || timed_out(INIT_NS)) pause_then(LEAVE_PAUSE_NS, S_INIT);
        break;
    case S_PAUSE:
        if (now >= J.until) go(J.next);
        break;
    case S_INIT: {
        if (!J.asked) {
            ask(c, net, K_INIT, 0);
            break;
        }
        uint32_t r = result(c, net, K_INIT);
        if (r == R_DONE) {
            ldn_scan_invite_only(true);
            go(S_SEARCH);
        } else if (r != R_PENDING) {
            stop("local play did not start", true);
        } else if (timed_out(INIT_NS)) {
            stop("local play took too long to start", true);
        }
        break;
    }
    case S_SEARCH: {
        if (!J.asked) {
            ask(c, net, K_SEARCH, 0);
            J.searches++;
            break;
        }
        uint32_t r = result(c, net, K_SEARCH);
        if (r == R_PENDING) {
            if (timed_out(SEARCH_NS)) stop("the search took too long", true);
            break;
        }
        int rows = ldn_scan_rows();
        if (g_log) LOG("[autojoin] search %d: result %u, %d row(s)\n", J.searches, r, rows);
        if (r != R_DONE || rows < 1) {
            if (J.searches < SEARCHES) pause_then(SEARCH_PAUSE_NS, S_SEARCH);
            else stop("the hub was not found", true);
            break;
        }
        uint32_t row = call4(c, FN_RESULTS, net, 0, 0, 0);  // (row 0: the invited hub, the only one)
        if (!row) {
            stop("no search results", true);
            break;
        }
        memcpy(G2H(g_info), G2H(row + ROW_INFO), INFO_SIZE);
        J.place = LD32(g_info + INFO_SETTINGS);
        if (g_log) LOG("[autojoin] the hub's place: %u (row +0x90: %u)\n", J.place, LD8(row + 0x90));
        if (J.place == 1 && !call4(c, FN_UNLOCKED, 7, 0, 0, 0)) {  // a Pub hub, and this save has no Pub yet
            char text[512];
            game_text(c, 0x27, 0x161, text, sizeof text);
            LOG("[autojoin] the hub is in the Hunters' Pub, which this save hasn't unlocked\n");
            ldn_scan_invite_only(false);
            J.step = S_IDLE;
            overlay_notice(settings_text(config_language(), UI_TEXT("Could not join the hub.")), text);
            break;
        }
        go(S_JOIN);
        break;
    }
    case S_JOIN: {
        if (!J.asked) {
            memset(G2H(g_params), 0, 0x40);
            ST32(g_params, 0);  // (row 0)
            ask(c, net, K_JOIN, g_params);
            ST8(net + NET_JOIN_ROW, 0xff);
            J.joins++;
            break;
        }
        uint32_t r = result(c, net, K_JOIN);
        if (r == R_DONE) {
            call4(c, FN_HUB_INFO, net, g_info + INFO_SETTINGS, 1, 0);
            uint32_t opt = LD32(G_OPTIONS);
            if (opt) ST32(opt + OPT_FLAGS, LD32(opt + OPT_FLAGS) & ~0xcu);
            ldn_scan_invite_only(false);
            go(S_SESSION);
        } else if (r != R_PENDING) {  // (the network wasn't ready: search again, then join again)
            if (J.joins < JOINS) {
                J.searches = SEARCHES - 2;  // (two more searches at most)
                pause_then(SEARCH_PAUSE_NS, S_SEARCH);
            } else {
                stop("the join failed", true);
            }
        } else if (timed_out(JOIN_NS)) {
            stop("the join took too long", true);
        }
        break;
    }
    case S_SESSION:
        if (call4(c, FN_SESSION_UP, net, 0, 0, 0) == 1) {
            call4(c, FN_IN_HUB, net, 1, 0, 0);
            if (LD32(G_NET_MODE) == 3) ST32(G_NET_MODE, 1);
            uint32_t gc = LD32(G_GAMECONTROL), id = call4(c, FN_HUB_AREA_ID, net, 0, 0, 0);
            if (gc) call4(c, FN_SET_HUB_AREA, gc, id, 0, 0);
            go(S_MOVE);
        } else if (timed_out(SESSION_NS)) {
            stop("the session did not start", true);
        }
        break;
    case S_MOVE: {
        uint32_t area = LD32(G_AREA);
        if (!area || !in_town()) {
            if (timed_out(ARRIVE_NS)) stop("not in a town to leave from", false);
            break;
        }
        ST32(area + AREA_PLACE, J.place);
        ST32(area + AREA_REQUEST, J.place == 1 ? 0x11u : 1u);
        LOG("[autojoin] joined: on the way to the %s\n", J.place == 1 ? "Hunters' Pub" : "Hub");
        go(S_ARRIVE);
        break;
    }
    case S_ARRIVE: {  // (only to log it: the town's update moves the hunter)
        uint32_t gc = LD32(G_GAMECONTROL), town = gc ? LD8(gc + GC_TOWN) : TOWN_NONE;
        bool left = now - J.since > SEC;  // (the old town's update has stopped by then)
        if (left && in_town() && town == (J.place == 1 ? TOWN_PUB : TOWN_HUB)) {
            LOG("[autojoin] arrived in the hub (%.1f s)\n", (now - J.since) / 1e9);
            J.step = S_IDLE;
        } else if (timed_out(ARRIVE_NS)) {
            LOG("[autojoin] not seen arriving in the hub (town type %u)\n", town);
            J.step = S_IDLE;
        }
        break;
    }
    }
}

void autojoin_init(void) {
    const char *e = getenv("MHGU_LOG_AUTOJOIN");
    g_log = e && *e && *e != '0';
    g_params = hle_alloc(0x40);
    g_result = hle_alloc(4);
    g_info = hle_alloc(INFO_SIZE);
    fnhook_set_outer(FN_TOWN_WALK, hle_register("autojoin:town_walk", town_walk));
}
