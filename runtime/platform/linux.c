// Linux host layer (runtime/platform.h).
//
// The guest window is reserved PROT_NONE up front and pages are backed on their first touch by the SIGSEGV handler
// below (64 KB at a time), exactly as windows.c does with MEM_RESERVE + MEM_COMMIT.
//
// Differences from Windows worth knowing:
// - GetWriteWatch's equivalent is userfaultfd write protection: asynchronous, read with the PAGEMAP_SCAN ioctl (Linux
//   6.7+, as Wine does it), else synchronous with a thread taking the faults (5.7+, Android phones). Without either,
//   plat_written_pages() reports "no write tracking" (< 0), and the renderer checks texture / buffer contents itself
//   instead of trusting a dirty-page list (runtime/nvn/vulkan/textures.c).
// - Signal handlers are process-wide, so one SIGSEGV handler does both jobs: back a guest page, or report the fault.
//   It is installed by plat_reserve_guest(), i.e. from main.c's constructor, before any guest code can run.
// - No console to keep or free: with stderr not a terminal nobody is watching, so the log goes to log.txt.
// Android (bionic) uses this file too, with runtime/platform/android.c for the app's folder and its message box.
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <sys/ucontext.h>
#include <time.h>
#include <unistd.h>

#include "../exitcode.h"
#include "../platform.h"

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
#if defined(__has_include)
#if __has_include(<linux/userfaultfd.h>)
#include <linux/userfaultfd.h>
#if defined(UFFDIO_WRITEPROTECT_MODE_WP) && defined(UFFD_USER_MODE_ONLY) && defined(__NR_userfaultfd)
#define HAVE_UFFD_WP 1     // synchronous write protection (headers from 5.11 on)
#if __has_include(<linux/fs.h>)
#include <linux/fs.h>
#endif
#if defined(PAGEMAP_SCAN) && defined(UFFD_FEATURE_WP_ASYNC) && defined(UFFD_FEATURE_WP_UNPOPULATED)
#define HAVE_UFFD_ASYNC 1  // asynchronous, read with PAGEMAP_SCAN (headers from 6.7 on)
#endif
#endif
#endif
#endif

#ifdef __ANDROID__
const char *android_home(void);  // runtime/platform/android.c
void android_load_env(void);
void android_first_start(void);
void android_unpack_assets(void);
void android_error_box(const char *msg);
void android_mark_crash(void);   // (the next start offers to share the log)
// (bionic has execinfo's backtrace() only from Android 13 on: the unwinder's)
#include <unwind.h>
typedef struct { void **bt; int n, max; } Unwound;
static _Unwind_Reason_Code unwind_step(struct _Unwind_Context *uc, void *arg) {
    Unwound *u = arg;
    uintptr_t pc = _Unwind_GetIP(uc);
    if (pc && u->n < u->max) u->bt[u->n++] = (void *)pc;
    return u->n < u->max ? _URC_NO_REASON : _URC_END_OF_STACK;
}
static int backtrace(void **bt, int max) {
    Unwound u = {bt, 0, max};
    _Unwind_Backtrace(unwind_step, &u);
    return u.n;
}
#else
#include <execinfo.h>
#endif

// The interrupted thread's registers in a signal handler, and whether the fault was a write (1 / 0, -1 unknown).
#if defined(__x86_64__)
static uint64_t ctx_pc(const ucontext_t *c) { return (uint64_t)c->uc_mcontext.gregs[REG_RIP]; }
static uint64_t ctx_sp(const ucontext_t *c) { return (uint64_t)c->uc_mcontext.gregs[REG_RSP]; }
static int ctx_write(const ucontext_t *c) { return (c->uc_mcontext.gregs[REG_ERR] & 2) != 0; }
#elif defined(__aarch64__)
static uint64_t ctx_pc(const ucontext_t *c) { return c->uc_mcontext.pc; }
static uint64_t ctx_sp(const ucontext_t *c) { return c->uc_mcontext.sp; }
static int ctx_write(const ucontext_t *c) {  // (the data abort's ESR, in the records after the registers: bit 6 WnR)
    const uint8_t *p = c->uc_mcontext.__reserved, *end = p + sizeof c->uc_mcontext.__reserved;
    while (p + sizeof(struct _aarch64_ctx) <= end) {
        const struct _aarch64_ctx *h = (const struct _aarch64_ctx *)p;
        if (!h->magic || h->size < sizeof *h) break;
        if (h->magic == ESR_MAGIC) return (((const struct esr_context *)h)->esr >> 6) & 1;
        p += h->size;
    }
    return -1;
}
#endif

// ---- guest address space
static uint64_t g_lo, g_hi;
#define COMMIT_CHUNK 0x10000ull
#define MAX_CHUNKS ((0x100000000ull + COMMIT_CHUNK - 1) / COMMIT_CHUNK)

