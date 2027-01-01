// Guest address -> recompiled function lookup, and the host (HLE) function registry.
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "engine_module.h"
#include "gamelib.h"
#include "hle.h"
#include "interp.h"
#include "kernel.h"
#include "mods.h"

typedef struct { const uint32_t *addrs; const GuestFn *fns; uint32_t count, lo, hi; } FnTable;
static FnTable tables[2];

// HLE functions live at fake addresses HLE_BASE + 16 * i
#define MAX_HLE 8192
typedef struct { const char *name; HostFn fn; } HleSlot;
static HleSlot hle_slots[MAX_HLE];
static int hle_count;
static pthread_mutex_t hle_lock = PTHREAD_MUTEX_INITIALIZER;

// Overrides of recompiled guest functions (by address)
#define MAX_OVERRIDE 1024
static struct { uint32_t addr; HostFn fn; const char *name; } overrides[MAX_OVERRIDE];
static int override_count;

// Host implementations registered by name (HLE_FUNC)
#if defined(__linux__)
extern const HleImplEntry __start_hle_impls[], __stop_hle_impls[];
#else
// PE/COFF: the linker sorts .hle$a < .hle$m (entries, hle.h) < .hle$z by the text after '$'.
__attribute__((section(".hle$a"), used)) static const HleImplEntry __start_hle_impls[1];
__attribute__((section(".hle$z"), used)) static const HleImplEntry __stop_hle_impls[1];
#endif

HostFn hle_lookup_impl(const char *name) {
    const char *skip = getenv("MHGU_HLE_SKIP");  // debugging: disable HLE for names containing this
    if (skip && *skip && strstr(name, skip)) return NULL;
    const HleImplEntry *start = __start_hle_impls, *stop = __stop_hle_impls;
    __asm__("" : "+r"(start), "+r"(stop));  // separate objects: keep the compiler from reasoning about them
    for (const HleImplEntry *p = start; p < stop; p++)
        if (p->name && !strcmp(p->name, name)) return p->fn;
    return NULL;
}

uint32_t hle_register(const char *name, HostFn fn) {
    pthread_mutex_lock(&hle_lock);
    for (int i = 0; i < hle_count; i++)
        if (!strcmp(hle_slots[i].name, name)) { pthread_mutex_unlock(&hle_lock); return HLE_BASE + 16u * i; }
    if (hle_count == MAX_HLE) FATAL("too many HLE stubs\n");
    hle_slots[hle_count].name = strdup(name);
    hle_slots[hle_count].fn = fn;
    uint32_t a = HLE_BASE + 16u * hle_count++;
    pthread_mutex_unlock(&hle_lock);
    return a;
}

void hle_override(uint32_t addr, HostFn fn, const char *name) {
    if (override_count == MAX_OVERRIDE) FATAL("too many overrides\n");
    overrides[override_count].addr = addr;
    overrides[override_count].fn = fn;
    overrides[override_count].name = name;
    override_count++;
}

static __thread uint32_t unimpl_pc;
static int unimpl_counts[MAX_HLE];
static void hle_unimplemented(Cpu *c) {
    int i = (int)((unimpl_pc - HLE_BASE) / 16);
    if (unimpl_counts[i]++ < 3)
        LOG("[hle] UNIMPLEMENTED %s (r0=%x r1=%x r2=%x lr=%x) -> returning 0\n", hle_slots[i].name, c->r[0], c->r[1],
            c->r[2], c->r[14]);
    c->r[0] = 0;
    c->r[1] = 0;
}

uint32_t guest_sym(const char *name) {
    static struct { const char *name; uint32_t addr; } cache[64];
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m);
    for (int i = 0; i < 64 && cache[i].name; i++)
        if (cache[i].name == name) { uint32_t a = cache[i].addr; pthread_mutex_unlock(&m); return a; }
    pthread_mutex_unlock(&m);
    uint32_t a = loader_find_symbol(name);
    if (!a) FATAL("guest symbol %s not found\n", name);
    pthread_mutex_lock(&m);
    for (int i = 0; i < 64; i++) if (!cache[i].name) { cache[i].name = name; cache[i].addr = a; break; }
    pthread_mutex_unlock(&m);
    return a;
}

