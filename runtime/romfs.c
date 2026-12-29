// Virtual RomFS image (romfs.h). Layout as a real image: a 0x50-byte header, file data from 0x200 (each file
// 16-byte aligned), then the directory hash table, directory entries, file hash table and file entries. The game's
// RomFS code walks the tables itself, finding entries by hash, so their order only has to be consistent.
#include "romfs.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "arcmerge.h"
#include "rt.h"

#define EMPTY 0xFFFFFFFFu
#define DATA_START 0x200u

typedef struct Dir Dir;
typedef struct {
    char *name, *path;  // path: the host file
    char *orig;         // the game's own file, once a mod has replaced it
    uint64_t size, data_off;
    int64_t mtime, change;  // (the scan's: with the size and path, what arc_partial_cached remembers a check by)
    bool added;         // (a file in the image) a mod's own, which the game hasn't
    uint32_t off;
    Dir *parent;
    char *rpath;        // path inside the RomFS
    int8_t partial;     // (a mod's archive) arc_partial against the file it replaces, found ahead: 1 yes, 2 no, 0 not
                        // yet; 3 from nativeNX/partial/ (merged over the file, never in its place)
    bool counted;       // (a mod's file) in the loading indicator's count already
    bool ahead;         // (a mod's archive) merge_ahead has done its merge: `merged`, of msize bytes, or NULL (it failed)
    bool taken;         // (a file in the image) merge_ahead has given it to one of the mod's archives
    char *merged;
    uint64_t msize;
    uint64_t mods;      // the mods it is from: bits, by overlay
} File;
struct Dir {
    char *name;
    Dir *parent;
    Dir **dirs;
    File **files;
    int ndirs, nfiles, cdirs, cfiles;
    uint32_t off;
    bool gone;  // (scan) it couldn't be listed: left out once the scan is over
};

static int by_name_dir(const void *a, const void *b) { return strcmp((*(Dir *const *)a)->name, (*(Dir *const *)b)->name); }
static int by_name_file(const void *a, const void *b) { return strcmp((*(File *const *)a)->name, (*(File *const *)b)->name); }

static void add_dir(Dir *d, Dir *c) {
    if (d->ndirs == d->cdirs) d->dirs = realloc(d->dirs, sizeof *d->dirs * (d->cdirs = d->cdirs ? d->cdirs * 2 : 8));
    d->dirs[d->ndirs++] = c;
    c->parent = d;
}
static void add_file(Dir *d, File *f) {
    if (d->nfiles == d->cfiles) d->files = realloc(d->files, sizeof *d->files * (d->cfiles = d->cfiles ? d->cfiles * 2 : 16));
    d->files[d->nfiles++] = f;
    f->parent = d;
}

// The mods' progress for the loading indicator (romfs_mods_progress): their files found while the folders are read,
// then those applied of all of them. A big mod's first start can take a while (each archive it replaces is compared
// with the game's, files nothing has read since they were unpacked), with the window showing nothing else.
enum { MODS_IDLE, MODS_READING, MODS_APPLYING };
static atomic_int g_mods_phase, g_mods_done, g_mods_total;
static int g_arcs_compared, g_arcs_merged;  // (this mod's, for the log)
static void count_file(File *f) {
    if (!f->counted) f->counted = true, atomic_fetch_add(&g_mods_done, 1);
}

bool romfs_mods_progress(int *done, int *total) {
    int phase = atomic_load(&g_mods_phase);
    if (phase == MODS_IDLE) return false;
    if (done) *done = atomic_load(&g_mods_done);
    if (total) *total = phase == MODS_APPLYING ? atomic_load(&g_mods_total) : 0;
    return true;
}

// ---- the folder tree, read by several threads at once. One folder walked at a time used to list it and stat each
// file by its whole path: on Android's shared storage each of those is a round trip to the system's FUSE daemon,
// which answers several at once, and on a Windows start whose files nothing had touched yet each stat opened its
// file (7.4 s for the game's 35,531 here). A job is one folder: its worker lists it (plat_list_dir: the sizes and
// times from the listing on Windows, fstatat on the folder elsewhere) and adds its files and folders (each a new job)
// to that folder's own lists, so no two threads touch one Dir. A folder that can't be listed is left out at the end,
// as one walk at a time left it out, and so is one deeper than 32. sort_tree orders the entries by name afterwards.
//   MHGU_SCAN_THREADS=<n>  (tests) how many threads list the folders, 1 to 32 (default 8; 1: one folder at a time)
#define SCAN_THREADS 8
static int scan_threads(void) {
    static int n;
    if (!n) {
        const char *e = getenv("MHGU_SCAN_THREADS");
        n = !e ? SCAN_THREADS : atoi(e) <= 1 ? 1 : atoi(e) > 32 ? 32 : atoi(e);
    }
    return n;
}
typedef struct ScanJob { Dir *dir; char *path; int depth; struct ScanJob *next; } ScanJob;
typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    ScanJob *head;
    int busy;  // (folders being listed: they may still add jobs)
} ScanQueue;
typedef struct { ScanQueue *q; ScanJob *j; } ScanAt;

static void scan_push(ScanQueue *q, Dir *dir, char *path, int depth) {
    ScanJob *j = malloc(sizeof *j);
    j->dir = dir, j->path = path, j->depth = depth;
    pthread_mutex_lock(&q->lock);
    j->next = q->head, q->head = j;
    pthread_cond_signal(&q->cond);
    pthread_mutex_unlock(&q->lock);
}

static char *join(const char *dir, const char *name) {
    size_t n = strlen(dir) + strlen(name) + 2;
    char *p = malloc(n);
    snprintf(p, n, "%s/%s", dir, name);
    return p;
}

