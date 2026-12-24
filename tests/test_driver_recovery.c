// Host-only regression test of the custom-driver startup guard (runtime/nvn/vulkan/driver_recovery.c): the marker
// written before a chosen Vulkan driver is opened, and what the next start makes of it. No device, no Vulkan and no game
// files: the files folder is a temporary one ("make test-driver-recovery" makes it). The last case runs whole starts in
// the order the app does them (the Java side's copy of the choice, the runtime's guard, the first frame) to show a driver
// that dies, the recovery from it, and that the same driver can be picked again afterwards.
#ifndef _WIN32
#define _XOPEN_SOURCE 700  // (symlink, with -std=c11)
#endif
#include "driver_recovery.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#else
#include <direct.h>
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static char root[1024];

static const char *in(char *out, size_t size, const char *home, const char *name) {
    snprintf(out, size, "%s/%s", home, name);
    return out;
}

// A fresh files folder for one case (the Makefile starts each run empty; this keeps a second run in the same scratch
// folder from reading the last one's files).
static const char *folder(const char *name) {
    static char home[1100];
    snprintf(home, sizeof home, "%s/%s", root, name);
#ifdef _WIN32
    _mkdir(home);
#else
    mkdir(home, 0777);
#endif
    static const char *const files[] = {DRIVER_RECOVERY_MARKER, DRIVER_RECOVERY_MARKER ".part", DRIVER_RECOVERY_LEGACY,
                                        DRIVER_RECOVERY_ENV, DRIVER_RECOVERY_ENV ".recovery.part"};
    char path[1200];
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) remove(in(path, sizeof path, home, files[i]));
    return home;
}

static void put(const char *home, const char *name, const char *text) {
    char path[1200];
    FILE *f = fopen(in(path, sizeof path, home, name), "wb");
    CHECK(f != NULL);
    if (!f) return;
    size_t n = strlen(text);
    CHECK(fwrite(text, 1, n, f) == n);
    fclose(f);
}

