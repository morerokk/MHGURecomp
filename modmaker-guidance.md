# Guidance for mod makers

If you want to make a mod for Monster Hunter Generations Ultimate and you're using MHGURecomp to develop/build/test with, you should consider the following guidance.

There has been an increase lately in Forge plugins that could quite easily work on both emulators and MHGURecomp, but instead only work on MHGURecomp. This breaks cross-platform compatibility. It also means your mod is probably going to break a lot whenever I update MHGURecomp.

# Claude-written guidance ahead (proofread and edited by a real human)

**Make normal Forge plugins that work on emulators.** MHGU Recomp runs Forge plugins itself, so a plugin that works on
Ryujinx with Forge works here too, with no extra effort. A plugin made "for the recomp" only works here, often only on
the one version it was tested with, and leaves out everyone who plays on an emulator, and your mod is **VERY** likely to break on newer MHGURecomp versions.

I can *only* absolutely 100% guarantee full compatibility with proper Forge mods. If your mod assumes recomp memory layouts, be prepared to spend a lot of time chasing strange bugs caused by MHGURecomp updates, and you will only have yourself to blame.

## Do

- **Target Forge 2.0.0 and MHGU 1.4.0, and test on an emulator if possible** (Ryujinx with Forge installed). If it works there, it
  works in the recomp.
- **Use offsets from the game's code, never absolute addresses.** The game's code is not at the same address everywhere:
  the recomp *currently* loads it at `0x200000`, Ryujinx at `0x704000`. Other ports can load it somewhere else entirely. Always add your offset to `forge_mem_getMainTextAddr()`:

  ```c
  #define MAIN_BASE 0x200000u   // the base your addresses were written for
  static u32 g_text;
  #define M(a) (g_text + (u32)(a) - MAIN_BASE)

  EXPORT void forge_onInit(void) {
      g_text = forge_mem_getMainTextAddr();
      forge_hook_create((void *)M(0x4a79cc), (void *)my_hook, (void **)&orig);
  }
  ```

  Addresses in the recomp's source and in `docs/STATUS.md` are written with the game at `0x200000`, so they work with
  `M()` as is.
- **Check the code before you hook it.** Compare the first two instruction words at each target with the ones you
  expect, and skip that hook with a log line if they differ (another game version, or another mod changed it first).
- **Keep memory small.** Allocate what you need when you need it (`malloc`) and free it afterwards. Don't put big static
  arrays (bss) or assets (rodata) in the plugin. On a Switch, Forge loads plugins into the game's 64 MB malloc heap,
  which the game and every plugin share. You really should not be able to get anywhere near filling this up, even a fairly large mod would be hard-pressed to need more than a few megabytes at a time.
  The recomp warns in `log.txt` when one plugin's image is over 5 MB, or when it holds over 10 MB of `malloc` / `new`.