static void scan_entry(const char *name, int kind, uint64_t size, int64_t mtime, int64_t change, void *arg) {
    ScanAt *at = arg;
    if (name[0] == '.') return;
    if (kind == PLAT_ENT_DIR) {
        if (at->j->depth + 1 > 32) return;
        Dir *c = calloc(1, sizeof *c);
        c->name = strdup(name);
        add_dir(at->j->dir, c);
        scan_push(at->q, c, join(at->j->path, name), at->j->depth + 1);
    } else if (kind == PLAT_ENT_FILE) {
        File *f = calloc(1, sizeof *f);
        f->name = strdup(name), f->path = join(at->j->path, name), f->size = size, f->mtime = mtime;
        f->change = change;
        add_file(at->j->dir, f);
        if (atomic_load(&g_mods_phase) == MODS_READING) atomic_fetch_add(&g_mods_done, 1);
    }
}

static void *scan_worker(void *arg) {
    ScanQueue *q = arg;
    for (;;) {
        pthread_mutex_lock(&q->lock);
        while (!q->head && q->busy) pthread_cond_wait(&q->cond, &q->lock);
        ScanJob *j = q->head;
        if (!j) {  // (nothing queued and nobody listing: the tree is whole)
            pthread_cond_broadcast(&q->cond);
            pthread_mutex_unlock(&q->lock);
            return NULL;
        }
        q->head = j->next;
        q->busy++;
        pthread_mutex_unlock(&q->lock);
        ScanAt at = {q, j};
        if (!plat_list_dir(j->path, scan_entry, &at)) j->dir->gone = true;
        free(j->path), free(j);
        pthread_mutex_lock(&q->lock);
        if (!--q->busy && !q->head) pthread_cond_broadcast(&q->cond);
        pthread_mutex_unlock(&q->lock);
    }
}

static void free_tree(Dir *d) {
    if (!d) return;
    for (int i = 0; i < d->nfiles; i++) free(d->files[i]->name), free(d->files[i]->path), free(d->files[i]->orig), free(d->files[i]->rpath), free(d->files[i]->merged), free(d->files[i]);
    for (int i = 0; i < d->ndirs; i++) free_tree(d->dirs[i]);
    free(d->name), free(d->dirs), free(d->files), free(d);
}

static void prune_gone(Dir *d) {  // (the folders that couldn't be listed: out, as if never found)
    int k = 0;
    for (int i = 0; i < d->ndirs; i++) {
        if (d->dirs[i]->gone) free_tree(d->dirs[i]);
        else prune_gone(d->dirs[i]), d->dirs[k++] = d->dirs[i];
    }
    d->ndirs = k;
}

static Dir *scan(const char *path) {
    Dir *root = calloc(1, sizeof *root);
    root->name = strdup("");
    ScanQueue q = {.head = NULL, .busy = 0};
    pthread_mutex_init(&q.lock, NULL);
    pthread_cond_init(&q.cond, NULL);
    scan_push(&q, root, strdup(path), 0);
    pthread_t th[31];
    int nt = 0;
    for (; nt < scan_threads() - 1 && pthread_create(&th[nt], NULL, scan_worker, &q) == 0; nt++) {}
    scan_worker(&q);  // (this thread too, and alone when no thread could start)
    for (int i = 0; i < nt; i++) pthread_join(th[i], NULL);
    pthread_cond_destroy(&q.cond);
    pthread_mutex_destroy(&q.lock);
    if (root->gone) {
        free_tree(root);
        return NULL;
    }
    prune_gone(root);
    return root;
}

// ---- main.c's count of the game's files (romfs_prescan): that scan's tree is the one romfs_open takes, so the game's
// folder is listed once at a start, not twice (the count listed every folder, then romfs_open listed them all again
// and stat'ed each file: on Android, where each listing is a FUSE round trip.
static struct { char *dir; Dir *root; double ms; } g_pre;

static int count_tree(const Dir *d) {
    int n = d->nfiles;
    for (int i = 0; i < d->ndirs; i++) n += count_tree(d->dirs[i]);
    return n;
}

int romfs_prescan(const char *romfs_dir) {
    free_tree(g_pre.root), free(g_pre.dir);
    g_pre.root = NULL, g_pre.dir = NULL;
    uint64_t t = plat_now_ns();
    Dir *root = scan(romfs_dir);
    if (!root) return 0;
    g_pre.ms = (plat_now_ns() - t) / 1e6;
    g_pre.root = root, g_pre.dir = strdup(romfs_dir);
    return count_tree(root);
}

static bool is_arc(const char *name) {
    size_t nl = strlen(name);
    return nl > 4 && !strcasecmp(name + nl - 4, ".arc");
}

// Each archive a mod replaces is checked against the game's first (arc_partial: both entry tables). On a first start
// that's ~4 ms a file, nearly all of it the virus scanner looking at a file nothing opened before (Windows Defender,
// which remembers it after), against 0.05 ms once it has: 70 s for the HD mod's 7665 archives, one at a time. The
// checks don't depend on each other, so they're all made ahead on a few threads (the scanner takes them in parallel:
// ~10x with 16, worse again with 64), and merge() reads the answers.
// The answers are also remembered between starts (arc_partial_cached, arcmerge.c): on Android every open and read of
// shared storage is a round trip to another process (FUSE), and an HD mod's 7644 checks took 13.4 s at every start on
// an AYN Thor. A start with the same mods now opens none of those archives.
typedef struct { File *orig, *f; } Check;