static uint32_t hle_next = HLE_HEAP;
uint32_t hle_alloc(uint32_t size) {
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m);
    uint32_t a = hle_next;
    hle_next += (size + 63) & ~63u;
    if (hle_next > HLE_HEAP + HLE_HEAP_SIZE) FATAL("HLE heap exhausted\n");
    pthread_mutex_unlock(&m);
    plat_commit(GUEST_BASE + a, size);
    memset(G2H(a), 0, size);
    return a;
}

void dispatch_init(void) {
    const GameLibTables *g = gamelib_tables();
    uint32_t nm = *g->main_count, ns = *g->sdk_count;
    tables[0] = (FnTable){g->main_addrs, g->main_fns, nm, g->main_addrs[0], g->main_addrs[nm - 1]};
    tables[1] = (FnTable){g->sdk_addrs, g->sdk_fns, ns, g->sdk_addrs[0], g->sdk_addrs[ns - 1]};
}

GuestFn dispatch_lookup(uint32_t addr) {
    for (int t = 0; t < 2; t++) {
        FnTable *ft = &tables[t];
        if (addr < ft->lo || addr > ft->hi) continue;
        uint32_t lo = 0, hi = ft->count;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            if (ft->addrs[mid] < addr) lo = mid + 1;
            else hi = mid;
        }
        if (lo < ft->count && ft->addrs[lo] == addr) return ft->fns[lo];
    }
    return NULL;
}

uint32_t dispatch_function_at(uint32_t addr, uint32_t *next) {
    FnTable *ft = &tables[addr >= SDK_BASE];
    *next = 0;
    if (!ft->count || addr < ft->lo) return 0;
    uint32_t lo = 0, hi = ft->count;  // the first entry above addr
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (ft->addrs[mid] <= addr) lo = mid + 1;
        else hi = mid;
    }
    if (lo < ft->count) *next = ft->addrs[lo];
    return ft->addrs[lo - 1];
}

// ---- functions run in the interpreter (rt.h)
// The entry gets a hook to a stub `ldr pc, [pc, #-4]; .word entry` in interpreted memory, so a call runs the stub
// and goes on at the entry in the interpreter (its code is an interpreted range); a hook already there stays (its
// original, fnhook_call_original, is then interpreted). Each one takes a slot of the hook table too (MAX_HOOKS, shared
// with the port's own hooks and plugins') and a code range (interp.c MAX_RANGES): both are kept larger than this.
// Definitive Edition 5.0.0 alone runs 491 functions here.
#define MAX_INTERP_FNS 1024
static uint32_t interp_fns[MAX_INTERP_FNS], interp_stubs;
static volatile int n_interp_fns;
static pthread_mutex_t interp_fn_lock = PTHREAD_MUTEX_INITIALIZER;

// The tables below are looked up by address on hot paths (a hooked function's every call), through open-addressed
// indexes of 4096 slots: this hash of the address, then the next slots until an empty one.
#define ADDR_INDEX 4096
static unsigned addr_hash(uint32_t addr) { return ((addr >> 2) * 2654435761u) >> 20; }
_Static_assert(ADDR_INDEX == 1 << 12, "addr_hash keeps 12 bits");

// interp_fns by address (fnhook_call_original asks on every call of a hooked function's original). An entry taken back
// (dispatch_interpret: no hook slot after all) leaves its slot, which then names an index past n_interp_fns or another
// function's address: a lookup passes over it.
static uint16_t interp_fn_index[ADDR_INDEX];  // interp_fns index + 1 (0: empty)
// (at most half full, so a probe always meets an empty slot: the taken-back slots are a few at most, as one is left
// only when the hook table filled up in the meantime, and after that only functions with a hook already get added)
_Static_assert(ADDR_INDEX >= 2 * MAX_INTERP_FNS, "interp_fn_index at most half full");
static bool interpreted(uint32_t addr) {
    int n = __atomic_load_n(&n_interp_fns, __ATOMIC_ACQUIRE);
    for (unsigned h = addr_hash(addr);; h = (h + 1) & (ADDR_INDEX - 1)) {
        int i = __atomic_load_n(&interp_fn_index[h], __ATOMIC_ACQUIRE);
        if (!i) return false;
        if (i <= n && interp_fns[i - 1] == addr) return true;
    }
}

