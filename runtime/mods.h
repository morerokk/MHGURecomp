// Mods: folders under mods/ (beside mhgurecomp.exe in the standalone build, else in the current folder;
// MHGU_MODS_DIR overrides). Dropping a mod's folder in installs it, removing the folder uninstalls it: everything is
// layered over the game's own files at start, nothing is changed on disk. A mod folder may hold:
//   romfs/   loose files layered over the game's RomFS (same paths as in the game's romfs/ folder; a bare nativeNX/
//            folder counts as romfs/nativeNX/)
//   exefs/   IPSwitch patches (*.pchtxt) and IPS / IPS32 patches (<build id>.ips) for the game's code modules, and
//            code modules of the mod's own (subsdk0..subsdk9 NSOs, as Atmosphere and the emulators load them). The
//            port runs the game's code compiled ahead of time (tools/gen.py), which never reads its instructions:
//            every function a patch changes runs in the interpreter instead (from the patched code in memory, as a
//            cheat's), and so does a subsdk's code (runtime/loader.c places it; mods_patch_code).
// These folders are found up to three levels down, so a mod unpacked as Mod/Mod/romfs or with an emulator or
// Atmosphere layout (atmosphere/contents/0100770008DD8000/romfs) works as it is.
// Mods load in name order; a file in a later mod wins. mods/load_order.txt (one folder name per line, '#'
// comments) picks and orders them instead; a folder whose name starts with '_' is skipped. A list the Mods tab of the
// settings menu wrote also loads a folder it doesn't mention (a mod added since), after the listed ones.
#pragma once
#include <stdint.h>

struct Module;

#include "modorder.h"

