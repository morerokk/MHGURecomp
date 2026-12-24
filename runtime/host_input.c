// Host controls -> the Switch controller the game reads (runtime/hle/input.c).
//
// Keyboard and mouse: the keys and mouse buttons of the settings' [Keybinds] (runtime/config.c; by default WASD left
//   stick, Left Shift held: half tilt, walking; left click = X, right click = A, Space = B, R / middle click = Y, Q = L,
//   E = R, Tab = ZL, T = ZR, Enter = Plus, Backspace = Minus, arrow keys = d-pad, Ctrl = left stick click, Alt = right
//   stick click), mouse movement the camera (in a hunt its angles directly, elsewhere the right stick; click in the
//   window to capture the mouse, Esc releases it), wheel up / down = item bar left / right (ItemLeft / ItemRight: in a
//   hunt, one item per press or notch without holding L, runtime/hle/itembar.c). While the
//   game shows a text entry (names, chat) the keyboard types instead
//   (runtime/textinput.c). / ([Controls] ChatKey) opens a line of chat, Enter sends it, also in a quest (runtime/hle/chat.c).
//   Pause ([Controls] PauseKey) pauses the game offline and resumes it, as Esc and Enter do then (runtime/pause.h).
//   F11 switches windowed <-> full screen, F12 saves a screenshot, Shift+F12 the next 8
//   frames (exact rendered pixels, run\shots\), F10 dumps every render pass of the next 2 frames (debug, slow), F9 toggles how colour clears are done (debug).
// Gamepad (SDL): face buttons by position as on a Switch controller (the bottom one is B), or by their labels
//   (settings FaceButtons, runtime/config.c; MHGU_PAD_POSITIONAL=0|1 overrides).
//   Every controller is open and the one a button was last pressed on is read (a Steam Deck with a controller plugged
//   in has two). SDL calls other devices a gamepad too (a Steam Controller's puck, an analog keyboard's mouse
//   interface): MHGU_PAD=<part of the name> keeps only yours, and the log lists every one it finds.
// Scripted input (tests): MHGU_INPUT="frame:BUTTON:frames,..." holds BUTTON from that presented frame for that many
//   frames. BUTTON: A B X Y L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN LSTICK RSTICK, or STICK_UP/DOWN/LEFT/RIGHT and
//   RSTICK_UP/DOWN/LEFT/RIGHT (full tilt).
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <SDL3/SDL.h>

#include "actions.h"
#include "config.h"
#include "menu_confirm.h"
#include "forge.h"
#include "hle/chat.h"
#include "hle/input.h"
#include "hle/input_view.h"
#include "hle/itembar.h"
#include "hle/menuptr.h"
#include "hle/mousecam.h"
#include "keymap.h"
#ifdef MHGU_DUAL_SCREEN
#include "net/net.h"
#include "nvn/vulkan/bottom_hud.h"
#endif
#include "mods.h"
#include "overlay.h"
#include "pause.h"
#include "settings_panel.h"
#include "rt.h"
#include "textinput.h"

#define B(x) (1ull << (x))

static bool keys[SDL_SCANCODE_COUNT];
// What is held on the keyboard and the mouse as the window got it, also while Forge's menu or the settings menu has the input
// (keys[] and mouse_held are the game's: they stop then): the settings menu's drawing lights these
static bool ui_keys[SDL_SCANCODE_COUNT];
static uint32_t ui_mouse;
static uint64_t ui_wheel_until[2];
static SDL_Gamepad *pad;  // the controller read: of those open, the one a button was last pressed on
#define MAX_PADS 8
static struct { SDL_Gamepad *pad; uint64_t opened_ns; } pads[MAX_PADS];
static int npads;

// [Keybinds] (config.h BIND_*): the Switch button each presses (-1: the left stick's directions, walking; -2: the item
// bar, turned directly)
static const int bind_buttons[BINDS] = {
    [BIND_MOVE_UP] = -1, [BIND_MOVE_DOWN] = -1, [BIND_MOVE_LEFT] = -1, [BIND_MOVE_RIGHT] = -1, [BIND_WALK] = -1,
    [BIND_A] = BTN_A, [BIND_B] = BTN_B, [BIND_X] = BTN_X, [BIND_Y] = BTN_Y, [BIND_L] = BTN_L, [BIND_R] = BTN_R,
    [BIND_ZL] = BTN_ZL, [BIND_ZR] = BTN_ZR, [BIND_PLUS] = BTN_PLUS, [BIND_MINUS] = BTN_MINUS, [BIND_DPAD_UP] = BTN_UP,
    [BIND_DPAD_DOWN] = BTN_DOWN, [BIND_DPAD_LEFT] = BTN_LEFT, [BIND_DPAD_RIGHT] = BTN_RIGHT, [BIND_LSTICK] = BTN_LSTICK,
    [BIND_RSTICK] = BTN_RSTICK, [BIND_ITEM_LEFT] = -2, [BIND_ITEM_RIGHT] = -2,
};
static uint32_t mouse_held;  // the mouse buttons held (bit: SDL_BUTTON_*), while captured
static uint32_t mouse_clicked;  // a menu pointer's clicks for the bindings, held until the next sample (act_update)
// A wheel notch on a keybind other than the item bar's is a short press of it (WHEEL_PRESS_NS: long enough for the
// game to see at 30 updates a second; notches closer together than that are one press)
#define WHEEL_PRESS_NS 70000000ull
static uint64_t wheel_until[2];  // up, down: pressed until then
// A wheel bound to a game action (runtime/actions.h) is one press per notch, a gap between them, so that turning it n
// notches moves a menu n rows: notches wait in a queue and are pressed in turn (act_wheel_step, every update)
#define ACT_WHEEL_MAX 8
static int act_wheel_q[2];
static uint64_t act_wheel_until[2], act_wheel_next[2];
static bool bind_held(int bind, bool wheel) {
    uint64_t now = wheel ? plat_now_ns() : 0;
    for (int k = 0; k < BIND_KEYS; k++) {
        int code = config_live_bind(bind, k);
        if (code > 0 && code < SDL_SCANCODE_COUNT && keys[code]) return true;
        if (code > KEY_MOUSE && code <= KEY_MOUSE + SDL_BUTTON_X2 && (mouse_held >> (code - KEY_MOUSE) & 1)) return true;
        if (wheel && (code == KEY_WHEEL_UP || code == KEY_WHEEL_DOWN) && now < wheel_until[code - KEY_WHEEL_UP])
            return true;
    }
    return false;
}
// The wheel turned n notches (> 0 up): the item bar's keybinds turn it a notch each, others are pressed briefly
static void wheel_turn(int n) {
    int code = n > 0 ? KEY_WHEEL_UP : KEY_WHEEL_DOWN;
    for (int i = 0; i < BINDS; i++)
        for (int k = 0; k < BIND_KEYS; k++) {
            if (config_live_bind(i, k) != code) continue;
            if (i == BIND_ITEM_LEFT || i == BIND_ITEM_RIGHT) itembar_scroll((i == BIND_ITEM_LEFT ? -1 : 1) * abs(n));
            else wheel_until[code - KEY_WHEEL_UP] = plat_now_ns() + WHEEL_PRESS_NS;
            break;
        }
    // an action bound to the wheel (runtime/actions.h) is pressed the same way, unless the item bar has the wheel
    if (act_uses_input(code) && !itembar_active() && act_wheel_q[code - KEY_WHEEL_UP] < ACT_WHEEL_MAX)
        act_wheel_q[code - KEY_WHEEL_UP] += abs(n) < ACT_WHEEL_MAX ? abs(n) : ACT_WHEEL_MAX;
}
static void act_wheel_step(void) {
    uint64_t now = plat_now_ns();
    for (int i = 0; i < 2; i++)
        if (act_wheel_q[i] > 0 && now >= act_wheel_next[i]) {
            act_wheel_q[i]--;
            act_wheel_until[i] = now + WHEEL_PRESS_NS, act_wheel_next[i] = now + 2 * WHEEL_PRESS_NS;
        }
}

// ---- mouse: captured (relative mode) after a click in the window, Esc lets it go. In a hunt its movement turns the
// camera itself, a fixed angle per count (runtime/hle/mousecam.c). Elsewhere it is the right stick: the speed it moves
// at, smoothed over a few milliseconds, as the stick's tilt (full tilt at MOUSE_FULL_SPEED counts a second, times the
// settings' MouseSensitivity). Its buttons press what [Keybinds] says.
#define MOUSE_FULL_SPEED 1500.0f
#define MOUSE_SMOOTH_S 0.025f  // (the averaging time: mice report at 125-8000 Hz, the game reads at its frame rate)
// The camera ignores the right stick below about 39% tilt (any direction: a round dead zone; measured 2026-10-23, 38%
// still, 40% turning slowly, then faster up to full tilt): the mouse's tilt starts there, so slow movements turn too.
#define MOUSE_DEADZONE 0.40f
static bool mouse_grab;       // the player's choice: clicked in (true) or Esc / focus lost (false)
static bool mouse_captured;   // relative mode on now (grabbed, and no Forge menu open)
static bool mouse_no_capture; // relative mode refused (WSLg, some Wayland compositors): clicks are buttons, no mouse look
void host_input_mouse_status(void);
static bool mouse_released;   // Esc / focus lost: no automatic capture (MouseCapture = Hunt) until a click or the hunt is over
// A list menu whose rows are known has the pointer (runtime/hle/menuptr.c): the mouse is let go while it is open
// (captured again after, if it was), the row under the pointer is selected as it moves, a left click picks a row (or
// turns the pause menu's page), a right click is Cancel (also in the screens it opens, in a hunt). Clicks there are not
// the game's buttons.
static bool menu_ptr;         // (mouse_update) such a menu (or, in a hunt, a screen it opened) is open, nothing else has the mouse
static bool menu_ptr_live;    // the mouse is in use there: it was captured when the menu opened with keyboard and mouse the
                              // device last used, or it moved since (a few pixels: not the motion SDL sends as the capture
                              // is let go or the pointer warped); a controller's press or stick puts it away again
static bool menu_ptr_warp;    // put the pointer on the selected row once the capture is off
static int menu_ptr_hover = MENUPTR_NONE;  // the row the pointer was last over
static bool menu_ptr_anchored;  // (not live) the pointer was seen at menu_ptr_ax/ay: it is live once it moves away from there
static float menu_ptr_ax, menu_ptr_ay;
#define MENU_PTR_WAKE_PX 8.0f
// A left click held in such a menu is A held, as on a controller: Confirm repeats where the game repeats it (crafting
// from the Combo List) and the Reward Boxes' Hold A sends the items one after another (hle/rewardbox.c). menu_lmb_down:
// the left button went down on a cell (or as a click that is Confirm) and is still down; menu_a_hold: its Confirm was
// pressed, so A stays down until the button is let go (a click let go before its cell is selected is the short press)
static bool menu_lmb_down, menu_a_hold;
static void menu_ptr_idle(void) { menu_ptr_live = menu_ptr_anchored = false, menu_ptr_hover = MENUPTR_NONE; }
static bool menu_ptr_geometry(SDL_Window *w, float *left, float *top, float *sx, float *sy);
static float mouse_dx, mouse_dy;  // counts moved since the last update
// (tests: the control file's "mousemove <x> <y> <ms>", a mouse moving at that many counts a second, captured or not)
static float test_vx, test_vy;
static float test_btn_x, test_btn_y;  // (tests: where the control file's last "menuat" put the pointer, for "mousebtn")
static uint64_t test_until;
// (tests: the control file's "ptr <x> <y> [down]" / "ptr off": a pointer in the 1280x720 UI space, [Actions] Pointer=1)
static struct { int x, y; bool down, valid; } test_ptr;

// ---- the mouse for mods (runtime/forge.c: forge_input_getMouse, getMouseMove, setMouseFree, the port's own calls):
// where the pointer last moved in the window and whether it is over it, the buttons held and pressed since the last
// take, and all the movement since then, wherever it went (the hunt camera, the right stick, the free pointer). Kept
// from every mouse event, also those Forge's menu or the chat box takes (forge.c leaves those times out), on this
// thread; taken on the game's. A mod can make the mouse free for a pointer of its own (mods_free): it isn't captured
// then (let go if it was, captured again after if the player had clicked in), and a click is only the mod's: not a
// capture, not a button the game sees.
static SDL_SpinLock mods_lock;
static struct { float x, y, dx, dy; bool inside; uint32_t held, pressed; } mods_mouse;
static SDL_AtomicInt mods_free;

static int wheel_notches(const SDL_Event *e) {  // (> 0: up)
    return e->wheel.integer_y * (e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1 : 1);
}

static void mods_mouse_event(const SDL_Event *e) {
    SDL_LockSpinlock(&mods_lock);
    switch (e->type) {
    case SDL_EVENT_MOUSE_MOTION:  // (SDL sends it over the window, or captured)
        mods_mouse.x = e->motion.x, mods_mouse.y = e->motion.y, mods_mouse.inside = true;
        mods_mouse.dx += e->motion.xrel, mods_mouse.dy += e->motion.yrel;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e->button.button >= 1 && e->button.button <= SDL_BUTTON_X2) {
            uint32_t b = SDL_BUTTON_MASK(e->button.button);
            if (e->button.down) mods_mouse.held |= b, mods_mouse.pressed |= b;
            else mods_mouse.held &= ~b;
        }
        break;
    case SDL_EVENT_WINDOW_MOUSE_ENTER: case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        mods_mouse.inside = e->type == SDL_EVENT_WINDOW_MOUSE_ENTER;
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        mods_mouse.held = 0;
        break;
    }
    SDL_UnlockSpinlock(&mods_lock);
}

void host_input_mouse_take(HostMouse *out) {
    SDL_LockSpinlock(&mods_lock);
    out->x = mods_mouse.x, out->y = mods_mouse.y, out->inside = mods_mouse.inside;
    out->buttons = mods_mouse.held | mods_mouse.pressed;  // (a click shorter than a frame is seen once)
    out->dx = mods_mouse.dx, out->dy = mods_mouse.dy;
    mods_mouse.pressed = 0, mods_mouse.dx = mods_mouse.dy = 0;
    SDL_UnlockSpinlock(&mods_lock);
}

// ---- the key pressed, for a mod's own keybind menu (forge_input_getKeyPressed): the first key, mouse button or wheel
// notch since the last take, as [Keybinds] codes it, whoever took it. Not the port's own keys (keymap.h), which a row
// can't have, but Esc: to cancel with, as the settings menu does. Nor the Forge menu's key ([Controls] ForgeMenuKey).
static SDL_AtomicInt mods_key;