static ArcFile arc_file(const File *f, bool mod) {  // (the game's own files: without their change stamp, arcmerge.h)
    return (ArcFile){f->path, f->size, f->mtime, mod ? f->change : 0};
}
typedef struct { Check *c; int n, cap; atomic_int next; } Checks;

static void find_checks(Dir *dst, Dir *src, Checks *cs) {  // (merge()'s matching: the archives it will ask about)
    for (int i = 0; i < src->nfiles; i++) {
        File *f = src->files[i];
        if (!is_arc(f->name)) continue;
        for (int k = 0; k < dst->nfiles; k++) {
            File *d = dst->files[k];
            if (strcasecmp(d->name, f->name)) continue;
            if (!d->orig) {
                if (cs->n == cs->cap) cs->c = realloc(cs->c, sizeof *cs->c * (cs->cap = cs->cap ? cs->cap * 2 : 256));
                cs->c[cs->n++] = (Check){d, f};
            }
            break;
        }
    }
    for (int i = 0; i < src->ndirs; i++)
        for (int k = 0; k < dst->ndirs; k++)  // (a folder the game hasn't: nothing in it to compare)
            if (!strcasecmp(dst->dirs[k]->name, src->dirs[i]->name)) { find_checks(dst->dirs[k], src->dirs[i], cs); break; }
}

static void *check_thread(void *arg) {
    Checks *cs = arg;
    for (int i; (i = atomic_fetch_add(&cs->next, 1)) < cs->n;) {
        const File *o = cs->c[i].orig, *m = cs->c[i].f;
        ArcFile ao = arc_file(o, o->added), am = arc_file(m, true);
        cs->c[i].f->partial = arc_partial_cached(&ao, &am) ? 1 : 2;
        if (cs->c[i].f->partial == 2) count_file(cs->c[i].f);  // (one to merge counts once it is merged)
    }
    return NULL;
}

static void check_ahead(Dir *dst, Dir *src) {
    Checks cs = {0};
    find_checks(dst, src, &cs);
    pthread_t th[16];
    int nt = 0;
    if (cs.n >= 32)  // (a few: not worth the threads)
        for (; nt < 16 && pthread_create(&th[nt], NULL, check_thread, &cs) == 0; nt++) {}
    check_thread(&cs);  // (this thread too, and alone when no thread could start)
    for (int i = 0; i < nt; i++) pthread_join(th[i], NULL);
    free(cs.c);
}

// The merge of a mod's archive f over d, the file it meets in the image: the one an earlier start made, else made now.
static bool merge_arc(const File *d, const File *f, char *merged, size_t n, uint64_t *size) {
    // (merged on an earlier start: its cache file, found with one stat - not arc_merge's five)
    ArcFile ao = arc_file(d, d->added), am = arc_file(f, true);
    if (!d->orig && arc_merge_cached(&ao, d->change, &am, merged, n, size)) return true;
    struct stat st;
    if (!arc_merge(d->orig ? d->orig : d->path, !d->added, d->path, f->path, merged, n) || stat(merged, &st)) return false;
    *size = (uint64_t)st.st_size;
    return true;
}

// One mod's merges are each over another file, so they are made ahead on a few threads as well, and merge() takes what
// they made. One at a time, an HD mod's 7600 took over four minutes on a phone (~20 to 35 a second, nearly all of it
// waiting for the storage) at the first start with the mod, and again after an update that gave merges new names. (Mods
// still go one after another: a later one merges over what the earlier ones made.) A merge holds its archives in memory
// (the game's largest is 44 MB): no new one starts beside others while those under way hold MERGE_BYTES.
#define MERGE_THREADS 8
#define MERGE_BYTES (256ull << 20)
typedef struct {
    Check *c;
    int n, next, busy;
    uint64_t bytes;
    pthread_mutex_t lock;
    pthread_cond_t cond;
} Merges;

static void find_merges(Dir *dst, Dir *src, Merges *ms, int *cap) {
    for (int i = 0; i < src->nfiles; i++) {
        File *f = src->files[i];
        if (!is_arc(f->name)) continue;
        for (int k = 0; k < dst->nfiles; k++) {
            File *d = dst->files[k];
            if (strcasecmp(d->name, f->name)) continue;
            // (taken: the mod has two spellings of one name, and the second goes over the first's merge: merge() does it)
            if (!d->taken && (d->orig || f->partial == 1 || f->partial == 3)) {
                if (ms->n == *cap) ms->c = realloc(ms->c, sizeof *ms->c * (*cap = *cap ? *cap * 2 : 256));
                ms->c[ms->n++] = (Check){d, f};
                d->taken = true;
            }
            break;
        }
    }
    for (int i = 0; i < src->ndirs; i++)
        for (int k = 0; k < dst->ndirs; k++)
            if (!strcasecmp(dst->dirs[k]->name, src->dirs[i]->name)) { find_merges(dst->dirs[k], src->dirs[i], ms, cap); break; }
}

static void *merge_thread(void *arg) {
    Merges *ms = arg;
    pthread_mutex_lock(&ms->lock);
    while (ms->next < ms->n) {
        const File *d = ms->c[ms->next].orig;
        File *f = ms->c[ms->next].f;
        uint64_t need = 2 * (d->size + f->size);  // (the archives, and the merged one)
        if (ms->busy && ms->bytes + need > MERGE_BYTES) { pthread_cond_wait(&ms->cond, &ms->lock); continue; }
        ms->next++, ms->busy++, ms->bytes += need;
        pthread_mutex_unlock(&ms->lock);
        char merged[1200];
        if (merge_arc(d, f, merged, sizeof merged, &f->msize)) f->merged = strdup(merged);
        f->ahead = true;
        count_file(f);
        pthread_mutex_lock(&ms->lock);
        ms->busy--, ms->bytes -= need;
        pthread_cond_broadcast(&ms->cond);
    }
    pthread_mutex_unlock(&ms->lock);
    return NULL;
}