// Per-chunk state, so the fault handler can tell "not backed yet" (back it and resume) from a real fault in backed
// memory (report it) without a lock: a signal handler may not take one, and several guest threads faulting into the
// same fresh chunk is the normal case. 0 not backed, 1 somebody is backing it, 2 backed.
enum { CHUNK_FREE = 0, CHUNK_BUSY, CHUNK_READY };
static _Atomic unsigned char g_chunk[MAX_CHUNKS];

// ---- page write tracking (plat_written_pages): every backed chunk is registered with a userfaultfd for write
// protection. Two ways, the first this kernel has:
// - Asynchronous (6.7+): PAGEMAP_SCAN lists the pages written since they were last protected (PAGE_IS_WRITTEN) and
//   protects them again in the same call; the kernel itself lifts the protection at the next write (no fault handler,
//   no thread), kernel writes included (read() into guest memory).
// - Synchronous (5.7+; Android phones): a write to a protected page stops its thread until ww_thread, reading the
//   userfaultfd, has set the page's bit in g_dirty and lifted the protection. A query reports the set bits, protects
//   those pages again and clears them. g_ww_lock keeps that apart from the thread: an unprotected page always has its
//   bit set, so no write goes unseen. Before 6.4 a page never touched can't be protected (no page table entry to mark)
//   and would take writes unseen: chunks are then backed whole (g_ww_populate). The kernel's own writes into a
//   protected page fail (the userfaultfd takes user-mode faults only, as unprivileged processes may): file reads into
//   guest memory go through plat_pread_guest's buffer.
// g_ww: 1 on, else why not (log.txt shows it): -2 off (MHGU_NO_WRITE_WATCH / MHGU_WRITE_WATCH=0), -3 no userfaultfd
// (blocked or not built in), -4 the kernel has no write protection for it (before 5.7), -5 setting up failed, -6 a
// chunk couldn't be registered, -7 built without the headers, -8 pages couldn't be protected again.
static int g_ww = -7;
#ifdef HAVE_UFFD_WP
static int g_uffd = -1;
static bool g_ww_sync, g_ww_populate;
static uint64_t g_pg;
static _Atomic uint64_t *g_dirty;  // (sync) a bit per page of the window: written since protected, or never protected
static pthread_mutex_t g_ww_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_ww_faults;
#ifdef HAVE_UFFD_ASYNC
static int g_pagemap = -1;
#endif

static uint64_t page_bit(uint64_t a, _Atomic uint64_t **w) {
    uint64_t i = (a - g_lo) / g_pg;
    *w = &g_dirty[i >> 6];
    return 1ull << (i & 63);
}
static bool dirty_get(uint64_t a) { _Atomic uint64_t *w; uint64_t b = page_bit(a, &w); return (atomic_load(w) & b) != 0; }
static void dirty_set(uint64_t a) { _Atomic uint64_t *w; uint64_t b = page_bit(a, &w); atomic_fetch_or(w, b); }
static void dirty_clear(uint64_t a) { _Atomic uint64_t *w; uint64_t b = page_bit(a, &w); atomic_fetch_and(w, ~b); }

static int uffd_open(void) {
    int fd = (int)syscall(__NR_userfaultfd, O_CLOEXEC | O_NONBLOCK | UFFD_USER_MODE_ONLY);
    if (fd < 0) fd = (int)syscall(__NR_userfaultfd, O_CLOEXEC | O_NONBLOCK);  // (kernels before 5.11: no such flag)
    return fd;
}

// (sync) The write faults: mark the page written, then lift its protection, which also lets the thread go on.
static void *ww_thread(void *arg) {
    (void)arg;
    struct uffd_msg m[32];
    struct pollfd p = {.fd = g_uffd, .events = POLLIN};
    for (;;) {
        if (poll(&p, 1, -1) <= 0) continue;
        ssize_t r = read(g_uffd, m, sizeof m);
        if (r <= 0) continue;
        for (ssize_t i = 0; i < r / (ssize_t)sizeof *m; i++) {
            if (m[i].event != UFFD_EVENT_PAGEFAULT) continue;
            uint64_t a = m[i].arg.pagefault.address & ~(g_pg - 1);
            pthread_mutex_lock(&g_ww_lock);
            if (a >= g_lo && a < g_hi) dirty_set(a);
            struct uffdio_writeprotect wp = {.range = {.start = a, .len = g_pg}, .mode = 0};
            if (ioctl(g_uffd, UFFDIO_WRITEPROTECT, &wp)) {
                struct uffdio_range w = {.start = a, .len = g_pg};
                ioctl(g_uffd, UFFDIO_WAKE, &w);
            }
            pthread_mutex_unlock(&g_ww_lock);
            atomic_fetch_add(&g_ww_faults, 1);
        }
    }
    return NULL;
}
#endif