static char *get(const char *home, const char *name) {
    char path[1200];
    FILE *f = fopen(in(path, sizeof path, home, name), "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    char *text = size >= 0 ? malloc((size_t)size + 1) : NULL;
    CHECK(text != NULL);
    if (!text) { fclose(f); return NULL; }
    CHECK(fread(text, 1, (size_t)size, f) == (size_t)size);
    text[size] = 0;
    fclose(f);
    return text;
}

static int there(const char *home, const char *name) {
    char path[1200];
    FILE *f = fopen(in(path, sizeof path, home, name), "rb");
    if (f) fclose(f);
    return f != NULL;
}

// ---- the marker: written whole, names its driver, gone once the first frame is on the screen
static void case_marker(void) {
    const char *home = folder("marker");
    char driver[1024] = "x";
    const char *bad = "/data/user/0/io.github.morerokk.mhgurecomp/files/drivers/Turnip/libvulkan_freedreno.so";
    CHECK(!driver_recovery_interrupted(home, driver, sizeof driver) && !driver[0]);
    CHECK(driver_recovery_arm(home, bad));
    CHECK(driver_recovery_interrupted(home, driver, sizeof driver) && !strcmp(driver, bad));
    char *text = get(home, DRIVER_RECOVERY_MARKER);
    CHECK(text && text[0] == '#' && strstr(text, bad));  // (what it is, and the driver it was on)
    free(text);
    CHECK(!there(home, DRIVER_RECOVERY_MARKER ".part"));  // (written whole: nothing half done is left behind)
    // A start on another driver replaces it (the choice changed by hand between two starts).
    CHECK(driver_recovery_arm(home, "/other/libvulkan.so"));
    CHECK(driver_recovery_interrupted(home, driver, sizeof driver) && !strcmp(driver, "/other/libvulkan.so"));
    // The game's first frame: nothing left to recover from.
    driver_recovery_disarm(home);
    CHECK(!driver_recovery_interrupted(home, driver, sizeof driver) && !driver[0]);
    driver_recovery_disarm(home);  // (and again: not there, nothing to do)
    CHECK(!there(home, DRIVER_RECOVERY_MARKER));
    // An unreadable (or only commented) marker is still a start that never said it was through.
    put(home, DRIVER_RECOVERY_MARKER, "# only a comment\n");
    CHECK(driver_recovery_interrupted(home, driver, sizeof driver) && !driver[0]);
    // A path as long as the choice itself can be (vk_driver.c's chosen[1024]).
    char longpath[1000];
    memset(longpath, 'a', sizeof longpath - 1);
    longpath[sizeof longpath - 1] = 0;
    CHECK(driver_recovery_arm(home, longpath));
    CHECK(driver_recovery_interrupted(home, driver, sizeof driver) && !strcmp(driver, longpath));
}

// ---- after an interrupted start: the choice goes, nothing else in env.txt does
static void case_forget(void) {
    const char *home = folder("forget");
    put(home, DRIVER_RECOVERY_ENV, "# my settings\r\nMHGU_FPS=120\r\nMHGU_VK_DRIVER=/a/libvulkan.so\r\n"
                                   "  MHGU_VK_DRIVER = /b/libvulkan.so\r\nMHGU_VK_DRIVER\r\n"
                                   "MHGU_VK_DRIVER_EXTRA=keep\r\nMHGU_NO_LOADING_SCREEN=1\r\nMHGU_FPS=144");
    put(home, DRIVER_RECOVERY_LEGACY, "/a/libvulkan.so\n");
    CHECK(driver_recovery_arm(home, "/b/libvulkan.so"));
    char cleared[256] = "";
    CHECK(driver_recovery_forget_choice(home, cleared, sizeof cleared));
    CHECK(strstr(cleared, DRIVER_RECOVERY_ENV_KEY) && strstr(cleared, DRIVER_RECOVERY_LEGACY));
    char *env = get(home, DRIVER_RECOVERY_ENV);
    CHECK(env && !strcmp(env, "# my settings\r\nMHGU_FPS=120\r\nMHGU_VK_DRIVER_EXTRA=keep\r\n"
                               "MHGU_NO_LOADING_SCREEN=1\r\nMHGU_FPS=144"));  // (every other byte as it was)
    free(env);
    CHECK(!there(home, DRIVER_RECOVERY_LEGACY));
    CHECK(!there(home, DRIVER_RECOVERY_MARKER));  // (an ordinary start next time: no recovery loop)
    CHECK(!there(home, DRIVER_RECOVERY_ENV ".recovery.part"));
    // Nothing left to forget: a second recovery clears nothing and puts nothing back.
    char again[256] = "junk";
    driver_recovery_forget_choice(home, again, sizeof again);
    CHECK(!again[0]);
    env = get(home, DRIVER_RECOVERY_ENV);
    CHECK(env && !strstr(env, DRIVER_RECOVERY_ENV_KEY "="));  // (no choice came back)
    free(env);

    // No env.txt at all: the legacy file and the marker still go.
    const char *bare = folder("forget-bare");
    put(bare, DRIVER_RECOVERY_LEGACY, "/a/libvulkan.so\n");
    CHECK(driver_recovery_arm(bare, "/a/libvulkan.so"));
    CHECK(driver_recovery_forget_choice(bare, cleared, sizeof cleared));
    CHECK(!strcmp(cleared, DRIVER_RECOVERY_LEGACY) && !there(bare, DRIVER_RECOVERY_LEGACY) &&
          !there(bare, DRIVER_RECOVERY_MARKER));

    // env.txt without the key is left exactly as it is (its last line has no newline).
    const char *other = folder("forget-other");
    put(other, DRIVER_RECOVERY_ENV, "MHGU_FPS=60\nMHGU_NO_LOADING_SCREEN=1");
    CHECK(driver_recovery_arm(other, "/a/libvulkan.so"));
    CHECK(driver_recovery_forget_choice(other, cleared, sizeof cleared));  // (the marker was the only thing there)
    char *kept = get(other, DRIVER_RECOVERY_ENV);
    CHECK(kept && !strcmp(kept, "MHGU_FPS=60\nMHGU_NO_LOADING_SCREEN=1"));
    free(kept);
    // An empty env.txt is not an error either.
    const char *emptied = folder("forget-empty");
    put(emptied, DRIVER_RECOVERY_ENV, "");
    CHECK(driver_recovery_arm(emptied, "/a/libvulkan.so"));
    CHECK(driver_recovery_forget_choice(emptied, cleared, sizeof cleared) && !cleared[0]);
    CHECK(!there(emptied, DRIVER_RECOVERY_MARKER));
}

#ifndef _WIN32
// ---- a choice that can't be cleared (the files folder is read-only to the app): the marker stays, so the next start
// tries again instead of putting the driver back - which would be the lock-out this guard is for
static void case_retry(void) {
    const char *home = folder("retry");
    put(home, DRIVER_RECOVERY_ENV, "MHGU_FPS=120\nMHGU_VK_DRIVER=/a/libvulkan.so\n");
    put(home, DRIVER_RECOVERY_LEGACY, "/a/libvulkan.so\n");
    CHECK(driver_recovery_arm(home, "/a/libvulkan.so"));
    char path[1200];
    CHECK(chmod(home, 0555) == 0);
    CHECK(!driver_recovery_forget_choice(home, NULL, 0));
    CHECK(chmod(home, 0777) == 0);
    CHECK(driver_recovery_interrupted(home, NULL, 0));
    char *env = get(home, DRIVER_RECOVERY_ENV);
    CHECK(env && strstr(env, DRIVER_RECOVERY_ENV_KEY "=/a/libvulkan.so"));  // (and not half rewritten)
    free(env);
    CHECK(!there(home, DRIVER_RECOVERY_ENV ".recovery.part"));
    CHECK(driver_recovery_forget_choice(home, NULL, 0));
    CHECK(!driver_recovery_interrupted(home, NULL, 0) && !there(home, DRIVER_RECOVERY_LEGACY));
    (void)path;
    env = get(home, DRIVER_RECOVERY_ENV);
    CHECK(env && !strcmp(env, "MHGU_FPS=120\n"));
    free(env);
}
#endif

// ---- whole starts, the way the app does them
//
// MHGUActivity.syncDrivers() copies the saved choice (env.txt's, else the legacy file's) into env.txt before the runtime
// starts; vk_driver_init checks the guard before it reads the choice from either place, arms the marker for the driver it
// is about to open, and the first frame (vk_driver_presented) disarms it. A start that dies does neither of the last two.
enum { RUN_SYSTEM, RUN_DRIVER, RUN_RECOVERED, RUN_CANT_ARM, RUN_DIES };

static char *env_choice(const char *home) {
    static char choice[1024];
    choice[0] = 0;
    char *env = get(home, DRIVER_RECOVERY_ENV);
    if (!env) return choice;
    for (char *line = env, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        line[strcspn(line, "\r")] = 0;
        const char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (!strncmp(p, DRIVER_RECOVERY_ENV_KEY "=", sizeof(DRIVER_RECOVERY_ENV_KEY)))
            snprintf(choice, sizeof choice, "%s", p + sizeof(DRIVER_RECOVERY_ENV_KEY));  // (the last one wins, as setenv)
    }
    free(env);
    return choice;
}

// The Drivers screen's write (ImportActivity.writeDriver): the line, beside settings that must survive it.
static void choose(const char *home, const char *path) {
    char text[1600];
    snprintf(text, sizeof text, "# my settings\nMHGU_FPS=120\n%s=%s\n", DRIVER_RECOVERY_ENV_KEY, path);
    put(home, DRIVER_RECOVERY_ENV, text);
}

// MHGUActivity.syncDrivers: the legacy file becomes env.txt's choice too, before the runtime reads either.
static void java_sync(const char *home) {
    if (*env_choice(home)) return;
    char *legacy = get(home, DRIVER_RECOVERY_LEGACY);
    if (!legacy) return;
    legacy[strcspn(legacy, "\r\n")] = 0;
    if (*legacy) {
        char text[1600];
        snprintf(text, sizeof text, "# my settings\nMHGU_FPS=120\n%s=%s\n", DRIVER_RECOVERY_ENV_KEY, legacy);
        put(home, DRIVER_RECOVERY_ENV, text);
    }
    free(legacy);
}

static int launch(const char *home, int behaviour) {
    java_sync(home);
    char pending[1024] = "";
    if (driver_recovery_interrupted(home, pending, sizeof pending)) {
        CHECK(pending[0]);  // (the marker names the driver it was on, for the log)
        driver_recovery_forget_choice(home, NULL, 0);
        return RUN_RECOVERED;
    }
    if (!*env_choice(home)) return RUN_SYSTEM;  // (the system driver: the marker is never armed)
    if (!driver_recovery_arm(home, env_choice(home))) return RUN_CANT_ARM;
    if (behaviour == RUN_DRIVER) driver_recovery_disarm(home);  // (the first game frame was presented)
    return behaviour;                                           // (else: the process died on the driver)
}

static void check_system_start(const char *home) {
    CHECK(!*env_choice(home) && !there(home, DRIVER_RECOVERY_LEGACY) && !there(home, DRIVER_RECOVERY_MARKER));
    char *env = get(home, DRIVER_RECOVERY_ENV);
    CHECK(env && strstr(env, "MHGU_FPS=120"));  // (the player's other settings stay)
    free(env);
}

#ifndef _WIN32
// ---- a start that dies is a process that ends with the marker still on the disk: a child that exits in the middle
// of launch() leaves exactly that, with no chance to clean up
static void case_death(void) {
    const char *home = folder("death");
    choose(home, "/drivers/Bad/libvulkan.so");
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) _exit(launch(home, RUN_DIES) == RUN_DIES ? 0 : 1);  // (no fflush: the marker is what matters)
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    char pending[1024];
    CHECK(driver_recovery_interrupted(home, pending, sizeof pending) && !strcmp(pending, "/drivers/Bad/libvulkan.so"));
    CHECK(launch(home, RUN_DRIVER) == RUN_RECOVERED);  // (and the start after it)
    check_system_start(home);
}
#endif