static void merge_ahead(Dir *dst, Dir *src) {
    Merges ms = {.lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER};
    int cap = 0, nt = 0;
    find_merges(dst, src, &ms, &cap);
    pthread_t th[MERGE_THREADS - 1];
    for (; nt < MERGE_THREADS - 1 && nt < ms.n - 1 && pthread_create(&th[nt], NULL, merge_thread, &ms) == 0; nt++) {}
    merge_thread(&ms);  // (this thread too, and alone when no thread could start)
    for (int i = 0; i < nt; i++) pthread_join(th[i], NULL);
    for (int i = 0; i < ms.n; i++) ms.c[i].orig->taken = false;
    free(ms.c);
}

// overlay `src` onto `dst`: its files replace or join dst's, its folders merge. Names match in any case (a mod's
// nativenx/ is the game's nativeNX/: Windows doesn't tell them apart either); the game's own spelling stays.
static uint64_t g_mod_bit;  // (the overlay being applied)
static int merge(Dir *dst, Dir *src) {
    int changed = 0;
    for (int i = 0; i < src->nfiles; i++) {
        File *f = src->files[i];
        int k = 0;
        while (k < dst->nfiles && strcasecmp(dst->files[k]->name, f->name)) k++;
        if (k < dst->nfiles) {
            File *d = dst->files[k];
            char merged[1200];
            // (two mods' archives: both's changes. One with only some of the game's entries: those over the rest)
            bool arc = is_arc(f->name);
            if (arc && !d->orig) g_arcs_compared++;
            uint64_t msize = f->msize;
            bool part = f->partial == 1 || f->partial == 3;
            if (arc && !d->orig && !f->partial) part = arc_partial(d->path, f->path);
            bool made = f->ahead ? f->merged != NULL
                                 : arc && (d->orig || part) && merge_arc(d, f, merged, sizeof merged, &msize);
            count_file(f);
            if (made) {
                g_arcs_merged++;
                if (!d->orig) d->orig = strdup(d->path);
                free(d->path);
                d->path = strdup(f->ahead ? f->merged : merged);
                d->size = msize;
                d->mods |= g_mod_bit;
                changed++;
                continue;
            }
            // (a damaged archive, one of another version, or cache/ couldn't be written: the game's left as it was. An
            // archive with only some of its files must never stand in for it: a hunter whose body.arc held an HD mod's
            // textures alone had no body model, so no skeleton either, and couldn't move until the next start)
            if (part) {
                static int told;
                if (told++ < 20)
                    LOG("[mods] %s holds only some of the game's files and could not be merged over %s: left out%s\n",
                        f->path, d->path, told == 20 ? " (more like it: not logged)" : "");
                continue;
            }
            if (!d->orig) d->orig = strdup(d->path);
            free(d->path);
            d->path = strdup(f->path);
            d->size = f->size;
            d->mods = g_mod_bit;
        } else {
            File *n = calloc(1, sizeof *n);
            n->name = strdup(f->name), n->path = strdup(f->path), n->size = f->size, n->mtime = f->mtime;
            n->change = f->change, n->added = true;
            n->mods = g_mod_bit;
            add_file(dst, n);
            count_file(f);
        }
        changed++;
    }
    for (int i = 0; i < src->ndirs; i++) {
        Dir *s = src->dirs[i];
        int k = 0;
        while (k < dst->ndirs && strcasecmp(dst->dirs[k]->name, s->name)) k++;
        if (k == dst->ndirs) {
            Dir *n = calloc(1, sizeof *n);
            n->name = strdup(s->name);
            add_dir(dst, n);
        }
        changed += merge(dst->dirs[k], s);
    }
    return changed;
}

// ---- nativeNX/partial/<folder>/<path under nativeNX>: archives a mod ships beside the game's, never in their place,
// merged over nativeNX/<path> after the mod's other files. The layout the emulators' "Partial Archives" Forge plugin
// reads (C:\MHGURecompile\partial-forge): an emulator's LayeredFS puts a mod's file in the game's place, where the
// game's own copy can't be read any more, so a partial archive at the game's path only works here. One package then
// works on both. The folders apply in alphabetical order (case ignored), as the plugin applies them; files that aren't
// archives, and archives the game hasn't, are left out (the plugin can't use them either).
//   MHGU_FORGE_PARTIAL=1  (tests) nativeNX/partial/ is left as plain files, and forge.c starts the plugin
static bool partial_folders(void) {
    const char *e = getenv("MHGU_FORGE_PARTIAL");
    return !(e && *e == '1');
}

static Dir *find_dir(const Dir *d, const char *name) {
    for (int i = 0; d && i < d->ndirs; i++)
        if (!strcasecmp(d->dirs[i]->name, name)) return d->dirs[i];
    return NULL;
}

static int by_name_dir_nocase(const void *a, const void *b) {
    return strcasecmp((*(Dir *const *)a)->name, (*(Dir *const *)b)->name);
}

// The archives of src with a file of the same name in dst kept (partial = 3), the rest dropped (counted); folders
// left empty go too. 1: something kept
static bool keep_partial(Dir *dst, Dir *src, int *dropped) {
    int k = 0;
    for (int i = 0; i < src->nfiles; i++) {
        File *f = src->files[i];
        bool base = false;
        for (int j = 0; dst && is_arc(f->name) && j < dst->nfiles && !base; j++) base = !strcasecmp(dst->files[j]->name, f->name);
        if (!base) count_file(f);  // (the others once they are merged)
        if (base) {
            f->partial = 3;
            src->files[k++] = f;
        } else {
            if (*dropped < 3) LOG("[mods] %s: left out (only archives the game has merge from nativeNX/partial/)\n", f->path);
            (*dropped)++;
            free(f->name), free(f->path), free(f);
        }
    }
    src->nfiles = k;
    int kd = 0;
    for (int i = 0; i < src->ndirs; i++) {
        if (keep_partial(find_dir(dst, src->dirs[i]->name), src->dirs[i], dropped)) src->dirs[kd++] = src->dirs[i];
        else free_tree(src->dirs[i]);
    }
    src->ndirs = kd;
    return src->nfiles || src->ndirs;
}

// The mod's nativeNX/partial/ taken out of its tree (to apply after the rest of it), or NULL
static Dir *take_partial(Dir *mod) {
    Dir *nx = find_dir(mod, "nativeNX"), *p = find_dir(nx, "partial");
    if (!p) return NULL;
    int k = 0;
    for (int i = 0; i < nx->ndirs; i++)
        if (nx->dirs[i] != p) nx->dirs[k++] = nx->dirs[i];
    nx->ndirs = k;
    return p;
}

static void apply_partial(Dir *root, Dir *p, const char *mod) {
    Dir *nx = find_dir(root, "nativeNX");
    for (int i = 0; i < p->nfiles; i++) {
        count_file(p->files[i]);
        LOG("[mods] %s: left out (nativeNX/partial/ holds folders, one per mod: nativeNX/partial/<mod>/<path under "
            "nativeNX>)\n", p->files[i]->path);
    }
    if (p->ndirs) qsort(p->dirs, p->ndirs, sizeof *p->dirs, by_name_dir_nocase);
    for (int i = 0; i < p->ndirs; i++) {
        int dropped = 0;
        uint64_t t = plat_now_ns();
        int n = 0;
        if (keep_partial(nx, p->dirs[i], &dropped)) merge_ahead(nx, p->dirs[i]), n = merge(nx, p->dirs[i]);
        LOG("[romfs] mod %s: nativeNX/partial/%s: %d archive(s) merged over the game's in %.1f s%s\n", mod,
            p->dirs[i]->name, n, (plat_now_ns() - t) / 1e9, dropped ? "; some files left out" : "");
        if (dropped > 3) LOG("[mods] (%d files left out of nativeNX/partial/%s in all)\n", dropped, p->dirs[i]->name);
    }
    free_tree(p);
}

static void sort_tree(Dir *d) {
    if (d->ndirs) qsort(d->dirs, d->ndirs, sizeof *d->dirs, by_name_dir);
    if (d->nfiles) qsort(d->files, d->nfiles, sizeof *d->files, by_name_file);
    for (int i = 0; i < d->ndirs; i++) sort_tree(d->dirs[i]);
}

typedef struct { Dir **dirs; File **files; int nd, nf, cd, cf; } Lists;
static void flatten(Dir *d, Lists *l) {
    for (int i = 0; i < d->nfiles; i++) {
        if (l->nf == l->cf) l->files = realloc(l->files, sizeof *l->files * (l->cf = l->cf ? l->cf * 2 : 256));
        l->files[l->nf++] = d->files[i];
    }
    for (int i = 0; i < d->ndirs; i++) {
        if (l->nd == l->cd) l->dirs = realloc(l->dirs, sizeof *l->dirs * (l->cd = l->cd ? l->cd * 2 : 64));
        l->dirs[l->nd++] = d->dirs[i];
    }
    for (int i = 0; i < d->ndirs; i++) flatten(d->dirs[i], l);
}

static uint32_t name_hash(uint32_t parent, const char *name) {
    uint32_t h = parent ^ 123456789u;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) h = ((h >> 5) | (h << 27)) ^ *p;
    return h;
}
static uint32_t bucket_count(uint32_t n) {
    if (n < 3) return 3;
    if (n < 19) return n | 1;
    uint32_t c = n;
    while (c % 2 == 0 || c % 3 == 0 || c % 5 == 0 || c % 7 == 0 || c % 11 == 0 || c % 13 == 0 || c % 17 == 0) c++;
    return c;
}
static uint32_t align4(uint32_t x) { return (x + 3) & ~3u; }
static uint64_t align16(uint64_t x) { return (x + 15) & ~15ull; }
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

// ------------------------------------------------------------------ the image
static uint8_t g_hdr[DATA_START];
static uint8_t *g_tables;          // dir hash, dir meta, file hash, file meta (contiguous)
static uint64_t g_tables_off, g_tables_size, g_size;
static File **g_files;             // by data offset
static int g_nfiles;

static char *rel_path(File *f) {
    char *parts[40];
    int n = 0;
    for (Dir *d = f->parent; d && d->parent && n < 40; d = d->parent) parts[n++] = d->name;
    size_t len = strlen(f->name) + 1;
    for (int i = 0; i < n; i++) len += strlen(parts[i]) + 1;
    char *s = malloc(len);
    s[0] = 0;
    for (int i = n - 1; i >= 0; i--) { strcat(s, parts[i]); strcat(s, "/"); }
    strcat(s, f->name);
    return s;
}

static Dir *layered_tree(const char *base_dir, const char *const *overlays, int noverlays, bool prune, uint64_t *mods_ns) {
    Dir *root;
    if (g_pre.root && !strcmp(g_pre.dir, base_dir)) {  // (main.c's count listed it already: that tree)
        root = g_pre.root, g_pre.root = NULL;
        LOG("[romfs] the game's files read in %.2f s (%d threads, at the start's check)\n", g_pre.ms / 1e3, scan_threads());
    } else {
        uint64_t ts = plat_now_ns();
        root = scan(base_dir);
        if (!root) { LOG("[romfs] cannot read %s\n", base_dir); return false; }
        LOG("[romfs] the game's files read in %.2f s (%d threads)\n", (plat_now_ns() - ts) / 1e9, scan_threads());
    }
    free(g_pre.dir), g_pre.dir = NULL;
    // The game looks its files up by their exact names, and some dump tools (yuzu's) spell the top folder NativeNX:
    // the image calls it nativeNX whatever its spelling on disk (issue #147; main.c's game_files_problem catches
    // wrong capitals further in)
    for (int i = 0; i < root->ndirs; i++)
        if (!strcasecmp(root->dirs[i]->name, "nativeNX") && strcmp(root->dirs[i]->name, "nativeNX")) {
            LOG("[romfs] the game files' %s folder is used as nativeNX\n", root->dirs[i]->name);
            free(root->dirs[i]->name);
            root->dirs[i]->name = strdup("nativeNX");
        }
    // The mods' folders all read first (the indicator's total), then layered in order
    uint64_t t0 = plat_now_ns();
    if (noverlays > 64) noverlays = 64;
    Dir *ov[64];
    int found[64];
    uint64_t read_ns[64];
    if (noverlays) atomic_store(&g_mods_done, 0), atomic_store(&g_mods_phase, MODS_READING);
    for (int i = 0; i < noverlays; i++) {
        LOG("[romfs] mod %s: reading its files\n", overlays[i]);
        int before = atomic_load(&g_mods_done);
        uint64_t t = plat_now_ns();
        ov[i] = scan(overlays[i]);
        found[i] = atomic_load(&g_mods_done) - before, read_ns[i] = plat_now_ns() - t;
    }
    if (noverlays) {
        atomic_store(&g_mods_total, atomic_load(&g_mods_done));
        atomic_store(&g_mods_done, 0);
        atomic_store(&g_mods_phase, MODS_APPLYING);
    }
    if (noverlays) { if (prune) arc_merge_begin(); arc_check_load(); }  // (the checks earlier starts made: arc_partial_cached)
    for (int i = 0; i < noverlays; i++) {
        if (!ov[i]) continue;
        LOG("[romfs] mod %s: %d files found in %.1f s, applying them\n", overlays[i], found[i], read_ns[i] / 1e9);
        g_arcs_compared = g_arcs_merged = 0;
        uint64_t t = plat_now_ns();
        Dir *part = partial_folders() ? take_partial(ov[i]) : NULL;  // (applied after the mod's other files)
        check_ahead(root, ov[i]);  // (after the mods before it: those it layers over)
        merge_ahead(root, ov[i]);
        g_mod_bit = 1ull << i;
        int n = merge(root, ov[i]);
        LOG("[romfs] mod %s: %d files in %.1f s (%d archive(s) checked against the game's, %d merged)\n", overlays[i],
            n, (plat_now_ns() - t) / 1e9, g_arcs_compared, g_arcs_merged);
        if (part) apply_partial(root, part, overlays[i]);
        free_tree(ov[i]);
    }
    if (noverlays) { arc_check_save(); if (prune) arc_merge_end(); }
    atomic_store(&g_mods_phase, MODS_IDLE);
    *mods_ns = plat_now_ns() - t0;
    sort_tree(root);
    return root;
}

