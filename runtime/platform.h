// Host OS layer: everything the runtime needs that differs between Windows and Linux.
// Implementations: runtime/platform/windows.c, runtime/platform/linux.c (the Makefile picks one).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#include "platform/win_compat.h"
#else
// POSIX has no text / binary file modes, and O_BINARY does not exist: the runtime opens everything with O_BINARY
// (on Windows it is what keeps CRLF translation away from game data).
#ifndef O_BINARY
#define O_BINARY 0
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

// ---- guest address space
// Claim the 4 GB guest window at GUEST_BASE (pages are backed lazily, on first touch), and PLAT_GUEST_GUARD after it
// that is never backed (a length run past the window's end faults there).
bool plat_reserve_guest(uint64_t base, uint64_t size);
#define PLAT_GUEST_GUARD 0x100000000ull
// Make sure host [p, p+size) inside the window is backed before the OS itself writes there (file reads).
void plat_commit(uint64_t host_addr, uint64_t size);
enum { PLAT_PROT_NONE = 0, PLAT_PROT_READ = 1, PLAT_PROT_RW = 3 };
int plat_protect(uint64_t host_addr, uint64_t size, int prot);
#define PLAT_PAGE 0x1000ull
// Pages of host [addr, addr+size) inside the window written since the last call for them (the tracking is reset):
// their host addresses into pages (at most max; a full array means "maybe more": treat all as written), *page = the
// tracking granularity. -1: no write tracking.
// Is host addr in committed, readable memory? *end = where that region (committed or not) ends. (Debug scans.)
bool plat_committed(uint64_t addr, uint64_t *end);int plat_written_pages(uint64_t addr, uint64_t size, uint64_t *pages, int max, uint64_t *page);
// How plat_written_pages tracks, for the log ("GetWriteWatch", "userfaultfd async", ...), and how many write faults
// its tracking has taken so far (0 where the OS counts them itself).
const char *plat_write_watch_mode(void);
uint64_t plat_write_watch_faults(void);
// pread into guest memory: as pread, but safe where the tracking can't take the kernel's own writes into protected
// pages (Linux / Android before 6.7: read through a host buffer). Reads until n, the end of the file or an error.
int64_t plat_pread_guest(int fd, void *dst, uint64_t n, int64_t off);

// ---- time
// The computer's memory in bytes, how much of it is free and how much more can be allocated (Windows: with the page
// file). false: not known.
bool plat_memory_status(uint64_t *ram, uint64_t *ram_free, uint64_t *commit_free);
uint64_t plat_now_ns(void);                // monotonic
void plat_sleep_until_ns(uint64_t t);      // precise wait for plat_now_ns() >= t

