// [Multiplayer] AutokickCheaters as a row of the game's own Create Hub window: page 1's last row, under Passcode (also in
// the Hub's Hub Settings, the same window). It is the settings menu's setting itself: A on the row turns it on or off and
// saves mhgurecomp.ini at once, and the row shows the setting as it is. Nothing about the hub changes.
//
// The window (main v1.4.0): its update 0x7e2bc8 (+0x18 on) runs a function by its state +0x50 (0 page 1, which +0x5a
// makes Hub Settings; 1 page 2; 4 / 5 the searches). Its layout is eng\GUI\04_lobby\common\mtgP_set.gui
// (village/common_<lang>.arc, the same in every language), MT GUI version 0x22715. Page 1's nine rows are instances of
// the layout's heading / button sub-layouts, 36 units apart: Nul_setting2's Anm_heading21..24 (rows 0-3) and
// Nul_setting1's Anm_heading11, 11_2 (the HD release's HR (Max)), 12, 13, 14 (rows 4-8), each with a value beside it.
// The game knows them by instance index (0x747564 sets a text). Below the window (Anm_window, window_main: its height is
// SclY in units of 20) is the Create Hub button: Anm_HD_window_M31, Anm_button_M31 and its highlight Anm_cursor_M31.
//
// The layout: rGUI's fixup (0xd7f988, its vtable's +0x48) gets the file as read and turns its offsets into pointers;
// before it runs, a copy with the row goes in its place (rGUI's own alloc / free: vtable +0x50 / +0x54). The header's
// words 0xa4..0x118 and 0x120 are section offsets, and in the sections everything is an index or an offset from a
// section's start, so entries added at a section's end only move the later sections:
// - two instances ([0xbc], 36 bytes: id, -, next, first child, params, name, class hash, first param, extra; count
//   [0x44] and [0x8c]; [0x18] the next id): copies of Anm_heading14 (Passcode's label) and Anm_button_S14 (a value),
//   each after its source among Nul_setting1's children;
// - their params ([0xb4], 20 bytes: type byte +4, name +12, value +16; count [0x38]), PosY row 8's + 36 (a new value at
//   the end of the value pool [0x110]);
// - their root sequence entries ([0xb8], 24 bytes, +8 the instance's id; count [0x3c]): copies of their sources'. An
//   instance without one is never placed (its world matrix stays 0) nor drawn.
// The game's code never names them: the row shows only what this file sets.
//
// The row: the window's cursor (a grid cursor at screen +0x170 + state * 0x24: row +0x15, rows +0x17, total +0x1c) has
// 10 cells, the nine rows and the Create Hub button (9). For each of its updates (0x7530b8 from 0x7e2e74) it has 11,
// the new row 9 and the button 10, then the game's 10 again: on our row the game's cell is Passcode's (8) and g.on says
// it is ours. So Up / Down, the wrap and the mouse (runtime/hle/menuptr.c, inside that update; its geometry for the
// call has 11 rows) step through the row the game's way, with its sound. While it is selected the highlight goes to row 9
// (0x77033c from 0x7e3054), the help line is ours (0x85e5bc from 0x7e30fc: CommonMsg 14, "%s"), and A is ours: taken
// out of the pad's menu words as sFestaPad::update makes them (the menu's controller reads A before the window's
// update), so Passcode's editor doesn't open. On page 1 the window is a row taller, the button a row lower (the instance
// objects' PosY / SclY, marked for a new matrix as the game's setters do) and the line under Passcode, the hidden last
// line of the window's line sub-layout (Pol_line09), is shown; otherwise all is put back and the row hidden (page 2 and
// the search window share these instances).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../config.h"
#include "../hle.h"
#include "../settings_locale.h"

#define UI_TEXT(s) s  // (translated as the settings menu's: settings_locale.h, tests/test_settings_locale.py)