bool romfs_open(const char *base_dir, const char *const *overlays, int noverlays) {
    uint64_t mods_ns;
    Dir *root = layered_tree(base_dir, overlays, noverlays, true, &mods_ns);
    if (!root) return false;
    Lists l = {0};
    l.dirs = malloc(sizeof *l.dirs * (l.cd = 64));
    l.dirs[l.nd++] = root;
    flatten(root, &l);

    uint32_t dsize = 0, fsize = 0;
    for (int i = 0; i < l.nd; i++) l.dirs[i]->off = dsize, dsize += 0x18 + align4((uint32_t)strlen(l.dirs[i]->name));
    for (int i = 0; i < l.nf; i++) l.files[i]->off = fsize, fsize += 0x20 + align4((uint32_t)strlen(l.files[i]->name));
    uint64_t data = 0;
    for (int i = 0; i < l.nf; i++) {
        data = align16(data);
        l.files[i]->data_off = data;
        l.files[i]->rpath = rel_path(l.files[i]);
        data += l.files[i]->size;
    }
    uint32_t nbd = bucket_count((uint32_t)l.nd), nbf = bucket_count((uint32_t)l.nf);
    uint64_t dhash_off = (DATA_START + data + 3) & ~3ull;
    uint64_t dmeta_off = dhash_off + 4ull * nbd, fhash_off = dmeta_off + dsize, fmeta_off = fhash_off + 4ull * nbf;
    g_tables_off = dhash_off;
    g_tables_size = fmeta_off + fsize - dhash_off;
    g_tables = calloc(1, g_tables_size);
    uint32_t *dbuckets = (uint32_t *)g_tables, *fbuckets = (uint32_t *)(g_tables + (fhash_off - dhash_off));
    uint8_t *dtab = g_tables + (dmeta_off - dhash_off), *ftab = g_tables + (fmeta_off - dhash_off);
    for (uint32_t i = 0; i < nbd; i++) dbuckets[i] = EMPTY;
    for (uint32_t i = 0; i < nbf; i++) fbuckets[i] = EMPTY;
    for (int i = 0; i < l.nd; i++) {
        Dir *d = l.dirs[i];
        uint8_t *e = dtab + d->off;
        uint32_t parent = d->parent ? d->parent->off : 0, nl = (uint32_t)strlen(d->name), sib = EMPTY;
        if (d->parent)
            for (int k = 0; k + 1 < d->parent->ndirs; k++)
                if (d->parent->dirs[k] == d) sib = d->parent->dirs[k + 1]->off;
        uint32_t h = name_hash(parent, d->name) % nbd;
        put32(e, parent);
        put32(e + 4, sib);
        put32(e + 8, d->ndirs ? d->dirs[0]->off : EMPTY);
        put32(e + 12, d->nfiles ? d->files[0]->off : EMPTY);
        put32(e + 16, dbuckets[h]);
        put32(e + 20, nl);
        memcpy(e + 0x18, d->name, nl);
        dbuckets[h] = d->off;
    }
    for (int i = 0; i < l.nf; i++) {
        File *f = l.files[i];
        uint8_t *e = ftab + f->off;
        uint32_t nl = (uint32_t)strlen(f->name), sib = EMPTY;
        for (int k = 0; k + 1 < f->parent->nfiles; k++)
            if (f->parent->files[k] == f) sib = f->parent->files[k + 1]->off;
        uint32_t h = name_hash(f->parent->off, f->name) % nbf;
        put32(e, f->parent->off);
        put32(e + 4, sib);
        put64(e + 8, f->data_off);
        put64(e + 16, f->size);
        put32(e + 24, fbuckets[h]);
        put32(e + 28, nl);
        memcpy(e + 0x20, f->name, nl);
        fbuckets[h] = f->off;
    }
    uint64_t hv[10] = {0x50, dhash_off, 4ull * nbd, dmeta_off, dsize, fhash_off, 4ull * nbf, fmeta_off, fsize, DATA_START};
    memcpy(g_hdr, hv, sizeof hv);
    g_size = fmeta_off + fsize;
    g_files = l.files;  // (flatten order is data order)
    g_nfiles = l.nf;
    free(l.dirs);
    LOG("[romfs] %d files, %d folders, image %.1f GB", l.nf, l.nd, g_size / 1e9);
    if (noverlays) LOG(" (the mods took %.1f s)", mods_ns / 1e9);
    LOG("\n");
    return true;
}

uint64_t romfs_size(void) { return g_size; }

// ---- host file descriptors (a small cache: the image has tens of thousands of files)
#define FDC 64
static struct { File *f; int fd, users; uint64_t used; } fdc[FDC];  // users: reads under way (never closed under one)
static uint64_t fdc_clock;
static pthread_mutex_t fdc_lock = PTHREAD_MUTEX_INITIALIZER;

// Bytes read, or -1 (errno says why). fresh: not through a descriptor kept from before (it just failed).
static int64_t read_file(File *f, uint8_t *dst, uint64_t off, uint64_t n, bool fresh) {
    pthread_mutex_lock(&fdc_lock);
    int slot = -1, oldest = -1;
    for (int i = 0; i < FDC; i++) {
        if (fdc[i].f == f) { slot = i; break; }
        if (!fdc[i].users && (oldest < 0 || fdc[i].used < fdc[oldest].used)) oldest = i;
    }
    if (slot >= 0 && fresh && !fdc[slot].users) {
        close(fdc[slot].fd);
        fdc[slot].f = NULL, fdc[slot].used = 0;
        oldest = slot, slot = -1;
    }
    if (slot < 0) {
        int fd = open(f->path, O_RDONLY | O_BINARY);
        if (fd < 0 || oldest < 0) {  // (not opened: tried again at the next read. Every slot in use: just for this one)
            int e = errno;
            pthread_mutex_unlock(&fdc_lock);
            if (fd < 0) { errno = e; return -1; }
            int64_t r = plat_pread_guest(fd, dst, n, (int64_t)off);
            e = errno;
            close(fd);
            errno = e;
            return r;
        }
        slot = oldest;
        if (fdc[slot].f) close(fdc[slot].fd);
        fdc[slot].f = f, fdc[slot].fd = fd;
    }
    fdc[slot].used = ++fdc_clock;
    fdc[slot].users++;
    int fd = fdc[slot].fd;
    pthread_mutex_unlock(&fdc_lock);  // (pread doesn't move the file position: safe while others use it)
    int64_t r = plat_pread_guest(fd, dst, n, (int64_t)off);  // (dst: guest memory)
    int e = errno;
    pthread_mutex_lock(&fdc_lock);
    fdc[slot].users--;
    pthread_mutex_unlock(&fdc_lock);
    errno = e;
    return r;
}

// read_file, tried a few times over: what can't be read reads as zeros, and the game takes a file that doesn't load as
// one that isn't there (a hunter without a body), so a passing failure must not get that far, and none goes unsaid.
static int64_t read_file_sure(File *f, uint8_t *dst, uint64_t off, uint64_t n) {
    int64_t r = -1;
    int e = 0;
    for (int i = 0; i < 4; i++) {
        if (i) plat_sleep_until_ns(plat_now_ns() + (20000000ull << i));  // (40, 80, 160 ms)
        errno = 0;
        r = read_file(f, dst, off, n, i > 0);
        if (r == (int64_t)n) {
            if (i) LOG("[romfs] %s: read at the %s try (%s)\n", f->path, i == 1 ? "2nd" : i == 2 ? "3rd" : "4th",
                       e ? strerror(e) : "short read");
            return r;
        }
        e = errno;
        if (r >= 0 && !e && i) break;  // (the file really ends there)
    }
    static atomic_int told;
    if (atomic_fetch_add(&told, 1) < 100)
        LOG("[romfs] %s: %lld of %llu bytes read at %llu (%s): the rest reads as zeros\n", f->path, (long long)(r < 0 ? 0 : r),
            (unsigned long long)n, (unsigned long long)off, e ? strerror(e) : "shorter than when the game started");
    return r;
}

