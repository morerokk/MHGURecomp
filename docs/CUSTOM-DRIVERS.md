# Custom Vulkan drivers (Android)

By default the Android port runs on the device's own Vulkan driver. It can also run on a driver the player supplies,
such as a Mesa Turnip build for Adreno GPUs. The driver is chosen in the settings' **Android** tab, under
**Vulkan driver**.

Nothing changes for players who never open that screen. With no driver chosen, the game uses the system driver through
SDL, exactly as before.

## Using it

1. Download a driver zip made for your GPU (for Adreno: a Turnip build, such as the ones emulators like Eden or Winlator
   take). The zip has a `.so` and usually a `meta.json`.
2. **Settings → Android → Vulkan driver → Import driver (.zip)...** and pick the zip. It is unpacked into
   `drivers/<zip name>/` in the app's internal folder, and chosen.
3. Or pick an imported driver in the same list. The app restarts on it.
4. **System driver (default)** goes back.

Only drivers imported this way are used. Files put into a `drivers/` folder by hand, a `vulkan_driver.txt` and an
`MHGU_VK_DRIVER` line in `env.txt` no longer choose one (they did up to 0.23.2): after updating from such a version,
pick the driver once more in the list.

The log shows which driver is in use:

```
[vk] custom driver: /data/user/0/io.github.morerokk.mhgurecomp/files/drivers/TurnipZ-0.5.0/libvulkan_freedreno.so
[vk] gpu 0: Turnip Adreno (TM) 740 (api 1.4.363)
```

When the driver can't be used, the log gives the reason and the game starts on the system driver instead of failing:

```
[vk] driver /…/libvulkan_freedreno.so: … (using the system driver)
```

That covers a driver that can't be opened. One that opens and then fails is caught by the startup guard, below: it
never leaves the app unable to start.

## When a driver doesn't work

A driver can be loaded and still not work: its instance or device selection fails, its own initialisation crashes the
app, or it locks the game up before the first frame. The choice is read before any menu exists, so such a driver would
take the app down at every start with nothing to change it from: the player is locked out.

The port therefore keeps a marker beside the choice. Before it opens a chosen driver it writes
`vulkan_driver.pending` in the files folder (and flushes it to the disk, so a process that dies in the next moment
leaves it there), and it deletes it once the game's first frame is on the screen. The loading screen doesn't count, and neither does a
frame whose present failed (out of date, surface lost): it never reached the screen.

A marker found at a start therefore means the last start armed it and never got to a frame: the game runs on the system
driver that time, and forgets the choice so that the next start is an ordinary one:

```
[vk] the last start was on /…/libvulkan_freedreno.so and never showed a frame: this one runs on the system driver
```

- The app (`MHGUActivity`) sees the same marker before the game starts and forgets its choice, so the driver isn't set
  again. Old places a choice was kept (an `MHGU_VK_DRIVER` line in `env.txt`, `vulkan_driver.txt`) are cleared too;
  the player's other `env.txt` lines and comments stay as they are.
- The marker goes with them, so this is one start, not a loop: the same driver can be picked again, and one that works
  from then on is used as before.
- The marker is away while mods are applied (once the loading screen has shown a frame): that can take minutes, and an
  app closed meanwhile is not the driver's failure. It is back before the game's own first frame.
- If the marker couldn't be cleared (the files folder is read-only for the app), it stays, and the next start runs on
  the system driver again rather than putting the driver back.
- If the marker can't be written, the chosen driver is not opened at all: that start uses the system driver and the
  choice stays.
- A start on the system driver never writes the marker. An ordinary load failure (the file isn't there, it isn't a
  Vulkan library, it has no `vkGetInstanceProcAddr`) is not a crash: the marker is removed there and the choice kept,
  as above.

So closing the app before the game's first frame counts as an interrupted start too, even when the driver was only
slow: the choice is then gone, and it can be picked again. The guard is not a compatibility check - a driver that
presents a frame and misbehaves later is not caught by it - and it can't catch a driver that breaks the process before
the marker can be written (no room to write it, or a crash before the renderer starts).