static void mods_key_event(const SDL_Event *e) {
    int code = 0;
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN:
        if (!e->key.repeat && e->key.scancode < SDL_SCANCODE_COUNT) code = (int)e->key.scancode;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e->button.button >= 1 && e->button.button <= SDL_BUTTON_X2) code = KEY_MOUSE + e->button.button;
        break;
    case SDL_EVENT_MOUSE_WHEEL: {
        int n = wheel_notches(e);
        if (n) code = n > 0 ? KEY_WHEEL_UP : KEY_WHEEL_DOWN;
        break;
    }
    }
    if (code && (code == SDL_SCANCODE_ESCAPE || (!key_reserved(code) && code != config_live_forge_key())))
        SDL_CompareAndSwapAtomicInt(&mods_key, 0, code);
}

int host_input_key_take(void) { return SDL_SetAtomicInt(&mods_key, 0); }

void host_input_set_mouse_free(bool free) {
    if (SDL_SetAtomicInt(&mods_free, free) != free) LOG("[input] %s\n", free ? "the mouse is free for a mod" : "the mouse is the game's again");
}

bool host_input_mouse_free(void) { return SDL_GetAtomicInt(&mods_free) != 0; }

// ---- scripted input
typedef struct { uint64_t start, len; uint64_t buttons; int stick, x, y; } ScriptStep;
#define MAX_STEPS 4096
static ScriptStep script[MAX_STEPS];
static int nscript = -1;

static const char *const button_names[] = {"A", "B", "X", "Y", "LSTICK", "RSTICK", "L", "R", "ZL", "ZR", "PLUS",
                                           "MINUS", "LEFT", "UP", "RIGHT", "DOWN"};

// One step: BUTTON (or STICK_<dir> / RSTICK_<dir>, with @<percent> for less than full tilt: STICK_UP@30) held from
// presented frame `start` for `len` frames. A scripted stick is what the game gets: no dead zone of ours.
static bool add_step(const char *name, uint64_t start, uint64_t len) {
    ScriptStep st = {start, len, 0, -1, 0, 0};
    const char *dir = NULL;
    if (!strncmp(name, "STICK_", 6)) st.stick = 0, dir = name + 6;
    else if (!strncmp(name, "RSTICK_", 7)) st.stick = 1, dir = name + 7;
    if (dir) {
        // UP, DOWN, LEFT, RIGHT or a diagonal (UPLEFT, DOWNRIGHT...)
        int dx = strstr(dir, "LEFT") ? -1 : strstr(dir, "RIGHT") ? 1 : 0, dy = strstr(dir, "DOWN") ? -1 : strstr(dir, "UP") ? 1 : 0;
        int m = dx && dy ? 23170 : 32767;  // (diagonals: full deflection, not beyond the circle)
        const char *at = strchr(dir, '@');
        if (at) m = (int)((double)m * atof(at + 1) / 100.0);
        st.x = dx * m, st.y = dy * m;
    } else {
        int b = -1;
        for (int i = 0; i < 16; i++) if (!strcmp(name, button_names[i])) b = i;
        if (b < 0) return false;
        st.buttons = B(b);
    }
    if (nscript == MAX_STEPS) {  // (control file sessions: drop the steps that are over)
        int k = 0;
        for (int i = 0; i < nscript; i++) if (script[i].start + script[i].len > g_present_count) script[k++] = script[i];
        nscript = k;
        if (nscript == MAX_STEPS) return false;
    }
    script[nscript++] = st;
    return true;
}

// Press BUTTON (as in MHGU_INPUT) from the next presented frame for `frames` frames. UI thread only (with
// host_input_update), like the control file.
bool host_input_press(const char *button, unsigned frames) {
    return add_step(button, g_present_count + 1, frames);
}

static void script_parse(void) {
    nscript = 0;
    const char *s = getenv("MHGU_INPUT");
    if (!s) return;
    char *copy = strdup(s), *save = NULL;
    for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        char name[32];
        unsigned long long start, len;
        if (sscanf(tok, "%llu:%31[^:]:%llu", &start, name, &len) != 3 || !add_step(name, start, len))
            LOG("[input] bad MHGU_INPUT step '%s'\n", tok);
    }
    free(copy);
    LOG("[input] scripted input: %d steps\n", nscript);
}

