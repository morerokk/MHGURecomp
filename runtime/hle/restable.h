// The game's table of loaded files (runtime/hle/restable.c).
#pragma once
void restable_report(const char *why);      // the log: how many files are loaded, and of what kind
void restable_watch(void);                  // (the loader's thread) the same once there are more than the game has room for
