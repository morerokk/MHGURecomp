// Game-action rebinding: the registry, the [Actions*] ini, the sampling of bindings into the active set and the
// view the game's translators get. See actions.h.
#include "actions.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <SDL3/SDL.h>
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "config.h"
#include "keymap.h"
#include "log.h"

// ---- the Switch buttons (hle/input.h BTN_*) and their bits in the engine word (INPUTS-MASTER B.1)
enum { S_A, S_B, S_X, S_Y, S_LSTICK, S_RSTICK, S_L, S_R, S_ZL, S_ZR, S_PLUS, S_MINUS, S_LEFT, S_UP, S_RIGHT, S_DOWN };
static const uint32_t ew_of_btn[16] = {0x2000, 0x4000, 0x1000, 0x8000, 0x2,  0x4,  0x100, 0x200,
                                       0x400,  0x800,  0x8,    0x1,    0x80, 0x10, 0x20,  0x40};
static const char *const btn_name[16] = {"A", "B", "X", "Y", "LStick", "RStick", "L", "R", "ZL", "ZR", "Plus", "Minus",
                                         "Left", "Up", "Right", "Down"};

#define ROLE_VIRTUAL (-3)  // no pad button: the virtual weapon R bit (act_virtual_bits)
#define ROLE_DASH  (-1)  // the button of the dash role: R, or ZR (ACT_KCR)
#define ROLE_OTHER (-2)  // the other one of R / ZR (ACT_KCZR)
typedef struct {
    const char *name;
    int view;
    int btn;          // the Switch button whose engine bit it delivers (ROLE_*: by the game's Control Type)
    uint32_t extra;   // more bits delivered with it (the X+A chord: both)
    int def_sw;       // the Switch button Tier 0 gives it by default (ACT_KCR / ACT_KCZR: by role), -1 none
    int fb[3];        // the actions whose binding it follows while it has none of its own (-1 ends)
    const char *label;
    const char *shared;
} ActDef;
#define NOFB {-1, -1, -1}
#define FB1(a) {a, -1, -1}
#define FB2(a, b) {a, b, -1}
static const ActDef defs[ACT_COUNT] = {
    // a hunt
    [ACT_DODGE] = {"Dodge", ACT_VIEW_MB1, S_B, 0, S_B, NOFB, "Dodge / roll (B)",
                   "weapon B-actions (Lance, Switch Axe, Insect Glaive, bowguns, Prowler)"},
    [ACT_DASH] = {"Dash", ACT_VIEW_MB1, ROLE_DASH, 0, ACT_KCR, NOFB, "Dash (R)",
                  "the weapon R-action (guard, charge, aim) until WeaponR is bound or SplitDashWeaponR=1"},
    [ACT_CROUCH] = {"Crouch", ACT_VIEW_MB1, S_B, 0, S_B, FB1(ACT_DODGE), "Crouch, standing still (B)", ""},
    [ACT_ITEMBAR_RIGHT] = {"ItemBarRight", ACT_VIEW_MB1, S_A, 0, S_A, NOFB, "Item bar: next item, L held (A)", ""},
    [ACT_ITEMBAR_LEFT] = {"ItemBarLeft", ACT_VIEW_MB1, S_Y, 0, S_Y, NOFB, "Item bar: previous item, L held (Y)", ""},
    [ACT_WEAPON_R] = {"WeaponR", ACT_VIEW_MB1, ROLE_VIRTUAL, 0, ACT_KCR, FB1(ACT_DASH), "Weapon R-action: guard, charge, aim (R)", ""},
    [ACT_ATTACK_X] = {"AttackX", ACT_VIEW_MB1, S_X, 0, S_X, NOFB, "Attack X / draw weapon (X)", ""},
    [ACT_ATTACK_A] = {"AttackA", ACT_VIEW_MB1, S_A, 0, S_A, NOFB, "Attack A, weapon out (A)", ""},
    [ACT_ITEM_USE] = {"ItemUse", ACT_VIEW_MB1, S_Y, 0, S_Y, NOFB, "Use item / sheathe (Y)", ""},
    [ACT_CHORD_XA] = {"ChordXA", ACT_VIEW_MB1, S_X, 0x2000, -1, NOFB, "X + A together on one input", ""},
    [ACT_INTERACT] = {"Interact", ACT_VIEW_MB1, S_A, 0, S_A, FB1(ACT_ATTACK_A), "Gather / open / talk, weapon away (A)", ""},
    // the confirm key: A only while the hunter stands by an interactable whose category ConfirmTargets lists (a box, a
    // bed, an NPC). Default: the game's A button, like Interact, so that with no rebinding nothing changes; give it an
    // input of its own and that input confirms where Interact's keeps gathering, climbing and the like.
    [ACT_OPEN_TALK] = {"OpenTalk", ACT_VIEW_MB1, S_A, 0, S_A, NOFB, "Open / talk (default same as gather)", ""},
    [ACT_FIELD_L] = {"FieldL", ACT_VIEW_MB1, S_L, 0, S_L, NOFB, "L button: camera, item select (L)", ""},
    [ACT_FIELD_ZL] = {"FieldZL", ACT_VIEW_MB1, S_ZL, 0, S_ZL, NOFB, "ZL button (ZL)", ""},
    [ACT_FIELD_ZR] = {"FieldZR", ACT_VIEW_MB1, ROLE_OTHER, 0, ACT_KCZR, NOFB, "ZR button (ZR)", ""},
    [ACT_CROSS_UP] = {"CrossUp", ACT_VIEW_MB1, S_UP, 0, S_UP, NOFB, "D-pad up", ""},
    [ACT_CROSS_DOWN] = {"CrossDown", ACT_VIEW_MB1, S_DOWN, 0, S_DOWN, NOFB, "D-pad down", ""},
    [ACT_CROSS_LEFT] = {"CrossLeft", ACT_VIEW_MB1, S_LEFT, 0, S_LEFT, NOFB, "D-pad left", ""},
    [ACT_CROSS_RIGHT] = {"CrossRight", ACT_VIEW_MB1, S_RIGHT, 0, S_RIGHT, NOFB, "D-pad right", ""},
    [ACT_FIELD_L3] = {"FieldL3", ACT_VIEW_MB1, S_LSTICK, 0, S_LSTICK, NOFB, "Left stick click (L3)", ""},
    [ACT_FIELD_R3] = {"FieldR3", ACT_VIEW_MB1, S_RSTICK, 0, S_RSTICK, NOFB, "Right stick click (R3)", ""},
    [ACT_PAUSE] = {"Pause", ACT_VIEW_MB1, S_PLUS, 0, S_PLUS, NOFB, "Start menu (+)", ""},
    [ACT_MAP] = {"Map", ACT_VIEW_MB1, S_MINUS, 0, S_MINUS, NOFB, "Minus button (-)", ""},
    // the menus
    [ACT_MENU_CONFIRM] = {"MenuConfirm", ACT_VIEW_MB2, S_A, 0, S_A, NOFB, "Confirm (A)", ""},
    [ACT_MENU_CANCEL] = {"MenuCancel", ACT_VIEW_MB2, S_B, 0, S_B, NOFB, "Cancel / back (B)", ""},
    [ACT_MENU_UP] = {"MenuUp", ACT_VIEW_MB2, S_UP, 0, S_UP, NOFB, "Up", ""},
    [ACT_MENU_DOWN] = {"MenuDown", ACT_VIEW_MB2, S_DOWN, 0, S_DOWN, NOFB, "Down", ""},
    [ACT_MENU_LEFT] = {"MenuLeft", ACT_VIEW_MB2, S_LEFT, 0, S_LEFT, NOFB, "Left", ""},
    [ACT_MENU_RIGHT] = {"MenuRight", ACT_VIEW_MB2, S_RIGHT, 0, S_RIGHT, NOFB, "Right", ""},
    [ACT_MENU_TAB_L] = {"MenuTabL", ACT_VIEW_MB2, S_L, 0, S_L, NOFB, "Tab left (L)", ""},
    [ACT_MENU_TAB_R] = {"MenuTabR", ACT_VIEW_MB2, S_R, 0, S_R, NOFB, "Tab right (R)", ""},
    [ACT_MENU_X] = {"MenuX", ACT_VIEW_MB2, S_X, 0, S_X, NOFB, "Menu action X (X)", ""},
    [ACT_MENU_Y] = {"MenuY", ACT_VIEW_MB2, S_Y, 0, S_Y, NOFB, "Menu action Y (Y)", ""},
    [ACT_MENU_PAGE_L] = {"MenuPageL", ACT_VIEW_MB2, S_ZL, 0, S_ZL, NOFB, "Page left (ZL)", ""},
    [ACT_MENU_PAGE_R] = {"MenuPageR", ACT_VIEW_MB2, S_ZR, 0, S_ZR, NOFB, "Page right (ZR)", ""},
    [ACT_MENU_PLUS] = {"MenuPlus", ACT_VIEW_MB2, S_PLUS, 0, S_PLUS, NOFB, "Plus in menus (+)", ""},
    [ACT_MENU_MINUS] = {"MenuMinus", ACT_VIEW_MB2, S_MINUS, 0, S_MINUS, NOFB, "Minus in menus (-)", ""},
    [ACT_MENU_L3] = {"MenuL3", ACT_VIEW_MB2, S_LSTICK, 0, S_LSTICK, NOFB, "Left stick click in menus (L3)", ""},
    [ACT_MENU_R3] = {"MenuR3", ACT_VIEW_MB2, S_RSTICK, 0, S_RSTICK, NOFB, "Right stick click in menus (R3)", ""},
    // a town
    [ACT_TOWN_INTERACT] = {"TownInteract", ACT_VIEW_TOWN, S_A, 0, S_A, NOFB, "Talk / interact (A)", ""},
    [ACT_TOWN_CANCEL] = {"TownCancel", ACT_VIEW_TOWN, S_B, 0, S_B, NOFB, "B button in town (B)", ""},
    [ACT_TOWN_X] = {"TownX", ACT_VIEW_TOWN, S_X, 0, S_X, NOFB, "X button in town (X)", ""},
    [ACT_TOWN_Y] = {"TownY", ACT_VIEW_TOWN, S_Y, 0, S_Y, NOFB, "Y button in town (Y)", ""},
    [ACT_TOWN_L] = {"TownL", ACT_VIEW_TOWN, S_L, 0, S_L, NOFB, "L button in town (L)", ""},
    [ACT_TOWN_RUN] = {"TownRun", ACT_VIEW_TOWN, ROLE_DASH, 0, ACT_KCR, NOFB, "Run (R)", ""},
    [ACT_TOWN_ZL] = {"TownZL", ACT_VIEW_TOWN, S_ZL, 0, S_ZL, NOFB, "ZL button in town (ZL)", ""},
    [ACT_TOWN_ZR] = {"TownZR", ACT_VIEW_TOWN, ROLE_OTHER, 0, ACT_KCZR, NOFB, "ZR button in town (ZR)", ""},
    [ACT_TOWN_UP] = {"TownUp", ACT_VIEW_TOWN, S_UP, 0, S_UP, NOFB, "D-pad up in town", ""},
    [ACT_TOWN_DOWN] = {"TownDown", ACT_VIEW_TOWN, S_DOWN, 0, S_DOWN, NOFB, "D-pad down in town", ""},
    [ACT_TOWN_LEFT] = {"TownLeft", ACT_VIEW_TOWN, S_LEFT, 0, S_LEFT, NOFB, "D-pad left in town", ""},
    [ACT_TOWN_RIGHT] = {"TownRight", ACT_VIEW_TOWN, S_RIGHT, 0, S_RIGHT, NOFB, "D-pad right in town", ""},
    [ACT_TOWN_L3] = {"TownL3", ACT_VIEW_TOWN, S_LSTICK, 0, S_LSTICK, NOFB, "Left stick click in town (L3)", ""},
    [ACT_TOWN_R3] = {"TownR3", ACT_VIEW_TOWN, S_RSTICK, 0, S_RSTICK, NOFB, "Right stick click in town (R3)", ""},
    [ACT_TOWN_PLUS] = {"TownPlus", ACT_VIEW_TOWN, S_PLUS, 0, S_PLUS, NOFB, "Start menu in town (+)", ""},
    [ACT_TOWN_MINUS] = {"TownMinus", ACT_VIEW_TOWN, S_MINUS, 0, S_MINUS, NOFB, "Minus button in town (-)", ""},
    // the Hunter Arts: no button of their own, a press asks for the Art itself (hle/input_view.c pl_no_input)
    [ACT_ART1] = {"HunterArt1", ACT_VIEW_MB1, ROLE_VIRTUAL, 0, -1, NOFB, "Hunter Art 1", ""},
    [ACT_ART2] = {"HunterArt2", ACT_VIEW_MB1, ROLE_VIRTUAL, 0, -1, NOFB, "Hunter Art 2", ""},
    [ACT_ART3] = {"HunterArt3", ACT_VIEW_MB1, ROLE_VIRTUAL, 0, -1, NOFB, "Hunter Art 3", ""},
    [ACT_SHEATHE] = {"Sheathe", ACT_VIEW_MB1, ROLE_VIRTUAL, 0, -1, NOFB, "Sheathe weapon", ""},
    [ACT_CHORD_RXA] = {"ChordRXA", ACT_VIEW_MB1, ROLE_VIRTUAL, 0, -1, NOFB, "R + X + A together on one input", ""},
    // the hunt camera, turned directly while held (runtime/hle/mousecam.c)
    [ACT_CAM_LEFT] = {"CameraLeft", ACT_VIEW_MB1, ROLE_VIRTUAL, 0, -1, NOFB, "Camera left", ""},
    [ACT_CAM_RIGHT] = {"CameraRight", ACT_VIEW_MB1, ROLE_VIRTUAL, 0, -1, NOFB, "Camera right", ""},
    [ACT_CAM_UP] = {"CameraUp", ACT_VIEW_MB1, ROLE_VIRTUAL, 0, -1, NOFB, "Camera up", ""},
    [ACT_CAM_DOWN] = {"CameraDown", ACT_VIEW_MB1, ROLE_VIRTUAL, 0, -1, NOFB, "Camera down", ""},
    // the sheathe with the weapon out (hle/input_view.c), the dash button with it away (scopes[])
    [ACT_SHEATHE_RUN] = {"SheatheRun", ACT_VIEW_MB1, ROLE_DASH, 0, -1, NOFB, "Sheathe and run, holds the Valor sheathe", ""},
};
_Static_assert(ACT_COUNT <= 128, "the active set is a 128-bit mask (ActMask)");
// The order a controls screen lists them in
static const int order[] = {
    ACT_ATTACK_X, ACT_ATTACK_A, ACT_CHORD_XA, ACT_CHORD_RXA, ACT_DODGE, ACT_CROUCH, ACT_ITEM_USE, ACT_SHEATHE, ACT_SHEATHE_RUN, ACT_INTERACT, ACT_OPEN_TALK, ACT_DASH, ACT_WEAPON_R, ACT_FIELD_ZR, ACT_FIELD_L,
    ACT_ITEMBAR_RIGHT, ACT_ITEMBAR_LEFT, ACT_FIELD_ZL, ACT_CROSS_UP, ACT_CROSS_DOWN, ACT_CROSS_LEFT, ACT_CROSS_RIGHT, ACT_FIELD_L3, ACT_FIELD_R3, ACT_PAUSE,
    ACT_MAP, ACT_ART1, ACT_ART2, ACT_ART3, ACT_CAM_LEFT, ACT_CAM_RIGHT, ACT_CAM_UP, ACT_CAM_DOWN,
    ACT_MENU_CONFIRM, ACT_MENU_CANCEL, ACT_MENU_X, ACT_MENU_Y, ACT_MENU_UP, ACT_MENU_DOWN, ACT_MENU_LEFT, ACT_MENU_RIGHT,
    ACT_MENU_TAB_L, ACT_MENU_TAB_R, ACT_MENU_PAGE_L, ACT_MENU_PAGE_R, ACT_MENU_PLUS, ACT_MENU_MINUS, ACT_MENU_L3, ACT_MENU_R3,
    ACT_TOWN_INTERACT, ACT_TOWN_CANCEL, ACT_TOWN_X, ACT_TOWN_Y, ACT_TOWN_RUN, ACT_TOWN_ZR, ACT_TOWN_L, ACT_TOWN_ZL,
    ACT_TOWN_UP, ACT_TOWN_DOWN, ACT_TOWN_LEFT, ACT_TOWN_RIGHT, ACT_TOWN_L3, ACT_TOWN_R3, ACT_TOWN_PLUS, ACT_TOWN_MINUS,
};
// ---- state-scoped actions. The hunter's state (weapon out / away, item bar open, left stick pushed or not) decides which
// actions deliver a bit: an action's scope says in which states it does (req: all of these flags, forbid: none of
// them) and for which bits of its own (0: all of them); in any other state those bits are silent. This is how one game
// bit (A: attack, interact, the item bar's next item; Y: use item, the bar's previous item; B: dodge, crouch) is told apart by what
// the game is doing with it, with no timing involved.
enum { ST_OUT = 1, ST_AWAY = 2, ST_BAR = 4, ST_MOVING = 8, ST_STILL = 16, ST_AWAY_MOVING = 32, ST_AWAY_STILL = 64,
       ST_CONFIRM = 128 };  // (the hunter stands by an interactable whose category ConfirmTargets lists: act_set_target)