#define FN_GUI_FIXUP    0xd7f988u  // rGUI: the file as read at +0x64 -> its offsets made pointers
#define FN_SCREEN_UPD   0x7e2bc8u  // the window's update (vtable): +0x18 on, then by state (page 1 0x7e2ccc, page 2 0x7e3334...)
#define FN_GRID         0x7530b8u  // (grid cursor, pad bits)
#define RET_GRID        0x7e2e74u  // ... the window's call (return address)
#define FN_ROW_CURSOR   0x77033cu  // (screen, cursor instance, its step instance, cell)
#define RET_ROW_CURSOR  0x7e3054u
#define FN_HELP         0x85e5bcu  // (flags, group, file, message, [sp] 0, [sp+4] 1: [sp+8] its %s argument)
#define RET_HELP        0x7e30fcu
#define FN_GUI_TEXT     0x747564u  // (gui, instance, child, utf-8 text)
#define FN_GUI_VISIBLE  0x7455c4u  // (gui, instance, visible)
#define FN_GUI_CHILD_VISIBLE 0x745630u  // (gui, instance, child object, visible)
#define FN_SOUND        0x6eeb78u  // (sound manager, id): 1 confirm, 4 the cursor
#define G_SOUND         0x1a38be0u
#define FN_PAD_UPDATE   0x5ddf1cu  // sFestaPad::update (sPad)
#define PAD_HELD        0x6bf4u
#define PAD_PRESSED     0x6bfcu
#define PAD_REPEAT      0x6c34u
#define G_GAMECONTROL   0x1a8ca48u
#define GC_LANGUAGE     0xa5u      // the game's language (1 English, 7 / 8 Traditional / Simplified Chinese)
#define B_A             0x2000u

// the screen
#define SC_ON       0x18u   // (its update runs)
#define SC_GUI      0x24u
#define SC_EDITING  0x32cu  // (a row's value being changed)
#define SC_STATE    0x50u
#define SC_CURSOR   0x170u
#define CUR_ROW     0x15u
#define CUR_ROWS    0x17u
#define CUR_TOTAL   0x1cu
#define GAME_CELLS  10
#define OUR_CELL    9

#define GUI_MAGIC   0x00495547u
#define GUI_VERSION 0x22715u
#define ROW_STEP    36.0f

static struct {
    bool ready;            // a layout got the row (the indices below are its)
    uint32_t head, btn;    // the new instances
    uint32_t win, moved[3];
    uint32_t line;         // Anm_line, its hidden last line (Pol_line09) the one between Passcode and our row
    int line_child;
    float win_sy, moved_y[3];
    uint32_t screen, gui;  // the window the state below is for, and its GUI
    bool on;               // its selection is on our row
    bool grown;            // its window is the taller one now
    int shown_val, shown_lang;
    uint32_t label, value, help;  // guest strings
    bool press;            // A pressed on our row, for its next update
    uint64_t seen_ns;      // the window's update last ran
} g;

static uint32_t rd32(const uint8_t *d, uint32_t o) { uint32_t v; memcpy(&v, d + o, 4); return v; }
static void wr32(uint8_t *d, uint32_t o, uint32_t v) { memcpy(d + o, &v, 4); }
static float rdf(const uint8_t *d, uint32_t o) { float v; memcpy(&v, d + o, 4); return v; }

// ---- the layout
typedef struct {
    uint8_t *d;
    uint32_t n, cap;
} Buf;

static bool insert(Buf *b, uint32_t at, const void *blob, uint32_t len) {
    if (len % 16 || at > b->n || b->n + len > b->cap) return false;
    memmove(b->d + at + len, b->d + at, b->n - at);
    memcpy(b->d + at, blob, len);
    b->n += len;
    for (uint32_t o = 0xa4; o <= 0x120; o += 4) {
        if (o == 0x11c) continue;  // (an index)
        uint32_t v = rd32(b->d, o);
        if (v && v >= at) wr32(b->d, o, v + len);
    }
    wr32(b->d, 0x8, b->n);
    return true;
}

static const char *name_at(const Buf *b, uint32_t off) {
    uint32_t s = rd32(b->d, 0x104);
    if (s >= b->n || off >= b->n - s) return NULL;
    const char *p = (const char *)b->d + s + off;
    return memchr(p, 0, b->n - s - off) ? p : NULL;
}

static uint32_t inst_at(const Buf *b, uint32_t i) { return rd32(b->d, 0xbc) + 36 * i; }