static void ww_init(void) {
#ifdef HAVE_UFFD_WP
    // (MHGU_WRITE_WATCH, tests: 0 off, "sync" never the asynchronous way, "sync-old" also as a kernel before 6.4)
    const char *env = getenv("MHGU_WRITE_WATCH");
    if (getenv("MHGU_NO_WRITE_WATCH") || (env && !strcmp(env, "0"))) { g_ww = -2; return; }
    bool force_sync = env && !strncmp(env, "sync", 4), force_old = env && !strcmp(env, "sync-old");
    g_pg = (uint64_t)sysconf(_SC_PAGESIZE);
    int fd = uffd_open();
    if (fd < 0) { g_ww = -3; return; }
    struct uffdio_api api = {.api = UFFD_API};  // (no features asked: it answers with what this kernel has)
    int bad = ioctl(fd, UFFDIO_API, &api);
    close(fd);
    if (bad) { g_ww = -4; return; }
    uint64_t have = api.features;
#ifdef HAVE_UFFD_ASYNC
    if (!force_sync && (have & UFFD_FEATURE_WP_ASYNC)) {
        int pm = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
        fd = pm >= 0 ? uffd_open() : -1;
        struct uffdio_api a = {.api = UFFD_API, .features = UFFD_FEATURE_WP_ASYNC | UFFD_FEATURE_WP_UNPOPULATED};
        if (fd >= 0 && !ioctl(fd, UFFDIO_API, &a)) { g_uffd = fd, g_pagemap = pm, g_ww = 1; return; }
        if (fd >= 0) close(fd);
        if (pm >= 0) close(pm);
    }
#endif
    if (!(have & UFFD_FEATURE_PAGEFAULT_FLAG_WP)) { g_ww = -4; return; }
    uint64_t want = UFFD_FEATURE_PAGEFAULT_FLAG_WP;
#ifdef UFFD_FEATURE_WP_UNPOPULATED
    if ((have & UFFD_FEATURE_WP_UNPOPULATED) && !force_old) want |= UFFD_FEATURE_WP_UNPOPULATED;
#endif
    g_ww_populate = want == UFFD_FEATURE_PAGEFAULT_FLAG_WP;
    size_t words = (size_t)(((g_hi - g_lo) / g_pg + 63) / 64);
    g_dirty = malloc(words * sizeof *g_dirty);
    if (!g_dirty) { g_ww = -5; return; }
    memset((void *)g_dirty, 0xff, words * sizeof *g_dirty);  // (nothing protected yet: all count as written)
    fd = uffd_open();
    struct uffdio_api a = {.api = UFFD_API, .features = want};
    if (fd < 0 || ioctl(fd, UFFDIO_API, &a)) { if (fd >= 0) close(fd); g_ww = -4; return; }
    g_uffd = fd;
    pthread_t t;
    if (pthread_create(&t, NULL, ww_thread, NULL)) { close(fd); g_uffd = -1; g_ww = -5; return; }
    pthread_detach(t);
    g_ww_sync = true, g_ww = 1;
#endif
}