typedef struct { uint8_t req, forbid; uint32_t bits; } ActScope;
static const ActScope scopes[ACT_COUNT] = {
    [ACT_ATTACK_A] = {0, ST_BAR, 0x2000},          // (A with the weapon away: act_view's draw-attack rule)
    [ACT_CHORD_XA] = {0, ST_BAR, 0x2000},          // (its X is not the bar's)
    [ACT_INTERACT] = {ST_AWAY, ST_BAR, 0x2000},    // (gather, carve, talk, open: weapon away; at an open/talk target
                                                   //  OpenTalk presses A instead, see scoped_bits)
    [ACT_ITEM_USE] = {0, ST_BAR, 0x8000},         // (Y: the bar's previous item while it is open)
    [ACT_ITEMBAR_RIGHT] = {ST_BAR, 0, 0x2000},
    [ACT_ITEMBAR_LEFT] = {ST_BAR, 0, 0x8000},
    // (a confirm target: OpenTalk delivers A there; Dodge and Crouch step aside only when the confirm key is the
    // one held - see scoped_bits)
    [ACT_OPEN_TALK] = {ST_AWAY | ST_CONFIRM, ST_BAR, 0x2000},
    [ACT_SHEATHE_RUN] = {ST_AWAY, 0, 0},           // (the dash button only runs; with the weapon out R is the weapon's)
};
static const char *const weapon_names[ACT_WEAPONS] = {"GreatSword", "SnS", "Hammer", "Lance", "HBG", "LBG", "LongSword",
                                                      "SwitchAxe", "Gunlance", "Bow", "DualBlades", "Horn",
                                                      "InsectGlaive", "ChargeBlade", "Prowler"};

const char *act_name(int id) { return id >= 0 && id < ACT_COUNT ? defs[id].name : ""; }
const char *act_label(int id) { return id >= 0 && id < ACT_COUNT ? defs[id].label : ""; }
int act_view_of(int id) { return defs[id].view; }
const char *act_view_name(int view) {
    return view == ACT_VIEW_MB1 ? "Hunt" : view == ACT_VIEW_MB2 ? "Menus" : view == ACT_VIEW_TOWN ? "Town" : "";
}
int act_default_switch(int id) { return defs[id].def_sw; }
const char *act_shared_with(int id) { return defs[id].shared; }
const int *act_fallbacks(int id) { return defs[id].fb; }
// Keyboard and mouse defaults that are not Tier 0's button: in the menus (dialogs too) and in a town or the Hub the mouse
// works as the menu pointer does, left click confirms / talks and right click backs out, and Space is X (the World Map,
// a menu's X action). Tier 0 alone would give right click (A), Space (B) and left click (X) there; the hunt keeps them.
// [Mouse] MenuMouse = Off drops them: Tier 0's everywhere, as before 0.17.
static const ActBinding kbm_left = {true, 1, {{1, {KEY_MOUSE + SDL_BUTTON_LEFT}}}};
static const ActBinding kbm_right = {true, 1, {{1, {KEY_MOUSE + SDL_BUTTON_RIGHT}}}};
static const ActBinding kbm_space = {true, 1, {{1, {SDL_SCANCODE_SPACE}}}};
// The Hunter Arts on 1, 2 and 3 (HunterArtKeys; the controller has no default: its own Control Type is there)
static const ActBinding kbm_art[3] = {{true, 1, {{1, {SDL_SCANCODE_1}}}}, {true, 1, {{1, {SDL_SCANCODE_2}}}}, {true, 1, {{1, {SDL_SCANCODE_3}}}}};
const ActBinding *act_default_binding(int id, int dev) {
    if (dev == 1 && id >= ACT_ART1 && id <= ACT_ART3) return &kbm_art[id - ACT_ART1];
    if (dev != 1 || !config_live_menu_mouse()) return NULL;
    switch (id) {
    case ACT_TOWN_INTERACT: case ACT_MENU_CONFIRM: return &kbm_left;
    case ACT_TOWN_CANCEL: case ACT_MENU_CANCEL: return &kbm_right;
    case ACT_TOWN_X: case ACT_MENU_X: return &kbm_space;
    default: return NULL;
    }
}
int act_order(int view, int *ids, int max) {
    int n = 0;
    for (unsigned i = 0; i < sizeof order / sizeof *order && n < max; i++)
        if (defs[order[i]].view == view) ids[n++] = order[i];
    return n;
}
static int role_btn(int btn, bool dash_zr) {
    if (btn == ROLE_DASH || btn == ACT_KCR) return dash_zr ? S_ZR : S_R;
    if (btn == ROLE_OTHER || btn == ACT_KCZR) return dash_zr ? S_R : S_ZR;
    return btn;
}
int act_default_button(int id, bool dash_zr) { return defs[id].def_sw < 0 ? -1 : role_btn(defs[id].def_sw, dash_zr); }
uint32_t act_ew_bits(int id, bool dash_zr) {
    const ActDef *d = &defs[id];
    if (d->btn == ROLE_VIRTUAL) return 0;
    return ew_of_btn[role_btn(d->btn, dash_zr)] | d->extra;
}
const char *act_weapon_name(int cls) { return cls >= 0 && cls < ACT_WEAPONS ? weapon_names[cls] : ""; }

// Names compare without case, spaces, '_' and '-'.
static void squash(const char *in, char *out, size_t size) {
    size_t n = 0;
    for (; *in && n + 1 < size; in++)
        if (!isspace((unsigned char)*in) && *in != '_' && *in != '-') out[n++] = (char)tolower((unsigned char)*in);
    out[n] = 0;
}
static bool same_name(const char *a, const char *b) {
    char x[96], y[96];
    squash(a, x, sizeof x), squash(b, y, sizeof y);
    return !strcmp(x, y);
}
int act_find(const char *name) {
    for (int i = 0; i < ACT_COUNT; i++)
        if (same_name(name, defs[i].name)) return i;
    // short names: the menus' pair (the town's A / B follow it while they have no binding of their own)
    if (same_name(name, "Confirm")) return ACT_MENU_CONFIRM;
    if (same_name(name, "Cancel")) return ACT_MENU_CANCEL;
    return -1;
}
int act_weapon_find(const char *name) {
    for (int i = 0; i < ACT_WEAPONS; i++)
        if (same_name(name, weapon_names[i])) return i;
    return -1;
}