void mods_make_dir(void);  // creates an empty mods/ (standalone: shows players where mods go)
int mods_romfs_layers(const char **out, int max);  // host folders to layer over the RomFS, in order
const char *mods_layer_mod(int i);  // the mod (its folder's name) of the i-th of those
int mods_loaded(const char **out, int max);  // the mods running (folder names, load order): how many, up to max given
void mods_patch_module(struct Module *m, const uint8_t build_id[32]);  // exefs patches for a loaded module
bool mods_reload_files(void);  // development: fresh app:/ opens; loaded assets need their screen/area reopened
int mods_reload_patches(void);  // -1: another owner or live data requires a restart
void mods_patch_code(void);  // then the patches of main's and sdk's code: once the dispatch tables are set up
// pc is where a mod's patch jumps to no code (logged by mods_patch_code): a line naming the mod in buf
bool mods_jump_note(uint32_t pc, char *buf, size_t n);
// The mods' exefs/<name> (a subsdk): its path in path, and the mod's name (the last mod that has one); NULL: none.
// skip: a file to pass over (and its mod's name), else NULL.
const char *mods_exefs_file(const char *name, char *path, size_t n, bool (*skip)(const char *path, const char *mod));
void forge_init(void);  // Forge plugins from the mods' RomFS (runtime/forge.c): before the game starts
// A plugin's import of the game's malloc, free, operator new... : the counting wrapper bound in its place, else 0
uint32_t forge_alloc_import(const char *name);
void hpscale_init(void);  // large monster HP by the number of hunters (runtime/hle/hpscale.c)
bool hpscale_village_from_hub(uint32_t quest);  // a Village quest started from the Hub or the Pub (hpscale.c)
void latejoin_init(void);  // joining a quest after its host departed (runtime/hle/latejoin.c)
void villagehub_init(void);  // Village quests at the Hub / Pub counter (runtime/hle/villagehub.c)
int game_text_language(void);  // the settings menu's language for texts drawn by the game, where its font has the letters (hubak.c)
void hubak_init(void);  // [Multiplayer] AutokickCheaters as a row of the game's Create Hub window (runtime/hle/hubak.c)
void questkick_init(void);  // Kick Player as a row of a hunt's Start Menu, for the hub's host (runtime/hle/questkick.c)
void rewardbox_init(void);  // the quest rewards screen: sending the rewards to the item box faster (runtime/hle/rewardbox.c)
struct Cpu;
void villagehub_tick(struct Cpu *c);  // game thread, each frame: drops the Village text bundle on leaving the Hub / Pub
void urgentcredit_init(void);  // Urgent quests count for all who clear them (runtime/hle/urgentcredit.c)
void mashrate_init(void);  // mashing out of a stun at the Switch's rate at high frame rates (runtime/hle/mashrate.c)
void hatestep_init(void);  // monsters' attention scores and noticing meters as at 30 fps at high frame rates (runtime/hle/hatestep.c)
void shellstep_init(void);  // bowgun shells held as long on a monster hit as at 30 fps (Pierce's hit spacing) (runtime/hle/shellstep.c)
void emjump_init(void);  // Plesioth's hop out of the water on the 30 fps arc (runtime/hle/emjump.c)
void poslock_init(void);  // a monster's hold in place ends with its update above 60 fps, as at 30 (runtime/hle/poslock.c)
void atkstep_init(void);  // monster attack windows tested last where the 30 fps game tests them (runtime/hle/atkstep.c)
void pushstep_init(void);  // body pushes between hunters and monsters on the 30 fps game's updates (runtime/hle/pushstep.c)
void inflate_init(void);  // zlib's inflate_fast as host code: archives decompress faster (runtime/hle/inflate.c)
void walkcycle_init(void);  // [Graphics] FixWalkCycle: the village walk's lurch evened out as it loads (runtime/hle/walkcycle.c)
void fastload_init(void);  // shorter transitions when not in a network session (runtime/hle/fastload.c)
void charlight_init(void);  // the hunter's lights linked to the area again when that failed (runtime/hle/charlight.c)
void restable_init(void);  // room for more loaded files than the game has (runtime/hle/restable.c)
void partmodel_init(void);  // files that fail to load tried again, a hunter's missing armour loaded again (runtime/hle/partmodel.c)
void limiter_init(void);  // the engine's frame limiter sleeps instead of reading the clock in a loop (runtime/hle/limiter.c)
void movelog_init(void);  // (debug) MHGU_LOG_MOVES: the player's command table changes (runtime/hle/movelog.c)
void quickhunt_init(void);  // (debug) MHGU_QUICKHUNT: start-up straight into a quest (runtime/hle/quickhunt.c)
void emtrace_init(void);  // (debug) MHGU_EMTRACE: large monster actions and their durations (runtime/hle/emtrace.c)
void netrate_init(void);  // (debug) MHGU_NETRATE: network sends against the frame rate (runtime/hle/netrate.c)
void netrate_udp(uint32_t len);
void kotrace_init(void);  // (debug) MHGU_KOTRACE: large monster KO (stun) events (runtime/hle/kotrace.c)
void dummy_set(float dist_cm, float turn_degrees);  // (debug) the control file's "dummy <cm> <degrees>"
void dummy_set_id(int id);  // (debug) the control file's "dummyid <n>": which large monster
void hitsync_init(void);  // multiplayer: hits as the hunter who made them saw them (runtime/net/hitsync.c)
void partsync_init(void);  // multiplayer: part breaks reach the other games at once (runtime/net/partsync.c)
void emsync_init(void);  // multiplayer: small monster sync's flood cap (runtime/net/emsync.c)
void dummy_init(void);  // (debug) MHGU_DUMMY: a large monster held in front of the hunter, for testing attacks (runtime/hle/dummy.c)

// Cheat codes (Atmosphere's format) from the .txt files in cheats/, beside mods/ (runtime/cheats.c)
const char *cheats_dir(void);
void cheats_make_dir(void);  // creates an empty cheats/ (standalone: shows players where cheats go)
void cheats_init(void);      // loads them and runs them once: before the game starts
void cheats_frame(void);     // runs them for a frame the game presented (the window loop, each pass)