// MHGU_CONTROL=<file>: commands appended to the file while the game runs (one per line), for driving it from outside:
//   <BUTTON> [frames] [delay]  press now, or that many presented frames from now (default 8 frames); STICK_UP 30 etc.
//                          as in MHGU_INPUT. Lines written together start from the same frame: a timed sequence.
//   shot <name>            save the next presented frame as shots/<name>.png
//   burst <n> <name>       save the next n presented frames as shots/<name>_<i>.png
//   dump [n]               save colour target 0 (or the depth of a depth-only pass) of every render pass of the next
//                          frame (shots/pass_*.png), or of the next n frames (shots/f<i>_pass_*.png for i >= 1)
//   hudtrace               log every HUD quad of the next frame: its layer, place, and where 16:10 / ultrawide moved it
//   bottomtouch <u> <v> | bottomtouch up   (dual screen) a finger on the bottom screen at picture pixel u, v, or lifted
//   frame                  log the current frame number
//   fps <n>                (debug) the frame rate target from now on, 30..240 (not saved)
//   dummy <cm> <degrees>   (debug, MHGU_DUMMY) the held monster's distance and its heading from the hunter's
//   type <text>            type into the game's text entry (runtime/textinput.c); textkey enter|escape|backspace
//   mousemove <x> <y> <ms> mouse look as if the mouse moved at that many counts a second (y down) for that long
//   wheel <notches>        the mouse wheel turned that far (> 0 up; by default the item bar to the left)
//   keyev <key> <0|1>      that key (SDL's name: Space, Return, Q) pressed or released, as the keyboard sends it
//   joincode <code>        Join by code with that session code (the game then joins the hub: runtime/hle/autojoin.c)
//   menuat <x> <y> [btn]   the free pointer moved to that point of the 1280x720 screen (placed as the menu in focus is),
//                          then that mouse button (1 left, 3 right) clicked there
char g_shot_request[256];  // (runtime/nvn/vulkan/device.c saves it)
bool g_shot_notify;        // the screenshot key's: "Screenshot saved" on screen once it is written (device.c)
char g_burst_name[200];
int g_burst_left, g_burst_index;
volatile int g_dump_request;
volatile int g_hudtrace_request;  // (debug) "hudtrace": nvn/vulkan/exec.c logs the next frame's HUD quads
static void control_poll(void) {
#ifdef __ANDROID__
    // (not on Android: there MHGU_CONTROL could only come from env.txt, in a folder other apps may write, and the
    // file's poke / memsave reach the game's memory. The PC test rigs are what it is for.)
    return;
#endif
    static const char *path = (const char *)1;
    static long done;
    static uint64_t last_ns;
    if (path == (const char *)1) path = getenv("MHGU_CONTROL");
    if (!path) return;
    uint64_t now = plat_now_ns();
    if (now - last_ns < 50000000ull) return;
    last_ns = now;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    if (size < done) done = 0;  // (file replaced)
    if (size > done) {
        fseek(f, done, SEEK_SET);
        char line[300];
        while (ftell(f) < size && fgets(line, sizeof line, f)) {
            if (!strchr(line, '\n') && ftell(f) >= size) break;  // (partial last line: next time)
            done = ftell(f);
            char cmd[32] = "", arg[256] = "", arg2[200] = "";
            if (sscanf(line, "%31s %255s %199s", cmd, arg, arg2) < 1) continue;
            if (!strcmp(cmd, "msaa")) { void vk_set_msaa(uint32_t); vk_set_msaa((uint32_t)atoi(arg)); continue; }
            if (!strcmp(cmd, "gpuprof")) { extern volatile int g_gpuprof_request; g_gpuprof_request = 1; continue; }
            if (!strcmp(cmd, "hudtrace")) { g_hudtrace_request = 1; continue; }
            if (!strcmp(cmd, "pieces")) { void menulearn_request_log(void); menulearn_request_log(); continue; }
#ifdef MHGU_DUAL_SCREEN
            if (!strcmp(cmd, "bottomtouch")) {  // bottomtouch <u> <v> | up: a finger on the bottom screen (test)
                bool down = strcmp(arg, "up") != 0;
                bottom_hud_touch(down, down ? (uint32_t)atoi(arg) : 0, down ? (uint32_t)atoi(arg2) : 0);
                continue;
            }
#endif
            if (!strcmp(cmd, "dump")) { g_dump_request = atoi(arg) > 0 ? atoi(arg) : 1; continue; }
            if (!strcmp(cmd, "memsave")) {  // memsave <guest hex address> <hex bytes> <file>: raw guest memory to a file
                char path[200] = "";
                sscanf(line, "%*s %*s %*s %199s", path);
                uint32_t a = (uint32_t)strtoul(arg, NULL, 16), n = (uint32_t)strtoul(arg2, NULL, 16);
                FILE *o = path[0] && n <= (16u << 20) ? fopen(path, "wb") : NULL;
                if (o) { fwrite(G2H(a), 1, n, o); fclose(o); }
                LOG("[memsave] %08x+%x -> %s%s\n", a, n, path, o ? "" : " (failed)");
                continue;
            }
            if (!strcmp(cmd, "testhook")) {  // testhook <hex address>: a Forge plugin's kind of hook there (forge.c)
                forge_test_hook((uint32_t)strtoul(arg, NULL, 16));
                continue;
            }
            if (!strcmp(cmd, "interpwatch")) {  // interpwatch <guest hex addr> <file of hex entries> [n]: run those game
                // functions (and all game code they call) in the interpreter, logging the first n (default 40) changes
                // of the word at addr
                void interp_watch(uint32_t, int);
                char arg3[16] = "";
                sscanf(line, "%*s %*s %*s %15s", arg3);
                void interp_add_range(uint32_t, uint32_t);
                int dispatch_interpret(uint32_t, uint32_t);
                FILE *fl = fopen(arg2, "r");
                char fn[32];
                int n = 0;
                interp_add_range(0x200000, 0x1800000);
                while (fl && fgets(fn, sizeof fn, fl)) {
                    uint32_t e = (uint32_t)strtoul(fn, NULL, 16);
                    if (e && dispatch_interpret(e, e + 4) > 0) n++;
                }
                if (fl) fclose(fl);
                interp_watch((uint32_t)strtoul(arg, NULL, 16), atoi(arg3) > 0 ? atoi(arg3) : 40);
                LOG("[watch] %s: %d functions interpreted\n", arg, n);
                continue;
            }
            if (!strcmp(cmd, "interpread")) {  // interpread <lo hex>:<hi hex> <file of hex entries>: as interpwatch, but
                // logging the instructions that read the range (once each)
                void interp_read_watch(uint32_t, uint32_t);
                void interp_add_range(uint32_t, uint32_t);
                int dispatch_interpret(uint32_t, uint32_t);
                FILE *fl = fopen(arg2, "r");
                char fn[32];
                int n = 0;
                interp_add_range(0x200000, 0x1800000);
                while (fl && fgets(fn, sizeof fn, fl)) {
                    uint32_t e = (uint32_t)strtoul(fn, NULL, 16);
                    int r = e ? dispatch_interpret(e, e + 4) : -2;
                    if (r > 0) n++;
                    else {
                        extern GuestFn dispatch_lookup(uint32_t);
                        LOG("[readwatch] %x: not interpreted (%d, lookup %p)\n", e, r, (void *)dispatch_lookup(e));
                    }
                }
                if (!fl) LOG("[readwatch] can't open %s\n", arg2);
                if (fl) fclose(fl);
                const char *colon = strchr(arg, ':');
                interp_read_watch((uint32_t)strtoul(arg, NULL, 16), colon ? (uint32_t)strtoul(colon + 1, NULL, 16) : 0);
                LOG("[readwatch] %s: %d functions interpreted\n", arg, n);
                continue;
            }
            if (!strcmp(cmd, "emact")) {  // emact <group> <index> [mode]: start a monster action (hle/emtrace.c)
                void emtrace_request(uint32_t, uint32_t, uint32_t);
                char arg3[16] = "";
                sscanf(line, "%*s %*s %*s %15s", arg3);
                emtrace_request((uint32_t)atoi(arg), (uint32_t)atoi(arg2), (uint32_t)atoi(arg3));
                continue;
            }
            if (!strcmp(cmd, "art")) {  // art <0..2>: our hunter asks for that Hunter Art, as its buttons would (emtrace.c)
                void emtrace_art(int);
                emtrace_art(atoi(arg));
                continue;
            }
            if (!strcmp(cmd, "emsweep")) {  // emsweep <group> <first> <last>: each monster action in turn (emtrace.c)
                void emtrace_sweep(uint32_t, uint32_t, uint32_t);
                char arg3[16] = "";
                sscanf(line, "%*s %*s %*s %15s", arg3);
                emtrace_sweep((uint32_t)atoi(arg), (uint32_t)atoi(arg2), (uint32_t)atoi(arg3));
                continue;
            }
            if (!strcmp(cmd, "plact") || !strcmp(cmd, "plsweep")) {  // plact <act_st hex> <act_no> [param] /
                // plsweep <act_st hex> <first> <last>: start player actions (MHGU_LOG_MOVES, hle/movelog.c)
                void movelog_request(uint32_t, uint32_t, uint32_t), movelog_sweep(uint32_t, uint32_t, uint32_t);
                char arg3[16] = "";
                sscanf(line, "%*s %*s %*s %15s", arg3);
                (cmd[2] == 'a' ? movelog_request : movelog_sweep)((uint32_t)strtoul(arg, NULL, 16), (uint32_t)atoi(arg2),
                                                                  (uint32_t)atoi(arg3));
                continue;
            }
            if (!strcmp(cmd, "plsnap")) {  // plsnap [updates]: the player's memory every update (MHGU_PLSNAP, movelog.c)
                void movelog_snap(int);
                movelog_snap(atoi(arg));
                continue;
            }
            if (!strcmp(cmd, "poke")) {  // poke <guest hex address> <hex word>: write guest memory (reverse engineering)
                uint32_t a = (uint32_t)strtoul(arg, NULL, 16) & ~3u, v = (uint32_t)strtoul(arg2, NULL, 16);
                LOG("[poke] %08x: %08x -> %08x\n", a, LD32(a), v);
                ST32(a, v);
                continue;
            }
            if (!strcmp(cmd, "protect")) {  // protect <guest hex address> <hex size>: make guest memory read-only, so the
                                            // first write there crashes with the writer named (wild writes; debugging)
                uint32_t a = (uint32_t)strtoul(arg, NULL, 16) & ~0xfffu, n = (uint32_t)strtoul(arg2, NULL, 16);
                int r = plat_protect((uint64_t)(uintptr_t)G2H(a), (n + 0xfffu) & ~0xfffu, PLAT_PROT_READ);
                LOG("[protect] %08x +%x read-only: %s\n", a, n, r ? "failed" : "ok");
                continue;
            }
            if (!strcmp(cmd, "fntrace")) {  // fntrace <lo hex> <hi hex> [n] [r0 lo hex] [r0 hi hex]: log the next n calls of
                                            // guest functions there (only those with r0 in [r0 lo, r0 hi) when given)
                void fntrace_set(uint32_t, uint32_t, int, uint32_t, uint32_t);
                char arg3[16] = "", arg4[16] = "", arg5[16] = "";
                sscanf(line, "%*s %*s %*s %15s %15s %15s", arg3, arg4, arg5);
                fntrace_set((uint32_t)strtoul(arg, NULL, 16), (uint32_t)strtoul(arg2, NULL, 16), arg3[0] ? atoi(arg3) : 200,
                            (uint32_t)strtoul(arg4, NULL, 16), (uint32_t)strtoul(arg5, NULL, 16));
                continue;
            }
            if (!strcmp(cmd, "fnnew")) {  // fnnew <lo hex> <hi hex> [learn ms]: log first calls only (dispatch.c)
                void fnnew_set(uint32_t, uint32_t, int);
                char arg3[16] = "";
                sscanf(line, "%*s %*s %*s %15s", arg3);
                fnnew_set((uint32_t)strtoul(arg, NULL, 16), (uint32_t)strtoul(arg2, NULL, 16), atoi(arg3));
                continue;
            }
            if (!strcmp(cmd, "find")) {  // find <hex bytes>: log where they are in committed guest memory (first 32)
                uint8_t pat[100];
                int np = 0;
                for (const char *q = arg; q[0] && q[1] && np < 100; q += 2) {
                    char hx[3] = {q[0], q[1], 0};
                    pat[np++] = (uint8_t)strtoul(hx, NULL, 16);
                }
                int hits = 0;
                for (uint64_t a = 0x1000; np && a < GUEST_SPACE && hits < 32;) {
                    uint64_t end;
                    bool ok = plat_committed(GUEST_BASE + a, &end);
                    end -= GUEST_BASE;
                    if (end > GUEST_SPACE) end = GUEST_SPACE;
                    if (ok && end - a >= (uint64_t)np) {
                        const uint8_t *m = G2H((uint32_t)a);
                        for (uint64_t i = 0; i + np <= end - a && hits < 32; i++)
                            if (m[i] == pat[0] && !memcmp(m + i, pat, np)) LOG("[find] %08llx\n", (unsigned long long)(a + i)), hits++;
                    }
                    a = end;
                }
                LOG("[find] %d hit(s)\n", hits);
                continue;
            }
            if (!strcmp(cmd, "peek")) {  // peek <guest hex address> [words]: log guest memory (reverse engineering)
                uint32_t a = (uint32_t)strtoul(arg, NULL, 16) & ~3u;
                int nw = arg2[0] ? atoi(arg2) : 8;
                for (int k = 0; k < nw && k < 256; k += 4) {
                    char line[96];
                    int len = snprintf(line, sizeof line, "[peek] %08x:", a + 4 * k);
                    for (int j = k; j < nw && j < k + 4; j++) len += snprintf(line + len, sizeof line - len, " %08x", LD32(a + 4 * j));
                    LOG("%s\n", line);
                }
                continue;
            }
            if (!strcmp(cmd, "burst")) {
                snprintf(g_burst_name, sizeof g_burst_name, "%s", arg2[0] ? arg2 : "burst");
                g_burst_index = 0;
                g_burst_left = atoi(arg) > 0 ? atoi(arg) : 4;
                continue;
            }
            if (!strcmp(cmd, "type")) {
                char *t = line + strspn(line, " \t") + 4;
                t += strspn(t, " \t");
                t[strcspn(t, "\r\n")] = 0;
                textinput_type(t);
                continue;
            }
            if (!strcmp(cmd, "sdlquit")) { // Same path as the window close button / Alt+F4 (runtime tests).
                SDL_Event event = {0}; event.type = SDL_EVENT_QUIT; SDL_PushEvent(&event);
                continue;
            }
            if (!strcmp(cmd, "sdlkey")) {  // sdlkey [num+][ctrl+|alt+]<SDL key name> [down|up]: a key pressed and released, or only
                                           // one (held) (Insert: Forge's menu; alt+Return: full screen <-> window)
                // (num+: with Num Lock on; '_' in the name is a space: Keypad_0)
                bool num = !SDL_strncasecmp(arg, "num+", 4);
                const char *name = arg + (num ? 4 : 0);
                bool ctrl = !SDL_strncasecmp(name, "ctrl+", 5), alt = !SDL_strncasecmp(name, "alt+", 4);
                bool only_down = !strcmp(arg2, "down"), only_up = !strcmp(arg2, "up");
                char spaced[64];
                SDL_strlcpy(spaced, name + (ctrl ? 5 : alt ? 4 : 0), sizeof spaced);
                for (char *c = spaced; *c; c++) if (*c == '_') *c = ' ';
                SDL_Scancode sc = SDL_GetScancodeFromName(spaced);
                SDL_Event e = {0};
                e.key.type = SDL_EVENT_KEY_DOWN, e.key.scancode = sc, e.key.key = SDL_GetKeyFromScancode(sc, 0, false);
                e.key.down = true, e.key.mod = (ctrl ? SDL_KMOD_LCTRL : alt ? SDL_KMOD_LALT : 0) | (num ? SDL_KMOD_NUM : 0);
                if (!only_up) SDL_PushEvent(&e);
                e.key.type = SDL_EVENT_KEY_UP, e.key.down = false;
                if (!only_down) SDL_PushEvent(&e);
                if ((ctrl || alt) && !only_down) {  // (then the modifier's own release, as a keyboard sends it: no modifier left)
                    e.key.scancode = ctrl ? SDL_SCANCODE_LCTRL : SDL_SCANCODE_LALT, e.key.key = ctrl ? SDLK_LCTRL : SDLK_LALT;
                    e.key.mod = num ? SDL_KMOD_NUM : 0;
                    SDL_PushEvent(&e);
                }
                LOG("[control] key %s (%d)\n", arg, (int)sc);
                continue;
            }
            if (!strcmp(cmd, "vpad")) {  // vpad: attach an SDL virtual controller (tests: picking the controller)
                static SDL_Joystick *vpads[4];
                static int nv;
                if ((!strcmp(arg, "") || !strcmp(arg, "same")) && nv < 4) {  // ("vpad same": one just like the first)
                    bool same = !strcmp(arg, "same");
                    SDL_VirtualJoystickDesc d;
                    SDL_INIT_INTERFACE(&d);
                    d.type = SDL_JOYSTICK_TYPE_GAMEPAD, d.naxes = SDL_GAMEPAD_AXIS_COUNT, d.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
                    d.name = nv && !same ? "Virtual pad 2" : "Virtual pad 1";
                    d.vendor_id = 0x1234, d.product_id = (Uint16)(same ? 1 : nv + 1);  // (SDL names it by its mapping: one per id)
                    SDL_JoystickID id = SDL_AttachVirtualJoystick(&d);
                    vpads[nv] = id ? SDL_OpenJoystick(id) : NULL;
                    LOG("[control] vpad %d: %s\n", nv, vpads[nv] ? "attached" : SDL_GetError());
                    nv++;
                } else {  // vpad <n> <SDL button number> <0|1>: that button of virtual controller n up or down;
                          // vpad <n> a<SDL axis number> <-32768..32767>: that axis (0/1 left stick x/y, 2/3 right)
                    int n = atoi(arg), down = 0, btn = atoi(arg2 + (arg2[0] == 'a'));
                    sscanf(line, "%*s %*s %*s %d", &down);
                    if (n >= 0 && n < nv && vpads[n]) {
                        if (arg2[0] == 'a') SDL_SetJoystickVirtualAxis(vpads[n], btn, (Sint16)(down < -32768 ? -32768 : down > 32767 ? 32767 : down));
                        else SDL_SetJoystickVirtualButton(vpads[n], btn, down != 0);
                    }
                }
                continue;
            }
            if (!strcmp(cmd, "sdltext")) {  // sdltext <text>: typed text, as the keyboard sends it (not the game's entry)
                static char text[256];
                snprintf(text, sizeof text, "%s", arg);
                SDL_Event e = {0};
                e.text.type = SDL_EVENT_TEXT_INPUT, e.text.text = text;
                SDL_PushEvent(&e);
                continue;
            }
            if (!strcmp(cmd, "mouse")) {  // mouse <x> <y> [click]: the pointer to (x, y) in the window, clicked there
                char arg3[16] = "";
                sscanf(line, "%*s %*s %*s %15s", arg3);
                SDL_Event e = {0};
                e.motion.type = SDL_EVENT_MOUSE_MOTION, e.motion.x = (float)atof(arg), e.motion.y = (float)atof(arg2);
                SDL_PushEvent(&e);
                if (!strcmp(arg3, "click")) {
                    SDL_Event b = {0};
                    b.button.type = SDL_EVENT_MOUSE_BUTTON_DOWN, b.button.button = SDL_BUTTON_LEFT, b.button.down = true;
                    b.button.x = e.motion.x, b.button.y = e.motion.y, b.button.clicks = 1;
                    SDL_PushEvent(&b);
                    b.button.type = SDL_EVENT_MOUSE_BUTTON_UP, b.button.down = false;
                    SDL_PushEvent(&b);
                }
                continue;
            }
            if (!strcmp(cmd, "mousemove")) {  // mousemove <x> <y> <ms>: mouse look at that speed (counts a second)
                char arg3[16] = "";
                sscanf(line, "%*s %*s %*s %15s", arg3);
                test_vx = (float)atof(arg), test_vy = (float)atof(arg2);
                test_until = plat_now_ns() + (uint64_t)atoi(arg3) * 1000000ull;
                continue;
            }
            if (!strcmp(cmd, "set") || !strcmp(cmd, "unset")) {  // set <Key> <Value...> / unset <Quest<n>>: as the
                                                                   // Settings window does (config_set / config_remove)
                const char *v = strstr(line + strlen(cmd), arg);
                char value[256] = "";
                if (v) snprintf(value, sizeof value, "%s", v + strlen(arg) + strspn(v + strlen(arg), " \t"));
                value[strcspn(value, "\r\n")] = 0;
                if (!strcmp(cmd, "unset")) config_remove(arg);
                else if (config_set(arg, value) && config_live(arg)) ui_setting_changed(arg);
                else if (!config_check(arg, value)) LOG("[control] set %s: \"%s\" refused\n", arg, value);
                continue;
            }
#ifdef __APPLE__
            if (!strcmp(cmd, "settingsshot")) {  // settingsshot <folder>: the Settings window's tabs as PNGs (macOS)
                void plat_settings_snapshot(const char *dir);
                plat_settings_snapshot(arg[0] ? arg : ".");
                continue;
            }
#endif
            if (!strcmp(cmd, "act")) {  // act <Name> [frames]: the action held for that many presented frames (default 8)
                int id = act_find(arg);
                if (id < 0 || !act_enabled()) LOG("[control] act %s: %s\n", arg, act_enabled() ? "no such action" : "[Actions] Enable is 0");
                else act_inject(id, (unsigned)atoi(arg2), g_present_count), LOG("[control] act %s %d\n", act_name(id), atoi(arg2) ? atoi(arg2) : 8);
                continue;
            }
            if (!strcmp(cmd, "ptr")) {  // ptr <x> <y> [0|1] / ptr off: the engine's pointer at (x, y) in 1280x720 (Pointer=1)
                int down = 0;
                sscanf(line, "%*s %*s %*s %d", &down);
                test_ptr.valid = strcmp(arg, "off") != 0;
                test_ptr.x = atoi(arg), test_ptr.y = atoi(arg2), test_ptr.down = down != 0;
                LOG("[control] ptr %s\n", test_ptr.valid ? arg : "off");
                continue;
            }
            if (!strcmp(cmd, "actstat")) { input_view_status(); continue; }
            if (!strcmp(cmd, "camstat")) { mousecam_status(); host_input_mouse_status(); continue; }
            if (!strcmp(cmd, "menuat") || !strcmp(cmd, "mouseat")) {  // menuat <x> <y> [button]: (tests) the pointer moved to
                int btn = 0;  // that point of the 1280x720 layout as the menu in focus is placed, then that button clicked
                int clicks = 1;  // [clicks]: 2 a double click
                sscanf(line, "%*s %*s %*s %d %d", &btn, &clicks);  // there; mouseat: to that point of the window itself (the mapping
                float left = 0, top = 0, sx = 1, sy = 1;  // not taken: what checks it)
                if (!strcmp(cmd, "menuat") && !menu_ptr_geometry(ui_window(), &left, &top, &sx, &sy)) continue;
                float wx = left + (float)atof(arg) * sx, wy = top + (float)atof(arg2) * sy;
                SDL_Event m = {0};
                test_btn_x = wx, test_btn_y = wy;
                m.motion.type = SDL_EVENT_MOUSE_MOTION, m.motion.x = wx, m.motion.y = wy, m.motion.xrel = 1;
                SDL_PushEvent(&m);
                if (btn > 0) {
                    SDL_Event b = {0};
                    b.button.type = SDL_EVENT_MOUSE_BUTTON_DOWN, b.button.button = (Uint8)btn, b.button.down = true;
                    b.button.clicks = (Uint8)clicks, b.button.x = wx, b.button.y = wy;
                    SDL_PushEvent(&b);
                    b.button.type = SDL_EVENT_MOUSE_BUTTON_UP, b.button.down = false;
                    SDL_PushEvent(&b);
                }
                LOG("[control] menuat %s %s (window %.0f, %.0f) button %d\n", arg, arg2, wx, wy, btn);
                continue;
            }
            if (!strcmp(cmd, "mousebtn")) {  // mousebtn <1-5> <0|1>: that mouse button pressed / released (tests: SDL's own event)
                SDL_Event b = {0};                   // where the last menuat put the pointer (a held click on a menu's cell)
                int down = atoi(arg2);
                b.button.x = test_btn_x, b.button.y = test_btn_y;
                b.button.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP, b.button.button = (Uint8)atoi(arg);
                b.button.down = down != 0, b.button.clicks = 1;
                SDL_PushEvent(&b);
                continue;
            }
            if (!strcmp(cmd, "touchbtn")) {  // touchbtn <0|1>: a touch screen's left click (SDL_TOUCH_MOUSEID) down / up
                SDL_Event b = {0};
                int down = atoi(arg);
                b.button.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP, b.button.button = SDL_BUTTON_LEFT;
                b.button.which = SDL_TOUCH_MOUSEID, b.button.down = down != 0, b.button.clicks = 1;
                SDL_PushEvent(&b);
                continue;
            }
            if (!strcmp(cmd, "btnstat")) {  // btnstat: the mouse buttons held as game buttons (tests)
                LOG("[control] btnstat mouse_held %#x captured %d\n", mouse_held, mouse_captured);
                continue;
            }
            if (!strcmp(cmd, "joincode")) {  // joincode <session code>: (tests) Join by code, as the Friends tab does
                LOG("[control] joincode %s: %s\n", arg, ldn_join_code(arg, NULL) ? "asked" : "not a code");
                continue;
            }
            if (!strcmp(cmd, "keyev")) {  // keyev <SDL key name> <0|1>: that key pressed / released (tests: SDL's own event)
                SDL_Scancode sc = SDL_GetScancodeFromName(arg);
                if (sc == SDL_SCANCODE_UNKNOWN) { LOG("[control] keyev: no key '%s'\n", arg); continue; }
                SDL_Event k = {0};
                int down = atoi(arg2);
                k.key.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP, k.key.scancode = sc, k.key.down = down != 0;
                SDL_PushEvent(&k);
                continue;
            }
            if (!strcmp(cmd, "weapon")) {  // weapon <type 0-14> [id]: (debug) the local hunter holds that weapon type (before "depart")
                uint32_t T = (uint32_t)atoi(arg), id = (uint32_t)strtoul(arg2, NULL, 0);
                uint32_t sp = LD32(0x1a85b58u), gc = LD32(0x1a8ca48u), slot = LD32(gc + 0x30);
                uint32_t pl = LD32(sp + 0x1c + 4 * slot), infos[2] = {LD32(pl + 0x13c4), sp + 0x5DC + 0x560 * slot};
                for (int i = 0; i < 2; i++) {
                    uint32_t in = infos[i];
                    if (in < 0x1000000) continue;
                    uint16_t tl = LD16(in + 0x1C);
                    ST16(in + 0x1C, (uint16_t)((tl & ~0x1Fu) | ((T + 7) & 0x1Fu)));
                    ST16(in + 0x1E, (uint16_t)id);
                    ST8(in + 0x4D4, T);
                    ST32(in + 0x14C, T);
                    ST16(in + 0x150, (uint16_t)id);
                    LOG("[control] weapon info %08x: type %u id %u (was type|lvl %04x)\n", in, T, id, tl);
                }
                continue;
            }
            if (!strcmp(cmd, "depart")) {  // depart <quest>: (debug) order that quest and depart, as MHGU_QUICKHUNT does
                uint32_t sel = LD32(0x1a8ae38u);
                if (sel) {
                    ST32(sel + 0xd68u, (uint32_t)atoi(arg));
                    ST8(sel + 0xd65u, (uint8_t)(LD8(sel + 0xd65u) | 0x09u));
                    LOG("[control] depart on quest %d\n", atoi(arg));
                } else LOG("[control] depart: no sQuestSelector\n");
                continue;
            }
            if (!strcmp(cmd, "wheel")) {  // wheel <notches>: the mouse wheel turned (< 0 down), captured or not
                if (atoi(arg)) wheel_turn(atoi(arg));
                continue;
            }
            if (!strcmp(cmd, "textkey")) {
                textinput_key(!strcmp(arg, "enter") ? TI_ENTER : !strcmp(arg, "escape") ? TI_CANCEL : TI_NONE);
                continue;
            }
            if (!strcmp(cmd, "shot")) {
                g_shot_notify = false;
                snprintf(g_shot_request, sizeof g_shot_request, "shots/%s.png", arg[0] ? arg : "control");
            } else if (!strcmp(cmd, "frame")) {
                LOG("[control] frame %llu\n", (unsigned long long)g_present_count);
            } else if (!strcmp(cmd, "fps")) {
                config_set_live_fps(strtof(arg, NULL));
                LOG("[control] frame rate target %.0f\n", (double)config_live_fps());
            } else if (!strcmp(cmd, "hdr")) {  // hdr <0|1>: [HDR] HDR for now (not saved)
                config_set_live_hdr(atoi(arg));
                LOG("[control] HDR %s\n", atoi(arg) ? "on" : "off");
            } else if (!strcmp(cmd, "af")) {  // af <0|1|2|4|8|16>: [Graphics] AnisotropicFiltering for now (not saved;
                                              // 0: none, not even the game's own)
                config_set_live_aniso(atoi(arg));
                LOG("[control] anisotropic filtering %dx\n", config_live_aniso());
            } else if (!strcmp(cmd, "dummy")) {
                dummy_set(strtof(arg, NULL), strtof(arg2, NULL));
            } else if (!strcmp(cmd, "dummyid")) {
                dummy_set_id(atoi(arg));
            } else {
                unsigned long n = arg[0] ? strtoul(arg, NULL, 10) : 8, delay = strtoul(arg2, NULL, 10);
                uint64_t at = g_present_count + 1 + delay;
                if (!add_step(cmd, at, n ? n : 8)) LOG("[control] unknown command '%s'\n", cmd);
                else LOG("[control] %s %lu at frame %llu\n", cmd, n ? n : 8, (unsigned long long)at);
            }
        }
    }
    fclose(f);
}
// ---- events
// Which controller the game reads. Every one is open, and a button pressed on one makes it the one read: the first
// one SDL listed was not always the one in the player's hands (a Steam Deck's own controls and a controller plugged
// into it, or Steam Input's virtual controller beside the real one). SDL calls other devices a gamepad as well (a
// Steam Controller's puck, an analog keyboard's mouse interface), which would read as stuck buttons and sticks: so
// every device and every change is logged, and MHGU_PAD=<part of the name, case-insensitive> says which one to use.
// [Controls] Controller picks one of them for this window (two copies of the game on one computer, a controller
// each): only that one is read, its presses alone make it the one in use, and while it isn't connected none is. Each
// controller's value is "<vendor>:<product> <key> <name>", the key from what tells two of one model apart after a
// restart: v<slot> Steam Input's slot for its virtual controller, else s<hash> its serial number (most Bluetooth and
// HIDAPI controllers: PlayStation, Switch), else p<hash> its device path (the USB port it is in), else n<k> the k-th
// open of that model (in the order they were connected).
// Only vendor:product and key are compared: the name is for people (and for the menu's row of one not connected).
static char pick[160];   // the value chosen, "" for Auto
static int pick_gen = -1;
static bool pick_swallow;  // a press chose the controller in the settings menu: it is no press in the menu
static uint32_t fnv1a(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}
// Steam Input's virtual controller (Steam reads the real one, hides it from the game and feeds this one instead).
// SDL gives it the real controller's name and vendor:product; only its GUID still says Valve's virtual gamepad,
// 28de:11ff. It has no serial, and its device path (/dev/input/event<n>) can differ at the next start, but SDL makes
// its player index Steam's slot for it.
static bool steam_virtual_id(SDL_JoystickID id) {
    Uint16 vid = 0, pid = 0;
    SDL_GetJoystickGUIDInfo(SDL_GetJoystickGUIDForID(id), &vid, &pid, NULL, NULL);
    return vid == 0x28de && pid == 0x11ff;
}
static bool pad_steam_virtual(SDL_Gamepad *p) { return steam_virtual_id(SDL_GetGamepadID(p)); }
static void pad_value(SDL_Gamepad *p, char *out, size_t size) {
    SDL_JoystickID id = SDL_GetGamepadID(p);
    Uint16 vid = SDL_GetGamepadVendor(p), pid = SDL_GetGamepadProduct(p);
    const char *serial = SDL_GetGamepadSerial(p), *path = SDL_GetGamepadPath(p), *name = SDL_GetGamepadName(p);
    char key[16];
    int slot = pad_steam_virtual(p) ? SDL_GetGamepadPlayerIndex(p) : -1;
    if (slot >= 0) snprintf(key, sizeof key, "v%d", slot);
    else if (serial && *serial) snprintf(key, sizeof key, "s%08x", fnv1a(serial));
    else if (path && *path) snprintf(key, sizeof key, "p%08x", fnv1a(path));
    else {
        int k = 1;
        for (int i = 0; i < npads; i++) {
            SDL_Gamepad *o = pads[i].pad;
            const char *os = SDL_GetGamepadSerial(o), *op = SDL_GetGamepadPath(o), *on = SDL_GetGamepadName(o);
            if (o != p && SDL_GetGamepadID(o) < id && SDL_GetGamepadVendor(o) == vid && SDL_GetGamepadProduct(o) == pid &&
                !(os && *os) && !(op && *op) && !strcmp(on ? on : "", name ? name : ""))
                k++;
        }
        snprintf(key, sizeof key, "n%d", k);
    }
    int n = snprintf(out, size, "%04x:%04x %s %s", vid, pid, key, name && *name ? name : "Controller");
    for (int i = 0; i < n && i < (int)size; i++)
        if (strchr(";#\r\n", out[i])) out[i] = ' ';  // (one line of the ini, no comment)
}
static size_t controller_id_len(const char *v) {  // "<vendor>:<product> <key>": up to the second space
    const char *s = strchr(v, ' '), *t = s ? strchr(s + 1, ' ') : NULL;
    return t ? (size_t)(t - v) : strlen(v);
}
static bool same_controller(const char *a, const char *b) {
    size_t n = controller_id_len(a);
    return n == controller_id_len(b) && !strncmp(a, b, n);
}
static bool pad_usable(SDL_Gamepad *p) {
    if (!*pick) return true;
    char v[160];
    pad_value(p, v, sizeof v);
    return same_controller(v, pick);
}