// ---- messages
static void (*log_fn)(const char *);
void act_set_log(void (*fn)(const char *line)) { log_fn = fn; }
static void say(const char *fmt, ...) {
    char line[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (log_fn) log_fn(line);
    else rt_log("%s\n", line);
}

// ---- inputs
static const struct { const char *name; int code; const char *label; } pad_names[] = {
    {"south", ACT_PAD + SDL_GAMEPAD_BUTTON_SOUTH, "Pad South"}, {"east", ACT_PAD + SDL_GAMEPAD_BUTTON_EAST, "Pad East"},
    {"west", ACT_PAD + SDL_GAMEPAD_BUTTON_WEST, "Pad West"}, {"north", ACT_PAD + SDL_GAMEPAD_BUTTON_NORTH, "Pad North"},
    {"lshoulder", ACT_PAD + SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, "Pad L1"},
    {"rshoulder", ACT_PAD + SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, "Pad R1"},
    {"ltrigger", ACT_PAD_LT, "Pad L2"}, {"rtrigger", ACT_PAD_RT, "Pad R2"},
    {"lstick", ACT_PAD + SDL_GAMEPAD_BUTTON_LEFT_STICK, "Pad L3"},
    {"rstick", ACT_PAD + SDL_GAMEPAD_BUTTON_RIGHT_STICK, "Pad R3"},
    {"dpup", ACT_PAD + SDL_GAMEPAD_BUTTON_DPAD_UP, "D-pad Up"},
    {"dpdown", ACT_PAD + SDL_GAMEPAD_BUTTON_DPAD_DOWN, "D-pad Down"},
    {"dpleft", ACT_PAD + SDL_GAMEPAD_BUTTON_DPAD_LEFT, "D-pad Left"},
    {"dpright", ACT_PAD + SDL_GAMEPAD_BUTTON_DPAD_RIGHT, "D-pad Right"},
    {"start", ACT_PAD + SDL_GAMEPAD_BUTTON_START, "Pad Start"}, {"back", ACT_PAD + SDL_GAMEPAD_BUTTON_BACK, "Pad Back"},
    {"guide", ACT_PAD + SDL_GAMEPAD_BUTTON_GUIDE, "Pad Guide"},
    {"rpaddle1", ACT_PAD + SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, "Pad R Paddle 1"},
    {"lpaddle1", ACT_PAD + SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, "Pad L Paddle 1"},
    {"rpaddle2", ACT_PAD + SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2, "Pad R Paddle 2"},
    {"lpaddle2", ACT_PAD + SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, "Pad L Paddle 2"},
    {"touchpad", ACT_PAD + SDL_GAMEPAD_BUTTON_TOUCHPAD, "Pad Touchpad"},
    {"misc1", ACT_PAD + SDL_GAMEPAD_BUTTON_MISC1, "Pad Misc 1"}, {"misc2", ACT_PAD + SDL_GAMEPAD_BUTTON_MISC2, "Pad Misc 2"},
    {"misc3", ACT_PAD + SDL_GAMEPAD_BUTTON_MISC3, "Pad Misc 3"}, {"misc4", ACT_PAD + SDL_GAMEPAD_BUTTON_MISC4, "Pad Misc 4"},
    {"misc5", ACT_PAD + SDL_GAMEPAD_BUTTON_MISC5, "Pad Misc 5"}, {"misc6", ACT_PAD + SDL_GAMEPAD_BUTTON_MISC6, "Pad Misc 6"},
};
static const struct { const char *name; int code; const char *label; } mouse_names[] = {
    {"left", KEY_MOUSE + SDL_BUTTON_LEFT, "Mouse Left"}, {"right", KEY_MOUSE + SDL_BUTTON_RIGHT, "Mouse Right"},
    {"middle", KEY_MOUSE + SDL_BUTTON_MIDDLE, "Mouse Middle"}, {"x1", KEY_MOUSE + SDL_BUTTON_X1, "Mouse 4"},
    {"x2", KEY_MOUSE + SDL_BUTTON_X2, "Mouse 5"}, {"wheelup", KEY_WHEEL_UP, "Wheel Up"},
    {"wheeldown", KEY_WHEEL_DOWN, "Wheel Down"},
};

static int key_by_name(const char *name) {  // "space", "Left Shift", "leftshift", "return"
    int c = config_key_code(name);
    if (c) return c;
    for (int i = 1; i < SDL_SCANCODE_COUNT; i++) {
        const char *n = SDL_GetScancodeName((SDL_Scancode)i);
        if (n && *n && same_name(n, name)) return i;
    }
    return 0;
}

bool act_parse_input(const char *tok, int *code) {
    while (isspace((unsigned char)*tok)) tok++;
    const char *colon = strchr(tok, ':');
    if (!colon) return false;
    char kind[16], val[64];
    snprintf(kind, sizeof kind, "%.*s", (int)(colon - tok < 15 ? colon - tok : 15), tok);
    snprintf(val, sizeof val, "%s", colon + 1);
    for (char *e = val + strlen(val); e > val && isspace((unsigned char)e[-1]);) *--e = 0;
    if (!strcasecmp(kind, "key")) {
        int c = key_by_name(val);
        if (!c) return false;
        *code = c;
        return true;
    }
    if (!strcasecmp(kind, "mouse")) {
        for (size_t i = 0; i < sizeof mouse_names / sizeof *mouse_names; i++)
            if (same_name(val, mouse_names[i].name)) return *code = mouse_names[i].code, true;
        return false;
    }
    if (!strcasecmp(kind, "pad")) {
        for (size_t i = 0; i < sizeof pad_names / sizeof *pad_names; i++)
            if (same_name(val, pad_names[i].name)) return *code = pad_names[i].code, true;
        if (val[0] == '#') {  // (what act_format_input writes for a button without a name:
            char *end;         //  SDL gamepad buttons, paddles and extras included)
            long n = strtol(val + 1, &end, 10);
            if (end != val + 1 && *end == 0 && n >= 0 && n < SDL_GAMEPAD_BUTTON_COUNT)
                return *code = ACT_PAD + (int)n, true;
        }
        return false;
    }
    if (!strcasecmp(kind, "sw")) {  // sw:A, sw:Dash (the dash role), sw:DashOther (the other of R / ZR)
        if (same_name(val, "dash") || same_name(val, "kcr")) return *code = ACT_SW + 2 * 0x20 + ACT_KCR, true;
        if (same_name(val, "dashother") || same_name(val, "kczr")) return *code = ACT_SW + 2 * 0x20 + ACT_KCZR, true;
        for (int i = 0; i < 16; i++)
            if (same_name(val, btn_name[i])) return *code = ACT_SW + 2 * 0x20 + i, true;
        return false;
    }
    return false;
}

void act_format_input(int code, char *buf, size_t size) {
    if (code >= ACT_SW && code < ACT_SW + 0x60) {
        int dev = (code - ACT_SW) / 0x20, b = (code - ACT_SW) % 0x20;
        snprintf(buf, size, "sw%s:%s", dev == 0 ? ".pad" : dev == 1 ? ".kbm" : "",
                 b == ACT_KCR ? "Dash" : b == ACT_KCZR ? "DashOther" : btn_name[b & 15]);
    } else if (code >= ACT_PAD && code < ACT_PAD + 0x80) {
        for (size_t i = 0; i < sizeof pad_names / sizeof *pad_names; i++)
            if (pad_names[i].code == code) return (void)snprintf(buf, size, "pad:%s", pad_names[i].name);
        snprintf(buf, size, "pad:#%d", code - ACT_PAD);
    } else if (code >= KEY_MOUSE) {
        for (size_t i = 0; i < sizeof mouse_names / sizeof *mouse_names; i++)
            if (mouse_names[i].code == code) return (void)snprintf(buf, size, "mouse:%s", mouse_names[i].name);
        snprintf(buf, size, "mouse:#%d", code - KEY_MOUSE);
    } else {
        const char *n = SDL_GetScancodeName((SDL_Scancode)code);
        snprintf(buf, size, "key:%s", n && *n ? n : "?");
    }
}

int act_input_device(int code) {
    if (code >= ACT_SW && code < ACT_SW + 0x60) return -1;
    return code >= ACT_PAD && code < ACT_PAD + 0x80 ? 0 : 1;
}
bool act_pad_touch_sensor(int code, int vendor, int product) {
    bool stick = code == ACT_PAD + SDL_GAMEPAD_BUTTON_MISC3 || code == ACT_PAD + SDL_GAMEPAD_BUTTON_MISC4;
    bool grip = code == ACT_PAD + SDL_GAMEPAD_BUTTON_MISC5 || code == ACT_PAD + SDL_GAMEPAD_BUTTON_MISC6;
    if (vendor == 0x28de) return stick || grip;  // Valve: Steam Deck (sticks), 2nd generation Steam Controller (both)
    return vendor == 0x0f0d && (product == 0x01ab || product == 0x0196) && stick;  // HORI Wireless HORIPAD for Steam
}
void act_input_label(int code, char *buf, size_t size) {
    for (size_t i = 0; i < sizeof pad_names / sizeof *pad_names; i++)
        if (pad_names[i].code == code) return (void)snprintf(buf, size, "%s", pad_names[i].label);
    for (size_t i = 0; i < sizeof mouse_names / sizeof *mouse_names; i++)
        if (mouse_names[i].code == code) return (void)snprintf(buf, size, "%s", mouse_names[i].label);
    if (code > 0 && code < SDL_SCANCODE_COUNT) {
        const char *n = SDL_GetScancodeName((SDL_Scancode)code);
        if (n && *n) return (void)snprintf(buf, size, "%s", n);
    }
    act_format_input(code, buf, size);
}

// "a+b | c": up to ACT_ALTS alternatives of up to ACT_CHORD inputs. "None" (or empty): unbound, on purpose.
bool act_parse_binding(const char *value, ActBinding *b) {
    memset(b, 0, sizeof *b);
    b->set = true;
    char buf[256];
    snprintf(buf, sizeof buf, "%s", value);
    bool ok = true;
    char *s = buf;
    while (isspace((unsigned char)*s)) s++;
    if (!*s || !strncasecmp(s, "none", 4)) return true;
    char *save = NULL;
    for (char *alt = strtok_r(s, "|", &save); alt; alt = strtok_r(NULL, "|", &save)) {
        ActChord ch = {0};
        char *save2 = NULL;
        bool good = true;
        for (char *in = strtok_r(alt, "+", &save2); in; in = strtok_r(NULL, "+", &save2)) {
            int code;
            if (ch.n == ACT_CHORD || !act_parse_input(in, &code)) { good = false; ok = false; say("[actions] input \"%s\" ignored", in); continue; }
            ch.code[ch.n++] = code;
        }
        if (good && ch.n) {
            if (b->n == ACT_ALTS) { say("[actions] more than %d alternatives: the rest ignored", ACT_ALTS); ok = false; break; }
            b->alt[b->n++] = ch;
        }
    }
    return ok;
}

void act_format_binding(const ActBinding *b, char *buf, size_t size) {
    size_t n = 0;
    buf[0] = 0;
    if (!b->n) return (void)snprintf(buf, size, "None");
    // (snprintf answers the length it wanted: n stops at the end of buf, or size - n would wrap)
    for (int a = 0; a < b->n && n < size; a++) {
        if (a) n += (size_t)snprintf(buf + n, size - n, " | ");
        for (int i = 0; i < b->alt[a].n && n < size; i++) {
            char one[64];
            act_format_input(b->alt[a].code[i], one, sizeof one);
            n += (size_t)snprintf(buf + n, size - n, "%s%s", i ? "+" : "", one);
        }
    }
}

// ---- ini
static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}
static bool parse_bool(const char *v) { return !strcasecmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "on") || !strcasecmp(v, "yes"); }
static bool actions_section(const char *name) {  // "Actions" or "Actions.<...>"
    return !strncasecmp(name, "Actions", 7) && (!name[7] || name[7] == '.' || name[7] == ']');
}
// "5,8,9,13" -> the categories 5, 8, 9 and 13 (0 is "nothing to interact with", never one of them)
static uint64_t parse_categories(const char *v) {
    uint64_t m = 0;
    while (*v) {
        while (*v && (isspace((unsigned char)*v) || *v == ',' || *v == ';' || *v == '|')) v++;
        if (!*v) break;
        char *end = NULL;
        unsigned long c = strtoul(v, &end, 0);
        if (end == v) break;
        if (c > 0 && c < 64) m |= 1ull << c;
        v = end;
    }
    return m;
}

