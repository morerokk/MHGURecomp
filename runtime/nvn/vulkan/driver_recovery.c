// The custom-driver startup guard: the marker vk_driver.c writes before it opens a chosen driver and removes once the
// game has shown a frame. See driver_recovery.h and docs/CUSTOM-DRIVERS.md.
//
// A driver that opens and then fails (instance or device selection, its own initialisation, a lock-up) leaves a marker
// behind, and the next start then runs on the system driver with the choice forgotten, so the app opens again. Nothing
// here knows about Vulkan: it is files in the files folder, which is what makes it possible to test without a device.
#ifndef _WIN32
// (fsync, fileno, O_DIRECTORY, realpath: POSIX with XSI, no GNU extension, so the test can build it with -std=c11)
#define _XOPEN_SOURCE 700
#endif

#include "driver_recovery.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

// The marker's own words, read by whoever finds it in the files folder.
static const char marker_head[] =
    "# A custom Vulkan driver was opening when the start that wrote this began. The game removes this file once its\n"
    "# first frame is on the screen. Found here at a start: that start died on the driver, so this one uses the system\n"
    "# driver and forgets the choice (docs/CUSTOM-DRIVERS.md). The driver that was opening:\n";

// <home>/<name>. False: no files folder, or the path doesn't fit (a device path, well under this).
static bool joined(char *out, size_t size, const char *home, const char *name) {
    if (!home || !*home) return false;
    int n = snprintf(out, size, "%s/%s", home, name);
    return n > 0 && (size_t)n < size;
}

// `path` resolved, malloc'd. NULL: it doesn't exist.
static char *resolved(const char *path) {
#ifdef _WIN32
    return _access(path, 0) == 0 ? _fullpath(NULL, path, 0) : NULL;  // (links kept: only the test runs here)
#else
    return realpath(path, NULL);
#endif
}

bool driver_path_inside(const char *path, const char *dir) {
    char *p = resolved(path), *d = resolved(dir);
    size_t n = d ? strlen(d) : 0;
#ifdef _WIN32
    const char slash = '\\';
#else
    const char slash = '/';
#endif
    bool inside = p && n && !strncmp(p, d, n) && p[n] == slash && p[n + 1];
    free(p);
    free(d);
    return inside;
}

// A rename in `dir` goes to the disc's own cache too, not only the kernel's: the next start has to see what this one
// did, even if the power went out between the two.
static bool sync_dir(const char *home) {
#ifdef _WIN32
    (void)home;  // (MoveFileExA / _commit with the write-through flags)
    return true;
#else
    int fd = open(home, O_RDONLY | O_DIRECTORY);
    if (fd < 0) return false;
    bool ok = fsync(fd) == 0;
    close(fd);
    return ok;
#endif
}

// `path` replaced by `data` in one step: a process that dies in the middle leaves the old file or the new one, never
// half of either (the same way the settings and the cheats folder are written).
static bool write_whole(const char *path, const char *data, size_t size) {
    char tmp[1300];
    if (snprintf(tmp, sizeof tmp, "%s.part", path) >= (int)sizeof tmp) return false;
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, size, f) == size && fflush(f) == 0;
#ifdef _WIN32
    ok = _commit(_fileno(f)) == 0 && ok;
#else
    ok = fsync(fileno(f)) == 0 && ok;
#endif
    ok = fclose(f) == 0 && ok;
#ifdef _WIN32
    if (ok) ok = MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    if (ok) ok = rename(tmp, path) == 0;
#endif
    if (!ok) remove(tmp);
    return ok;
}

// The whole file, small as these are. NULL: not there, or bigger than any settings file (1 MB).
static char *slurp(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 4096, n = 0;
    char *buf = malloc(cap);
    for (;;) {
        if (!buf) break;
        if (n == cap) {
            if (cap >= (1u << 20)) { free(buf); buf = NULL; break; }
            char *bigger = realloc(buf, cap * 2);
            if (!bigger) { free(buf); buf = NULL; break; }
            buf = bigger, cap *= 2;
        }
        size_t got = fread(buf + n, 1, cap - n, f);
        n += got;
        if (!got) break;
    }
    bool err = ferror(f);
    fclose(f);
    if (!buf || err) { free(buf); return NULL; }
    *size = n;
    return buf;
}

static bool there(const char *home, const char *name) {
    char path[1200];
    if (!joined(path, sizeof path, home, name)) return false;
    FILE *f = fopen(path, "rb");
    if (f) fclose(f);
    return f != NULL;
}

