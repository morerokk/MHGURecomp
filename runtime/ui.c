// The game window and the host main thread's event loop (the guest runs on its own threads). The window is created
// before the guest starts so the renderer can attach to it from the game's graphics thread.
//   MHGU_HIDDEN=1     no visible window (test runs; controls then come only from MHGU_INPUT)
// Display mode, size and the 3D resolution come from the settings (runtime/config.c, mhgurecomp.ini).
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "config.h"
#include "app_actions.h"
#include "overlay.h"
#include "hle/chat.h"
#include "mods.h"
#include "kernel.h"
#include "rt.h"
#ifdef MHGU_DUAL_SCREEN
#include "nvn/vulkan/second_display.h"
#endif

void backend_quit(void);  // (runtime/nvn: vulkan/device.c, backend_null.c)
static void quit(int code) {
    LOG("window closed\n");
    backend_quit();  // (before exit(): runtime/nvn/vulkan/device.c exit_handler says why)
    rt_exit(code);
}
void ldn_log_state(void);  // (net/net.h)

static int launch_argc;
static char **launch_argv;
static SDL_AtomicInt requested_action, action_failed;
void ui_capture_launch_args(int argc, char **argv) { launch_argc = argc; launch_argv = argv; }
void ui_request_action(bool restart) { SDL_SetAtomicInt(&requested_action, restart ? 2 : 1); }
void ui_request_exit_menu(void) { SDL_SetAtomicInt(&requested_action, 12); }  // (B on the title screen's Main Menu)
void ui_request_import(int what) { SDL_SetAtomicInt(&requested_action, 2 + what); }
static SDL_AtomicInt away;
bool ui_window_away(void) { return SDL_GetAtomicInt(&away) != 0; }
#ifdef __ANDROID__
bool android_import(int what, bool running);  // (runtime/platform/android.c)
int android_take_picked(char *out, size_t size);
void android_config_loaded(void);
#endif
#ifndef __ANDROID__
// PC: the system's folder picker (SDL_ShowOpenFolderDialog), for request 4. SDL may call back on another thread.
static char picked_path[1100];
static SDL_AtomicInt picked_ready;
static void folder_picked(void *what, const char *const *list, int filter) {
    (void)filter;
    if (!list) { LOG("[ui] folder picker: %s\n", SDL_GetError()); return; }
    if (!list[0]) return;  // (cancelled)
    SDL_strlcpy(picked_path, list[0], sizeof picked_path);
    SDL_SetAtomicInt(&picked_ready, (int)(intptr_t)what);
}
#ifdef __APPLE__
// A folder chosen as the save's place that has no save in it yet gets a copy of the one in use (the default folder's:
// the game would otherwise start a new save there and look as if it had lost the old). Nothing is overwritten or
// removed, and a folder that already has a save is used as it is.
static SDL_EnumerationResult copy_entry(void *to, const char *dir, const char *name) {
    char src[2200], dst[2200];
    SDL_PathInfo info;
    if (SDL_snprintf(src, sizeof src, "%s%s", dir, name) >= (int)sizeof src ||
        SDL_snprintf(dst, sizeof dst, "%s/%s", (const char *)to, name) >= (int)sizeof dst || !SDL_GetPathInfo(src, &info))
        return SDL_ENUM_CONTINUE;
    if (info.type == SDL_PATHTYPE_DIRECTORY) {
        SDL_CreateDirectory(dst);
        SDL_EnumerateDirectory(src, copy_entry, dst);
    } else if (info.type == SDL_PATHTYPE_FILE && !SDL_GetPathInfo(dst, NULL))
        SDL_CopyFile(src, dst);
    return SDL_ENUM_CONTINUE;
}
static void adopt_save(const char *from, const char *to) {
    char src[1200], dst[1200], marker[1300];
    if (!from || !SDL_strcmp(from, to) || SDL_snprintf(src, sizeof src, "%s/save_0", from) >= (int)sizeof src ||
        SDL_snprintf(dst, sizeof dst, "%s/save_0", to) >= (int)sizeof dst)
        return;
    SDL_snprintf(marker, sizeof marker, "%s/system", src);
    if (!SDL_GetPathInfo(marker, NULL)) return;  // (no save in use)
    SDL_snprintf(marker, sizeof marker, "%s/system", dst);
    if (SDL_GetPathInfo(marker, NULL)) return;  // (a save is already there)
    SDL_CreateDirectory(dst);
    SDL_EnumerateDirectory(src, copy_entry, dst);
    LOG("[ui] no save in the new save folder: copied the one from %s\n", src);
}
#endif
#endif
int ui_take_picked_folder(char *out, size_t size) {
#ifdef __ANDROID__
    return android_take_picked(out, size);
#else
    int what = SDL_SetAtomicInt(&picked_ready, 0);
    if (what) SDL_strlcpy(out, picked_path, size);
    return what;
#endif
}
bool ui_action_failed(void) { return SDL_SetAtomicInt(&action_failed, 0) != 0; }
static bool restart_application(void) {
    char exe[4096], wait[80];
    if (!plat_exe_path(exe, sizeof exe)) return false;
    const char **args = calloc((size_t)launch_argc + 3, sizeof *args);
    if (!args) return false;
    int n = 0;
    args[n++] = exe;
    for (int i = 1; i < launch_argc; ++i)
        if (strncmp(launch_argv[i], "--recomp-wait=", 14)) args[n++] = launch_argv[i];
    snprintf(wait, sizeof wait, "--recomp-wait=%lu", plat_process_id());
    args[n++] = wait;
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void *)args);
    SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_INHERITED);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_INHERITED);
    SDL_Process *child = SDL_CreateProcessWithProperties(props);
    SDL_DestroyProperties(props);
    free(args);
    if (!child) { LOG("[ui] restart failed: %s\n", SDL_GetError()); return false; }
    LOG("[ui] restart child %lld waiting for %lu\n", (long long)SDL_GetNumberProperty(
        SDL_GetProcessProperties(child), SDL_PROP_PROCESS_PID_NUMBER, 0), plat_process_id());
    SDL_DestroyProcess(child);
    return true;
}