void act_parse(const char *text, ActProfile *p) {
    memset(p, 0, sizeof *p);
    p->enable = p->menus = true;  // (on unless the ini says 0: with no bindings it plays as the game, but for act_default_binding)
    p->confirm_mask = ACT_CONFIRM_TARGETS;
    enum { NONE, MAIN, DEV } kind = NONE;
    int dev = 0, wc = -1;  // wc: the weapon class of the section, -1 none
    int line_no = 0;
    for (const char *s = text; *s;) {
        const char *nl = strchr(s, '\n');
        size_t len = nl ? (size_t)(nl - s) : strlen(s);
        char line[512];
        snprintf(line, sizeof line, "%.*s", (int)(len < sizeof line - 1 ? len : sizeof line - 1), s);
        s += len + (nl ? 1 : 0);
        line_no++;
        char *t = trim(line);
        if (*t == '[') {
            char *close = strchr(t, ']');
            kind = NONE, wc = -1;
            if (!close) continue;
            *close = 0;
            char name[96];
            snprintf(name, sizeof name, "%s", t + 1);
            if (!strcasecmp(name, "Actions")) kind = MAIN;
            else if (!strncasecmp(name, "Actions.", 8)) {
                const char *rest = name + 8;
                if (!strncasecmp(rest, "Pad", 3)) dev = 0, rest += 3;
                else if (!strncasecmp(rest, "Kbm", 3)) dev = 1, rest += 3;
                else { say("[actions] line %d: unknown section [%s] (ignored)", line_no, name); continue; }
                if (!*rest) kind = DEV;
                else if (!strncasecmp(rest, ".Weapon.", 8)) {
                    wc = act_weapon_find(rest + 8);
                    if (wc < 0) say("[actions] line %d: unknown weapon class \"%s\" (section ignored)", line_no, rest + 8);
                    else kind = DEV, p->dev[dev].has_weapon[wc] = true;
                } else say("[actions] line %d: unknown section [%s] (ignored)", line_no, name);
            }
            continue;
        }
        if (kind == NONE || !*t || *t == ';' || *t == '#') continue;
        char *eq = strchr(t, '=');
        if (!eq) { say("[actions] line %d: no '=' (ignored)", line_no); continue; }
        *eq = 0;
        char *key = trim(t), *val = eq + 1;
        for (char *c = val; *c; c++)  // (a trailing comment: ';' or '#' after a space)
            if ((*c == ';' || *c == '#') && (c == val || isspace((unsigned char)c[-1]))) { *c = 0; break; }
        val = trim(val);
        if (kind == MAIN) {
            if (same_name(key, "Enable")) p->enable = parse_bool(val);
            else if (same_name(key, "ManageMenus")) p->menus = parse_bool(val);
            else if (same_name(key, "Pointer")) p->pointer = parse_bool(val);
            else if (same_name(key, "SplitDashWeaponR")) p->split = parse_bool(val);
            else if (same_name(key, "SheathedAttackA")) p->sheathed_attack = parse_bool(val);
            else if (same_name(key, "HunterArtKeys")) p->art_keys = parse_bool(val);
            else if (same_name(key, "SprintSheathes")) p->sprint_sheathe = parse_bool(val);
            else if (same_name(key, "ConfirmTargets")) p->confirm_mask = parse_categories(val);
            else if (same_name(key, "OpenTalkAlsoInteract")) p->open_talk_union = parse_bool(val);
            else if (same_name(key, "TargetLog")) p->target_log = parse_bool(val);
            else if (same_name(key, "SharedInteractFrames")) p->shared_frames = atoi(val) < 0 ? 0 : atoi(val) > 30 ? 30 : atoi(val);
            else if (same_name(key, "Log")) p->log = parse_bool(val);
            else if (same_name(key, "Scheme"))
                p->scheme = same_name(val, "controller") || same_name(val, "pad") ? ACT_SCHEME_PAD
                            : same_name(val, "keyboard") || same_name(val, "kbm") || same_name(val, "keyboardandmouse") ? ACT_SCHEME_KBM
                                                                                                                        : ACT_SCHEME_AUTO;
            else if (same_name(key, "Layout"))
                p->layout = same_name(val, "simple") ? ACT_LAYOUT_SIMPLE : same_name(val, "advanced") ? ACT_LAYOUT_ADVANCED : ACT_LAYOUT_AUTO;
            else say("[actions] line %d: unknown setting \"%s\" in [Actions] (ignored)", line_no, key);
            continue;
        }
        int id = act_find(key);
        if (id < 0) { say("[actions] line %d: unknown action \"%s\" (ignored)", line_no, key); continue; }
        ActBinding *b = wc >= 0 ? &p->dev[dev].weapon[wc][id] : &p->dev[dev].base[id];
        ActBinding tmp;
        if (!act_parse_binding(val, &tmp))
            say("[actions] line %d: %s = \"%s\": some inputs were not understood (ignored)", line_no, key, val);
        if (tmp.n || !*val || !strncasecmp(val, "none", 4)) *b = tmp;  // (a value with nothing usable leaves the default)
    }
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = n >= 0 ? malloc((size_t)n + 1) : NULL;  // (ftell's -1: no size to read)
    if (!buf) return fclose(f), NULL;
    n = (long)fread(buf, 1, (size_t)n, f);
    buf[n] = 0;
    fclose(f);
    return buf;
}

bool act_load(const char *path, ActProfile *p) {
    char *buf = read_file(path);
    if (!buf) return false;
    act_parse(buf, p);
    free(buf);
    return true;
}

size_t act_format(const ActProfile *p, char *buf, size_t size) {
    size_t n = 0;
#define PUT(...) do { if (n < size) n += (size_t)snprintf(buf + n, size - n, __VA_ARGS__); } while (0)
    PUT("[Actions]\nEnable=%d\nManageMenus=%d\n", p->enable, p->menus);
    if (p->pointer) PUT("Pointer=1\n");
    if (p->split) PUT("SplitDashWeaponR=1\n");
    if (p->sheathed_attack) PUT("SheathedAttackA=1\n");
    if (p->art_keys) PUT("HunterArtKeys=1\n");
    if (p->sprint_sheathe) PUT("SprintSheathes=1\n");
    if (p->open_talk_union) PUT("OpenTalkAlsoInteract=1\n");
    if (p->target_log) PUT("TargetLog=1\n");
    // (a comment, not a setting: the default categories are built in, so an ini that changes nothing stays short; the
    //  OpenTalk action is off with an empty ConfirmTargets)
    PUT("; ConfirmTargets: the interactable categories OpenTalk opens or talks to, e.g. 5,8,9,13,17\n");
    PUT(";   5 the supply box, 8 a bed, 9 the delivery box, 13 an NPC, 17 the carrier (those are the default);\n");
    PUT(";   empty: OpenTalk off\n");
    PUT("; OpenTalkAlsoInteract=1: the interact key presses A at an open/talk target too (default: it gives it up)\n");
    PUT("; TargetLog=1: log the interactable's category as it changes, for filling ConfirmTargets in\n");
    if (p->confirm_mask != ACT_CONFIRM_TARGETS) {
        PUT("ConfirmTargets=");
        bool first = true;
        for (int c = 1; c < 64; c++)
            if (p->confirm_mask >> c & 1) { PUT("%s%d", first ? "" : ",", c); first = false; }
        PUT("\n");
    }
    if (p->shared_frames) PUT("SharedInteractFrames=%d\n", p->shared_frames);
    if (p->log) PUT("Log=1\n");
    if (p->scheme) PUT("Scheme=%s\n", p->scheme == ACT_SCHEME_PAD ? "Controller" : "Keyboard");
    if (p->layout) PUT("Layout=%s\n", p->layout == ACT_LAYOUT_SIMPLE ? "Simple" : "Advanced");
    static const char *const sect[2] = {"Pad", "Kbm"};
    for (int d = 0; d < 2; d++) {
        for (int w = -1; w < ACT_WEAPONS; w++) {
            const ActBinding *row = w < 0 ? p->dev[d].base : p->dev[d].weapon[w];
            bool any = false;
            for (int i = 0; i < ACT_COUNT; i++) any |= row[i].set;
            if (!any) continue;
            if (w < 0) PUT("\n[Actions.%s]\n", sect[d]);
            else PUT("\n[Actions.%s.Weapon.%s]\n", sect[d], weapon_names[w]);
            for (unsigned k = 0; k < sizeof order / sizeof *order; k++) {
                int i = order[k];
                if (!row[i].set) continue;
                char v[256];
                act_format_binding(&row[i], v, sizeof v);
                PUT("%s = %s\n", defs[i].name, v);
            }
        }
    }
#undef PUT
    return n < size ? n : size ? size - 1 : 0;
}

bool act_save(const char *path, const ActProfile *p) {
    char *old = read_file(path);
    size_t cap = (old ? strlen(old) : 0) + 65536;
    char *out = malloc(cap);
    if (!out) return free(old), false;
    size_t n = 0;
    bool skip = false;
    for (const char *s = old ? old : ""; *s;) {  // every line outside the [Actions*] sections, as it is
        const char *nl = strchr(s, '\n');
        size_t len = nl ? (size_t)(nl - s) + 1 : strlen(s);
        const char *t = s;
        while (*t == ' ' || *t == '\t') t++;
        if (*t == '[') skip = actions_section(t + 1);
        if (!skip) memcpy(out + n, s, len), n += len;
        s += len;
    }
    while (n && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) n--;
    if (n) out[n++] = '\n', out[n++] = '\n';
    n += act_format(p, out + n, cap - n);
    free(old);
    char tmp[1200];
    snprintf(tmp, sizeof tmp, "%s.actions.tmp", path);
    // ("x": a file made here, never one or a link left there, which is removed first: not written through)
    FILE *f = fopen(tmp, "wbx");
    if (!f && remove(tmp) == 0) f = fopen(tmp, "wbx");
    if (!f) return free(out), false;
    bool ok = fwrite(out, 1, n, f) == n && fflush(f) == 0;
#ifdef _WIN32
    ok = _commit(_fileno(f)) == 0 && ok;
#else
    ok = fsync(fileno(f)) == 0 && ok;
#endif
    ok = fclose(f) == 0 && ok;
    free(out);
    // (replaced in one step, as config_save does: the old file stays until the new one is complete)
#ifdef _WIN32
    if (ok) ok = MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    if (ok) ok = rename(tmp, path) == 0;
#endif
    if (!ok) remove(tmp);
    return ok;
}