// What the settings menu lists (host_input_controllers): rebuilt here as controllers come and go, read on its thread
static SDL_SpinLock pads_lock;
static HostPad pads_listed[MAX_PADS];
static int npads_listed;
static void pads_publish(void) {
    HostPad list[MAX_PADS];
    int n = 0;
    for (int i = 0; i < npads; i++, n++) {
        pad_value(pads[i].pad, list[n].value, sizeof list[n].value);
        const char *name = SDL_GetGamepadName(pads[i].pad);
        int same = 0, before = 0;
        for (int j = 0; j < npads; j++) {
            const char *o = SDL_GetGamepadName(pads[j].pad);
            if (strcmp(o ? o : "", name ? name : "")) continue;
            same++;
            if (SDL_GetGamepadID(pads[j].pad) < SDL_GetGamepadID(pads[i].pad)) before++;
        }
        const char *via = pad_steam_virtual(pads[i].pad) ? " (Steam Input)" : "";  // (named after the real one)
        if (same > 1)
            snprintf(list[n].label, sizeof list[n].label, "%s (%d)%s", name ? name : "Controller", before + 1, via);
        else snprintf(list[n].label, sizeof list[n].label, "%s%s", name ? name : "Controller", via);
        list[n].in_use = pads[i].pad == pad;
    }
    SDL_LockSpinlock(&pads_lock);
    memcpy(pads_listed, list, sizeof list);
    npads_listed = n;
    SDL_UnlockSpinlock(&pads_lock);
}
int host_input_controllers(HostPad *out, int max) {
    SDL_LockSpinlock(&pads_lock);
    int n = npads_listed < max ? npads_listed : max;
    memcpy(out, pads_listed, sizeof *out * (size_t)n);
    SDL_UnlockSpinlock(&pads_lock);
    return n;
}

static void log_pad(SDL_JoystickID id, const char *tag);
// The setting's value now (it changes at the settings menu's Save): the controller in use follows it
static void pick_refresh(void) {
    static char buf[160];
    int gen = config_live_controller(buf, sizeof buf);
    if (gen == pick_gen) return;
    pick_gen = gen;
    snprintf(pick, sizeof pick, "%s", SDL_strcasecmp(buf, "Auto") ? buf : "");
    if (!*pick) {
        LOG("[input] controller: any (Auto)\n");
        if (!pad && npads) pad = pads[0].pad, log_pad(SDL_GetGamepadID(pad), "gamepad in use");
    } else {
        SDL_Gamepad *was = pad;
        pad = NULL;
        for (int i = 0; i < npads && !pad; i++)
            if (pad_usable(pads[i].pad)) pad = pads[i].pad;
        LOG("[input] controller: only %s%s\n", pick, pad ? "" : " (not connected: no controller in use until it is)");
        if (pad && pad != was) log_pad(SDL_GetGamepadID(pad), "gamepad in use (the one chosen in the settings)");
    }
    pads_publish();
}

static bool pad_matches(SDL_JoystickID id) {
    const char *sel = getenv("MHGU_PAD");
    if (!sel || !*sel) return true;
    unsigned vid = 0, pid = 0;  // "28de:1142" matches the ids, anything else part of the name
    if (sscanf(sel, "%4x:%4x", &vid, &pid) == 2)
        return SDL_GetGamepadVendorForID(id) == vid && SDL_GetGamepadProductForID(id) == pid;
    const char *name = SDL_GetGamepadNameForID(id);
    return name && SDL_strcasestr(name, sel);
}

static bool pad_can_rumble(SDL_Gamepad *p) {
    return SDL_GetBooleanProperty(SDL_GetGamepadProperties(p), SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);
}

static void log_pad(SDL_JoystickID id, const char *tag) {
    const char *name = SDL_GetGamepadNameForID(id);
    SDL_Gamepad *open = SDL_GetGamepadFromID(id);  // (rumble is known once it's open; skipped ones aren't)
    LOG("[input] %s: %s (%04x:%04x)%s, SDL mapping %s%s\n", tag, name ? name : "?", SDL_GetGamepadVendorForID(id),
        SDL_GetGamepadProductForID(id), steam_virtual_id(id) ? " via Steam Input" : "",
        SDL_GetGamepadMappingForID(id) ? "known" : "NONE (SDL guesses the buttons)",
        !open ? "" : pad_can_rumble(open) ? ", rumble yes" : ", rumble NO (SDL can't rumble it)");
}

static int find_pad(SDL_JoystickID id) {
    for (int i = 0; i < npads; i++)
        if (SDL_GetGamepadID(pads[i].pad) == id) return i;
    return -1;
}