- **Load data from files** in your mod's romfs (`app:/nativeNX/...`) instead of compiling it into the plugin.
- **Save settings in the save folder** (`savedata:/`), not in your mod's folder or the game folder. See
  [Save settings in the save folder](#save-settings-in-the-save-folder).

## Don't

- **Don't copy absolute addresses** from the recomp's source into `forge_hook_create` or pointer reads. They only point
  at the right code in the recomp; on an emulator your plugin hooks the wrong place and the game crashes at startup.
- **Don't import the recomp's extra Forge functions as normal imports.** They exist only in the recomp, and real Forge
  doesn't have them:
  `forge_graphics_isMenuOpen` (Forge has `forge_graphics_isMenuVisible`), `forge_graphics_isInitialized`,
  `forge_input_getMouse`, `forge_input_getMouseMove`, `forge_input_setMouseFree`, `forge_input_getKeybind`,
  `forge_input_setKeybind`, `forge_input_getModKeybind`, `forge_input_getKeyPressed`.
  A plugin that imports one normally can't run on real Forge. If you want one as an extra (mouse support, say), declare
  it **weak** and check it before every call: it is then 0 where it doesn't exist, and your plugin works everywhere,
  with the extra only in the recomp.

  ```c
  // weak: 0 on an emulator or a Switch, where Forge doesn't have it
  __attribute__((weak)) bool forge_input_getMouse(float *x, float *y, uint32_t *buttons);

  float x, y;
  uint32_t buttons;
  if (forge_input_getMouse && forge_input_getMouse(&x, &y, &buttons)) {
      // mouse support: the recomp only
  }
  ```

  Check the function itself, not whether you "are in the recomp": don't guess that from addresses, memory layout or
  how the plugin was loaded. Those can change in any recomp update; a function that exists keeps existing.
- **Don't rely on the recomp forgiving mistakes.** Some bugs that crash on a Switch or an emulator survive here: reading
  or writing the null page or unmapped memory gives zeros instead of a crash. The recomp logs these as `[forge] [WARN]`
  lines naming your plugin. Fix every one of them: they are crashes everywhere else.
- **Don't make an engine module to change the game.** Engine modules run only in the recomp; game changes belong in a
  Forge plugin. See [docs/ENGINE-MODULES.md](docs/ENGINE-MODULES.md).
- **Don't use OTF fonts.** TTF fonts are preferred. Some OTF fonts may not work due to security concerns, since they can't always be validated.

## Save settings in the save folder

If your plugin has settings the player can change, keep them in the save folder, `savedata:/`. That's the only place a
plugin should write to, and it isn't specific to the recomp.

| Path | Read | Write |
|---|---|---|
| `savedata:/my_mod.ini` (the save folder) | Yes | **Yes** |
| `app:/nativeNX/...` (your mod's romfs) | Yes | No, it's read-only, as on a Switch |
| `mhgurecomp.ini` (through ImGui's file functions, recomp only) | Yes | No |
| Other files on the player's computer, such as in the game folder | No | No |

- **Don't save with ImGui's file functions.** `igImFileOpen` only opens files for reading here. Since 0.23.3 it refuses
  every write mode (`w`, `a` and anything with `+`), also for files in your own mod's folder. `log.txt` then says
  `a plugin opens a file through ImGui to write it: refused`.
- **Forge has no write function.** Mount the save with `forge_fs_mountSaveData`, write with the game's own `nn::fs`
  functions, and unmount it again. The unmount also commits the save; without a commit, your changes can be lost.
- **Close the file before you unmount.** Committing while a file is still open for writing crashes the game.
- **Use a file name with your mod's name in it.** All mods share this folder, and the game's own save is in it too
  (`system` and `system_backup`: never touch those).
- **Save only when a setting changed**, not every frame. When the player drags a slider, wait until they let go.
- **Overwrite the file, as below, instead of deleting and creating it again.** MHGURecomp makes a backup of the player's
  save each time a file is created there, and only keeps the last few, so your mod would push out the useful ones. (Your
  settings file itself isn't in those backups.)
- **To ship default settings,** put them in your romfs and read them from `app:/` when there is no saved file yet.

```c
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Forge
bool forge_fs_mountSaveData(void);
void forge_fs_unmountSaveData(void);   // also commits the save

// nn::fs, from the game's own SDK (0 = success)
typedef struct { void *h; } FsFile;
uint32_t fs_create(const char *path, int64_t size) __asm__("_ZN2nn2fs10CreateFileEPKcx");
uint32_t fs_open(FsFile *out, const char *path, int mode) __asm__("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci");
uint32_t fs_get_size(int64_t *out, FsFile f) __asm__("_ZN2nn2fs11GetFileSizeEPxNS0_10FileHandleE");
uint32_t fs_set_size(FsFile f, int64_t size) __asm__("_ZN2nn2fs11SetFileSizeENS0_10FileHandleEx");
uint32_t fs_read(FsFile f, int64_t off, void *buf, size_t n) __asm__("_ZN2nn2fs8ReadFileENS0_10FileHandleExPvj");
uint32_t fs_write(FsFile f, int64_t off, const void *buf, size_t n, const int *option)
    __asm__("_ZN2nn2fs9WriteFileENS0_10FileHandleExPKvjRKNS0_11WriteOptionE");
void fs_close(FsFile f) __asm__("_ZN2nn2fs9CloseFileENS0_10FileHandleE");

#define SETTINGS "savedata:/my_mod.ini"   // your mod's name: every mod shares this folder

bool settings_save(const char *text, size_t n) {
    if (!forge_fs_mountSaveData()) return false;
    FsFile f;
    bool ok = false;
    const int flush = 1;
    fs_create(SETTINGS, (int64_t)n);           // fails if the file is already there: that's fine
    if (!fs_open(&f, SETTINGS, 2)) {           // 2: write
        ok = !fs_set_size(f, (int64_t)n) && !fs_write(f, 0, text, n, &flush);
        fs_close(f);                           // always close before unmounting
    }
    forge_fs_unmountSaveData();
    return ok;
}

// The number of bytes read, 0 if there are no saved settings yet
size_t settings_load(char *buf, size_t max) {
    if (!forge_fs_mountSaveData()) return 0;
    FsFile f;
    int64_t size = 0;
    size_t n = 0;
    if (!fs_open(&f, SETTINGS, 1)) {           // 1: read
        if (!fs_get_size(&size, f) && size > 0 && size <= (int64_t)max && !fs_read(f, 0, buf, (size_t)size))
            n = (size_t)size;
        fs_close(f);
    }
    forge_fs_unmountSaveData();
    return n;
}
```

`settings_save` returns false if the settings weren't saved, so log that. If `forge_fs_mountSaveData` returns false, the
save isn't available yet: try again later, for example in `forge_onUpdate`.

In MHGURecomp the file ends up in the `save_0` folder inside the save folder, next to the game's `system` file. Tell
players to delete it there if they want your default settings back.

## Ship partial .arc files

If your mod changes the game's own `.arc` files, release **partial archives**: archives that hold only the entries
you changed, not a full copy of the game's archive with your changes in it. This *significantly* improves mod compatibility.

- **Why:** a full copy also carries every entry you didn't touch, as the game has it. Two mods that change different
  entries of the same archive then fight over the whole file. A partial archive brings only your entries, so mods that
  change different parts of one archive work together, and your download is much smaller (one test set went from
  237 MB of full archives to 9 MB of partial ones).
- **How:** [ArcBarber](https://gamebanana.com/tools/24820) can make partial archives.
- **Where:** put them at `romfs/nativeNX/partial/<YourMod>/<path under nativeNX>`. For example, a partial
  `nativeNX/loc/arc/resident.arc` goes at `romfs/nativeNX/partial/<YourMod>/loc/arc/resident.arc`. This layout works
  in MHGURecomp out of the box, and on emulators with the
  [Partial Arc Support](https://gamebanana.com/mods/752016) mod (only needed on emulators; MHGURecomp ignores it).
  Say in your mod's description that emulator players need it.
- **Don't put a partial archive at the game's own path** (`romfs/nativeNX/loc/arc/resident.arc`). MHGURecomp completes
  it from the game's copy, but an emulator puts your file in place of the game's, and every entry you left out is
  missing there.
- Entries match the game's by their internal name and type, and the archive's version must be the game's (17).
- Only archives the game has belong in `partial/`. New archives and files that aren't archives go at their normal
  path, as before; in `partial/` they are left out.
- Your own mod's archives in `partial/` merge in after its other files. Several mods' partial folders apply in
  alphabetical order of folder name, so a later one wins where two change the same entry.

## Before you release

- [ ] Loads and works on Ryujinx with Forge 2.0.0.
- [ ] Loads and works in the recomp, with no `[forge] [WARN]` lines about your plugin and no memory warning in `log.txt`.
- [ ] No absolute game addresses: every one goes through `forge_mem_getMainTextAddr()`.
- [ ] Recomp-only Forge functions, if any, are declared weak and checked before every call.
- [ ] Settings, if any, are saved to `savedata:/` and are still there after a restart.
- [ ] The description says which game version (1.4.0) and Forge version it needs.
- [ ] Changed game archives ship as partial archives in `romfs/nativeNX/partial/<YourMod>/`, and the description
      says emulator players need Partial Arc Support.