// ---- the profile in use. The sampler (window thread) reads it at every update and a controls screen may replace it:
// a short spin lock around both. The game thread reads a few flags of it without the lock (enable, menus, pointer, log,
// sheathed_attack): bools, so a frame with the old value is all a race can give.
static ActProfile prof;
static bool prof_on;
static atomic_int prof_confirm = -1;  // the settings menu's confirm position from the Confirm binding (MENU_CONFIRM_*), -1 none
static atomic_bool prof_split;  // act_split_in(prof), for the game thread
static bool act_crouch_own_in(const ActProfile *p);
static atomic_bool crouch_own_on;    // Crouch has a binding of its own (not only the one it follows from Dodge)
static atomic_bool crouch_split_on;  // act_crouch_split_in(prof)
static atomic_bool crouch_clash;     // Interact and Crouch end up on one input for some device or weapon class
static atomic_ullong share_tab[ACT_VARS][2];  // act_interact_share, per weapon variant: the ActMask's low and high half
static atomic_int shared_frames_now = 1;
// the interactable the hunter stands by (player+0x32B4): its category, -1 for none (0 is "none" in the game's field)
static atomic_int target_category = -1;
static atomic_ullong confirm_mask_now;  // ConfirmTargets, as loaded
static atomic_bool open_talk_union_on;  // OpenTalkAlsoInteract, as loaded
// OpenTalk has a binding of its own on some device or weapon class. Without one the split is off (no ST_CONFIRM):
// Interact presses A everywhere as before OpenTalk existed, so an ini that moved Interact to another input keeps
// opening boxes and talking with it (#417)
static atomic_bool open_talk_bound;
static bool open_talk_bound_in(const ActProfile *p) {
    for (int d = 0; d < 2; d++) {
        if (p->dev[d].base[ACT_OPEN_TALK].set) return true;
        for (int w = 0; w < ACT_WEAPONS; w++)
            if (p->dev[d].weapon[w][ACT_OPEN_TALK].set) return true;
    }
    return false;
}
static atomic_flag prof_lock = ATOMIC_FLAG_INIT;
static void lock(void) { while (atomic_flag_test_and_set_explicit(&prof_lock, memory_order_acquire)) {} }
static void unlock(void) { atomic_flag_clear_explicit(&prof_lock, memory_order_release); }
bool act_enabled(void) { return prof_on; }
const ActProfile *act_profile(void) { return &prof; }
static const ActBinding *binding_in(const ActProfile *p, int dev, int id, int v, int *from);
// Two bindings press the same thing: the same inputs, or one a chord that has the other's inputs
static bool chords_overlap(const ActChord *x, const ActChord *y) {
    const ActChord *a = x->n <= y->n ? x : y, *b = x->n <= y->n ? y : x;  // a the smaller: all of its inputs in b
    for (int i = 0; i < a->n; i++) {
        bool in = false;
        for (int k = 0; k < b->n; k++) in |= a->code[i] == b->code[k];
        if (!in) return false;
    }
    return a->n > 0;
}
// The hunt actions that share an input with Interact for a weapon variant, either device (AttackA is Interact's own
// pair: with the weapon away it is not delivered anyway; actions that are the same binding by following are not shared)
static ActMask share_in(const ActProfile *p, int v) {
    ActMask m = 0;
    bool split = act_crouch_split_in(p);
    for (int d = 0; d < 2; d++) {
        int fi = ACT_INTERACT;
        const ActBinding *bi = binding_in(p, d, ACT_INTERACT, v, &fi);
        if (!bi) continue;
        for (int j = 0; j < ACT_COUNT; j++) {
            if (j == ACT_INTERACT || j == ACT_ATTACK_A || defs[j].view != ACT_VIEW_MB1 || j == ACT_WEAPON_R) continue;
            if (j == ACT_OPEN_TALK) continue;  // (the confirm key shares A with Interact by design: no gate on it)
            if (split && (j == ACT_DODGE || j == ACT_CROUCH)) continue;  // (told apart by the stick: nothing to try first)
            int fj = j;
            const ActBinding *bj = binding_in(p, d, j, v, &fj);
            if (!bj || fj == fi) continue;
            for (int a = 0; a < bi->n; a++)
                for (int e = 0; e < bj->n; e++)
                    if (chords_overlap(&bi->alt[a], &bj->alt[e])) m |= ACT_BIT(j);
        }
    }
    return m;
}
ActMask act_interact_share(int var) {
    if (var < 0 || var >= ACT_VARS) return 0;
    return (ActMask)atomic_load(&share_tab[var][1]) << 64 | atomic_load(&share_tab[var][0]);
}
int act_shared_frames(void) { return atomic_load(&shared_frames_now); }

ActMask act_gate(ActGate *g, ActMask active, ActMask share, bool changed, uint64_t frame, int delay) {
    const ActMask I = ACT_BIT(ACT_INTERACT);
    bool amb = (active & I) && (active & share);
    if (g->phase == 4 && frame < g->until) {  // a press that ended while it was tried: the others get a short press
        return (active & ~I) | g->held;
    }
    if (!amb) {
        if (g->phase == 1 && !changed && g->held) {  // (released before it was known)
            g->phase = 4, g->until = frame + 3;
            return (active & ~I) | g->held;
        }
        g->phase = 0, g->held = 0;
        return active;
    }
    if (g->phase == 0 || g->phase == 4) g->phase = 1, g->since = frame, g->held = 0;
    if (g->phase == 1) {
        g->held |= active & share;
        if (changed) g->phase = 2;
        else if (frame - g->since >= (uint64_t)(delay > 0 ? delay : 5)) g->phase = 3;
    }
    if (g->phase == 3) return active & ~I;
    return active & ~share;
}
// Crouch (its own binding, or Dodge's that it follows) and Interact on one input, for some device or weapon class; the
// split profile only. *which gets a short description of the first one found
static bool act_crouch_clash_in(const ActProfile *p, char *which) {
    if (!act_crouch_split_in(p)) return false;
    for (int d = 0; d < 2; d++)
        for (int v = 0; v < ACT_VARS; v++) {
            if (v > 0 && !p->dev[d].has_weapon[v - 1]) continue;
            int fi = ACT_INTERACT, fc = ACT_CROUCH;
            const ActBinding *bi = binding_in(p, d, ACT_INTERACT, v, &fi), *bc = binding_in(p, d, ACT_CROUCH, v, &fc);
            if (!bi || !bc) continue;
            for (int a = 0; a < bi->n; a++)
                for (int e = 0; e < bc->n; e++)
                    if (chords_overlap(&bi->alt[a], &bc->alt[e])) {
                        if (which) {
                            char one[64];
                            act_format_input(bc->alt[e].code[0], one, sizeof one);
                            snprintf(which, 160, "%s%s%s", one, fc != ACT_CROUCH ? " (Crouch follows " : "", fc != ACT_CROUCH ? act_name(fc) : "");
                            if (fc != ACT_CROUCH) strncat(which, ")", 160 - strlen(which) - 1);
                        }
                        return true;
                    }
        }
    return false;
}
// What the controller's MenuConfirm is bound to, as the settings menu's confirm position: the bottom button (pad:south)
// or the right one (pad:east); any other input, None and the default are -1 (the menu keeps its own setting)
static int confirm_policy_in(const ActProfile *p) {
    const ActBinding *b = binding_in(p, 0, ACT_MENU_CONFIRM, 0, NULL);
    if (!b || b->n < 1 || b->alt[0].n != 1) return -1;
    int c = b->alt[0].code[0];
    return c == ACT_PAD + SDL_GAMEPAD_BUTTON_SOUTH ? MENU_CONFIRM_SOUTH : c == ACT_PAD + SDL_GAMEPAD_BUTTON_EAST ? MENU_CONFIRM_EAST : -1;
}
int act_menu_confirm_policy(void) { return atomic_load(&prof_confirm); }
void act_use_profile(const ActProfile *p) {
    lock();
    prof = *p;
    prof_on = p->enable;
    atomic_store(&prof_split, act_split_in(p));
    atomic_store(&prof_confirm, p->enable ? confirm_policy_in(p) : -1);
    atomic_store(&crouch_split_on, act_crouch_split_in(p));
    atomic_store(&crouch_own_on, act_crouch_own_in(p));
    atomic_store(&crouch_clash, act_crouch_clash_in(p, NULL));
    for (int v = 0; v < ACT_VARS; v++) {
        ActMask m = share_in(p, v);
        atomic_store(&share_tab[v][0], (uint64_t)m), atomic_store(&share_tab[v][1], (uint64_t)(m >> 64));
    }
    atomic_store(&shared_frames_now, p->shared_frames > 0 ? p->shared_frames : 1);
    atomic_store(&confirm_mask_now, p->confirm_mask);
    atomic_store(&open_talk_union_on, p->open_talk_union);
    atomic_store(&open_talk_bound, open_talk_bound_in(p));
    unlock();
}
// Dash and the weapon R-action are one game input (the R-role getter) unless the profile asks for two: the flag, or a
// WeaponR binding of its own for any device or weapon class
bool act_split_in(const ActProfile *p) {
    if (p->split) return true;
    for (int d = 0; d < 2; d++) {
        if (p->dev[d].base[ACT_WEAPON_R].set) return true;
        for (int w = 0; w < ACT_WEAPONS; w++)
            if (p->dev[d].weapon[w][ACT_WEAPON_R].set) return true;
    }
    return false;
}
bool act_split(void) { return prof_on && atomic_load(&prof_split); }
// Crouch is told apart from Dodge once Crouch has a binding of its own for any device or weapon class, or Dodge and
// Interact are on one input (then the state, not a delay, decides which of them the press is)
static bool dodge_interact_overlap(const ActProfile *p) {
    for (int d = 0; d < 2; d++)
        for (int v = 0; v < ACT_VARS; v++) {
            if (v > 0 && !p->dev[d].has_weapon[v - 1]) continue;
            int fi = ACT_INTERACT, fd = ACT_DODGE;
            const ActBinding *bi = binding_in(p, d, ACT_INTERACT, v, &fi), *bd = binding_in(p, d, ACT_DODGE, v, &fd);
            if (!bi || !bd || fi == fd) continue;
            for (int a = 0; a < bi->n; a++)
                for (int e = 0; e < bd->n; e++)
                    if (chords_overlap(&bi->alt[a], &bd->alt[e])) return true;
        }
    return false;
}
static bool act_crouch_own_in(const ActProfile *p) {
    for (int d = 0; d < 2; d++) {
        if (p->dev[d].base[ACT_CROUCH].set && p->dev[d].base[ACT_CROUCH].n > 0) return true;
        for (int w = 0; w < ACT_WEAPONS; w++)
            if (p->dev[d].weapon[w][ACT_CROUCH].set && p->dev[d].weapon[w][ACT_CROUCH].n > 0) return true;
    }
    return false;
}
bool act_crouch_split_in(const ActProfile *p) {
    if (dodge_interact_overlap(p)) return true;
    for (int d = 0; d < 2; d++) {
        if (p->dev[d].base[ACT_CROUCH].set) return true;
        for (int w = 0; w < ACT_WEAPONS; w++)
            if (p->dev[d].weapon[w][ACT_CROUCH].set) return true;
    }
    return false;
}
bool act_crouch_split(void) { return prof_on && atomic_load(&crouch_split_on); }

uint32_t act_virtual_bits(ActMask active) {
    return act_split() && (active >> ACT_WEAPON_R & 1) ? ACT_VBIT_WEAPON_R : 0;
}
bool act_art_keys(void) { return prof_on && prof.art_keys; }