int dispatch_interpret(uint32_t entry, uint32_t end) {
    pthread_mutex_lock(&interp_fn_lock);
    int ok = interpreted(entry) ? 0 : -1;
    // (a full table fails here, before anything changes: with no room for the stub's hook, calls would still run the
    // recompiled function while the caller counted it as interpreted, and its patch silently had no effect)
    bool room = n_interp_fns < MAX_INTERP_FNS && fnhook_room(entry, false);
    if (ok < 0 && !room) {
        static bool told;
        if (!told) LOG("[interp] no room for more interpreted functions (%d of %d, or the hook table is full)\n",
                       n_interp_fns, MAX_INTERP_FNS);
        told = true;
    }
    if (ok < 0 && room && dispatch_lookup(entry)) {
        if (!interp_stubs) {
            interp_stubs = hle_alloc(MAX_INTERP_FNS * 8);
            interp_add_range(interp_stubs, interp_stubs + MAX_INTERP_FNS * 8);
        }
        uint32_t stub = interp_stubs + n_interp_fns * 8;
        ST32(stub, 0xE51FF004u);
        ST32(stub + 4, entry);
        interp_add_range(entry, end);
        interp_fns[n_interp_fns] = entry;
        unsigned h = addr_hash(entry);
        while (interp_fn_index[h]) h = (h + 1) & (ADDR_INDEX - 1);
        __atomic_store_n(&interp_fn_index[h], (uint16_t)(n_interp_fns + 1), __ATOMIC_RELEASE);
        __atomic_store_n(&n_interp_fns, n_interp_fns + 1, __ATOMIC_RELEASE);
        ok = 1;
        if (!fnhook_get(entry) && !fnhook_set(entry, stub)) {  // (the last hook slot taken since fnhook_room: not it)
            __atomic_store_n(&n_interp_fns, n_interp_fns - 1, __ATOMIC_RELEASE);
            ok = -1;
        }
    }
    pthread_mutex_unlock(&interp_fn_lock);
    return ok;
}

uint32_t dispatch_interp_stub(uint32_t entry) {
    uint32_t stub = 0;
    pthread_mutex_lock(&interp_fn_lock);
    for (int i = 0; i < n_interp_fns && !stub; i++)
        if (interp_fns[i] == entry) stub = interp_stubs + (uint32_t)i * 8;
    pthread_mutex_unlock(&interp_fn_lock);
    return stub;
}

// ---- the original first words of hooked entries (rt.h)
#define MAX_KEPT 2048
static struct { uint32_t addr, w[2]; } kept[MAX_KEPT];
static volatile int nkept;
static pthread_mutex_t kept_lock = PTHREAD_MUTEX_INITIALIZER;

