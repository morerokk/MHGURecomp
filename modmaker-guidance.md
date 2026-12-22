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
- [ ] The description says which game version (1.4.0) and Forge version it needs.
- [ ] Changed game archives ship as partial archives in `romfs/nativeNX/partial/<YourMod>/`, and the description
      says emulator players need Partial Arc Support.