bool act_sprint_sheathe(ActSprintSheathe *s, int view, ActMask active, uint64_t frame) {
    if (!prof_on || !prof.sprint_sheathe) {
        s->dash = s->ask = false;
        return false;
    }
    bool dash = active >> ACT_DASH & 1, weapon_r = active >> ACT_WEAPON_R & 1;
    bool out = view == ACT_VIEW_MB1;  // (weapon out, the bar closed: not ACT_VIEW_BAR, the Prowler or no hunter)
    if (frame != s->frame) {  // (a new update: a new press of Dash, with the weapon out and not the weapon R-action)
        s->frame = frame;
        s->ask = dash && !s->dash && out && !weapon_r;
        s->dash = dash;
    }
    return s->ask;
}
static bool sheathe_press(ActSheatheKey *s, int id, int view, ActMask active, uint64_t frame) {
    bool held = prof_on && (active >> id & 1);
    if (frame != s->frame) {
        s->frame = frame;
        s->ask = held && !s->held && view == ACT_VIEW_MB1;
        s->held = held;
    }
    return s->ask;
}
bool act_sheathe_key(ActSheatheKey *s, int view, ActMask active, uint64_t frame) { return sheathe_press(s, ACT_SHEATHE, view, active, frame); }
bool act_sheathe_run_key(ActSheatheKey *s, int view, ActMask active, uint64_t frame) { return sheathe_press(s, ACT_SHEATHE_RUN, view, active, frame); }
bool act_chord_rxa(ActSheatheKey *s, int view, ActMask active, uint64_t frame) {
    bool held = prof_on && (active >> ACT_CHORD_RXA & 1);
    if (frame != s->frame) {  // (a hunter with a weapon: not the Prowler or no hunter, ACT_VIEW_HUNT_ANY; nor the bar's)
        s->frame = frame;
        s->ask = held && !s->held && (view == ACT_VIEW_MB1 || view == ACT_VIEW_SHEATHED);
        s->held = held;
    }
    return s->ask;
}
bool act_target_log(void) { return prof_on && prof.target_log; }
void act_format_targets(uint64_t mask, char *buf, size_t size) {
    if (!size) return;
    size_t n = 0;
    buf[0] = 0;
    for (int c = 1; c < 64; c++) {
        if (!(mask >> c & 1)) continue;
        int w = snprintf(buf + n, size - n, "%s%d", n ? "," : "", c);
        if (w < 0 || (size_t)w >= size - n) break;
        n += (size_t)w;
    }
}
// (strict, for the settings screen: only numbers 1-63 and separators, so a typo is an error rather than a list that
// silently drops what follows it)
bool act_parse_targets(const char *text, uint64_t *mask) {
    for (const char *s = text; *s;) {
        if (isspace((unsigned char)*s) || *s == ',' || *s == ';' || *s == '|') { s++; continue; }
        if (!isdigit((unsigned char)*s)) return false;
        char *end = NULL;
        unsigned long c = strtoul(s, &end, 10);
        if (c < 1 || c > 63) return false;
        s = end;
    }
    *mask = parse_categories(text);
    return true;
}
// The confirm key's target: one category, 0 (nothing to interact with) is never a confirm target
void act_set_target(uint32_t category) { atomic_store(&target_category, category && category < 64 ? (int)category : -1); }
static bool target_is_confirm(void) {
    if (!atomic_load(&open_talk_bound)) return false;  // (OpenTalk unbound: no split, Interact as it always was)
    int c = atomic_load(&target_category);
    return c > 0 && (atomic_load(&confirm_mask_now) >> c & 1);
}
void act_get_profile(ActProfile *out) {
    lock();
    *out = prof;
    unlock();
}

// The binding an action has for a device and weapon variant (v 0: none): the weapon class's own if it has one, else
// the base's, else that of the first action it follows that has one; none at all is "the default" (a NULL).
static const ActBinding *binding_in(const ActProfile *p, int dev, int id, int v, int *from) {
    const ActBinding *own = v > 0 && p->dev[dev].weapon[v - 1][id].set ? &p->dev[dev].weapon[v - 1][id]
                            : p->dev[dev].base[id].set ? &p->dev[dev].base[id] : NULL;
    if (own) {
        if (from) *from = id;
        return own;
    }
    for (int k = 0; k < 3 && defs[id].fb[k] >= 0; k++) {
        const ActBinding *b = binding_in(p, dev, defs[id].fb[k], v, from);
        if (b) return b;
    }
    return NULL;
}
const ActBinding *act_effective(const ActProfile *p, int dev, int id, int var, int *from) {
    return binding_in(p, dev, id, var, from);
}
// What the sampler reads: the binding, else the device's own default (act_default_binding), else NULL (Tier 0's button)
static const ActBinding *binding_of(int dev, int id, int v) {
    const ActBinding *b = binding_in(&prof, dev, id, v, NULL);
    return b ? b : act_default_binding(id, dev);
}

static bool is_physical(int c) { return c < ACT_SW || c >= ACT_SW + 0x60; }

int act_validate(const ActProfile *p) {
    int warnings = 0;
    for (int d = 0; d < 2; d++)
        for (int v = 0; v < ACT_VARS; v++) {
            if (v > 0 && !p->dev[d].has_weapon[v - 1]) continue;
            for (int i = 0; i < ACT_COUNT; i++) {
                int fi = i;
                const ActBinding *bi = binding_in(p, d, i, v, &fi);
                if (!bi) continue;
                if (fi == i)
                    for (int a = 0; a < bi->n; a++)
                        for (int k = 0; k < bi->alt[a].n; k++) {
                            int c = bi->alt[a].code[k];
                            if (c < SDL_SCANCODE_COUNT && key_reserved(c))
                                say("[actions] %s uses %s, which the recomp keeps for itself (%s)", defs[i].name,
                                    SDL_GetScancodeName((SDL_Scancode)c), key_reserved(c)), warnings++;
                        }
                for (int j = i + 1; j < ACT_COUNT; j++) {
                    int fj = j;
                    const ActBinding *bj = binding_in(p, d, j, v, &fj);
                    if (!bj || defs[i].view != defs[j].view || fi == fj) continue;
                    // (two actions that follow others: the conflict is the one of those, reported there)
                    if ((fi != i || fj != j) && defs[fi].view == defs[fj].view) continue;
                    // (A with the weapon out and A with it away are never read together)
                    if (!p->sheathed_attack && ((i == ACT_ATTACK_A && j == ACT_INTERACT) || (i == ACT_INTERACT && j == ACT_ATTACK_A))) continue;
                    // (nor A with the weapon out and Crouch, which is weapon away only)
                    if (!p->sheathed_attack && ((i == ACT_ATTACK_A && j == ACT_CROUCH) || (i == ACT_CROUCH && j == ACT_ATTACK_A))) continue;
                    // (Interact, OpenTalk, Dodge and Crouch share A on purpose: the target and the stick decide which one
                    // delivers it - see scopes[])
                    {
                        int a = i, b = j;
                        bool pair = ((a == ACT_INTERACT || a == ACT_DODGE || a == ACT_CROUCH) && b == ACT_OPEN_TALK) ||
                                    (a == ACT_OPEN_TALK && (b == ACT_INTERACT || b == ACT_DODGE || b == ACT_CROUCH));
                        if (pair) continue;
                    }
                    for (int a = 0; a < bi->n; a++)
                        for (int e = 0; e < bj->n; e++) {
                            const ActChord *x = &bi->alt[a], *y = &bj->alt[e];
                            if (x->n != y->n) continue;  // (a chord and a single input differ: the chord is more specific)
                            bool eq = true;
                            for (int k = 0; k < x->n && eq; k++) {
                                bool found = false;
                                for (int m = 0; m < y->n; m++) found |= x->code[k] == y->code[m];
                                eq = found;
                            }
                            if (!eq) continue;
                            char one[64];
                            act_format_input(x->code[0], one, sizeof one);
                            say("[actions] conflict: %s and %s are both on %s%s%s", defs[i].name, defs[j].name, one,
                                v ? " for " : "", v ? weapon_names[v - 1] : ""), warnings++;
                        }
                }
            }
        }
    {
        char which[160];
        if (act_crouch_clash_in(p, which))
            say(strstr(which, "follows") ? "[actions] note: Crouch is on %s, which Interact has too: standing still that input only interacts; bind Crouch to an input of its own to crouch"
                                         : "[actions] conflict: Crouch and Interact are both on %s: standing still Interact wins and Crouch does not fire", which), warnings++;
    }
    for (int i = 0; i < ACT_COUNT; i++)
        if (*defs[i].shared && (p->dev[0].base[i].set || p->dev[1].base[i].set) && defs[i].view == ACT_VIEW_MB1 &&
            !(i == ACT_DASH && act_split_in(p)))
            say("[actions] note: %s is the same game input as %s", defs[i].name, defs[i].shared), warnings++;
    return warnings;
}

void act_init(const char *ini_path) {
    static ActProfile p;
    if (!ini_path || !act_load(ini_path, &p)) act_parse("", &p);
    const char *e = getenv("MHGU_ACTIONS");
    if (e) p.enable = atoi(e) != 0;
    if ((e = getenv("MHGU_ACTIONS_MENUS"))) p.menus = atoi(e) != 0;
    if ((e = getenv("MHGU_ACTIONS_POINTER"))) p.pointer = atoi(e) != 0;
    if ((e = getenv("MHGU_ACTION_LOG"))) p.log = atoi(e) != 0;
    act_use_profile(&p);
    if (p.enable) {
        say("[actions] on (menus %s, pointer %s)", p.menus ? "on" : "off", p.pointer ? "on" : "off");
        if (!p.menus && act_menu_bound(&p))
            say("[actions] note: menu bindings are set but ManageMenus is off: the game's menus ignore them "
                "(turn on 'Also in the game's menus' in Controls > Game actions)");
        act_validate(&p);
    }
}

