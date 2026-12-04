// The bottom screen (bottom_hud.c) on PC: a window of its own, all of it on the UI thread (ui.c ui_run:
// second_display_tick, second_display_event), as SDL wants windows; the game's frame never waits for it: the picture is
// the copy bottom_hud.c left in host memory, uploaded to an SDL_Renderer texture when it changed.
//   [Dual Screen] SecondDisplay = On (settings menu, Display tab), Panels, Background, Wallpaper, Window: config.c
// Two ways to show it ([Dual Screen] Window):
// - FullScreen: filling another monitor than the game's (a small touch screen, a dual-screen handheld's second panel
//   under a desktop session, or any monitor). That window never takes the focus (SDL_WINDOW_NOT_FOCUSABLE): the keyboard
//   and the mouse capture stay with the game. The monitor: the first one the game's window isn't on, looked at again
//   every second (a monitor plugged in or out, the game's window moved onto the bottom screen's monitor).
// - Windowed: an ordinary window the player moves and sizes, on any monitor (issue #518: portrait desktop monitors);
//   click it and F11 (or Alt+Enter) puts it full screen on its monitor and back. Its place, size and full screen are
//   kept in bottom_window.txt beside window.txt. Keys pressed while it has the focus go on to the game.
// Touches on it, and left clicks, press the panels. The picture is made at the window's shape with its longer side
// 1280 at most, and scaled to the window; a resized window gets a picture of its new shape (bottom_hud.c makes its
// images again), so the panel grid always fits it as large as it goes with the background round it.
//   MHGU_SECOND_DISPLAY_WINDOW=<w>x<h>   (test) a Windowed one of that size where the system puts it, not taking the
//                                        focus, its place not kept: for a PC with one monitor
#include "../../config.h"
#if defined(MHGU_DUAL_SCREEN) && !defined(__ANDROID__)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "../../rt.h"
#include "bottom_hud.h"
#include "second_display.h"

#define SD_LOG(...) LOG("[second-display] " __VA_ARGS__)
#define PICTURE_MAX 1280  // (the picture's longer side at most: the copy and the upload stay small; scaled up to the window)
#define RESIZE_SETTLE_MS 150  // (a new picture size once the window has kept its size this long: not every step of a drag)
#define PLACE_FILE "bottom_window.txt"

static SDL_Window *bw;
static SDL_Renderer *br;
static SDL_Texture *bt;
static uint32_t tex_w, tex_h;  // (bt's size: the picture's until a resize, then the old one until a new picture comes)
static SDL_WindowID bw_id;
static SDL_DisplayID on_display;
static bool bw_windowed;  // (the window was made Windowed: [Dual Screen] Window)
static uint32_t pic_w, pic_h, *frame;
static SecondDisplayState st;
static bool fresh;  // (the window needs the picture again: new, shown again, resized)
static Uint64 next_frame, next_check, resized_at;
static SDL_FingerID finger;  // (the one finger the panels follow, 0 none)
static bool mouse_down;
static bool dismissed;  // (its window closed from outside: not made again until the settings are saved)

// The Windowed window's place, kept between runs (not for a test window)
static struct { int x, y, w, h, full; bool known, dirty; Uint64 changed_at; } place;

bool second_display_window_open(void) { return bw != NULL; }

// The monitor for the bottom screen: the one it is on while that isn't the game's, else the first other one; 0 none.
static int test_w, test_h;  // (MHGU_SECOND_DISPLAY_WINDOW)
static SDL_DisplayID pick_display(void) {
    SDL_Window *game = ui_window();
    SDL_DisplayID g = game ? SDL_GetDisplayForWindow(game) : 0, pick = 0;
    int n = 0;
    SDL_DisplayID *ds = SDL_GetDisplays(&n);
    for (int i = 0; ds && i < n; i++) {
        if (ds[i] == g) continue;
        if (ds[i] == on_display && bw) { pick = ds[i]; break; }
        if (!pick) pick = ds[i];
    }
    SDL_free(ds);
    return pick;
}

static void load_place(void) {
    static bool loaded;
    if (loaded) return;
    loaded = true;
    FILE *f = fopen(PLACE_FILE, "r");
    if (!f) return;
    int x, y, w, h, full;
    if (fscanf(f, "%d %d %d %d %d", &x, &y, &w, &h, &full) == 5 && w >= 64 && h >= 64)
        place.x = x, place.y = y, place.w = w, place.h = h, place.full = full != 0, place.known = true;
    fclose(f);
}

static void save_place(void) {
    if (!place.dirty) return;
    place.dirty = false;
    FILE *f = fopen(PLACE_FILE, "w");
    if (!f) return;
    fprintf(f, "%d %d %d %d %d\n", place.x, place.y, place.w, place.h, place.full);
    fclose(f);
}

