// Development file reloads. New app:/ opens use current layered host files;
// the mounted storage image and previously opened SDK handles stay untouched.
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "hle.h"
#include "mods.h"
#include "romfs.h"

#ifndef O_BINARY
#define O_BINARY 0
#endif

static pthread_mutex_t files_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { uint32_t handle; int fd; uint64_t size; } files[128];
static uint32_t serial;
static uint32_t sdk[8];

static bool ours(uint32_t handle) { return (handle & 0xff000000u) == 0xff000000u; }
static int file_slot(uint32_t handle) {
    for (int i = 0; i < 128; i++)
        if (files[i].handle == handle) return i;
    return -1;
}

static void file_open(Cpu *c) {
    const char *path = ARGP(1);
    if (strncmp(path, "app:/", 5) || ARG(2) != 1) { fnhook_call_next(c, sdk[0]); return; }
    const char *host = romfs_host_path(path + 5);
    if (!host) { RET(MAKE_RESULT(2, 1)); return; }
    int fd = open(host, O_RDONLY | O_BINARY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st)) {
        if (fd >= 0) close(fd);
        RET(MAKE_RESULT(2, 1)); return;
    }
    pthread_mutex_lock(&files_lock);
    int slot = 0;
    while (slot < 128 && files[slot].handle) slot++;
    if (slot < 128) {
        uint32_t handle = 0xff000000u | (++serial & 0x00ffffffu);
        files[slot].handle = handle;
        files[slot].fd = fd;
        files[slot].size = st.st_size;
        ST32(ARG(0), handle);
    } else close(fd);
    pthread_mutex_unlock(&files_lock);
    RET(slot < 128 ? 0 : MAKE_RESULT(2, 6001));
}

static void file_close(Cpu *c) {
    uint32_t handle = ARG(0);
    if (!ours(handle)) { fnhook_call_next(c, sdk[1]); return; }
    pthread_mutex_lock(&files_lock);
    int i = file_slot(handle);
    if (i >= 0) { close(files[i].fd); files[i].handle = 0; }
    pthread_mutex_unlock(&files_lock);
    RET(0);
}

static void file_size(Cpu *c) {
    uint32_t handle = ARG(1);
    if (!ours(handle)) { fnhook_call_next(c, sdk[2]); return; }
    pthread_mutex_lock(&files_lock);
    int i = file_slot(handle);
    if (i >= 0) ST64(ARG(0), files[i].size);
    pthread_mutex_unlock(&files_lock);
    RET(i >= 0 ? 0 : MAKE_RESULT(2, 6001));
}

static void file_read(Cpu *c, bool partial, int which) {
    uint32_t handle = ARG(partial ? 1 : 0);
    if (!ours(handle)) { fnhook_call_next(c, sdk[which]); return; }
    int64_t off = (int64_t)ARG64(2);
    uint32_t buffer = STK(0), size = STK(1);
    pthread_mutex_lock(&files_lock);
    int i = file_slot(handle);
    int64_t read = -1;
    if (i >= 0 && off >= 0 && (uint64_t)off <= files[i].size &&
        (partial || size <= files[i].size - off)) {
        if (size > files[i].size - off) size = (uint32_t)(files[i].size - off);
        read = size ? plat_pread_guest(files[i].fd, G2H(buffer), size, off) : 0;
    }
    pthread_mutex_unlock(&files_lock);
    if (partial && read >= 0) ST32(ARG(0), read);
    RET(read == size ? 0 : MAKE_RESULT(2, 6001));
}
static void read_full(Cpu *c) { file_read(c, false, 3); }
static void read_option(Cpu *c) { file_read(c, false, 4); }
static void read_partial(Cpu *c) { file_read(c, true, 5); }
static void read_partial_option(Cpu *c) { file_read(c, true, 6); }

static void file_type(Cpu *c) {
    const char *path = ARGP(1);
    if (!strncmp(path, "app:/", 5)) {
        int type = romfs_host_type(path + 5);
        if (type >= 0) ST32(ARG(0), type);
        RET(type >= 0 ? 0 : MAKE_RESULT(2, 1)); return;
    }
    fnhook_call_next(c, sdk[7]);
}

bool mods_reload_files(void) {
    static const char *names[] = {
        "_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci",
        "_ZN2nn2fs9CloseFileENS0_10FileHandleE",
        "_ZN2nn2fs11GetFileSizeEPxNS0_10FileHandleE",
        "_ZN2nn2fs8ReadFileENS0_10FileHandleExPvj",
        "_ZN2nn2fs8ReadFileENS0_10FileHandleExPvjRKNS0_10ReadOptionE",
        "_ZN2nn2fs8ReadFileEPjNS0_10FileHandleExPvj",
        "_ZN2nn2fs8ReadFileEPjNS0_10FileHandleExPvjRKNS0_10ReadOptionE",
        "_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc",
    };
    static const HostFn handlers[] = {file_open, file_close, file_size, read_full, read_option, read_partial, read_partial_option, file_type};
    if (!sdk[0]) {
        for (int i = 0; i < 8; i++) {
            uint32_t addr = loader_find_symbol(names[i]);
            if (!addr || !fnhook_room(addr, false)) return false;
        }
        // Install OpenFile last: no synthetic handle can escape before all
        // operations that accept it are ready. Roll back a partial install.
        for (int i = 7; i >= 0; i--) {
            sdk[i] = loader_find_symbol(names[i]);
            char name[256]; snprintf(name, sizeof name, "mods:reload:%s", names[i]);
            if (fnhook_set_outer(sdk[i], hle_register(name, handlers[i]))) continue;
            for (int j = i + 1; j < 8; j++) fnhook_set_outer(sdk[j], 0);
            memset(sdk, 0, sizeof sdk);
            return false;
        }
    }
    char base[1100];
    snprintf(base, sizeof base, "%s/romfs", g_game_dir);
    const char *layers[64];
    int n = mods_romfs_layers(layers, 64);
    bool ok = romfs_reload(base, layers, n);
    for (int i = 0; i < n; i++) free((void *)layers[i]);
    return ok;
}