volatile uint64_t g_present_count;
static SDL_Window *window;

SDL_Window *ui_window(void) { return window; }

// The window's size when windowed: the settings' size (or the last windowed size), no larger than the desktop's free
// area with the window frame.
static int win_w, win_h;
static void frame_size(int *top, int *left, int *bottom, int *right) {
    *top = *left = *bottom = *right = 0;
    if (window) SDL_GetWindowBordersSize(window, top, left, bottom, right);
    if (!*top) *top = 32, *left = *right = *bottom = 8;  // (not known before the window exists: typical Windows 10 frame)
}
static void fit_desktop(SDL_DisplayID d, int *w, int *h) {
    SDL_Rect r;
    if (!SDL_GetDisplayUsableBounds(d ? d : SDL_GetPrimaryDisplay(), &r)) return;
    int top, left, bottom, right;
    frame_size(&top, &left, &bottom, &right);
    r.w -= left + right, r.h -= top + bottom;
    if (*w <= r.w && *h <= r.h) return;
    int fw = r.w, fh = r.w * *h / *w;
    if (fh > r.h) fh = r.h, fw = r.h * *w / *h;
    LOG("[ui] %dx%d does not fit the desktop: window %dx%d\n", *w, *h, fw, fh);
    *w = fw, *h = fh;
}

// The window in the picture's shape, so it shows no bars: the desktop or the window manager may make it narrower than
// asked (macOS Stage Manager keeps a strip at the left: 1480x833 came out 1291x833), and the other side follows.
// Resizing by hand keeps the shape too (the aspect ratio lock set at creation).
static void fit_picture(void) {
    float a = (float)g_config.render_w / (float)g_config.render_h;
    int w = 0, h = 0, pw = 0, ph = 0;
    SDL_SyncWindow(window);
    SDL_GetWindowSize(window, &w, &h);
    if (!w || !h || (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN)) return;
    int fw = w, fh = h;
    if ((float)w / (float)h > a + 0.01f) fw = (int)((float)h * a + 0.5f);
    else if ((float)w / (float)h < a - 0.01f) fh = (int)((float)w / a + 0.5f);
    if (fw != w || fh != h) {
        SDL_SetWindowSize(window, fw, fh);
        SDL_SyncWindow(window);
    }
    SDL_GetWindowSize(window, &fw, &fh);
    SDL_GetWindowSizeInPixels(window, &pw, &ph);
    LOG("[ui] window %dx%d (%dx%d pixels)%s\n", fw, fh, pw, ph, fw != w || fh != h ? ", narrowed to the picture's shape" : "");
}