// ---- the Simple layout
static const ActRow rows[] = {
    // hunt and town
    {"AttackX", "Attack X / draw weapon (X)", 0, ACT_ATTACK_X, {ACT_TOWN_X, -1, -1}},
    {"AttackA", "Attack A, weapon out (A)", 0, ACT_ATTACK_A, {-1, -1, -1}},
    {"ChordXA", "X + A together on one input", 0, ACT_CHORD_XA, {-1, -1, -1}},
    {"ChordRXA", "R + X + A together on one input", 0, ACT_CHORD_RXA, {-1, -1, -1}},
    {"Dodge", "Dodge / roll (B)", 0, ACT_DODGE, {-1, -1, -1}},
    {"Crouch", "Crouch, standing still (B)", 0, ACT_CROUCH, {-1, -1, -1}},
    {"ItemBarRight", "Item bar: next item, L held (A)", 0, ACT_ITEMBAR_RIGHT, {-1, -1, -1}},
    {"ItemBarLeft", "Item bar: previous item, L held (Y)", 0, ACT_ITEMBAR_LEFT, {-1, -1, -1}},
    {"ItemUse", "Use item / sheathe (Y)", 0, ACT_ITEM_USE, {ACT_TOWN_Y, -1, -1}},
    {"Sheathe", "Sheathe weapon", 0, ACT_SHEATHE, {-1, -1, -1}},
    {"SheatheRun", "Sheathe and run, holds the Valor sheathe", 0, ACT_SHEATHE_RUN, {-1, -1, -1}},
    {"Interact", "Gather / open / talk, weapon away (A)", 0, ACT_INTERACT, {-1, -1, -1}},
    {"OpenTalk", "Open / talk (default same as gather)", 0, ACT_OPEN_TALK, {-1, -1, -1}},
    {"Sprint", "Sprint (R)", 0, ACT_DASH, {ACT_TOWN_RUN, -1, -1}},
    {"WeaponR", "Weapon action: guard, charge, aim (R)", 0, ACT_WEAPON_R, {-1, -1, -1}},
    {"FieldL", "L button: camera, item select (L)", 0, ACT_FIELD_L, {ACT_TOWN_L, -1, -1}},
    {"FieldZL", "ZL button (ZL)", 0, ACT_FIELD_ZL, {ACT_TOWN_ZL, -1, -1}},
    {"FieldZR", "ZR button (ZR)", 0, ACT_FIELD_ZR, {ACT_TOWN_ZR, -1, -1}},
    {"CrossUp", "D-pad up", 0, ACT_CROSS_UP, {ACT_TOWN_UP, -1, -1}},
    {"CrossDown", "D-pad down", 0, ACT_CROSS_DOWN, {ACT_TOWN_DOWN, -1, -1}},
    {"CrossLeft", "D-pad left", 0, ACT_CROSS_LEFT, {ACT_TOWN_LEFT, -1, -1}},
    {"CrossRight", "D-pad right", 0, ACT_CROSS_RIGHT, {ACT_TOWN_RIGHT, -1, -1}},
    {"FieldL3", "Left stick click (L3)", 0, ACT_FIELD_L3, {ACT_TOWN_L3, ACT_MENU_L3, -1}},
    {"FieldR3", "Right stick click (R3)", 0, ACT_FIELD_R3, {ACT_TOWN_R3, ACT_MENU_R3, -1}},
    {"HunterArt1", "Hunter Art 1", 0, ACT_ART1, {-1, -1, -1}},
    {"HunterArt2", "Hunter Art 2", 0, ACT_ART2, {-1, -1, -1}},
    {"HunterArt3", "Hunter Art 3", 0, ACT_ART3, {-1, -1, -1}},
    {"CameraLeft", "Camera left", 0, ACT_CAM_LEFT, {-1, -1, -1}},
    {"CameraRight", "Camera right", 0, ACT_CAM_RIGHT, {-1, -1, -1}},
    {"CameraUp", "Camera up", 0, ACT_CAM_UP, {-1, -1, -1}},
    {"CameraDown", "Camera down", 0, ACT_CAM_DOWN, {-1, -1, -1}},
    // menus and talking
    {"MenuConfirm", "Confirm / talk / examine (A)", 1, ACT_MENU_CONFIRM, {ACT_TOWN_INTERACT, -1, -1}},
    {"MenuCancel", "Cancel / back (B)", 1, ACT_MENU_CANCEL, {ACT_TOWN_CANCEL, -1, -1}},
    {"Pause", "Start menu (+)", 1, ACT_PAUSE, {ACT_MENU_PLUS, ACT_TOWN_PLUS, -1}},
    {"Map", "Minus button (-)", 1, ACT_MAP, {ACT_MENU_MINUS, ACT_TOWN_MINUS, -1}},
    {"MenuX", "Menu action X (X)", 1, ACT_MENU_X, {-1, -1, -1}},
    {"MenuY", "Menu action Y (Y)", 1, ACT_MENU_Y, {-1, -1, -1}},
    {"MenuUp", "Menu up", 1, ACT_MENU_UP, {-1, -1, -1}},
    {"MenuDown", "Menu down", 1, ACT_MENU_DOWN, {-1, -1, -1}},
    {"MenuLeft", "Menu left", 1, ACT_MENU_LEFT, {-1, -1, -1}},
    {"MenuRight", "Menu right", 1, ACT_MENU_RIGHT, {-1, -1, -1}},
    {"MenuTabL", "Tab left (L)", 1, ACT_MENU_TAB_L, {-1, -1, -1}},
    {"MenuTabR", "Tab right (R)", 1, ACT_MENU_TAB_R, {-1, -1, -1}},
    {"MenuPageL", "Page left (ZL)", 1, ACT_MENU_PAGE_L, {-1, -1, -1}},
    {"MenuPageR", "Page right (ZR)", 1, ACT_MENU_PAGE_R, {-1, -1, -1}},
};
_Static_assert(sizeof rows / sizeof *rows <= 64, "act_row_claim and act_rows_unset give a bit per row");
int act_row_count(void) { return (int)(sizeof rows / sizeof *rows); }
const ActRow *act_row(int i) { return i >= 0 && i < act_row_count() ? &rows[i] : NULL; }
const char *act_row_group_name(int g) { return g == 0 ? "Hunt and town" : "Menus"; }
int act_row_of(int id) {
    for (int i = 0; i < act_row_count(); i++) {
        if (rows[i].head == id) return i;
        for (int k = 0; k < 3 && rows[i].members[k] >= 0; k++)
            if (rows[i].members[k] == id) return i;
    }
    return -1;
}
uint32_t act_row_views(int row) {
    uint32_t v = 1u << defs[rows[row].head].view;
    for (int k = 0; k < 3 && rows[row].members[k] >= 0; k++) v |= 1u << defs[rows[row].members[k]].view;
    return v;
}
static bool bind_eq(const ActBinding *a, const ActBinding *b) {
    if (!a || !b) return a == b;
    if (a->n != b->n) return false;
    for (int i = 0; i < a->n; i++) {
        if (a->alt[i].n != b->alt[i].n) return false;
        for (int k = 0; k < a->alt[i].n; k++)
            if (a->alt[i].code[k] != b->alt[i].code[k]) return false;
    }
    return true;
}
static bool in_row(int row, int id) { return act_row_of(id) == row; }

// A Menus-view action with an input of its own: base or a weapon class's, either device. "None" (set, n 0) is an
// explicit "no button", not one that would do anything with the menus on. A Menus action of a hunt and town row
// (MenuL3 / MenuR3 under the stick clicks) with the row's own binding was written by that row: the player chose a hunt
// button there, not a menu one, so it is not counted (the row does not turn the menus on either).
static bool menu_binding_own(const ActProfile *p, int d, int w, int id) {
    const ActBinding *b = w < 0 ? &p->dev[d].base[id] : &p->dev[d].weapon[w][id];
    if (!b->set || b->n == 0) return false;
    int row = act_row_of(id);
    if (row < 0 || rows[row].group != 0 || rows[row].head == id) return true;
    const ActBinding *h = binding_in(p, d, rows[row].head, w + 1, NULL);
    return !bind_eq(h, b);
}
bool act_menu_bound(const ActProfile *p) {
    for (int d = 0; d < 2; d++)
        for (int i = 0; i < ACT_COUNT; i++) {
            if (defs[i].view != ACT_VIEW_MB2) continue;
            if (menu_binding_own(p, d, -1, i)) return true;
            for (int w = 0; w < ACT_WEAPONS; w++)
                if (menu_binding_own(p, d, w, i)) return true;
        }
    return false;
}

ActRowState act_row_state(const ActProfile *p, int dev, int row, ActBinding *shown) {
    const ActRow *r = &rows[row];
    const ActBinding *h = binding_in(p, dev, r->head, 0, NULL);
    if (shown) {
        if (h) *shown = *h;
        else memset(shown, 0, sizeof *shown);
    }
    for (int k = 0; k < 3 && r->members[k] >= 0; k++)
        if (!bind_eq(h, binding_in(p, dev, r->members[k], 0, NULL))) return ACT_ROW_CUSTOM;
    return !h ? ACT_ROW_DEFAULT : h->n ? ACT_ROW_BOUND : ACT_ROW_UNSET;
}

void act_row_set(ActProfile *p, int dev, int row, const ActBinding *b) {
    const ActRow *r = &rows[row];
    ActBinding copy;
    if (b) copy = *b, copy.set = true;
    ActDevice *d = &p->dev[dev];
    if (b) d->base[r->head] = copy;
    else memset(&d->base[r->head], 0, sizeof d->base[r->head]);
    for (int k = 0; k < 3 && r->members[k] >= 0; k++) {
        int m = r->members[k], from = m;
        memset(&d->base[m], 0, sizeof d->base[m]);  // (it follows the head, if it does)
        if (b && (!binding_in(p, dev, m, 0, &from) || from != r->head)) d->base[m] = copy;
    }
}

static bool shares_input(const ActBinding *a, const ActBinding *b) {
    for (int x = 0; x < a->n; x++)
        for (int y = 0; y < b->n; y++)
            if (a->alt[x].n == 1 && b->alt[y].n == 1 && a->alt[x].code[0] == b->alt[y].code[0]) return true;
    return false;
}
// Rows a and b are read in a common context, and Simple should keep them apart
static bool rows_overlap(int a, int b, bool sheathed_attack) {
    if (a == b || !(act_row_views(a) & act_row_views(b))) return false;
    int ha = rows[a].head, hb = rows[b].head;
    if ((ha == ACT_CROUCH && hb == ACT_DODGE) || (ha == ACT_DODGE && hb == ACT_CROUCH)) return false;  // (the game's own B: roll moving, crouch standing)
    if ((ha == ACT_CROUCH && hb == ACT_ATTACK_A) || (ha == ACT_ATTACK_A && hb == ACT_CROUCH))
        return sheathed_attack;  // (Crouch with the weapon away, AttackA with it out - unless AttackA also presses A with it away)
    if ((ha == ACT_CROUCH && hb == ACT_INTERACT) || (ha == ACT_INTERACT && hb == ACT_CROUCH)) return true;  // (never share)
    // (the open/talk key is meant to share an input with the roll or the interact key: no clash, and setting one does not
    // take the input from the other - the target decides which of them the press is)
    if ((ha == ACT_OPEN_TALK && (hb == ACT_DODGE || hb == ACT_CROUCH)) ||
        (hb == ACT_OPEN_TALK && (ha == ACT_DODGE || ha == ACT_CROUCH))) return false;
    if ((ha >= ACT_ART1 && ha <= ACT_ART3) || (hb >= ACT_ART1 && hb <= ACT_ART3)) return true;  // (an Art's input is its own)
    if (ha == ACT_ITEMBAR_RIGHT || ha == ACT_ITEMBAR_LEFT || hb == ACT_ITEMBAR_RIGHT || hb == ACT_ITEMBAR_LEFT)
        return (ha == ACT_ITEMBAR_RIGHT && hb == ACT_ITEMBAR_LEFT) || (ha == ACT_ITEMBAR_LEFT && hb == ACT_ITEMBAR_RIGHT);  // (a state of its own: only the bar's two clash)
    if (ha == ACT_INTERACT || hb == ACT_INTERACT) return false;  // (shares by design: the gate, or Dodge once Crouch is split)
    return true;
}
bool act_rows_clash(const ActProfile *p, int dev, int a, int b) {
    if (!rows_overlap(a, b, p->sheathed_attack)) return false;
    int fa = rows[a].head, fb2 = rows[b].head;
    const ActBinding *x = binding_in(p, dev, rows[a].head, 0, &fa), *y = binding_in(p, dev, rows[b].head, 0, &fb2);
    if (!x || !y || fa != rows[a].head || fb2 != rows[b].head) return false;  // (a default, or one that follows another)
    return shares_input(x, y);
}

uint64_t act_row_claim(ActProfile *p, int dev, int row, int code, int (*sw_sources)(void *, int, int, int *, int),
                       void *user, bool dash_zr) {
    uint64_t changed = 0;
    for (int o = 0; o < act_row_count(); o++) {
        if (!rows_overlap(row, o, p->sheathed_attack)) continue;
        int from = rows[o].head;
        const ActBinding *b = binding_in(p, dev, rows[o].head, 0, &from);
        if (from != rows[o].head) continue;  // (it follows another row: that one is the owner)
        if (b && !b->n) continue;            // (already not set)
        ActBinding nb;
        bool hit = false;
        if (!b) b = act_default_binding(rows[o].head, dev);  // (a default of the device's own is taken from like a binding)
        if (b) {
            memset(&nb, 0, sizeof nb);
            nb.set = true;
            for (int a = 0; a < b->n; a++) {
                if (b->alt[a].n == 1 && b->alt[a].code[0] == code) hit = true;
                else nb.alt[nb.n++] = b->alt[a];
            }
        } else if (sw_sources && defs[rows[o].head].def_sw >= 0) {  // its default: the button Tier 0 reads
            int src[16], n = sw_sources(user, role_btn(defs[rows[o].head].def_sw, dash_zr), dev, src, 16);
            for (int i = 0; i < n; i++) hit |= src[i] == code;
            memset(&nb, 0, sizeof nb);
            nb.set = true;
        }
        if (!hit) continue;
        ActBinding town = p->dev[dev].base[ACT_TOWN_RUN];
        act_row_set(p, dev, o, &nb);
        // (sheathe and run takes the hunt's Sprint; the town's, on the same row, has no such action and keeps its input)
        if (rows[row].head == ACT_SHEATHE_RUN && rows[o].head == ACT_DASH) p->dev[dev].base[ACT_TOWN_RUN] = town;
        changed |= 1ull << o;
    }
    return changed;
}