// Is this env.txt line the driver choice? android_load_env reads NAME=value as it is written; the Java side matches a
// trimmed "MHGU_VK_DRIVER=". Both spellings go (spaces around the '=' too), and nothing else does: a line such as
// MHGU_VK_DRIVER_SOMETHING=1 is another variable and stays.
static bool env_line_is_choice(const char *line, size_t len) {
    size_t i = 0, k = sizeof(DRIVER_RECOVERY_ENV_KEY) - 1;
    while (i < len && (line[i] == ' ' || line[i] == '\t')) i++;
    if (len - i < k || memcmp(line + i, DRIVER_RECOVERY_ENV_KEY, k)) return false;
    i += k;
    while (i < len && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) i++;  // (CRLF: the '\r' is the line's)
    return i == len || line[i] == '=';
}

static bool env_has_choice(const char *home) {
    char path[1200];
    if (!joined(path, sizeof path, home, DRIVER_RECOVERY_ENV)) return false;
    size_t n = 0;
    char *text = slurp(path, &n);
    if (!text) return false;
    bool found = false;
    for (size_t i = 0; i < n && !found;) {
        size_t e = i;
        while (e < n && text[e] != '\n') e++;
        found = env_line_is_choice(text + i, e - i);
        i = e + 1;
    }
    free(text);
    return found;
}

// env.txt without its driver choice line: every other byte as it was (the player's other variables, comments and line
// ends). False: it has no such line, or it couldn't be written.
static bool forget_env_choice(const char *home) {
    char path[1200], tmp[1300];
    if (!joined(path, sizeof path, home, DRIVER_RECOVERY_ENV)) return false;
    if (snprintf(tmp, sizeof tmp, "%s.recovery.part", path) >= (int)sizeof tmp) return false;
    size_t n = 0;
    char *text = slurp(path, &n);
    if (!text) return false;
    FILE *out = fopen(tmp, "wb");
    if (!out) { free(text); return false; }
    bool changed = false, ok = true;
    for (size_t i = 0; i < n && ok;) {
        size_t e = i;
        while (e < n && text[e] != '\n') e++;
        size_t whole = e < n ? e + 1 : e;  // (with the newline)
        if (env_line_is_choice(text + i, e - i)) changed = true;
        else if (fwrite(text + i, 1, whole - i, out) != whole - i) ok = false;
        i = whole;
    }
    free(text);
    ok = fflush(out) == 0 && ok;
#ifdef _WIN32
    ok = _commit(_fileno(out)) == 0 && ok;
#else
    ok = fsync(fileno(out)) == 0 && ok;
#endif
    ok = fclose(out) == 0 && ok;
    if (!changed) { remove(tmp); return false; }
    if (ok) {
#ifdef _WIN32
        ok = MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
        ok = rename(tmp, path) == 0;
#endif
    }
    if (!ok) { remove(tmp); return false; }
    sync_dir(home);
    return true;
}

bool driver_recovery_interrupted(const char *home, char *driver, size_t size) {
    if (driver && size) driver[0] = 0;
    char path[1200];
    if (!joined(path, sizeof path, home, DRIVER_RECOVERY_MARKER)) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char line[1200];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        const char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '#') continue;
        if (driver && size) snprintf(driver, size, "%s", p);
        break;
    }
    fclose(f);
    return true;  // (there, if unreadable: a start on a driver that never said it was through)
}

bool driver_recovery_arm(const char *home, const char *driver) {
    char path[1200], text[2500];
    if (!joined(path, sizeof path, home, DRIVER_RECOVERY_MARKER)) return false;
    int n = snprintf(text, sizeof text, "%s%s\n", marker_head, driver ? driver : "");
    if (n <= 0 || (size_t)n >= sizeof text) return false;
    if (!write_whole(path, text, (size_t)n)) return false;
    sync_dir(home);
    return true;
}

void driver_recovery_disarm(const char *home) {
    char path[1200];
    if (!joined(path, sizeof path, home, DRIVER_RECOVERY_MARKER)) return;
    if (remove(path) == 0) sync_dir(home);
}

bool driver_recovery_forget_choice(const char *home, char *cleared, size_t size) {
    if (cleared && size) cleared[0] = 0;
    bool env = forget_env_choice(home);
    if (env && cleared && size) snprintf(cleared, size, "%s in %s", DRIVER_RECOVERY_ENV_KEY, DRIVER_RECOVERY_ENV);
    char legacy[1200];
    bool file = joined(legacy, sizeof legacy, home, DRIVER_RECOVERY_LEGACY) && remove(legacy) == 0;
    if (file && cleared && size) {
        size_t used = strlen(cleared);
        snprintf(cleared + used, size - used, "%s%s", used ? ", " : "", DRIVER_RECOVERY_LEGACY);
    }
    if (env || file) sync_dir(home);
    // (not forgotten after all: the marker stays, and the next start tries again rather than putting the driver back)
    if (env_has_choice(home) || there(home, DRIVER_RECOVERY_LEGACY)) return false;
    driver_recovery_disarm(home);
    return !driver_recovery_interrupted(home, NULL, 0);
}