// Where the window was when the game last closed, so it opens there again, on that monitor (issue #425): window.txt
// beside mhgurecomp.ini, "x y maximized w h resolution-w resolution-h full mode", x and y the desktop position of the
// window's inside (SDL's), w and h its size, full whether it was closed full screen (Mode's: load_place). Only the windowed place is kept: full screen and maximized keep the place they
// leave to, and follow the window to another monitor (Win+Shift+arrow) by moving it to the middle of that one, so full
// screen opens on the monitor it was last on too. The size dragged to is kept while Resolution is the one it was kept
// with (a new Resolution in the settings wins). Written a second after the window stops moving and when the game closes. Not on
// Android (one screen) nor Wayland (a program can't place its windows there), nor with MHGU_HIDDEN.
#ifndef __ANDROID__
#define PLACE_FILE "window.txt"
static int win_x = SDL_WINDOWPOS_UNDEFINED, win_y;
static bool win_max, win_full, place_kept;
static bool place_gone;  // (the kept place is on a monitor that is gone: kept for when it is back, until the window moves)
static Uint64 place_dirty;  // (when it changed, unsaved: SDL_GetTicks; 0 = saved)

static void save_place(void) {
    if (!place_dirty) return;
    place_dirty = 0;
    FILE *f = fopen(PLACE_FILE, "w");
    if (!f) return;
    fprintf(f, "%d %d %d %d %d %d %d %d %d\n", win_x, win_y, win_max, win_w, win_h, g_config.width, g_config.height,
            win_full, g_config.display_mode);
    fclose(f);
}

// (and whether the game closed full screen or in a window - F11, Alt+Enter - so it starts that way, while Mode is still
// the one it was kept with: a new Mode in the settings wins). The file is written again in every session, so the Mode
// and Resolution in it are always the last ones the game ran with: a Mode set back later does not find an old state.
// Not with MHGU_WINDOW (a test run's window, which must not take the player's place nor leave its own).
static void load_place(void) {
    win_full = g_config.display_mode != DISPLAY_WINDOWED;
    if (getenv("MHGU_HIDDEN") || getenv("MHGU_WINDOW") || !SDL_strcmp(SDL_GetCurrentVideoDriver(), "wayland")) return;
    place_kept = true;
    place_dirty = SDL_GetTicks() | 1;
    atexit(save_place);
    FILE *f = fopen(PLACE_FILE, "r");
    int x, y, max, w, h, rw, rh, full, mode;
    int n = f ? fscanf(f, "%d %d %d %d %d %d %d %d %d", &x, &y, &max, &w, &h, &rw, &rh, &full, &mode) : 0;
    if (f) fclose(f);
    if (n == 9 && mode == g_config.display_mode) {
        if (win_full != (full != 0)) LOG("[ui] %s, as the game was closed (%s)\n", full ? "full screen" : "windowed", PLACE_FILE);
        win_full = full != 0;
    }
    if (n < 3 || x == SDL_WINDOWPOS_UNDEFINED) return;
    win_x = x, win_y = y, win_max = max;
    // (the size it was dragged to, while Resolution is still the one it was kept with: a new Resolution wins)
    if (n >= 7 && rw == g_config.width && rh == g_config.height && w >= 160 && h >= 90) win_w = w, win_h = h;
}

// The monitor the kept place is on: the one nearest the window's middle, when it shows enough of the window (none when
// that monitor was unplugged or the monitors were moved around: the window then opens where the system puts it).
static SDL_DisplayID place_display(void) {
    if (win_x == SDL_WINDOWPOS_UNDEFINED) return 0;
    SDL_Rect r = {win_x, win_y, win_w, win_h}, u, in;
    SDL_DisplayID d = SDL_GetDisplayForRect(&r);
    if (!d || !SDL_GetDisplayUsableBounds(d, &u) || !SDL_GetRectIntersection(&r, &u, &in)) return 0;
    return d;
}

// The kept place, as it was: a window the player left hanging off an edge stays so (Windows allows it). Only moved
// when its title bar would be out of reach on monitor d's free area (the taskbar's side excepted): less than 16
// pixels of it below the top, or less than 128 of its width on the monitor. (The title bar's height is not known
// before the window exists, so not "all of it below the top": a window at the very top came back a pixel lower.)
static void keep_on(SDL_DisplayID d) {
    SDL_Rect u;
    if (!SDL_GetDisplayUsableBounds(d, &u)) return;
    win_x = SDL_clamp(win_x, u.x + 128 - win_w, u.x + u.w - 128);
    win_y = SDL_clamp(win_y, u.y + 16, u.y + u.h - 64);
}

