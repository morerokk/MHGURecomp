// Host-only test of the mod list's bytes (runtime/net/modlist.c): built from fake mods and cheats, cut to fit, read
// back, and broken lists refused.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net/modlist.h"

static const char *t_mods[300];
static int t_nmods;
static const char *t_cheats[300];
static bool t_master[300];
static int t_ncheats;

int mods_loaded(const char **out, int max) {
    for (int i = 0; i < t_nmods && i < max; i++) out[i] = t_mods[i];
    return t_nmods;
}
const char *plat_utf8_path(const char *path, char *buf, size_t size) {  // (Windows: from its code page)
    snprintf(buf, size, "%s", path);
    return buf;
}
int cheats_running(char (*names)[96], bool *master, int max) {
    for (int i = 0; i < t_ncheats && i < max; i++) snprintf(names[i], 96, "%s", t_cheats[i]), master[i] = t_master[i];
    return t_ncheats;
}

static int parse(const uint8_t *b, uint32_t n, ModListItem *items, ModListCounts *c) {
    return modlist_parse(b, n, items, 600, c);
}

int main(void) {
    static uint8_t b[MODLIST_MAX];
    static ModListItem it[600];
    ModListCounts c;

    // nothing running: the header alone
    uint32_t n = modlist_build(b, sizeof b);
    assert(n == MODLIST_HEADER && b[0] == MODLIST_FORMAT);
    assert(parse(b, n, it, &c) == 0 && c.mods == 0 && c.mods_running == 0 && c.cheats == 0 && c.cheats_running == 0);
    assert(modlist_build(b, MODLIST_HEADER - 1) == 0);

    // two mods and two cheats (one a master code), names as they are (UTF-8 too)
    t_mods[0] = "HD Textures", t_mods[1] = "Rise Horn \xC3\xA9";
    t_nmods = 2;
    t_cheats[0] = "Setup", t_master[0] = true, t_cheats[1] = "Infinite HP", t_master[1] = false;
    t_ncheats = 2;
    n = modlist_build(b, sizeof b);
    assert(parse(b, n, it, &c) == 4 && c.mods == 2 && c.mods_running == 2 && c.cheats == 2 && c.cheats_running == 2);
    assert(!it[0].cheat && !strcmp(it[0].name, "HD Textures") && !strcmp(it[1].name, "Rise Horn \xC3\xA9"));
    assert(it[2].cheat && it[2].master && !strcmp(it[2].name, "Setup"));
    assert(it[3].cheat && !it[3].master && !strcmp(it[3].name, "Infinite HP"));
    // bytes after the list are a newer game's: ignored; fewer items asked for than there are: the counts still say all
    uint8_t more[MODLIST_MAX + 8];
    memcpy(more, b, n), memcpy(more + n, "newer", 5);
    assert(parse(more, n + 5, it, &c) == 4);
    assert(modlist_parse(b, n, it, 1, &c) == 1 && c.mods == 2 && c.cheats == 2);
    // cut short, another format, nothing: refused
    for (uint32_t k = 0; k < n; k++) assert(parse(b, k, it, &c) == -1);
    b[0] = 2;
    assert(parse(b, n, it, &c) == -1);
    assert(modlist_parse(NULL, 0, it, 4, &c) == -1);

    // many mods, many cheats, a small list (the hub server's): the cheats get half the room, the mods the rest, and
    // the counts tell how many run
    static char mname[300][40], cname[300][40];
    for (int i = 0; i < 300; i++) {
        snprintf(mname[i], sizeof mname[i], "Mod number %03d", i), t_mods[i] = mname[i];
        snprintf(cname[i], sizeof cname[i], "Cheat number %03d", i), t_cheats[i] = cname[i], t_master[i] = false;
    }
    t_nmods = 300, t_ncheats = 300;
    n = modlist_build(b, MODLIST_HUB_MAX);
    assert(n <= MODLIST_HUB_MAX && n > MODLIST_HUB_MAX - 20);
    int k = parse(b, n, it, &c);
    assert(k == c.mods + c.cheats && c.mods_running == 300 && c.cheats_running == 300);
    assert(c.mods > 20 && c.cheats > 20 && c.mods < 256 && c.cheats < 300);
    assert(!strcmp(it[0].name, "Mod number 000") && !strcmp(it[c.mods].name, "Cheat number 000"));
    // few cheats: the mods may take all the room the cheats don't need
    t_ncheats = 1;
    n = modlist_build(b, MODLIST_HUB_MAX);
    assert(parse(b, n, it, &c) >= 0 && c.cheats == 1 && c.mods > 50);
    // the in-hub size has room for them all
    t_ncheats = 300;
    n = modlist_build(b, MODLIST_MAX);
    assert(parse(b, n, it, &c) == 556 && c.mods == 256 && c.cheats == 300);  // (the first 256 mods asked: mods.c keeps no more)

    // another game's names are cleaned: control characters out, broken UTF-8 as '?'
    uint8_t odd[] = {MODLIST_FORMAT, 0, 1, 0, 1, 0, 0, 0, 0, 0, 7, 'a', '\n', 'b', 0xFF, 0xC3, 0xA9, 0xE0};
    assert(parse(odd, sizeof odd, it, &c) == 1 && !strcmp(it[0].name, "ab?\xC3\xA9?"));
    uint8_t overlong[] = {MODLIST_FORMAT, 0, 1, 0, 1, 0, 0, 0, 0, 0, 3, 0xE0, 0x80, 0x80};
    assert(parse(overlong, sizeof overlong, it, &c) == 1 && it[0].name[0] == '?');
    // a name longer than 255 bytes is cut at a whole character
    static char longname[400];
    memset(longname, 'x', 254), memcpy(longname + 254, "\xC3\xA9\xC3\xA9", 5);
    t_mods[0] = longname, t_nmods = 1, t_ncheats = 0;
    n = modlist_build(b, sizeof b);
    assert(parse(b, n, it, &c) == 1 && strlen(it[0].name) == 254);

    puts("test-modlist: ok");
    return 0;
}