static void open_pad(SDL_JoystickID id) {
    if (find_pad(id) >= 0) return;
    if (!pad_matches(id)) { log_pad(id, "gamepad skipped (MHGU_PAD)"); return; }
    if (npads == MAX_PADS) { log_pad(id, "gamepad skipped (too many)"); return; }
    SDL_Gamepad *p = SDL_OpenGamepad(id);
    if (!p) { LOG("[input] gamepad %u failed to open: %s\n", (unsigned)id, SDL_GetError()); return; }
    pads[npads].pad = p, pads[npads++].opened_ns = plat_now_ns();
    pick_refresh();
    if (*pick) {
        char v[160];
        pad_value(p, v, sizeof v);
        LOG("[input] gamepad %s: %s\n", pad_usable(p) ? "is the one chosen in the settings" : "is not the one chosen in the settings", v);
        if (pad_usable(p) && pad != p) pad = p, log_pad(id, "gamepad in use (the one chosen in the settings)");
    } else if (!pad) pad = p, log_pad(id, "gamepad in use");
    else log_pad(id, "gamepad open too (a button pressed on it makes it the one in use)");
    pads_publish();
}

// A button pressed on another open controller: that one is read from now on (with a controller chosen in the
// settings, only that one). Not in the first half second after it opened (a device whose buttons read as held sends
// their presses then, and would take over at startup). While the settings menu waits for a press to choose the
// controller, any controller's press is that choice.
static void pad_pressed(SDL_JoystickID id) {
    int i = find_pad(id);
    if (i < 0 || plat_now_ns() - pads[i].opened_ns < 500000000ull) return;
    if (settings_panel_controller_capture()) {
        char v[160];
        pad_value(pads[i].pad, v, sizeof v);
        settings_panel_controller(v);
        pick_swallow = true;
        LOG("[input] chosen in the settings menu: %s\n", v);
        return;
    }
    if (pads[i].pad == pad || !pad_usable(pads[i].pad)) return;
    pad = pads[i].pad;
    log_pad(id, "gamepad in use (a button pressed on it)");
    pads_publish();
}
static bool pad_id_usable(SDL_JoystickID id) {
    int i = find_pad(id);
    return i >= 0 && pad_usable(pads[i].pad);
}

static void close_pad(SDL_JoystickID id) {
    int i = find_pad(id);
    if (i < 0) return;
    bool was = pads[i].pad == pad;
    const char *name = SDL_GetGamepadName(pads[i].pad);  // (its id is gone already: log_pad would find nothing)
    LOG("[input] gamepad removed%s: %s\n", was ? " (it was in use)" : "", name ? name : "?");
    SDL_CloseGamepad(pads[i].pad);
    pads[i] = pads[--npads];
    if (was && *pick) {
        pad = NULL;
        LOG("[input] the controller chosen in the settings is gone: none in use until it is back\n");
    } else if (was) {
        pad = npads ? pads[0].pad : NULL;
        if (pad) log_pad(SDL_GetGamepadID(pad), "gamepad in use");
    }
    pads_publish();
}

static void pick_pad(void) {  // over every controller SDL sees now: those MHGU_PAD allows (all without it), first in use
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    for (int i = 0; i < n; i++) open_pad(ids[i]);
    SDL_free(ids);
}

// While a line of chat is typed the pointer shows, and dragging the box moves it (kept in chat_box.txt)
static bool chat_mouse(const SDL_Event *e) {
    static bool dragging;
    static float last_x, last_y;
    if (!chat_active()) {
        dragging = false;
        return false;
    }
    int w = 0, h = 0;
    SDL_Window *win = ui_window();
    if (win) SDL_GetWindowSize(win, &w, &h);
    if (w <= 0 || h <= 0) return false;
    switch (e->type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e->button.button == SDL_BUTTON_LEFT && chat_in_box(e->button.x / w, e->button.y / h))
            dragging = true, last_x = e->button.x, last_y = e->button.y;
        return true;
    case SDL_EVENT_MOUSE_MOTION:
        if (dragging) {
            chat_move((e->motion.x - last_x) / w, (e->motion.y - last_y) / h);
            last_x = e->motion.x, last_y = e->motion.y;
        }
        return true;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (dragging && e->button.button == SDL_BUTTON_LEFT) {
            dragging = false;
            chat_save_position();
        }
        return true;
    case SDL_EVENT_MOUSE_WHEEL:
        return true;
    }
    return false;
}

// The menu in focus's place in the window. The game's picture is fitted into the window by its shape and centred (as
// forge.c window_to_screen), and its HUD is placed on it by the renderer: on a picture not 16:9, narrowed toward a side
// or flattened toward the top or bottom, a window at a time (nvn/vulkan/exec.c). Where it put this menu comes from the
// renderer itself (menuptr_screen_map: a piece of the menu, where it was laid out and where it ended up); until it has
// one, the menu is taken as centred. Window x = left + layout x * sx, y = top + layout y * sy.
static bool menu_ptr_geometry(SDL_Window *w, float *left, float *top, float *sx, float *sy) {
    int ww = 0, wh = 0;
    if (!w || !SDL_GetWindowSize(w, &ww, &wh) || ww <= 0 || wh <= 0) return false;
    float asp = g_render_aspect > 0 ? g_render_aspect : 16.0f / 9.0f;
    float pw = (float)ww, ph = (float)wh;
    if (pw / ph > asp) pw = ph * asp;
    else ph = pw / asp;
    float m[4];  // (layout -> the picture's 1280 x 720: x' = m[0] x + m[1], y' = m[2] y + m[3])
    if (!menuptr_screen_map(m)) {
        m[0] = asp > 16.0f / 9.0f ? (16.0f / 9.0f) / asp : 1.0f, m[1] = 640.0f * (1.0f - m[0]);
        m[2] = asp < 16.0f / 9.0f ? asp / (16.0f / 9.0f) : 1.0f, m[3] = 360.0f * (1.0f - m[2]);
    }
    *sx = m[0] * pw / 1280.0f, *left = ((float)ww - pw) / 2 + m[1] * pw / 1280.0f;
    *sy = m[2] * ph / 720.0f, *top = ((float)wh - ph) / 2 + m[3] * ph / 720.0f;
    return true;
}
static float menu_ptr_gx = -1, menu_ptr_gy = -1;  // (the last point looked at, in the layout)
static int menu_ptr_hit(float mx, float my) {
    float left, top, sx, sy;
    if (!menu_ptr_geometry(ui_window(), &left, &top, &sx, &sy)) return MENUPTR_NONE;
    menu_ptr_gx = (mx - left) / sx, menu_ptr_gy = (my - top) / sy;
    return menuptr_hit(menu_ptr_gx, menu_ptr_gy);
}
// Skin Tone's slider (character creation): a press on its gradient sets the tone there, and while the button stays down
// the tone follows the pointer sideways (anywhere, not only over the gradient); a double click there also keeps it
// (Confirm), as does a click elsewhere on its panel - B, a right click, drops the change on this screen
static bool menu_ptr_drag;
static bool menu_ptr_slider(float mx, float my, int clicks) {  // (clicks 0: a move)
    float left, top, sx, sy;
    if (!menuptr_slider_open() || !menu_ptr_geometry(ui_window(), &left, &top, &sx, &sy)) return false;
    float x = (mx - left) / sx, y = (my - top) / sy;
    if (clicks) {
        menu_ptr_drag = menuptr_slider_hit(x, y);
        if (!menu_ptr_drag && menuptr_slider_panel(x, y)) host_input_press("A", 12);
    }
    if (menu_ptr_drag) menuptr_slider_set(x, clicks >= 2);
    return true;
}
static void menu_ptr_move(float mx, float my) {
    if (!menu_ptr_live) {  // (a controller's menu: the pointer stays away until the mouse itself moves)
        if (!menu_ptr_anchored) {
            menu_ptr_anchored = true, menu_ptr_ax = mx, menu_ptr_ay = my;
            return;
        }
        float dx = mx - menu_ptr_ax, dy = my - menu_ptr_ay;
        if (dx * dx + dy * dy < MENU_PTR_WAKE_PX * MENU_PTR_WAKE_PX) return;
        menu_ptr_live = true;
    }
    if (menu_ptr_slider(mx, my, 0)) return;
    static uint64_t menu_id;  // (another menu in focus: the pointer is over none of its cells yet)
    uint64_t id = menuptr_menu_id();
    if (id != menu_id) menu_id = id, menu_ptr_hover = MENUPTR_NONE;
    int hit = menu_ptr_hit(mx, my);
    if (hit >= 0 && hit != menu_ptr_hover) menuptr_select_at(hit, false, menu_ptr_gx, menu_ptr_gy);
    menu_ptr_hover = hit;
}
static void menu_ptr_click(int btn, float mx, float my, int clicks) {
    menu_ptr_live = true;
    if (btn != SDL_BUTTON_LEFT && act_enabled() && act_profile()->menus) {
        // (the menus' bindings have the other buttons: right click is MenuCancel by default, or what it was bound to - the
        // item box's sort on MenuX. Held as a captured mouse's are, and kept for one sample however short the click)
        mouse_held |= 1u << btn, mouse_clicked |= 1u << btn;
        return;
    }
    if (btn == SDL_BUTTON_RIGHT) {
        host_input_press("B", 12);  // (Cancel: back, or the menu closed)
        return;
    }
    if (btn != SDL_BUTTON_LEFT) return;
    if (menu_ptr_slider(mx, my, clicks > 0 ? clicks : 1)) return;
    int hit = menu_ptr_hit(mx, my);
    if (hit >= 0) menuptr_select_at(hit, true, menu_ptr_gx, menu_ptr_gy), menu_lmb_down = true;
    else if (hit == MENUPTR_PAGE_LEFT) host_input_press("LEFT", 12);
    else if (hit == MENUPTR_PAGE_RIGHT) host_input_press("RIGHT", 12);
    // (a screen of a hunt's menu with no known cells - an option being changed in Options, Quest Info..., a "how many?"
    // count or a message waiting for Confirm: the click is Confirm there, as a right click is Cancel; a click beside a
    // known menu's rows still does nothing)
    else if (!menuptr_open() || menuptr_click_confirms()) host_input_press("A", 12), menu_lmb_down = menu_a_hold = true;
}
static void menu_ptr_wheel(int n) {  // (n > 0 up: a menu of pages turns to the previous one; else the row above)
    if (menuptr_slider_open()) return menuptr_slider_step(n > 0 ? 1 : -1);  // (Skin Tone: a tone a notch)
    if (menuptr_spinner_open()) return menuptr_spinner_step(n);  // (a "how many?": the count, up or down a notch)
    if (menuptr_pages() > 1) return menuptr_page_turn(n > 0 ? -1 : 1);
    int cell = menuptr_row(), cells = menuptr_rows(), cols = menuptr_cols();
    if (cell < 0 || cells <= 0) return;
    int to = cell - n * cols;
    if (to < 0 || to >= cells) to = to < 0 ? cell % cols : cells - 1;
    menuptr_select(to, false);
}

static volatile int g_last_dev = -1;  // the device a button was last pressed on: 0 controller, 1 keyboard and mouse
// A touch screen's tap as SDL passes it on: a left click of SDL_TOUCH_MOUSEID (a Steam Deck's screen, a phone's). It
// points at a menu, captures the mouse as a click does, and a finger dragged turns the captured camera, but a tap never
// holds a button: a finger on the Deck's screen held X (Mouse Left's default), and the controller's X presses meanwhile were
// no presses - for good when its release went missing (issue #470). Under gamescope the taps can come as a real mouse
// instead: [Mouse] MouseInput = Off for those.
static bool touch_mouse(const SDL_Event *e) {
    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN || e->type == SDL_EVENT_MOUSE_BUTTON_UP) return e->button.which == SDL_TOUCH_MOUSEID;
    return e->type == SDL_EVENT_MOUSE_MOTION && e->motion.which == SDL_TOUCH_MOUSEID;
}
void host_input_event(const SDL_Event *e) {
    bool touch = touch_mouse(e), mouse_on = config_live_mouse_input();
    if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        pad_pressed(e->gbutton.which);
        if (pad_id_usable(e->gbutton.which)) g_last_dev = 0, menu_ptr_idle();  // (not another window's controller)
    } else if (e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION && (e->gaxis.value > 16000 || e->gaxis.value < -16000) &&
               pad_id_usable(e->gaxis.which))
        menu_ptr_idle();
    else if ((e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat) || (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && !touch && mouse_on))
        g_last_dev = 1;  // (a tap is no keyboard and mouse: the controller's prompts stay)
    if (e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_KEY_UP) {
        if (e->key.scancode < SDL_SCANCODE_COUNT) ui_keys[e->key.scancode] = e->type == SDL_EVENT_KEY_DOWN;
    } else if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) ui_mouse |= 1u << e->button.button;
    else if (e->type == SDL_EVENT_MOUSE_BUTTON_UP) ui_mouse &= ~(1u << e->button.button);
    else if (e->type == SDL_EVENT_MOUSE_WHEEL && e->wheel.integer_y) ui_wheel_until[e->wheel.integer_y > 0 ? 0 : 1] = plat_now_ns() + 150000000ull;
    else if (e->type == SDL_EVENT_WINDOW_FOCUS_LOST) memset(ui_keys, 0, sizeof ui_keys), ui_mouse = 0;
    // (a release lets go whoever takes the event below: one lost there held that button - Mouse Left's X - until Forge's
    // menu opened)
    if (e->type == SDL_EVENT_MOUSE_BUTTON_UP && e->button.button >= 1 && e->button.button <= SDL_BUTTON_X2)
        mouse_held &= ~(1u << e->button.button);
    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) {  // (the log: each device's first click, a touch screen's or a mouse's)
        static SDL_MouseID seen[8];
        static int nseen;
        bool known = false;
        for (int i = 0; i < nseen && !known; i++) known = seen[i] == e->button.which;
        if (!known && nseen < 8) {
            seen[nseen++] = e->button.which;
            LOG("[input] first click from mouse %u%s\n", (unsigned)e->button.which,
                touch ? " (a touch screen: never a button held)" : "");
        }
    }
    mods_mouse_event(e);  // (the mouse for mods: every event, whoever takes it)
    mods_key_event(e);
    if (overlay_event(e)) return;  // (Forge's menu open: keyboard and mouse are its)
    if (chat_mouse(e)) return;  // (typing a line of chat: the mouse drags its box)
    if (textinput_event(e)) return;  // (typing into a text entry: not controller buttons)
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP:
        if (e->key.scancode < SDL_SCANCODE_COUNT) keys[e->key.scancode] = e->type == SDL_EVENT_KEY_DOWN;
        if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat) {  // F12: screenshot, Shift+F12: 8 consecutive frames (run\shots\), F11: windowed <-> full screen
            static int nshot;
            uint64_t t = (uint64_t)time(NULL);
            if ((e->key.scancode == SDL_SCANCODE_RETURN || e->key.scancode == SDL_SCANCODE_KP_ENTER) && (e->key.mod & SDL_KMOD_ALT)) {
                keys[e->key.scancode] = false;  // (Alt+Enter: windowed <-> full screen, not a button press)
                keys[SDL_SCANCODE_LALT] = keys[SDL_SCANCODE_RALT] = false;
                ui_toggle_fullscreen();
            } else if ((int)e->key.scancode == config_live_pause_key() && config_live_pause_key()) {
                keys[e->key.scancode] = false;
                pause_toggle();  // (Pause/Suspend: runtime/pause.h)
            } else if ((e->key.scancode == SDL_SCANCODE_ESCAPE || e->key.scancode == SDL_SCANCODE_RETURN ||
                        e->key.scancode == SDL_SCANCODE_KP_ENTER) && pause_wanted() && pause_resume()) {
                keys[e->key.scancode] = false;  // (Esc and Enter resume a pause, and do nothing else)
            } else if ((int)e->key.scancode == config_live_chat_key() && config_live_chat_key()) {
                keys[e->key.scancode] = false;
                chat_open();  // (a line to type, sent as chat: runtime/hle/chat.c)
            } else if (e->key.scancode == SDL_SCANCODE_ESCAPE) {
                if (mouse_grab || mouse_captured) LOG("[input] mouse released\n");
                mouse_grab = false, mouse_released = true;
            } else if (e->key.scancode == SDL_SCANCODE_F12 && !(e->key.mod & SDL_KMOD_SHIFT)) {
                g_shot_notify = true;
                snprintf(g_shot_request, sizeof g_shot_request, "shots/shot_%llu_%d.png", (unsigned long long)t, nshot++);
            } else if (e->key.scancode == SDL_SCANCODE_F11) {
                ui_toggle_fullscreen();
            } else if (e->key.scancode == SDL_SCANCODE_F12) {
                snprintf(g_burst_name, sizeof g_burst_name, "burst_%llu_%d", (unsigned long long)t, nshot++);
                g_burst_index = 0;
                g_burst_left = 8;
            } else if (e->key.scancode == SDL_SCANCODE_F10) {
                g_dump_request = 2;  // (debug) every render pass of the next 2 frames, as "dump 2"
            } else if (e->key.scancode == SDL_SCANCODE_F7) {  // MSAA off / 2x / 4x / 8x (to compare; the settings set it)
                void vk_cycle_msaa(void);
                vk_cycle_msaa();
            } else if (e->key.scancode == SDL_SCANCODE_F8) {  // (debug) shadow-pass scissors: as set / none / mirrored
                extern volatile int g_shadow_scissor_mode;
                g_shadow_scissor_mode = (g_shadow_scissor_mode + 1) % 3;
                LOG("[input] F8: shadow scissor mode %d\n", g_shadow_scissor_mode);
            } else if (e->key.scancode == SDL_SCANCODE_F9) {  // (debug) colour clears: vkCmdClearAttachments <-> draws
                extern volatile int g_clear_draw;
                g_clear_draw = g_clear_draw > 0 ? 0 : 1;
                LOG("[input] F9: colour clears as %s\n", g_clear_draw ? "draws" : "vkCmdClearAttachments");
            }
        }
        break;
    case SDL_EVENT_MOUSE_MOTION:
        // (only a captured mouse: the hunt camera's counts, elsewhere the right stick. A free pointer moves nothing: the
        // game's menus can't be pointed at, so a pointer passing over the window must not turn the stick; a menu whose rows
        // are known is the exception: it selects the row under it)
        if (!mouse_on) break;  // ([Mouse] MouseInput = Off. A finger dragged still turns a captured camera)
        if (mouse_captured) mouse_dx += e->motion.xrel, mouse_dy += e->motion.yrel;
        else if (menu_ptr) menu_ptr_move(e->motion.x, e->motion.y);
        break;
    case SDL_EVENT_MOUSE_WHEEL: {  // (what [Keybinds] says: by default the item bar)
        int n = mouse_on ? wheel_notches(e) : 0;
        if (mouse_captured && n) wheel_turn(n);
        else if (menu_ptr && n) menu_ptr_wheel(n);
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: {
        int btn = e->button.button;
        if (btn < 1 || btn > SDL_BUTTON_X2) break;
        if (!e->button.down) {
            mouse_held &= ~(1u << btn);
            if (btn == SDL_BUTTON_LEFT) menu_ptr_drag = menu_lmb_down = menu_a_hold = false;
        } else if (!mouse_on || host_input_mouse_free()) {
            break;  // ([Mouse] MouseInput = Off; a mod's free pointer: the click is the mod's only)
        } else if (menu_ptr && !mouse_captured) {
            menu_ptr_click(btn, e->button.x, e->button.y, e->button.clicks);  // (the menu's: not a capture, not a button)
        } else if (!mouse_captured && !mouse_no_capture) {  // (the click that captures the mouse is not a button press)
            if (!mouse_grab) LOG("[input] capturing the mouse\n");
            mouse_grab = true, mouse_released = false;
        } else if (touch) {
            break;  // (a tap: never a button held - touch_mouse. Its capture above lets a finger turn the camera)
        } else {
            mouse_held |= 1u << btn;
        }
        break;
    }
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        memset(keys, 0, sizeof keys);
        mouse_held = 0, mouse_grab = false, mouse_released = true;
        menu_lmb_down = menu_a_hold = false;
        config_window_focus(false);  // ([Audio] MuteInBackground)
        if (config_editable().mute_in_background) LOG("[input] window in the background: sound muted\n");
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        config_window_focus(true);
        if (config_editable().mute_in_background) LOG("[input] window focused: sound back\n");
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
        open_pad(e->gdevice.which);
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        close_pad(e->gdevice.which);
        break;
    }
}

static int32_t clamp_axis(int v) { return v < -32767 ? -32767 : v > 32767 ? 32767 : v; }

// Capture or release the mouse as wanted, and give its movement to the hunt camera or the right stick.
void host_input_mouse_status(void) {
    LOG("[mouse] hunt camera %d, hunt menu %d, captured %d, grab %d, released %d\n", mousecam_active(),
        input_view_hunt_menu_open(), mouse_captured, mouse_grab, mouse_released);
    MenuGeom g;
    float m[4] = {0};
    bool mapped = menuptr_screen_map(m);
    if (menuptr_geometry(&g))
        LOG("[mouse] menu %08x: cell %d of %d, %d columns, pages %d; first %.0f,%.0f %.0fx%.0f step %+.0f,%+.0f column %+.0f,%+.0f; "
            "pointer mode %d; map %s %.3f %+.1f %.3f %+.1f\n", g.lr, menuptr_row(), menuptr_rows(), menuptr_cols(), menuptr_pages(), g.x,
            g.y, g.w, g.h, g.dx, g.dy, g.cdx, g.cdy, menu_ptr, mapped ? "renderer" : "none", m[0], m[1], m[2], m[3]);
    else LOG("[mouse] no menu for the pointer (slider %d), pointer mode %d\n", menuptr_slider_open(), menu_ptr);
}

static void mouse_update(int *rx, int *ry) {
    // (Forge's menu, the chat box, a mod's free pointer: the pointer is theirs)
    // A click captures the mouse anywhere and Esc lets it go (MouseCapture = Click, the default). With MouseCapture = Hunt
    // it is also captured by itself while the hunt camera is the mouse's, and let go again when that camera stops (the
    // hunt's pause menu, a cutscene, the hunt over) unless a click captured it.
    static uint64_t cam_seen_ns;
    uint64_t now0 = plat_now_ns();
    if (mousecam_active()) cam_seen_ns = now0;
    else if (mouse_released && now0 - cam_seen_ns > 500000000ull) mouse_released = false;  // (the hunt is over)
    bool hunt = mousecam_active() || now0 - cam_seen_ns < 400000000ull;
    if (!hunt) input_view_hunt_menu_reset();  // (a new hunt starts with no menu)
    bool hunt_menu = hunt && input_view_hunt_menu_open();  // the hunt's pause menu: no automatic capture meanwhile
    bool auto_cap = config_live_mouse_capture() == MOUSE_CAPTURE_HUNT && mousecam_active() && !hunt_menu && !mouse_released && !mouse_no_capture;
    if (auto_cap && !mouse_captured && !mouse_grab) LOG("[input] capturing the mouse (a hunt)\n");
    // A menu whose rows are known: the mouse is let go while it is open (menu_ptr), and in a hunt also while a screen it
    // opened is (Quest Info, the pouch...: the hunt's pause handler is still stopped; a right click is Cancel there). A mouse
    // that was captured as the menu opened is the one in use: the pointer is put on the selected row and shown;
    // otherwise it shows once it moves.
    static bool menu_tree;
    if (menuptr_open()) menu_tree = true;
    else if (!input_view_hunt_menu_open()) menu_tree = false;
    // ([Mouse] MenuMouse = Off: never - the mouse stays the camera / right stick and its clicks the keybinds' buttons)
    // ([Mouse] MouseInput = Off: nothing - no pointer, no capture, no button held)
    bool mouse_on = config_live_mouse_input();
    if (!mouse_on) mouse_held = 0, mouse_grab = false;
    bool menu = mouse_on && menu_tree && config_live_menu_mouse() && !overlay_menu_open() && !chat_active() && !host_input_mouse_free();
    // (a mouse captured with a controller in use - MouseCapture = Hunt, or a click long ago - is not the one in use)
    if (menu && !menu_ptr) menu_ptr_idle(), menu_ptr_live = menu_ptr_warp = mouse_captured && host_input_last_device() == 1;
    if (!menu) menu_ptr_idle(), menu_ptr_warp = false;
    menu_ptr = menu;
    bool want = (mouse_grab || auto_cap) && mouse_on && !menu && !overlay_menu_open() && !chat_active() && !host_input_mouse_free();
    SDL_Window *w = ui_window();
    if (want != mouse_captured && w) {
        if (SDL_SetWindowRelativeMouseMode(w, want) || !want) {
            mouse_captured = want;
        } else {
            LOG("[input] mouse capture failed: %s (no mouse look; clicks are buttons)\n", SDL_GetError());
            mouse_grab = false, mouse_no_capture = true;
        }
        mouse_dx = mouse_dy = 0;
    }
    if (menu_ptr_warp && !mouse_captured && w) {
        int row = menuptr_row();
        float x, y, left, top, sx, sy;
        MenuGeom g;
        menuptr_row_centre(row < 0 ? 0 : row, &x, &y);
        // (a menu with no cells - Skin Tone's slider - leaves the pointer where it was)
        if (menuptr_geometry(&g) && menu_ptr_geometry(w, &left, &top, &sx, &sy)) SDL_WarpMouseInWindow(w, left + x * sx, top + y * sy);
        menu_ptr_warp = false;
    }
    // The pointer is shown while the chat box can be dragged, a mod has the mouse free or the menu's pointer is in use
    // (and Forge's menu shows its own: runtime/overlay.cpp). Otherwise a menu with the pointer hides it, windowed too (a
    // controller's menu shows none until the mouse moves), and full screen hides it everywhere (runtime/ui.c).
    bool show = chat_active() || host_input_mouse_free() || (menu_ptr && menu_ptr_live);
    if (w) {
        bool visible = show || overlay_menu_open() || (!menu_ptr && !(SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN));
        if (visible != SDL_CursorVisible()) visible ? SDL_ShowCursor() : SDL_HideCursor();
    }
    static uint64_t last;
    static float vx, vy;  // the speed, smoothed: counts a second
    uint64_t now = plat_now_ns();
    float dt = last ? (float)(now - last) * 1e-9f : 0.0f;
    last = now;
    if (dt > 0.1f) dt = 0.1f;
    if (now < test_until) {
        mouse_dx += test_vx * dt, mouse_dy += test_vy * dt;
        SDL_LockSpinlock(&mods_lock);  // (mods see it too)
        mods_mouse.dx += test_vx * dt, mods_mouse.dy += test_vy * dt;
        SDL_UnlockSpinlock(&mods_lock);
    }
    if (mousecam_active()) {  // (the hunt camera turns by the counts themselves)
        if (mouse_dx != 0 || mouse_dy != 0) mousecam_add(mouse_dx, mouse_dy);
        mouse_dx = mouse_dy = vx = vy = 0;
        return;
    }
    if (dt > 0.0f) {
        float a = 1.0f - expf(-dt / MOUSE_SMOOTH_S);
        vx += (mouse_dx / dt - vx) * a, vy += (mouse_dy / dt - vy) * a;
    }
    mouse_dx = mouse_dy = 0;
    if (!mouse_captured && now >= test_until) vx = vy = 0;  // (let go while moving: the stick stops at once)
    float s = config_live_mouse_sensitivity() / MOUSE_FULL_SPEED;
    float x = vx * s, y = -vy * s;  // (the mouse's y is down, the stick's up)
    float m = sqrtf(x * x + y * y);
    if (m < 0.02f) return;
    float t = (MOUSE_DEADZONE + (1.0f - MOUSE_DEADZONE) * (m > 1.0f ? 1.0f : m)) / m;
    *rx += (int)(x * t * 32767.0f), *ry += (int)(y * t * 32767.0f);
}

// The game's rumble (input_rumble) to the controller. It starts and stops at once; in between a new strength goes out
// only when a motor moved by RUMBLE_STEP, at most every RUMBLE_CHANGE_NS (twice that on a wireless controller). The
// game sends a value every 5 ms and a roar's changes nearly every time, while each new strength is an output report
// that SDL's rumble thread writes holding the controller (HIDAPI: DualSense, DualShock 4...): its input is not read
// meanwhile, and a Bluetooth write is slow. A new strength every 16 ms left the sticks stale and lost button presses
// for the whole roar. Renewed while it lasts with the strength last sent (SDL sends no report for the same strength:
// only its stop time moves).
#define RUMBLE_STEP 0x0C00            // (of 0xFFFF: ~5%; the DualSense's motors take 8 bits)
#define RUMBLE_CHANGE_NS 50000000ull
// The game sends its rumble every 5 ms while its vibration thread runs (each target, zero too). A strength it stopped
// sending is dropped after RUMBLE_STALE_NS: else a rumble the game never sent a zero for runs on (issue 520, a roar
// cut short), and so does one left when the game is held (paused, in the background).
#define RUMBLE_STALE_NS 250000000ull