// (the window's events, on this thread)
static void track_place(const SDL_Event *e) {
    if (!place_kept || !window) return;
    if (e->type != SDL_EVENT_WINDOW_MOVED && e->type != SDL_EVENT_WINDOW_RESIZED && e->type != SDL_EVENT_WINDOW_MAXIMIZED &&
        e->type != SDL_EVENT_WINDOW_RESTORED && e->type != SDL_EVENT_WINDOW_DISPLAY_CHANGED)
        return;
    SDL_WindowFlags f = SDL_GetWindowFlags(window);
    if (f & SDL_WINDOW_MINIMIZED) return;
    bool full = f & SDL_WINDOW_FULLSCREEN, max = f & SDL_WINDOW_MAXIMIZED;
    if (!full && max != win_max) win_max = max, place_dirty = SDL_GetTicks();
    if (e->type == SDL_EVENT_WINDOW_MOVED && !full && !max && (win_x != e->window.data1 || win_y != e->window.data2))
        win_x = e->window.data1, win_y = e->window.data2, place_gone = false, place_dirty = SDL_GetTicks();
    if (e->type == SDL_EVENT_WINDOW_RESIZED && !full && !max && (win_w != e->window.data1 || win_h != e->window.data2))
        win_w = e->window.data1, win_h = e->window.data2, place_dirty = SDL_GetTicks();
    if (e->type == SDL_EVENT_WINDOW_DISPLAY_CHANGED && (full || max)) {
        SDL_DisplayID d = (SDL_DisplayID)e->window.data1;
        SDL_Rect u;
        if (place_display() != d && SDL_GetDisplayUsableBounds(d, &u)) {
            win_x = u.x + (u.w - win_w) / 2, win_y = u.y + (u.h - win_h) / 2;
            place_gone = false, place_dirty = SDL_GetTicks();
        }
    }
}
#endif

// Full screen as the settings say (exclusive: the monitor mode closest to Resolution; else borderless desktop), or
// windowed. The cursor only shows in a window, or over a menu or the chat box (they show it only as they open, so it
// stays shown when full screen comes while one is open: F11, Alt+Enter).
static void set_fullscreen(bool on) {
    bool was = SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN;
#ifndef __ANDROID__
    // (maximized: not its windowed size, which track_place has - else the window came back from maximized as big as
    // the screen)
    bool max_kept = place_kept && (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED);
#else
    bool max_kept = false;
#endif
    if (on && !was && !max_kept) SDL_GetWindowSize(window, &win_w, &win_h);
    if (on && g_config.display_mode == DISPLAY_FULLSCREEN) {
        SDL_DisplayMode m;
        SDL_DisplayID d = SDL_GetDisplayForWindow(window);
        if (SDL_GetClosestFullscreenDisplayMode(d, g_config.width, g_config.height, 0.0f, false, &m)) {
            SDL_SetWindowFullscreenMode(window, &m);
            LOG("[ui] fullscreen %dx%d @ %.0f Hz\n", m.w, m.h, m.refresh_rate);
        } else {
            SDL_SetWindowFullscreenMode(window, NULL);
            LOG("[ui] no fullscreen mode near %dx%d (%s): borderless instead\n", g_config.width, g_config.height,
                SDL_GetError());
        }
    } else if (on) {
        SDL_SetWindowFullscreenMode(window, NULL);
    }
    SDL_SetWindowFullscreen(window, on);
#ifndef __ANDROID__
    if (place_kept && win_full != on) win_full = on, place_dirty = SDL_GetTicks();  // (to start this way next time)
#endif
    if (!on && was) {  // (SDL restores the frame's size as the client size after an exclusive mode: set it again)
        SDL_SyncWindow(window);
        SDL_DisplayID d = SDL_GetDisplayForWindow(window);
        fit_desktop(d, &win_w, &win_h);
        SDL_SetWindowSize(window, win_w, win_h);
        fit_picture();
#ifndef __ANDROID__
        // (back where it was windowed, when that was on this monitor. Not checked against the monitor's free area: just
        // out of an exclusive mode, Windows still gives that mode's, 1440x1920 for a 1440x3440 monitor, which would
        // move the window. The place was on the desktop when it was kept.)
        SDL_Rect r = {win_x, win_y, win_w, win_h};
        if (place_kept && !place_gone && d && win_x != SDL_WINDOWPOS_UNDEFINED && SDL_GetDisplayForRect(&r) == d)
            SDL_SetWindowPosition(window, win_x, win_y);
        else
#endif
            SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED_DISPLAY(d), SDL_WINDOWPOS_CENTERED_DISPLAY(d));
    }
    if (on && !overlay_menu_open() && !chat_active() && !host_input_mouse_free()) SDL_HideCursor(); else SDL_ShowCursor();
}

