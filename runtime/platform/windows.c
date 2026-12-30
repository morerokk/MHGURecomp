// Windows host layer (runtime/platform.h).
#include <windows.h>
#include <shlobj.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <timeapi.h>

#include "../log.h"
#include "../platform.h"

// ---- dedicated GPU on hybrid laptops
// NVIDIA Optimus and AMD switchable-graphics drivers read these from the exe at start: without them an unknown exe is
// put on the integrated GPU, and Optimus can leave the NVIDIA GPU out of the Vulkan device list entirely, so neither
// pick_device's discrete-first rule nor Windows' Graphics settings get to choose it. (MHGU_GPU still picks any listed one.)
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;

// ---- guest address space
// The 4 GB window is reserved up front; pages are committed on their first touch by the exception handler below
// (64 KB at a time), so only memory the game uses is backed.
static uint64_t g_lo, g_hi;
#define COMMIT_CHUNK 0x10000ull

static bool lazy_commit(uint64_t a) {
    if (a < g_lo || a >= g_hi) return false;
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery((void *)(uintptr_t)a, &mi, sizeof mi) || mi.State != MEM_RESERVE) return false;
    uint64_t base = a & ~(COMMIT_CHUNK - 1);
    return VirtualAlloc((void *)(uintptr_t)base, COMMIT_CHUNK, MEM_COMMIT, PAGE_READWRITE) != NULL;
}

void (*plat_touch_hook)(uint64_t guest_addr, int write);

static LONG CALLBACK vectored_handler(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    if (er->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || er->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
    uint64_t fa = er->ExceptionInformation[1];
    if (lazy_commit(fa)) {
        if (plat_touch_hook) plat_touch_hook(fa - g_lo, er->ExceptionInformation[0] == 1);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// The window keeps write tracking (MEM_WRITE_WATCH): the renderer re-uploads only textures / buffers whose pages the
// CPU wrote (plat_written_pages). Refused: no tracking, the renderer checks contents instead.
static bool g_write_watch;

bool plat_reserve_guest(uint64_t base, uint64_t size) {
    // (MHGU_NO_WRITE_WATCH=1: none, as on Linux - the renderer's content checks, for tests)
    void *p = getenv("MHGU_NO_WRITE_WATCH") ? NULL
            : VirtualAlloc((void *)(uintptr_t)base, size, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE);
    if (p == (void *)(uintptr_t)base) g_write_watch = true;
    else p = VirtualAlloc((void *)(uintptr_t)base, size, MEM_RESERVE, PAGE_READWRITE);
    if (p != (void *)(uintptr_t)base) return false;
    g_lo = base;
    g_hi = base + size;
    // A guard after the window: G2H keeps an address inside it, but a length or a step from there can run up to 4 GB
    // past its end; reserved and never committed (outside g_lo..g_hi, so the handler leaves it alone), any access there
    // faults, where something else of ours could otherwise have been mapped. Not having it is not fatal.
    if (VirtualAlloc((void *)(uintptr_t)(base + size), PLAT_GUEST_GUARD, MEM_RESERVE, PAGE_NOACCESS) != (void *)(uintptr_t)(base + size))
        rt_log("[plat] no guard reserved after the guest window (%lu)\n", GetLastError());
    AddVectoredExceptionHandler(1, vectored_handler);
    return true;
}

void plat_commit(uint64_t addr, uint64_t size) {
    if (!size) return;
    uint64_t a = addr & ~0xFFFull, e = (addr + size + 0xFFF) & ~0xFFFull;
    if (!VirtualAlloc((void *)(uintptr_t)a, e - a, MEM_COMMIT, PAGE_READWRITE))
        rt_log("[plat] commit %llx+%llx failed (%lu)\n", (unsigned long long)addr, (unsigned long long)size,
                GetLastError());
}

int plat_written_pages(uint64_t addr, uint64_t size, uint64_t *pages, int max, uint64_t *page) {
    if (!g_write_watch || addr < g_lo || addr + size > g_hi || max <= 0) return -1;
    ULONG_PTR n = (ULONG_PTR)max;
    DWORD gran = 4096;
    if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, (void *)(uintptr_t)addr, (SIZE_T)size, (PVOID *)pages, &n, &gran) != 0) return -1;
    *page = gran;
    if (n >= (ULONG_PTR)max) ResetWriteWatch((void *)(uintptr_t)addr, (SIZE_T)size);  // (more than fit: caller takes all)
    return (int)n;
}
const char *plat_write_watch_mode(void) { return g_write_watch ? "GetWriteWatch" : "none"; }
uint64_t plat_write_watch_faults(void) { return 0; }

bool plat_committed(uint64_t addr, uint64_t *end) {
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery((void *)(uintptr_t)addr, &mi, sizeof mi)) { *end = addr + 0x1000; return false; }
    *end = (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize;
    return mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
}

int plat_protect(uint64_t addr, uint64_t size, int prot) {
    DWORD p = prot == PLAT_PROT_NONE ? PAGE_NOACCESS : prot == PLAT_PROT_READ ? PAGE_READONLY : PAGE_READWRITE, old;
    if (addr >= g_lo && addr < g_hi) plat_commit(addr, size);
    return VirtualProtect((void *)(uintptr_t)addr, size, p, &old) ? 0 : -1;
}

// ---- time
static LARGE_INTEGER qpf;

uint64_t plat_now_ns(void) {
    if (!qpf.QuadPart) QueryPerformanceFrequency(&qpf);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    // (no 128-bit division, __udivti3 is slow and this is called all the time; the same result)
    uint64_t c = (uint64_t)t.QuadPart, f = (uint64_t)qpf.QuadPart;
    if (f == 10000000) return c * 100;  // (the usual frequency)
    return c / f * 1000000000u + c % f * 1000000000u / f;
}

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x2
#endif

void plat_sleep_until_ns(uint64_t t) {
    static __thread HANDLE timer;
    if (!timer) {
        timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
    }
    for (;;) {
        uint64_t now = plat_now_ns();
        if (now >= t) return;
        uint64_t left = t - now;
        if (left < 200000) { YieldProcessor(); continue; }
        LARGE_INTEGER due = {.QuadPart = -(LONGLONG)((left - 100000) / 100)};
        if (!timer || !SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) { Sleep(1); continue; }
        WaitForSingleObject(timer, INFINITE);
    }
}

// ---- process
void plat_init(void) {
    _fmode = _O_BINARY;
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    SetConsoleOutputCP(CP_UTF8);
    timeBeginPeriod(1);
}

unsigned long plat_process_id(void) { return GetCurrentProcessId(); }
bool plat_wait_process(unsigned long pid) {
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!process) return GetLastError() == ERROR_INVALID_PARAMETER;
    DWORD result = WaitForSingleObject(process, 30000);
    CloseHandle(process);
    return result == WAIT_OBJECT_0;
}

