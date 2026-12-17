// Mod lists (link protocol 5): the mods and cheat codes a game runs, as it tells the other games in its hub (an F_AUX
// message, runtime/net/ldn.c) and, when it hosts, the hub server (with its listing: other players get it in the hub
// list). A player's own word: a game can send what it likes, so this shows what a player runs, it proves nothing.
//
// The list's bytes (all little endian; names UTF-8, not terminated):
//   u8 format (MODLIST_FORMAT), u8 0,
//   u16 mods listed, u16 mods running (more than listed: the list was cut to fit),
//   u16 cheats listed, u16 cheats running,
//   each mod listed: u8 length, its folder name (load order),
//   each cheat listed: u8 flags (MODLIST_MASTER: a master code, which always runs), u8 length, its name.
// A newer game may add bytes after the cheats (they are ignored) and keeps the format number as long as the start
// stays as it is.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MODLIST_FORMAT 1
#define MODLIST_HEADER 10
#define MODLIST_MASTER 1
#define MODLIST_MAX 16384     // the most bytes of a list in the hub (F_AUX)
#define MODLIST_HUB_MAX 1024  // ... and with a hub's listing on the hub server (server/server.go modsMax)

// This game's list now, cut to max bytes (mods first, then cheats, whole names only): its length (0: max too small)
uint32_t modlist_build(uint8_t *out, uint32_t max);

typedef struct {
    bool cheat;   // false: a mod
    bool master;  // (a cheat) a master code
    char name[256];  // (control characters left out, broken UTF-8 replaced by '?')
} ModListItem;
typedef struct {
    int mods, mods_running;      // listed, running (more running than listed: the list was cut)
    int cheats, cheats_running;
} ModListCounts;
// A list as it came (another game's): its items into out (up to max: mods, then cheats) and the counts. -1: not a
// list of this format, or broken; else the number of items given.
int modlist_parse(const uint8_t *b, uint32_t n, ModListItem *out, int max, ModListCounts *counts);

// Hunters in this game's hub that sent their list (each by its address in the network, as the NetworkInfo's nodes
// have it): their addresses into ips, how many.
int ldn_mod_list_ips(uint32_t *ips, int max);
// The list the hunter at this address in the hub sent (raw, for modlist_parse): its length (0: none), up to max copied
uint32_t ldn_mod_list_of(uint32_t ip, uint8_t *out, uint32_t max);
// The list a hub's host sent the hub server with its listing (from the last hub list or code search that had that hub),
// by the hub's NetworkInfo as Scan gave it (its session id and BSSID): its length (0: none known), up to max copied
uint32_t ldn_listed_mod_list(const uint8_t *netinfo, uint8_t *out, uint32_t max);

#ifdef __cplusplus
}
#endif
