# libadrenotools (subset)

From https://github.com/bylaws/libadrenotools at commit `8fae8ce254dfc1344527e05301e43f37dea2df80` (BSD-2-Clause, see `LICENSE`), unchanged:

- `driver.cpp`, `include/adrenotools/{driver,priv}.h`: `adrenotools_open_libvulkan()`, linked into `libmain.so`.
- `hook/`: the two hook libraries the linker loads into the driver's namespace (`libhook_impl.so`,
  `libmain_hook.so`), built by the Makefile and shipped as APK assets.

BCn patching, file redirection and the GSL allocator hook are left out. `third_party/linkernsbypass` is its
`lib/linkernsbypass` submodule. How the port uses it: `docs/CUSTOM-DRIVERS.md`.