// The window's icon. Windows takes it from the exe (extras/icon/mhgurecomp.rc) and Android from the launcher icon, so only
// Linux sets one: extras/icon/mhgurecomp-128.png, built into the program (the path is relative to the repo, where make runs).
#if !defined(_WIN32) && !defined(__ANDROID__) && !defined(__APPLE__)  // (macOS: the app bundle's icon)
__asm__(".pushsection .rodata\n.globl mhgu_icon_png\nmhgu_icon_png:\n.incbin \"extras/icon/mhgurecomp-128.png\"\n"
        ".globl mhgu_icon_png_end\nmhgu_icon_png_end:\n.popsection");
extern const unsigned char mhgu_icon_png[], mhgu_icon_png_end[];
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "platform.h"

// A Linux executable can't carry an icon for the file manager, so the desktop finds the game through a launcher:
// $XDG_DATA_HOME/applications/mhgurecomp.desktop (~/.local/share/applications) and the icon beside it in
// icons/hicolor/128x128/apps/mhgurecomp.png, and a copy as "MHGU Recomp.desktop" in the game's folder. Written at each
// start when missing or out of date (the folder moved), so the app menu starts this copy: mhgurecomp-updater when it is
// beside the game (it starts the game, and with Updates = Off only that), else the game. A launcher without the
// X-MHGURecomp line is the player's own and left alone. The windows' app id is the launcher's name (SDL: the
// executable's name; the updater sets it), so the taskbar shows the icon too.
static bool write_if_changed(const char *path, const void *data, size_t size) {
    FILE *f = fopen(path, "rb");
    if (f) {
        char old[8192];
        size_t n = fread(old, 1, sizeof old, f);
        fclose(f);
        if (n == size && !memcmp(old, data, size)) return true;
    }
    char tmp[PATH_MAX + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (!(f = fopen(tmp, "wb"))) return false;
    bool ok = fwrite(data, 1, size, f) == size;
    if (fclose(f) != 0) ok = false;
    if (ok && rename(tmp, path) != 0) ok = false;
    if (!ok) unlink(tmp);
    return ok;
}

static void mkdirs(char *path) {  // (each folder of path, which is a folder)
    for (char *p = path + 1; *p; ++p)
        if (*p == '/') { *p = 0; mkdir(path, 0755); *p = '/'; }
    mkdir(path, 0755);
}

static void install_launcher(void) {
    if (getenv("MHGU_HIDDEN") || getenv("MHGU_NO_LAUNCHER")) return;
    char exe[PATH_MAX], data[PATH_MAX], dir[PATH_MAX + 64], path[PATH_MAX + 96];
    if (!plat_exe_path(exe, sizeof exe)) return;
    if (strpbrk(exe, "\"`$\\%\n\r")) { LOG("[ui] no app menu launcher: the game's path has a \" ` $ \\ or %% in it\n"); return; }
    const char *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    if (xdg && *xdg == '/') snprintf(data, sizeof data, "%s", xdg);
    else if (home && *home == '/') snprintf(data, sizeof data, "%s/.local/share", home);
    else return;
    char *slash = strrchr(exe, '/');
    char run[PATH_MAX + 32];
    snprintf(run, sizeof run, "%.*s/mhgurecomp-updater", (int)(slash - exe), exe);
    if (access(run, X_OK) != 0) snprintf(run, sizeof run, "%s", exe);

    snprintf(path, sizeof path, "%s/applications/mhgurecomp.desktop", data);
    FILE *f = fopen(path, "rb");
    if (f) {
        char old[8192];
        size_t n = fread(old, 1, sizeof old - 1, f);
        fclose(f);
        old[n] = 0;
        if (!strstr(old, "\nX-MHGURecomp=true\n")) return;
    }
    snprintf(dir, sizeof dir, "%s/icons/hicolor/128x128/apps", data);
    mkdirs(dir);
    snprintf(path, sizeof path, "%s/mhgurecomp.png", dir);
    if (!write_if_changed(path, mhgu_icon_png, (size_t)(mhgu_icon_png_end - mhgu_icon_png))) {
        LOG("[ui] no app menu launcher: can't write %s\n", path);
        return;
    }
    // (Icon: the file's full path, which every desktop finds; a theme name only works where the icon cache has caught up,
    // and a copy dragged to Plasma's desktop showed a "?")
    char entry[4 * PATH_MAX + 512];
    int n = snprintf(entry, sizeof entry,
                     "[Desktop Entry]\nType=Application\nName=MHGU Recomp\nComment=Monster Hunter Generations Ultimate, "
                     "recompiled\nExec=\"%s\"\nPath=%.*s\nIcon=%s\nTerminal=false\nCategories=Game;\n"
                     "StartupWMClass=mhgurecomp\nX-MHGURecomp=true\n",
                     run, (int)(slash - exe), exe, path);
    if (n <= 0 || (size_t)n >= sizeof entry) return;
    snprintf(dir, sizeof dir, "%s/applications", data);
    mkdirs(dir);
    snprintf(path, sizeof path, "%s/mhgurecomp.desktop", dir);
    if (!write_if_changed(path, entry, (size_t)n)) LOG("[ui] no app menu launcher: can't write %s\n", path);
    // The same launcher beside the game, so the folder has something to click with the icon (file managers start an
    // executable .desktop file; a read-only folder just goes without)
    snprintf(path, sizeof path, "%.*s/MHGU Recomp.desktop", (int)(slash - exe), exe);
    if (write_if_changed(path, entry, (size_t)n)) chmod(path, 0755);
}

static void set_window_icon(void) {
    install_launcher();
    SDL_Surface *s = SDL_LoadPNG_IO(SDL_IOFromConstMem(mhgu_icon_png, (size_t)(mhgu_icon_png_end - mhgu_icon_png)), true);
    if (!s) { LOG("[ui] window icon: %s\n", SDL_GetError()); return; }
    SDL_SetWindowIcon(window, s);
    SDL_DestroySurface(s);
}
#else
static void set_window_icon(void) {}
#endif

void ui_init(void) {
#ifdef __ANDROID__
    // SDL's poll sentinel makes SDL_WaitEventTimeout spin on Android: every pump pushes one, and pushing an event queues
    // a WAKE lifecycle event that releases the next wait at once, so the wait never blocks (this thread sat at 100% of a
    // core, with no syscalls). Without the sentinel it blocks until an event arrives or the timeout is up.
    SDL_SetHint(SDL_HINT_POLL_SENTINEL, "0");
#endif
#if defined(__linux__) && !defined(__ANDROID__)
    // Steam Input on a Wayland desktop. SDL 3.4 opens a Wayland window when the compositor has fifo-v1 (KDE Plasma 6),
    // but Steam tells whether the game is in front from X11 focus and can't see a Wayland window: it keeps its Desktop
    // layout and the virtual pad it made for the game sends nothing (reported on CachyOS and SteamOS desktop mode).
    // Started by Steam with an X server there (XWayland): X11 first, Wayland if X11 fails. Not inside gamescope (Game
    // Mode works as it is), and not when the player chose a driver (SDL_VIDEO_DRIVER=wayland keeps Wayland).
    bool steam_x11 = (getenv("SteamGameId") || getenv("SteamAppId") ||
                      getenv("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD")) &&
                     getenv("WAYLAND_DISPLAY") && getenv("DISPLAY") && !getenv("GAMESCOPE_WAYLAND_DISPLAY") &&
                     !getenv("SDL_VIDEO_DRIVER");
    if (steam_x11) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11,wayland");
#endif
    if (!SDL_Init(SDL_INIT_VIDEO)) FATAL("SDL_Init: %s\n", SDL_GetError());
#if defined(__linux__) && !defined(__ANDROID__)
    if (steam_x11)
        LOG("[ui] started by Steam on a Wayland desktop: X11 first, so Steam Input sees the window in front "
            "(SDL_VIDEO_DRIVER=wayland for Wayland)\n");
#endif
    int sdl = SDL_GetVersion();
#ifdef MHGU_SDL_BUNDLED
    extern char g_sdl_choice[];  // (runtime/platform/linux_sdl.c)
    LOG("[ui] SDL %d.%d.%d, %s; video %s\n", SDL_VERSIONNUM_MAJOR(sdl), SDL_VERSIONNUM_MINOR(sdl),
        SDL_VERSIONNUM_MICRO(sdl), g_sdl_choice, SDL_GetCurrentVideoDriver());
#else
    LOG("[ui] SDL %d.%d.%d; video %s\n", SDL_VERSIONNUM_MAJOR(sdl), SDL_VERSIONNUM_MINOR(sdl), SDL_VERSIONNUM_MICRO(sdl),
        SDL_GetCurrentVideoDriver());
#endif
    config_load();
    { extern int g_interp_jit; g_interp_jit = g_config.jit; }  // ([Performance] JIT, read at the first interpreted call)
#ifdef __ANDROID__
    if (g_config.save_dir[0]) g_save_dir = g_config.save_dir;  // ([Android] SaveFolder: MHGU_SAVE_DIR still wins, fs.c)
    android_config_loaded();
#else
    if (g_config.save_location[0]) {  // ([Application] SaveLocation: MHGU_SAVE_DIR still wins, fs.c)
        static char save[1100];
        if (plat_use_folder(g_config.save_location, save, sizeof save)) {
#ifdef __APPLE__
            if (!getenv("MHGU_SAVE_DIR")) adopt_save(g_save_dir, save);
#endif
            g_save_dir = save;
            LOG("[ui] save folder (SaveLocation): %s\n", save);
        } else
            LOG("[ui] SaveLocation \"%s\" can't be used (made or opened): the save stays in %s\n", g_config.save_location,
                g_save_dir);
    }
    if (g_config.backup_location[0]) {  // ([Save Backups] BackupLocation: MHGU_BACKUP_DIR still wins, fs.c)
        static char backups[1100];
        if (plat_use_folder(g_config.backup_location, backups, sizeof backups)) {
            g_backup_dir = backups;
            LOG("[ui] save backup folder (BackupLocation): %s\n", backups);
        } else
            LOG("[ui] BackupLocation \"%s\" can't be used (made or opened): backups go in the save folder\n",
                g_config.backup_location);
    }
#endif
    // Initial background input policy. SDL documents this hint as changeable at runtime.
    // Subsequent saved changes are consumed by the host thread in ui_run().
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, g_config.background_input ? "1" : "0");
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) FATAL("SDL_InitSubSystem: %s\n", SDL_GetError());
    win_w = g_config.width, win_h = g_config.height;