static int find_inst(const Buf *b, const char *name) {
    int hit = -1;
    for (uint32_t i = 0; i < rd32(b->d, 0x44); i++) {
        const char *s = name_at(b, rd32(b->d, inst_at(b, i) + 20));
        if (s && !strcmp(s, name)) {
            if (hit >= 0) return -1;
            hit = (int)i;
        }
    }
    return hit;
}

// The entry of an instance's param by its name (file offset), 0: none
static uint32_t find_param(const Buf *b, uint32_t inst, const char *pname) {
    uint32_t e = inst_at(b, inst), first = rd32(b->d, e + 28), count = rd32(b->d, e + 16);
    for (uint32_t p = first; p < first + count && p < rd32(b->d, 0x38); p++) {
        uint32_t at = rd32(b->d, 0xb4) + 20 * p;
        const char *s = name_at(b, rd32(b->d, at + 12));
        if (s && !strcmp(s, pname)) return b->d[at + 4] == 2 ? at : 0;  // (2: a float, an offset into the pool)
    }
    return 0;
}

static bool float_of(const Buf *b, uint32_t param, float *out) {
    uint32_t at = rd32(b->d, 0x110) + rd32(b->d, param + 16);
    if (!param || at + 4 > rd32(b->d, 0x114)) return false;
    *out = rdf(b->d, at);
    return true;
}

static bool sane(const Buf *b) {
    if (b->n < 0x130 || rd32(b->d, 0) != GUI_MAGIC || rd32(b->d, 4) != GUI_VERSION || rd32(b->d, 8) != b->n) return false;
    for (uint32_t o = 0xa4; o <= 0x120; o += 4)
        if (o != 0x11c && rd32(b->d, o) > b->n) return false;
    uint32_t ninst = rd32(b->d, 0x44), nparam = rd32(b->d, 0x38);
    return ninst && ninst < 4096 && rd32(b->d, 0x8c) == ninst && nparam < 200000 &&
           rd32(b->d, 0xbc) + 36 * ninst <= rd32(b->d, 0xc0) && rd32(b->d, 0xb4) + 20 * nparam <= rd32(b->d, 0xb8) &&
           rd32(b->d, 0x110) <= rd32(b->d, 0x114);
}