static void case_launches(void) {
    // A driver that opens and then takes the app down: the next start is on the system driver, the choice is gone from
    // both places, and the same driver can be picked again after that.
    const char *home = folder("launches");
    choose(home, "/drivers/Bad/libvulkan.so");
    CHECK(launch(home, RUN_DIES) == RUN_DIES);  // (no first frame: the marker stays)
    CHECK(driver_recovery_interrupted(home, NULL, 0));
    CHECK(launch(home, RUN_DRIVER) == RUN_RECOVERED);
    check_system_start(home);
    CHECK(launch(home, RUN_DRIVER) == RUN_SYSTEM);  // (an ordinary start, with nothing armed)
    CHECK(!there(home, DRIVER_RECOVERY_MARKER));
    choose(home, "/drivers/Bad/libvulkan.so");  // (the player picks a driver again: no permanent lock-out)
    CHECK(launch(home, RUN_DRIVER) == RUN_DRIVER && !there(home, DRIVER_RECOVERY_MARKER));

    // The legacy file alone (a hand-edited vulkan_driver.txt, no env.txt line) is behind the guard too: the Java side
    // copies it into env.txt before every start, so recovery has to take it out of both or the next start re-arms it.
    const char *legacy = folder("launches-legacy");
    put(legacy, DRIVER_RECOVERY_LEGACY, "/drivers/Bad/libvulkan.so\n");
    CHECK(launch(legacy, RUN_DIES) == RUN_DIES);  // (synced into env.txt, then dies on it)
    CHECK(driver_recovery_interrupted(legacy, NULL, 0));
    CHECK(launch(legacy, RUN_DRIVER) == RUN_RECOVERED);
    check_system_start(legacy);
    CHECK(launch(legacy, RUN_DRIVER) == RUN_SYSTEM && !there(legacy, DRIVER_RECOVERY_MARKER));
}