static bool chunk_back(uint64_t base) {
    int flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE;
#ifdef HAVE_UFFD_WP
    if (g_ww == 1 && g_ww_populate) flags |= MAP_POPULATE;  // (every page present, so every page can be protected)
#endif
    void *p = mmap((void *)(uintptr_t)base, COMMIT_CHUNK, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (p != (void *)(uintptr_t)base) return false;
#ifdef HAVE_UFFD_WP
    // (a fresh mapping, not yet protected: its pages count as written until the first query, as with MEM_WRITE_WATCH)
    struct uffdio_register r = {.range = {.start = base, .len = COMMIT_CHUNK}, .mode = UFFDIO_REGISTER_MODE_WP};
    if (g_ww == 1 && ioctl(g_uffd, UFFDIO_REGISTER, &r)) g_ww = -6;  // (from then on: content checks)
#endif
    return true;
}

#if defined(__ANDROID__) && defined(HAVE_UFFD_WP)
// Android: env.txt (MHGU_NO_WRITE_WATCH...) is only read in plat_init, so the tracking starts there, and the chunks
// already backed by then are registered now (filled first where untouched pages can't be protected). No guest code
// runs yet; a chunk backed meanwhile registers itself (twice is harmless).
static void ww_start_late(void) {
    ww_init();
    if (g_ww != 1) return;
    for (uint64_t i = 0; i < MAX_CHUNKS && g_lo + i * COMMIT_CHUNK < g_hi; i++) {
        if (atomic_load(&g_chunk[i]) != CHUNK_READY) continue;
        uint64_t base = g_lo + i * COMMIT_CHUNK;
        if (g_ww_populate)
            for (uint64_t p = base; p < base + COMMIT_CHUNK; p += g_pg)  // (a write that changes nothing: page present)
                __atomic_fetch_or((uint8_t *)(uintptr_t)p, 0, __ATOMIC_RELAXED);
        struct uffdio_register r = {.range = {.start = base, .len = COMMIT_CHUNK}, .mode = UFFDIO_REGISTER_MODE_WP};
        if (ioctl(g_uffd, UFFDIO_REGISTER, &r)) { g_ww = -6; return; }
    }
}
#endif

// The faulting address is inside the window and its chunk is not backed: back it. True = resume the instruction.
static bool lazy_commit(uint64_t a) {
    if (a < g_lo || a >= g_hi) return false;
    uint64_t idx = (a - g_lo) / COMMIT_CHUNK;
    if (idx >= MAX_CHUNKS) return false;
    unsigned char expect = CHUNK_FREE;
    if (atomic_compare_exchange_strong(&g_chunk[idx], &expect, CHUNK_BUSY)) {
        bool ok = chunk_back(g_lo + idx * COMMIT_CHUNK);
        atomic_store(&g_chunk[idx], ok ? CHUNK_READY : CHUNK_FREE);
        return ok;
    }
    while (atomic_load(&g_chunk[idx]) == CHUNK_BUSY) atomic_thread_fence(memory_order_acquire);
    return atomic_load(&g_chunk[idx]) == CHUNK_READY;  // (whoever won it backed the page: resume)
}

void (*plat_touch_hook)(uint64_t guest_addr, int write);
static void fault_handler(int sig, siginfo_t *si, void *uc);

bool plat_reserve_guest(uint64_t base, uint64_t size) {
    void *p = mmap((void *)(uintptr_t)base, size, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0);
    if (p != (void *)(uintptr_t)base) return false;
    g_lo = base;
    g_hi = base + size;
#ifndef __ANDROID__
    ww_init();  // (Android: ww_start_late, in plat_init)
#endif
    struct sigaction sa = {0};
    sa.sa_sigaction = fault_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    return true;
}

void plat_commit(uint64_t addr, uint64_t size) {
    if (!size) return;
    uint64_t a = addr & ~(COMMIT_CHUNK - 1), e = (addr + size + COMMIT_CHUNK - 1) & ~(COMMIT_CHUNK - 1);
    for (uint64_t c = a; c < e && c < g_hi; c += COMMIT_CHUNK) lazy_commit(c);
    if (e > g_hi)
        fprintf(stderr, "[plat] commit %llx+%llx past the guest window\n", (unsigned long long)addr,
                (unsigned long long)size);
}

#ifdef HAVE_UFFD_WP
// (sync) plat_written_pages: the set bits, then those pages protected again and their bits cleared, under g_ww_lock.
static int written_sync(uint64_t addr, uint64_t size, uint64_t *pages, int max) {
    const uint64_t pg = g_pg;
    uint64_t a0 = addr & ~(pg - 1), e = (addr + size + pg - 1) & ~(pg - 1);
    if (e > g_hi) e = g_hi;
    plat_commit(a0, e - a0);  // (backed = registered: protectable)
    pthread_mutex_lock(&g_ww_lock);
    int n = 0;
    for (uint64_t p = a0; p < e && n < max; p += pg)
        if (dirty_get(p)) pages[n++] = p;
    bool all = n >= max;  // (more than fit: all of the range is protected again, the caller takes all)
    bool ok = true;
    for (uint64_t p = a0; p < e && ok;) {
        if (!all && !dirty_get(p)) { p += pg; continue; }
        // a run of written pages, within one chunk (kernels before 6.x protect inside one mapping only)
        uint64_t q = p + pg, cend = (p & ~(COMMIT_CHUNK - 1)) + COMMIT_CHUNK;
        while (q < e && q < cend && (all || dirty_get(q))) q += pg;
        struct uffdio_writeprotect wp = {.range = {.start = p, .len = q - p}, .mode = UFFDIO_WRITEPROTECT_MODE_WP};
        if (ioctl(g_uffd, UFFDIO_WRITEPROTECT, &wp)) ok = false;
        else for (uint64_t c = p; c < q; c += pg) dirty_clear(c);
        p = q;
    }
    pthread_mutex_unlock(&g_ww_lock);
    if (!ok) { g_ww = -8; return -1; }  // (bits still set where it failed: those pages stay "written")
    return n;
}
#endif

// The pages of [addr, addr + size) written since the last call over them, which protects them again (GetWriteWatch
// with WRITE_WATCH_FLAG_RESET). max or more: the caller takes the whole range as written. < 0: no tracking (g_ww),
// or part of the range isn't backed / registered (PM_SCAN_CHECK_WPASYNC refuses it): that caller checks contents.
int plat_written_pages(uint64_t addr, uint64_t size, uint64_t *pages, int max, uint64_t *page) {
#ifdef HAVE_UFFD_WP
    if (g_ww != 1) return g_ww;
    if (addr < g_lo || addr + size > g_hi || max <= 0 || !size) return -1;
    if (g_ww_sync) {
        *page = g_pg;
        return written_sync(addr, size, pages, max);
    }
#endif
#ifdef HAVE_UFFD_ASYNC
    struct page_region reg[64];
    struct pm_scan_arg a = {.size = sizeof a, .flags = PM_SCAN_WP_MATCHING | PM_SCAN_CHECK_WPASYNC, .start = addr,
                            .end = addr + size, .vec = (uint64_t)(uintptr_t)reg, .vec_len = 64,
                            .max_pages = (uint64_t)max, .category_mask = PAGE_IS_WRITTEN, .return_mask = PAGE_IS_WRITTEN};
    const uint64_t pg = g_pg;  // (16 KB on some ARM kernels: the renderer then declines tracking)
    int n = 0;
    bool backed = false;
    for (;;) {
        long r = ioctl(g_pagemap, PAGEMAP_SCAN, &a);
        if (r < 0 && errno == EPERM && !backed) {  // (a chunk not backed yet, so not registered: back it, once)
            plat_commit(a.start, addr + size - a.start);
            backed = true;
            continue;
        }
        if (r < 0) return -1;
        for (long i = 0; i < r; i++)
            for (uint64_t p = reg[i].start; p < reg[i].end && n < max; p += pg) pages[n++] = p;
        if (n >= max || a.walk_end >= addr + size) break;
        a.start = a.walk_end, a.max_pages = (uint64_t)(max - n);  // (the regions filled up: go on from there)
    }
    if (n >= max) {  // (more than fit, some still unprotected: protect the whole range, the caller takes all)
        struct uffdio_writeprotect wp = {.range = {.start = addr, .len = size}, .mode = UFFDIO_WRITEPROTECT_MODE_WP};
        ioctl(g_uffd, UFFDIO_WRITEPROTECT, &wp);
    }
    *page = pg;
    return n;
#else
    (void)addr; (void)size; (void)pages; (void)max; (void)page;
    return g_ww < 0 ? g_ww : -1;  // no write watching here: the renderer compares contents
#endif
}

const char *plat_write_watch_mode(void) {
#ifdef HAVE_UFFD_WP
    if (g_ww == 1)
        return !g_ww_sync ? "userfaultfd, asynchronous" : g_ww_populate ? "userfaultfd, synchronous, chunks backed whole"
                                                                        : "userfaultfd, synchronous";
#endif
    return "none";
}

uint64_t plat_write_watch_faults(void) {
#ifdef HAVE_UFFD_WP
    return atomic_load(&g_ww_faults);
#else
    return 0;
#endif
}

int64_t plat_pread_guest(int fd, void *dst, uint64_t n, int64_t off) {
    uint8_t *to = dst, *buf = NULL;
    uint64_t done = 0, step = n;
#ifdef HAVE_UFFD_WP
    // (sync tracking, ever: the kernel's own write into a protected page fails, so read through a host buffer)
    static __thread uint8_t *bounce;
    enum { BOUNCE = 256 << 10 };
    if (g_ww_sync && (bounce || (bounce = malloc(BOUNCE)))) buf = bounce, step = BOUNCE;
#endif
    while (done < n) {
        uint64_t k = n - done < step ? n - done : step;
        ssize_t r = pread(fd, buf ? buf : to + done, (size_t)k, (off_t)(off + (int64_t)done));
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return done ? (int64_t)done : -1;
        if (r == 0) break;  // (end of the file)
        if (buf) memcpy(to + done, buf, (size_t)r);
        done += (uint64_t)r;
    }
    return (int64_t)done;
}

bool plat_committed(uint64_t addr, uint64_t *end) {
    if (!g_lo || addr < g_lo || addr >= g_hi) { *end = addr + PLAT_PAGE; return false; }
    uint64_t idx = (addr - g_lo) / COMMIT_CHUNK;
    if (atomic_load(&g_chunk[idx]) != CHUNK_READY) {
        *end = g_lo + (idx + 1) * COMMIT_CHUNK;
        return false;
    }
    uint64_t n = idx;
    while (n + 1 < MAX_CHUNKS && n - idx < 4096 && atomic_load(&g_chunk[n + 1]) == CHUNK_READY) n++;
    *end = g_lo + (n + 1) * COMMIT_CHUNK;
    return true;
}

int plat_protect(uint64_t addr, uint64_t size, int prot) {
    int p = prot == PLAT_PROT_NONE ? PROT_NONE : prot == PLAT_PROT_READ ? PROT_READ : PROT_READ | PROT_WRITE;
    if (addr >= g_lo && addr < g_hi) plat_commit(addr, size);
    return mprotect((void *)(uintptr_t)addr, size, p) == 0 ? 0 : -1;
}

// ---- time
uint64_t plat_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

void plat_sleep_until_ns(uint64_t t) {
    for (;;) {
        uint64_t now = plat_now_ns();
        if (now >= t) return;
        uint64_t left = t - now;
        if (left < 200000) { sched_yield(); continue; }  // (the last bit: spinning beats a syscall)
        // Asleep until 200 us before t (an absolute time on plat_now_ns's clock). (It was given the time left as if it
        // were absolute: long past, so it returned at once and every sleep was a busy loop of syscalls.)
        uint64_t wake = t - 200000;
        struct timespec due = {(time_t)(wake / 1000000000ull), (long)(wake % 1000000000ull)};
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &due, NULL);  // (EINTR: the loop re-reads the clock)
    }
}