#ifdef __ANDROID__
    // (a resizable window may turn any way on Android, whatever the manifest says: landscape only. The window
    // fills the screen there, so the settings' size does not apply.)
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#endif
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifndef MHGU_NULL_BACKEND
    flags |= SDL_WINDOW_VULKAN;
#endif
    if (getenv("MHGU_HIDDEN")) flags |= SDL_WINDOW_HIDDEN;
    SDL_PropertiesID props = SDL_CreateProperties();
#ifndef __ANDROID__
    load_place();  // (where it was when the game last closed, on a monitor still there; else where the system puts it)
    SDL_DisplayID d = place_display();
    fit_desktop(d, &win_w, &win_h);
    if (d) {
        keep_on(d);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, win_x);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, win_y);
        if (win_max) flags |= SDL_WINDOW_MAXIMIZED;
        LOG("[ui] window at %d,%d%s (%s)\n", win_x, win_y, win_max ? ", maximized" : "", PLACE_FILE);
    } else if (win_x != SDL_WINDOWPOS_UNDEFINED) {
        LOG("[ui] the monitor of %s's place (%d,%d) is gone: the window opens where the system puts it\n", PLACE_FILE,
            win_x, win_y);
        place_gone = true, win_max = false;
    }
#endif
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, "Monster Hunter Generations Ultimate");
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, win_w);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, win_h);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, (Sint64)flags);
    window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    if (!window) {
        rt_blame(EXIT_CANT_START);  // (no Vulkan driver for the window, or no display)
        FATAL("SDL_CreateWindow: %s\n", SDL_GetError());
    }
    float a = (float)g_config.render_w / (float)g_config.render_h;
    SDL_SetWindowAspectRatio(window, a, a);
    fit_picture();