bool plat_lock_file(const char *path) {
    // (no sharing: a second open fails until this process ends and the system closes the handle; Wine keeps share
    // modes across processes too)
    HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) return true;
    return GetLastError() != ERROR_SHARING_VIOLATION;
}

static HANDLE g_use = INVALID_HANDLE_VALUE;  // (stays open: its locks go with the process)
bool plat_use_begin(const char *path) {
    if (g_use == INVALID_HANDLE_VALUE)
        g_use = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_use == INVALID_HANDLE_VALUE) return false;
    OVERLAPPED o = {0};
    if (LockFileEx(g_use, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &o)) return true;
    LockFileEx(g_use, 0, 0, 1, 0, &o);  // (waits while another process has it alone)
    return false;
}
void plat_use_share(void) {
    // (a shared lock may lie over this handle's own exclusive one, and the first unlock then takes off the exclusive
    // one: never a moment without a lock)
    OVERLAPPED o = {0};
    if (g_use != INVALID_HANDLE_VALUE && LockFileEx(g_use, LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &o))
        UnlockFileEx(g_use, 0, 1, 0, &o);
}

bool plat_exe_path(char *buf, size_t size) {
    DWORD n = GetModuleFileNameA(NULL, buf, (DWORD)size);
    return n > 0 && n < size;
}

// Started on its own (no game folder given): run in the executable's folder (MHGU_HOME: in that folder instead, created
// if missing - the settings, caches, mods and log there, the build folder untouched); a console window that is ours
// alone (a double-click in Explorer, a shortcut) goes away, the log goes to log.txt and fatal errors show a message box.
static bool g_own_log;

