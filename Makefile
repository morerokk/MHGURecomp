# MHGU Recomp build
# Windows: MSYS2 UCRT64 (clang, lld, make; see README.md). Linux: clang. macOS: Xcode's clang + make macos-deps.
#
#   make gen GAME=<folder with exefs/ and romfs/>   recompile the game code from your own dump into generated/
#   make -j4                                        build build/mhgurecomp(.exe) and the game code library, with its
#                                                   DLLs and the game files (build/data): start build/mhgurecomp.exe
# build/ holds only the game folder (what a player copies); the compiler's files go to obj/.
#   make PLATFORM=android ABI=arm64-v8a|x86_64      the Android APK instead (android/android.mk): build-android/
UNAME := $(shell uname -s)
ifneq ($(filter MINGW% MSYS% CYGWIN% Windows_NT,$(UNAME) $(OS)),)
PLATFORM := windows
else ifeq ($(UNAME),Darwin)
PLATFORM := darwin
else
PLATFORM := linux
endif
# macOS: the SDK of the selected developer tools (xcode-select), as tools/build_gamecode.py does. Plain clang asks xcrun
# with no --sdk, which can name a newer Command Line Tools SDK than the selected Xcode's linker reads ("tapi error:
# malformed file ... unknown architecture"). Exported, so the libraries' cmake builds and make_app.py use it too.
ifeq ($(PLATFORM),darwin)
export SDKROOT ?= $(shell /usr/bin/xcrun --sdk macosx --show-sdk-path)
endif
ANDROID  := $(filter android,$(PLATFORM))
ABI      ?= arm64-v8a

GAME     ?= ../mhgu/game
GEN      ?= generated
B        ?= $(if $(ANDROID),build-android,build)
O        ?= $(if $(ANDROID),obj-android/$(ABI),obj)
CC       := clang
CXX      := clang++
ifeq ($(PLATFORM)-$(shell uname -m),darwin-arm64)
GENARCH  ?= -mcpu=apple-m1    # Apple Silicon
else
# x86-64-v2: SSE4.2 + POPCNT (Nehalem / AMD FX or newer), so CPUs without AVX2 (Sandy / Ivy Bridge, FX) run the game
# too. x86-64-v3 (AVX2 + FMA) gave the game code 0.8% fewer instructions and no measurable speed-up on a Ryzen; the
# game's float maths is scalar and fused multiply-adds are off (-ffp-contract=off). Android: the ABI's baseline
# (arm64-v8a: ARMv8.0, x86_64: SSE4.2)
GENARCH  ?= $(if $(ANDROID),,-march=x86-64-v2)
endif
# -O2: 3 copies of quest 101 sharing one core of the 9800X3D drew 298 fps in all against 248 at -O1 (two A/B pairs,
# scratch-nonavx series_o2.sh); phones gain too, and the arm64 objects come out ~3 % smaller.
# Guest loads are plain C reads (cpu.h LD32...): a guest spin-wait on a flag without a barrier could be hoisted out of
# its loop, so a new hang that -O1 doesn't show points here first
GENFLAGS := -O2 -fno-strict-aliasing -ffp-contract=off -fno-math-errno -Wno-return-type -Wno-unused-label \
            -Wno-parentheses-equality -Wno-unused-value -fvisibility=hidden -Iruntime $(GENARCH)

GEN_SRC  := $(wildcard $(GEN)/main/*.c) $(wildcard $(GEN)/sdk/*.c)
GEN_OBJ  := $(patsubst $(GEN)/%.c,$(O)/gen/%.o,$(GEN_SRC)) $(O)/gen/tools/gamelib_entry.o
RT_SRC   := $(wildcard runtime/*.c) $(wildcard runtime/hle/*.c) $(wildcard runtime/services/*.c) $(wildcard runtime/net/*.c) \
            runtime/nvn/objects.c runtime/nvn/cmdbuf.c runtime/nvn/frame_report.c runtime/nvn/nvn_args.c runtime/nvn/tegra.c runtime/nvn/formats.c \
            runtime/nvn/backend_null.c runtime/nvn/astc.c runtime/nvn/bcn.c runtime/nvn/maxwell/translate.c $(wildcard runtime/nvn/vulkan/*.c) \
            runtime/platform/$(PLATFORM).c
# (simd_int.c / neon.c, helpers of the recompiled code, live in the executable: the game code library imports them,
# and runtime/interp.c uses them too)
RT_HDRS  := $(wildcard runtime/*.h) $(wildcard runtime/hle/*.h) $(wildcard runtime/net/*.h) $(wildcard runtime/platform/*.h) $(wildcard runtime/nvn/*.h) $(wildcard runtime/nvn/*/*.h) third_party/sgsr2/src/sgsr2_glsl.h

# FFmpeg (the game's movies, runtime/hle/movie.c): by default a small static build of a pinned FFmpeg release, made
# here from its source (downloaded once to third_party/ffmpeg/, checked against FFMPEG_SHA256) with only what the movies
# use: MP4 holding H.264 video and AAC audio. Nothing to install or ship (Linux distributions carry different FFmpeg
# versions, and an executable linked to one doesn't start with another), and no GPL parts: FFmpeg's LGPL 2.1 only.
# FFMPEG=system links the system's own avformat / avcodec / avutil instead.
# (macOS: the one tools/macos_deps.sh builds into $(DEPS), shipped in the app like SDL3 and shaderc)
ifeq ($(PLATFORM),darwin)
FFMPEG        ?= system
endif
FFMPEG        ?= bundled
FFMPEG_VER    := 9.0.2
FFMPEG_SHA256 := 8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e
FFMPEG_TAR    := third_party/ffmpeg/ffmpeg-$(FFMPEG_VER).tar.xz
FFMPEG_DIR    := $(O)/ffmpeg-$(FFMPEG_VER)
FFMPEG_LIBS   := $(addprefix $(FFMPEG_DIR)/lib/,libavformat.a libavcodec.a libavutil.a)
FFMPEG_CONF   := --disable-everything --disable-programs --disable-doc --disable-network --disable-autodetect \
                 --disable-debug --disable-avdevice --disable-avfilter --disable-swscale --disable-swresample \
                 --enable-static --disable-shared --enable-protocol=file --enable-demuxer=mov \
                 --enable-parser=h264,aac --enable-decoder=h264,aac
# (nasm: FFmpeg's assembly for x86; without it the plain C versions, fast enough for 960x540 movies)
FFMPEG_CONF   += $(if $(shell command -v nasm 2>/dev/null),,--disable-x86asm)
FFMPEG_CC      = $(CC)
ifeq ($(FFMPEG),system)
AV_LIBS  := -lavformat -lavcodec -lavutil
AV_DEPS  :=
else
AV_DEPS  := $(FFMPEG_LIBS)
AV_LIBS  :=
endif

# SDL3 and shaderc (Linux): by default static builds of pinned releases, made here from their sources like FFmpeg
# (downloaded once to third_party/, checked against their SHA-256), the versions MSYS2 has for the Windows build. Not
# every distribution has them (Ubuntu 24.04 / Linux Mint 22: no SDL3), and a distribution's own can need a newer glibc
# than GLIBC_MAX. SDL still loads X11, Wayland, libdecor, PipeWire / PulseAudio / ALSA, udev... from the system when
# it runs, as its shared library does. Needs cmake. SDL3=system / SHADERC=system link the system's libSDL3.so.0 /
# libshaderc_shared.so.1 instead. Windows: shaderc is MSYS2's DLL, bundled; SDL3 is built here too, as SDL3.dll beside
# the executable, because MSYS2's has no libusb: SDL talks to the Switch 2 controllers (Pro Controller, Joy-Con 2, NSO
# GameCube) over USB bulk transfers through libusb, without it they never show up. SDL loads libusb-1.0.dll (MSYS2's
# libusb, LGPL) when one is plugged in; bundle ships it. SDL3=system links MSYS2's SDL3.dll instead. (macOS: the
# libraries tools/macos_deps.sh builds into $(DEPS), shipped in the app.)
SDL3          ?= $(if $(filter darwin,$(PLATFORM)),system,bundled)
SHADERC       ?= $(if $(filter windows darwin,$(PLATFORM)),system,bundled)
SDL3_VER      := 3.4.18
SDL3_SHA256   := 9c75cf16330322c217dedd2e0609f1124f1b54b8633e763467b4684d0f4334a3
SDL3_TAR      := third_party/sdl3/SDL3-$(SDL3_VER).tar.gz
SDL3_DIR      := $(O)/sdl3-$(SDL3_VER)
ifeq ($(PLATFORM),windows)
SDL3_CONF     := -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF
SDL3_NEED     := HIDAPI HIDAPI_LIBUSB HIDAPI_LIBUSB_SHARED
else
SDL3_CONF     := -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST_LIBRARY=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF
# (what a player's desktop needs: the configure must find these, or SDL would quietly build without them; libusb:
# the Switch 2 controllers, as on Windows - SDL loads libusb-1.0.so.0 from the system when one is plugged in)
SDL3_NEED     := X11 WAYLAND WAYLAND_LIBDECOR PIPEWIRE PULSEAUDIO ALSA HIDAPI HIDAPI_LIBUSB HIDAPI_LIBUSB_SHARED \
                 LIBUDEV DBUS