// Which files count as the app's own drivers (driver_path_inside), whichever way the folder is spelled.
static void case_inside(void) {
    char home[1100], drivers[1200], so[1300], path[1400];
    snprintf(home, sizeof home, "%s", folder("inside"));
    folder("inside/drivers");
    folder("inside/drivers/turnip");
    folder("inside/drivers-other");
    snprintf(drivers, sizeof drivers, "%s/drivers", home);
    snprintf(so, sizeof so, "%s/turnip/vulkan.so", drivers);
    put(home, "drivers/turnip/vulkan.so", "x");
    put(home, "drivers-other/vulkan.so", "x");
    put(home, "outside.so", "x");
    CHECK(driver_path_inside(so, drivers));
    CHECK(!driver_path_inside(in(path, sizeof path, home, "outside.so"), drivers));
    CHECK(!driver_path_inside(in(path, sizeof path, home, "drivers-other/vulkan.so"), drivers));
    CHECK(!driver_path_inside(in(path, sizeof path, home, "drivers/../outside.so"), drivers));
    CHECK(!driver_path_inside(in(path, sizeof path, home, "drivers/turnip/missing.so"), drivers));
    CHECK(!driver_path_inside(drivers, drivers));
    CHECK(!driver_path_inside(so, "/nonexistent/drivers"));
#ifndef _WIN32
    // #601: the folder reached through a link (/data/user/0 -> /data/data), either side being the linked spelling.
    char alias[1200], alias_drivers[1300], alias_so[1400];
    snprintf(alias, sizeof alias, "%s-alias", home);
    unlink(alias);
    CHECK(symlink("inside", alias) == 0);
    snprintf(alias_drivers, sizeof alias_drivers, "%s/drivers", alias);
    snprintf(alias_so, sizeof alias_so, "%s/turnip/vulkan.so", alias_drivers);
    CHECK(driver_path_inside(alias_so, drivers));
    CHECK(driver_path_inside(so, alias_drivers));
    CHECK(!driver_path_inside(in(path, sizeof path, alias, "outside.so"), drivers));
    // A link in the drivers folder that leads out of it is not one of its files.
    in(path, sizeof path, drivers, "turnip/link.so");
    unlink(path);
    CHECK(symlink("../../outside.so", path) == 0);
    CHECK(!driver_path_inside(path, drivers));
#endif
}

int main(int argc, char **argv) {
    if (argc != 2) { printf("usage: %s <scratch dir>\n", argv[0]); return 2; }
    snprintf(root, sizeof root, "%s", argv[1]);
    case_marker();
    case_forget();
#ifndef _WIN32
    case_retry();
    case_death();
#endif
    case_launches();
    case_inside();
    if (fails) {
        printf("FAILED: %d check(s)\n", fails);
        return 1;
    }
    printf("PASS: marker written whole and named its driver, the choice forgotten without losing other settings, the "
           "legacy file and a stale choice cleared, a retry when it can't be cleared, a start that died (a child "
           "process) recovered from, the driver picked again, and only files in the drivers folder taken, however it is "
           "spelled\n");
    return 0;
}