static int file_at(uint64_t rel) {  // index of the file whose padded data range holds rel, or -1
    int lo = 0, hi = g_nfiles - 1, best = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (g_files[mid]->data_off <= rel) { best = mid; lo = mid + 1; }
        else hi = mid - 1;
    }
    return best;
}

const char *romfs_file_at(uint64_t off) {
    if (off < DATA_START) return NULL;
    int i = file_at(off - DATA_START);
    return i >= 0 && off - DATA_START < g_files[i]->data_off + g_files[i]->size ? g_files[i]->rpath : NULL;
}

// A separate tree for development reloads: the mounted image's offsets and open
// SDK files stay valid. Newly opened files use the refreshed host paths instead.
static Dir *live_root;
static pthread_mutex_t live_lock = PTHREAD_MUTEX_INITIALIZER;

bool romfs_reload(const char *base_dir, const char *const *overlays, int noverlays) {
    uint64_t elapsed;
    Dir *root = layered_tree(base_dir, overlays, noverlays, false, &elapsed);
    if (!root) return false;
    pthread_mutex_lock(&live_lock);
    Dir *old = live_root;
    live_root = root;
    pthread_mutex_unlock(&live_lock);
    free_tree(old);
    LOG("[mods] files refreshed; reopen the screen or area to load its assets again\n");
    return true;
}

// Caller holds live_lock. Directory entries are needed by nn::fs::GetEntryType
// too, so a deleted overlay file cannot fall back to the old mounted tables.
static File *host_file(const char *rpath, bool *dir) {
    while (*rpath == '/') rpath++;
    *dir = false;
    if (live_root) {
        Dir *d = live_root;
        const char *slash;
        while (d && (slash = strchr(rpath, '/'))) {
            size_t n = (size_t)(slash - rpath);
            Dir *next = NULL;
            for (int i = 0; i < d->ndirs; i++)
                if (strlen(d->dirs[i]->name) == n && !strncasecmp(d->dirs[i]->name, rpath, n)) { next = d->dirs[i]; break; }
            d = next;
            rpath = slash + 1;
        }
        if (d && (!*rpath || find_dir(d, rpath))) *dir = true;
        for (int i = 0; d && i < d->nfiles; i++)
            if (!strcasecmp(d->files[i]->name, rpath)) return d->files[i];
    } else {
        size_t n = strlen(rpath);
        for (int i = 0; i < g_nfiles; i++) {
            if (!strcasecmp(g_files[i]->rpath, rpath)) return g_files[i];
            if (!n || (!strncasecmp(g_files[i]->rpath, rpath, n) && g_files[i]->rpath[n] == '/')) *dir = true;
        }
    }
    return NULL;
}

int romfs_host_type(const char *rpath) {
    pthread_mutex_lock(&live_lock);
    bool dir;
    File *f = host_file(rpath, &dir);
    int type = f ? 1 : dir ? 0 : -1;
    pthread_mutex_unlock(&live_lock);
    return type;
}

const char *romfs_host_path(const char *rpath) {
    static _Thread_local char path[4096];
    pthread_mutex_lock(&live_lock);
    bool dir;
    File *f = host_file(rpath, &dir);
    bool found = f && strlen(f->path) < sizeof path;
    if (found) strcpy(path, f->path);
    pthread_mutex_unlock(&live_lock);
    return found ? path : NULL;
}

bool romfs_file_info(const char *rpath, uint64_t *size, uint64_t *mods) {
    while (*rpath == '/') rpath++;
    for (int i = 0; i < g_nfiles; i++) {
        if (strcasecmp(g_files[i]->rpath, rpath)) continue;
        *size = g_files[i]->size, *mods = g_files[i]->mods;
        return true;
    }
    return false;
}

uint64_t romfs_read(uint8_t *dst, uint64_t off, uint64_t size) {
    if (off >= g_size) return 0;
    if (off + size > g_size) size = g_size - off;
    uint64_t done = 0;
    while (done < size) {
        uint64_t o = off + done, n = size - done;
        if (o < DATA_START) {  // header
            if (n > DATA_START - o) n = DATA_START - o;
            memcpy(dst + done, g_hdr + o, n);
        } else if (o >= g_tables_off) {  // tables
            memcpy(dst + done, g_tables + (o - g_tables_off), n);
        } else {  // file data (and the padding between files)
            if (o + n > g_tables_off) n = g_tables_off - o;
            uint64_t rel = o - DATA_START;
            int i = file_at(rel);
            File *f = i >= 0 ? g_files[i] : NULL;
            if (f && rel < f->data_off + f->size) {
                uint64_t in = rel - f->data_off, avail = f->size - in;
                if (n > avail) n = avail;
                int64_t r = read_file_sure(f, dst + done, in, n);
                if (r < 0) r = 0;
                if ((uint64_t)r < n) memset(dst + done + r, 0, n - r);
            } else {  // padding up to the next file
                uint64_t next = i + 1 < g_nfiles ? g_files[i + 1]->data_off : g_tables_off - DATA_START;
                if (n > next - rel) n = next - rel;
                memset(dst + done, 0, n);
            }
        }
        done += n;
    }
    return done;
}