// The Create Hub layout with our row; false: not that layout (or one this doesn't know)
static bool add_row(Buf *b) {
    if (!sane(b)) return false;
    int set1 = find_inst(b, "Nul_setting1"), head = find_inst(b, "Anm_heading14"), btn = find_inst(b, "Anm_button_S14");
    int win = find_inst(b, "Anm_window"), mv[3] = {find_inst(b, "Anm_HD_window_M31"), find_inst(b, "Anm_button_M31"),
                                                    find_inst(b, "Anm_cursor_M31")};
    if (set1 < 0 || head < 0 || btn < 0 || win < 0 || mv[0] < 0 || mv[1] < 0 || mv[2] < 0) return false;
    if (find_inst(b, "Null_HD_make") < 0) return false;
    uint32_t py_head = find_param(b, head, "PosY"), py_btn = find_param(b, btn, "PosY");
    float y_head, y_btn, win_sy, my[3];
    if (!float_of(b, py_head, &y_head) || !float_of(b, py_btn, &y_btn)) return false;
    if (!float_of(b, find_param(b, win, "SclY"), &win_sy)) return false;
    for (int k = 0; k < 3; k++)
        if (!float_of(b, find_param(b, mv[k], "PosY"), &my[k])) return false;

    // the window's lines: the last one of Anm_line's sub-layout is hidden, where the line under Passcode goes
    int line = find_inst(b, "Anm_line"), line_child = -1;
    for (uint32_t a = 0; line >= 0 && a < rd32(b->d, 0x28) && line_child < 0; a++) {
        uint32_t e = rd32(b->d, 0xa4) + 24 * a, first = rd32(b->d, e + 12), cnt = rd32(b->d, e + 4) & 0xffff;
        const char *s = name_at(b, rd32(b->d, e + 16));
        if (!s || strcmp(s, "line")) continue;
        for (uint32_t o = first; o < first + cnt && o < rd32(b->d, 0x30); o++) {
            const char *on = name_at(b, rd32(b->d, rd32(b->d, 0xac) + 36 * o + 16));
            if (on && !strcmp(on, "Pol_line09")) line_child = (int)(o - first);
        }
    }

    // the new row's PosY at the end of the value pool
    float y = y_head + ROW_STEP;
    uint8_t vblob[16] = {0};
    memcpy(vblob, &y, 4);
    uint32_t yoff = rd32(b->d, 0x114) - rd32(b->d, 0x110);
    if (!insert(b, rd32(b->d, 0x114), vblob, sizeof vblob)) return false;

    // the params: copies of the sources', PosY the new value
    uint32_t nparam = rd32(b->d, 0x38), first[2], total = 0;
    uint8_t pblob[2 * 64 * 20 + 16];
    const int src[2] = {head, btn};
    for (int k = 0; k < 2; k++) {
        uint32_t e = inst_at(b, (uint32_t)src[k]), p0 = rd32(b->d, e + 28), cnt = rd32(b->d, e + 16);
        if (cnt > 64) return false;
        first[k] = nparam + total / 20;
        for (uint32_t p = p0; p < p0 + cnt; p++) {
            uint32_t at = rd32(b->d, 0xb4) + 20 * p;
            memcpy(pblob + total, b->d + at, 20);
            const char *s = name_at(b, rd32(b->d, at + 12));
            if (s && !strcmp(s, "PosY")) wr32(pblob, total + 16, yoff);
            total += 20;
        }
    }
    uint32_t padded = (total + 15) & ~15u;
    memset(pblob + total, 0, padded - total);
    if (!insert(b, rd32(b->d, 0xb4) + 20 * nparam, pblob, padded)) return false;
    wr32(b->d, 0x38, nparam + total / 20);

    // their root sequence entries ([0xb8], 24 bytes: +8 the instance's id; count [0x3c]): copies of the sources'
    uint32_t nkeys = rd32(b->d, 0x3c), nid0 = rd32(b->d, 0x18);
    uint8_t kblob[48];
    for (int k = 0; k < 2; k++) {
        uint32_t id = rd32(b->d, inst_at(b, (uint32_t)src[k])), e = 0;
        for (uint32_t j = 0; j < nkeys && !e; j++)
            if (rd32(b->d, rd32(b->d, 0xb8) + 24 * j + 8) == id) e = rd32(b->d, 0xb8) + 24 * j;
        if (!e) return false;
        memcpy(kblob + 24 * k, b->d + e, 24);
        wr32(kblob, 24 * k + 8, nid0 + (uint32_t)k);
    }
    if (rd32(b->d, 0xb8) + 24 * nkeys > rd32(b->d, 0xbc) || !insert(b, rd32(b->d, 0xb8) + 24 * nkeys, kblob, sizeof kblob))
        return false;
    wr32(b->d, 0x3c, nkeys + 2);

    // the instances, each after its source among Nul_setting1's children
    uint32_t ninst = rd32(b->d, 0x44), nid = rd32(b->d, 0x18);
    uint8_t iblob[80] = {0};
    for (int k = 0; k < 2; k++) {
        memcpy(iblob + 36 * k, b->d + inst_at(b, (uint32_t)src[k]), 36);
        wr32(iblob, 36 * k + 0, nid + (uint32_t)k);
        wr32(iblob, 36 * k + 12, 0xffffffffu);  // (no children of its own)
        wr32(iblob, 36 * k + 28, first[k]);
    }
    if (!insert(b, inst_at(b, ninst), iblob, sizeof iblob)) return false;
    wr32(b->d, 0x44, ninst + 2);
    wr32(b->d, 0x8c, ninst + 2);
    wr32(b->d, 0x18, nid + 2);
    for (int k = 0; k < 2; k++) wr32(b->d, inst_at(b, (uint32_t)src[k]) + 8, ninst + (uint32_t)k);

    g.head = ninst, g.btn = ninst + 1, g.win = (uint32_t)win, g.win_sy = win_sy;
    g.line = (uint32_t)line, g.line_child = line >= 0 ? line_child : -1;
    for (int k = 0; k < 3; k++) g.moved[k] = (uint32_t)mv[k], g.moved_y[k] = my[k];
    return true;
}