#ifndef __ANDROID__
    // (no place kept yet: where the system put it, so a window maximized or resized without being moved is kept too)
    if (place_kept && win_x == SDL_WINDOWPOS_UNDEFINED) SDL_GetWindowPosition(window, &win_x, &win_y);
#endif
    // (NULL but on X11: a controller unplugged mid-request must not close the game, platform/linux.c)
    plat_x11_display(SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL));
    set_window_icon();
#ifdef __ANDROID__
    if (g_config.display_mode != DISPLAY_WINDOWED) set_fullscreen(true);
#else
    // (Mode, or how the game was closed: windowed after F11 from full screen, or full screen after F11 from Windowed -
    // borderless then, as F11 does)
    if (win_full) set_fullscreen(true);
#endif
#ifdef __APPLE__
    plat_menu_init();
#endif
}

// A live setting was changed (the Settings menu: config_set has put it in g_config and the live values): apply what
// isn't read as the game goes - the window mode. (MSAA, VSync and the controller in the background follow the live
// values: device.c frame_begin, ui_run.)
void ui_setting_changed(const char *key) {
    if (!strcmp(key, "Mode")) {
        if (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) set_fullscreen(false);  // (Borderless <-> Fullscreen too)
        if (g_config.display_mode != DISPLAY_WINDOWED) set_fullscreen(true);
    }
#ifdef MHGU_DUAL_SCREEN
    if (!strcmp(key, "SecondDisplay") || !strcmp(key, "Panels") || !strcmp(key, "Background") || !strcmp(key, "Wallpaper"))
        config_second_display_request();  // (the bottom screen's window opens, closes or redraws: nvn/vulkan/second_display_desktop.c)
#endif
}