// ---- process
void plat_init(void) {
    // send() on a dropped Local Play connection gives EPIPE here instead of killing the process: Windows reports
    // WSAEPIPE to the caller, which is what nn::socket expects.
    signal(SIGPIPE, SIG_IGN);
#ifdef __ANDROID__
    // Android starts apps with umask 077: folders made here (save, mods, cheats...) would be the app's alone, and
    // nothing could put files in them over USB or adb (group ext_data_rw: the files folder's)
    umask(007);
    android_first_start();  // (where the app's files are: asked at the first start, android.c)
    android_load_env();
#ifdef HAVE_UFFD_WP
    ww_start_late();
#endif
#endif
}

unsigned long plat_process_id(void) { return (unsigned long)getpid(); }
bool plat_wait_process(unsigned long pid) {
    struct timespec pause = {0, 10000000};
    for (int i = 0; i < 3000; ++i) {
        if (kill((pid_t)pid, 0) < 0) return errno == ESRCH;
        nanosleep(&pause, NULL);
    }
    return false;
}

bool plat_lock_file(const char *path) {
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return true;
    if (!flock(fd, LOCK_EX | LOCK_NB)) return true;  // (fd stays open: the lock goes with the process)
    int e = errno;
    close(fd);
    return e != EWOULDBLOCK;
}