static uint32_t call4(Cpu *c, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    uint32_t saved[16];
    memcpy(saved, c->r, sizeof saved);
    c->r[0] = a0, c->r[1] = a1, c->r[2] = a2, c->r[3] = a3;
    guest_call(c, fn);
    uint32_t v = c->r[0];
    memcpy(c->r, saved, sizeof saved);
    return v;
}

static void gui_fixup(Cpu *c) {
    uint32_t res = c->r[0], buf = LD32(res + 0x64);
    uint32_t size = buf ? LD32(buf + 8) : 0;
    // (cheap first: the magic, then the size, then the instance this is about)
    if (buf && LD32(buf) == GUI_MAGIC && LD32(buf + 4) == GUI_VERSION && size > 0x130 && size < (16u << 20)) {
        Buf b = {malloc(size + 4096), size, size + 4096};
        if (b.d) {
            memcpy(b.d, G2H(buf), size);
            if (find_inst(&b, "Null_HD_make") >= 0 && find_inst(&b, "Nul_setting1") >= 0) {
                if (add_row(&b)) {
                    uint32_t vt = LD32(res);
                    uint32_t nbuf = call4(c, LD32(vt + 0x50), res, b.n, 0, 0);
                    if (nbuf) {
                        memcpy(G2H(nbuf), b.d, b.n);
                        call4(c, LD32(vt + 0x54), res, buf, 0, 0);
                        ST32(res + 0x64, nbuf);
                        g.ready = true;
                        LOG("[hubak] Create Hub layout: Autokick Cheaters row added (instances %u, %u)\n", g.head, g.btn);
                    }
                } else {
                    LOG("[hubak] a Create Hub layout this doesn't know (a mod's?): no Autokick Cheaters row\n");
                }
            }
            free(b.d);
        }
    }
    fnhook_call_next(c, FN_GUI_FIXUP);
}

// ---- the window
static bool ours(uint32_t screen) {
    if (!g.ready || !screen || LD32(screen + SC_STATE) != 0) return false;
    uint32_t gui = LD32(screen + SC_GUI);
    return gui && LD32(gui + 0x298) > g.btn;  // (a window made from the layout with the row)
}

static uint32_t gui_inst(uint32_t gui, uint32_t i) {
    return i < LD32(gui + 0x298) ? LD32(LD32(gui + 0xf8) + 4 * i) : 0;
}

static void set_text(Cpu *c, uint32_t gui, uint32_t inst, uint32_t str) { call4(c, FN_GUI_TEXT, gui, inst, 1, str); }

// The settings menu's language for the row, where the game's font has its letters: Chinese only in the game's Chinese
// (sGameControl +0xa5: 7 Traditional, 8 Simplified), else English (Korean: the Korean patch's English font has it)
int game_text_language(void) {
    int lang = config_language();
    uint32_t gc = LD32(G_GAMECONTROL);
    uint8_t game = gc ? LD8(gc + GC_LANGUAGE) : 1;
    return lang == 2 && game != 7 && game != 8 ? 0 : lang;
}

static void put_str(uint32_t at, const char *s) {
    size_t n = strlen(s);
    if (n > 255) n = 255;
    memcpy(G2H(at), s, n);
    ST8(at + (uint32_t)n, 0);
}

static void play(Cpu *c, uint32_t id) {
    uint32_t got = LD32(G_SOUND), mgr = got ? LD32(got) : 0;
    if (mgr) call4(c, FN_SOUND, mgr, id, 0, 0);
}

static void toggle(void) {
    Config cfg = config_editable();
    cfg.ldn_autokick = !config_live_autokick();
    char error[256];
    if (config_save(&cfg, error, sizeof error))
        LOG("[hubak] Autokick Cheaters %s (the Create Hub window)\n", cfg.ldn_autokick ? "On" : "Off");
    else
        LOG("[hubak] Autokick Cheaters not saved: %s\n", error);
}