// ---- process
void plat_init(void);
bool plat_exe_path(char *buf, size_t size);
unsigned long plat_process_id(void);
bool plat_wait_process(unsigned long pid); // Restart child waits for old host to release saves and logs.
// Takes an exclusive lock on path (the file made if missing) and keeps it until the process ends. false only when
// another process holds it (exec.c: two games started from one folder must not both append to cache/programs.src);
// true too when the lock can't be had for another reason (a read-only folder: the caches won't open for writing either).
bool plat_lock_file(const char *path);
// Started without a game folder: work in the executable's folder; log to log.txt there when there is no terminal
// (plat_fatal_notice then tells the player about a fatal error).
void plat_standalone(void);
#ifdef __APPLE__
bool plat_in_app_bundle(void);  // running from a macOS .app (runtime/platform/darwin.c)
// The game code library for an app: its own (beside the executable), or the one built from the game files in
// game_dir on this Mac, building it first when there is none for this runtime (runtime/platform/darwin_gamecode.m).
// false: not there (the player cancelled, or the build failed: they were told).
bool plat_gamecode_ready(const char *game_dir);
void plat_menu_init(void);      // the Settings menu in the menu bar (runtime/platform/darwin_menu.m)
bool plat_restart_game(void);   // (macOS) the game starts again once this process has ended (runtime/ui.c then quits)
#endif
// The player's own folder for this game, created if missing (save data lives there, away from the game folder so a
// rebuilt or deleted build folder can't take it along): Windows %APPDATA%\MHGURecomp.
// TODO(Linux): $XDG_DATA_HOME/MHGURecomp, else ~/.local/share/MHGURecomp (see docs/STATUS.md "Save data").
bool plat_user_dir(char *buf, size_t size);
// The files in a folder and its subfolders, 0 if it can't be read (main.c: whether the player's romfs is complete;
// the system's own listing, not a stat per file: ~80 ms for the game's 35531 on Windows).
int plat_count_files(const char *dir);
// One folder's entries (not "." or ".."), each with what romfs.c's scan needs: its kind (a link counts as what it
// points at), size, time of modification (seconds since 1970, as stat's st_mtime) and a change stamp: when the file
// itself was last written or replaced, which no copy or unpacking sets back (Linux st_ctim, NTFS's ChangeTime; a zip's
// files keep the zip's modification times, so a mod's update can give an archive both its old size and its old time).
// Windows has them in the listing itself (no file opened: a stat per file opened every one, slow on a cold start);
// elsewhere a stat on the folder's own descriptor (fstatat: one lookup, not the whole path's every part, which on
// Android's FUSE storage are round trips). False: the folder couldn't be read. Safe from several threads at once.
enum { PLAT_ENT_OTHER = 0, PLAT_ENT_FILE, PLAT_ENT_DIR };
typedef void (*PlatListFn)(const char *name, int kind, uint64_t size, int64_t mtime, int64_t change, void *arg);
bool plat_list_dir(const char *dir, PlatListFn fn, void *arg);
// One file's size, time of modification and change stamp, the same as plat_list_dir gives them (a link: what it points
// at). False: no such file.
bool plat_file_stamp(const char *path, uint64_t *size, int64_t *mtime, int64_t *change);
// A folder the player named (UTF-8, as the settings file has it), created if missing, as a path the runtime's file
// functions can open: Windows' narrow ones take the ANSI code page, so one it can't spell becomes its 8.3 short form.
bool plat_use_folder(const char *utf8, char *buf, size_t size);
// A path (or name) the runtime's file functions use - what readdir and the narrow Windows calls give, in the ANSI code
// page there (GBK on a Chinese Windows) - as UTF-8, for what wants that instead: ImGui (its text, and its file opens,
// which go through _wfopen), SDL's files, FFmpeg. Returns buf (the path as it is when it doesn't convert or fit);
// elsewhere the path is UTF-8 already: copied.
const char *plat_utf8_path(const char *path, char *buf, size_t size);
// Whether path is a folder (dir) or a regular file (!dir) itself, not a symlink, junction or other link to one
// (services/fs.c: save backups only ever delete what really is in the backup folder).
bool plat_plain_entry(const char *path, bool dir);
void plat_error_box(const char *msg);
void plat_fatal_notice(void);
// The window's X11 Display (SDL_PROP_WINDOW_X11_DISPLAY_POINTER), once it is made: a device unplugged while SDL
// still asks X about it is not a reason to close the game (linux.c). Nothing to do elsewhere.
void plat_x11_display(void *display);

// ---- diagnostics
const char *plat_symbol(uint64_t pc, uint64_t *offset);
void plat_print_backtrace(void);
void plat_crash_handler_install(void);
// Called (when set) after a guest page nobody mapped was first touched and got backed with zeros: guest address,
// 1 write / 0 read / -1 unknown. Runs in the fault handler: Forge uses it to name a plugin's bad pointer.
extern void (*plat_touch_hook)(uint64_t guest_addr, int write);
void rt_fault_report(const char *what, uint64_t fault_addr, uint64_t host_pc, uint64_t host_lr) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif
