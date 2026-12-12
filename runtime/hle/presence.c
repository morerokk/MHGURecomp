// What Discord Rich Presence shows (runtime/net/discord.c), read from the game once a second on its own thread:
//   in a town: "Bherna Village" / "Hub (online)"; the hunter, HR and weapon type; (2 of 4) in a hub
//   in a quest: "Hunting Khezu, Volvidon" (or the quest's name when it has no monster to hunt); "Jurassic Frontier,
//   Area 4"; (2 of 4) in multiplayer; the time since departing
// The party (2 of 4) carries an id, the same in every player's game: Discord groups the players who share it. A hub's
// is a hash of its session id (ldn_party); a quest's adds the quest number, so it holds only the quest's hunters.
// Images: the large one is the "logo" art asset (maps later), the small one the weapon type's icon (g_weapon_icons),
// its hover text the hunter. ini [Discord] ShowHunter = Off leaves the hunter's name and HR out. Names of monsters
// and quests are the game's own English texts; the maps' names are not in the game's text files (the game draws
// them), so they are here. What a mod adds (Definitive Edition's monsters and maps) comes from the game's loaded
// texts, in the game's language.
//   MHGU_LOG_DISCORD=1   log every activity sent to Discord, and what is shown ("[discord] shows"; Discord running
//                        or not)
//
// Where it comes from (main v1.4.0, runtime addresses):
// - sGameControl *0x1a8ca48: +0x4c the town's type (0 Hub, 1-6 villages, 7 Hunters' Pub; 0xff in a quest), +0x30 our
//   player slot; sPlayer *0x1a85b58 +0x1c the 4 player slots. A player +0x1054: its zone (u8, 0 the camp);
//   +0x13c4 its data: +0x514 the name, +0x554 HR (u16), +0x14c the weapon's type (u32, as the game's w<nn> files:
//   0 Great Sword ... 14 Charge Blade), +0x150 its number.
// - sQuest *0x1a8ad90 +0xa4: the quest's cQuestData (the quest file questData_<n>.ext, laid out with alignment):
//   +0x8 number, +0x10 stage (u8), main objectives at +0x1b and +0x20 (u8 type, u16 target at +1 / +2: 1 hunt or
//   slay, 2 capture, 3 all large monsters, 4 slay a total, 5 deliver, 6-7 gather, 8+ others with a monster), +0x64
//   the large monsters (5 of 14 bytes, u16 monster id first).
// - Monster ids (small << 12 | variant << 8 | em number) -> name: the game's own 0x75bda4(text manager, id) gives the
//   monsterName entry (vanilla: the monster's registry index, 0x250b64; Definitive Edition replaces it, its monsters
//   having entries GU left as 'dummy1'..), the string of GUI\06_msg\monsterName_eng.gmd; an entry without a name
//   there (a mod names it in the loaded text only) is read from the game's loaded monsterName.
// - The game's loaded texts: text manager *0x1a99220 +0x5c -> [0] -> [0] -> rGUIMessage per file (2 questMessage,
//   3 monsterName; 0x75bc4c), its strings +0x98 (count +0x88; 0xd84114).
// - The stage's name: the game's quest info fill 0x814898(info) stores the stage's questMessage entry at info +0xf8
//   (from the table 0x1834f74 of entries per stage, 24 -> 116 "Ruined Pinnacle"); a mod that runs its own map on a
//   GU stage (Definitive Edition: Battlequarters on the Fortress, Sunken Hollow on the Primal Forest...) swaps the
//   entry there. Any other entry than the table's for the quest's stage is the game's loaded text of that entry.
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../config.h"
#include "../hle.h"
#include "../net/discord.h"
#include "../net/net.h"
#include "../romfs.h"