endif
# shaderc with the glslang and SPIRV-Tools / SPIRV-Headers releases it was released with, in one static library
SHADERC_VER   := 2026.4
GLSLANG_VER   := 16.6.0
SPIRV_VER     := 1.4.363.0
SHADERC_PARTS := shaderc-$(SHADERC_VER) glslang-$(GLSLANG_VER) SPIRV-Tools-$(SPIRV_VER) SPIRV-Headers-$(SPIRV_VER)
SHADERC_TARS  := $(patsubst %,third_party/shaderc/%.tar.gz,$(SHADERC_PARTS))
SHADERC_DIR   := $(O)/shaderc-$(SHADERC_VER)
SHADERC_CONF  := -DSHADERC_SKIP_TESTS=ON -DSHADERC_SKIP_EXAMPLES=ON -DSHADERC_SKIP_COPYRIGHT_CHECK=ON \
                 -DSPIRV_SKIP_EXECUTABLES=ON -DSPIRV_SKIP_TESTS=ON -DSPIRV_WERROR=OFF -DSPIRV_TOOLS_BUILD_STATIC=ON \
                 -DENABLE_GLSLANG_BINARIES=OFF -DGLSLANG_TESTS=OFF
# (MAKEFLAGS=: cmake's own make runs on its own, not in this one's jobs)
CMAKE_BUILD   = cd $(1) && MAKEFLAGS= cmake -S src -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=$(CC) \
                    -DCMAKE_CXX_COMPILER=$(CXX) -DCMAKE_POSITION_INDEPENDENT_CODE=ON $(2) > configure.log 2>&1 \
                    || { tail -20 configure.log; exit 1; }; \
                MAKEFLAGS= cmake --build build --parallel $$(nproc) $(3) > build.log 2>&1 || { tail -30 build.log; exit 1; }
ifeq ($(SDL3),system)
SDL_DEPS :=
SDL_LIBS := -lSDL3
else ifeq ($(PLATFORM),windows)
SDL_DEPS := $(SDL3_DIR)/lib/libSDL3.dll.a
SDL_LIBS := -L$(SDL3_DIR)/lib -lSDL3
else
SDL_DEPS := $(SDL3_DIR)/lib/libSDL3.a
SDL_LIBS := $(SDL_DEPS) -pthread -lm
endif
ifeq ($(SHADERC),system)
SHADERC_DEPS :=
SHADERC_LIBS := -lshaderc_shared
else
SHADERC_DEPS := $(SHADERC_DIR)/lib/libshaderc_combined.a
SHADERC_LIBS := $(SHADERC_DEPS)
endif
# zstd (runtime/net/room.c: suyu-family rooms compress every game packet): Windows links MSYS2's static libzstd; Linux
# and Android a static build of a pinned release, compiled here from its source like FFmpeg (the NDK has no zstd, and on
# Linux the programs need nothing more than before). ZSTD=system links the system's libzstd instead.
ZSTD          ?= $(if $(filter windows,$(PLATFORM)),system,bundled)
ZSTD_VER      := 1.5.7
ZSTD_SHA256   := eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3
ZSTD_TAR      := third_party/zstd/zstd-$(ZSTD_VER).tar.gz
ZSTD_DIR      := $(O)/zstd-$(ZSTD_VER)
ZSTD_FLAGS    := -O2 -fPIC -DZSTD_DISABLE_ASM -DZSTD_LEGACY_SUPPORT=0 -DZSTD_NO_TRACE -DXXH_NAMESPACE=ZSTD_
ZSTD_AR        = $(if $(ANDROID),$(LLVM)/llvm-ar,ar)
ifeq ($(ZSTD),system)
ZSTD_DEPS :=
ZSTD_LIBS := -lzstd
else
ZSTD_DEPS := $(ZSTD_DIR)/lib/libzstd.a
ZSTD_LIBS := $(ZSTD_DEPS)
endif
# the libraries' headers, for everything compiled here (the stamps: built before anything includes them)
LIB_INC    := $(if $(SDL_DEPS),-I$(SDL3_DIR)/include $(if $(filter linux,$(PLATFORM)),-DMHGU_SDL_BUNDLED)) $(if $(SHADERC_DEPS),-I$(SHADERC_DIR)/include) \
              $(if $(ZSTD_DEPS),-I$(ZSTD_DIR)/include)
LIB_STAMPS := $(if $(SDL_DEPS),$(SDL3_DIR)/.built) $(if $(SHADERC_DEPS),$(SHADERC_DIR)/.built) $(if $(ZSTD_DEPS),$(ZSTD_DIR)/.built)

ifeq ($(PLATFORM),windows)
EXE      := $(B)/mhgurecomp.exe
OSFLAGS  := -D_FILE_OFFSET_BITS=64 -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_CRT_RAND_S -D_POSIX_THREAD_SAFE_FUNCTIONS
GENFLAGS += -D_FILE_OFFSET_BITS=64
# (the GCC runtime - libstdc++, libgcc, winpthreads - linked in: three DLLs fewer to ship, and their licenses ask no
# more than their notices then; build/licenses has those)
LDFLAGS  := -fuse-ld=lld -Wl,--stack,268435456 $(SDL_LIBS) $(AV_LIBS) -lvulkan-1 $(SHADERC_LIBS) -lwinmm -lversion -lole32 -lshell32 -luuid -lws2_32 \
            -lbcrypt -static-libgcc -static-libstdc++ -Wl,-Bstatic -lwinpthread $(ZSTD_LIBS) -lz -Wl,-Bdynamic \
            -Wl,--export-all-symbols -Wl,--out-implib,$(O)/mhgurecomp.dll.a
GAMELIB  := $(B)/mhgugame.dll
GAMELIB_LDFLAGS := -shared -fuse-ld=lld -static-libgcc $(O)/mhgurecomp.dll.a
UPDATER  := $(B)/mhgurecomp-updater.exe
# (a window program; zlib linked in, WinHTTP is Windows')
UPD_LDFLAGS := -fuse-ld=lld -mwindows $(SDL_LIBS) -lwinhttp -Wl,-Bstatic -lz -Wl,-Bdynamic -static-libgcc
# the executables' icons (extras/icon/mhgurecomp.rc, mhgurecomp-updater.rc); llvm-windres comes with MSYS2's llvm-tools,
# which not every setup has: binutils' windres makes them too
WINDRES  ?= $(if $(shell command -v llvm-windres 2>/dev/null),llvm-windres,windres)
ICON_RES := $(O)/icon.res.o
UPD_ICON_RES := $(O)/updater-icon.res.o
else ifeq ($(PLATFORM),darwin)
# Built for macOS $(MACOS_MIN) and newer, against SDL3, ffmpeg, shaderc and the Vulkan loader that tools/macos_deps.sh
# built for it in $(DEPS) (make macos-deps; Homebrew's load only on the macOS they were installed on). From Homebrew:
# vulkan-headers and molten-vk (README.md); VMA in third_party/vk_mem_alloc
BREW     ?= $(shell brew --prefix 2>/dev/null || echo /opt/homebrew)
DEPS     ?= third_party/macos-deps
MACOS_MIN ?= 13.0
ifeq ($(wildcard $(DEPS)/lib/libSDL3.dylib),)
ifeq ($(filter macos-deps gen clean test-lift,$(MAKECMDGOALS)),)
$(error no libraries in $(DEPS): make macos-deps first (README.md, macOS))
endif
endif
EXE      := $(B)/mhgurecomp
MINFLAG  := -mmacosx-version-min=$(MACOS_MIN)
OSFLAGS  := -I$(DEPS)/include -I$(BREW)/opt/vulkan-headers/include $(MINFLAG)
GENFLAGS += -fPIC $(MINFLAG)
# (the bundled zstd, a static library linked into the executable: built for the same macOS)
ZSTD_FLAGS += $(MINFLAG)
# (the rpath: build/mhgurecomp runs from there; make_app replaces it with the app's Frameworks folder)
LDFLAGS  := -L$(DEPS)/lib -Wl,-rpath,$(abspath $(DEPS)/lib) $(MINFLAG) -rdynamic -lSDL3 $(AV_LIBS) \
            -lvulkan -lshaderc_shared $(ZSTD_LIBS) -lz -lpthread -lm -framework Cocoa -framework Metal -framework MetalFX
# (the Settings menu and window; building the game code on a player's Mac; MetalFX upscaling)
RT_OBJC  := runtime/platform/darwin_menu.m runtime/platform/darwin_settings.m runtime/platform/darwin_gamecode.m \
            runtime/nvn/vulkan/metalfx.m
GAMELIB  := $(B)/mhgugame.dylib
# (a Mach-O bundle: the game code's imports of runtime functions resolve against the executable at link time)
GAMELIB_LDFLAGS := -bundle -bundle_loader $(EXE) $(MINFLAG)
# (make test-settings / test-settings-panel: SDL from $(DEPS))
TEST_LDFLAGS := -L$(DEPS)/lib -Wl,-rpath,$(abspath $(DEPS)/lib)
else ifeq ($(PLATFORM),android)
include android/android.mk
else
EXE      := $(B)/mhgurecomp
OSFLAGS  :=
GENFLAGS += -fPIC
RT_SRC   += runtime/platform/linux_glibc.c $(if $(SDL_DEPS),runtime/platform/linux_sdl.c)
FFMPEG_CONF += --enable-pic
# (--exclude-libs: the static libraries linked in - SDL3, shaderc with glslang, FFmpeg - stay inside; only the runtime's
# own functions are exported, for the game code library. A Vulkan layer or overlay with its own glslang or SDL then
# doesn't bind to ours, as happened with ImGui: see IMGUIFLAGS.)
LDFLAGS  := -fuse-ld=lld -rdynamic -Wl,--exclude-libs,ALL $(SDL_LIBS) $(AV_LIBS) -lvulkan $(SHADERC_LIBS) $(ZSTD_LIBS) -lz -lpthread -ldl -lm
# The programs start with glibc GLIBC_MAX or later (Ubuntu 24.04, Linux Mint 22, Debian 13, SteamOS): calls to the
# functions newer glibc versions gave a new symbol version go to the old one (runtime/platform/linux_glibc.c), and the
# link checks that nothing newer is left.
GLIBC_MAX  := 2.39
GLIBC_WRAP := sqrtf acosf asinf atan2f log10f sinh cosh
GLIBC_WRAP_FLAGS := $(foreach f,$(GLIBC_WRAP),-Wl,--wrap=$(f))
LDFLAGS  += $(GLIBC_WRAP_FLAGS)
GAMELIB  := $(B)/mhgugame.so
GAMELIB_LDFLAGS := -shared -fuse-ld=lld
UPDATER  := $(B)/mhgurecomp-updater
# (libcurl: opened at run time, updater/http.c; -lm for runtime/platform/linux_glibc.c: SDL_LIBS has it only with
# the bundled SDL3)
UPD_LDFLAGS := -fuse-ld=lld $(SDL_LIBS) -lz -ldl -lm $(GLIBC_WRAP_FLAGS)
endif