bool plat_exe_path(char *buf, size_t size) {
    ssize_t n = readlink("/proc/self/exe", buf, size - 1);
    if (n <= 0 || (size_t)n >= size - 1) return false;
    buf[n] = 0;
    return true;
}

// Started on its own: run in the executable's folder (MHGU_HOME: in that folder instead); with nobody watching stderr (a launcher, a .desktop entry, `&`)
// the log goes to log.txt and plat_fatal_notice then points the player at it.
static bool g_own_log;

void plat_standalone(void) {
    char exe[PATH_MAX];
    const char *home = getenv("MHGU_HOME");
#ifdef __ANDROID__
    if (!home || !*home) home = android_home();
#endif
    if (home && *home) {
        mkdir(home, 0755);
        if (chdir(home) != 0) { /* the folder we are in will do */ }
    } else if (plat_exe_path(exe, sizeof exe)) {
        char *s = strrchr(exe, '/');
        if (s) { *s = 0; if (chdir(exe) != 0) { /* the folder we are in will do */ } }
    }
#ifdef __ANDROID__
    android_unpack_assets();  // (pipelines.list and bonus/system, which a PC release has beside the exe)
#endif
    if (!isatty(STDERR_FILENO)) {
        if (freopen("log.txt", "w", stderr)) { setvbuf(stderr, NULL, _IONBF, 0); g_own_log = true; }
    }
}

// $XDG_DATA_HOME/MHGURecomp, else ~/.local/share/MHGURecomp (docs/STATUS.md "Save data", runtime/platform.h).
static bool mkdir_p(const char *path) {
    char buf[PATH_MAX];
    snprintf(buf, sizeof buf, "%s", path);
    for (char *s = buf + 1; *s; s++) {
        if (*s != '/') continue;
        *s = 0;
        if (mkdir(buf, 0777) != 0 && errno != EEXIST) return false;
        *s = '/';
    }
    return mkdir(buf, 0777) == 0 || errno == EEXIST;
}

bool plat_user_dir(char *buf, size_t size) {
#ifdef __ANDROID__
    snprintf(buf, size, "%s", android_home());  // (one folder for everything: the app's own)
    return true;
#endif
    const char *base = getenv("XDG_DATA_HOME");
    char fallback[PATH_MAX];
    if (!base || !*base) {
        const char *home = getenv("HOME");
        if (!home || !*home) return false;
        snprintf(fallback, sizeof fallback, "%s/.local/share", home);
        base = fallback;
    }
    char dir[PATH_MAX];
    if (snprintf(dir, sizeof dir, "%s/MHGURecomp", base) >= (int)sizeof dir) return false;
    if (!mkdir_p(dir)) return false;
    struct stat st;
    if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    snprintf(buf, size, "%s", dir);
    return true;
}

bool plat_use_folder(const char *utf8, char *buf, size_t size) {
    if (!*utf8 || snprintf(buf, size, "%s", utf8) >= (int)size || !mkdir_p(buf)) return false;
    struct stat st;
    return stat(buf, &st) == 0 && S_ISDIR(st.st_mode);
}

const char *plat_utf8_path(const char *path, char *buf, size_t size) {
    snprintf(buf, size, "%s", path);
    return buf;
}

bool plat_plain_entry(const char *path, bool dir) {
    struct stat st;
    return lstat(path, &st) == 0 && (dir ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode));
}