// Page 1 with our row: its window a row taller, the Create Hub button a row lower (the instance objects' PosY +0x94 and
// SclY +0xa4, from which the game makes their matrices); put back otherwise (the search window shares Anm_window)
#define INST_POSY 0x94u
#define INST_SCLY 0xa4u
#define INST_FLAGS 0x54u
#define INST_VISIBLE 1u     // (0x745600)
#define INST_DIRTY 0x10000u  // (as the game's own setters, 0xc36858...: the matrix made again)
static bool move_field(uint32_t o, uint32_t field, float from, float to, const char *what) {
    if (!o) return false;
    if (LDF(o + field) != from) {  // (something else has moved it: left alone)
        LOG("[hubak] %s at %g, not %g: left alone\n", what, LDF(o + field), from);
        return false;
    }
    STF(o + field, to);
    ST32(o + INST_FLAGS, LD32(o + INST_FLAGS) | INST_DIRTY);
    return true;
}

static void grow(Cpu *c, uint32_t gui, bool on) {
    if (on == g.grown || !gui) return;
    float step = on ? ROW_STEP : -ROW_STEP, sy0 = on ? g.win_sy : g.win_sy + ROW_STEP / 20.0f;
    move_field(gui_inst(gui, g.win), INST_SCLY, sy0, sy0 + step / 20.0f, "window height");
    for (int k = 0; k < 3; k++) {
        float y0 = on ? g.moved_y[k] : g.moved_y[k] + ROW_STEP;
        move_field(gui_inst(gui, g.moved[k]), INST_POSY, y0, y0 + step, "Create Hub button");
    }
    if (g.line_child >= 0) call4(c, FN_GUI_CHILD_VISIBLE, gui, g.line, (uint32_t)g.line_child, on);  // (under Passcode)
    g.grown = on;
}

static void screen_update(Cpu *c) {
    uint32_t s = c->r[0];
    if (!LD8(s + SC_ON)) {
        fnhook_call_next(c, FN_SCREEN_UPD);
        return;
    }
    uint32_t gui = LD32(s + SC_GUI);
    uint64_t now = plat_now_ns();
    if (s != g.screen || gui != g.gui)  // (another window, or its layout made again)
        g.screen = s, g.gui = gui, g.grown = false, g.shown_val = -1, g.shown_lang = -1, g.on = false;
    if (now - g.seen_ns > 500000000ull) g.on = false;  // (opened again: the game puts its own cursor where it likes)
    bool mine = ours(s);
    if (!mine) g.on = false;
    bool has_row = g.ready && gui && LD32(gui + 0x298) > g.btn;  // (the layout with the row, on any page)
    // A on our row (taken out of the pad's menu words: pad_update): the setting
    if (mine && g.on && g.press) {
        toggle();
        play(c, 1);
    }
    g.press = false;
    g.seen_ns = now;
    fnhook_call_next(c, FN_SCREEN_UPD);
    if (!has_row) return;
    grow(c, gui, mine);
    for (int k = 0; k < 2; k++) {  // (the game shows and hides page 1's rows itself, one by one: not ours)
        uint32_t i = k ? g.btn : g.head, o = gui_inst(gui, i);
        if (o && (LD32(o + INST_FLAGS) & INST_VISIBLE) != (mine ? INST_VISIBLE : 0)) call4(c, FN_GUI_VISIBLE, gui, i, mine, 0);
    }
    if (!mine) return;
    // the row's texts (the label and the value), when they change
    int lang = game_text_language(), val = config_live_autokick() ? 1 : 0;
    if (lang != g.shown_lang || val != g.shown_val) {
        put_str(g.label, settings_text(lang, UI_TEXT("Autokick Cheaters")));
        put_str(g.value, settings_text(lang, val ? UI_TEXT("On") : UI_TEXT("Off")));
        set_text(c, gui, g.head, g.label);
        set_text(c, gui, g.btn, g.value);
        g.shown_lang = lang, g.shown_val = val;
    }
}

