// The cheats loaded from cheats/ (runtime/cheats.c), for the settings' Cheats tab: read at start-up and again by
// cheats_rescan when the settings menu opens and when the mods are reloaded (on the menu's thread: cheats_version then
// differs, and an index means another cheat). Otherwise the list only grows, by cheats_add.
// cheats_set turns them on / off while the game runs (any thread: it takes effect the next frame) and keeps that in
// cheats/_off.txt. Master codes are always on. cheats_add (the settings' thread) checks a pasted cheat, adds it to
// cheats/added.txt and runs it from the next frame.
#pragma once
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif
int cheats_count(void);
const char *cheats_name(int i);
const char *cheats_file(int i);
bool cheats_master(int i);
bool cheats_on(int i);
bool cheats_set(const bool *on, int n, char *err, size_t errsz);
bool cheats_add(const char *text, char *err, size_t errsz);
void cheats_rescan(void);  // the cheats folder read again: new, changed and removed cheat files (the menu, as it opens; Reload mods)
unsigned cheats_version(void);  // another number after each cheats_rescan
// The cheats running now (names, and whether each is a master code), up to max of them; returns how many run (any thread)
int cheats_running(char (*names)[96], bool *master, int max);
#ifdef __cplusplus
}
#endif