static int count_files(const char *dir, int depth) {
    DIR *dd = depth > 32 ? NULL : opendir(dir);
    if (!dd) return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(dd))) {
        if (e->d_name[0] == '.') continue;
        char sub[PATH_MAX];
        if (snprintf(sub, sizeof sub, "%s/%s", dir, e->d_name) >= (int)sizeof sub) continue;
        int type = e->d_type;
        if (type == DT_UNKNOWN || type == DT_LNK) {  // (file systems without types; links: what they point at)
            struct stat st;
            type = stat(sub, &st) != 0 ? DT_UNKNOWN : S_ISDIR(st.st_mode) ? DT_DIR : S_ISREG(st.st_mode) ? DT_REG : DT_UNKNOWN;
        }
        if (type == DT_DIR) n += count_files(sub, depth + 1);
        else if (type == DT_REG) n++;
    }
    closedir(dd);
    return n;
}
int plat_count_files(const char *dir) { return count_files(dir, 0); }

void plat_error_box(const char *msg) {
    fprintf(stderr, "\n*** %s\n", msg);
#ifdef __ANDROID__
    android_error_box(msg);
    return;
#endif
    // Best effort, and only when there is a display server to ask. Children are reaped by SIG_IGN, so this can't
    // leave a zombie or hold the game up when neither helper is installed.
    bool x11 = getenv("DISPLAY") != NULL;
    if (!x11 && !getenv("WAYLAND_DISPLAY")) return;
    static bool reaps;
    if (!reaps) { signal(SIGCHLD, SIG_IGN); reaps = true; }
    extern char **environ;
    char *argv[8];
    pid_t pid;
    if (x11) {
        argv[0] = (char *)"zenity";
        argv[1] = (char *)"--error";
        argv[2] = (char *)"--title";
        argv[3] = (char *)"MHGU Recomp";
        argv[4] = (char *)"--text";
        argv[5] = (char *)msg;
        argv[6] = NULL;
    } else {
        argv[0] = (char *)"kdialog";
        argv[1] = (char *)"--title";
        argv[2] = (char *)"MHGU Recomp";
        argv[3] = (char *)"--error";
        argv[4] = (char *)msg;
        argv[5] = NULL;
    }
    posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ);  // (detached: nobody waits for the box to close)
}

// ---- X11: devices gone mid-request (#383)
// SDL asks X about an input device by its XInput2 id when an event of it comes in or the device list changes
// (XIQueryDevice: SDL_x11xinput2.c xinput2_get_device_info, SDL_x11pen.c X11_MaybeAddPenByDeviceID). A controller
// that X also has as an input device can be gone by then: XI_BadDevice, and Xlib's default error handler prints
// "X Error of failed request" and exits the process. SDL already copes with the request failing (no device info:
// the event is dropped), so that one error is let through; every other X error still goes to the handler before.
// libX11 is SDL's own copy (it opens it at run time): RTLD_NOLOAD, nothing is loaded that SDL didn't.
#ifndef __ANDROID__
typedef struct {  // (Xlib's XErrorEvent)
    int type;
    void *display;
    unsigned long resourceid, serial;
    unsigned char error_code, request_code, minor_code;
} XErrorEvent_;
typedef int (*XErrorHandler_)(void *display, XErrorEvent_ *e);
static XErrorHandler_ x11_prev_handler;
static int xi_opcode = -1, xi_first_error = -1;
#define XI_BADDEVICE 0  // (XInput's first error: X11/extensions/XI.h XI_BadDevice)

static int x11_error(void *display, XErrorEvent_ *e) {
    if (e->request_code == xi_opcode && e->error_code == xi_first_error + XI_BADDEVICE) {
        static int logged;
        if (logged++ < 8)
            fprintf(stderr, "[ui] X: an input device was gone when asked about (XInput request %u), ignored\n",
                    e->minor_code);
        return 0;
    }
    return x11_prev_handler ? x11_prev_handler(display, e) : 0;
}
#endif

void plat_x11_display(void *display) {
#ifndef __ANDROID__
    static bool done;
    if (!display || done) return;
    done = true;
    void *x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_NOLOAD);
    if (!x11) return;
    int (*query)(void *, const char *, int *, int *, int *) =
        (int (*)(void *, const char *, int *, int *, int *))dlsym(x11, "XQueryExtension");
    XErrorHandler_ (*set_handler)(XErrorHandler_) = (XErrorHandler_ (*)(XErrorHandler_))dlsym(x11, "XSetErrorHandler");
    int first_event;
    if (query && set_handler && query(display, "XInputExtension", &xi_opcode, &first_event, &xi_first_error))
        x11_prev_handler = set_handler(x11_error);
    dlclose(x11);  // (SDL's own reference keeps it loaded)
#else
    (void)display;
#endif
}

void plat_fatal_notice(void) {
#ifdef __ANDROID__
    android_mark_crash();
#endif
    if (g_own_log)
        plat_error_box("The game stopped because of an error. The details are in log.txt, next to mhgurecomp.");
}