// Alt+Enter: windowed <-> the full-screen mode of the settings (Windowed in the settings: borderless).
void ui_toggle_fullscreen(void) {
    set_fullscreen(!(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN));
}

int ui_run(void) {
    int background = config_live_background_input();
    for (;;) {
        int wanted_background = config_live_background_input();
        if (wanted_background != background) {
            SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, wanted_background ? "1" : "0");
            background = wanted_background;
        }
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 4)) {
            do {
#ifdef MHGU_DUAL_SCREEN
                if (second_display_event(&e)) continue;  // (the bottom screen window's own: never the game's)
                // (with the bottom screen's window open, closing the game's sends no SDL_EVENT_QUIT: that comes with the last)
                if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && second_display_window_open() && SDL_GetWindowFromEvent(&e) == window)
                    e.type = SDL_EVENT_QUIT;
#endif
                if (e.type == SDL_EVENT_QUIT) {
                    // A game that hung is closed this way: what its threads wait on, into the log for the report
                    ldn_log_state();
                    kernel_dump_threads("window closed", true);
                    if (!config_confirm_exit() && !overlay_settings_dirty()) quit(EXIT_NORMAL);
                    overlay_request_close();
                    continue;
                }
#ifndef __ANDROID__
                track_place(&e);
#endif
                host_input_event(&e);
            } while (SDL_PollEvent(&e));
        }
#ifndef __ANDROID__
        if (place_dirty && SDL_GetTicks() - place_dirty >= 1000) save_place();
#endif
        int action = SDL_SetAtomicInt(&requested_action, 0);
        if (action == 12) {  // (the title screen's B: the same question as closing the window)
            if (!config_confirm_exit() && !overlay_settings_dirty()) {
                LOG("exit from the title screen\n");
                quit(EXIT_NORMAL);
            }
            overlay_request_close();
        }
        if (action == 1) quit(EXIT_NORMAL);
        if (action == 2) {
#ifdef __APPLE__
            if (plat_restart_game()) quit(EXIT_RESTART);  // (the app again through LaunchServices: darwin_menu.m)
#else
            if (restart_application()) quit(EXIT_RESTART);
#endif
            SDL_SetAtomicInt(&action_failed, 1);
        }
#ifdef __ANDROID__
        // (on this thread: SDL's own, which Java made. The app closes after an import: the game has the old files open)
        // (3..11: the import requests 1..9; 12 is the title screen's B, handled above, not an import; 13 and 14 aren't
        // sent on Android; 15: the Vulkan driver picker, request 13)
        if ((action >= 3 && action <= 11) || action == 15) {
            SDL_SetAtomicInt(&away, 1);  // (the picker takes the window's surface away: the renderer draws nothing)
            // (after 1 and 2 the app closes, the game has the old files open; the others leave it running)
            // (and after 8 / 9, the files folder changed: the game has the old one's files open)
            if (android_import(action - 2, true) && (action <= 4 || action >= 10)) { LOG("[ui] imported: closing\n"); rt_exit(EXIT_NORMAL); }
            SDL_SetAtomicInt(&away, 0);
        }
#else
        if (action == 6)  // (request 4: the save's folder. SDL wants its dialogs started on this thread)
            SDL_ShowOpenFolderDialog(folder_picked, (void *)(intptr_t)4, window,
                                     g_config.save_location[0] ? g_config.save_location : NULL, false);
        if (action == 13)  // (request 11: the save backups' folder)
            SDL_ShowOpenFolderDialog(folder_picked, (void *)(intptr_t)11, window,
                                     g_config.backup_location[0] ? g_config.backup_location : NULL, false);
#endif
        host_input_update();
        cheats_frame();
#ifdef MHGU_DUAL_SCREEN
        second_display_tick();  // ([Dual Screen]: the bottom screen's window on PC, the Presentation asked for on Android)
#endif
    }
}
