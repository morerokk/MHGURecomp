// Room type trailer (roomkind.h): tiny, pure and host-only so it can be tested without a network or game files.
#include "roomkind.h"

#include <stdbool.h>
#include <string.h>

static const uint8_t TAG_MAGIC[4] = {'R', 'M', 'O', 'D'};
#define TAG_FORMAT 1u

static bool valid_kind(uint8_t kind) { return kind == ROOM_KIND_NO_MODS || kind == ROOM_KIND_MODDED; }

static bool known_tag(const uint8_t *adv, uint16_t len) {
    if (!adv || len < ROOMKIND_TAG_SIZE) return false;
    const uint8_t *t = adv + len - ROOMKIND_TAG_SIZE;
    return !memcmp(t, TAG_MAGIC, sizeof TAG_MAGIC) && t[4] == TAG_FORMAT;
}

uint8_t roomkind_resolve(int setting, int forge_mods, int cheats, int runtime_mods) {
    if (setting == ROOM_SETTING_NO_MODS) return ROOM_KIND_NO_MODS;
    if (setting == ROOM_SETTING_MODDED) return ROOM_KIND_MODDED;
    return forge_mods > 0 || cheats > 0 || runtime_mods > 0 ? ROOM_KIND_MODDED : ROOM_KIND_NO_MODS;
}

uint8_t roomkind_adv_kind(const uint8_t *adv, uint16_t len) {
    if (!known_tag(adv, len)) return ROOM_KIND_UNMARKED;
    uint8_t kind = adv[len - ROOMKIND_TAG_SIZE + 5];
    return valid_kind(kind) ? kind : ROOM_KIND_UNMARKED;
}

uint16_t roomkind_advertise(const uint8_t *raw, uint16_t len, uint8_t kind, uint8_t *out, uint16_t capacity) {
    if (!out || !capacity) return 0;
    if (!raw) len = 0;
    uint16_t base = known_tag(raw, len) ? (uint16_t)(len - ROOMKIND_TAG_SIZE) : len;
    size_t copy = base < capacity ? base : capacity;
    if (copy) memmove(out, raw, copy);
    if (!valid_kind(kind) || (uint32_t)base + ROOMKIND_TAG_SIZE > capacity) return (uint16_t)copy;
    uint8_t *t = out + base;
    memcpy(t, TAG_MAGIC, sizeof TAG_MAGIC);
    t[4] = TAG_FORMAT;
    t[5] = kind;
    t[6] = 0;
    t[7] = 0;
    return (uint16_t)(base + ROOMKIND_TAG_SIZE);
}