#define G_GAMECONTROL  0x1a8ca48u
#define G_SPLAYER      0x1a85b58u
#define G_SQUEST       0x1a8ad90u
#define G_SELECTOR     0x1a8ae38u  // sQuestSelector *: +0xd750 the quest's hunters, +0xd74c its maximum
#define GC_TOWN        0x4cu
#define GC_SLOT        0x30u
#define PL_ZONE        0x1054u
#define PL_DATA        0x13c4u
#define PD_NAME        0x514u
#define PD_HR          0x554u
#define PD_WEAPON      0x14cu
#define G_TEXTS        0x1a99220u  // the GUI text manager *
#define TEXT_QUEST     2           // its files: questMessage
#define TEXT_MONSTER   3           // monsterName
#define FN_NAME_ENTRY  0x75bda4u   // (text manager, monster id) -> monsterName entry
#define FN_QUEST_INFO  0x814898u   // (info) the quest info's fields from sQuest; read-only getters only
#define INFO_SIZE      0x118u
#define INFO_STAGE     0xf8u       // the stage's questMessage entry
#define STAGE_NAMES    0x1834f74u  // questMessage entry per stage (64; +0x1c: the night versions of stages 1-4)
#define TOWN_NONE      0xffu
#define TICK_NS        1000000000ull
#define MENU_NS        15000000000ull

static const char *const g_weapons[] = {
    "Great Sword", "Sword & Shield", "Hammer", "Lance", "Heavy Bowgun", NULL, "Light Bowgun", "Long Sword",
    "Switch Axe", "Gunlance", "Bow", "Dual Blades", "Hunting Horn", "Insect Glaive", "Charge Blade"};
// Their icons: art assets of the Discord application ("bowgun": the Heavy Bowgun)
static const char *const g_weapon_icons[] = {
    "great_sword", "sword_and_shield", "hammer", "lance", "bowgun", NULL, "light_bowgun", "long_sword",
    "switch_axe", "gunlance", "bow", "dual_blades", "hunting_horn", "insect_glaive", "charge_blade"};
// By quest stage (101-104: the first four at another time of day). Inferred from the quests' texts; 15 unknown.
static const char *const g_stages[] = {
    NULL, "Jurassic Frontier", "Verdant Hills", "Arctic Ridge", "Misty Peaks", "Dunes", "Deserted Island",
    "Marshlands", "Volcano", "Arena", "Slayground", "Ancestral Steppe", "Volcanic Hollow", "Primal Forest",
    "Frozen Seaway", NULL, "Sanctuary", "Forlorn Arena", "Sacred Pinnacle", "Ingle Isle", "Polar Field",
    "Wyvern's End", "Desert", "Jungle", "Ruined Pinnacle", "Castle Schrade", "Fortress", "Forlorn Citadel"};
static const char *const g_towns[] = {"Hub", "Bherna Village", "Kokoto Village", "Pokke Village", "Yukumo Village",
                                      NULL, "Wycademy", "Hunters' Pub"};  // (5: not seen yet)

static bool sane(uint32_t a) { return a >= 0x08000000u && a < 0xF0000000u && !(a & 3); }

// ---- the game's texts (GMD: the strings are the file's last part, its size at +0x20, NUL-terminated)
typedef struct { char *data; char **str; int n; } Gmd;

static bool gmd_load(Gmd *g, const char *rpath) {
    memset(g, 0, sizeof *g);
    const char *path = romfs_host_path(rpath);
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *d = size > 0x30 && size < (8 << 20) ? malloc((size_t)size + 1) : NULL;
    bool ok = d && fread(d, 1, (size_t)size, f) == (size_t)size && !memcmp(d, "GMD", 4);
    fclose(f);
    uint32_t n, bytes;
    if (ok) memcpy(&n, d + 0x18, 4), memcpy(&bytes, d + 0x20, 4);
    if (!ok || bytes > (uint32_t)size || n > 0x10000) { free(d); return false; }
    d[size] = 0;
    g->data = d;
    g->str = calloc(n ? n : 1, sizeof *g->str);
    for (char *p = d + size - bytes; g->n < (int)n && p < d + size; p += strlen(p) + 1) g->str[g->n++] = p;
    return true;
}

static void gmd_free(Gmd *g) { free(g->data), free(g->str), memset(g, 0, sizeof *g); }

static const char *gmd_str(const Gmd *g, uint32_t i) { return i < (uint32_t)g->n ? g->str[i] : NULL; }

// A game function, on the game's thread: its registers as they were afterwards.
static uint32_t call(Cpu *c, uint32_t fn, uint32_t r0, uint32_t r1) {
    uint32_t saved[16];
    for (int i = 0; i < 16; i++) saved[i] = c->r[i];
    c->r[0] = r0, c->r[1] = r1;
    guest_call(c, fn);
    uint32_t v = c->r[0];
    for (int i = 0; i < 16; i++) c->r[i] = saved[i];
    return v;
}

// Entry n of the game's loaded text file (in the game's language; with what mods added or renamed), into out.
static const char *loaded_text(uint32_t file, uint32_t n, char *out, size_t size) {
    uint32_t mgr = LD32(G_TEXTS), t = sane(mgr) ? LD32(mgr + 0x5c) : 0, files = sane(t) ? LD32(t) : 0;
    files = sane(files) ? LD32(files) : 0;
    uint32_t msg = sane(files) ? LD32(files + 4 * file) : 0;
    if (!sane(msg) || n >= LD32(msg + 0x88)) return NULL;
    uint32_t strs = LD32(msg + 0x98), s = sane(strs) ? LD32(strs + 4 * n) : 0;
    if (!s || !kernel_mapped(s, 1)) return NULL;
    size_t k = 0;  // (up to a page the string doesn't reach into)
    for (; k + 1 < size && ((s + k) & 0xfff || kernel_mapped(s + k, 1)) && LD8(s + k); k++) out[k] = (char)LD8(s + k);
    out[k] = 0;
    return k ? out : NULL;
}

static bool is_dummy(const char *s) { return !s || !*s || !strncmp(s, "dummy", 5); }

// out: its English name, else the game's loaded one (a mod's monster)
static const char *monster_name(Cpu *c, uint16_t id, char *out, size_t size) {
    static Gmd names;
    static bool tried;
    if (!tried) tried = true, gmd_load(&names, "nativeNX/eng/GUI/06_msg/monsterName_eng.gmd");
    uint32_t mgr = LD32(G_TEXTS);
    if (!sane(mgr)) return NULL;
    uint32_t entry = call(c, FN_NAME_ENTRY, mgr, id);
    if (entry >= 0x10000) return NULL;  // (-1: not a monster the game knows)
    const char *name = gmd_str(&names, entry);
    if (!is_dummy(name)) return snprintf(out, size, "%s", name), out;
    name = loaded_text(TEXT_MONSTER, entry, out, size);
    return is_dummy(name) ? NULL : name;
}

// The stage's name if the game shows another than GU's for this stage (a mod's map on it), else NULL.
static const char *mod_stage_name(Cpu *c, uint32_t stage, char *out, size_t size) {
    uint32_t sp = c->r[13];
    uint32_t info = (sp - INFO_SIZE - 0x40) & ~7u;  // (below the game's stack)
    if (!kernel_mapped(info, INFO_SIZE)) return NULL;
    memset(G2H(info), 0, INFO_SIZE);
    c->r[13] = info;
    call(c, FN_QUEST_INFO, info, 0);
    c->r[13] = sp;
    uint32_t entry = LD32(info + INFO_STAGE);
    if (stage >= 0x40 || entry == LD32(STAGE_NAMES + 4 * stage)) return NULL;
    if (stage + 0x1c < 0x40 && entry == LD32(STAGE_NAMES + 4 * (stage + 0x1c))) return NULL;
    return loaded_text(TEXT_QUEST, entry, out, size);
}

// The quest's name (string 0 of its text), kept for the quest being played.
static const char *quest_name(uint32_t quest) {
    static Gmd g;
    static uint32_t loaded;
    if (quest != loaded) {
        char path[96];
        snprintf(path, sizeof path, "nativeNX/eng/quest/questData/questData_%07u_eng.gmd", quest);
        gmd_free(&g);
        gmd_load(&g, path);
        loaded = quest;
    }
    return gmd_str(&g, 0);
}

static void add_name(char *list, size_t size, const char *name) {
    if (!name || !*name || strstr(list, name)) return;
    size_t n = strlen(list);
    snprintf(list + n, size - n, "%s%s", n ? ", " : "", name);
}

