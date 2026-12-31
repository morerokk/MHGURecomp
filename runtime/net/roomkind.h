// Room types (modded or not): a small trailer at the end of a hub's LDN advertise data. The trailer is additive:
// older games and servers already accept / relay the advertise data, and simply ignore these trailing bytes. The
// host's word, like its mod list: it says how the host intends the hub to be used, it does not enforce anything.
//
// Advertise data layout (all at its end): "RMOD", u8 format (1), u8 room kind, u16 reserved (0).
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// [Multiplayer] RoomType: Auto, NoMods (no gameplay mods; assist-only mods are fine) or Modded.
enum { ROOM_SETTING_AUTO = 0, ROOM_SETTING_NO_MODS = 1, ROOM_SETTING_MODDED = 2 };

// What a hub is marked as. UNMARKED covers older builds (and malformed or unknown trailers).
enum { ROOM_KIND_UNMARKED = 0, ROOM_KIND_NO_MODS = 1, ROOM_KIND_MODDED = 2 };

#define ROOMKIND_TAG_SIZE 8u

// Turns the host's setting into the room kind it advertises. Auto says Modded as soon as this game loaded any Forge
// mod, running cheat code or Runtime Mod; selecting NoMods explicitly is how a host with assist-only mods says so.
uint8_t roomkind_resolve(int setting, int forge_mods, int cheats, int runtime_mods);

// Copies raw advertise data into out (capacity bytes) and ends it with this room kind's trailer. An older RMOD
// trailer in raw is replaced, never duplicated. If the trailer does not fit, the data is copied without one (the hub
// is then Unmarked). Returns the new length.
uint16_t roomkind_advertise(const uint8_t *raw, uint16_t len, uint8_t kind, uint8_t *out, uint16_t capacity);

// The room kind of advertise data from the network. UNMARKED when it has no valid trailer.
uint8_t roomkind_adv_kind(const uint8_t *adv, uint16_t len);

#ifdef __cplusplus
}
#endif
