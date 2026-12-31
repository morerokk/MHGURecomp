// Host-only test of room type resolution and the advertise-data trailer (runtime/net/roomkind.c). No game files.
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "net/roomkind.h"

int main(void) {
    // Auto: a clean game advertises NoMods; any loaded mod, enabled cheat or Runtime Mod makes it Modded.
    assert(roomkind_resolve(ROOM_SETTING_AUTO, 0, 0, 0) == ROOM_KIND_NO_MODS);
    assert(roomkind_resolve(ROOM_SETTING_AUTO, 1, 0, 0) == ROOM_KIND_MODDED);
    assert(roomkind_resolve(ROOM_SETTING_AUTO, 0, 1, 0) == ROOM_KIND_MODDED);
    assert(roomkind_resolve(ROOM_SETTING_AUTO, 0, 0, 1) == ROOM_KIND_MODDED);
    assert(roomkind_resolve(ROOM_SETTING_AUTO, -1, -1, -1) == ROOM_KIND_NO_MODS);
    // The host can explicitly declare assist-only mods clean, or mark an otherwise clean game Modded.
    assert(roomkind_resolve(ROOM_SETTING_NO_MODS, 5, 3, 2) == ROOM_KIND_NO_MODS);
    assert(roomkind_resolve(ROOM_SETTING_MODDED, 0, 0, 0) == ROOM_KIND_MODDED);
    assert(roomkind_resolve(99, 0, 0, 0) == ROOM_KIND_NO_MODS);

    // Untagged advertise data from an older build is Unmarked, and stays byte-for-byte the same when no kind is set.
    uint8_t old[40], out[64], again[64], expected[48];
    for (int i = 0; i < (int)sizeof old; i++) old[i] = (uint8_t)(i * 7 + 3);
    assert(roomkind_adv_kind(old, sizeof old) == ROOM_KIND_UNMARKED);
    assert(roomkind_advertise(old, sizeof old, ROOM_KIND_UNMARKED, out, sizeof out) == sizeof old);
    assert(!memcmp(out, old, sizeof old));
    // A tag is appended, keeps every original byte, and reads back.
    uint16_t n = roomkind_advertise(old, sizeof old, ROOM_KIND_MODDED, out, sizeof out);
    assert(n == sizeof old + ROOMKIND_TAG_SIZE);
    assert(!memcmp(out, old, sizeof old));
    assert(roomkind_adv_kind(out, n) == ROOM_KIND_MODDED);
    // Re-tagging at the same buffer replaces the trailer instead of stacking trailers.
    memcpy(again, out, n);
    n = roomkind_advertise(again, n, ROOM_KIND_NO_MODS, again, sizeof again);
    assert(n == sizeof old + ROOMKIND_TAG_SIZE);
    assert(!memcmp(again, old, sizeof old));
    assert(roomkind_adv_kind(again, n) == ROOM_KIND_NO_MODS);
    assert(!memcmp(again + sizeof old, "RMOD\x01\x01\x00\x00", 8));
    // A full-size advertise buffer still fits the tag when eight bytes were free.
    memset(expected, 0x5A, sizeof expected);
    n = roomkind_advertise(expected, sizeof expected - ROOMKIND_TAG_SIZE, ROOM_KIND_NO_MODS, out, sizeof expected);
    assert(n == sizeof expected && roomkind_adv_kind(out, n) == ROOM_KIND_NO_MODS);
    // No room for the trailer: the old bytes are kept and the room is Unmarked.
    n = roomkind_advertise(expected, sizeof expected, ROOM_KIND_MODDED, out, sizeof expected);
    assert(n == sizeof expected && !memcmp(out, expected, sizeof expected));
    assert(roomkind_adv_kind(out, n) == ROOM_KIND_UNMARKED);
    // A truncated trailer, a wrong format, an unknown kind or a wrong magic are all Unmarked.
    assert(roomkind_adv_kind(out + 1, n - 1) == ROOM_KIND_UNMARKED);
    n = roomkind_advertise(old, sizeof old, ROOM_KIND_MODDED, out, sizeof out);
    out[n - 4] = 9;
    assert(roomkind_adv_kind(out, n) == ROOM_KIND_UNMARKED);
    n = roomkind_advertise(old, sizeof old, ROOM_KIND_MODDED, out, sizeof out);
    out[n - 3] = 77;
    assert(roomkind_adv_kind(out, n) == ROOM_KIND_UNMARKED);
    n = roomkind_advertise(old, sizeof old, ROOM_KIND_MODDED, out, sizeof out);
    out[n - 8] = 'X';
    assert(roomkind_adv_kind(out, n) == ROOM_KIND_UNMARKED);
    assert(roomkind_adv_kind(NULL, 0) == ROOM_KIND_UNMARKED);
    puts("PASS: RoomType Auto/explicit resolution, additive advertise trailer, replace and capacity limits.");
    return 0;
}