// ---- diagnostics
const char *plat_symbol(uint64_t pc, uint64_t *offset) {
    static __thread char name[PATH_MAX], exe[PATH_MAX];
    Dl_info di;
    if (!dladdr((void *)(uintptr_t)pc, &di) || !di.dli_fname) return NULL;
    if (!exe[0] && !plat_exe_path(exe, sizeof exe)) snprintf(exe, sizeof exe, "-");
    if (!strcmp(di.dli_fname, exe)) return NULL;  // (the caller prints "mhgurecomp+<off>" for the executable itself)
    const char *slash = strrchr(di.dli_fname, '/');
    snprintf(name, sizeof name, "%s", slash ? slash + 1 : di.dli_fname);
    if (offset) *offset = pc - (uint64_t)(uintptr_t)di.dli_fbase;
    return name;
}

const char *rt_host_fn_name(uint64_t pc, uint64_t *offset);  // runtime/dispatch.c

void plat_print_backtrace(void) {
    void *bt[64];
    int n = backtrace(bt, 64);
    Dl_info self;
    uint64_t exe = dladdr((void *)(uintptr_t)&plat_print_backtrace, &self) ? (uint64_t)(uintptr_t)self.dli_fbase : 0;
    for (int i = 0; i < n; i++) {
        uint64_t pc = (uint64_t)(uintptr_t)bt[i], off = 0;
        const char *s = rt_host_fn_name(pc, &off);
        if (!s) s = plat_symbol(pc, &off);
        if (s) fprintf(stderr, "  #%-2d %016llx %s+%llx\n", i, (unsigned long long)pc, s, (unsigned long long)off);
        else fprintf(stderr, "  #%-2d %016llx mhgurecomp+%llx\n", i, (unsigned long long)pc,
                     (unsigned long long)(exe ? pc - exe : 0));
    }
}

static const char *sig_name(int sig) {
    switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGFPE: return "SIGFPE";
    case SIGILL: return "SIGILL";
    default: return "signal";
    }
}

static void fault_handler(int sig, siginfo_t *si, void *uc) {
    ucontext_t *ctx = (ucontext_t *)uc;
    uint64_t fa = si && si->si_addr ? (uint64_t)(uintptr_t)si->si_addr : 0;
    if ((sig == SIGSEGV || sig == SIGBUS) && lazy_commit(fa)) {  // (a guest page first touched: back it, resume)
        if (plat_touch_hook) plat_touch_hook(fa - g_lo, ctx_write(ctx));
        return;
    }
    uint64_t pc = ctx_pc(ctx), sp = ctx_sp(ctx), lr = 0, end = 0;
#ifdef __aarch64__
    lr = ctx->uc_mcontext.regs[30];  // (the link register; x86-64: the return address a call left on the stack)
    (void)sp, (void)end;
#else
    if (plat_committed(sp, &end) && end - sp >= 8) lr = *(const uint64_t *)(uintptr_t)sp;
#endif
#ifndef __ANDROID__
    // In the loader while it opens the game code: a page of the file it couldn't read (cut short after the check in
    // gamelib.c, or a read error from the drive: an SD card). The player is told that, not sent to a crash log.
    extern const char *volatile g_gamelib_loading;  // (runtime/gamelib.c)
    if (sig == SIGBUS && g_gamelib_loading) {
        const char *path = g_gamelib_loading, *name = strrchr(path, '/');
        name = name ? name + 1 : path;
        fprintf(stderr, "\n*** SIGBUS (code %d, addr %llx) while loading %s: the file couldn't be read\n",
                si ? si->si_code : 0, (unsigned long long)fa, path);
        char msg[600];
        snprintf(msg, sizeof msg, "The game's file %s couldn't be read from the disk (the file is damaged, or the "
                 "drive it is on has a read error), so the game can't start. Download the release again and unpack it "
                 "over the game folder; if this keeps happening, move the game folder to another drive.", name);
        plat_error_box(msg);
        fprintf(stderr, "[exit] code %d (%s)\n", EXIT_CANT_START, rt_exit_meaning(EXIT_CANT_START));
        _exit(EXIT_CANT_START);
    }
#endif
    char what[80];
    snprintf(what, sizeof what, "%s (code %d, addr %llx)", sig_name(sig), si ? si->si_code : 0,
             (unsigned long long)fa);
    rt_fault_report(what, fa, pc, lr);
    _exit(EXIT_CRASH_RECOMP);  // (rt_fault_report does not return)
}

void plat_crash_handler_install(void) {
    // A guard page under an exhausted stack faults with no room left to run a handler, so run it on its own stack.
    // Signal stacks are per thread: this covers the calling thread, guest threads keep theirs.
    static char altstack[256 * 1024] __attribute__((aligned(16)));  // (SIGSTKSZ is not a compile-time constant here)
    stack_t ss = {.ss_sp = altstack, .ss_size = sizeof altstack}, old;
    if (sigaltstack(NULL, &old) == 0 && !(old.ss_flags & SS_ONSTACK)) sigaltstack(&ss, NULL);
    struct sigaction sa = {0};
    sa.sa_sigaction = fault_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
}