## Where the choice is kept

- In the app's private preferences: the chosen `.so` (in the internal `files/drivers/<name>/`) and its SHA-256. At each
  start `MHGUActivity` sets `MHGU_VK_DRIVER` to that file for the renderer, only while the file is still the one that
  was chosen (same hash). `runtime/nvn/vulkan/vk_driver.c` opens nothing outside the internal `drivers/` folder.
- `vulkan_driver.pending`: the startup guard's marker, in the visible files folder, there only while a start on a
  chosen driver has not shown a frame yet. See above; it is not a setting.

Android only loads native libraries from the app's *internal* folder (`/data/user/0/<package>/files`), not from
`/sdcard/Android/data/...`: the import unpacks a driver straight there.

## How it loads

A Turnip build is an Android hardware module (it exports `HMI`), not a Vulkan loader: surfaces and swapchains come from
the system's `libvulkan.so`. The port therefore loads it the way Android emulators do, with
[libadrenotools](https://github.com/bylaws/libadrenotools) (BSD-2-Clause, in `third_party/adrenotools` and
`third_party/linkernsbypass`):

- `adrenotools_open_libvulkan()` opens a private copy of the system's `libvulkan.so` in its own linker namespace. Its
  driver lookup is hooked to load the chosen `.so`, and the namespace can reach the platform libraries the driver needs
  (`libhardware.so` and others), which the app's own namespace cannot.
- The two hook libraries (`libhook_impl.so`, `libmain_hook.so`) are built with the APK (arm64 only), shipped as assets
  and unpacked by `MHGUActivity.unpackHooks()` into the internal folder. `MHGU_VK_HOOKDIR` tells the runtime where they
  are.
- `runtime/nvn/vulkan/ns_dlopen.cpp` makes that call. Where adrenotools is unavailable (the x86_64 emulator build), or
  if it fails, `runtime/nvn/vulkan/vk_driver.c` falls back to a plain `dlopen` of the file. It then takes
  `vkGetInstanceProcAddr`, or `vk_icdGetInstanceProcAddr` for a bare ICD.

The Android build compiles the renderer with `VK_NO_PROTOTYPES`. `runtime/nvn/vulkan/vk_globals.c` holds every Vulkan
entry point the renderer, VMA and FSR call as a function pointer. They are filled from the chosen driver: first without
an instance, then with the instance, then with the device. With a custom driver, the instance asks that driver for its
surface extensions, and the surface is made with that driver's `vkCreateAndroidSurfaceKHR`. SDL's Vulkan functions
belong to the system loader and would not see the chosen driver. ImGui's Vulkan backend gets the same loader.
Other platforms are unchanged: they still link the Vulkan loader directly.

`tools/vk_globals.py` writes `vk_globals.{h,c}`. Run it again after the renderer starts calling a new Vulkan function:
the Android build then fails with "use of undeclared identifier vk…".

```sh
python3 tools/vk_globals.py $ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include/vulkan
```

## Restarting

The driver is opened when the renderer starts, so a new choice needs a new process. After a choice, `ImportActivity`
starts `RestartActivity`, which runs in its own process (`:restart`). It ends the game's process, then starts the app
again. An `AlarmManager` restart was tried first, but Android delayed it by up to several seconds.

## Test builds

`APP_ID` changes the package name (and the log provider's authority), so a test build installs next to the release:

```sh
make PLATFORM=android ABI=arm64-v8a APP_ID=io.github.morerokk.mhgurecomp.test
```

## Limits

- The driver has to be built for the device's GPU and Android version. Turnip is for Adreno only. A wrong driver falls
  back to the system one - when it can't be opened, or, at the next start, when it opens and then fails (the startup
  guard above).
- adrenotools is arm64 only. The x86_64 build (the emulator) loads a driver with a plain `dlopen`, which only works for
  self-contained drivers.
- A driver that only offers Vulkan 1.1 takes the port's Vulkan 1.1 path (`MHGU_VK11`), where FSR 3.1 stays off.