// "Khezu, Volvidon": the main objectives' monsters, else (all large monsters) the quest's large monsters.
static void quest_targets(Cpu *c, uint32_t qd, char *out, size_t size) {
    *out = 0;
    char name[64];
    static const uint32_t objectives[] = {0x1b, 0x20};
    bool all = false;
    for (int i = 0; i < 2; i++) {
        uint8_t type = LD8(qd + objectives[i]);
        uint16_t id = LD16(qd + ((objectives[i] + 2) & ~1u));
        if (type == 3) all = true;
        if (type == 1 || type == 2 || type >= 8)
            if (id && id < 0x1000) add_name(out, size, monster_name(c, id, name, sizeof name));
    }
    if (*out || !all) return;
    for (uint32_t i = 0; i < 5; i++) {
        uint16_t id = LD16(qd + 0x64 + 14 * i);
        if (id && id < 0x1000) add_name(out, size, monster_name(c, id, name, sizeof name));
    }
}

// The hunter's name as the save has it (UTF-8), for friend requests and the hub's friend hellos (runtime/net/ldn.c);
// kept from the last tick a hunter was loaded. false: none yet.
static pthread_mutex_t g_name_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_hunter_name[33];
bool presence_hunter_name(char *out, size_t size) {
    pthread_mutex_lock(&g_name_mu);
    snprintf(out, size, "%s", g_hunter_name);
    pthread_mutex_unlock(&g_name_mu);
    return *out != 0;
}