int act_rows_unset(const ActProfile *p, int dev, uint64_t *which) {
    int n = 0;
    uint64_t w = 0;
    for (int i = 0; i < act_row_count(); i++)
        if (act_row_state(p, dev, i, NULL) == ACT_ROW_UNSET) n++, w |= 1ull << i;
    if (which) *which = w;
    return n;
}

int act_layout(const ActProfile *p) { return p->layout ? p->layout : ACT_LAYOUT_ADVANCED; }

// ---- sampling
static uint64_t inject_until[ACT_COUNT];
static ActMask prev_hold[ACT_VARS];

void act_inject(int id, unsigned frames, uint64_t now) {
    if (id >= 0 && id < ACT_COUNT) inject_until[id] = now + (frames ? frames : 8);
}
ActMask act_injected(uint64_t now) {
    ActMask m = 0;
    for (int i = 0; i < ACT_COUNT; i++)
        if (inject_until[i] > now) m |= ACT_BIT(i);
    return m;
}

bool act_uses_input(int code) {
    if (!prof_on) return false;
    bool found = false;
    lock();
    for (int d = 0; d < 2 && !found; d++)
        for (int v = 0; v < ACT_VARS && !found; v++) {
            if (v && !prof.dev[d].has_weapon[v - 1]) continue;
            const ActBinding *row = v ? prof.dev[d].weapon[v - 1] : prof.dev[d].base;
            for (int i = 0; i < ACT_COUNT && !found; i++)
                for (int a = 0; row[i].set && a < row[i].n; a++)
                    for (int k = 0; k < row[i].alt[a].n; k++)
                        if (row[i].alt[a].code[k] == code) found = true;
        }
    unlock();
    return found;
}

// The physical inputs the bindings of a context (for a weapon variant) use: Tier 0's default for any action of that
// context doesn't read them (a button given to Dodge no longer also attacks).
typedef struct { int n; int code[400]; } Claims;
// (the item bar's two actions claim among themselves only: giving the bar's next item an input does not take it from
// the hunt's other actions' defaults, and the other way round)
static int claim_group(int i) { return i == ACT_ITEMBAR_RIGHT || i == ACT_ITEMBAR_LEFT ? ACT_VIEWS : defs[i].view; }
static void claims_of(int view, int v, Claims *cl) {
    cl->n = 0;
    for (int i = 0; i < ACT_COUNT; i++) {
        if (claim_group(i) != view) continue;
        // (the confirm key is meant to share its input with the roll: it must not take that input away from Dodge's
        // default, or giving it A would stop A rolling - the target decides which of the two the press is)
        if (i == ACT_OPEN_TALK) continue;
        for (int d = 0; d < 2; d++) {
            const ActBinding *b = binding_of(d, i, v);
            for (int a = 0; b && a < b->n; a++)
                for (int k = 0; k < b->alt[a].n; k++) {
                    int c = b->alt[a].code[k];
                    if (is_physical(c) && cl->n < 400) cl->code[cl->n++] = c;
                }
        }
    }
}
static bool claimed(const Claims *cl, int c) {
    for (int i = 0; i < cl->n; i++)
        if (cl->code[i] == c) return true;
    return false;
}

static bool sw_held(const ActHost *h, const Claims *cl, int dev, int btn) {  // dev bit 0 pad, bit 1 kbm
    btn = role_btn(btn, h->dash_zr);
    if (!(h->sw_word >> btn & 1)) return false;
    for (int d = 0; d < 2; d++) {
        if (!(dev >> d & 1) || !h->sw_sources) continue;
        int src[16], n = h->sw_sources(h->user, btn, d, src, 16);
        for (int i = 0; i < n; i++)
            if (!claimed(cl, src[i]) && h->held(h->user, src[i])) return true;
    }
    return false;
}
static bool input_held(const ActHost *h, const Claims *cl, int code) {
    if (code >= ACT_SW && code < ACT_SW + 0x60) {
        int dev = (code - ACT_SW) / 0x20, btn = (code - ACT_SW) % 0x20;
        if (dev != 1 && (h->sw_script >> role_btn(btn, h->dash_zr) & 1)) return true;
        return sw_held(h, cl, dev == 2 ? 3 : 1 << dev, btn);
    }
    return h->held(h->user, code);
}
static bool binding_held(const ActHost *h, const Claims *cl, const ActBinding *b) {
    for (int a = 0; a < b->n; a++) {
        bool all = b->alt[a].n > 0;
        for (int k = 0; k < b->alt[a].n && all; k++) all = input_held(h, cl, b->alt[a].code[k]);
        if (all) return true;
    }
    return false;
}

void act_sample(const ActHost *h, ActSnap *out) {
    lock();
    for (int v = 0; v < ACT_VARS; v++) {
        ActMask hold = 0;
        bool own = v == 0 || prof.dev[0].has_weapon[v - 1] || prof.dev[1].has_weapon[v - 1];
        if (!own) {
            out->hold[v] = out->hold[0], out->pulse[v] = out->pulse[0];
            prev_hold[v] = prev_hold[0];
            continue;
        }
        if (!h->suppress && prof_on) {
            static Claims cl[ACT_VIEWS + 1];  // (window thread only, under the lock)
            for (int w = 0; w <= ACT_VIEWS; w++) claims_of(w, v, &cl[w]);
            for (int i = 0; i < ACT_COUNT; i++) {
                const Claims *c = &cl[claim_group(i)];
                for (int d = 0; d < 2; d++) {
                    const ActBinding *b = binding_of(d, i, v);
                    if (b) {
                        if (binding_held(h, c, b)) hold |= ACT_BIT(i);
                    } else if (defs[i].def_sw >= 0 && sw_held(h, c, 1 << d, defs[i].def_sw)) {
                        hold |= ACT_BIT(i);
                    }
                }
                // a scripted press (MHGU_INPUT, the control file, quickhunt) is the game's own button, whatever is
                // bound: it presses the actions that deliver that button
                if (defs[i].def_sw >= 0 && (h->sw_script >> role_btn(defs[i].def_sw, h->dash_zr) & 1)) hold |= ACT_BIT(i);
            }
            hold |= act_injected(h->frame);
        }
        out->hold[v] = hold;
        out->pulse[v] = hold & ~prev_hold[v];
        prev_hold[v] = hold;
    }
    unlock();
}

// ---- the view
// A hunt's A button: AttackA with the weapon out (ACT_VIEW_MB1), Interact with it away (ACT_VIEW_SHEATHED). While
// Interact has no binding of its own it follows AttackA, and the two are one button, as in the game. With the weapon
// away AttackA still presses A together with AttackX or Dash (the draw attacks of some weapons), or always with
// [Actions] SheathedAttackA=1.
static bool applies(int view, int i, ActMask active) {
    if (view == ACT_VIEW_MB1) return i != ACT_INTERACT;
    if (view == ACT_VIEW_SHEATHED && i == ACT_ATTACK_A)
        return prof.sheathed_attack || (active & (ACT_BIT(ACT_ATTACK_X) | ACT_BIT(ACT_DASH) | ACT_BIT(ACT_SHEATHE_RUN))) != 0;
    return true;
}
static int base_view(int view) { return view == ACT_VIEW_SHEATHED || view == ACT_VIEW_HUNT_ANY ? ACT_VIEW_MB1 : view; }

uint32_t act_view_managed(int view, bool dash_zr) {
    uint32_t m = 0;
    for (int i = 0; i < ACT_COUNT; i++)
        if (defs[i].view == base_view(view)) m |= act_ew_bits(i, dash_zr);
    return m;
}

// With the weapon away and Crouch split from Dodge (act_crouch_split): B comes from Crouch while the left stick is
// not pushed (the crouch) and from Dodge while it is (the roll). Where Interact and Crouch are on one input, Interact
// wins: that press is only A. With the weapon out Dodge still delivers B standing (weapon B-actions need it), and Crouch
// on an input of its own delivers nothing (the hunter can't crouch then).
static uint32_t state_of(int view, uint32_t ew, bool bar) {
    uint32_t st = 0;
    if (view == ACT_VIEW_MB1 || view == ACT_VIEW_HUNT_ANY) st |= ST_OUT;
    if (view == ACT_VIEW_SHEATHED || view == ACT_VIEW_HUNT_ANY) st |= ST_AWAY;
    if (bar) st |= ST_BAR;
    st |= (ew & ACT_STICK_L_DIRS) ? ST_MOVING : ST_STILL;
    if (view == ACT_VIEW_SHEATHED) st |= (ew & ACT_STICK_L_DIRS) ? ST_AWAY_MOVING : ST_AWAY_STILL;  // (not when the state is a guess)
    // (weapon away only: with it out the hunter cannot confirm anything, and whatever the player bound to that input
    // keeps working there)
    if ((st & ST_AWAY) && target_is_confirm()) st |= ST_CONFIRM;
    return st;
}
// The bits of action i that count in this state (see scopes[]); where Crouch is split from Dodge the weapon-away
// state also tells them apart by the stick, and Interact wins an input it has with Crouch
static uint32_t scoped_bits(int i, uint32_t bits, uint32_t st, ActMask active) {
    // A confirm target, and the confirm key is the one held: that press is the confirm, not the roll, even where the
    // two are on one input (the roll and the crouch step aside). With OpenTalk on an input of its own this never
    // happens, and the roll stays as it was.
    if ((st & ST_CONFIRM) && (active >> ACT_OPEN_TALK & 1) && (i == ACT_DODGE || i == ACT_CROUCH)) return 0;
    ActScope s = scopes[i];
    uint32_t forbid = s.forbid, req = s.req;
    // (at an open/talk target the interact key gives the press up to OpenTalk, unless the profile wants both keys there)
    if (i == ACT_INTERACT && !atomic_load(&open_talk_union_on)) forbid |= ST_CONFIRM;
    if (act_crouch_split()) {
        if (i == ACT_DODGE) forbid |= ST_AWAY_STILL;
        if (i == ACT_CROUCH) {
            forbid |= ST_AWAY_MOVING;
            // (only when Crouch has a binding of its own: then with the stick pushed it never fires, and Dodge is the
            // roll; nor with the weapon out, where the hunter can't crouch and B is a dodge - Crouch's input would be a
            // second Dodge there, so it may share one with AttackA. Crouch following Dodge's input is not touched: that
            // would stop the roll)
            if (atomic_load(&crouch_own_on)) forbid |= ST_MOVING, req |= ST_AWAY;
            if ((st & ST_AWAY_STILL) && (active >> ACT_INTERACT & 1) && atomic_load(&crouch_clash)) forbid |= ST_AWAY_STILL;
        }
    }
    bool ok = (st & req) == req && !(st & forbid);
    return ok ? bits : bits & ~(s.bits ? s.bits : bits);
}

uint32_t act_view(int view, uint32_t ew, ActMask active, bool dash_zr) {
    uint32_t managed = 0, on = 0;
    bool bar = (view & ACT_VIEW_BAR) != 0;
    view &= ~ACT_VIEW_BAR;
    int base = base_view(view);
    uint32_t st = base == ACT_VIEW_MB1 ? state_of(view, ew, bar) : 0;
    for (int i = 0; i < ACT_COUNT; i++) {
        if (defs[i].view != base) continue;
        uint32_t bits = act_ew_bits(i, dash_zr);
        managed |= bits;
        if (!(active >> i & 1) || !applies(view, i, active)) continue;
        on |= base == ACT_VIEW_MB1 ? scoped_bits(i, bits, st, active) : bits;
    }
    return (ew & ~managed) | on;
}