// (the Windowed window's own events)
static void track_place(const SDL_Event *e) {
    if (!bw_windowed || test_w) return;
    SDL_WindowFlags f = SDL_GetWindowFlags(bw);
    bool full = f & SDL_WINDOW_FULLSCREEN;
    if (e->type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN || e->type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN) {
        if (place.full != full) place.full = full, place.dirty = true, place.changed_at = SDL_GetTicks();
        return;
    }
    if (full || (f & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED))) return;
    if (e->type == SDL_EVENT_WINDOW_MOVED && (place.x != e->window.data1 || place.y != e->window.data2))
        place.x = e->window.data1, place.y = e->window.data2, place.dirty = true;
    else if (e->type == SDL_EVENT_WINDOW_RESIZED && (place.w != e->window.data1 || place.h != e->window.data2))
        place.w = e->window.data1, place.h = e->window.data2, place.dirty = true;
    else
        return;
    if (!place.known) {  // (the first move or size: the other half from the window itself)
        if (e->type == SDL_EVENT_WINDOW_MOVED) SDL_GetWindowSize(bw, &place.w, &place.h);
        else SDL_GetWindowPosition(bw, &place.x, &place.y);
        place.known = true;
    }
    place.changed_at = SDL_GetTicks();
}

// The picture at the window's size (in pixels), its longer side PICTURE_MAX at most; bottom_hud.c makes its images
// again at the next HUD pass. The texture follows when the first picture of that size is composed.
static bool fit_picture(void) {
    int w = 0, h = 0;
    if (!SDL_GetWindowSizeInPixels(bw, &w, &h) || w <= 0 || h <= 0) return pic_w != 0;
    float k = (float)PICTURE_MAX / (float)(w > h ? w : h);
    if (k > 1.0f) k = 1.0f;
    uint32_t pw = (uint32_t)((float)w * k + 0.5f), ph = (uint32_t)((float)h * k + 0.5f);
    if (pw < 1) pw = 1;
    if (ph < 1) ph = 1;
    if (pw == pic_w && ph == pic_h) return true;
    uint32_t *px = calloc((size_t)pw * ph, 4);
    if (!px) return pic_w != 0;
    free(frame);
    frame = px, pic_w = pw, pic_h = ph;
    bottom_hud_set_size(pic_w, pic_h);
    st.empty_shown = false, fresh = true;
    SD_LOG("picture %ux%u for the window's %dx%d\n", pic_w, pic_h, w, h);
    return true;
}

static void close_window(void) {
    if (!bw) return;
    g_bottom_hud_on = false;
    bottom_hud_touch(false, 0, 0);
    finger = 0, mouse_down = false, resized_at = 0;
    save_place();
    if (bt) SDL_DestroyTexture(bt);
    if (br) SDL_DestroyRenderer(br);
    SDL_DestroyWindow(bw);
    bw = NULL, br = NULL, bt = NULL, tex_w = tex_h = 0, bw_id = 0, on_display = 0;
    SD_LOG("off: the HUD is all on the main screen\n");
}

// Is the kept place on a monitor now, enough of it to reach its title bar? (else the window goes where it would first)
static bool place_shows(void) {
    SDL_Rect r = {place.x, place.y, place.w, place.h}, u, in;
    SDL_DisplayID d = SDL_GetDisplayForRect(&r);
    return d && SDL_GetDisplayUsableBounds(d, &u) && SDL_GetRectIntersection(&r, &u, &in) && in.w >= 64 && in.h >= 32;
}