#ifdef __ANDROID__
// Android: the device's own vibrator for a controller SDL can't rumble. SDL's Android backend rumbles a controller only
// when InputDevice.getVibratorManager() lists a motor for it, and handhelds' built-in pads (AYN Odin / Thor, Retroid...)
// list none: their motors are the system vibrator, which SDL's haptic subsystem has as "VIBRATOR_SERVICE" (Java's
// SDLHapticHandler; one strength, as Vibrator.vibrate's amplitude). Opened the first time it's needed. A phone with a
// controller that has no motors vibrates itself then.
static SDL_Haptic *device_vibrator(void) {
    static bool tried;
    static SDL_Haptic *vib;
    if (tried) return vib;
    tried = true;
    if (!SDL_InitSubSystem(SDL_INIT_HAPTIC)) {
        LOG("[input] device vibrator: SDL haptics won't start: %s\n", SDL_GetError());
        return NULL;
    }
    int n = 0;
    SDL_HapticID *ids = SDL_GetHaptics(&n);
    for (int i = 0; i < n && !vib; i++) {
        SDL_Haptic *h = SDL_OpenHaptic(ids[i]);
        if (h && SDL_InitHapticRumble(h)) vib = h;
        else if (h) SDL_CloseHaptic(h);
    }
    SDL_free(ids);
    if (vib) LOG("[input] device vibrator: %s, rumble for controllers without their own\n", SDL_GetHapticName(vib));
    else LOG("[input] device vibrator: none (%d haptic device(s))\n", n);
    return vib;
}
#endif

static void rumble_update(void) {
    static uint32_t sent, peak, sends;
    static uint64_t sent_ns, on_ns;
    static SDL_Gamepad *sent_pad;
    static bool wireless, failed_logged, stale;
    static SDL_Haptic *vib;  // (Android: the device's vibrator stands in for this controller's motors)
    uint32_t v = input_rumble();
    uint64_t at = input_rumble_ns(), now = plat_now_ns();  // (in that order: a newer `at` than `now` would wrap)
    if (v && now - at >= RUMBLE_STALE_NS) {
        if (!stale) LOG("[input] rumble: the game stopped sending (low %u high %u), motors off\n", v >> 16, v & 0xFFFF);
        stale = true, v = 0;
    } else if (v) {
        stale = false;
    }
    if (v && !on_ns) on_ns = now, peak = 0, sends = 0;  // (the log: each rumble's length, strongest motor values, reports)
    if (v) peak = ((v >> 16) > (peak >> 16) ? v & 0xFFFF0000u : peak & 0xFFFF0000u) | ((v & 0xFFFF) > (peak & 0xFFFF) ? v & 0xFFFF : peak & 0xFFFF);
    if (!v && on_ns) {
        LOG("[input] rumble %.0f ms, low %u high %u, %u strength(s) sent%s\n", (now - on_ns) / 1e6, peak >> 16, peak & 0xFFFF,
            sends, !pad ? " (no controller)" : vib ? " (device vibrator)" : wireless ? " (wireless)" : "");
        on_ns = 0;
    }
    if (!pad) {
        if (vib && sent) SDL_StopHapticRumble(vib);
        sent_pad = NULL, vib = NULL;
        return;
    }
    if (pad != sent_pad) {
        if (vib && sent) SDL_StopHapticRumble(vib);
        sent = 0, sent_pad = pad, wireless = SDL_GetGamepadConnectionState(pad) == SDL_JOYSTICK_CONNECTION_WIRELESS;
        vib = NULL;
#ifdef __ANDROID__
        if (!pad_can_rumble(pad)) vib = device_vibrator();
#endif
    }
    bool change;
    if (!v || !sent) {
        change = v != sent;  // (start, stop)
    } else {
        int dl = abs((int)(v >> 16) - (int)(sent >> 16)), dh = abs((int)(v & 0xFFFF) - (int)(sent & 0xFFFF));
        change = (dl >= RUMBLE_STEP || dh >= RUMBLE_STEP) && now - sent_ns >= RUMBLE_CHANGE_NS * (wireless ? 2 : 1);
    }
    // (the vibrator less often, for longer: each call restarts Android's one-shot vibration, a stutter on some motors)
    bool renew = v && now - sent_ns >= (vib ? 500000000ull : 100000000ull);
    if (!change && !renew) return;
    uint32_t out = change ? v : sent;
    if (vib) {  // (one motor: the stronger of the two)
        uint32_t m = (out >> 16) > (out & 0xFFFF) ? out >> 16 : out & 0xFFFF;
        if (m) SDL_PlayHapticRumble(vib, m / 65535.0f, 1000);
        else SDL_StopHapticRumble(vib);
    } else if (!SDL_RumbleGamepad(pad, (Uint16)(out >> 16), (Uint16)out, out ? 200 : 0) && !failed_logged) {
        failed_logged = true;  // (once a run: it fails the same way every 5 ms)
        LOG("[input] rumble not sent: %s\n", SDL_GetError());
    }
    if (change && v) sends++;
    sent = out, sent_ns = now;
}

// ---- game actions (runtime/actions.h): the host's keys, mouse and controller as the sampler asks for them
static const SDL_GamepadButton face_sdl[4] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST,
                                              SDL_GAMEPAD_BUTTON_NORTH};