# GAMELIB_ID: what the game code library is compiled against. A library with another id is refused at startup.
GAMELIB_SRCS := tools/gen.py tools/lifter.py tools/neon.py tools/nso.py tools/gamelib_entry.c \
                runtime/hle/hle_symbols.txt runtime/cpu.h runtime/vfp.h runtime/neon_rt.h runtime/gamelib.h
GAMELIB_ID := $(shell (cat $(GAMELIB_SRCS); echo '$(GENFLAGS)') | sha256sum | cut -c1-16)
# GEN_ID: what decides the code in generated/. make gen records it there and make dist refuses a release without a match:
# neither make nor the game notices stale game code, GAMELIB_ID hashes the sources above and not what they generated.
# (Line endings ignored: Windows and WSL builds share one generated/.)
GEN_SRCS := tools/gen.py tools/lifter.py tools/neon.py tools/nso.py runtime/hle/hle_symbols.txt
GEN_ID    = $(shell cat $(GEN_SRCS) | tr -d '\r' | sha256sum | cut -c1-16)
ifneq ($(filter dist,$(MAKECMDGOALS)),)
ifneq ($(shell cat $(GEN)/gen.id 2>/dev/null),$(GEN_ID))
$(error dist: $(GEN)/ was not made from the current $(GEN_SRCS): run make gen GAME=<the game files> first)
endif
endif
# VERSION: this build's release (git describe: 0.10.3 on a release's tag, 0.10.3-4-gabc1234 after it), in the log and
# the updater's (updater/updater.c: only a build of exactly a release updates itself). make dist VERSION=0.10.4 for a
# release built before its tag is made.
VERSION ?= $(shell git describe --tags 2>/dev/null || echo unknown)

RT_OBJ   = $(patsubst runtime/%.c,$(O)/rt/%.o,$(RT_SRC)) $(patsubst runtime/%.m,$(O)/rt/%.o,$(RT_OBJC)) $(RYUSRV_OBJ) $(RT_CXX) \
           $(O)/rt/overlay.o $(O)/rt/settings_panel.o $(O)/rt/binding_view.o $(IMGUI_OBJ) $(O)/updater/sha256.o $(ICON_RES) $(ENET_OBJ)