// ---- once a second, from the game's input polling
void presence_tick(Cpu *c) {
    static uint64_t next;
    static int64_t since;
    static int last_place = -2;
    static uint32_t last_quest;
    uint64_t now = plat_now_ns();
    if (now < next) return;
    next = now + TICK_NS;

    uint32_t gc = LD32(G_GAMECONTROL), sp = LD32(G_SPLAYER);
    uint32_t slot = sane(gc) ? LD32(gc + GC_SLOT) : 0;
    uint32_t pl = sane(sp) && slot < 4 ? LD32(sp + 0x1c + 4 * slot) : 0, pd = sane(pl) ? LD32(pl + PL_DATA) : 0;
    uint32_t sq = LD32(G_SQUEST), qd = sane(sq) ? LD32(sq + 0xa4) : 0;
    int town = sane(gc) ? LD8(gc + GC_TOWN) : -1;
    uint32_t quest = town == TOWN_NONE && sane(qd) ? LD32(qd + 8) : 0;
    int place = !sane(pd) ? -1 : town == TOWN_NONE ? (quest ? 100 : -2) : town;  // -1 menus, 100 quest, -2 between
    if (sane(pd)) {
        char name[33];
        memcpy(name, G2H(pd + PD_NAME), 32), name[32] = 0;
        pthread_mutex_lock(&g_name_mu);
        if (name[0]) snprintf(g_hunter_name, sizeof g_hunter_name, "%s", name);
        pthread_mutex_unlock(&g_name_mu);
    }
    // (no hunter while loading too: the menus only after a while; loading, the arena's waiting room...: what was
    // shown stays)
    static uint64_t no_hunter;
    if (place != -1) no_hunter = 0;
    else if (!no_hunter) no_hunter = now;
    if (place == -2 || (place == -1 && last_place != -1 && last_place != -2 && now - no_hunter < MENU_NS)) return;
    if (place != last_place && place >= 0 && place < 100) LOG("[discord] town %d\n", place);
    if (place != last_place || quest != last_quest) since = (int64_t)time(NULL);
    last_place = place, last_quest = quest;

    int party = 0, party_max = 0;
    char party_id[64] = "";
    bool online = ldn_party(&party, &party_max, party_id, sizeof party_id);

    DiscordActivity a;
    memset(&a, 0, sizeof a);
    snprintf(a.large_image, sizeof a.large_image, "logo");  // (an art asset too; the weapon icon needs a large image)
    if (place == -1) {
        snprintf(a.details, sizeof a.details, "In the menus");
        discord_set_activity(&a);
        return;
    }
    char hunter[96] = "";
    if (config_live_discord_hunter()) {
        char name[33];
        memcpy(name, G2H(pd + PD_NAME), 32), name[32] = 0;
        snprintf(hunter, sizeof hunter, "%s, HR %u", name, LD16(pd + PD_HR));
    }
    uint32_t w = LD32(pd + PD_WEAPON);
    const char *weapon = w < sizeof g_weapons / sizeof *g_weapons ? g_weapons[w] : NULL;
    const char *icon = weapon ? g_weapon_icons[w] : NULL;
    snprintf(a.small_image, sizeof a.small_image, "%s", icon ? icon : "");
    char who[160];
    snprintf(who, sizeof who, "%s%s%s", hunter, *hunter && weapon ? " - " : "", weapon ? weapon : "");

    if (place == 100) {
        char targets[96];
        quest_targets(c, qd, targets, sizeof targets);
        const char *title = quest_name(quest);
        if (*targets) snprintf(a.details, sizeof a.details, "Hunting %s", targets);
        else snprintf(a.details, sizeof a.details, "%s", title ? title : "On a quest");
        uint32_t stage = LD8(qd + 0x10) % 100;
        const char *map = stage < sizeof g_stages / sizeof *g_stages ? g_stages[stage] : NULL;
        static char mod_map[64];  // (asked once per quest: its stage stays)
        static uint32_t mod_map_quest;
        if (quest != mod_map_quest) {
            mod_map_quest = quest;
            if (!mod_stage_name(c, stage, mod_map, sizeof mod_map)) mod_map[0] = 0;
            else LOG("[discord] quest %u: stage %u shown as \"%s\"\n", quest, stage, mod_map);
        }
        if (*mod_map) map = mod_map;
        int zone = sane(pl) ? LD8(pl + PL_ZONE) : -1;
        if (map && zone == 0) snprintf(a.state, sizeof a.state, "%s, Camp", map);
        else if (map && zone > 0) snprintf(a.state, sizeof a.state, "%s, Area %d", map, zone);
        else if (map) snprintf(a.state, sizeof a.state, "%s", map);
        snprintf(a.large_text, sizeof a.large_text, "%s", title ? title : "");
        snprintf(a.small_text, sizeof a.small_text, "%s", who);
        uint32_t sel = LD32(G_SELECTOR);
        if (online && sane(sel)) {  // (the quest's hunters, not the hub's)
            party = (int)LD32(sel + 0xd750), party_max = (int)LD32(sel + 0xd74c);
            if (party < 1 || party > 4 || party_max < party || party_max > 4) party = 0;
            size_t n = strlen(party_id);  // (the quest's own party: not the hunters who stayed in the hub)
            snprintf(party_id + n, sizeof party_id - n, "-q%u", quest);
        }
    } else {
        const char *name = town < (int)(sizeof g_towns / sizeof *g_towns) ? g_towns[town] : NULL;
        bool hub = town == 0 || town == 7;
        snprintf(a.details, sizeof a.details, "%s%s", name ? name : "In a village",
                 hub ? online ? " (online)" : " (offline)" : "");
        snprintf(a.state, sizeof a.state, "%s", who);
        snprintf(a.small_text, sizeof a.small_text, "%s", who);
    }
    if (online && party > 0) {
        a.party = party, a.party_max = party_max;
        snprintf(a.party_id, sizeof a.party_id, "%s", party_id);
        // in the hub (not on a quest: nobody joins one under way), its session code: Discord's "Join" for others (not
        // with FriendStatus Do Not Disturb or Offline: nobody joins through it then)
        if (place != 100 && party < party_max && config_live_friend_status() == FRIEND_STATUS_ONLINE)
            ldn_join_secret(a.join_secret, sizeof a.join_secret);
    }
    a.start = since;
    if (ENV("MHGU_LOG_DISCORD")) {  // (what is shown, with Discord running or not)
        static char logged[sizeof a.details + sizeof a.state + sizeof a.large_text + 8];
        char now_shown[sizeof logged];
        snprintf(now_shown, sizeof now_shown, "%s | %s | %s", a.details, a.state, a.large_text);
        if (strcmp(now_shown, logged)) memcpy(logged, now_shown, sizeof logged), LOG("[discord] shows %s\n", logged);
    }
    discord_set_activity(&a);
}