void plat_standalone(void) {
    char exe[MAX_PATH];
    const char *home = getenv("MHGU_HOME");
    if (home && *home) {
        CreateDirectoryA(home, NULL);
        SetCurrentDirectoryA(home);
    } else if (plat_exe_path(exe, sizeof exe)) {
        char *s = strrchr(exe, '\\');
        if (s) { *s = 0; SetCurrentDirectoryA(exe); }
    }
    DWORD ids[2];
    if (GetConsoleProcessList(ids, 2) == 1) {  // (from a terminal the terminal shares it: keep logging there)
        FreeConsole();
        if (freopen("log.txt", "w", stderr)) { setvbuf(stderr, NULL, _IONBF, 0); g_own_log = true; }
    }
}

// %APPDATA%\MHGURecomp (Roaming). The runtime opens files with the narrow (ANSI code page) functions, so a path the
// code page can't spell (a user name in another script) is handed out in its 8.3 short form instead.
bool plat_user_dir(char *buf, size_t size) {
    PWSTR base = NULL;
    if (SHGetKnownFolderPath(&FOLDERID_RoamingAppData, KF_FLAG_CREATE, NULL, &base) != S_OK) {
        CoTaskMemFree(base);
        return false;
    }
    wchar_t dir[MAX_PATH];
    int n = _snwprintf(dir, MAX_PATH, L"%ls\\MHGURecomp", base);
    CoTaskMemFree(base);
    if (n < 0 || n >= MAX_PATH) return false;
    CreateDirectoryW(dir, NULL);
    if (GetFileAttributesW(dir) == INVALID_FILE_ATTRIBUTES) return false;
    BOOL lossy = FALSE;
    int len = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, dir, -1, buf, (int)size, NULL, &lossy);
    if (len > 0 && !lossy) return true;
    wchar_t shrt[MAX_PATH];
    DWORD m = GetShortPathNameW(dir, shrt, MAX_PATH);
    if (!m || m >= MAX_PATH) return false;
    len = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, shrt, -1, buf, (int)size, NULL, &lossy);
    return len > 0 && !lossy;
}

bool plat_use_folder(const char *utf8, char *buf, size_t size) {
    wchar_t dir[MAX_PATH];
    if (!*utf8 || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, dir, MAX_PATH)) return false;
    for (wchar_t *p = dir; *p; p++) if (*p == L'/') *p = L'\\';
    // (a folder on a drive only: not \\server\share, \\?\ or \\.\, which reach other machines and devices. A network
    // folder can still be used through a drive letter it is mapped to.)
    if (dir[0] == L'\\' && (dir[1] == L'\\' || (dir[1] == L'?' && dir[2] == L'?'))) {
        rt_log("[plat] %s: a network or device path, not used (a mapped drive letter is)\n", utf8);
        return false;
    }
    for (wchar_t *p = dir; (p = wcschr(p + 1, L'\\'));) {  // (each missing folder on the way, then the folder itself)
        *p = 0;
        CreateDirectoryW(dir, NULL);
        *p = L'\\';
    }
    CreateDirectoryW(dir, NULL);
    DWORD attr = GetFileAttributesW(dir);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return false;
    BOOL lossy = FALSE;
    int len = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, dir, -1, buf, (int)size, NULL, &lossy);
    if (len > 0 && !lossy) return true;
    wchar_t shrt[MAX_PATH];
    DWORD m = GetShortPathNameW(dir, shrt, MAX_PATH);
    if (!m || m >= MAX_PATH) return false;
    len = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, shrt, -1, buf, (int)size, NULL, &lossy);
    return len > 0 && !lossy;
}

const char *plat_utf8_path(const char *path, char *buf, size_t size) {
    wchar_t w[1024];
    int n = MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, path, -1, w, 1024);
    if (!n || !WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, (int)size, NULL, NULL)) snprintf(buf, size, "%s", path);
    return buf;
}

bool plat_plain_entry(const char *path, bool dir) {
    DWORD a = GetFileAttributesA(path);  // (a symlink or junction is a reparse point; GetFileAttributes doesn't follow it)
    if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    return dir ? (a & FILE_ATTRIBUTE_DIRECTORY) != 0 : !(a & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE));
}