void fnhook_keep_entry(uint32_t addr, uint32_t w0, uint32_t w1) {
    pthread_mutex_lock(&kept_lock);
    int n = nkept;
    bool have = false;
    for (int i = 0; i < n; i++) have |= kept[i].addr == addr;  // (hooked again: the first words stay the original)
    if (!have && n < MAX_KEPT) {
        kept[n].addr = addr, kept[n].w[0] = w0, kept[n].w[1] = w1;
        __atomic_store_n(&nkept, n + 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&kept_lock);
    interp_code_changed();
}

bool fnhook_entry_word(uint32_t pc, uint32_t *w) {
    int n = __atomic_load_n(&nkept, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++)
        if (pc - kept[i].addr < 8) {
            *w = kept[i].w[(pc - kept[i].addr) / 4];
            return true;
        }
    return false;
}

// ---- function hooks (rt.h)
uint8_t g_fnhook[HLE_BASE >> 5];
#define MAX_HOOKS 2048  // (the port's own ~150, plugins' and every interpreted function's stub: MAX_INTERP_FNS)
static struct { uint32_t addr, detour, outer; } hooks[MAX_HOOKS];  // outer: a host layer that runs before any other hook (fnhook_set_outer)
static struct { uint32_t at, addr; bool original; } tramps[MAX_HOOKS];
static int nhooks, ntramps;
static pthread_mutex_t hook_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread uint32_t t_hook_bypass;  // the next entry of this function runs it (the hook's original)

// hooks[] by address: every call of a hooked function looks its entry up (fnhook_enter: twice), and a scan of the table
// cost that call the port's own ~150 hooks without mods, ~750 with a code mod's interpreted functions. At most half
// full (MAX_HOOKS); entries are only ever added, so readers need no lock.
static uint16_t hook_index[ADDR_INDEX];  // hooks[] index + 1 (0: empty)
_Static_assert(ADDR_INDEX >= 2 * MAX_HOOKS, "hook_index at most half full");
static int hook_find(uint32_t addr) {  // (-1: none)
    for (unsigned h = addr_hash(addr);; h = (h + 1) & (ADDR_INDEX - 1)) {
        int i = __atomic_load_n(&hook_index[h], __ATOMIC_ACQUIRE);
        if (!i) return -1;
        if (hooks[i - 1].addr == addr) return i - 1;
    }
}
// (hook_lock held) addr's entry, a new one if it has none; -1: the table is full
static int hook_slot(uint32_t addr) {
    int i = hook_find(addr);
    if (i >= 0 || nhooks == MAX_HOOKS) return i;
    i = nhooks;
    hooks[i].addr = addr;
    __atomic_store_n(&nhooks, nhooks + 1, __ATOMIC_RELEASE);
    unsigned h = addr_hash(addr);
    while (hook_index[h]) h = (h + 1) & (ADDR_INDEX - 1);
    __atomic_store_n(&hook_index[h], (uint16_t)(i + 1), __ATOMIC_RELEASE);
    return i;
}

bool fnhook_set(uint32_t addr, uint32_t detour) {
    if (addr >= HLE_BASE || !dispatch_lookup(addr)) {
        LOG("[hook] %08x is not the start of a recompiled function: not hooked\n", addr);
        return false;
    }
    pthread_mutex_lock(&hook_lock);
    int i = hook_slot(addr);
    if (i < 0) {
        pthread_mutex_unlock(&hook_lock);
        LOG("[hook] too many function hooks (%d): %08x is not hooked\n", MAX_HOOKS, addr);
        return false;
    }
    __atomic_store_n(&hooks[i].detour, detour, __ATOMIC_RELEASE);
    uint8_t bit = (uint8_t)(1u << ((addr >> 2) & 7));
    if (detour || hooks[i].outer) __atomic_fetch_or(&g_fnhook[addr >> 5], bit, __ATOMIC_RELEASE);
    else __atomic_fetch_and(&g_fnhook[addr >> 5], (uint8_t)~bit, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&hook_lock);
    interp_code_changed();  // (code_word reads the bit)
    return true;
}

// A host layer in front of every other hook at addr, whenever those are made (before or after it): the call reaches it
// first, and its fnhook_call_next goes on to the hooks of mods and plugins (the nearest first), then the function. fnhook_get
// and the plugins' trampolines see only those hooks, so a mod's hook and its original work as if the layer were not there.
bool fnhook_set_outer(uint32_t addr, uint32_t detour) {
    if (addr >= HLE_BASE || !dispatch_lookup(addr)) {
        LOG("[hook] %08x is not the start of a recompiled function: not hooked\n", addr);
        return false;
    }
    pthread_mutex_lock(&hook_lock);
    int i = hook_slot(addr);
    if (i < 0) {
        pthread_mutex_unlock(&hook_lock);
        LOG("[hook] too many function hooks (%d): %08x is not hooked\n", MAX_HOOKS, addr);
        return false;
    }
    __atomic_store_n(&hooks[i].outer, detour, __ATOMIC_RELEASE);
    uint8_t bit = (uint8_t)(1u << ((addr >> 2) & 7));
    if (detour || hooks[i].detour) __atomic_fetch_or(&g_fnhook[addr >> 5], bit, __ATOMIC_RELEASE);
    else __atomic_fetch_and(&g_fnhook[addr >> 5], (uint8_t)~bit, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&hook_lock);
    interp_code_changed();
    return true;
}

uint32_t fnhook_get(uint32_t addr) {
    int i = hook_find(addr);
    return i < 0 ? 0 : __atomic_load_n(&hooks[i].detour, __ATOMIC_ACQUIRE);
}

static uint32_t fnhook_outer(uint32_t addr) {
    int i = hook_find(addr);
    return i < 0 ? 0 : __atomic_load_n(&hooks[i].outer, __ATOMIC_ACQUIRE);
}

// Interpreted code calling or jumping to addr, a hooked entry inside interpreted code (interp.c): the call must go
// through rt_dispatch (the function's FN_ENTER) for its hook to run, unless the hook is only its interpreted function's
// own stub (dispatch_interpret), which would just come back to the code the run is about to go on with. at: the code
// that branched. A stub's own jump to its function never does: a stub is the function unhooked. A hook set over it
// later keeps it as its original (Forge's hook_install: prev), and that original going through the hook again
// recursed until the stack ran out (0.21.3: a plugin's hook inside a function, which makes it interpreted, and
// another's at its entry; skin_loader, Definitive Edition).
bool fnhook_diverts(uint32_t addr, uint32_t at) {
    uint32_t stubs = __atomic_load_n(&interp_stubs, __ATOMIC_ACQUIRE);
    if (stubs && at - stubs < MAX_INTERP_FNS * 8) return false;
    uint32_t d = fnhook_outer(addr);
    if (!d) d = fnhook_get(addr);
    return d && !(stubs && d - stubs < MAX_INTERP_FNS * 8);
}

int fnhook_enter(Cpu *c, uint32_t addr) {
    if (t_hook_bypass == addr) {
        t_hook_bypass = 0;
        return 0;
    }
    uint32_t detour = fnhook_outer(addr);
    if (!detour) detour = fnhook_get(addr);
    if (!detour) return 0;
    c->pc = detour;  // (in the function's place: the detour returns to the function's caller)
    rt_dispatch(c);
    return 1;
}

// From an outer layer: on to the hook behind it (a mod's), or the function itself when there is none
void fnhook_call_next(Cpu *c, uint32_t addr) {
    uint32_t next = fnhook_get(addr);
    if (!next) {
        fnhook_call_original(c, addr);
        return;
    }
    c->pc = next;
    rt_dispatch(c);
}

void fnhook_call_original(Cpu *c, uint32_t addr) {
    if (interpreted(addr)) {  // (its code was changed: dispatch_interpret)
        c->pc = addr;
        interp_run(c);
        return;
    }
    GuestFn f = dispatch_lookup(addr);
    if (!f) FATAL("hook original: no function at %x\n", addr);
    t_hook_bypass = addr;
    f(c);
    t_hook_bypass = 0;
}

bool fnhook_add_trampoline(uint32_t at, uint32_t addr, bool original) {
    pthread_mutex_lock(&hook_lock);
    if (ntramps == MAX_HOOKS) {
        pthread_mutex_unlock(&hook_lock);
        return false;
    }
    tramps[ntramps].at = at;
    tramps[ntramps].addr = addr;
    tramps[ntramps].original = original;
    __atomic_store_n(&ntramps, ntramps + 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&hook_lock);
    return true;
}

// Room for a hook at addr (and a trampoline for it): the tables are fixed, a hook that does not fit fails cleanly.
bool fnhook_room(uint32_t addr, bool tramp) {
    bool ok = true;
    pthread_mutex_lock(&hook_lock);
    if (hook_find(addr) < 0 && nhooks == MAX_HOOKS) ok = false;
    if (tramp && ntramps == MAX_HOOKS) ok = false;
    pthread_mutex_unlock(&hook_lock);
    pthread_mutex_lock(&kept_lock);
    bool have = false;
    for (int k = 0; k < nkept; k++) have |= kept[k].addr == addr;
    if (!have && nkept == MAX_KEPT) ok = false;
    pthread_mutex_unlock(&kept_lock);
    return ok;
}

static void trampoline(Cpu *c) {
    int n = __atomic_load_n(&ntramps, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++) {
        if (tramps[i].at != c->pc) continue;
        if (tramps[i].original) {
            fnhook_call_original(c, tramps[i].addr);
            return;
        }
        c->pc = tramps[i].addr;
        __attribute__((musttail)) return rt_dispatch(c);
    }
    FATAL("no function at %x (lr=%x): not a hook trampoline\n", c->pc, c->r[14]);
}

static void interp_entry(Cpu *c) { interp_run(c); }

// Small direct-mapped cache in front of the binary search
#define DCACHE 4096
static __thread struct { uint32_t addr; GuestFn fn; } dcache[DCACHE];

static GuestFn dispatch_slow(Cpu *c) {
    uint32_t pc = c->pc;
    if (pc >= HLE_BASE && pc < HLE_BASE + HLE_SIZE) {
        rt_unwind_point();
        int i = (int)((pc - HLE_BASE) / 16);
        if (i < hle_count) {
            if (hle_slots[i].fn) return hle_slots[i].fn;
            unimpl_pc = pc;
            return hle_unimplemented;
        }
    }
    for (int i = 0; i < override_count; i++)
        if (overrides[i].addr == pc) return overrides[i].fn;
    // (a jump to where no code is: the code that jumped there, by the return address it left, is blamed; one in the
    // game's own code or nowhere known: the port's, a function the recompilation missed)
    if (pc & 1) {
        int who = rt_blame_guest(c->r[14], EXIT_CRASH_RECOMP);
        rt_blame(who == EXIT_CRASH_GAME ? EXIT_CRASH_RECOMP : who);
        FATAL("jump to Thumb code at %x (lr=%x)\n", pc, c->r[14]);
    }
    GuestFn f = dispatch_lookup(pc);
    if (!f && interp_owns(pc)) f = interp_entry;
    if (!f && pc >= FORGE_TRAMP && pc < FORGE_STUBS) f = trampoline;
    if (!f) {
        uint32_t off;
        const char *s = loader_symbol_at(c->r[14], &off);
        char note[400];
        bool mod = mods_jump_note(pc, note, sizeof note);
        int who = rt_blame_guest(c->r[14], EXIT_CRASH_RECOMP);
        rt_blame(mod ? EXIT_CRASH_SUBSDK : who == EXIT_CRASH_GAME ? EXIT_CRASH_RECOMP : who);
        FATAL("no function at %x (lr=%x %s+%x)%s%s\n", pc, c->r[14], s ? s : "?", off, mod ? "\n  " : "", mod ? note : "");
    }
    unsigned h = (pc >> 2) & (DCACHE - 1);
    dcache[h].addr = pc;
    dcache[h].fn = f;
    return f;
}

// Always tail-calls, so chains of indirect jumps don't grow the host stack.
void rt_dispatch(Cpu *c) {
    unsigned h = (c->pc >> 2) & (DCACHE - 1);
    // (an empty slot holds address 0: a jump to guest address 0 must not "hit" it)
    GuestFn f = dcache[h].addr == c->pc && dcache[h].fn ? dcache[h].fn : dispatch_slow(c);
    __attribute__((musttail)) return f(c);
}

void guest_call(Cpu *c, uint32_t addr) {
    uint32_t lr = c->r[14];
    c->r[14] = 0;
    c->pc = addr;
    rt_dispatch(c);
    c->r[14] = lr;
}

// Host pc -> recompiled guest function containing it ("f_<addr>"), for crash reports.
static int cmp_host(const void *a, const void *b) {
    uint64_t x = ((const uint64_t *)a)[0], y = ((const uint64_t *)b)[0];
    return x < y ? -1 : x > y;
}
static uint32_t host_fn_lookup(uint64_t pc, uint64_t *offset) {
    static uint64_t (*byhost)[2];
    static uint64_t n;
    if (!tables[0].count) return 0;
    if (!byhost) {
        uint64_t total = tables[0].count + tables[1].count, k = 0;
        uint64_t (*v)[2] = malloc(total * sizeof *v);
        if (!v) return 0;
        for (int t = 0; t < 2; t++)
            for (uint32_t i = 0; i < tables[t].count; i++) {
                v[k][0] = (uint64_t)(uintptr_t)tables[t].fns[i];
                v[k++][1] = tables[t].addrs[i];
            }
        qsort(v, k, sizeof *v, cmp_host);
        n = k;
        byhost = v;
    }
    uint64_t lo = 0, hi = n;
    while (lo < hi) {
        uint64_t mid = (lo + hi) / 2;
        if (byhost[mid][0] <= pc) lo = mid + 1;
        else hi = mid;
    }
    if (!lo || pc - byhost[lo - 1][0] > 0x100000) return 0;
    if (offset) *offset = pc - byhost[lo - 1][0];
    return (uint32_t)byhost[lo - 1][1];
}
uint32_t rt_host_fn_addr(uint64_t pc) { return host_fn_lookup(pc, NULL); }  // (0: none)
const char *rt_host_fn_name(uint64_t pc, uint64_t *offset) {
    static __thread char name[32];
    uint32_t a = host_fn_lookup(pc, offset);
    if (!a) return NULL;
    snprintf(name, sizeof name, "f_%x", a);
    return name;
}

void rt_fatal_trace(void) {
    LOG("host backtrace (guest functions are f_<addr>):\n");
    plat_print_backtrace();
    Cpu *c = kernel_current_cpu();
    if (c) {
        uint32_t off = 0;
        const char *s = loader_symbol_at(c->r[14], &off);
        LOG("guest: sp=%08x lr=%08x (%s+%x) pc=%08x\n", c->r[13], c->r[14], s ? s : "?", off, c->pc);
        for (int i = 0; i < 16; i += 4)
            LOG("  r%-2d %08x  r%-2d %08x  r%-2d %08x  r%-2d %08x\n", i, c->r[i], i + 1, c->r[i + 1], i + 2,
                    c->r[i + 2], i + 3, c->r[i + 3]);
    }
    // The exit code says whose code it was (exitcode.h); _exit, as abort() did: no exit handlers after a crash
    int code = rt_blamed() ? rt_blamed() : EXIT_CRASH_RECOMP;
    LOG("[exit] code %d (%s)\n", code, rt_exit_meaning(code));
    fflush(stderr);
    plat_fatal_notice();
    _exit(code);
}

// A recompiled function returned through a pc / lr that is not the one it was called with (RET_CHECK, cpu.h): what it
// popped was overwritten on the stack, or its sp was off. It still returns to its caller, as before; the line names
// the function at the earliest point the damage shows (the crash comes later, elsewhere). Once per return site, at
// most RET_LINES lines.
#define RET_LINES 24
void rt_bad_return(Cpu *c, uint32_t at, uint32_t to, uint32_t want, uint32_t sp0) {
    static uint32_t seen[RET_LINES];
    static int nseen;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    bool dup = false;
    for (int i = 0; i < nseen; i++) dup |= seen[i] == at;
    bool log = !dup && nseen < RET_LINES;
    if (log) seen[nseen++] = at;
    bool last = log && nseen == RET_LINES;
    pthread_mutex_unlock(&lock);
    if (!log) return;
    uint32_t next, fn = dispatch_function_at(at, &next);
    char callers[160];
    kernel_stack_callers(c->r[13], callers, sizeof callers);
    int32_t off = (int32_t)(c->r[13] - sp0);
    char spnote[64] = "";
    if (off) snprintf(spnote, sizeof spnote, ", sp %s0x%x off the caller's", off < 0 ? "-" : "+", off < 0 ? -off : off);
    LOG("[stack] f_%x returns at %x to %08x, called with lr %08x%s: %s (sp %08x; r4-r11 %x %x %x %x %x %x %x %x; "
        "callers%s)%s\n", fn, at, to, want, spnote,
        off ? "a callee left the stack pointer moved (its frame never popped)" : "its saved registers on the stack were overwritten",
        c->r[13], c->r[4], c->r[5], c->r[6], c->r[7], c->r[8], c->r[9], c->r[10], c->r[11], callers[0] ? callers : " ?",
        last ? " (no more of these lines)" : "");
}

void rt_udf(Cpu *c, uint32_t pc) {
    (void)c;
    rt_blame(rt_blame_guest(pc, EXIT_CRASH_RECOMP));
    FATAL("undefined instruction / trap at %x\n", pc);
}

void rt_thumb(Cpu *c, uint32_t pc) {
    (void)c;
    rt_blame(rt_blame_guest(pc, EXIT_CRASH_RECOMP));
    FATAL("BLX to Thumb code at %x\n", pc);
}

void rt_bkpt(Cpu *c, uint32_t imm, uint32_t pc) {
    (void)c;
    rt_blame(rt_blame_guest(pc, EXIT_CRASH_RECOMP));
    FATAL("bkpt #%u at %x\n", imm, pc);
}

void rt_fault_report(const char *what, uint64_t fa, uint64_t pc, uint64_t lr) {
    uint64_t po = 0, lo = 0;
    char pbuf[300];  // (both lookups return the same thread-local buffer: the pc's name is kept before the lr's)
    const char *ps = rt_host_fn_name(pc, &po);
    if (!ps) ps = plat_symbol(pc, &po);
    if (ps) ps = strcpy(pbuf, ps[0] && strlen(ps) < sizeof pbuf ? ps : "?");
    const char *ls = rt_host_fn_name(lr, &lo);
    if (!ls) ls = plat_symbol(lr, &lo);
    LOG("\n*** %s accessing %#llx", what, (unsigned long long)fa);
    if (fa >= GUEST_BASE && fa < GUEST_BASE + GUEST_SPACE) LOG(" (guest %08llx)", (unsigned long long)(fa - GUEST_BASE));
    LOG("\n    host pc %llx (%s+%llx)\n    host lr %llx (%s)\n", (unsigned long long)pc, ps ? ps : "?",
            (unsigned long long)po, (unsigned long long)lr, ls ? ls : "?");
    engine_modules_report();
    rt_blame(rt_blame_host(pc));
    rt_fatal_trace();
}

void crash_handler_install(void) { plat_crash_handler_install(); }

// ---- function-entry profiler (MHGU_FNPROF=1): counts calls per guest function, prints the top ones every 5 s.
// MHGU_FNTRACE=lo-hi[:n] (hex) instead logs calls of functions in [lo, hi) (the first n, default 2000) with the
// caller and the calling thread.
volatile int g_fnprof;
static uint32_t trace_lo, trace_hi;
static int trace_left = -1;
static bool new_mode;  // (fnnew, below)
void fnprof_init(void) {
    const char *t = getenv("MHGU_FNTRACE");
    if (t) {
        trace_left = 2000;
        if (sscanf(t, "%x-%x:%d", &trace_lo, &trace_hi, &trace_left) >= 2) g_fnprof = 1;
    }
    if (getenv("MHGU_FNPROF")) g_fnprof = 1, trace_left = -1;
}
// The control file's "fntrace <lo> <hi> [n] [r0 lo] [r0 hi]": start tracing calls of [lo, hi) in a running game (n = 0:
// stop); with an r0 range, only calls whose first argument is in it (the methods of one object).
static uint32_t trace_r0_lo, trace_r0_hi;
void fntrace_set(uint32_t lo, uint32_t hi, int n, uint32_t r0_lo, uint32_t r0_hi) {
    trace_lo = lo, trace_hi = hi, trace_left = n, new_mode = false;
    trace_r0_lo = r0_lo, trace_r0_hi = r0_hi;
    g_fnprof = n > 0;
}
// "fnnew <lo> <hi> [learn ms]": functions in [lo, hi) called during the first learn ms (default 3000) are only noted;
// after that, the first call of every other function there is logged once. Finds what an event (a menu choice, a
// scene change) runs for the first time without the per-frame noise of fntrace. "fnnew 0 0" stops.
static uint64_t new_learn_until;
static uint32_t new_seen[1 << 16];
void fnnew_set(uint32_t lo, uint32_t hi, int learn_ms) {
    memset(new_seen, 0, sizeof new_seen);
    trace_lo = lo, trace_hi = hi, trace_left = 0, new_mode = hi > lo;
    new_learn_until = plat_now_ns() + (uint64_t)(learn_ms > 0 ? learn_ms : 3000) * 1000000;
    g_fnprof = new_mode;
}
static void fnnew_hit(uint32_t addr, uint32_t lr, uint32_t r0) {
    if (addr < trace_lo || addr >= trace_hi) return;
    enum { N = 1 << 16 };
    uint32_t h = (addr >> 2) * 2654435761u >> 16;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t k = (h + i) & (N - 1);
        if (new_seen[k] == addr) return;
        if (!new_seen[k]) {
            new_seen[k] = addr;  // (threads may race here; a function logged twice is harmless)
            if (plat_now_ns() >= new_learn_until)
                LOG("[fnnew] t%x %08x from %08x r0=%08x\n", kernel_current_thread_handle(), addr, lr, r0);
            return;
        }
    }
}
void fnprof_hit(uint32_t addr, uint32_t lr, uint32_t r0) {
    if (new_mode) { fnnew_hit(addr, lr, r0); return; }
    if (trace_left >= 0) {
        if (addr >= trace_lo && addr < trace_hi && trace_left > 0 &&
            (trace_r0_hi <= trace_r0_lo || (r0 >= trace_r0_lo && r0 < trace_r0_hi))) {
            trace_left--;
            LOG("[fntrace] t%x %08x from %08x r0=%08x\n", kernel_current_thread_handle(), addr, lr, r0);
        }
        return;
    }
    enum { N = 1 << 16 };
    static uint32_t keys[N];
    static uint64_t counts[N];
    static uint64_t last;
    uint32_t h = (addr >> 2) * 2654435761u >> 16;
    for (uint32_t i = 0; i < 64; i++) {
        uint32_t k = (h + i) & (N - 1);
        if (keys[k] == addr) { counts[k]++; break; }
        if (!keys[k]) { keys[k] = addr; counts[k] = 1; break; }
    }
    uint64_t now = plat_now_ns();
    if (now - last > 5000000000ull) {
        last = now;
        for (int j = 0; j < 20; j++) {
            uint64_t best = 0;
            int bi = -1;
            for (int k = 0; k < N; k++) if (counts[k] > best) { best = counts[k]; bi = k; }
            if (bi < 0) break;
            uint32_t off;
            const char *s = loader_symbol_at(keys[bi], &off);
            LOG("[fnprof] %08x %10llu %s\n", keys[bi], (unsigned long long)best, s ? s : "");
            counts[bi] = 0;
        }
    }
}