// d: the monitor (FullScreen: the one it fills; Windowed: where a window with no kept place opens, 0 the game's).
static bool open_window(SDL_DisplayID d, bool windowed) {
    SDL_Rect r;
    if (!d) d = ui_window() ? SDL_GetDisplayForWindow(ui_window()) : SDL_GetPrimaryDisplay();
    if (!SDL_GetDisplayBounds(d, &r) || r.w <= 0 || r.h <= 0) return false;
    // (Wayland places no window itself: full screen on that monitor there; elsewhere a borderless window over it, which
    // needs no mode change and stays put when the game's window has the focus)
    bool wayland = SDL_GetCurrentVideoDriver() && !strcmp(SDL_GetCurrentVideoDriver(), "wayland");
    SDL_WindowFlags flags = SDL_WINDOW_NOT_FOCUSABLE | SDL_WINDOW_BORDERLESS | (wayland ? SDL_WINDOW_FULLSCREEN : 0);
    Sint64 x = wayland ? (Sint64)SDL_WINDOWPOS_CENTERED_DISPLAY(d) : r.x, y = wayland ? (Sint64)SDL_WINDOWPOS_CENTERED_DISPLAY(d) : r.y;
    bool full = false;
    if (windowed) {
        // (an ordinary window: its kept place, else twice the 3DS grid's size (320x214) centred on that monitor, smaller
        // when the monitor is)
        flags = SDL_WINDOW_RESIZABLE | (test_w ? SDL_WINDOW_NOT_FOCUSABLE : 0);
        SDL_Rect u = r;
        SDL_GetDisplayUsableBounds(d, &u);
        r.w = 640, r.h = 428;
        if (r.w > u.w * 9 / 10) r.w = u.w * 9 / 10, r.h = r.w * 214 / 320;
        if (r.h > u.h * 9 / 10) r.h = u.h * 9 / 10, r.w = r.h * 320 / 214;
        x = (Sint64)SDL_WINDOWPOS_CENTERED_DISPLAY(d), y = (Sint64)SDL_WINDOWPOS_CENTERED_DISPLAY(d);
        if (test_w) {
            r.w = test_w, r.h = test_h, x = y = (Sint64)SDL_WINDOWPOS_UNDEFINED;
        } else {
            load_place();
            if (place.known && place_shows()) x = place.x, y = place.y, r.w = place.w, r.h = place.h;
            full = place.full;
        }
    }
    SDL_PropertiesID p = SDL_CreateProperties();
    SDL_SetStringProperty(p, SDL_PROP_WINDOW_CREATE_TITLE_STRING, "MHGU Recomp bottom screen");
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_X_NUMBER, x);
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_Y_NUMBER, y);
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, r.w);
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, r.h);
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, (Sint64)(flags | SDL_WINDOW_HIDDEN));
    bw = SDL_CreateWindowWithProperties(p);
    SDL_DestroyProperties(p);
    if (!bw) { SD_LOG("no window: %s\n", SDL_GetError()); return false; }
    bw_windowed = windowed;
    if (windowed) {
        SDL_SetWindowMinimumSize(bw, 160, 107);
        if (full) SDL_SetWindowFullscreen(bw, true);  // (borderless on its monitor, as it was left)
    }
    // (shown without taking the focus from the game: the player clicks it when they want it)
    const char *was = SDL_GetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN);
    char keep[16];
    snprintf(keep, sizeof keep, "%s", was ? was : "");
    SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
    SDL_ShowWindow(bw);
    if (was) SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, keep);
    else SDL_ResetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN);
    br = SDL_CreateRenderer(bw, NULL);
    if (!br) { SD_LOG("no renderer: %s\n", SDL_GetError()); SDL_DestroyWindow(bw), bw = NULL; return false; }
    SDL_SetRenderVSync(br, 0);  // (never waits for this monitor: the UI thread's loop goes on)
    bw_id = SDL_GetWindowID(bw), on_display = SDL_GetDisplayForWindow(bw), fresh = true, st.empty_shown = false;
    if (!fit_picture()) { close_window(); return false; }
    const char *name = SDL_GetDisplayName(on_display);
    int wx = 0, wy = 0, ww = 0, wh = 0;
    SDL_GetWindowPosition(bw, &wx, &wy), SDL_GetWindowSize(bw, &ww, &wh);
    SD_LOG("%s window on %s (%dx%d at %d,%d, %s), picture %ux%u: the panels' HUD parts leave the main screen\n",
           windowed ? (full ? "a full screen" : "a") : "a full-monitor", name ? name : "?", ww, wh, wx, wy,
           SDL_GetRendererName(br), pic_w, pic_h);
    g_bottom_hud_on = true;
    return true;
}

