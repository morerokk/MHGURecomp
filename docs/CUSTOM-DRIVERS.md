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
   `drivers/<zip name>/` in the app's files folder.
3. Pick the driver in the same list. The app restarts on it.
4. **System driver (default)** goes back.

The log shows which driver is in use:

```
[vk] custom driver: /data/user/0/io.github.morerokk.mhgurecomp/files/drivers/TurnipZ-0.5.0/libvulkan_freedreno.so
[vk] gpu 0: Turnip Adreno (TM) 740 (api 1.4.363)
```

When the driver can't be used, the log gives the reason and the game starts on the system driver instead of failing:

```
[vk] driver /…/libvulkan_freedreno.so: … (using the system driver)
```

## Where the choice is kept

- `MHGU_VK_DRIVER=<absolute path>` in `env.txt`, in the app's files folder. The port reads that file into the
  environment before the renderer starts, and the Drivers screen writes this line.
- `vulkan_driver.txt` (one path) in the same folder: a hand-editable fallback, read only while `MHGU_VK_DRIVER` is
  empty.

Android only loads native libraries from the app's *internal* folder (`/data/user/0/<package>/files`), not from
`/sdcard/Android/data/...`. On every start, `MHGUActivity.syncDrivers()` therefore copies each imported driver into
`files/drivers/<name>/` there and points `MHGU_VK_DRIVER` at that copy.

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

- The driver has to be built for the device's GPU and Android version. Turnip is for Adreno only.
- adrenotools is arm64 only. The x86_64 build (the emulator) loads a driver with a plain `dlopen`, which only works for
  self-contained drivers.
- A driver that only offers Vulkan 1.1 takes the port's Vulkan 1.1 path (`MHGU_VK11`), where FSR 3.1 stays off.