// The pad's menu words (sFestaPad::update, once a frame, sPad +0x6bf0: held +4, pressed +0xc, held with repeats +0x44;
// runtime/hle/input_view.c): while our row is selected, A is ours, from its press until it is let go. The menu's own
// controller reads A before the window's update runs, so it must not see this one at all.
static void pad_update(Cpu *c) {
    static bool down, eaten;
    uint32_t pad = c->r[0];
    fnhook_call_next(c, FN_PAD_UPDATE);
    bool a = LD32(pad + PAD_HELD) & B_A;
    bool active = g.on && plat_now_ns() - g.seen_ns < 200000000ull && !LD8(g.screen + SC_EDITING);
    if (a && !down && active) eaten = true, g.press = true;
    if (!a) eaten = false;
    down = a;
    if (eaten)
        for (int k = 0; k < 3; k++) {
            static const uint32_t words[3] = {PAD_HELD, PAD_PRESSED, PAD_REPEAT};
            ST32(pad + words[k], LD32(pad + words[k]) & ~B_A);
        }
}

// The window's cursor: our row is its cell 9 and the button 10 while it moves
static void grid_update(Cpu *c) {
    uint32_t cur = c->r[0], s = cur - SC_CURSOR;
    if ((c->r[14] & ~1u) != RET_GRID || !ours(s) || LD8(cur + CUR_ROWS) != GAME_CELLS || LD16(cur + CUR_TOTAL) != GAME_CELLS ||
        LD8(cur + 0x16) != 1 || LD16(cur + 0x18)) {
        fnhook_call_next(c, FN_GRID);
        return;
    }
    uint8_t row = LD8(cur + CUR_ROW);
    if (g.on && row != OUR_CELL - 1) g.on = false;  // (the game moved its cursor itself: Reset Settings...)
    ST8(cur + CUR_ROWS, GAME_CELLS + 1);
    ST16(cur + CUR_TOTAL, GAME_CELLS + 1);
    ST8(cur + CUR_ROW, g.on ? OUR_CELL : row == OUR_CELL ? OUR_CELL + 1 : row);
    fnhook_call_next(c, FN_GRID);
    uint8_t now = LD8(cur + CUR_ROW);
    g.on = now == OUR_CELL;
    ST8(cur + CUR_ROW, now == OUR_CELL ? OUR_CELL - 1 : now > OUR_CELL ? OUR_CELL : now);
    ST8(cur + CUR_ROWS, GAME_CELLS);
    ST16(cur + CUR_TOTAL, GAME_CELLS);
}

static void row_cursor(Cpu *c) {
    if ((c->r[14] & ~1u) == RET_ROW_CURSOR && g.on && c->r[0] == g.screen && ours(g.screen)) c->r[3] = OUR_CELL;
    fnhook_call_next(c, FN_ROW_CURSOR);
}

static void help_line(Cpu *c) {
    if ((c->r[14] & ~1u) != RET_HELP || !g.on || !ours(g.screen)) {
        fnhook_call_next(c, FN_HELP);
        return;
    }
    put_str(g.help, settings_text(game_text_language(),
                                  UI_TEXT("Kick players who use gameplay mods you don't have.\r\nSame as the Autokick Cheaters setting.")));
    uint32_t sp = c->r[13];
    c->r[13] = sp - 16;
    ST32(sp - 16, 0), ST32(sp - 12, 1), ST32(sp - 8, g.help), ST32(sp - 4, 0);
    c->r[1] = 0, c->r[2] = 1, c->r[3] = 14;  // (CommonMsg 14: "%s")
    fnhook_call_next(c, FN_HELP);
    c->r[13] = sp;
}

void hubak_init(void) {
    g.label = hle_alloc(256), g.value = hle_alloc(256), g.help = hle_alloc(256);
    g.shown_val = g.shown_lang = -1;
    fnhook_set_outer(FN_GUI_FIXUP, hle_register("hubak:gui_fixup", gui_fixup));
    fnhook_set_outer(FN_SCREEN_UPD, hle_register("hubak:screen_update", screen_update));
    fnhook_set_outer(FN_GRID, hle_register("hubak:grid_update", grid_update));
    fnhook_set_outer(FN_ROW_CURSOR, hle_register("hubak:row_cursor", row_cursor));
    fnhook_set_outer(FN_HELP, hle_register("hubak:help_line", help_line));
    fnhook_set_outer(FN_PAD_UPDATE, hle_register("hubak:pad_update", pad_update));
}