# The Ryujinx LDN server this game can run itself (runtime/net/ryusrv/: C++)
RYUSRV_OBJ := $(patsubst runtime/net/ryusrv/%.cpp,$(O)/rt/net/ryusrv/%.o,$(wildcard runtime/net/ryusrv/*.cpp))
$(O)/rt/net/ryusrv/%.o: runtime/net/ryusrv/%.cpp $(wildcard runtime/net/ryusrv/*.h) runtime/net/ryusrv.h
	@mkdir -p $(dir $@)
	$(CXX) -std=c++20 -O2 -g -Wall -Iruntime/net/ryusrv/shim -Iruntime/net/ryusrv $(if $(filter windows,$(PLATFORM)),-D_WIN32_WINNT=0x0A00) $(MINFLAG) -c $< -o $@
# ENet 1.3.18 (third_party/enet, MIT): the reliable UDP of suyu-family emulators' multiplayer rooms (runtime/net/room.c)
ENET      := third_party/enet
ENET_SRC  := $(addprefix $(ENET)/,callbacks.c compress.c host.c list.c packet.c peer.c protocol.c) \
             $(ENET)/$(if $(filter windows,$(PLATFORM)),win32.c,unix.c)
ENET_OBJ  := $(patsubst $(ENET)/%.c,$(O)/enet/%.o,$(ENET_SRC))
ENETFLAGS := -O2 -g -w -I$(ENET)/include $(MINFLAG) $(if $(filter windows,$(PLATFORM)),,-DHAS_FCNTL -DHAS_POLL -DHAS_GETADDRINFO -DHAS_GETNAMEINFO -DHAS_INET_PTON -DHAS_INET_NTOP -DHAS_MSGHDR_FLAGS -DHAS_SOCKLEN_T)
$(O)/enet/%.o: $(ENET)/%.c $(ENET)/include/enet/enet.h
	@mkdir -p $(dir $@)
	$(CC) $(ENETFLAGS) -c $< -o $@
# (updater/sha256.c: runtime/net/ldn.c hashes the matchmaking key with it)
# Dear ImGui with cimgui's C API (third_party/cimgui: Forge plugins' ImGui, runtime/forge_imgui.c, overlay.cpp)
IMGUI    := third_party/cimgui
IMGUI_SRC := $(IMGUI)/cimgui.cpp $(addprefix $(IMGUI)/imgui/,imgui.cpp imgui_draw.cpp imgui_tables.cpp imgui_widgets.cpp imgui_demo.cpp)
IMGUI_SRC += $(if $(filter 1,$(NULL_GPU)),,$(IMGUI)/imgui/backends/imgui_impl_vulkan.cpp)
IMGUI_OBJ := $(patsubst $(IMGUI)/%.cpp,$(O)/imgui/%.o,$(IMGUI_SRC))
# (-fvisibility=hidden: without it the executable exports Dear ImGui's C++ symbols, and an overlay that links the
# system ImGui (MangoHud -> libimgui.so.1) binds its HUD's calls into ours: its 1.91 ImFontAtlas handed to our 1.92
# code crashes at swap-chain creation. Our own code and the Forge plugins' ImGui thunks bind inside the executable.)
IMGUIFLAGS := -std=gnu++17 -O2 -g -fvisibility=hidden -DCIMGUI_NO_EXPORT -I$(IMGUI) -I$(IMGUI)/imgui $(LIB_INC) $(IMGUI_VK)
# (vendored VulkanMemoryAllocator fallback: -I on a missing dir is ignored, so MSYS2 builds
# with the system vulkan-memory-allocator package are unaffected)
RTFLAGS  := -O2 -g -fno-strict-aliasing -Wall -Wno-unused-function -Iruntime -Ithird_party/vk_mem_alloc -I$(IMGUI) -Ithird_party/enet/include -Ithird_party/sgsr2/src $(OSFLAGS) $(LIB_INC) $(VK_DEFS)
# FSR 3.1 temporal upscaler (runtime/nvn/vulkan/fsr.c): third_party/fsr-vulkan = AMD FidelityFX SDK 1.1.4's FSR 3.1.4
# upscaler (host scheduler, Vulkan backend, its GLSL) + a portable C wrapper, all MIT. No AMD binaries: the shaders are
# compiled with shaderc from the embedded GLSL when first used (src/ffx_fsr3_shaderblobs.cpp), linked into the executable.
FSR      := third_party/fsr-vulkan
FFX      := $(FSR)/upstream/ffx-1.1.4/sdk
FSR_SRC  := $(FSR)/src/ffx_vk_portable.c $(FSR)/src/ffx_vk_fsr3_portable.cpp $(FSR)/src/ffx_fsr3_shaderblobs.cpp \
            $(FSR)/src/ffx_fsr3_glsl.c \
            $(addprefix $(FFX)/src/,shared/ffx_assert.cpp shared/ffx_message.cpp shared/ffx_object_management.cpp \
              shared/ffx_breadcrumbs_list.cpp components/fsr3upscaler/ffx_fsr3upscaler.cpp backends/vk/ffx_vk.cpp \
              backends/shared/ffx_shader_blobs.cpp)
FSR_OBJ  := $(patsubst $(FSR)/%,$(O)/fsr/%.o,$(FSR_SRC))
FSRFLAGS := -O2 -w $(VK_DEFS) -DFFX_VK_PORTABLE_HAS_FSR3_UPSCALER=1 -DFFX_FSR3UPSCALER=1 -DDISABLE_FFX_DEBUG_BREAK=1 $(OSFLAGS) $(LIB_INC) \
            -I$(FSR)/include -I$(FFX)/include -I$(FFX)/src/shared -I$(FFX)/src/components -I$(FFX)/src/backends/shared \
            -I$(FFX)/src/backends/shared/blob_accessors
# the GLSL embedded by ffx_fsr3_glsl.c (assembler .incbin, paths relative to the directory make runs in)
FFX_GPU  := $(FFX)/include/FidelityFX/gpu
FFX_PASS := $(FFX)/src/backends/vk/shaders/fsr3upscaler
$(O)/fsr/src/ffx_fsr3_glsl.c.o: FSRFLAGS += -DFFX_GPU_DIR='"$(FFX_GPU)"' -DFFX_PASS_DIR='"$(FFX_PASS)"'
$(O)/fsr/src/ffx_fsr3_glsl.c.o: $(wildcard $(FFX_GPU)/*.h $(FFX_GPU)/*/*.h $(FFX_PASS)/*.glsl)
RTFLAGS  += -I$(FSR)/include
# SGSR 2 (runtime/nvn/vulkan/sgsr2.c): Qualcomm's BSD-3-Clause 2-pass fragment GLSL, embedded with .incbin and compiled
# with shaderc at run time like the renderer's other shaders. No binaries are shipped.
SGSR2    := third_party/sgsr2
SGSR2_GLSL := $(SGSR2)/glsl
.DEFAULT_GOAL := all
# NULL_GPU=1: no renderer (runtime/nvn/backend_null.c: the game runs, nothing is drawn)
ifeq ($(NULL_GPU),1)
RTFLAGS  += -DMHGU_NULL_BACKEND
RT_SRC   := $(filter-out runtime/nvn/vulkan/%,$(RT_SRC))
RT_OBJC  := $(filter-out runtime/nvn/vulkan/%,$(RT_OBJC))
RT_CXX   :=
else
RT_CXX   := $(O)/rt/nvn/vulkan/vma.o $(FSR_OBJ) $(O)/sgsr2/src/sgsr2_glsl.o
ifeq ($(PLATFORM),android)
# opening a custom driver in a linker namespace (runtime/nvn/vulkan/ns_dlopen.cpp; arm64 only, a stub elsewhere)
RT_CXX   += $(O)/rt/nvn/vulkan/ns_dlopen.o $(if $(filter arm64-v8a,$(ABI)),$(O)/linkernsbypass/android_linker_ns.o $(O)/linkernsbypass/elf_soname_patcher.o $(O)/adrenotools/driver.o)
endif
endif

all: $(EXE) $(if $(GEN_SRC),$(GAMELIB)) $(UPDATER) $(if $(filter windows,$(PLATFORM)),bundle) \
     $(if $(ANDROID),apk,data licenses pipelist cjkfont)

# Host-only INI/settings regression test: no game dump or generated code required.
.PHONY: test-settings
test-settings: $(LIB_STAMPS)
	@mkdir -p $(O)/settings-test
	$(CC) $(RTFLAGS) tests/test_settings.c runtime/config.c runtime/log.c runtime/config_store.c $(TEST_LDFLAGS) $(SDL_LIBS) -lm -o $(O)/settings-test/test-settings$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-settings$(if $(filter windows,$(PLATFORM)),.exe) $(O)/settings-test/settings.ini

# Host-only test of the SGSR 2 uniform layout and motion conversion (no game dump or Vulkan headers).
.PHONY: test-sgsr2
test-sgsr2:
	@mkdir -p $(O)/settings-test
	$(CC) -std=c11 -O2 -Iruntime tests/test_sgsr2.c -lm -o $(O)/settings-test/test-sgsr2$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-sgsr2$(if $(filter windows,$(PLATFORM)),.exe)

# Host-only test of game-action rebinding (runtime/actions.c): ini, sampling, and the golden property of the defaults.
.PHONY: test-actions
test-actions: $(LIB_STAMPS)
	@mkdir -p $(O)/settings-test
	$(CC) $(RTFLAGS) tests/test_actions.c runtime/actions.c runtime/config.c runtime/log.c runtime/config_store.c $(TEST_LDFLAGS) $(SDL_LIBS) -lm -o $(O)/settings-test/test-actions$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-actions$(if $(filter windows,$(PLATFORM)),.exe)

# Host-only test of the custom-driver startup guard (runtime/nvn/vulkan/driver_recovery.c): the marker written before a
# chosen driver is opened, and what the next start makes of it - recovery from a driver that died, the choice cleared
# without losing the other settings, the legacy file, no fallback loop, a system start arming nothing. No device, no
# Vulkan, no game files.
.PHONY: test-driver-recovery
test-driver-recovery:
	@rm -rf $(O)/driver-recovery-test && mkdir -p $(O)/driver-recovery-test
	$(CC) -std=c11 -O2 -Wall -Iruntime/nvn/vulkan tests/test_driver_recovery.c runtime/nvn/vulkan/driver_recovery.c -o $(O)/driver-recovery-test/test-driver-recovery$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/driver-recovery-test/test-driver-recovery$(if $(filter windows,$(PLATFORM)),.exe) $(O)/driver-recovery-test

# Engine modules (docs/ENGINE-MODULES.md). example-engine-module builds the example into the folder layout engine_modules/
# expects; test-engine-modules builds the loader (runtime/engine_module.c) into a host program and checks it against test
# modules - one that loads, and the ways one can fail - without the game files.
ENGMOD_EXT  := $(if $(filter windows,$(PLATFORM)),dll,$(if $(filter darwin,$(PLATFORM)),dylib,so))
ENGMOD_CC   := $(CC) -O2 -Wall -fPIC -shared $(if $(filter darwin,$(PLATFORM)),$(MINFLAG),-fuse-ld=lld)
ENGMOD_TEST := $(O)/engine-module-test
ENGMOD_SRC  := extras/example-engine-module/example_engine_module.c
.PHONY: example-engine-module test-engine-modules
example-engine-module:
	@mkdir -p $(ENGMOD_TEST)/engine_modules/example
	$(ENGMOD_CC) $(ENGMOD_SRC) -o $(ENGMOD_TEST)/engine_modules/example/example.$(ENGMOD_EXT)
	@echo "built $(ENGMOD_TEST)/engine_modules/example: copy the folder to engine_modules/ and add the line 'example' to engine_modules/enabled.txt"

test-engine-modules: $(LIB_STAMPS)
	@rm -rf $(ENGMOD_TEST)/t && mkdir -p $(ENGMOD_TEST)/t/good $(ENGMOD_TEST)/t/hidden $(ENGMOD_TEST)/t/badapi $(ENGMOD_TEST)/t/noapi $(ENGMOD_TEST)/t/declines $(ENGMOD_TEST)/t/notamodule
	$(ENGMOD_CC) $(ENGMOD_SRC) -o $(ENGMOD_TEST)/t/good/good.$(ENGMOD_EXT)
	cp $(ENGMOD_TEST)/t/good/good.$(ENGMOD_EXT) $(ENGMOD_TEST)/t/hidden/hidden.$(ENGMOD_EXT)
	$(ENGMOD_CC) -DEXAMPLE_API=99 $(ENGMOD_SRC) -o $(ENGMOD_TEST)/t/badapi/badapi.$(ENGMOD_EXT)
	$(ENGMOD_CC) -DEXAMPLE_NO_API $(ENGMOD_SRC) -o $(ENGMOD_TEST)/t/noapi/noapi.$(ENGMOD_EXT)
	$(ENGMOD_CC) -DEXAMPLE_DECLINE $(ENGMOD_SRC) -o $(ENGMOD_TEST)/t/declines/declines.$(ENGMOD_EXT)
	printf 'int unrelated;\n' > $(ENGMOD_TEST)/t/notamodule.c
	$(ENGMOD_CC) $(ENGMOD_TEST)/t/notamodule.c -o $(ENGMOD_TEST)/t/notamodule/notamodule.$(ENGMOD_EXT)
	printf '\357\273\277good\n# the loader test\n  badapi  \nnoapi\ndeclines\nnotamodule\nnosuch\n../evil\ngood\n' > $(ENGMOD_TEST)/t/enabled.txt
	$(CC) $(RTFLAGS) tests/test_engine_module.c runtime/engine_module.c runtime/config.c runtime/log.c runtime/config_store.c $(TEST_LDFLAGS) $(SDL_LIBS) -lm -o $(ENGMOD_TEST)/test-engine-module$(if $(filter windows,$(PLATFORM)),.exe)
	MHGU_ENGINE_MODULES_DIR=$(ENGMOD_TEST)/t $(ENGMOD_TEST)/test-engine-module$(if $(filter windows,$(PLATFORM)),.exe) > $(ENGMOD_TEST)/t/out.txt 2>&1 || { cat $(ENGMOD_TEST)/t/out.txt; exit 1; }
	@cat $(ENGMOD_TEST)/t/out.txt
	@for want in 'good: starting' 'good: loaded (Example' '\[example\] port test-version' 'badapi: built for engine module API 99' \
	             'noapi: no mhgu_engine_module_api' 'declines: the module declined' 'notamodule: no mhgu_engine_module_api' \
	             'nosuch: no such folder' '"../evil" is not a folder name' 'engine modules loaded .*: Example' '\[example\] shutdown'; do \
	    grep -q "$$want" $(ENGMOD_TEST)/t/out.txt || { echo "missing in the log: $$want"; exit 1; }; done
	@! grep -q 'hidden' $(ENGMOD_TEST)/t/out.txt || { echo "a module enabled.txt does not list was loaded"; exit 1; }
	@! grep -Eq 'folder .*/(badapi|noapi)' $(ENGMOD_TEST)/t/out.txt || { echo "the entry of a refused module was called"; exit 1; }
	@test "$$(grep -c 'good: loaded' $(ENGMOD_TEST)/t/out.txt)" = 1 || { echo "good loaded twice"; exit 1; }
	@echo "test-engine-modules: OK"

# Host-only test of the cheats folder being read again: no game dump or generated code required.
.PHONY: test-cheats
test-cheats: $(LIB_STAMPS)
	@mkdir -p $(O)/settings-test
	$(CC) $(RTFLAGS) tests/test_cheats.c runtime/cheats.c runtime/log.c -lpthread -o $(O)/settings-test/test-cheats$(if $(filter windows,$(PLATFORM)),.exe)
	cd $(O)/settings-test && ./test-cheats$(if $(filter windows,$(PLATFORM)),.exe)

# Host-only test of the mod list's bytes (runtime/net/modlist.c: what the games tell each other in a hub)
.PHONY: test-modlist
test-modlist:
	@mkdir -p $(O)/settings-test
	$(CC) $(RTFLAGS) tests/test_modlist.c runtime/net/modlist.c -o $(O)/settings-test/test-modlist$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-modlist$(if $(filter windows,$(PLATFORM)),.exe)

$(O)/gen/%.o: $(GEN)/%.c runtime/cpu.h runtime/vfp.h runtime/neon_rt.h $(O)/genflags.id
	@mkdir -p $(dir $@)
	@$(CC) $(GENFLAGS) -c $< -o $@

# GENFLAGS as a file, rewritten only when they change (another GENARCH): the game code then compiles again, or objects
# built for AVX2 would sit in a library whose CPU check (gamelib_entry.c, rebuilt) says SSE4.2 is enough
$(O)/genflags.id: FORCE
	@mkdir -p $(O); [ "$$(cat $@ 2>/dev/null)" = '$(GENFLAGS)' ] || echo '$(GENFLAGS)' > $@


# the id as a file, rewritten only when it changes: both sides of the library interface rebuild together
$(O)/gamelib.id: FORCE
	@mkdir -p $(O); [ "$$(cat $@ 2>/dev/null)" = '$(GAMELIB_ID)' ] || echo '$(GAMELIB_ID)' > $@

$(O)/gen/tools/gamelib_entry.o: tools/gamelib_entry.c $(O)/gamelib.id
	@mkdir -p $(dir $@)
	$(CC) $(GENFLAGS) -DGAMELIB_ID='"$(GAMELIB_ID)"' -c $< -o $@
$(O)/rt/gamelib.o: $(O)/gamelib.id
$(O)/rt/gamelib.o: RTFLAGS += -DGAMELIB_ID='"$(GAMELIB_ID)"'
$(O)/version.id: FORCE
	@mkdir -p $(O); [ "$$(cat $@ 2>/dev/null)" = '$(VERSION)' ] || echo '$(VERSION)' > $@
$(O)/rt/ui.o: extras/icon/mhgurecomp-128.png
$(O)/rt/main.o: $(O)/version.id
$(O)/rt/main.o: RTFLAGS += -DMHGU_VERSION='"$(VERSION)"'
$(O)/rt/settings_panel.o: $(O)/version.id
$(O)/imgui/imgui/backends/imgui_impl_vulkan.o: IMGUI_VK_INC :=
$(O)/rt/settings_panel.o: IMGUIFLAGS += -DMHGU_VERSION='"$(VERSION)"'

# SHADER_ID / PIPELINE_ID: what the shader caches go with (runtime/nvn/vulkan/exec.c): cache/programs.bin and
# warmed.bin with the translator, pipelines.bin with the pipeline code too. An update that leaves them alone keeps the
# caches (they were tied to the executable: every build started them over).
SHADER_SRCS := $(wildcard runtime/nvn/maxwell/*.c runtime/nvn/maxwell/*.h) runtime/nvn/vulkan/shaders.c runtime/nvn/vulkan/shaders.h
SHADER_ID   := $(shell cat $(SHADER_SRCS) | tr -d '\r' | sha256sum | cut -c1-16)
PIPELINE_ID := $(shell cat $(SHADER_SRCS) runtime/nvn/vulkan/exec.c runtime/nvn/vulkan/vk.h | tr -d '\r' | sha256sum | cut -c1-16)
$(O)/shader.id: FORCE
	@mkdir -p $(O); [ "$$(cat $@ 2>/dev/null)" = '$(SHADER_ID) $(PIPELINE_ID)' ] || echo '$(SHADER_ID) $(PIPELINE_ID)' > $@
$(O)/rt/nvn/vulkan/exec.o: $(O)/shader.id
$(O)/rt/nvn/vulkan/exec.o: RTFLAGS += -DSHADER_ID='"$(SHADER_ID)"' -DPIPELINE_ID='"$(PIPELINE_ID)"'

$(O)/rt/%.o: runtime/%.c $(RT_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(RTFLAGS) -c $< -o $@

$(O)/rt/%.o: runtime/%.m $(RT_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(RTFLAGS) -fobjc-arc -c $< -o $@

$(O)/rt/forge_imgui.o: runtime/forge_imgui_thunks.inc $(IMGUI)/cimgui.h
$(O)/rt/forge_imgui.o: RTFLAGS += -DCIMGUI_NO_EXPORT -Wno-unused-variable

$(O)/rt/overlay.o: runtime/overlay.cpp runtime/overlay.h runtime/forge.h $(IMGUI)/imgui/imconfig.h $(IMGUI)/imgui/imstb_truetype.h
	@mkdir -p $(dir $@)
	$(CXX) $(IMGUIFLAGS) $(IMGUI_VK_INC) $(if $(filter 1,$(NULL_GPU)),-DMHGU_NULL_BACKEND) -Wall -Iruntime $(OSFLAGS) -c $< -o $@

$(O)/rt/settings_panel.o: runtime/settings_panel.cpp runtime/settings_panel.h runtime/modorder.h runtime/config.h runtime/settings_locale.h runtime/settings_icons.h runtime/app_actions.h runtime/overlay.h runtime/net/net.h $(IMGUI)/imgui/imconfig.h
	@mkdir -p $(dir $@)
	$(CXX) $(IMGUIFLAGS) $(IMGUI_VK_INC) -Wall -Iruntime $(OSFLAGS) -c $< -o $@

$(O)/rt/binding_view.o: runtime/binding_view.cpp runtime/binding_view.h runtime/config.h runtime/keymap.h $(IMGUI)/imgui/imconfig.h
	@mkdir -p $(dir $@)
	$(CXX) $(IMGUIFLAGS) $(IMGUI_VK_INC) -Wall -Iruntime $(OSFLAGS) -c $< -o $@

$(O)/imgui/%.o: $(IMGUI)/%.cpp $(IMGUI)/imgui/imconfig.h $(IMGUI)/imgui/imstb_truetype.h
	@mkdir -p $(dir $@)
	$(CXX) $(IMGUIFLAGS) $(OSFLAGS) -w -c $< -o $@

$(O)/rt/nvn/vulkan/ns_dlopen.o: runtime/nvn/vulkan/ns_dlopen.cpp runtime/nvn/vulkan/ns_dlopen.h
	@mkdir -p $(dir $@)
	$(CXX) -O2 -Wall -Ithird_party/adrenotools/include -c $< -o $@

# libadrenotools (BSD-2, third_party/adrenotools): opens the system's libvulkan.so with the custom driver behind it. Its two
# hook libraries go into the APK as assets (android/apk.mk) and are unpacked into the app's folder, where the linker may load them.
ADRENO_INC := -Ithird_party/adrenotools -Ithird_party/adrenotools/include -Ithird_party/linkernsbypass
LNSB_OBJ   := $(O)/linkernsbypass/android_linker_ns.o $(O)/linkernsbypass/elf_soname_patcher.o
$(O)/adrenotools/driver.o: third_party/adrenotools/driver.cpp $(wildcard third_party/adrenotools/hook/*.h)
	@mkdir -p $(dir $@)
	$(CXX) -O2 -w $(ADRENO_INC) -c $< -o $@
$(O)/adrenotools/hook_impl.o: third_party/adrenotools/hook/hook_impl.cpp $(wildcard third_party/adrenotools/hook/*.h)
	@mkdir -p $(dir $@)
	$(CXX) -O2 -w -fvisibility=hidden $(ADRENO_INC) -c $< -o $@
$(O)/adrenotools/main_hook.o: third_party/adrenotools/hook/main_hook.c third_party/adrenotools/hook/hook_impl.h
	@mkdir -p $(dir $@)
	$(CC) -O2 -w -fvisibility=hidden -c $< -o $@
$(B)/hooks/libhook_impl.so: $(O)/adrenotools/hook_impl.o $(LNSB_OBJ)
	@mkdir -p $(dir $@)
	$(CXX) -shared -Wl,-soname,libhook_impl.so -Wl,-z,max-page-size=16384 -o $@ $^ -llog -ldl -static-libstdc++
$(B)/hooks/libmain_hook.so: $(O)/adrenotools/main_hook.o $(B)/hooks/libhook_impl.so
	$(CXX) -shared -Wl,-soname,libmain_hook.so -Wl,-z,global -Wl,-z,max-page-size=16384 -o $@ $(O)/adrenotools/main_hook.o -L$(B)/hooks -lhook_impl -static-libstdc++

$(O)/linkernsbypass/%.o: third_party/linkernsbypass/%.cpp $(wildcard third_party/linkernsbypass/*.h)
	@mkdir -p $(dir $@)
	$(CXX) -O2 -w -c $< -o $@

$(O)/rt/nvn/vulkan/vma.o: runtime/nvn/vulkan/vma.cpp
	@mkdir -p $(dir $@)
	$(CXX) -O2 -w $(VK_DEFS) -Ithird_party/vk_mem_alloc $(OSFLAGS) -c $< -o $@

# The SGSR 2 GLSL is data: .incbin paths are relative to where make runs, as with FSR's shaders above.
$(O)/sgsr2/src/sgsr2_glsl.o: $(SGSR2)/src/sgsr2_glsl.c $(wildcard $(SGSR2_GLSL)/*.fs) third_party/sgsr2/src/sgsr2_glsl.h
	@mkdir -p $(dir $@)
	$(CC) -std=c11 $(OSFLAGS) -DSGSR2_GLSL_DIR='"$(SGSR2_GLSL)"' -c $< -o $@

$(O)/fsr/%.c.o: $(FSR)/%.c
	@mkdir -p $(dir $@)
	$(CC) -std=c11 $(FSRFLAGS) -c $< -o $@

# (no header dependencies are tracked: the -include'd headers go into every FSR C++ object)
FSR_FORCED := $(addprefix $(FSR)/src/,ffx_1_1_4_portability.hpp ffx_mingw_portability.hpp ffx_error_site.hpp)
$(O)/fsr/%.cpp.o: $(FSR)/%.cpp $(FSR_FORCED) $(FSR)/include/ffx_vk_portable.h
	@mkdir -p $(dir $@)
	$(CXX) -std=c++17 $(FSRFLAGS) -include $(FSR)/src/$(if $(filter windows,$(PLATFORM)),ffx_mingw_portability.hpp,ffx_1_1_4_portability.hpp) -c $< -o $@

$(EXE): $(RT_OBJ) $(AV_DEPS)
	@mkdir -p $(dir $@)
	$(CXX) -o $@ $^ $(LDFLAGS)
	$(GLIBC_CHECK)

# The updater (updater/updater.c): started in place of the game, it installs the latest release and starts the game.
UPD_OBJ  := $(patsubst updater/%.c,$(O)/updater/%.o,$(wildcard updater/*.c))
# (the glibc wrappers and the newer SDL, as the game's)
UPD_OBJ  += $(if $(filter windows,$(PLATFORM)),,$(O)/rt/platform/linux_glibc.o $(if $(SDL_DEPS),$(O)/rt/platform/linux_sdl.o))
$(O)/updater/%.o: updater/%.c updater/updater.h $(O)/version.id
	@mkdir -p $(dir $@)
	$(CC) -O2 -g -Wall $(OSFLAGS) $(LIB_INC) -DMHGU_VERSION='"$(VERSION)"' -c $< -o $@
# (SDL3 / shaderc: their headers before anything is compiled, their archives in LDFLAGS / UPD_LDFLAGS)
$(RT_OBJ) $(UPD_OBJ): $(LIB_STAMPS)
$(ICON_RES): extras/icon/mhgurecomp.rc extras/icon/mhgurecomp.ico
	@mkdir -p $(dir $@)
	$(WINDRES) -I extras/icon -O coff -o $@ $<
$(UPD_ICON_RES): extras/icon/mhgurecomp-updater.rc extras/icon/mhgurecomp-updater.ico
	@mkdir -p $(dir $@)
	$(WINDRES) -I extras/icon -O coff -o $@ $<
$(O)/updater/updater.o: extras/icon/mhgurecomp-updater-128.png
UPD_OBJ  += $(UPD_ICON_RES)
$(UPDATER): $(UPD_OBJ)
	@mkdir -p $(dir $@)
	$(CC) -o $@ $^ $(UPD_LDFLAGS)
	$(GLIBC_CHECK)

# (Linux: a program starts with glibc GLIBC_MAX and libstdc++ GLIBCXX_MAX or later, see LDFLAGS; this checks the one
# just linked. GLIBCXX_MAX: GCC 13's, the oldest of those distributions.)
GLIBCXX_MAX := 3.4.32
ifeq ($(PLATFORM),linux)
define GLIBC_CHECK
@new=$$(objdump -T $@ | awk -v max=$(GLIBC_MAX) -v cxx=$(GLIBCXX_MAX) ' \
	  match($$0, /GLIBC_[0-9.]+/) { split(substr($$0, RSTART + 6, RLENGTH - 6), v, "."); split(max, m, "."); \
	    if (v[1] * 1000 + v[2] > m[1] * 1000 + m[2]) print "  " $$NF " (glibc " v[1] "." v[2] ")" } \
	  match($$0, /GLIBCXX_[0-9.]+/) { split(substr($$0, RSTART + 8, RLENGTH - 8), v, "."); split(cxx, m, "."); \
	    if (v[3] > m[3]) print "  " $$NF " (libstdc++ GLIBCXX_" v[1] "." v[2] "." v[3] ")" }'); \
	if [ -n "$$new" ]; then printf '%s needs a newer glibc / libstdc++ than $(GLIBC_MAX) / $(GLIBCXX_MAX) for:\n%s\n%s\n' \
	  $@ "$$new" "(glibc: add them to GLIBC_WRAP and runtime/platform/linux_glibc.c)"; rm -f $@; exit 1; fi
endef
endif

# the bundled libraries' sources (see FFMPEG, SDL3 and SHADERC above): downloaded once, checked against their SHA-256
# FETCH(file, url, sha256)
define FETCH
$(1):
	@mkdir -p $$(dir $$@)
	curl -fL --retry 3 -o $$@.part $(2)
	echo "$(3)  $$@.part" | sha256sum -c -
	mv -f $$@.part $$@
endef
$(eval $(call FETCH,$(FFMPEG_TAR),https://ffmpeg.org/releases/ffmpeg-$(FFMPEG_VER).tar.xz,$(FFMPEG_SHA256)))
$(eval $(call FETCH,$(ZSTD_TAR),https://github.com/facebook/zstd/releases/download/v$(ZSTD_VER)/zstd-$(ZSTD_VER).tar.gz,$(ZSTD_SHA256)))
$(eval $(call FETCH,$(SDL3_TAR),https://github.com/libsdl-org/SDL/releases/download/release-$(SDL3_VER)/SDL3-$(SDL3_VER).tar.gz,$(SDL3_SHA256)))
$(eval $(call FETCH,third_party/shaderc/shaderc-$(SHADERC_VER).tar.gz,https://github.com/google/shaderc/archive/refs/tags/v$(SHADERC_VER).tar.gz,f06ce5bcca94e5df7f34e115743597d0ad2e13c5fe9213c67dc8c76031241947))
$(eval $(call FETCH,third_party/shaderc/glslang-$(GLSLANG_VER).tar.gz,https://github.com/KhronosGroup/glslang/archive/refs/tags/$(GLSLANG_VER).tar.gz,9c09b901149c729df745057dafa815278aaa101b84d2b6e14f16a42de52f97f2))
$(eval $(call FETCH,third_party/shaderc/SPIRV-Tools-$(SPIRV_VER).tar.gz,https://github.com/KhronosGroup/SPIRV-Tools/archive/refs/tags/vulkan-sdk-$(SPIRV_VER).tar.gz,e6c83a215538fbfd265ccf398d3877985055df1273dbed73912bd05307664688))
$(eval $(call FETCH,third_party/shaderc/SPIRV-Headers-$(SPIRV_VER).tar.gz,https://github.com/KhronosGroup/SPIRV-Headers/archive/refs/tags/vulkan-sdk-$(SPIRV_VER).tar.gz,5b3a0d099f5c7649e29c0938476c462e71d66ad89a0bde42fa1ba3eb476956c9))

# the bundled FFmpeg: configure, build into $(FFMPEG_DIR)
$(FFMPEG_DIR)/.built: $(FFMPEG_TAR)
	rm -rf $(FFMPEG_DIR) && mkdir -p $(FFMPEG_DIR)/src
	tar -xJf $< -C $(FFMPEG_DIR)/src --strip-components=1
	cd $(FFMPEG_DIR)/src && ./configure --prefix="$(abspath $(FFMPEG_DIR))" --cc=$(FFMPEG_CC) $(FFMPEG_CONF) > ../configure.log \
	    || { tail -20 ../configure.log; exit 1; }
	$(MAKE) -C $(FFMPEG_DIR)/src install > $(FFMPEG_DIR)/build.log || { tail -30 $(FFMPEG_DIR)/build.log; exit 1; }
	touch $@
	@echo "ffmpeg: FFmpeg $(FFMPEG_VER) (H.264 + AAC in MP4) built in $(FFMPEG_DIR)"

$(FFMPEG_LIBS): $(FFMPEG_DIR)/.built ;

# the bundled zstd: its library's sources (common, compress, decompress; no assembly, no legacy formats) compiled with
# this build's compiler into $(ZSTD_DIR)/lib/libzstd.a, its headers into $(ZSTD_DIR)/include
$(ZSTD_DIR)/.built: $(ZSTD_TAR)
	rm -rf $(ZSTD_DIR) && mkdir -p $(ZSTD_DIR)/src $(ZSTD_DIR)/obj $(ZSTD_DIR)/lib $(ZSTD_DIR)/include
	tar -xzf $< -C $(ZSTD_DIR)/src --strip-components=1 zstd-$(ZSTD_VER)/lib zstd-$(ZSTD_VER)/LICENSE  # (only these: its tests hold symlinks, which MSYS2's tar can't make)
	@cd $(ZSTD_DIR) && for f in src/lib/common/*.c src/lib/compress/*.c src/lib/decompress/*.c; do \
	    $(CC) $(ZSTD_FLAGS) -c $$f -o obj/$$(basename $$f .c).o || exit 1; done
	$(ZSTD_AR) rcs $(ZSTD_DIR)/lib/libzstd.a $(ZSTD_DIR)/obj/*.o
	cp $(ZSTD_DIR)/src/lib/zstd.h $(ZSTD_DIR)/src/lib/zstd_errors.h $(ZSTD_DIR)/include/
	touch $@
	@echo "zstd: zstd $(ZSTD_VER) built in $(ZSTD_DIR)"

$(ZSTD_DIR)/lib/libzstd.a: $(ZSTD_DIR)/.built ;

# the bundled SDL3: configure (checking that it found SDL3_NEED), build, install into $(SDL3_DIR)
$(SDL3_DIR)/.built: $(SDL3_TAR)
	rm -rf $(SDL3_DIR) && mkdir -p $(SDL3_DIR)/src
	tar -xzf $< -C $(SDL3_DIR)/src --strip-components=1
	$(call CMAKE_BUILD,$(SDL3_DIR),-DCMAKE_INSTALL_PREFIX="$(abspath $(SDL3_DIR))" $(SDL3_CONF),--target install)
	@cd $(SDL3_DIR) && for n in $(SDL3_NEED); do grep -Eq "^-- +SDL_$${n} +\(Wanted: ON\): ON$$" configure.log || \
	    { echo "sdl3: SDL $(SDL3_VER) was configured without SDL_$$n: install its development files (README.md, Tools)"; exit 1; }; done
	touch $@
	@echo "sdl3: SDL $(SDL3_VER) built in $(SDL3_DIR)"

$(SDL3_DIR)/lib/libSDL3.a $(SDL3_DIR)/lib/libSDL3.dll.a: $(SDL3_DIR)/.built ;

# the bundled shaderc: its release with glslang, SPIRV-Tools and SPIRV-Headers in its third_party/, built as one static
# library (shaderc_combined) into $(SHADERC_DIR)/lib, its header into $(SHADERC_DIR)/include
$(SHADERC_DIR)/.built: $(SHADERC_TARS)
	rm -rf $(SHADERC_DIR) && mkdir -p $(SHADERC_DIR)/src/third_party/glslang $(SHADERC_DIR)/src/third_party/spirv-tools \
	    $(SHADERC_DIR)/src/third_party/spirv-headers $(SHADERC_DIR)/lib $(SHADERC_DIR)/include
	tar -xzf $(word 1,$^) -C $(SHADERC_DIR)/src --strip-components=1
	tar -xzf $(word 2,$^) -C $(SHADERC_DIR)/src/third_party/glslang --strip-components=1
	tar -xzf $(word 3,$^) -C $(SHADERC_DIR)/src/third_party/spirv-tools --strip-components=1
	tar -xzf $(word 4,$^) -C $(SHADERC_DIR)/src/third_party/spirv-headers --strip-components=1
	$(call CMAKE_BUILD,$(SHADERC_DIR),$(SHADERC_CONF),--target shaderc_combined)
	cp $(SHADERC_DIR)/build/libshaderc/libshaderc_combined.a $(SHADERC_DIR)/lib/
	cp -r $(SHADERC_DIR)/src/libshaderc/include/shaderc $(SHADERC_DIR)/include/
	touch $@
	@echo "shaderc: shaderc $(SHADERC_VER) (glslang $(GLSLANG_VER), SPIRV-Tools $(SPIRV_VER)) built in $(SHADERC_DIR)"

$(SHADERC_DIR)/lib/libshaderc_combined.a: $(SHADERC_DIR)/.built ;

ifneq ($(FFMPEG),system)
$(O)/rt/hle/movie.o: $(FFMPEG_DIR)/.built
$(O)/rt/hle/movie.o: RTFLAGS += -I$(FFMPEG_DIR)/include
endif

# The licenses a copy of the game folder must carry, in $(B)/licenses: this program's own (LICENSE) and its
# THIRD_PARTY_NOTICES (code compiled in: LAS Recomp, Dear ImGui, cimgui, VulkanMemoryAllocator), FFmpeg's LGPL (in the
# executable), on Linux SDL3's and shaderc's (in the programs), and on Windows those of the MSYS2 packages behind the DLLs bundled and the libraries linked in
# (bundle: tools/bundle_dlls.py, which lists them all with their versions and sources in licenses/README.txt).
# The pipelines recorded in the common areas (extras/pipelines.list: the game's shader code hashes and render state,
# nothing of the game itself), built in the background on a first run: runtime/nvn/vulkan/exec.c "pipeline list"
pipelist: $(B)/pipelines.list
$(B)/pipelines.list: extras/pipelines.list
	@mkdir -p $(dir $@)
	cp $< $@

# The glyphs ImGui's font has not (the host menu's Chinese and Korean translations, kana, arrows and shapes), which
# the overlay loads from beside the program (runtime/overlay.cpp): a subset of Noto Sans CJK SC
# (tools/subset_cjk_font.py), SIL Open Font License 1.1 (THIRD_PARTY_NOTICES). Android has it in the APK's assets
# (android/apk.mk): its own Noto Sans CJK is a variable font from Android 13 on, which ImGui can't read.
CJK_FONTS := mhgurecomp-cjk.otf
$(B)/mhgurecomp-%.otf: extras/mhgurecomp-%.otf
	@mkdir -p $(dir $@)
	cp $< $@
cjkfont: $(addprefix $(B)/,$(CJK_FONTS))

LICENSE_TXT = $(B)/licenses/LICENSE.txt $(B)/licenses/THIRD_PARTY_NOTICES.txt $(if $(AV_DEPS),$(B)/licenses/FFmpeg.txt) \
              $(if $(SDL_DEPS),$(B)/licenses/SDL3.txt) $(if $(SHADERC_DEPS),$(B)/licenses/shaderc.txt) \
              $(if $(ZSTD_DEPS),$(B)/licenses/zstd.txt)
licenses: $(LICENSE_TXT)
$(B)/licenses/%.txt: %
	@mkdir -p $(dir $@)
	cp $< $@
$(B)/licenses/FFmpeg.txt: $(FFMPEG_DIR)/.built
	@mkdir -p $(dir $@)
	@{ echo "This program contains FFmpeg $(FFMPEG_VER) (libavformat, libavcodec, libavutil), linked statically, under the"; \
	   echo "GNU Lesser General Public License 2.1 or later (below). Its source code is the release at"; \
	   echo "https://ffmpeg.org/releases/ffmpeg-$(FFMPEG_VER).tar.xz, built with the options in this program's Makefile (FFMPEG_CONF);"; \
	   echo "the program's own source is at https://github.com/morerokk/MHGURecomp, to rebuild it with a changed FFmpeg."; \
	   echo; cat $(FFMPEG_DIR)/src/COPYING.LGPLv2.1; } > $@

$(B)/licenses/SDL3.txt: $(SDL3_DIR)/.built
	@mkdir -p $(dir $@)
	@{ echo "This program contains SDL $(SDL3_VER), $(if $(ANDROID),as libSDL3.so,$(if $(filter windows,$(PLATFORM)),as SDL3.dll,linked statically)), under the zlib license (below). Its source code is"; \
	   echo "https://github.com/libsdl-org/SDL/releases/download/release-$(SDL3_VER)/SDL3-$(SDL3_VER).tar.gz."; \
	   echo; cat $(SDL3_DIR)/src/LICENSE.txt; } > $@
$(B)/licenses/shaderc.txt: $(SHADERC_DIR)/.built
	@mkdir -p $(dir $@)
	@{ echo "This program contains shaderc $(SHADERC_VER) with glslang $(GLSLANG_VER), SPIRV-Tools $(SPIRV_VER) and SPIRV-Headers"; \
	   echo "$(SPIRV_VER), linked statically, under their licenses (below: shaderc's and SPIRV-Tools' Apache License 2.0,"; \
	   echo "glslang's and SPIRV-Headers' own). Their source code is these releases on GitHub: google/shaderc,"; \
	   echo "KhronosGroup/glslang, KhronosGroup/SPIRV-Tools and KhronosGroup/SPIRV-Headers."; \
	   for f in LICENSE third_party/glslang/LICENSE.txt third_party/spirv-tools/LICENSE third_party/spirv-headers/LICENSE; do \
	     echo; echo "==== $$f"; echo; cat $(SHADERC_DIR)/src/$$f; done; } > $@
$(B)/licenses/zstd.txt: $(ZSTD_DIR)/.built
	@mkdir -p $(dir $@)
	@{ echo "This program contains zstd $(ZSTD_VER) (its library), linked statically, under the BSD license (below). Its source code"; \
	   echo "is https://github.com/facebook/zstd/releases/download/v$(ZSTD_VER)/zstd-$(ZSTD_VER).tar.gz."; \
	   echo; cat $(ZSTD_DIR)/src/LICENSE; } > $@

$(GAMELIB): $(GEN_OBJ) | $(EXE)
	@mkdir -p $(O)
	$(CC) $(GAMELIB_LDFLAGS) -o $(O)/gamelib.tmp $^
	mv -f $(O)/gamelib.tmp $@

PY := $(firstword $(wildcard tools/venv/Scripts/python.exe) $(wildcard tools/venv/bin/python) python3)
# (the same from tools/, where gen and test-lift run it: the venv one level up, python3 from the PATH as it is)
PY_TOOLS := $(if $(filter python3,$(PY)),$(PY),../$(PY))
# A path given from the repository's root as seen from tools/: an absolute one (/..., or C:/... on Windows) as it is
from_tools = $(if $(filter /%,$(1))$(findstring :,$(1)),$(1),../$(1))

# The build folder is the game folder: mhgurecomp.exe starts from it on its own (runtime/main.c), with
# - bundle (Windows): the MSYS2 DLLs it needs beside it (tools/bundle_dlls.py; not the GPU driver's vulkan-1.dll), with
#   the SDL3.dll built here (--own) and the libusb-1.0.dll it loads at run time (--load)
# - data: the game files from $(GAME) in $(B)/data/exefs and $(B)/data/romfs, once (hard links where the file system
#   allows them - no second copy on disk, and deleting them leaves $(GAME) alone - else copies).
# Nothing else: a player copies it as a whole into their game folder (or over it: their settings, caches, mods/ and
# log.txt are written only when the game runs). run-game.bat runs it with those in run/ (MHGU_HOME), not here.
# (--with: MSYS2 packages linked into the executable or into a bundled DLL, whose licenses go along too: the static
# GCC runtime, VulkanMemoryAllocator, and glslang / SPIRV-Tools inside shaderc's DLL)
LICENSE_PKGS := libstdc++ libgcc libwinpthread vulkan-memory-allocator glslang spirv-tools zlib zstd
bundle: $(EXE) $(if $(GEN_SRC),$(GAMELIB)) $(UPDATER)
	@$(PY) tools/bundle_dlls.py "$$(cygpath -m "$$(dirname "$$(command -v $(CC))")")" $(B) $^ \
	    $(if $(SDL_DEPS),--own $(SDL3_DIR)/bin --load libusb-1.0.dll) --licenses $(B)/licenses --with $(LICENSE_PKGS)

# (macOS: APFS clones, as free as hard links, which BSD cp can't make for a folder)
CPLINK := $(if $(filter darwin,$(PLATFORM)),cp -cR,cp -rl)
data: $(B)/data/.complete
$(B)/data/.complete:
	@if [ ! -f "$(GAME)/exefs/main" ] || [ ! -d "$(GAME)/romfs" ]; then \
	    echo "data: no game files in $(GAME) (make GAME=<folder with exefs/ and romfs/>): $(B)/data left empty"; \
	else \
	    mkdir -p $(B)/data && for d in exefs romfs; do \
	        rm -rf "$(B)/data/$$d.tmp"; \
	        $(CPLINK) "$(GAME)/$$d" "$(B)/data/$$d.tmp" 2>/dev/null || { rm -rf "$(B)/data/$$d.tmp"; \
	            echo "data: no hard links here, copying $$d"; cp -r "$(GAME)/$$d" "$(B)/data/$$d.tmp"; } || exit 1; \
	        rm -rf "$(B)/data/$$d" && mv "$(B)/data/$$d.tmp" "$(B)/data/$$d" || exit 1; \
	    done && touch $@ && echo "data: game files in $(B)/data"; \
	fi

gen:
	cd tools && $(PY_TOOLS) gen.py sdk $(call from_tools,$(GAME))/exefs/sdk 0x02400000 $(call from_tools,$(GEN))/sdk --hle ../runtime/hle/hle_symbols.txt
	cd tools && $(PY_TOOLS) gen.py main $(call from_tools,$(GAME))/exefs/main 0x00200000 $(call from_tools,$(GEN))/main
	echo '$(GEN_ID)' > $(GEN)/gen.id

# macOS: a self-contained app of the build (tools/make_app.py): runtime, game code, game files (APFS clones), the
# Homebrew libraries and MoltenVK; it writes to ~/Library/Application Support/MHGURecomp. For you only: never share it.
APP ?= app/MHGURecomp.app
app: all
	python3 tools/make_app.py --libs $(DEPS)/lib $(B) $(GAME) $(APP)

# macOS: the libraries of $(DEPS), built for macOS $(MACOS_MIN) (tools/macos_deps.sh; once, before the first build)
macos-deps:
	sh tools/macos_deps.sh $(DEPS) $(MACOS_MIN)

# macOS release (the zip players download, as upstream's Windows-/ArchLinux-MHGURecomp.<version>.zip):
#   make release VERSION=0.9.11 [BONUS=<folder with the donor save's system file>]
#   make release-app builds just the app, without a zip.
# makes release/MHGURecomp.app of the runtime with no game code or game files in it, zipped as
# release/macOS-MHGURecomp.$(VERSION).zip. Players put their game files in ~/Library/Application Support/MHGURecomp/data
# and the app builds the game code from them on their Mac (tools/build_gamecode.py, with GENFLAGS and GAMELIB_ID).
# Needs no game files or generated code here.
REL_APP := release/MHGURecomp.app
REL_ZIP := release/macOS-MHGURecomp.$(VERSION).zip
release-app: $(EXE)
	@for l in sdl3 vulkan-loader shaderc ffmpeg; do [ "$$(cat $(DEPS)/.$$l 2>/dev/null)" = "$(MACOS_MIN)" ] || \
	    { echo "release: $$l for macOS $(MACOS_MIN) is not in $(DEPS): make macos-deps first"; exit 1; }; done
	python3 tools/make_app.py --release --version $(VERSION) --min-macos $(MACOS_MIN) --libs $(DEPS)/lib \
	    --gen-flags '$(GENFLAGS)' --gamelib-id $(GAMELIB_ID) $(if $(BONUS),--bonus $(BONUS)) $(B) $(REL_APP)

release: release-app
	rm -f $(REL_ZIP) && ditto -c -k --keepParent $(REL_APP) $(REL_ZIP)
	@echo "release: $(REL_ZIP)"

# differential test of the recompiler against Unicorn (tools/test_lift.py)
test-lift:
	cd tools && $(PY_TOOLS) test_lift.py $(call from_tools,$(GAME))/exefs/main 0x00200000 --tests 6000
	cd tools && $(PY_TOOLS) test_lift.py $(call from_tools,$(GAME))/exefs/sdk 0x02400000 --tests 6000

runtime-objs: $(RT_OBJ)

clean:  # (keeps $(B)/data, and the settings, caches and saves wherever the game ran)
	rm -rf $(O) $(B)/*.dll $(B)/*.so $(B)/*.dylib $(EXE) $(UPDATER) $(B)/vkprobe.exe

# make dist VERSION=0.10.4: the release archive of the build folder, for GitHub (tools/dist.py): in $(DIST)/,
# Windows-MHGURecomp.<version>.zip or Linux-MHGURecomp.<version>.tar.gz (permissions kept), holding the programs,
# the game code, the DLLs, licenses/, BONUS (the donor save for bonus/system, when given) and the empty folders the
# player fills; never the game files, mods, settings or caches of $(B). It prints each archive's size and SHA-256.
# On Windows, with the Android SDK installed (android/android.mk), it then makes the Android one too (android/apk.mk):
# Android-MHGURecomp.<version>.apk, arm64 only, signed with the release key. ANDROID_DIST= leaves it out.
DIST  ?= dist
BONUS ?= $(wildcard $(B)/bonus/system)
ANDROID_DIST ?= $(if $(filter windows,$(PLATFORM)),$(wildcard $(if $(ANDROID_HOME),$(shell cygpath -u '$(ANDROID_HOME)'),/c/Android/Sdk)/ndk/*))
CHECK_VERSION = @echo '$(VERSION)' | grep -Eq '^[0-9]+(\.[0-9]+)*$$' || \
	{ echo "dist: '$(VERSION)' is not a release version: make dist VERSION=<the release's tag, e.g. 0.10.4>"; exit 1; }
ifndef ANDROID
dist: all
	$(CHECK_VERSION)
	$(PY) tools/dist.py $(B) $(DIST) $(PLATFORM) $(VERSION) $(if $(BONUS),--bonus "$(BONUS)")
	$(if $(ANDROID_DIST),$(MAKE) PLATFORM=android ABI=arm64-v8a dist $(if $(BONUS),BONUS="$(abspath $(BONUS))"),@echo "dist: no Android SDK: no APK")
endif

.PHONY: all app macos-deps release release-app gen test-lift runtime-objs clean bundle data licenses pipelist cjkfont dist FORCE

ifeq ($(PLATFORM),android)
include android/apk.mk
endif

# Exercise real ImGui navigation without a game dump or graphics device.
.PHONY: test-settings-panel
test-settings-panel: $(O)/rt/settings_panel.o $(O)/rt/binding_view.o $(O)/rt/actions.o $(O)/rt/modorder.o $(O)/rt/arcmerge.o $(O)/rt/config.o $(O)/rt/config_store.o $(O)/rt/log.o $(O)/imgui/imgui/imgui.o $(O)/imgui/imgui/imgui_draw.o $(O)/imgui/imgui/imgui_tables.o $(O)/imgui/imgui/imgui_widgets.o $(LIB_STAMPS)
	@mkdir -p $(O)/settings-test
	$(CXX) $(IMGUIFLAGS) -Iruntime $(OSFLAGS) tests/test_settings_panel.cpp $(filter %.o,$^) $(TEST_LDFLAGS) $(SDL_LIBS) -o $(O)/settings-test/test-settings-panel$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-settings-panel$(if $(filter windows,$(PLATFORM)),.exe)

# The binding view (runtime/binding_view.cpp) rendered to PNG files by a software rasteriser: obj/binding-preview/*.png
.PHONY: preview-bindings
preview-bindings: $(O)/imgui/imgui/imgui.o $(O)/imgui/imgui/imgui_draw.o $(O)/imgui/imgui/imgui_tables.o $(O)/imgui/imgui/imgui_widgets.o $(LIB_STAMPS)
	@mkdir -p $(O)/binding-preview
	$(CXX) $(IMGUIFLAGS) -Wall -Iruntime tests/preview_bindings.cpp runtime/binding_view.cpp $(filter %.o,$^) $(SDL_LIBS) -lz -o $(O)/binding-preview/preview-bindings$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/binding-preview/preview-bindings $(O)/binding-preview $(ONLY)

# Translation coverage for both host-menu languages; no game files required.
.PHONY: test-settings-locale
test-settings-locale:
	$(PY) tests/test_settings_locale.py
