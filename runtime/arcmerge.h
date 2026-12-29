// Merging the same MT Framework archive (.arc) from several mods (romfs.c).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// `orig` is the game's own archive, `prev` the one a mod put in its place so far, `mod` another mod's. Writes to a
// cache file (path in `out`) `prev` with the entries `mod` changed against `orig` (or added); entries `mod` left as in
// `orig` keep `prev`'s. False when a file isn't an archive of the same format: the caller then replaces `prev`.
// `game`: `orig` is one of the game's files, not one an earlier mod added (ArcFile's change, below). Any thread, for
// different `prev`s.
bool arc_merge(const char *orig, bool game, const char *prev, const char *mod, char *out, size_t outsz);

// Around a start's merges. arc_merge_end removes the merged archives (cache/arcmerge) that neither this start nor the
// one before it used, on a thread of its own, unless another game started from this folder may be reading them.
void arc_merge_begin(void);
void arc_merge_end(void);

// `mod` holds only some of `orig`'s entries, so it goes over `orig` rather than replacing it. One with none of them is
// another archive altogether (or an emptied one): that still replaces. Reads the entry tables only.
bool arc_partial(const char *orig, const char *mod);

// arc_partial for romfs.c's checks ahead, remembered between starts. A file is its path, size, modification time and
// change stamp (romfs.c's scan has them, from plat_list_dir: the stamp tells a mod's updated archive from the old one
// when the update kept both its size and its time). The game's own files have change = 0: a hard link, a chmod or a
// moved folder gives a file a new stamp too, and those then merged every archive again. arc_check_load reads what
// earlier starts found (cache/arccheck.bin: the answers, keyed by both files; cache/arctables.bin: the game's archives' entry tables, which don't change), arc_partial_cached answers
// from it or works it out (one open and one read a file, of the size the scan found; any thread), arc_check_save
// writes what this start found and logs how many came from the cache.
typedef struct { const char *path; uint64_t size; int64_t mtime, change; } ArcFile;
void arc_check_load(void);
bool arc_partial_cached(const ArcFile *orig, const ArcFile *mod);
void arc_check_save(void);

// arc_merge(orig, .., orig, mod) when an earlier start already merged them: its cache file in `out` and that file's size,
// with one stat (the files' sizes and times from the scan). False: arc_merge has to make it. `change`: orig's change
// stamp, for the names versions before 0.25.0 gave their merges: one of those takes the new name instead of being made
// again.
bool arc_merge_cached(const ArcFile *orig, int64_t change, const ArcFile *mod, char *out, size_t outsz, uint64_t *size);

// How many entries `a` and `b` (two mods' copies of the archive `orig`) both changed, differently: those can't be
// both kept. `name` gets the first one. -1 when a file isn't an archive of the same format.
int arc_overlap(const char *orig, const char *a, const char *b, char *name, size_t namesz);