// The Switch button the controller's face button at a position presses (the settings' FaceButtons; as the loop in
// host_input_update does)
static int face_switch_button(int i) {
    static const int switch_at[4] = {BTN_B, BTN_A, BTN_Y, BTN_X}, xbox_at[4] = {BTN_A, BTN_B, BTN_X, BTN_Y};
    if (config_live_face_buttons() == FACE_LABEL && pad) {
        switch (SDL_GetGamepadButtonLabel(pad, face_sdl[i])) {
        case SDL_GAMEPAD_BUTTON_LABEL_A: return BTN_A;
        case SDL_GAMEPAD_BUTTON_LABEL_B: return BTN_B;
        case SDL_GAMEPAD_BUTTON_LABEL_X: return BTN_X;
        case SDL_GAMEPAD_BUTTON_LABEL_Y: return BTN_Y;
        default: return xbox_at[i];
        }
    }
    return switch_at[i];
}
static bool act_phys_held(void *user, int code) {
    (void)user;
    if (code > 0 && code < SDL_SCANCODE_COUNT) return keys[code];
    if (code > KEY_MOUSE && code <= KEY_MOUSE + SDL_BUTTON_X2) return (mouse_held | mouse_clicked) >> (code - KEY_MOUSE) & 1;
    if (code == KEY_WHEEL_UP || code == KEY_WHEEL_DOWN) {
        uint64_t now = plat_now_ns();
        return now < wheel_until[code - KEY_WHEEL_UP] || now < act_wheel_until[code - KEY_WHEEL_UP];
    }
    if (code >= ACT_PAD && code < ACT_PAD + 0x80 && pad) {
        if (code == ACT_PAD_LT) return SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 8000;
        if (code == ACT_PAD_RT) return SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 8000;
        return SDL_GetGamepadButton(pad, (SDL_GamepadButton)(code - ACT_PAD));
    }
    return false;
}
// What Tier 0 reads for a Switch button: the controller's buttons (dev 0), the [Keybinds] keys and buttons (dev 1)
static int act_sw_sources(void *user, int btn, int dev, int *out, int max) {
    (void)user;
    int n = 0;
    if (dev == 0) {
        static const struct { int btn; int code; } fixed[] = {
            {BTN_L, ACT_PAD + SDL_GAMEPAD_BUTTON_LEFT_SHOULDER}, {BTN_R, ACT_PAD + SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
            {BTN_PLUS, ACT_PAD + SDL_GAMEPAD_BUTTON_START}, {BTN_MINUS, ACT_PAD + SDL_GAMEPAD_BUTTON_BACK},
            {BTN_UP, ACT_PAD + SDL_GAMEPAD_BUTTON_DPAD_UP}, {BTN_DOWN, ACT_PAD + SDL_GAMEPAD_BUTTON_DPAD_DOWN},
            {BTN_LEFT, ACT_PAD + SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {BTN_RIGHT, ACT_PAD + SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
            {BTN_LSTICK, ACT_PAD + SDL_GAMEPAD_BUTTON_LEFT_STICK}, {BTN_RSTICK, ACT_PAD + SDL_GAMEPAD_BUTTON_RIGHT_STICK},
            {BTN_ZL, ACT_PAD_LT}, {BTN_ZR, ACT_PAD_RT},
        };
        for (unsigned i = 0; i < sizeof fixed / sizeof *fixed && n < max; i++)
            if (fixed[i].btn == btn) out[n++] = fixed[i].code;
        for (int i = 0; i < 4 && n < max; i++)
            if (btn <= BTN_Y && face_switch_button(i) == btn) out[n++] = ACT_PAD + face_sdl[i];
    } else {
        for (int i = 0; i < BINDS; i++)
            if (bind_buttons[i] == btn)
                for (int k = 0; k < BIND_KEYS && n < max; k++)
                    if (config_live_bind(i, k) > 0) out[n++] = config_live_bind(i, k);
    }
    return n;
}
// The settings menu is choosing a controller input for a game action (settings_panel_pad_capture): the next button or
// trigger that goes down goes to it. What is down as the choice starts (the press that opened it, a trigger that rests
// half way) does not count until it was let go. SDL's extra buttons (paddles, guide, touchpad, misc) are here too: they
// belong to the Game actions layer only, never to the Switch bitmask host_input_update builds.
#define PAD_EXTRA_BUTTONS                                                                                              \
    ACT_PAD + SDL_GAMEPAD_BUTTON_GUIDE, ACT_PAD + SDL_GAMEPAD_BUTTON_MISC1,                                            \
        ACT_PAD + SDL_GAMEPAD_BUTTON_TOUCHPAD, ACT_PAD + SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1,                             \
        ACT_PAD + SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, ACT_PAD + SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2,                         \
        ACT_PAD + SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, ACT_PAD + SDL_GAMEPAD_BUTTON_MISC2,                                 \
        ACT_PAD + SDL_GAMEPAD_BUTTON_MISC3, ACT_PAD + SDL_GAMEPAD_BUTTON_MISC4, ACT_PAD + SDL_GAMEPAD_BUTTON_MISC5,    \
        ACT_PAD + SDL_GAMEPAD_BUTTON_MISC6
static const int pad_capture_codes[] = {ACT_PAD + SDL_GAMEPAD_BUTTON_SOUTH, ACT_PAD + SDL_GAMEPAD_BUTTON_EAST,
                                        ACT_PAD + SDL_GAMEPAD_BUTTON_WEST, ACT_PAD + SDL_GAMEPAD_BUTTON_NORTH,
                                        ACT_PAD + SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, ACT_PAD + SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
                                        ACT_PAD_LT, ACT_PAD_RT, ACT_PAD + SDL_GAMEPAD_BUTTON_LEFT_STICK,
                                        ACT_PAD + SDL_GAMEPAD_BUTTON_RIGHT_STICK, ACT_PAD + SDL_GAMEPAD_BUTTON_DPAD_UP,
                                        ACT_PAD + SDL_GAMEPAD_BUTTON_DPAD_DOWN, ACT_PAD + SDL_GAMEPAD_BUTTON_DPAD_LEFT,
                                        ACT_PAD + SDL_GAMEPAD_BUTTON_DPAD_RIGHT, ACT_PAD + SDL_GAMEPAD_BUTTON_START,
                                        ACT_PAD + SDL_GAMEPAD_BUTTON_BACK, PAD_EXTRA_BUTTONS};
#define PAD_CAPTURE_N ((int)(sizeof pad_capture_codes / sizeof *pad_capture_codes))
// Held, and no touch sensor (a Steam Controller's grips, a Steam Deck's sticks): those are down for as long as the
// controller is in the hands, so the settings menu would wait for their release forever, and a touch would be taken for
// the button chosen. (A binding written in the ini, pad:misc5, still reads them.)
static bool pad_press_held(int code) {
    return act_phys_held(NULL, code) &&
           !(pad && act_pad_touch_sensor(code, SDL_GetGamepadVendor(pad), SDL_GetGamepadProduct(pad)));
}
static bool pad_any_held(void) {
    for (int i = 0; i < PAD_CAPTURE_N; i++)
        if (pad_press_held(pad_capture_codes[i])) return true;
    return false;
}
static int pad_capture_poll(bool capturing) {
    static bool was[PAD_CAPTURE_N], started;
    if (!capturing) return started = false, 0;
    int pressed = 0;
    for (int i = 0; i < PAD_CAPTURE_N; i++) {
        bool held = pad_press_held(pad_capture_codes[i]);
        if (started && held && !was[i] && !pressed) pressed = pad_capture_codes[i];
        was[i] = held;
    }
    started = true;
    return pressed;
}

// For the settings menu's Game actions screen: which scheme to show first, and what Tier 0 reads for a Switch button
int host_input_last_device(void) { return g_last_dev >= 0 ? g_last_dev : pad ? 0 : 1; }
int host_input_sw_sources(int btn, int dev, int *out, int max) { return act_sw_sources(NULL, btn, dev, out, max); }
// The inputs that are down right now, for the settings menu's drawing of the controller or the keyboard (it lights them):
// SDL scancodes, KEY_MOUSE + button, the wheel while a notch is a press, and ACT_PAD + the controller's buttons
int host_input_held(int *out, int max) {
    int n = 0;
    static const int pad_codes[] = {
        ACT_PAD + SDL_GAMEPAD_BUTTON_SOUTH, ACT_PAD + SDL_GAMEPAD_BUTTON_EAST, ACT_PAD + SDL_GAMEPAD_BUTTON_WEST,
        ACT_PAD + SDL_GAMEPAD_BUTTON_NORTH, ACT_PAD + SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, ACT_PAD + SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
        ACT_PAD_LT, ACT_PAD_RT, ACT_PAD + SDL_GAMEPAD_BUTTON_LEFT_STICK, ACT_PAD + SDL_GAMEPAD_BUTTON_RIGHT_STICK,
        ACT_PAD + SDL_GAMEPAD_BUTTON_DPAD_UP, ACT_PAD + SDL_GAMEPAD_BUTTON_DPAD_DOWN, ACT_PAD + SDL_GAMEPAD_BUTTON_DPAD_LEFT,
        ACT_PAD + SDL_GAMEPAD_BUTTON_DPAD_RIGHT, ACT_PAD + SDL_GAMEPAD_BUTTON_START, ACT_PAD + SDL_GAMEPAD_BUTTON_BACK,
        PAD_EXTRA_BUTTONS};
    for (int i = 0; i < (int)(sizeof pad_codes / sizeof *pad_codes) && n < max; i++)
        if (pad_press_held(pad_codes[i])) out[n++] = pad_codes[i];
    for (int sc = 1; sc < SDL_SCANCODE_COUNT && n < max; sc++)
        if (ui_keys[sc]) out[n++] = sc;
    for (int b = 1; b <= SDL_BUTTON_X2 && n < max; b++)
        if (ui_mouse >> b & 1) out[n++] = KEY_MOUSE + b;
    for (int w = 0; w < 2 && n < max; w++)
        if (plat_now_ns() < ui_wheel_until[w]) out[n++] = KEY_WHEEL_UP + w;
    return n;
}
#undef PAD_EXTRA_BUTTONS

static void act_update(uint64_t b, uint64_t script_b, bool suppress) {
    if (!act_enabled()) return;
    act_wheel_step();
    ActHost h = {NULL, act_phys_held, act_sw_sources, b, script_b, suppress, input_view_dash_zr(), g_present_count};
    ActSnap s;
    memset(&s, 0, sizeof s);
    act_sample(&h, &s);
    mouse_clicked = 0;
    if (act_profile()->menus && (s.pulse[0] >> ACT_MENU_CONFIRM & 1)) g_a_pressed_ns = plat_now_ns();  // (a cutscene's skip)
    if (test_ptr.valid) s.ptr_x = test_ptr.x, s.ptr_y = test_ptr.y, s.ptr_down = test_ptr.down, s.ptr_valid = true;
    input_act_stage(&s);
}

// A controller stick's dead zone ([Controls] Left/RightStickDeadzone, percent of a full tilt). The game itself ignores
// either stick below about 39% tilt (a round dead zone, the same on both: measured 2026-12-02 with scripted tilts,
// the hunter stands still at 39.0% and walks at 39.3%, diagonals too; the camera, 2026-10-23, turns from 40%). So the
// stick is rescaled: below the setting it is centred, from there the tilt starts just past the game's dead zone and
// reaches full tilt with the stick, so a smaller setting makes small tilts count and 39 is what the game had alone.
// Round, not per axis: the old fixed dead zone (each axis below 9% dropped) pulled a slightly slanted stick onto the
// nearest straight direction.
#define GAME_STICK_DEADZONE 0.395f
static void stick_deadzone(int *x, int *y, int percent) {
    float fx = (float)*x / 32767.0f, fy = (float)*y / 32767.0f, d = (float)percent / 100.0f;
    float m = sqrtf(fx * fx + fy * fy);
    if (m <= d || m <= 0.0f) {
        *x = *y = 0;
        return;
    }
    float tilt = GAME_STICK_DEADZONE + (1.0f - GAME_STICK_DEADZONE) * ((m > 1.0f ? 1.0f : m) - d) / (1.0f - d);
    *x = (int)lrintf(fx / m * tilt * 32767.0f), *y = (int)lrintf(fy / m * tilt * 32767.0f);
}

void host_input_update(void) {
    if (nscript < 0) script_parse();
    rumble_update();
    if (menuptr_take_confirm()) {  // (a menu's row clicked and now selected; held on: A held with it)
        host_input_press("A", 12);
        menu_a_hold = menu_lmb_down;
    }
    {   // (a menu that runs its cursor only on a press: a short Down makes it run, and the jump or page goes with it; one
        // whose cursor never runs - a prompt: a step toward the cell, given time to show before the next)
        static uint64_t nudged, wait_ns = 60000000ull;
        uint64_t now = plat_now_ns();
        bool nudge;
        const char *key = now - nudged > wait_ns ? menuptr_nudge_key(&nudge) : NULL;
        if (key) {
            host_input_press(key, nudge ? 3 : 6), nudged = now, wait_ns = nudge ? 60000000ull : 200000000ull;
            if (nudge) menuptr_nudged();
        }
    }
    control_poll();
    pick_refresh();
    quickhunt_poll();  // (debug, MHGU_QUICKHUNT: runtime/hle/quickhunt.c)
    textinput_update();
    uint64_t b = 0;
    int lx = 0, ly = 0, rx = 0, ry = 0;
    static bool typing;
    if (textinput_active() != typing) {
        typing = !typing;
        memset(keys, 0, sizeof keys);  // (keys held when the entry opened are typing now, or released)
    }

    for (int i = 0; i < BINDS; i++)
        if (bind_buttons[i] >= 0 && bind_held(i, true)) b |= B(bind_buttons[i]);
    static bool item_held[2];  // ItemLeft / ItemRight's keys and buttons: a press turns the item bar once
    for (int i = 0; i < 2; i++) {  // (their wheel notches turn it in wheel_turn)
        bool held = bind_held(BIND_ITEM_LEFT + i, false);
        if (held && !item_held[i]) itembar_scroll(i ? 1 : -1);
        item_held[i] = held;
    }
    int kx = bind_held(BIND_MOVE_RIGHT, true) - bind_held(BIND_MOVE_LEFT, true);
    int ky = bind_held(BIND_MOVE_UP, true) - bind_held(BIND_MOVE_DOWN, true);
    int k = bind_held(BIND_WALK, true) ? 16000 : 32767;
    if (kx && ky) k = k * 7071 / 10000;  // diagonals: same length as straight
    lx += kx * k, ly += ky * k;
    mouse_update(&rx, &ry);

    if (pad) {
        static const struct { SDL_GamepadButton sdl; int btn; } pad_buttons[] = {
            {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, BTN_L}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, BTN_R},
            {SDL_GAMEPAD_BUTTON_START, BTN_PLUS}, {SDL_GAMEPAD_BUTTON_BACK, BTN_MINUS},
            {SDL_GAMEPAD_BUTTON_DPAD_UP, BTN_UP}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, BTN_DOWN},
            {SDL_GAMEPAD_BUTTON_DPAD_LEFT, BTN_LEFT}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, BTN_RIGHT},
            {SDL_GAMEPAD_BUTTON_LEFT_STICK, BTN_LSTICK}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK, BTN_RSTICK},
        };
        for (unsigned i = 0; i < sizeof pad_buttons / sizeof *pad_buttons; i++)
            if (SDL_GetGamepadButton(pad, pad_buttons[i].sdl)) b |= B(pad_buttons[i].btn);
        // face buttons: SDL names them by position (south, east, west, north). Settings FaceButtons: Position = the
        // Switch layout; Label = the letter on the button (PlayStation symbols as an Xbox pad's letters at that place)
        static const SDL_GamepadButton face[4] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST,
                                                  SDL_GAMEPAD_BUTTON_NORTH};
        static const int switch_at[4] = {BTN_B, BTN_A, BTN_Y, BTN_X}, xbox_at[4] = {BTN_A, BTN_B, BTN_X, BTN_Y};
        static int old_face_mode = -1;
        static bool wait_face_release;
        int face_mode = config_live_face_buttons();
        if (old_face_mode >= 0 && old_face_mode != face_mode) wait_face_release = true;
        old_face_mode = face_mode;
        bool held_face = false;
        int menu_positions[4] = {1, 0, 3, 2};
        for (int i = 0; i < 4; i++) {
            int btn = switch_at[i];
            if (face_mode == FACE_LABEL) {
                switch (SDL_GetGamepadButtonLabel(pad, face[i])) {
                case SDL_GAMEPAD_BUTTON_LABEL_A: btn = BTN_A; break;
                case SDL_GAMEPAD_BUTTON_LABEL_B: btn = BTN_B; break;
                case SDL_GAMEPAD_BUTTON_LABEL_X: btn = BTN_X; break;
                case SDL_GAMEPAD_BUTTON_LABEL_Y: btn = BTN_Y; break;
                default: btn = xbox_at[i]; break;
                }
            }
            int semantic = btn == BTN_A ? 0 : btn == BTN_B ? 1 : btn == BTN_X ? 2 : 3;
            menu_positions[semantic] = i;
            bool pressed = SDL_GetGamepadButton(pad, face[i]);
            held_face |= pressed;
            if (pressed && !wait_face_release) b |= B(btn);
        }
        if (!held_face) wait_face_release = false;
        overlay_face_positions(menu_positions);
        if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 8000) b |= B(BTN_ZL);
        if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 8000) b |= B(BTN_ZR);
        // sticks: SDL's y is down; the dead zones of the settings
        int ax[4] = {SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX), -SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY),
                     SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX), -SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY)};
        stick_deadzone(&ax[0], &ax[1], config_live_stick_deadzone(0));
        stick_deadzone(&ax[2], &ax[3], config_live_stick_deadzone(1));
        lx += ax[0], ly += ax[1], rx += ax[2], ry += ax[3];
        static const char *dbg;  // (MHGU_PAD_DEBUG=1) every raw SDL controller change: finds a button that presses itself
        if (!dbg) dbg = getenv("MHGU_PAD_DEBUG") ? "1" : "";
        if (*dbg) {
            static uint64_t pbtn;
            static int pax[6];
            uint64_t cb = 0;
            for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; i++)
                if (SDL_GetGamepadButton(pad, (SDL_GamepadButton)i)) cb |= 1ull << i;
            int dax[6];
            for (int i = 0; i < SDL_GAMEPAD_AXIS_COUNT; i++) dax[i] = SDL_GetGamepadAxis(pad, (SDL_GamepadAxis)i);
            for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; i++)
                if ((cb ^ pbtn) & (1ull << i))
                    LOG("[paddebug] %s %s\n", SDL_GetGamepadStringForButton((SDL_GamepadButton)i),
                        (cb >> i) & 1 ? "down" : "up");
            pbtn = cb;
            for (int i = 0; i < SDL_GAMEPAD_AXIS_COUNT; i++)
                if (dax[i] != pax[i] && (dax[i] > 500 || dax[i] < -500 || pax[i] > 500 || pax[i] < -500))
                    LOG("[paddebug] axis %s %d\n", SDL_GetGamepadStringForAxis((SDL_GamepadAxis)i), dax[i]);
            for (int i = 0; i < SDL_GAMEPAD_AXIS_COUNT; i++) pax[i] = dax[i];
        }
    } else {
        static bool scanned;  // (controllers present at startup send no ADDED event to a loop that started after them)
        if (!scanned) scanned = true, pick_pad();
    }

    uint64_t frame = g_present_count, script_b = 0;
    for (int i = 0; i < nscript; i++) {
        const ScriptStep *st = &script[i];
        if (frame < st->start || frame >= st->start + st->len) continue;
        b |= st->buttons;
        script_b |= st->buttons;
        if (st->stick == 0) lx = st->x, ly = st->y;
        if (st->stick == 1) rx = st->x, ry = st->y;
    }
    if (menu_a_hold) b |= B(BTN_A), script_b |= B(BTN_A);  // (a menu's left click held: no key behind it, as a press)

    // A controller can reach host settings without needing a keyboard.
    static bool settings_chord;
    bool chord = config_menu_chord() && (b & (B(BTN_PLUS) | B(BTN_MINUS))) == (B(BTN_PLUS) | B(BTN_MINUS));
    if (chord && !settings_chord && !typing) overlay_menu_chord();
    if (chord && !typing) settings_chord = true;
    if (settings_chord) {
        // Swallow releases as well: releasing one half must not activate the game's menu.
        if (!(b & (B(BTN_PLUS) | B(BTN_MINUS)))) settings_chord = false;
        b &= ~(B(BTN_PLUS) | B(BTN_MINUS));
    }
    static bool menu, menu_face_release;
    if (overlay_menu_open() != menu) {
        if (menu) menu_face_release = true;
        menu = !menu;
        memset(keys, 0, sizeof keys);  // (keys held as it opened went to the menu: nothing stays pressed)
        mouse_held = 0;
    }
    if (menu) {  // Forge's menu has the controller (as in Forge: A activates, B cancels, stick and d-pad move)
        OverlayPad p = {b & B(BTN_A), b & B(BTN_B), b & B(BTN_X), b & B(BTN_Y), b & B(BTN_UP), b & B(BTN_DOWN),
                        b & B(BTN_LEFT), b & B(BTN_RIGHT), b & B(BTN_L), b & B(BTN_R), b & B(BTN_PLUS),
                        b & B(BTN_MINUS), clamp_axis(lx) / 32767.0f, clamp_axis(ly) / 32767.0f};
        static bool swallow;  // the button chosen stays down for a while: it is not a press in the menu either
        bool choosing = settings_panel_pad_capture() || settings_panel_controller_capture();
        int chosen = pad_capture_poll(settings_panel_pad_capture());
        if (chosen) settings_panel_pad(chosen), swallow = true;
        if (pick_swallow) pick_swallow = false, swallow = true;
        else if (swallow && !pad_any_held()) swallow = false;
        if (choosing || swallow) memset(&p, 0, sizeof p);
        overlay_pad(&p);
        b = 0, lx = ly = rx = ry = 0;
    }

    if (!menu && menu_face_release) {
        const uint64_t face_mask = B(BTN_A) | B(BTN_B) | B(BTN_X) | B(BTN_Y);
        b = menu_release_buttons(b, face_mask, &menu_face_release);
    }
    static uint64_t was;
    uint64_t down = b & ~was;
    was = b;
    // Plus (Start) confirms, B cancels the entry; the game keeps the rest of the controller. Dropping it whole read as a
    // lock-up: with no keyboard on screen (the game's own inline keyboard needs nativeNX/arc/swkbd_eu.arc, which is
    // missing), a pad-only player had no way out - B only reopened the entry. A line of chat (runtime/hle/chat.c)
    // leaves them to the game: it is typed on the keyboard, and B mid-hunt is a dodge, not losing the line.
    // On a controller Cancel is where the menus have it (menu_confirm.h): with Confirm bound to the B position (south on
    // an Xbox pad) that button is Confirm and Cancel is the A position, as in the settings menu.
    if (typing && !chat_active()) {
        int cancel = BTN_B;
        if (host_input_last_device() == 0) {
            int a_pos = overlay_face_position(0), b_pos = overlay_face_position(1);
            if (menu_confirm_position(menu_confirm_policy_now(), a_pos, b_pos, 1) == a_pos) cancel = BTN_A;
        }
        if (down & B(BTN_PLUS)) textinput_key(TI_ENTER);
        else if (down & B(cancel)) textinput_key(TI_CANCEL);
        b &= ~(B(BTN_PLUS) | B(cancel));
    }
#ifdef MHGU_DUAL_SCREEN
    if (g_bottom_hud_on) {  // (the bottom screen's touch: bottom_hud.c)
        uint64_t untouched = b;
        bottom_hud_touch_input(&b, &rx, &ry);
        script_b |= b & ~untouched;  // (its presses have no key behind them: the actions take them as scripted input)
    }
#endif
    act_update(b, script_b, menu || (typing && !chat_active()));
    input_set(b, clamp_axis(lx), clamp_axis(ly), clamp_axis(rx), clamp_axis(ry));
}