static int count_files(const char *dir, int depth) {
    char pat[MAX_PATH * 2];
    if (depth > 32 || snprintf(pat, sizeof pat, "%s\\*", dir) >= (int)sizeof pat) return 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileExA(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do {
        if (fd.cFileName[0] == '.') continue;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) { n++; continue; }
        char sub[MAX_PATH * 2];
        if (snprintf(sub, sizeof sub, "%s\\%s", dir, fd.cFileName) < (int)sizeof sub) n += count_files(sub, depth + 1);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}
int plat_count_files(const char *dir) { return count_files(dir, 0); }

// (the time as stat gives it: UTC seconds since 1970, from 100 ns ticks since 1601)
static int64_t unix_secs(LARGE_INTEGER t) { return (int64_t)(((uint64_t)t.QuadPart - 116444736000000000ull) / 10000000ull); }

bool plat_file_stamp(const char *path, uint64_t *size, int64_t *mtime, int64_t *change) {
    // (FILE_READ_ATTRIBUTES only: no data read, which Defender doesn't scan)
    HANDLE h = CreateFileA(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    FILE_BASIC_INFO b;
    FILE_STANDARD_INFO s;
    bool ok = GetFileInformationByHandleEx(h, FileBasicInfo, &b, sizeof b) &&
              GetFileInformationByHandleEx(h, FileStandardInfo, &s, sizeof s);
    CloseHandle(h);
    if (!ok) return false;
    *size = (uint64_t)s.EndOfFile.QuadPart, *mtime = unix_secs(b.LastWriteTime), *change = b.ChangeTime.QuadPart;
    return true;
}

// The folder's listing through its handle: what FindFirstFile gives, and ChangeTime as well. FileIdBothDirectoryInfo, not
// the leaner FileFullDirectoryInfo: Windows 7 doesn't have that one, and every folder there counted as unreadable (#628).
// Names as the narrow (ANSI) file functions give and take them, as FindFirstFileA's were.
bool plat_list_dir(const char *dir, PlatListFn fn, void *arg) {
    HANDLE h = CreateFileA(dir, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    enum { BUF = 64 << 10 };
    uint8_t *buf = malloc(BUF);
    bool any = false;
    while (buf && GetFileInformationByHandleEx(h, FileIdBothDirectoryInfo, buf, BUF)) {
        any = true;
        for (const FILE_ID_BOTH_DIR_INFO *e = (const FILE_ID_BOTH_DIR_INFO *)buf;;
             e = (const FILE_ID_BOTH_DIR_INFO *)((const uint8_t *)e + e->NextEntryOffset)) {
            char n[MAX_PATH * 2];
            int len = WideCharToMultiByte(CP_ACP, 0, e->FileName, (int)(e->FileNameLength / 2), n, sizeof n - 1, NULL,
                                          NULL);
            if (len > 0 && (n[len] = 0, strcmp(n, ".") && strcmp(n, ".."))) {
                if (e->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {  // (a link or junction: what it points at)
                    char p[MAX_PATH * 2];
                    struct stat st;
                    uint64_t size;
                    int64_t mtime, change;
                    if (snprintf(p, sizeof p, "%s\\%s", dir, n) < (int)sizeof p && stat(p, &st) == 0) {
                        int kind = S_ISDIR(st.st_mode) ? PLAT_ENT_DIR : S_ISREG(st.st_mode) ? PLAT_ENT_FILE : PLAT_ENT_OTHER;
                        if (kind != PLAT_ENT_FILE) fn(n, kind, 0, 0, 0, arg);
                        else if (plat_file_stamp(p, &size, &mtime, &change)) fn(n, kind, size, mtime, change, arg);
                    }
                } else if (e->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    fn(n, PLAT_ENT_DIR, 0, 0, 0, arg);
                } else {
                    fn(n, PLAT_ENT_FILE, (uint64_t)e->EndOfFile.QuadPart, unix_secs(e->LastWriteTime),
                       e->ChangeTime.QuadPart, arg);
                }
            }
            if (!e->NextEntryOffset) break;
        }
    }
    // (an empty folder still lists "." and "..": no entries at all is a folder that couldn't be read)
    bool ok = buf && (any || GetLastError() == ERROR_NO_MORE_FILES);
    free(buf);
    CloseHandle(h);
    return ok;
}

void plat_error_box(const char *msg) { MessageBoxA(NULL, msg, "MHGU Recomp", MB_OK | MB_ICONERROR); }

void plat_fatal_notice(void) {
    if (g_own_log)
        plat_error_box("The game stopped because of an error. The details are in log.txt, next to mhgurecomp.exe.");
}

void plat_x11_display(void *display) { (void)display; }  // (no X11 here)

// ---- diagnostics
const char *plat_symbol(uint64_t pc, uint64_t *offset) {
    static __thread char name[MAX_PATH];
    HMODULE m;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)(uintptr_t)pc, &m))
        return NULL;
    if (m == GetModuleHandleA(NULL)) return NULL;
    char path[MAX_PATH];
    if (!GetModuleFileNameA(m, path, sizeof path)) return NULL;
    const char *b = strrchr(path, '\\');
    snprintf(name, sizeof name, "%s", b ? b + 1 : path);
    if (offset) *offset = pc - (uint64_t)(uintptr_t)m;
    return name;
}

const char *rt_host_fn_name(uint64_t pc, uint64_t *offset);  // runtime/dispatch.c

void plat_print_backtrace(void) {
    void *bt[64];
    USHORT n = RtlCaptureStackBackTrace(0, 64, bt, NULL);
    uint64_t exe = (uint64_t)(uintptr_t)GetModuleHandleA(NULL);
    for (int i = 0; i < n; i++) {
        uint64_t pc = (uint64_t)(uintptr_t)bt[i], off = 0;
        const char *s = rt_host_fn_name(pc, &off);
        if (!s) s = plat_symbol(pc, &off);
        if (s) rt_log("  #%-2d %016llx %s+%llx\n", i, (unsigned long long)pc, s, (unsigned long long)off);
        else rt_log("  #%-2d %016llx mhgurecomp+%llx\n", i, (unsigned long long)pc,
                     (unsigned long long)(pc - exe));
    }
}

static LONG WINAPI unhandled_filter(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    uint64_t fa = er->NumberParameters >= 2 ? er->ExceptionInformation[1] : 0;
    char what[48];
    snprintf(what, sizeof what, "exception %08lx", er->ExceptionCode);
    uint64_t lr = 0;
    MEMORY_BASIC_INFORMATION mi;
    if (VirtualQuery((void *)(uintptr_t)ep->ContextRecord->Rsp, &mi, sizeof mi) && mi.State == MEM_COMMIT)
        lr = *(uint64_t *)(uintptr_t)ep->ContextRecord->Rsp;
    rt_fault_report(what, fa, ep->ContextRecord->Rip, lr);
}

void plat_crash_handler_install(void) {
    ULONG guarantee = 64 << 10;
    SetThreadStackGuarantee(&guarantee);
    static bool installed;
    if (installed) return;
    installed = true;
    SetUnhandledExceptionFilter(unhandled_filter);
}

// ---- POSIX shims (win_compat.h)
static ssize_t prw(int fd, void *buf, size_t n, off_t off, bool write) {
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) return -1;
    size_t done = 0;
    while (done < n) {
        OVERLAPPED ov = {0};
        uint64_t o = (uint64_t)off + done;
        ov.Offset = (DWORD)o;
        ov.OffsetHigh = (DWORD)(o >> 32);
        DWORD chunk = n - done > 0x40000000 ? 0x40000000 : (DWORD)(n - done), got = 0;
        BOOL ok = write ? WriteFile(h, (const char *)buf + done, chunk, &got, &ov)
                        : ReadFile(h, (char *)buf + done, chunk, &got, &ov);
        if (!ok) {
            if (GetLastError() == ERROR_HANDLE_EOF) break;
            return done ? (ssize_t)done : -1;
        }
        if (!got) break;
        done += got;
    }
    return (ssize_t)done;
}
ssize_t pread(int fd, void *buf, size_t n, off_t off) { return prw(fd, buf, n, off, false); }
ssize_t pwrite(int fd, const void *buf, size_t n, off_t off) { return prw(fd, (void *)buf, n, off, true); }
// (GetWriteWatch sees the OS's own writes too: guest memory takes file reads directly)
int64_t plat_pread_guest(int fd, void *dst, uint64_t n, int64_t off) { return pread(fd, dst, (size_t)n, (off_t)off); }

bool plat_memory_status(uint64_t *ram, uint64_t *ram_free, uint64_t *commit_free) {
    MEMORYSTATUSEX m = {.dwLength = sizeof m};
    if (!GlobalMemoryStatusEx(&m)) return false;
    *ram = m.ullTotalPhys, *ram_free = m.ullAvailPhys, *commit_free = m.ullAvailPageFile;
    return true;
}