void second_display_tick(void) {
    Uint64 now = SDL_GetTicks();
    static bool env_read;
    if (!env_read) {
        env_read = true;
        const char *e = getenv("MHGU_SECOND_DISPLAY_WINDOW");
        if (e && sscanf(e, "%dx%d", &test_w, &test_h) == 2 && test_w > 0 && test_h > 0) SD_LOG("test: a %dx%d window\n", test_w, test_h);
        else test_w = test_h = 0;
        atexit(save_place);
    }
    bool asked = config_second_display_take_request();
    if (asked || now >= next_check) {
        next_check = now + 1000;
        if (asked) dismissed = false;
        SDL_DisplayID d = pick_display();
        if (config_second_display_available() != (d != 0)) SD_LOG("%s\n", d ? "a second monitor is there" : "no second monitor");
        config_set_second_display_available(d != 0);
        bool windowed = g_config.bottom_window == BOTTOM_WINDOW_WINDOWED || test_w;
        bool want = g_config.second_display && (d || windowed) && !dismissed && !getenv("MHGU_BOTTOM_HUD_TEST");
        // (FullScreen follows the monitor it should be on; a Windowed one stays where the player put it)
        if (bw && (!want || bw_windowed != windowed || (!windowed && d != on_display))) close_window();
        if (want && !bw) open_window(d, windowed);
    }
    if (place.dirty && now - place.changed_at >= 1000) save_place();
    if (!bw) return;
    if (resized_at && now - resized_at >= RESIZE_SETTLE_MS) resized_at = 0, fit_picture();
    if (now < next_frame) return;
    next_frame = now + 16;  // (about 60 times a second)
    bool got = second_display_compose(frame, pic_w, pic_h, &st);
    if (!got && !fresh) return;
    fresh = false;
    if (got || !bt) {
        if (!bt || tex_w != pic_w || tex_h != pic_h) {  // (a picture of a new size: the texture follows it)
            if (bt) SDL_DestroyTexture(bt);
            bt = SDL_CreateTexture(br, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, (int)pic_w, (int)pic_h);
            if (!bt) { SD_LOG("no texture: %s\n", SDL_GetError()); close_window(); return; }
            SDL_SetTextureScaleMode(bt, SDL_SCALEMODE_LINEAR);
            tex_w = pic_w, tex_h = pic_h;
        }
        SDL_UpdateTexture(bt, NULL, frame, (int)pic_w * 4);
    }
    SDL_RenderClear(br);
    SDL_RenderTexture(br, bt, NULL, NULL);  // (until a resize settles: the last picture stretched over the window)
    SDL_RenderPresent(br);
}

// A point of the window (its own coordinates) as a picture pixel, for the panels.
static void touch_at(bool down, float x, float y) {
    int w = 0, h = 0;
    SDL_GetWindowSize(bw, &w, &h);
    if (w <= 0 || h <= 0) return;
    float u = x * (float)pic_w / (float)w, v = y * (float)pic_h / (float)h;
    bottom_hud_touch(down, u > 0 ? (uint32_t)u : 0, v > 0 ? (uint32_t)v : 0);
}

bool second_display_event(const union SDL_Event *ev) {
    const SDL_Event *e = (const SDL_Event *)ev;
    if (!bw) return false;
    if (e->type == SDL_EVENT_DISPLAY_ADDED || e->type == SDL_EVENT_DISPLAY_REMOVED) next_check = 0;  // (and the game sees it too)
    SDL_Window *w = SDL_GetWindowFromEvent(e);
    if (!w || SDL_GetWindowID(w) != bw_id) return false;
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN:
        // (the Windowed one, clicked: F11 or Alt+Enter full screen on its monitor and back, as the game's own window;
        // every other key goes on to the game, so it plays on after a click on a panel)
        if (!e->key.repeat && (e->key.scancode == SDL_SCANCODE_F11 ||
                               (e->key.scancode == SDL_SCANCODE_RETURN && (e->key.mod & SDL_KMOD_ALT)))) {
            bool full = !(SDL_GetWindowFlags(bw) & SDL_WINDOW_FULLSCREEN);
            SD_LOG("%s\n", full ? "full screen" : "windowed");
            SDL_SetWindowFullscreen(bw, full);
            return true;
        }
        return false;
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_TEXT_INPUT:
    case SDL_EVENT_TEXT_EDITING:
        return false;
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
        if (!finger) finger = e->tfinger.fingerID;
        if (e->tfinger.fingerID == finger) {
            int ww = 0, wh = 0;
            SDL_GetWindowSize(bw, &ww, &wh);
            touch_at(true, e->tfinger.x * (float)ww, e->tfinger.y * (float)wh);
        }
        break;
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
        if (e->tfinger.fingerID == finger) finger = 0, bottom_hud_touch(false, 0, 0);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        // (a mouse's left button presses as a finger does; the mouse events SDL makes from touches are left out: the
        // finger events above have them)
        if (e->button.which != SDL_TOUCH_MOUSEID && e->button.button == SDL_BUTTON_LEFT) {
            mouse_down = e->type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            touch_at(mouse_down, e->button.x, e->button.y);
        }
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (mouse_down && e->motion.which != SDL_TOUCH_MOUSEID) touch_at(true, e->motion.x, e->motion.y);
        break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        resized_at = SDL_GetTicks() | 1;  // (a new picture once the size settles)
        fresh = true;
        break;
    case SDL_EVENT_WINDOW_MOVED:
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
    case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
        track_place(e);
        fresh = true;
        break;
    case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        on_display = (SDL_DisplayID)e->window.data1;
        break;
    case SDL_EVENT_WINDOW_EXPOSED:
    case SDL_EVENT_WINDOW_RESTORED:
        fresh = true;
        break;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:  // (closed from the taskbar or its own title bar: gone until the game starts
        dismissed = true;                   // again or the settings are saved; the setting itself stays on)
        close_window();
        break;
    default:
        break;
    }
    return true;  // (the bottom screen window's other events are its own)
}
#endif
