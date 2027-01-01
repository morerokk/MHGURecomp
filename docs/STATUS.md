# MHGU Recomp: status and working notes

Static recompilation of *Monster Hunter Generations Ultimate* (Switch, v1.4.0, build id `FB08F1D2...`) to a native
Windows executable, modeled on LAS Recomp (`../LASRecomp`). Goal: easy modding of game data (weapon / monster
values etc.). No game files or generated code are ever committed (see `.gitignore`).

## Key facts

- The game is **32-bit ARM** (AArch32, ARM mode only, `NX-NXFP2-a32`, NintendoSDK 4.4.2), not AArch64 like LAS.
  Modules: `main` (~4.9M reachable instructions), `sdk` (nnSdk, fully symbolized), `subsdk0` (Android Stagefright
  movie player: **not recompiled**; `movie::` API to be implemented on the host with FFmpeg, as LAS does).
- Guest memory: a 4 GB window at `GUEST_BASE` (0x10000000000); guest address `a` = host `GUEST_BASE + a`
  (`G2H` / `H2G` in `runtime/cpu.h`; the name `GPTR` clashes with windows.h). Pages are committed on first touch.
- Layout (`runtime/rt.h`): main @0x200000, sdk @0x2400000, HLE fake functions @0x3000000, TLS @0x3100000,
  HLE heap @0x4000000, heap @0x8000000 (SetHeapSize gets 2.5 GB: GetInfo total memory is reported so),
  alias @0xA8000000, stacks @0xD0000000.
- 32-bit SVC ABI derived from the SDK's svc stubs (see `runtime/kernel.c` comments): 64-bit values in register
  pairs, 5th argument in r4.
- Target hardware of the owner: i7-4770K, 8 GB RAM, AMD R9 200 series (GCN, driver 2020, **Vulkan 1.2.133**,
  1.8 GB VRAM). `build/vkprobe.exe` (tools/vkprobe.c) output, 2026-10-20:
  - missing: dynamic_rendering, synchronization2, extended_dynamic_state 1/2/3, push_descriptor,
    custom_border_color, maintenance4, index_type_uint8, robustness2, provoking_vertex, ASTC, ETC2, shaderFloat16;
  - present: imageless_framebuffer, create_renderpass2, separate_depth_stencil_layouts, timeline semaphores,
    shader_demote_to_helper_invocation, scalarBlockLayout, shaderInt8 + 8/16-bit storage, samplerMirrorClampToEdge,
    vertex_attribute_divisor, external_memory_host, line_rasterization, depth_clip_enable, BC textures,
    descriptor_indexing, inline_uniform_block, shaderInt64, robustBufferAccess, dualSrcBlend, logicOp.
  The renderer must be Vulkan 1.2 baseline (works on GTX 1080 too). LAS's Vulkan backend is 1.3: reuse its pieces,
  not wholesale.

## Recompiler (tools/)

- `nso.py` ELF32/REL loader; `lifter.py` A32 + VFP; `neon.py` Advanced SIMD (+ AES, CRC32 via helpers);
  `gen.py` function discovery (.ARM.exidx, symbols, relocs, call targets, fixpoint), recursive descent (literal pools
  never lifted; pc-relative literal loads folded to constants), jump tables (`add rB, pc, #imm / ldr rT, [rI, rB] /
  add pc, rT, rB`, with scheduled instructions in between), computed gotos ("all labels" switch fallback).
- `test_lift.py` + `test_harness.c`: differential test against Unicorn (UC_CPU_ARM_MAX). 0 mismatches over tens of
  thousands of sampled instructions (incl. all reachable VFP / NEON). Run after every lifter change:
  `make test-lift`.
- `hle_list.py` writes `runtime/hle/hle_symbols.txt` from `HLE_SDK(...)` uses (SDK functions replaced on the host:
  division helpers, memcpy & co).
- `mtarc.py`: MT Framework ARC v17 list / extract / pack / index.

## Runtime (runtime/)

Ported from LAS, adapted to 32-bit: `kernel.c` (SVCs), `ipc.c`, `loader.c` (REL relocations), `dispatch.c`,
`romfs.c` (**virtual RomFS** built in memory from the loose `romfs/` folder; mod folders `mods/<name>/romfs/`
layer on top: `mods.c`), services (`fs`, `am`, `misc` (acc, set, pctl, aoc, hid service), `time`, `audio` (LAS's
audren mixer; REV4 output layout fixed)), HLE: `vi.c`, `nvn_boot.c`, `ngc.c` (no profanity filter), `input.c`
(nn::hid at API level), `offline.c` (bcat / friends / applets as an offline console), `libc.c`.
NVN layer: `nvn/nvn.h` (argument adapter `nvn_args.c`: signature strings, 'l' = 64-bit, 'f' = float),
`objects.c`, `cmdbuf.c` ported from LAS. Renderer: `nvn/vulkan/` (Vulkan 1.2, see `vk.h`): render pass objects +
framebuffers cached by view, every image in GENERAL layout with full barriers between passes, all fixed-function
state in the pipeline key, descriptor sets from per-submission pools, guest vertex / index / uniform ranges copied
per submission (the 2.5 GB heap is not imported), textures change-detected with page write tracking
(MEM_WRITE_WATCH). `NULL_GPU=1 make` builds the null renderer instead. Shader global memory (LDG/STG) reads zeros
(logged if a shader uses it). Window and controls: `ui.c`, `host_input.c`.

## Progress (2026-10-20)

Plays: health & safety -> opening movie (FFmpeg) -> title -> character creation (name typed: see "Text entry") ->
style / arts -> save slot (save written to run/save/) -> Bherna village intro cutscene -> village with player
control, ~30 fps on the R9 (the game's own rate). Everything seen so far renders correctly.

Fixed on the way (2026-10-20):
- jump tables: the longer of bound-based and heuristic lengths; backward entries; scheduled instructions (VFP
  `vmov`, up to ~20 constant loads) between `add rB, pc` and `add pc`. `generated/*/undetected_tables.txt` lists
  `add pc, rX, rY` jumps not understood as tables (currently none).
- `movie::` HLE (`runtime/hle/movie.c`): deep decoded-frame queues (video held until its time on the audio clock),
  the output-format-changed event before the first frame, and GetOutputBuffer copies into the game's own Buffer.
- InlineKeyboard: DecidedEnterArgUtf8 = text inline at +0, length at +0x7d4; Calc returns the state (0 none,
  1 ready / hidden, 3 shown) - the game waits for 1 after a text entry.
- NVN fixed-function alpha test (ColorState alpha func + SetAlphaRef) in the translator (foliage, impostors).
- Vulkan loader: System32\vulkan-1.dll of older drivers has no 1.3 entry points (VMA_VULKAN_VERSION 1.2).
- Audio: MHGU sends every voice through a splitter (now implemented, plus the BufferMixer effect) - silence before.
- Movies: tight NV12 (the game copies Y then UV right after it) into the game's own Buffer memory.
- Performance: device-local vertex cache refreshed per written page (page write tracking): guest copies went from
  ~880 MB/s to ~8 MB/s; mailbox presentation (FIFO with 2 images held the game at ~26 fps).
- Settings: mhgurecomp.ini in the game folder (runtime/config.c; written with the defaults when missing): Mode = Fullscreen /
  Windowed / Borderless, Resolution = WxH or Desktop (the screen's real pixels: on a scaled Wayland desktop, SDL's desktop
  size x its pixel density), RenderResolution = Auto or WxH, FPS = 30..240, VSync. Alt+Enter
  toggles windowed / full screen. The 3D resolution is the game's own docked render size (main 0xdbcd34 / 0xdbcd38,
  `mov` 1920 / 1080, the constants the 4K-2K mod patches): tools/gen.py PATCHES makes those two instructions read
  g_render_size. Overrides for test runs: MHGU_CONFIG=<file>, MHGU_WINDOW=WxH (windowed), MHGU_RENDER=WxH,
  MHGU_MSAA=1|2|4|8, MHGU_FXAA=0|1, MHGU_PAD_POSITIONAL=0|1. [Controls] FaceButtons = Position (default: the Switch
  layout, right button A) or Label (the letter on the button, via SDL_GetGamepadButtonLabel).
- MSAA (settings MSAA = Off / 2x / 4x / 8x, F7 or MHGU_CONTROL "msaa <n>" switches it live; exec.c "MSAA"): passes
  whose depth target has the 3D resolution render into multisampled companions (TexBackend.ms) while those hold the
  target's contents or are cleared at the pass start (a look-ahead over the command list: leading_clears); a target
  is resolved only when something reads it (lazy: vk_ms_resolve). Colour: vkCmdResolveImage; depth / stencil: a copy
  into a sampleable multisampled image + a shader writing sample 0 (stencil via VK_EXT_shader_stencil_export). NVN
  alpha tests (> >= < <=) become sample coverage (gl_SampleMask, ShaderKey.alpha_coverage). Cut-outs the game does
  with its own discard stay hard-edged. R9 270X, village, 1080p: 56 fps off, 35 at 2x, 28 at 4x, 18 at 8x. Measured
  with MHGU_CONTROL "gpuprof" (GPU timestamps per pass): the multisampled passes cost ~3 ms more at 4x, a colour
  resolve ~1.6 ms, the depth / stencil resolve ~9 ms (the driver decompressing it; Vulkan 1.2 render pass resolves
  were as slow, and a sampleable multisampled image loses its compression: passes several times slower).
  Menus that show 3D models (Character Select, Guild Card, the smithy and item box equipment previews) draw them
  straight into the finished picture, after the game's FXAA pass, in the same pass as the menu's 2D draws, so they had
  no anti-aliasing whatever the settings. A full-size colour target that gets depth-writing draws without MSAA past
  the game's FXAA pass is marked (TexBackend.ms_models, exec.c full_picture), and from the next frame on its models
  get the player's anti-aliasing (models_aa):
  - MSAA: the first depth-testing draw (or depth clear) into it copies the picture, and the depth the models test
    against unless cleared, into every sample of the multisampled companions (ms_expand; without
    VK_EXT_shader_stencil_export the stencil starts at 0, as vk_ms_resolve drops it). The 2D draws around the models
    stay without MSAA. Only a frame that alternates models and 2D keeps its 2D after the first model in the samples,
    from the frame after one (models_2d_in_samples), shaded per sample (else the seams between their quads show), so
    it costs one copy and one resolve a frame. Needs sampleRateShading. Measured on a Radeon iGPU, MSAA 4x, FXAA on,
    1920x1080, Forge Armor: 33 -> 64 FPS without per-sample 2D (the Smithy room behind it: 67).
  - FXAA: the picture is copied before each run of model draws and after it, and FXAA 3.11 ("fxaa.frag.models", luma
    from the colour) is drawn over it only where the models changed it and next to that (models_fxaa_end), so the 2D
    around them stays sharp, and only in the area the run's draws could reach (a preview's panel, 551x590 at 1080p:
    the test reads 18 texels per pixel; on that iGPU, MSAA off, 78 -> 90 FPS). Both FXAA modes: the game's own FXAA
    shader only runs in its pass.
  - FSR, or anti-aliasing off: none. FSR runs at its start of the HUD, before them, and never sees them.
  The 3D scene's passes (before the FXAA pass) keep their rules.
- FXAA (settings FXAA = On / Off): the game's FXAA pass is recognised by its fragment shader's code hash
  (FXAA_FS_HASH, exec.c) and becomes a copy of its input when off.
  FXAAMode = 3_11 draws FXAA 3.11 Quality there instead (exec.c fxaa_311, shaders.c "fxaa.frag": preset 39, no
  sub-pixel blur, edge thresholds 0.063 / 0.0312, so textures stay sharp).
  FXAAMode = Original draws shaders.c "fxaa.frag.game", the game's shader written out by hand (exec.c compile_program;
  there and not at the translation, so sources already in programs.src get it too). The translation runs a loop over a
  switch with 24 registers and a stack for every pixel. MHGU_CONTROL "gpuprof" now names the FXAA pass. The town at
  1080p (MHGU_QUICKHUNT=town, about 25 s a run), the pass's GPU time, then the frame's and the frame rate:
  - Radeon iGPU, Original: 2.97 -> 1.54 ms, 12.7 -> 11.3 ms, 71 -> 79 FPS (FXAA off: 0.26 ms, 10.0 ms, 88 FPS).
  - Radeon iGPU, 3_11: 3.42 -> 2.75 ms, 13.2 -> 12.4 ms, 68 -> 72 FPS (two gathers, and no constant array read by index).
  - RTX 5070 Ti, Original: 0.052 -> 0.035 ms of a 0.55 ms frame, too little to notice.
  Two gathers replace five reads for the pixels that end at the range test: that path costs 0.45 ms on the iGPU. The
  rest is edge pixels (31% of this town) searching along the edge. Original's picture is bit-identical: the old and new
  code ran on the same frame with the output set to their difference x255 (MHGU_GLSL_OVERRIDE), all zero on both GPUs,
  in the town, at a 1280x720 render size and in quest 101. The same test for 3_11 (town, both GPUs): also all zero. The
  game's fma()s and the order of its sums had to stay: without them 0.15% of pixels differed, as exact ties go by rounding.
  Not looking again at a search side that hasn't moved gives the same picture, but took 1.75 ms instead of 1.54 on the iGPU.
- Frame rate: the settings' FPS or MHGU_FRAMERATE (default 60, 30..240) writes the engine's target fps (float at +0x3c of the object in
  global 0x2326764, the field theboy181's 60fps patch sets) each frame. Above the monitor's refresh rate it needs
  VSync = Off: see "Frame rates above 60". MHGU_VSYNC=0/1 overrides the setting: no vsync / classic vsync.
- VSync = Off / On / Smooth (2026-12-13, issue #558): On ("Low latency" in the menu) is mailbox, Smooth is FIFO. The
  report (RTX 4070 SUPER, 60 Hz, FPS 60, CapFrameX): with mailbox the game's ~59.974 fps, timed by its own clock, drifts
  across the display's latch point every ~35-40 s and for ~10 s lands on either side of it: 102 frames never shown and
  bursts of 33 ms frames (display 1% low 30 fps); FIFO in the same hunt: no frame dropped, one 33 ms repeat per
  crossing (1% low 57 fps), ~3 ms more delay. Default left at On: FIFO cost the R9 whole vblanks on late frames.
- Open: a white flashing bar the user saw in pause menu > Status (not found yet: need a screenshot); lens flare
  blocks when first entering an area (draws skipped while shaders compile: much reduced, see "Fidelity audit").

## Fixed (2026-10-20): shimmer / light-shaft "triangle" / blocky bloom (pending the user's in-game check)

Symptom: flickering 16x8 blocks in bright areas, a wedge from the sun in hunts (light shafts), sparkle on sunlit stone.
Cause: AMD's 2020 Windows driver for GCN1 (R9 200) does not flush the colour-attachment cache for a barrier that only
says ALL_COMMANDS / MEMORY_WRITE (what vk_full_barrier and the render-pass dependencies used). The next pass sampling
the image just rendered read stale 8x8 tiles, mostly of the last-drawn triangle of a full-screen quad; lockstep dumps
hid it. Fix: barriers and dependencies name every stage and access type (vk.h VK_STAGES_ALL / VK_ACCESS_ALL*).
How it was found: F10 dumps in the hunt (light-shaft chain: pass 023 extract 960x540 -> 240x135, 024-026 radial blur
fs 7a142300 with sun position in cb4[0].xy and length cb4[2].z, offsets / weights in cb5, 027 upscale, 029 composite);
a CPU emulation of the blur matched the GPU except in those tiles; a standalone Vulkan replay (tools/vkreplay.c:
shaders from run/build/glsl, dumped input, the copy + blur ping-pong) reproduced the tiles on this GPU and
showed explicit barrier flags remove them. Ruled out on the way: clears (MHGU_CLEAR_DRAW / F9), depth / stencil,
alpha test / alpha-to-coverage, primitive restart, vertex buffer size, mip data, samplers, the 60 fps patch.
- The user's Game Bar videos are much brighter than the real image (capture encoding); on-screen pixels == "shot".
- Debug aids: F10 / "dump [n]" (all passes of n frames, depth-only passes as grey + raw float32), run-debug.bat,
  MHGU_DUMP_VERBOSE=1 (targets, pipeline state, sampler, 16 floats of the first fragment uniform buffers per pass),
  MHGU_CB_WATCH=<fs addr>, MHGU_SAMPLER_LOG=1, MHGU_TEX_LOD=n, MHGU_CLEAR_DRAW=1 / F9 (clears as draws).
  F10 also logs, without any switch, how the characters should look and what was drawn (2026-12-30, issues #569 dark
  hunters / Palicos and #619 dyes, hair and fur white, neither reproduced here): runtime/hle/chardump.c the hunters' chosen
  colours and our hunter's three lights, exec.c dump_character each lit draw's colour and lights ("[dump] char"). Read it so:
  the dye in "hunter" but "colour 1.000 1.000 1.000" on its draws = the game wrote white; "SENT OTHER" = the GPU got
  something else than the game wrote (ours); "NOT LINKED" = the lights lost the area's settings and stay as they were. Plain
  parts are 1 1 1 too, so compare with a dump from an area that looks right.
  #569's answer (a player's F10 log, 2026-12-30): "NOT LINKED" in area 1 with the camp's 0.30 / 0.15 lights. The game links
  the hunter's lights to the new area's settings once per area change; when those aren't there yet they keep the last area's.
  runtime/hle/charlight.c links them as soon as they are ("[charlight]" in the log when the game's own link failed).
  Cause: the Instant Area Transitions mod (1.22.0) runs the area change's states 2 - 10 (0x89fb68) in one frame, and the new
  settings are only made between frames; reproduced with it, fine without. MHGU_CHARLIGHT_MISS=1 fakes it. #619 (white dyes) is
  something else: set once, not touched by an area change.

## Fixed (2026-10-20): holes in dynamic shadows (pending the user's in-game check)

Hard shadows had straight-edged, camera-dependent gaps next to the sharp near cascade (a dinosaur in a hunt; villagers
in Bherna). Cause: the translator ignored condition codes. The receivers' shadow lookup (e.g. fs 7abfef00, the
ground, in the screen-space shadow-mask pass) picks a cascade with `FSET.CC RZ, |x - 0.5| < c[1][1]` then
`@P1 BRA NEU`: branch when cascade 0's y range (P1) AND its x range (CC) hold. Without the CC test, pixels inside
cascade 0's y range but outside its x range jumped with an unset depth reference -> no shadow. Now FSET .CC sets the
zero / sign flags, and BRA / EXIT / KIL / SYNC / BRK / CONT test them (translate.c cc_test; 26 village shaders use it).
Also fixed on the way: nvnCommandBufferSetDepthClamp was a no-op; the game enables depth clamp for the shadow-map pass
(now PipeKey.depth_clamp -> depthClampEnable).
Debug aids added: MHGU_GLSL_OVERRIDE=1 (run/glsl_override/<addr>_fs.glsl replaces a translated fragment shader),
MHGU_FORCE_WMASK=<fs addr> (all channels written), MHGU_DUMP_DRAWS=1 (every colour draw's program in a dump),
MHGU_SAVE_MSL=1 (instruction words as comments in saved GLSL), F8 (shadow-pass scissor: as set / none / mirrored).

## Local Play over IP (2026-10-20)

The game's Local Play (Switch local wireless: Multiplayer -> Play with People Nearby) works between PCs. The game
uses nn::ldn for the wireless network and plain nn::socket for its own traffic (one UDP socket, port 12345, with
broadcasts); MT Framework's nNetwork session layer sits on top (NEX is linked too, for online play only). Both
APIs are HLE'd at the function level, so no Switch service (ldn:u, bsd:u) is involved:
- runtime/net/ldn.c: nn::ldn. Create Hub -> the host listens on ini [Multiplayer] Port (default 39500, TCP) and
  answers LAN search probes on the same UDP port. Search Hubs -> Scan asks the LAN (broadcast + this computer) and
  every ini Join address (host[:port], comma separated) for the host's NetworkInfo. Joining keeps one TCP connection
  to the host: it assigns node numbers / addresses (169.254.x.n, the host n = 1), pushes NetworkInfo on every change
  (joins, leaves, advertise data) with the state change event signalled, and relays packets between players. The
  game's packets themselves go by UDP to/from the same port when that gets through ("MHGD" datagrams with a per-
  station token; station hello every 2 s keeps NAT mappings open), else - and after 15 s without UDP - through the
  TCP link. Only the host needs a reachable port (forwarded TCP + UDP; TCP alone works). Host gone -> the stations go to state Error (reason SignalLost / DestroyedByUser):
  the game says "Connection lost." and returns to offline.
- runtime/net/vsock.c: nn::socket on that virtual network (UDP datagrams, TCP emulated with SYN/SYNACK/data/FIN/RST
  messages - the link is reliable and ordered). The Switch's values: BSD socket options, Linux errno numbers,
  O_NONBLOCK 0x800. Nothing reaches the host's real network.
- Tested on one PC with two instances (run/ hosts, run2/ joins, 640x360, MHGU_LDN_PORT / MHGU_LDN_JOIN env
  overrides): hub created, found by LAN search and by Join address, joined, both see each other walk in the hub,
  Disconnect and a killed host handled. Not tested yet: two PCs, quests together, more than 2 players.
- The game's network library is Nintendo's Pia (statically linked; RTTI names nn::pia::local / inet / session /
  transport). Local and Online play share Pia's transport (stations, ReliableSlidingWindow, RttProtocol, keep-alive /
  life check); only the session layer differs (pia::local on LDN vs pia::inet on NEX). So Local Play already adapts
  to the measured round trip like Online does - there is nothing low-ping-only to swap out. What did matter: Pia
  expects lossy datagrams, and carrying them over TCP turns a lost packet into a stall of everything behind it,
  hence the UDP path. Tested with MHGU_LDN_LAG=<ms> (received packets held back; on both ends: round trip +2x) and
  MHGU_LDN_LOSS=<percent> (received packets dropped): 300 ms, and 800 ms with 5 % loss: join, both see each other
  move, still connected after a minute idle.
- Online Play entries: nn::nifm is HLE'd as "no internet connection" (runtime/hle/offline.c); Create Hub / Search
  Hubs / Search by ID go back to the menu (the system's error popup is not shown), Friend List is empty. Before,
  nifm's SDK code called a null function (crash).
- MHGU_LOG_NET=1 logs socket setup, =2 every nn::ldn / nn::socket call.
- Kernel fix found on the way: svcWaitProcessWideKeyAtomic re-took the mutex on timeout; Horizon returns without it
  and nn::os takes it itself, so every timed-out condition variable wait (TimedWaitEvent...) left the thread waiting
  on a mutex it owned - forever. Single player rarely times out (a thread or two hung unnoticed); the network
  threads do it constantly. MHGU_DUMP_THREADS dumps now show mutex owners and a heuristic list of callers.

## Reported security issues (2026-12-19, five private advisories, after the 2026-12-17 fixes)

A review of the port's network code (reported privately on GitHub, checked against 0.23.1) found these; each was
confirmed in the code and fixed, and each fix tested in two hidden instances on scratch saves (scratch-sec rig:
two.sh / hubflow.sh into a local play Hub, forger.py as a hand-made station: flood, slow hello, probes, claims,
a station that never reads; temporary test hooks fed messages to the handlers, then removed).
- A part-break pack's count is only checked to be above the game's (partsync.c), and the game's own receive
  (0x2cb22c, netEmAction too) breaks the part again until the count is reached: a break (0x299d64) stops at 14, and
  raises nothing at all while the global flag 0x800 (*(*0x1a38d28)+0xb8, 0x24994c) is up, so a count of 15 held the
  game's thread in that loop for good (seen: "no frame for 10 s"). Now partsync drops a message with a count above 14,
  and a hook on 0x2cb22c (always on, so the game's own netEmAction too) turns a count the part can't reach into its
  own. A count of 1 still breaks the part.
- A hit report's mount byte (who mounted) went into the monster unchecked, and the game indexes its four player slots
  with it and calls through the result (0x476748 from 0x2c7318): it must be 0xff or the reporting slot (hitsync.c).
  A small monster latch's kind is a joint of the bitten hunter (vtable +0xd0 = 0x73aad8: the low byte through the
  model's joint map +0x498, 0xff none, then the joint's matrix is read; a missing joint gives a null matrix): only a
  joint the hunter's map has is followed (emsync.c joint_ok; Zamite's 2 maps to 8).
- Sockets: FD_SET with a socket numbered past FD_SETSIZE writes outside the fd_set on the stack (Linux / Android, not
  Windows' socket lists), and a host took any number of connections, each holding a socket and a thread until its
  hello. Now poll() outside Windows (ldn.c hwait, ryuldn.c), at most 16 connections waiting for their hello (4 from
  one address; the hub server's count only toward the 16), and the hello must come whole within 5 s (a byte now and
  then held a place for ever) and be at most 256 bytes. A Linux test with sockets numbered 1503-1505 (ASan) works.
- LAN search probes were answered with 1,160 bytes to any source address (a 6-byte probe): 4 answers to an address,
  then one every 0.5 s, and 32 a second in all.
- Link sends: the 2 s send timeout was per send() call (a peer that read slowly kept the sender in the loop), and
  sends ran on the game's thread and under L.mu. Now each link has a writer thread and a queue (link_send only
  queues): more than 4 MB waiting ends the link; a goodbye (F_DESTROY) still goes out first, for up to 1 s
  (link_close_flush). Tested with a station that never reads and a small queue: the link was cut, the host's frames
  never stopped.
- Slot claims: a station's UDP datagram to port 47318 went to hitsync in every hub (only crossplay sends reports
  that way) and past aux_from, and aux_from let a who-it-is message move a link to any free slot at any time. Now:
  hitsync takes port 47318 only in crossplay, and there a slot belongs to the address whose Hello named it first
  while it keeps saying so (the Ryujinx and room servers set the sender's address); a link's slot is set once and
  never moves, in the Hub (town 0 or 7) only to a slot our game has a hunter in, never ours or another link's.
- Autokick: bans matched the MAC each station declares (shown to the whole hub) or the account id (worked out from
  the friend code), so a player kicked while saying another's could get that one refused. The hello now carries an
  id made from the friend secret (ldn_ban_id; nobody else can say it); bans match it, and a MAC only between builds
  without one; a hello with a MAC already in the hub is refused; the kick by elimination skips a link that said
  another's slot.
Not done: the host still can't tell which station has which player slot from the game itself (Pia's station table;
the game's own Kick Players reaches the station through a Pia message, not Reject): a station that says a
newcomer's slot before the newcomer does keeps it (two claims: neither is kicked by elimination). Before / after:
the same forged hello, probes, flood and slow hello against the 0.23.1 build reached both games, got 20 of 20
answers, held 20 connections for 5 s, and let a 32 s hello through.

## The rest of that review (2026-12-20, the overview report and the Android one)

Every row that needed no design decision, checked against the code first (some were narrower than reported, a few
wider), then fixed. Tested: a hidden game with the user's mods (six Forge plugins, HD packs) to a hunt and hits on the
dummy, the Insert menu and its ini; two instances in a local play Hub with the forged station (scratch-sec), the host
leaving; the Linux build in WSL to a quest; the Android APK built, not run; `go test -race` for server/; the room,
ryuldn and test_jit/test_lift tests.
- Other players and servers: room server ENet memory comes cleared and no message goes back to its sender (it echoed
  uninitialised heap), its unreliable command kinds are refused (ENetHost.refusedCommands, set by roomsrv.c only),
  unreliable fragments get the reliable path's checks, its loop gives way to stopping and to the reaper; the crossplay
  connection is held with a use count while sent on (a send and a leave freed it under each other) and its reader
  stops on a flag; the bundled Ryujinx server checks the passphrase on connect, takes ids from the OS and hands out no
  MAC still in use; hit report values within what the game's own hits write (reaction kind <= 0x4b, the rank table;
  attacker its own slot; f7 0/1; finite floats; sums held at the s16 ends); latch offsets and scale finite; a link's
  socket is closed by its own reader outside Windows (a number closed under a reader could be the next socket's;
  Windows' shutdown doesn't wake a blocked recv, tested, so there the closer still closes it) and a station thread of
  a network already replaced leaves the new one's slot alone (L.netgen); mod lists 3 at once then one a second per
  link; the welcome's own address must be in the host's /24; room member names terminated; a destroy reason 0-6;
  friend names without control bytes; chat UTF-8 stepped by the bytes actually there. server/: 2 unconfirmed joins
  per address per hub, IPv6 limits per /64, UPDATE/MODS the latest one a second, hidden players out of every list
  (the deployed server is ldn-server-custom: not ported there yet).
- Android: env.txt takes only a list of switches (android.c env_allowed), not MHGU_GAME_LIB, and the debug command
  file is off there; a custom Vulkan driver is the app's own choice, kept in its private preferences with the file's
  SHA-256 (docs/CUSTOM-DRIVERS.md: players re-pick once); a game import refuses a document name with `/` or `..`.
  0.23.3 to 0.24.0 turned every imported driver down ("isn't in .../files/drivers/", #601): vk_driver.c compared SDL's
  resolved folder (/data/data/<package>) as text with Java's /data/user/0/<package>, a link to it. Both are resolved
  first now (driver_path_inside, driver_recovery.c; make test-driver-recovery).
- Files: forge_imgui.ini is read by the overlay itself and only [Window]/[Table] sections in range reach ImGui; mod
  and plugin fonts are checked (sizes, tables) before ImGui, and stb_truetype reads a CFF (.otf) font only within its
  CFF table (imstb_truetype.h "MHGU": the table's length instead of 512 MB, damaged INDEXes and dicts give empty
  buffers instead of asserts; 0.23.3 had refused mods' CFF fonts outright, which broke WishFinder and the Skill
  Simulator, Noto CJK .otf subsets: with 1200 byte-mangled copies of their fonts under ASan, stock stb made 4 memory
  errors and 52 asserts, the patched one none, scratch-sec/linux/stbcff); the updater takes https only and asks GitHub again
  before trusting a saved release that says there is something to install; movies only mov/H.264/AAC in range; the
  NSO loader's LZ4 bounded; temporary files created exclusively; UNC and device paths refused as save folders.
- Mod code reaching the host: a 4 GB guard is reserved after the guest window (PLAT_GUEST_GUARD); IPC counts and
  buffers, svc handle types, map lengths and SetHeapSize (under g_klock) checked; VLDM/VSTM and odd Q registers bounded
  in the interpreter (the JIT calls the same ops); libc thunks' spans in the window; texel, texture upload, audio
  sample count, vsock, am storage and fs paths (no `..`, `\`, `:`) and writes bounded; cmd_ptr only for an allocated
  extra slot; plugin ImGui: pointer, size and internal fields read-only, enums, buffers and counts range-checked, number
  formats filtered, no file writes, shell opens or ini/log files (reading: RomFS files and, since 0.23.5, the port's
  own mhgurecomp.ini, which Better Monster Information reads for its settings and 0.23.3 had refused), an unknown texture id draws nothing; Forge's thread
  blocks kept on the host; inflate's state checked first (its first version refused a real stream: wnext is unset while
  there is no window, seen at the title).
  A plugin's change to a read-only ImGui field is logged once per field ("a plugin changed ImTextureData at +79..."),
  not for ImGuiIO and the like. ImTextureData.WantDestroyNextFrame is writable again (2026-12-23) in a texture the plugin
  made (OWN_WRITABLE, tools/imgui_thunks.py): Better Monster Information retires each part diagram with it before
  loading the next, and without it ImGui's SetStatus(Destroyed) asked for the texture again, so every diagram after the
  first stayed "..." (#583, 0.23.3 to 0.23.5). A font atlas's textures keep it read-only: ImGui would free one in use.
- Not from that review, though reported with it (#582): Armor Fusion wants the game's own first instruction at 0x75bac0,
  which Wishlist and Skill Simulator hook, and GU Reward Box at main+0x56e808, which Better Skillinfo hooks. Both refuse
  the same way on 0.23.2. Reward Box starts when it loads before Better Skillinfo; Armor Fusion hooks after every
  plugin's start, so no load order helps.
Not done (decisions): the friend secret sent in plain to the hub server, passcodes enforced by the joiner only, direct
UDP's address exchange on by default, mod/cheat lists shared without a setting, NVN host pointers in guest memory (a
handle table), the remaining imgui_internal thunks, hardening flags and release builds without the debug switches,
zstd's version (the reported CVE couldn't be checked), the station <-> player slot map from the game.

## Internet hubs through a hub server (2026-10-29, branch feat/ldn-server)

Local Play over the internet without port forwarding, for friends (matchmaking key) and strangers (public), through
our own lobby / relay server (server/, Go, stdlib only; server/README.md: build, run, self-host, Docker, systemd).
Plan and security notes: docs/research/internet-hubs.md.
- ini [Multiplayer] Server (empty: LDN_DEFAULT_SERVER in config.h, the public server below;
  Off: none; host[:port], default port 39510) and Key (matchmaking key; empty: public). Both in the settings menu
  (Multiplayer page) and live (config_live_ldn; until 2026-10-29 the menu saved them but the game kept the start-up
  values): Scan / Join read them each time, a hub at each (re)connection to the server. MHGU_LDN_SERVER /
  MHGU_LDN_KEY env overrides for tests.
- What the player sees of the server (ldn.c hub_report): a notice at the top of the screen for 7 s (overlay_notice,
  drawn on ImGui's foreground draw list, so it shows with or without a menu open and takes no input) when the server
  is not found / unreachable / lost / busy / another version / refuses: hosting ("your hub is not listed online",
  once per failure, and "listed online again" when it comes back), searching ("only hubs on your local network",
  every search, but not twice within 10 s), joining (every failure; "the host did not answer" too). Texts are in
  settings_locale.h (UI_TEXT in ldn.c; tests/test_settings_locale.py checks them). The Multiplayer page has a
  "Check hub server" row: LIST with the server / key being edited (ldn_hub_check, a thread), showing "Online, N ms,
  N hub(s)" or the failure; before a check it shows the last state the game's own searches / hub saw for that server.
- Key -> room: first 16 bytes of SHA-256("MHGURecomp matchmaking key:" + key, spaces around it trimmed), all zero
  without a key (updater/sha256.c is linked into the game for it). Android without a key: the room of the key
  `public-phone`, so phones don't meet PCs in public, and no key reaches the all-zero room; PCs can still enter that
  key by hand, and the check is only in the client. The server lists a hub only for requests with the
  same room and link PROTO_VERSION; JOIN with another room answers "not found".
- Host (ldn.c lobby_thread): Create Hub also lists the hub (HOST with its NetworkInfo; UPDATE on every
  push_info_locked change; PING every 15 s; reconnects after 10 / 30 s). For each INCOMING ticket it opens a second
  connection (ATTACH), and the spliced socket goes to the same station_thread as a LAN connection. If the ini Port is
  taken, hosting with a hub server falls back to a system-chosen port (online only).
- Station: Scan asks the server (in a thread while the LAN is searched); a hub found both ways is joined directly.
  Connect to a listed hub = JOIN, then the usual F_HELLO handshake over the spliced connection.
- UDP through the server: datagrams prefixed "MHGR" + pair id + own secret (Link relay_pair / relay_secret); the
  server passes the rest to the other end. The host sends a bare prefix every second until the station's hellos come
  through, so the server knows where its end is. TCP fallback as before.
- Direct UDP by hole punching (2026-11-08, research/internet-hubs.md step 4): ini [Multiplayer] Direct (default On,
  live, settings menu "Direct connections"; MHGU_LDN_DIRECT env). The user decided (2026-11-08) that direct may be
  the default in public hubs too; Off stays as the relay-only option. Each end of a relayed link sends the server a
  32-byte "MHGQ" query over its relay socket; the server answers "MHGP" (same size: no amplification) with the other
  end's public UDP address and the pair's direct key, only once BOTH ends asked (Direct = Off on either end: no
  address is ever given out) and never relays a query. Direct datagrams start "MHGR" + pair + direct key (like
  relayed ones with the sender's secret) and must come from the address the server named: anything else reaching
  the port straight from the internet is dropped. Then the host sends U_PUNCH and the station direct U_HELLOs (200 ms
  for 15 s, then 2 s); the station's direct path is up when a direct hello is answered, and its hellos then carry
  UF_DIRECT_OK, which brings the host's up. Game packets go direct while it is up, each packet by one path only (no
  duplicates); the relay stays up beside it (relay hellos every 2 s, direct hellos every 1 s also keep the routers'
  mappings open). Liveness counts only two-way proof (station: answers to its own hellos; host: the station's hellos /
  packets, whose UF_DIRECT_OK says ours arrive): 3.5 s without and that end goes back to the relay, asks the server
  again at once (an address change after a Wi-Fi / mobile switch) and punches fast again; coming back to direct after
  a fall takes 3 answers (no flapping). The log says why there is no direct path: the other end never offers one
  (Direct Off, older game or server) after 30 s, or 15 s of punching got nothing (symmetric / CGNAT, firewall). The
  station's UDP socket is no longer connected (it hears the server and the host); SIO_UDP_CONNRESET off on Windows.
  Old servers forward the query as data and the other end ignores it; old peers never ask: both stay on the relay.
  No on-screen indicator yet (logs only).
- Debug: MHGU_LDN_RTT=1 (both ends): hellos every 250 ms carry the station's clock and the answer echoes it; every
  10 s the station logs the round trip per path (relay / direct) and both ends log their game packets sent /
  received per path (direct, UDP via server or LAN, TCP). MHGU_LDN_BLOCK_DIRECT=<s>[-<t>]: direct datagrams ignored
  from s s after a link starts (0: always, a symmetric-NAT stand-in), until t s if given (a passing outage).
- Measured (2026-11-08, two instances on this PC, ~10 game packets/s each way): through a local server, relay round
  trip 0.22-0.28 ms vs direct 0.13-0.16 ms, and after punching every game packet went direct (0 through the
  server). Through the public server (Direct Off, test key): relay round trip 10.5-12.8 ms avg, 9.2 ms min, which is
  what the relay adds over a direct path between two players on this PC's line; across a country / ocean it adds the
  players' two legs to the server. Fallback tested: punching blocked from the start (stays on the relay), direct
  broken mid-session either way (both ends back on the relay within ~4 s, packets kept flowing), the player with
  Direct Off (the host never got its address). Not tested yet: two PCs behind real NATs, a hunt over the direct path.
  Scripts: session f782a77e scratchpad (start.ps1, route.ps1, scenario.ps1 -hblock / -jblock / -hdirect / -jdirect).
- Hardening on the way: every NetworkInfo from the network goes through info_sane (counts / sizes in range, strings
  terminated, node ids = index) before the game sees it; a WELCOME's node number is range-checked (was an out-of-
  bounds read); F_REFUSE results other than nn::ldn's become ConnectionRejected.
- Tested on one PC (server on 127.0.0.1, run/ hosts on port 39500, run2/ on 39600 so LAN search can't find it, key
  "friends"): hub listed, found by Search Hubs only through the server, joined (game packets by UDP through the
  relay), both see each other in the Hub, the listing follows the player count (1/4 -> 2/4 -> 1/4), a killed station
  is seen leaving, Disconnect delists the hub, other keys / no key see nothing. Server: `go test ./...` (keys,
  versions, splice, UDP relay incl. a forged secret, rate and per-IP limits, a host that never attaches). Not tested
  yet: two PCs / real NAT, a hunt through the relay, more than 2 players. Note the joiner needs the host's hub type
  unlocked (Hunters' Pub = G Rank).
- Public server (2026-10-29): (server address was here). If you are making a publicly distributed fork, please ensure that you change the default server address *if* your fork isn't network-compatible. If it is network-compatible, then feel free to use it. If it's not network-compatible, please use a different (or empty) default server.
    - Additionally, if you are also building for Android or iOS (mobile), please ensure that *if* you use the default `morerokk` server: "no matchmaking key" on mobile always instead passes `public-phone` as a matchmaking key. This is to ensure gameplay remains stable on PC, while still allowing players to opt into crossplay by specifying a matchmaking key themselves.
- Two-instance test: scratchpad mp_start.ps1 (-port / -server / -key), hub_route.ps1 (loads the save; -mode host
  stops at Create Hub settings: A on "Hunters Hub", LEFT to "Wycademy Hub", A, X; -mode join opens Search Hubs),
  hublist.py <key> (what the server lists). The run\ save starts on the airship: ZL = Multiplayer menu.
- How many hubs Search Hubs shows (2026-10-30): the game asks Scan for up to 24 (the scan log line says "room for
  N") but its Join Hub list shows at most 18: 6 a page, 3 pages, RIGHT past the last wraps to the first; the 19th
  on are never seen. Measured with a stand-in server (scratchpad mp/fakehub.py: HOST / LIST on 127.0.0.1, LIST
  answers 20 copies of a real hosted hub, each with its own session id, bssid and hunter name "Hunter NN") and two
  instances on copies of testsave\save_0 (ports 39500 / 39600, test key): pages 1-3 held Hunter 01-18. So the order
  matters: LAN / Join hubs first (ldn_scan), then the server's (server.go list: hubs with a free slot first, then
  the fuller, then the newest). Since then (server.go list) the server's ListMax is 18 and, with more hubs than
  that, each LIST is a random 18 (shuffled, hubs with a free place kept before full ones), then sorted as before: a
  Retry shows others.
- Hunter Search networks apart (2026-11-12): with Hunter Search on (R in a village or the offline Hub / Hunters'
  Pub) the game hosts a 2-player network for ~10 s, scans, and hosts again, as long as it is on; each of those was
  listed on the hub server like a hub (the "6-10 s hubs"). A public LIST then held 12 hubs and 6 of them, so Join
  Hub showed 2 pages instead of 3. They have room for 2 and 0xFF at advertise byte 0x1C (hubs: 1, a 2-player hub too, checked;
  0x14-0x1B is the constant 0x90abcdef 0x12345678). The game scans
  for 24 and its Hunter Search list has 6 rows, so most likely 18 hubs + 6 Hunter Search players (not seen in its
  code). Since then (server.go huntSearch / pick) a LIST answers up to ListMax hubs, then up to ListSearchMax (6) of
  those networks, each kind picked and sorted the same way; they come last, so whatever doesn't fit is theirs.
  Hunter Search showed 0 players between two port games even with different hunters (shared account id?).
- Passcoded hubs last (2026-11-08): MHGU's advertise data (NetworkInfo +0x26C, 200 bytes) has a u16 passcode at
  +0xC0: 0xFFFF = none, else the 4-digit code in bits 0-14 (1234 = 0x04D2), bit 15 set for "Everyone", clear for
  "Exclude Friends" (measured: open 0xFFFF, Everyone 1234 = 0x84D2, Exclude Friends 0000 = 0x0000). server.go list
  ranks hubs: room and no passcode, room and a passcode, full, full with a passcode; both the random choice and the
  sort go by rank, so passcoded hubs only show when open hubs with room leave places (user's call: private groups
  should use a matchmaking key). Hosting asks the code by text entry (control "type 1234" + "textkey enter").

## Event camera pans skippable with A (2026-10-21)

Entering a village / hub area when something is new plays an event (rScheduler, arc/ev/*.arc, path
event\village\event_vNNN...) that pans the camera past the NPCs; the original can't skip it. runtime/hle/evskip.c,
hooked at uScheduler's update (gen.py PATCHES 0xb66164): A sets a playing event scheduler's speed to 30 (uScheduler:
+0x34 frame, +0x3c speed, +0x40 paused, +0x41 loop, +0x54 rScheduler, path at +0x08), so it plays out in a moment
and what it does at the end still happens (log: "[evskip] skipping <path>"). Looping stage schedulers and paused
ones are left alone. Tested with a new character's arrival in Bherna (event_v002): A during the pan -> the chief's
greeting about a second later, the dialogue then advances normally. Other events (new facility / NPC pans, story
scenes with dialogue in the middle) not tested.

## Small monsters synced in multiplayer (2026-10-21)

The original game syncs small monsters' HP / deaths only; each player's game runs their AI, so players see them in
different places. runtime/net/emsync.c makes the first player in a zone their owner (the game's own large-monster
mechanism: flag 8 sends netEmAction, monster +0x7420 says who runs it, the others replay); ini [Multiplayer] SyncSmallMonsters (default On; Off from 2026-10-27 to 2026-11-03, after
reports of synced small monsters that stop attacking and of players dropping: see "Monsters' attention scores" and below).
Tested with two instances: positions agree within centimetres, hand-over when the owner leaves works. 3-4 players and two PCs
not tested yet. Research, data layout and test details: docs/research/small-monster-sync.md.
Fixed 2026-11-04: small monsters ignored players with sync on: it forced flag 0x80 (species data, no attention scores) on all of
them and left followers running their own AI. Jaggi and Rhenoplos now target and attack both hunters, the same on both games.
Fixed 2026-11-03: players dropping in some zones (Volcanic Hollow zone 7): uEms100 restarts its first action every update,
and a master's copy would send each restart. Such a monster is now left out of the sync.
2026-11-23: flood cap. After a new report of drops on area entry in Volcanic Hollow (not reproduced; uEms100 turned out to be the
map's breakable rock), any small monster sending more than 20 actions a second, or whose actions arrive faster than that, is
dropped from the sync for that zone visit on every game, so a looping monster can no longer take the link down whatever triggers it.

## Text entry (2026-10-21)

Text entries use the inline keyboard (nn::swkbd::InlineKeyboard: the only one seen called; the game draws its own box
and shows the text it gets through the changed-string callback). runtime/hle/swkbd.c + runtime/textinput.c: while
it is shown, the physical keyboard types (SDL text input: any layout, accents; Backspace, Ctrl+V paste), Enter
confirms (decided-enter callback), Escape cancels; the keys don't act as controller buttons meanwhile, and the
controller can confirm with Plus or cancel with B. AppearArg +0x20 = max length (names: 10); SetInputText gives the
current text as UTF-16 inline (re-editing starts from it). Callback argument: UTF-8 text at +0, length +0x7d4, cursor
+0x7d8. Invalid UTF-8 handed to the game hangs it (seen: its decoder loops), so only valid UTF-8 goes there. Tested
on character creation: typing, Backspace over an accent, the 10-character limit, re-editing, Escape; the Palico
name entry (same calls) and chat not tested. The full-screen keyboard applet (ShowKeyboard) is not used by the game
as far as seen; it still answers "Hunter". MHGU_CONTROL "type <text>" / "textkey enter|escape|backspace" for tests.

User words (fixed 2026-10-24): the game hands the keyboard the character's earlier entries as suggestions
(InlineKeyboard::SetUserWordInfo; its keyboard manager, state machine f_a62570, state 8) and waits in state 5 for the
released-user-word-info callback before Appear, giving up after 0x38e frames (~15 s: a dimmed screen, no box, and
Edit Name dead until a restart). The callback was never called, so item set names (and any entry with user words)
failed for characters with entries typed on a Switch; characters made in the port have none and went straight to
Appear. Now Calc calls it right after SetUserWordInfo. Red herrings on the way: the same dialog loads
nativeNX/arc/swkbd_eu.arc (not in the game's RomFS on a Switch either: "path not found", harmless), and the bug
looked Linux-only (it is per character: the Linux tester and the test save had Switch-made characters).

Hidden entry lock-up (fixed 2026-10-26): the 10-24 fix also called the released callback after UnsetUserWordInfo,
which the game's keyboard manager calls after every entry (state 9). The callback (f_a63d00) sets state 6, "words
back: show the keyboard", so every entry reopened 4 frames after it closed, with nothing on screen: the keys typed
into it instead of moving the menu (character creation right after the name), the manager stayed busy, and Escape
only closed it for it to reopen (the players' logs: "inline keyboard shown" again right after each "entered" /
"cancelled"). Unset releases nothing now (the words went back right after Set). Manager states (+0x2ec8 of the
keyboard object, f_a62570): 2/4 open (4: Set the user words -> 5 waits for the callback), 6 show (f_a62d88: input
text, cursor, Appear) -> 7 -> 8 shown until Calc returns 1 -> 9 (Unset) -> 3 ready; 10-12 finalize and re-initialize.

## Monster HP by the number of hunters (2026-10-21)

ini [Monster HP]: factors on large monsters' HP in Hub-type quests for 1-4 hunters (default 1 = original), plus
`Quest<number> = f1, f2, f3, f4` to set one quest apart. Only HP and part HP change (part HP: see the end of this section). A quest gives each large monster a row
of the difficulty table (resident.arc enemy\resident\em_nando_tbl, "NAN": u32 magic, version, row count, then rows
of 8 floats: HP, attack, defense...; cQuestData mVitalTblNo_N / mAttackTblNo_N / mOtherTblNo_N pick rows, and the
game moves the HP row a little per quest, e.g. 17 -> 16..19, with the size). Max HP = base HP (dtbase) x row[0], set in 0x2c04a0 /
0x2c04d8, both through the row getter 0x2baaac (monster, column 0 HP / 1 attack / 2 other), which is hooked
(runtime/hle/hpscale.c, fnhook): for column 0 it returns a copy of the row with only the HP float scaled. Village
quests are left alone by number (below 10000, Village Prowler 100000-109999); hunters = sQuestSelector's join count
(+0xd750). Multiplayer: each game computes HP itself, so the hub's host sends its settings (F_AUX, magic 0xE6) and
clients use them while in that hub. Data: sQuest *0x1a8ad90 (+0xa4 cQuestData, +8 quest number), sQuestSelector
*0x1a8ae38. Tested (two instances, Tackling the Tetsucabra, quest 10107, base HP 4000): solo x0.6 -> max HP 1392
(= 4000 x 0.58 x 0.6); two hunters, host 0.5 / client's own 3.0 -> both 1340 (= 4000 x 0.67 x 0.5). Village quest
exclusion and 3-4 hunters not tested in game. MHGU_LOG_HPSCALE=1 also logs the resulting max HP and each part's HP.
Part HP (2026-11-08): row +0xc (4th float, read through column 2) is the quest's multiplier on part HP: flinch HP
(0x299db8, rec+0x3be), sever HP (0x29d1a8, rec+0x3c0) and the monster classes' own part code; a part breaks after a
number of flinches. The hook scales it with the HP factor (HubHP included), capped at x16: the values are 16-bit, read
signed, and the largest base in the game is 1600 flinch / 1500 sever. Monsters so flinch as often per HP lost as in the
original game. Tested (quest 206, Great Maccao, hook forced to the from-Hub case because the test save starts in the
Village): flinch HP 114 / 171 / 123 / 95 at x1, 57 / 85 / 61 / 47 at x0.5, 1920 / 2880 / 2080 / 1600 at x40 (the
cap, row x16 of bases 120 / 180 / 130 / 100). Not tested: cutting a tail in play, multiplayer.

## Village quests in the Hub (2026-10-22)

ini [Village Quests] VillageQuestsInHub = On (default): at the Hub's or the Hunters' Pub's quest counter, L / R in
the rank menu or the star menu switch to the Village quests (the village counter's own menus: Training, Low 1-6,
High 7-10 stars, Urgent; what the save's village progress has unlocked) and back. runtime/hle/villagehub.c has the
mechanism: the counter's quests are sQuestSelector's list, built by a job from quest\quest_group through the filter
0x5b8090 with the area type (sGameControl +0x4c: 0 Hub, 1-6 villages - all Village quests are pooled -, 7 Pub) as
the counter type; categories and the counter UI's layout also go by the area type, so in Village mode those
functions run with it reading a village. A switch runs the list job again (0x5b7fd8 / 0x5b8070), builds the
categories anew (0x5ba8fc: they hold quest numbers, made from quest_group and the area type, not from the list) and
puts the UI back to its first state (+0x3c = 0). The counter UI sees a village only in its menus (states 0-2): with
the whole UI flipped, a Local Play hub's list came out empty (and the rows held the old categories' Hub quests).
Joining a posted quest looks its data up in the list (0x5ba50c): a quest from the other list is loaded on demand
(rQuestData loc\quest\questData\questData_<n>, resource manager *0x2326a64 vtable +0x30, mode 2) and appended -
before that the joiner had to switch to the same list ("You do not meet the requirements"). Only a quest its own list
would hold for this save is loaded (2026-12-10): the filter 0x5b8090 again, with a village's counter type for a Village
quest (plus the unlock check) or the area's own for the rest; it only compares the number with the save's star ranges.
And nothing is loaded while the categories are built (0x5b85d8, departures included), which looks up every quest
number of quest_group (0x5b9430): before, each departure from the Hub or Pub loaded whatever the list lacked until it
held 864 (issue #452's log: 230 G-rank quests, never in the Hub's list for any save - the full testsave lists 584
there too; a Pub run here: 50 Village quests, list full).
Quest numbers: group *
10000 + star * 100 + index (0 Village, 1 Hub, 2 Arena, 3 Village training, 4 Special Permit). HP: a Village quest
started from the Hub or Pub gets [Village Quests] HubHP (default 2.0, 1.6 since 2026-11-16, 1.5 since 2026-11-20) first, then the [Monster HP] factor for the number of
hunters (runtime/hle/hpscale.c; the host's values in a hub, sent with the others). Tested (2026-10-22, two
instances, the user driving): the switch both ways in the Pub and a Local Play Hub, the Village ★1 list in an online
hub, a village quest (101) posted by the host, joined by the client from the Quest Board, both departed together;
then (HR72 saves, both in the Pub) Vaulting Outlaw (206) posted from the Village list and joined by a client in Hub
mode (loaded on demand): Great Maccao max HP 860 in both games (row x0.43, x2.0 HubHP, x0.5 the host's 2-hunter
factor). Not checked yet: that clearing such a quest counts in the village (the clear is kept per quest number, so
it should), finishing a quest together, 3-4 hunters. Unlocks: a village's counter lists all Village quests of its
star ranges and only hides the locked ones in its menus (0x74af8c(quest, 0xff, 0) = unlocked in this save), and
the board's join only asks the list, so (a village never being online) nothing stopped joining a locked one. In
the Hub / Pub, locked Village quests (groups 0, 3, 10) are kept out of the list and out of the on-demand load: the
board then says "You don't meet the requirements to join this Quest" and shows it greyed. Tested (2026-10-23, host
HR72 hosting a Wycademy Hub, client a new HR1 save with only Village 1 star): Defiant Maccao (728, 7 stars) and A
Fungal Hunt (105, a 1-star quest the client hadn't unlocked) refused; Find the Ferns (101) joined. A Forge plugin
could do the same (same hooks), but the HP part is the port's own.

Chinese text (2026-11-09): Village quest names and descriptions came up in English in the Hub and Pub when the save's
language is Simplified or Traditional Chinese. A quest's rQuestData holds its text in 7 languages (mMessage_eng ...
_chS); the list job loads it from the loose files, but chS and chT were added by a title update and have no loose
files. Their text is only in the bundles an area keeps loaded (loc\arc\quest\vq for area types 1-4 and 6, gq and gq2
for 0 and 7: the picker 0x35339c), and the Hub never loads vq. villagehub.c now holds vq (rArchive DTI 0x2324df0,
getResource, then wait for bit 0 of +0x50: the call only starts the load) from the list job's start 0x5b7fd8 while a
Hub / Pub counter is in Village mode, and for an on-demand load of a posted Village quest; released with 0xa87660.
Only for language 7 (chT) and 8 (chS): for the other five, vq's text and rQuestData are byte-identical to the loose
files (checked for all of vq, gq, gq2). Not in vq, so still English in Chinese: quests 712, 819, 827, 1008, 1014-1016,
1043 (their text is only in their own q arc; a village has the same limit). The language is sGameControl +0xa5 (table
0xd359a8: 1 eng, 7 chT, 8 chS), saved with the game and taken from the system language only when 0; no menu changes it.
To test: control "poke" the byte to 8 (keep the word's other bytes), Quit Game and save, restart. Tested (HR72 test
save, Pub): before, English names at the Village list; after, Chinese names, objectives and locale, also after Village
-> Hub -> Village; departing on a Village quest and abandoning it works with the bundle held; English run unchanged.

Empty Village list after an area load (2026-11-09): coming back from a quest with the Village list still selected, the
counter's star rows were empty until L / R was pressed twice (in every language). The list job an area load starts
(0x20fdc4) listed 8 quests instead of 402 (selector +0x28; the job had finished its scan, so the filter refused them;
the filter's locked-quest test is the likely reason, not proven). Building the categories as a village at the stage's
start (0x5ba8fc, hooked as a test) changed nothing. villagehub.c now marks a list made by an area load in Village mode
as stale, and ui_update makes it again, as a switch does, the first time the counter's rank or star menu is up: 69 ms
once. The reload log prints the number listed. Tested (same save, Pub): Village list, departure on quest 702, abandon,
back to the counter: 402 listed, star rows there, names in Chinese.

Quests leaked at each switch (2026-12-26, #573): the list job (0x5b7cf8) frees the list's array, not the quests in it. The
game releases those itself when an area is left (0x5b651c, the loop at 0x5b65bc) and runs the job once per area load, so
every L / R switch left each listed quest loaded for good: 8 resources a quest (questData and its text in 7 languages). The
resource manager's table of loaded files (manager +0x4034) has 3072 buckets of 5, and an insert that finds no room
(0xdcb658) is dropped without a word: the file loads, but no lookup finds it, so a hunter has no body or can't move. It
takes a long list: Definitive Edition has 1106 Hub and 547 Village quests. Seen: 15355 of 15360 in use as the armour lookups
failed. reload_list now releases the old list first, as the game does. 5 switches, then quest 1080: 15201 in use and no
hunter before, 3571 after, as without a switch.

The table four times as large (2026-12-28, runtime/hle/restable.c): a log of 0.24.2 with 18 mods (Definitive Edition with 1106 Hub
quests, HD packs, Skin Loader, Frontier weapons) had the same failure with the switch above off: every return to the Pub after the first quest,
hunters and Palicos without a body. An insert tries 33 buckets, so it only fails when nearly all 15360 slots are taken; Definitive
Edition's Hub list is 8848 files, a town 2400, and something in that set of mods keeps some 3000 to 4000 more from the first quest on. What
does isn't known: Definitive Edition 6.0.0 alone, with or without HD packs, has 10359 before and after the same quest (11401).
The table now has 12288 buckets of 5 (61440 files), at +0x2d000 behind the manager's own data (the manager 0x69000 bytes instead of
0x2c458). All the code that uses it is in 0xdc6b44 - 0xdcbbf0; its 68 words are in restable.inc, read by gen.py (make gen) and
put into memory at startup, for functions that a mod has run in the interpreter. The log lists the kinds of files loaded ("[load]")
when there are more than the game has room for, and when an armour's model isn't found: that names what is kept.
partmodel.c also reloaded a part for ever when something kept asking for it (244 times each in that log, 14 s a visit): once given
up, it is left alone until it hasn't been looked up for 5 s. Tested (scratch-de2, Definitive Edition 6.0.0, 7600 files never let go of,
quest 11401 and back): before, 15360 in use, a black Pub and broken hunters (with more kept, a crash as the quest loads); after,
16791 in use, everything there, the same with eight of the functions interpreted. Without mods and without files kept: the same
counts as before.

At the switch the menu was also gone for a frame: the counter's guide check (0x982e70) skips the state's step in the frame
the guide's preset (+0x243c) changes, and state 0 has its own (2). ui_update now sets it along with the state. And with the
Target panel open (+0x2438) state 0 never ran, so L / R there locked the counter up: they are ignored until it is closed.

And the game stood still for a switch (0.18-0.21 s, Definitive Edition): the hook waited for the list job, which has its own
thread. Now ui_update lets the game go on and leaves the menu alone until the job is done. Two things were left in the frame
of the change: building the categories (0x5ba8fc) looks each listed quest up from the list's start (20 of 38 ms, now from
the last one found), and the Hub's rank menu asks 240 quests' unlock scripts (0x5b2174, 0.2 ms each: 45 ms). Other menus of
the game open a cache for those (0x5d8028 / 0x5d806c, 1024 answers), the quest counter doesn't; it isn't used here either, as
the list job's thread asks scripts too: villagehub.c keeps the answers itself, from the counter's opening on. The longest
frame is now 12 ms to the Village list and 27 ms to the Hub's (12 of it 0x723da4, asked for each quest).

The wait ends after 5 s (2026-12-26): a quest whose file fails to load (a damaged or badly modded one) never gets its loaded
bit, so the list job never ends, and the counter was locked up for good. The menu then goes on with the list as it is; L / R
are ignored while that job runs, as starting it again (0x5b7fd8) waits for the old one to end and hung the game. If the job
was only slow, the menu is made again when it is done. Tested with 16 zero bytes as questData_0000101.ext, and with a job
held up for 8 s.

Definitive Edition's Village quests missing after an area load (2026-12-26): with the Village list still selected, the
counter's first opening listed 481 quests instead of 547, until L / R was pressed twice. The mod unlocks a quest of its own
when its star's category holds an unlocked one of the game's, and the categories were still those of the area load's short
list, which has few of the game's (above: their unlock script isn't ready then). reload_list now empties them first
(0x5ba8fc with the list released, 0.2 ms). The mod asks for them on the list job's thread, where category_get changed the
area type for the whole game: it no longer does there.

Maps (2026-11-05): a Village quest's supply box has one Map (0x6b3), a Hub quest's four. Started from the Hub or
Pub (hpscale's test, `hpscale_village_from_hub`), it gets 3 more in the box's last empty slots. Supply data: the
quest arc's quest\supp\supp_<n> (rSupplyList, DTI 0x1a8acf0): f32 1.0, u32 count, then entries of 40 slots
{u16 item, u8 count, u8 group} (in memory 0xa4 B: +4 items, +0x54 counts, +0x7c groups; a nonzero group starts a
delivery's items, 0 continues the previous). The box is sQuest +0x1a54: +4 cQuestData, +0xc 40 x {u16 item, u16
count}, +0xac next slot, +0xc0 a bit per slot that is in the box now. 0x5abc00 (quest start) clears it, 0x5accbc
copies group 0's non-empty items from slot 0 (bits set), and 0x5ace14 the deliveries' after them (bits clear until
they arrive; delivery kind 4 from slot 32 on: Find the Ferns, 101, fills 32-39 so). Hooked after 0x5ace14: the maps
go in the last empty slots (101: 29-31), so they never take a delivery's place. Tested with the hub test forced in
101 (MHGU_VQ_TRACE=1 logs the box): maps in 29-31, bits set; not yet seen in the box's menu, nor in multiplayer.

## Urgent quests count for everyone (2026-11-01)

ini [Multiplayer] ShareUrgentCredit = On (default, applies at Save): an Urgent quest someone else posted counts for you
when you clear it, if you have unlocked it yourself. runtime/hle/urgentcredit.c has the mechanism. A clear sets the quest's bit in the save's clear flags
(the object behind the GOT slot 0x1a38d88, +0x42c; 0x723da4 tests, 0x723f30 sets) in 0x588d40, called once at the quest's end.
If the game isn't the poster's (0x5ae3b4: online, and sQuestSelector +0xd788 != +0xd789), three checks can skip it:
0x5ae75c Urgent (sQuest +0xb8 bit 12, from cQuestData mFlag +0x10c bit 0), 0x5ae768 Special Permit (group 4, bit 19),
0x5a3424 a quest of requesters 5-8 and 12 (mRequestVillage +0xd) that the save hasn't unlocked. The hook makes the first
say no if 0x74af8c(quest, 0xff, 0) says the quest is unlocked, the counters' own check for showing a quest. It runs the
quest's unlock script (0x5b2174). That script reads no clear flags: for an Urgent one progress flag decides (found by
zeroing each byte in turn: +0x501 of the object at GOT 0x1a390e0 for 206 and 303, +0x50c 10216, +0x50d 10307, +0x5af
11204), and clearing every quest's flag on a new hunter unlocks nothing. Which code sets those flags isn't known; 10216's appeared after a new hunter's 1-star key quests were cleared. The
script module (vm +0x8d0) is not loaded during a hunt, when the script always says no; it is again on the result
screen, where 0x588d40 runs. 0x74af8c also goes by a table of quest variants (0x182cde4, bits at +0x35d4): Sky Render
11401 and 1005 read locked after their clear, when their replay versions take their place. In the quest files mFlag is the file's last u16 (the language references before it have variable length): bit 0
is on 28 quests: 206, 303, 402, 501, 601, 620, 713, 806, 906, 1005, 1017, 1018, 1019, 1026, 1039, 10216, 10307, 10335,
10531, 10606, 10608, 10710, 10722, 10768, 11204, 11319, 11401, 11432. Special Permit quests stay the poster's (since 2026-11-26 unless ShareDeviantCredit, below). Other
things only the poster gets, unchanged: the contract fee back (0x5c7274) and the cutscene-seen flags (0x34e4d8,
0x34fb60). Each game decides for its own save: nothing is sent, and the host's setting doesn't matter.

Tested (2026-11-01) with a temporary harness, not committed: a quest loaded by MHGU_QUICKHUNT on a scratch save, sQuest
+0x50 set to 3 in the hunt (the game's own clear and result flow then runs), the bit forced to 0 at the start of 0x588d40,
0x5ae3b4 made to answer "not the poster". Quest 206: testsave/save_0 On (key absent from the ini) -> set; the same with
the progress byte +0x501 zeroed -> not set; a new hunter (testsave/newsave) -> not set; save_0 Off -> not set, as in the
original; the new hunter as the poster -> set. Quest 101 (not Urgent), the new hunter -> set. 
Tested in a Local Play hub (2026-11-01, two instances on one PC, the user driving): host John Rise (HR83) posted The New
Tenant (10216), joined by a new hunter whose 1-star Hub key quests were cleared solo, so that it had appeared at their
counter. An insta-clear cheat (sQuest +0xec = 0x29) on the host ended the quest for both. The joiner's log: "[urgent]
quest 0010216 cleared, posted by someone else: it counts here too"; back in the Hub "Hunter Rank 2 unlocked!", the 2-star
quests unlocked, and new NPC dialogue. Not checked yet: a joiner who hasn't unlocked the Urgent, in a real hub (only
through the harness above; the board may refuse them first).

Deviant quests (2026-11-26): ini [Multiplayer] ShareDeviantCredit = On (default, applies at Save) does the same for
Special Permit quests (numbers 4MMLL, deviant MM 1-18, level LL 1-16; 13-18 start at 11), in the same file: 0x5ae768
(sQuest +0xb8 bit 19) says no when 0x74af8c says the quest is unlocked. Only its call from 0x588d40 (return address
0x588dc0) is changed: 0x373110 asks it in a hunt to pick a damage multiplier from a table (0x1824bc0, 4 rows x 3
columns: column 0 when 0x5a8d68, quest data +0xf, is below 2, else 1, or 2 for Special Permit; values 0.5 down to 0;
only for attacks with +0x6d = 2, probably a monster's; the hunter count plays no part). A level's clear
flag is what unlocks the next one (0x74af8c read 40102 locked before 40101's bit was set and unlocked after, on the
result screen). ShareUrgentCredit never covered Deviant quests: none has the Urgent bit, and with it On and
ShareDeviantCredit Off a joiner's clear didn't count. Tested (2026-11-26) with a temporary harness, not committed: a copy of
testsave/save_0 (every Lv1 unlocked, nothing cleared), Hub offline via the World Map, control-file "depart 40101", the
instant-clear cheat; at 0x588d40 the quest's bit cleared first and 0x5ae3b4 made to answer "not the poster" for that
call. As the poster: 40101 set, 40102 unlocked. Not the poster, On: "[deviant] quest 0040101 cleared, posted by someone
else: it counts here too", set, 40102 unlocked. Off: not set. 40102 (locked), On: "not unlocked in this save", not set.
Rig: C:\MHGURecompile\scratch-deviant (hunt.sh; the harness code isn't kept). Not checked yet: two real players.

## Late join: a quest joined after its host departed (2026-12-28)

runtime/hle/latejoin.c (its header has the design), `[Multiplayer] LateJoin` (default On), the settings' Hub page. Every
game says once a second which slot it plays and that it can do this (F_AUX 0xED: slot, version, and from the quest's host:
open, quest, places, seconds since the departure). The host's quest is open while the hunt is on (sQuest +0x50 = 2) and
every hunter in it has said so; only then do the hub's games put its record back to "recruiting". Otherwise it stays closed
as in the original game, also for a hunter whose own game has the setting off. The Quest Board's ribbon says "Late Join:
Open" or "Late Join: Closed" instead of "In Progress" (0x81171c draws the rows, texts 1/0x23 and 1/0x24).

Checked with three instances on one PC: the host alone, then two latecomers at once and one after the other; an early and a
late joiner; leaving and coming back; a player who enters the hub only after the departure; two quests in a row; the quest's
end and rewards; the same monster HP, rows, positions and list colours in all games; a hit of the latecomer counts
everywhere; Palicos (with two hunters each brings one, with a third they leave); an early joiner without it (closed, opens
when that one leaves); a hub member without it (sees "In Progress", is refused); everybody departing together (unchanged).

Two traps in the game's own code. Somebody signed up but not at the gate yet lost the place when another latecomer was let
in: the start goes out again and event 11 drops the sign-up. The board builds its rows from the first record of a quest, so
an early joiner in a lower slot than the host hid the open quest (0x3e1c04).

The same file also runs as a Forge plugin for emulators (github.com/Huss3A/MHGU-LateJoin); that one was played with four
players and with Prowlers (host, early joiner, latecomer). After joining, a monster can stand a little off until its
next action. Untested: four players with this build itself, real internet latency.

Crossplay hubs (2026-12-29): F_AUX doesn't reach the emulators, so there the same 16 bytes go out as UDP broadcasts on port
47319 inside the hub's network, which is what the plugin sends and hears. A slot belongs to the first address that speaks for
it. An emulator without the plugin says nothing, so a quest with it in stays closed. Checked with two instances and a Ryujinx
1.4.0 with plugin 1.0.0 in one hub, over this port's own Ryujinx server: the Ryujinx hunter late into our quest, then one of
ours into that same quest; one of ours into the Ryujinx hunter's quest; Ryujinx without the plugin as early joiner (closed).
HP, hunters and rows agreed in all games. Untested: suyu-style rooms, several emulators, crossplay over the internet.

Fixed after the merge (2026-12-29), all found with 2-3 instances:
- "Quest Failed" for everybody with 49 minutes left. Every 61 s the games tell each other their quest clock (0x5a57e0, asked
  from 0x5a56b4) and go on from the lowest of all present. A newcomer still loading counts as present and said 0: about 5 s of
  every 61 here, more with slower loads. Now it answers once its hunt is on (sQuest +0x50 = 2), and the games in the quest
  take a 0 from a newcomer (one without this, the plugin 1.0.0) as their own clock.
- [Monster HP] by the number of hunters: the newcomer's game counted itself too (host 1634, newcomer 6536 max HP with x0.5 /
  x2). Once somebody came late every game goes by the hunters the quest started with, part HP and later monsters included.
- The faints before the join were not told: reward sQuest +0xc0 (0: failed), +0x166a their number, +0x166b per slot, +0x5d the
  free one (food skill) used up; counted in 0x5a9934.
- A hunt-a-thon's second monster never came to a newcomer who joined during it: nothing to see or hit there for the rest of
  the quest. The next monster comes by waves (sQuest +0x1560 wave, +0x1561 how many of it came, +0x1562 who is to come; its
  network id is 10 x wave + place) once all of the last one are gone, and then through a handshake of all games (+0x155e;
  5 waits for its place, which the leader tells once: +0x15e4, cleared when the monster is loaded). Now the newcomer's game
  gets the host's wave (3 s after its own quest began) and asks for the place again (Ask, 4 bytes) when it waits for it.
- Objective progress ("slay 20" with 8 slain showed 20 left): sQuest +0xec, three of 12 bytes. Only for show: a game takes
  another's count only when it is lower (0x5a823c), and the quest's end comes from the host for everybody.
- Deliveries ("Find the Ferns", Village 101): what is left is counted from the delivery box (sQuest +0x1778, +4 seven {item,
  count} per slot; 0x5b40a4), and a player's delivery goes out as that player's own count so far (0x5b4600 puts it in the box).
  A newcomer's box was empty, and in a slot somebody had left, or its own from before, its first delivery took that slot's
  count back to 1 in every game: 6 of 8 became 4, and eight ferns no longer finished the quest. The host now sends the box
  too (BoxInfo).
- The supply box is one for all in the game: a player asks for a place (0x4160bc kind 0), the leading game grants it once and
  sends everybody all places taken (sQuest +0x1a54 +0xb8, a bit each) and there (+0xc0); later supplies (the subquest's row,
  +0xd0 / +0xda: came) are announced (0x5b0028). A newcomer saw what was already taken until somebody next took something
  (asking for it gave nothing). BoxInfo has the taken places and what came, too.
- A quest that ended (won or lost) while a newcomer loaded left them alone in a new one: their game had heard its end, then set
  the quest up. The end is one record (sQuest 0x5a9490: clock, objectives, +0x28 state, +0x2a 1 = final). The newcomer's
  game keeps the one it hears while loading, and every game in the quest passes it on meanwhile (EndInfo, 60 bytes); 1.5 s
  into its hunt it ends its own quest with it, also when everybody else has gone: rewards after a win, the Hub after a loss.
  Which quest it is and the hunters it started with are noted when it is let in: the host can be gone before its setup.
- With SyncSmallMonsters the small monsters pushed the large ones' last actions out of the 8 that a newcomer is told.
- What broke or moved in the stage was whole again for a newcomer (walls, rocks, gates: other collision than the others'), and
  a siege's fort had its full HP there; the newcomer's game running the monster later would have told everybody that HP with
  the next hit. A game says both once: an object's action as it plays (message 112, 0x715328), the fort when it is hit (102,
  0x5aec00). An object keeps its last action (+0x185, 0xff none), so the quest's host now sends the state itself, with the
  monsters' messages: a 112 per object that has one, and the siege's phase (sQuest +0x1776) and fort (+0x1772, +0x1774) if
  there is one (send_stage; the log says how many). The game's own messages: any newcomer understands them, an emulator host
  needs a plugin made from this file. The newcomer sees the pieces break as it arrives. (Patch by Scrimas, 2026-12-30.)
- Tried in the Fortress (Lao-Shan Lung, two games). Before: the newcomer in phase 1 with 600 / 600, and one hit on the fort there
  healed it for everybody (570 / 555 became 590 / 600). With send_stage: the same phase, fort and walls. Three things were left:
  - The Dragonator: every game runs its clock itself (stage +0x36c state, +0x370 frames left, 0x703c7c), a newcomer's from the
    start: ready there with 11 minutes to go for the others. The host's clock now goes along with QuestInfo (StageInfo, 36 bytes),
    taken once, 3 s into the newcomer's hunt.
  - How often an object's HP ran out (+0x183) makes its next action (0x715d7c); message 112 has it, but the game doesn't read it.
    A newcomer's next hit on a wall at its second stage would put it back to the first for everybody. In StageInfo too.
  - Lao-Shan Lung walks in a few very long actions, and the last action sent again had his place, heading and HP as it began: the
    newcomer saw him set out from there and stay that far behind (1500 units after 20 s of walking). An action older than 5 s now goes
    out with the monster's place and heading of now, and every one with its HP of now (send_em_action): within 300 units.
  Vanilla has three quests there (11319, 90016, 1011037); mods with their own map on that stage use the same fort and Dragonator.
  Rig: C:\MHGURecompile\scratch-siege (mkquest.py puts 11319 under a number the test save can post; siege.py).
Ahtal-Ka joined late (#634, 0.25.3; found and fixed 2026-12-31): the cocoon on Ahtal-Neset wasn't drawn, Ahtal-Ka stayed invisible once
Ahtal-Neset had fallen apart, and the game crashed when the others killed her. Both monsters (em088 Ahtal-Ka, em087 Ahtal-Neset) are there
from the quest's start; the fight itself is an object of its own (0x1a39a54 -> ->): +0x32 its phase, 1 Ahtal-Ka, 2 Ahtal-Neset, 3
Ahtal-Ka, 4 Ahtal-Neset, 6 Ahtal-Ka. Nothing tells the phase: every game moves on by Ahtal-Neset's action that begins or ends one (0x12a9fd0:
1:21 -> 2, 1:15 -> 3, 1:8 -> 4, and 10:142 from 4 only -> 6), so a newcomer was at 1. What hangs on it:
- 0x12ab2d0 draws the cocoon only in 2 and 4 (it could be hit all the same).
- Ahtal-Ka waits inside unseen (action 1:16, 0x12c0648) and comes out only in 3, 5, 6. Joined in 2, phase 3 came anyway; joined in 4, the
  newcomer stayed at 1 to the end: she acted, unseen (status +0x5dfc 0, unit flags without 0xc00).
- Unseen, her update (0x12b65d4) doesn't run. It drops the pointers to units that are gone, among them the two threads she throws
  junk with (+0xd3f4, +0xd3f8); her death (action 11:0, 0x12b79a0) ends those: a call through freed memory. "no function at ... (lr=12b7f9c)".
- The junk lay where it lies at the quest's start (+0x3c a state each, +0x50 where, +0x80 how it is turned), not where it had been thrown.
Now the quest's host sends all that (AhtalInfo, 120 bytes) with QuestInfo, and the newcomer's game takes it over as its hunt begins: the
junk by the game's own 0x12b1a84, the phase by 0x12b1a00, and what a phase's beginning sets in Ahtal-Neset (which parts, their HP, the HP at
which it ends). Both games need it; an emulator needs a plugin made from this file.
Tested with two and three games, quest 11432 (Ahtal-Neset's falls forced on the host, the rest its own AI): joined in 2, 3, 4 and 6, to
Ahtal-Ka's death. The unfixed build shows all three symptoms, with the report's own crash address. Not tested: real internet latency.
Rig: C:\MHGURecompile\scratch-i634 (ak.py <run> <games>, seq.py <run> <phase>, late.py, st.py, face.py; run2.sh does it all).
Monsters ignored whoever had posted the quest (0.25.0 to 0.25.2, reported 2026-12-30 as "only attacks the player who accepts the
quest"; fixed the same day). sEnemy +0x25ac has a bit per slot for hunters the monsters leave alone, made anew every update
(0x2692ac): a hunter counts only while their own quest record is at "departed" (0x3e29f4, then 0x3e2f64). The poster's game runs
the large monsters, and there our open quest's record is at "recruiting": its own hunter's attention score was 0 on every update
and the target pickers (0x2c5b14) left them out, alone in an online quest too. 0x3e29f4 now says yes for our own slot while the
record is at "recruiting" by us (departed()); it is also asked for who is present and who left (0x5c06b4, 0x5c0d20). With
LateJoin switched off during such a quest the record stayed at "recruiting" to its end; now it goes back to "departed".
Measured on the poster's game (two instances, both hunters beside the monster; samples with a hunter as the target, poster /
joiner): 0.25.2 0 / 71, after a late join 0 / 26, everything off 44 / 42, the joiner on 0.24.1 (the quest stays closed, so no
bug) 15 / 22, a 0.24.1 poster 14 / 14, a 0.23.0 joiner 12 / 12 or poster 8 / 16; fixed 22 / 17, after a late join 16 / 17. The Forge plugin made from this file has the same bug until it is made anew.
Rig: C:\MHGURecompile\scratch-target (tgt.py <run> <on|off|late:on|tog:on> <s>).
The quest's host leaving (abandon, or its game closed) needs nothing: the quest goes on for the others as in the original game,
another game runs the monsters after a few seconds, and it can be finished, by a late joiner alone too. Nobody can join late
any more then.
The faints, hunters, waves, objectives and boxes come from the quest's host (QuestInfo 48 bytes, BoxInfo 128, StageInfo 36, AhtalInfo 120; games and
plugins that only know the 16-byte Hello drop them by their size), and only when somebody needs them: once a second while a
newcomer stands by at the gate or loads and for 10 s after, when they change while somebody who came late is in the quest,
and when one of those finds its quest isn't as last said and asks (Ask 0xff). Nobody joins late: nothing but the Hello, once
a second as the lag compensation's. An emulator newcomer needs a plugin made from this file to get them.
Rig: C:\MHGURecompile\scratch-pr622-rig (lj.py; s7.py times a join on the clock, v1.py all three).

## Quest 713 "Research Team's First Rodeo": black screen after the clear (2026-11-07, not a port bug)

A player's log: black screen right after "quest photo requested", seconds into the quest, with an instant-clear cheat on.
After the clear, 713's script (sQuest spawn manager 0x5a08e8, +0x55 = post-clear step) spawns Valstrax (em086) only once
no monster is alive (spawn condition type 6 at 0x5a153c: live count 0 and step 4), then plays its demo event082 (event
table entry 105, 0x34cad8 / 0x5a8c44: step > 4) and ends the quest. An insta-clear (sQuest +0xec = 0x29) leaves the
Congalala alive, so step 4 waits forever: the same would happen on a Switch with the cheat. Played through at 60 fps with
MHGU_KILL_AFTER (carcass gone after ~1 min, "???" Valstrax demo, Quest complete, rewards) and with A skipping the demo
(evskip): no hang. The emulators' "set 30 fps for the Valstrax quest" issue did not show here; 30 and 120+ fps untested.

## Village quest demos in a session (2026-11-07)

Report: "A Forest Fracas" (329) from the Hub in multiplayer: the Mizutsune cutscene is skipped, the Bulldrome (the
target) never appears. A quest's monster demos are the event table's type 1 entries (0x17a06fc; 329: entry 49 = event049,
area 5); the area's update looks one up (0x34cad8) when a hunter enters, and the demo's end calls 0x5a3ecc(sQuest, 1),
which readies the spawn slots waiting for it (condition type 4, parameter 0). In a session the lookup answers "none"
(sNetwork +0x63e), so those slots wait forever; Hub quests have none. runtime/hle/villagehub.c (spawn_update, on the
spawn manager 0x5a08e8) makes that call for a Village quest in a session once any hunter is in a demo's area, on every
game. Tested alone with MHGU_VQ_DEMO_TEST=1 (skips the session check) and the hunter's zone poked to 5: "[vqhub] ...
releasing", slot 0 spawned, live monster id 1 = em 0x1e. Two games in a Local Play hub (HR72 test saves, 2026-11-07):
both read sNetwork +0x63e = 1 in the quest and take it as a Village quest from the Hub, but those saves have cleared
329, so the counter offers its replay 330 (Bulldrome in slot 0 with condition type 0, no Mizutsune: not affected).
Forcing 329 (selector +0xd68 on both, depart bit +0xd65) crashed the host at the departure (empty vtable slot, main
0x2125b8, as MHGU_QUICKHUNT across town types). 329 itself still needs a two-player run from a save that hasn't cleared
it (and has the Hub counter: run3\st hasn't met the Guild Manager). Possibly the same
kind of problem: 713 / 906 end with a type 1 Valstrax demo after the clear (see the 713 section); in a session it won't
play, and whether the quest still ends is untested.

## Resolution scaling: the game renders 1080 lines, the port renders larger (2026-11-12)

Follows the GPU pool fix below: with it, the game's own render targets still took ~59 bytes a pixel of its fixed GPU pool
in the 32-bit guest, so the render size was capped (~4724x2656 at 16:9). Now a 3D picture more than 1080 lines high
(config.c) has the game render 1080 lines in the picture's shape (g_render_size: what gen.py's 0xdbcd34 patch, the
cameras and the GPU pool see; 2520x1080 at 21:9) while the renderer makes its screen-sized targets larger
(g_render_host, g_rscale = host / guest), the way emulators scale resolution. The game's GPU heap is then byte for byte
what it is at 1920x1080 (town: 280 MB used, 35 MB largest free block in 848 MB) at 4320x2430 and at 7680x4320, so the
size has no memory cap left (only the 16384 image limit). Off with FSR (its stand-ins are built for the game rendering
at its input size: the old way, pool growth and cap) and with MHGU_NO_RSCALE=1 (A/B).
- Which textures (textures.c tex_scalable): 2D, single-sample, NVN COMPRESSIBLE flag (every target the game makes; no
  loaded texture has it), size = the guest render size or a halving of it, rounded down or up (the bloom chain down to
  60x33). Not shadow maps (1024x3072), not the 1280x720 handheld twins the game makes at the same storage. TexBackend
  sx / sy hold the image's scale; logged "[vk] render target WxH ... made WxH (resolution scaling)".
- exec.c: begin_pass takes pass_sx / pass_sy from the targets (the FSR stand-in mechanism already scaled viewports and
  scissors by them; FSR now flagged separately, fsr_standin); MSAA / model-AA size tests use g_render_host,
  leading_clears the guest size; the HUD's screen-pass test is in guest units. The shaders' rscale table (binding 18,
  translate.c) is filled: [0] the pass's scale (FragCoord in guest pixels: 62 of the game's fragment shaders read it),
  [1 + i] each sampled texture's (texel fetches / size queries: none of the 6311 cached programs has any). Copies
  scale their regions (a scale mismatch blits, filtered); copies between guest memory and a scaled target go through a
  guest-size image (scale_temp / scale_blit; no such copy seen in play).
- Tested (2026-11-12, quest 206, one-frame dumps compared with MHGU_NO_RSCALE=1 at the same size): 4320x2430,
  2560x1440 with MSAA 4x, FXAA, SmoothGradients, HDR10, 21:9 3440x1440: every pass within run-to-run noise (measured with
  two native runs: 0.3-16% of pixels > 8 codes apart by option, moving Palicos and smoke); 4320 crops match in
  detail. A real clear (MHGU_KILL_AFTER) shows the quest photo at full detail (its buffer is a render-size target). No
  fps cost on the RTX 5070 Ti (240 cap either way). Not tested: menus with 3D model previews, title / movies, the Hubs
  and multiplayer, 16:10 above 1080 lines, weaker GPUs, the validation layer (not installed here).

## GPU pool at large render sizes: the Great Maccao demo crash (2026-11-11)

Report (0.16.1, RenderResolution 4320x2430): Vaulting Outlaw (206) crashed as the hunter entered Jurassic Frontier area 5,
four threads at once on wild jumps. That is the quest's monster demo (event table entry 54: event054, stage 1, area 5),
played only until the save has seen it: the demo's end sets bit n (entry n) of the event manager's seen flags (0x34e4d8,
manager at *0x1a570d0, flags at +0x64; entry 54 = +0x68 bit 22), and the lookup 0x34cad8 skips a set bit. To replay one
on a save that has seen it: `poke` that bit clear once in the quest (testsave/maccao/clearseen.sh).
Cause: the game keeps render targets and textures in one GPU heap (game heap 6, *0x1aa62e8 [6] = 0x08026010, on the
first NVN pool, 0x36400000) of a fixed 848 MB (`movt #0x3520` at 0x351e40 / 0x351fa4). The port has the game render at
RenderResolution itself (0xdbcd34), and its screen-sized targets take ~59 bytes a pixel of that heap: used / largest free
block in the town 209 / 41 MB at 1280x720, 280 / 35 at 1920x1080, 633 / 13 at 3840x2160, 791 / 5.59 MB at 4320x2430
(heap object +0x4 used, +0x7c largest free). The demo's name card texture (boss_demo, 0x555a00 bytes, loaded by
0xd084a4 on the loading thread through 0xa6a4c4) needs 2.5 KB more than that block: the allocation answers 0 and the
game copies the 5.6 MB to address 0, over its own code from 0x200000 (a Switch would fault; here code is writable and
the threads crash on what's left). Found with `protect 200000 172f000`: the memcpy faulted, called from 0xd08b40.
Fix: gen.py PATCHES at 0x351e40 / 0x351fa4 take the size from g_gpu_pool_size (runtime/config.c): 848 MB + 64 bytes a
pixel above 1920x1080, so the free part stays as on the Switch (4320x2430: 1365 MB, 37 MB largest free; the other two
pools move up, the last ending at 0x9e600000). The heap fits ~665 MB more (4800x2700 played quest 1005; 5120x2880, +774:
"out of command memory" before the town, 5760x3240: crash), and those sizes never worked before either (their targets
alone are more than 848 MB): a 3D resolution above 1920x1080 + 640 MB / 64 is lowered to it in its shape and logged
("is more than the game's memory holds": 7680x4320 -> 4724x2656, 1490 MB). Tested (2026-11-11, the user walking): 206's
demo at 4320x2430 crashed at 30 and 120 fps and played at 1280x720 at 30 and 120 fps; with the fix it plays at
4320x2430. Not tested: multiplayer at a large render size (four hunters, more of the heap in use), FSR with a large output.

## Damaged shader cache: the sky white for one player (2026-11-28)

Report (0.20.5, RTX 4050 laptop, only this player): looking up at the sky turns the screen almost white behind the HUD
(standing, the picture is fine). Their log has two "vs: GLSL compile failed" whose sources are two programs spliced
together (a vertex shader cut off mid-line, then "#version 460" of another; one "vs" holds fragment code). Those come
from cache/programs.src, which every run appends to: nothing stopped two games started from one folder (a double
launch) from appending at once, each at its own idea of the file's end, so records point at text the other game wrote
over. Only the splice points fail to compile; a record whose whole range was overwritten builds another program's
shader without an error, which is how a sky / bloom pass can draw the wrong thing. Not confirmed on the player's
computer yet: deleting the game folder's cache\ (rebuilt on the next start) should cure it there.
Fix (exec.c): cache/lock is held for the whole run (platform.h plat_lock_file: Windows no-share open, POSIX flock); a
second game from the same folder reads the caches but adds nothing to them ("read only" in its log). Each programs.bin
record now has a hash of its sources (CACHE_FORMAT 2: every cache is made again once); load_program checks it and
translates a damaged program again from the game's code (when code_hash still matches there), and the newer record
wins over the old one at the next start ("[shader] program cache: program ... damaged: translated again", 10 lines at
most). Tested: 60 spliced chunks in a fresh cache -> 10+ damaged programs logged in quest 101, no GLSL failure, none
again the run after; two games on one home: the second read only, programs.bin unchanged by it; linux.c syntax-checked.

## A scene texture over the whole screen until the next area (2026-11-28)

Reports (issue #446, 0.18.3 Linux; the user twice, at quest start; also Windows): after a quest start, or on the way
back to the Hunters' Pub, a texture of the scene lies half-transparent over the picture (HUD intact) until the next
area load. Hours of play, never in short test runs. The same bug is known on the Switch in MHXX, on the same engine (JP MH
wiki "ゲーム用語/バグ": at quest start, a sheet of eye textures over the screen, or the screen white).
How the game hands out texture slots: the slot object (device +0x188 +0x34100) has +4 the first slot, +0xc a bitmap of
256 words (set = taken), +0x50c the word the last search ended in; 0xa6c41c (from 0xd08ba8 / 0xd08c44, texture setup)
searches from the word after that one, takes the lowest free bit and registers the texture there (its NVNtexturePool at
+0x540); 0xa6c3ac frees a slot (clears its bit); 0xa6c4fc / 0xa6c3e4 the same for samplers (+0x40c, +0x510). No lock in
any of them, and two threads use them (the main thread 0x101 and the loading thread 0x10f). The slots are handed out
round-robin, a word further each time, so a freed slot comes back ~256 textures later.
What it takes: one lost bit under a texture that lives for the whole session (the post chain's render targets). The
next sweep of the cursor gives that slot to a new texture (a quest load makes hundreds), whose descriptor replaces the
target's, and the post effect that drew the target blends the new texture over the screen. Shown with
MHGU_TEXSLOT_DROP=<slot>@<n> (the bit cleared on purpose at the n-th texture made; scratch-ghost qloop.sh, quickhunt
101): slot 896 (the 640x400 target a blended full-screen copy draws over the picture, fs 7af72800) went to a 256x256
target at the quest load: the screen white behind the HUD, as in MHXX's white cases; slot 1152 (320x200 bloom) went to
a 320x180 target (not visible). Before this change the game never registered a slot whose texture still lived (0 in
~9000 registrations: boot, towns, Hub, quests) and always freed a slot after its texture was finalized (0 of 400).
Fix (runtime/hle/texslots.c): the four functions run under one host mutex (two threads meeting there are logged:
"[texslots] two threads ... at once"), and before each texture search the slot it is about to take is checked: if a
living texture is still registered there (textures.c empties a finalized texture's slots), the bit is set back and the
search goes on ("[texslots] slot N shows free but ... kept it"). That covers a lost bit from any cause (two threads, a
slot freed twice). MHGU_TEXSLOT_LOCK=0 / MHGU_TEXSLOT_KEEP=0 turn them off. Logs for a report: "[texreg] slot N given
to a ... texture while its ... texture is still in use" (objects.c, always) and "[ghost] full-screen draw ... was ... rt,
now ..." (exec.c ghost_check: a full-viewport draw that read a render target now reads something else, 24 lines at
most). MHGU_TEXREG_TRACE=2 logs every registration; MHGU_DUMP_DRAWS now lists each draw's textures. Not known: which
cause loses the bit in real play (no "two threads at once" line in short runs); the fix is untested over hours of play.
Emulators and the Switch keep the bug (it is the game's).

## Save data safety (2026-10-22)

Reported: saves in a folder symlinked to a NAS (Linux, Proton) were lost. The game saves by DeleteFile(system),
CreateFile(system, 0x4eb8bc), one 0x24 + one 0x4eb898 write, Commit, then the same for system_backup (MHGU_LOG_FILES=1
now logs every IFileSystem call). On the Switch nothing is real before Commit; the port deleted and created the
host files at once, and the SDK aborts the game on an unexpected fs result (nn::diag Abort, svcBreak: seen by making
the create fail). So any failed call between the delete and the commit (a share hiccup, a permission, a short write
that wasn't retried) killed the game with `system` already gone; at the next start the game finds no `system`,
makes a new empty save, and that also replaces system_backup. Fix (runtime/services/fs.c): save mounts are
transactional (new content in <name>.mhgu-tmp, deletes only marked; Commit renames to .mhgu-commit, then copies it
over the real file in place, so symlinked files stay symlinks; first mount finishes a .mhgu-commit and drops a
.mhgu-tmp; an unmount without commit drops the changes), reads and writes loop until complete, and failures are
logged. Tested: new save flow (4 commits, save loads again), leftover .mhgu-commit applied / .mhgu-tmp removed, a
create made to fail after the delete (game aborts as on the Switch, `system` keeps its committed content). Not
tested: a real NAS, Linux, Proton.

## Frame rates above 60 (2026-10-21)

ini [Performance] FPS = 30..240 (default 60), VSync = On / Off (default On; Smooth = FIFO since 2026-12-13). The engine's own limiter (main
0xda5d00) sleeps to the target in its system object (+0x3c; the 90 / 120 fps cheat codes, `[main+0x18A6210]+0x243C`,
are this same float) and gives game logic the measured frame time as a step in 60 fps frames (+0x68: 1.0 at 60, 2.0
at 30, ~0.42 at 144; capped at +0x70 = 16). There is no fixed timestep: one game update per presented frame.
The old "cap at 60 somewhere in the engine" was the presentation: the R9's driver has no mailbox mode, so VSync
falls back to FIFO and waits for the 60 Hz monitor. With VSync = Off (immediate present, tearing possible) the
village at 640x360 runs ~138 fps at a 144 target on the R9 (CPU-bound there). Walking speed checked at 30, 60 and
~133 fps (player position 2 s apart: ~355 units each time): normal game speed.

Pierce shots and the frame rate (2026-11-24): fixed. Reported: a Grimclaw Tigrex shot from the front takes 3 Pierce S
Lv1 hits in its small head at 30 fps (3 x 47), never at 60 fps (47, 47, 31) unless the monster is scaled to 150%. The
earlier theory here (hits sooner, or sampled more finely, at high rates) was wrong: the hits spread further apart along
the shot. Measured (scratch-pierce rig, below): the shell (uShellPlw04_000, update 0x66c880) hits every 6 frames of
60 fps (0.1 s) at any rate, and after each hit a 4-frame timer (+0x15d4, run by the step) slows it to 0.7 of its speed;
but the update that takes the hit (hit count u16 +0x15d8) holds the shell still for that one update: 2 frames on the
Switch, 1 at 60 fps, 0.25 at 240. From one hit to the next it flew 2 + 2 x 0.7 frames' worth at 30 fps, 3 + 2 x 0.7 at
60: 253 against 311 units, so the third hit left the head. Fix (runtime/hle/shellstep.c, runtime only): after that
update the shell stays still for the rest of the 2 frames (the last update's movement cut by the part of it still in
the stop). Checked, hit 1 to hit 2 = 3.4 x the shell's speed per frame at 30, 60, 144 and 240 fps (237.9 / 247.9 /
258.7 / 241.8 units for shells of 70.0 / 72.9 / ~71 / 71.1; 144 lands 1 frame of 0.42 late on the 6-frame gate);
without it 311 at 60 and 386 at 144. MHGU_NO_SHELLSTEP=1 turns it off, MHGU_LOG_SHELLSTEP=1/2 logs it. A shell's speed
varies about 2% from shot to shot at any rate (70.0 to 71.8 a frame), and the first hit's place by a few dozen units, so
one shot's hit list is noisy; the spacing isn't. Not covered: the w04_100 / _101 shell classes (other bowgun ammo,
their own updates 0x67262c / 0x673930), a 3-head-hit line reproduced (aims -7.55 / -4 / -1 gave head, head, neck or
head, wing at 30 fps too).
Follow-up (2026-11-25, reporter built f22f026: 3 x 47 now possible at 60 fps but rare): the shell's age (+0x1378,
frames flown; +0x137c the value at the update's start) isn't added to by the update that takes a hit, and Pierce's
critical distance (x1.5: the reporter's 47 against 31, the rig's head 15 / 19 against 10 / 13, the second number of
each an affinity crit x1.25) goes by it. The fix held the shell's position for the rest of the 2 frames but let its
age run, so each later hit came 1 frame older per hit before it at 60 fps (ages at the hits 11 / 16 / 21-22 against
12 / 16 / 20 at 30 fps) and a third hit could leave the window. Now the age is held with it: 12 / 16 / 20 at 60 fps,
12.1 / 16.3 / 20.6 at 144, +4 per hit at 240 (scratch-pierce run.sh at 1600 cm). Checked and ruled out on the way: a
swept hit test (the previous position +0x1000 made 4x as far back changed no hit). Not explained: at 240 fps the first
hit came ~150 units earlier along the shot in both runs (x 1889 / 1843 against 1713-1752 at 30 / 60 / 144), the shot's
age matching its distance, so most likely the held Tigrex's frozen pose (it is frozen at whatever frame it was in).
The Bow's Pierce arrows (uShellPlw10_000, update 0x67957c; a Pierce-only bow, uncharged shots) had the same kind of
bug by another way: no stop on a hit, but a hit sets a timer (+0x15ec, 4 frames from the data, stored as 4 minus the
step) and the update it runs out in moves the arrow at 0.7 of its velocity (+0x1010, per frame) and sets a 1-frame
wait (+0x1404, counted down by the step) before the next hit can land. On the Switch that update covers frames 2-4
after the hit, so hit to hit = 2 + 2 x 0.7 = 3.4 frames of the arrow's speed (measured 3.405), and the next update's
step of 2 ends the wait at once (hit at frame 4); at 60 fps 3.7 (hit at frame 4); at 240 fps the wait held the hit
back 3 more updates, to frame 4.75: ~4.5 (258-262 units). The monster's hit list (status +0x444..+0x4f8) only records
attack numbers, no timer. Fixed in the same file: slowed from frame 2 by the factor last seen, the rest taken back
when the game's timer runs out, the wait cut by what the Switch's next update would take off it, and the part of an
update past frame 4 not moved. Measured 3.40 at 60, 144 and 240 fps (the next gap x0.70 as at 30), hits 4 updates
apart at 60, 10 (4.17 frames) at 144, 16 at 240, 2 at 30 (untouched). Not covered: uShellPlw10_001 (update
0x67bf88), charged shots, Bow Hunter Arts, whether other shells use +0x1404 the same way. Rig:
scratch-pierce\brun.sh (the Bow save: X draws, R taps fire; NOHOLD=1 FIRE=10 CHARGE=0.1), gaps.sh prints hit-to-hit
distance over the arrow's speed. The rig (outside the repo):
C:\MHGURecompile\scratch-pierce\run.sh <tag> <fps>: quest 605 (Tigrex by the Tail) area 1, MHGU_DUMMY=1200 facing,
MHGU_DUMMY_SCALE=1.0 (the quest's size roll, 0.82-0.96 seen, at object +0x60), MHGU_DUMMY_AIM (aim pitch, player
+0x14b8), MHGU_LOG_SHOTPOS (hitsync.c); a Heavy Bowgun: L + X selects Pierce S Lv1, R held aims, X reloads, A fires.
Second follow-up (2026-11-27, reporter: fixed at 60 fps, back at 120, with video): the critical distance isn't a
distance but the shot's age. The shell's update works out its attack's motion value (+0x13e0, s16) from its age at the
end of the update: Pierce S Lv1 13 -> 19 (x1.5) from age 14, back to 13 at 26, 10 from 42; the Bow's Pierce arrows
(same field) 2 -> 3 from 16 to 32 (MHGU_LOG_SHELLSTEP=2 logs age and motion value per update). On the Switch updates end
at multiples of 2 frames of age and a hit is found where one ends, so its age is the next multiple of 2 after the shot
reached the part; here at the first update after that: at 120 fps 13 or 13.5 where the Switch has 14, outside the
window (rig, NOGRID A/B at 1750 cm: first hits at 13.0 / 13.5 got 10, the head without x1.5). Not step jitter: steps at
120 were 0.500 flat and the hits +4 frames of age apart. Fix (shellstep.c grid_before / grid_after, both shell types):
each update runs with the Switch's age at the end of its update this one ends in (rounded up to a multiple of 2, put
back after the update); and where the next hit is due (a bowgun shell 4 frames of flight after its last, an arrow at
its hit_at) an update past it ends there, as the Switch's does, and the age keeps that: at 144 fps the 6-frame wait
rounds up to 6.25 and the age ran 1/4 frame ahead per hit (hits now exactly +4 at 144 for both). Checked: every first
hit at 12.5-13.75 at 120 / 144 / 240 fps gets the x1.5 (as the Switch's 14), at 12.0 not (as its 12), 30 fps untouched,
arrows turn x1.5 at the update ending past 14 (Switch's 16) at 60 / 120 / 240. What stays different: a hit still lands
where the shot first touches the part, up to 1.5 frames shallower than the Switch's (which part it hits, not how hard).

Monster AI and the frame rate (2026-10-25): measured, no difference. f_276154(monster, group, index, flag) starts an
enemy's new action (stores it at monster +0x73e0, sends it to the other players) for small and large monsters alike;
testsave/ai_rate.sh counts its calls per monster with MHGU_FNTRACE over 120 s of the hunter standing still. Quest 201
zone 1 (three Larinoth): 52 / 52 / 51 actions at 30 / 60 / 120 fps, 17 / 18 / 17 per monster each time (the AI's
timers run on the step, not per update). Quest 305 (two Great Maccao plus small monsters, all over the map): 340 and
311 at 30 fps, 270 and 313 at 120 fps (the Maccao 70-87 each in every run): noise, nothing rising with the frame
rate. Not measured: what happens inside an action (turning toward a target, collision, hit cooldowns per update).

Monsters' attention scores and the frame rate (2026-11-03): fixed. Each monster keeps a score per hunter, Palico and enemy
(status block +0x254, +0x264, +0x274) and the target pickers (0x2c5b14) take the highest. Every update 0x2bbf98 does
`score += (int)(rate * step)` with a small rate from the species' table (0x2bb828; monster +0x75ec -> +0x88), tuned for
the step of 2.0 at 30 fps. Above that the cast loses the rate: at 240 fps (step 0.25) -3..3 add nothing, so closeness
stops earning attention and raised scores stay. Measured at 240 fps, change per half second (30 x rate at 30 fps): rate 4
120, rate 5 120 (should be 150). Fix (runtime/hle/hatestep.c): the monster's time is cut into 30 fps updates and 0x2bbf98
runs once for each with the step 2.0. Checked: rates 3 / 4 / 5 give 90 / 120 / 150 at 60 and at 240 fps; a hunt played by
the user at 240 fps felt normal. MHGU_NO_HATESTEP=1 turns it off (for comparing). The update ran on one thread in the 600
calls traced, so hatestep.c's table needs no lock. Not measured: large monsters (same code).
This is not why Maccao prefer Palicoes: Maccao's table (limits 1000 2000 3000 5000, rates 5 3 1 -2 -2, then -5 for a flag
that was set in these tests, set by 0x2b73c8) nets at most 0 for a hunter who only stands near, measured at 30 fps too, while the
default Palico table climbs. Without Palicoes they attack the hunter, score 0. Most likely the original game's behaviour
(game data, not compared with the original yet).

Monsters' noticing meters and the frame rate (2026-11-20): fixed. Reported on 0.17.9: monsters that sleep in Arctic Ridge
area 3 (Tigrex, Blangonga, Deviljho) go there at low HP but never lie down; area 7 sleepers are fine; Rathian sometimes
hangs around her nest. Each monster keeps a meter per hunter (status +0x29c..+0x2a8) and Palico (+0x2ac..+0x2b8), 0..20000,
and every update 0x2badac does `meter += (int)(rate * step)`, the rate by the hunter's distance (+150 near ... -2 far, out of
sight or in another area; the 0x2bb1d8 defaults). A calm monster in an idle or move action whose meter passes 20000 notices
that hunter (0x2bb5f0 in 0x27f0xx): it saves its routine (+0x73b4..+0x73b8) and runs its mode 3 routine (a Blangonga
looks around, actions 1:5 and 1:6), and 0x2bb680 empties the meter. At 240 fps (step 0.25) the -2 became 0, so a meter
filled in the fight never drained: the monster fled to area 3, walked to its spot (action 2:20), started turning to face its
sleeping direction (2:1) and noticed the hunter two areas away on the next update. Repro (scratch-sleep, quest 413 The New
Tenant: start in area 6, Blangonga's HP poked to 400, hit until it flees, hunter stays in area 6): 6 of 6 runs at 240 fps
looked around and walked off, 60, 120 and 30 fps slept every time; the meter sat at 20000 for the whole retreat. Fix
(runtime/hle/hatestep.c, beside the attention scores): 0x2badac runs in 30 fps updates with the step 2.0, except while the
reset flag (status +0x2bc) is set. With it the meter drains 120 a second away from the hunter, as at 30 fps, and 2 of 2
runs at 240 fps slept. MHGU_NO_NOTICESTEP=1 turns it off (for comparing). Not checked: other areas and species (same
code), Rathian in particular. Why area 7 sleepers were fine is not known (maybe their routine reaches the sleep action
without an idle or move action in between).

Monsters' stall timers and the frame rate (2026-11-05): fixed. Reported: above 30 fps large monsters "forget" how to close the gap,
circle the hunter and run diagonally (Rathian). While a monster hunts a target it can see, 0x2c3d08 counts how long it has gone
without settling that: monster +0x1414 (past 300: bit 0x10 of +0x1408) and +0x1418 (past 1800: bit 0x20; only while it moves slowly,
+0x140c at most step x 15; 60x as fast in some map cells). They rise by a fixed amount per update (sEnemy +0x2a30 + 1, 2 here), not
by the step, tuned for 30 updates a second: 8x as fast at 240 fps. Past them the monster repositions: 0x2c46c8 picks a point 60
degrees off its target (+0xba60). Fix (runtime/hle/emstall.c, tools/gen.py PATCHES 0x2c4058 and 0x2c4150): what they add is scaled by
step / 2; the same at 30 fps. MHGU_NO_EMSTALL=1 turns it off (for comparing). Measured, +0x1418 per second: 40 at 30 fps, 38 at 240 fps
with the fix, about 265 at 240 fps without (from one pair of samples).
Rathian (quest 405), action 2:20, the diagonal run (about 2300 units, 57 degrees off the hunter): 9 in 10 min at 240 fps without the fix.
With it: 0 in 15 min with the hunter pinned; 8 in 20 min with the hunter free, none while in the hunter's zone (the same action is also how
a monster moves when apart from the hunter). At 30 fps: 0 in 10 min and 0 in 15 min pinned. Mean distance to the hunter 1002 without, 814 with, 822 at 30 fps. Not explained: with the hunter pinned, 7:0
(a close bite) 15 at 30 fps and 31 at 240 fps in 15 min. 7:45, likely the reported side bite (not checked by eye): 6 and 3 in 15 min, by the
same script path; with the hunter free to move, none in 30 min at 240 fps, unexplained. Rajang (quest 405 with em023, 5 min each): no clear
difference between 30 fps and 240 fps, fixed or not; 2:6 (a long run away from the hunter) 3 times without the fix and never in the two others,
too few to mean much. The timers are shared monster code (not for two monster numbers, en +0xb5f4 = 3 and 0x53, and stops on some stages by
0x2c457c), but each species' script decides what repositioning looks like. Not measured: other species, 60 and 144 fps.
"Monsters change areas too often at high frame rates": not reproduced. In all these runs (standing hunter, about 2 h) a monster
changed zones only to follow the test's summon. The hunter did no damage, though, and hits may well be what makes monsters leave.
(That "only to follow the summon" was the summon hiding the monster's own leaves: see the next paragraph.)
"Monster loses aggro and walks to the edge of the area" (issue #562, 0.22.2, Hyper Deviljho on Ruined Pinnacle, 2026-12-17): not
a port bug, not the frame rate. It is the monster's area change: after about 6.5 minutes in an area, fighting or not, its AI
script (0x282f80, Deviljho's enemy\cmd_tbl\em043_00_cmdtbl) sets target kind 5 (status +0x230; +0x232 = 19): route points,
the first one an exit of the area (Ruined Pinnacle area 1: (4410, 729), to area 2); it walks there (actions 2:6 / 2:37) and
on through to the next area. Measured with a test Forge plugin that runs unchanged in Ryujinx 1.2.82 (the original code) and
here (C:\MHGURecompile\i562-forge, outside this repo: quest 1031 ordered from the town hook, start area 1, the hunter held
and pinned, every large monster logged 10 times a second): Deviljho stayed 385 / 379 s in the hunter's area on Ryujinx, 383
/ 403 s here at 30 fps and 385 / 394 s at 240 fps, then left for area 2 each time; the fights differ after ~34 actions but
the leave lands within 2 s. Running its update (0x2adb3c) and the script in the interpreter (`interpwatch`) gave the same
walks at the same times as the recompiled code. With MHGU_SUMMON the monster is put back in front of the hunter 15 s after
it left, which looks like it walked to the exit and turned back; a hunter hitting it on its way out is the likely reason a
player sees it turn back (not tested). Also original: an idle hunter lying knocked down at an exit goes to the next area
(Ryujinx: twice in 30 minutes). Later the same day the reporter confirmed it happens on Switch too, and in all three of their
clips the monster stands against an (invisible) wall: the likelier trigger there is the anti-stall reposition of "Monsters'
stall timers" above. With a forward wall-contact bit set (status +0x7a4, the 9 sectors around its yaw: the 0x2c40a4 block),
+0x1418 grows 60x as fast and reaches 1800 in about half a second at 30 fps, so a monster rubbing a wall near its target
runs off to the 2000-3000 cm point 60 degrees off it (0x2c46c8), red eye still on. Original game behaviour (emstall.c keeps
it at 30 fps timing); our runs stood in open ground and never set it (MHGU_EMTRACE_POS "fl" stayed 0).
Tools: MHGU_SUMMON=<cm> (hle/dummy.c: the zone's large monster placed in front of the hunter outside the camp, again after 15 s apart;
hunter's HP +0x13d6, red part +0x13da held high, position pinned, or a knockback out of the area puts it back in the camp),
MHGU_EMTRACE_POS=1 (10 times a second: position, yaw, target), MHGU_EMTRACE_CMD=1 (each step of the AI script: interpreter 0x282f80,
rEnemyCmd, enemy\cmd_tbl\emNNN_00_cmdtbl in the monster's arc). A monster's species is en +0xb5f0. Swapping a quest's monster for a test: byte
+0x7e of questData_0000405 and a b_m01emNNN_00 set file (mtarc, from a quest with it on that map), in a mod.

Monster jumps and the frame rate (2026-10-27): fixed. Reported: Volvidon's body press (it leaps at the hunter and
lands on its back) far too fast, faster the higher the frame rate. Some actions move the monster with the velocity and
acceleration in its status block (*(monster + 0x1428) = monster + 0x1440: +0x40 position, +0x10 velocity, +0x20
acceleration) and integrate them once per update with no step: `pos += vel; vel += acc; acc.y += -0.2`, tuned for the
Switch's 30 updates a second. Measured (Volvidon, actions forced with emact, MHGU_EMTRACE=2): body press 7:92 / 7:93 at
30 fps in the air 1.0-2.2 s, 900 up; at 120 fps the same 900 in 1.0-1.4 s; everything step-driven around it
(wind-up, lying on its back) the same, so the whole action lasts as long - only the jump itself plays 4x fast. All
121 group 7 actions were timed at 30 and 120 fps: the rest last the same. The writer was found with interpwatch
(below): 0x1122e98 / 0x1122f34 (rising / falling), called with r0 = the status block. The same inlined integrator
(searched for: vel += acc stores on a status block) is in four blocks: 0x1122b40 / 0x1122b90 (Arzuros / Lagombi /
Volvidon hops, vertical only), 0x1122e3c / 0x1122ed8 (body press), 0x10f6ea8 (Zinogre, no jerk term). Fix
(runtime/hle/emjump.c, tools/gen.py EMJUMP): their 26 stores advance the sequence by s = step / 2 updates (1 at 30 fps;
at most 1) with Newton's forward differences, exact for that cubic sequence, so the monster is where the 30 fps game
has it at every 30 fps frame. Checked: 7:92 / 7:93 at 120 fps now in the air 1.05-2.2 s, apex ~900 at 1.7 s, as at 30
fps. MHGU_NO_EMJUMP=1 turns it off (for comparing). Tested by the user at 120 fps: the body press looks right now.
Volvidon's 7:98 (a hop, then a drop of ~5000) is the same code: at 120 fps it now follows the 30 fps curve within a
few units (before: fell 3-4x fast). Other position updates, read (2026-10-27): a looser search (a store to [rX,
#0x44] with a load of [rX, #0x14] and an add within 8 instructions before it) also finds 0x27b39c, 0x27b624,
0x27c754 (shared monster code), 0x10f740c, 0x10fa484, 0x11002dc, 0x129de8c: `pos += vel * step`, the step being the
monster's own +0x1c (2.0 at 30 fps, 0.5 at 120: the engine step); 0x1242e5c, 0x12fbb68, 0x1313c50, 0x11d1354: also
scaled; 0x11bcd84 / 0x11bd044 set the height from a curve function (not accumulated); 0x21a554 is stack temporaries.
None unscaled. Duramboros (suspected by the user: a jump like Zinogre's): quest 404 moved to the Arena with em055
(test mod DuramborosArena, the spawn from q0010749's b_m09em055_00), all group 7 actions (0-51; its AI only uses
groups 1, 2, 7) swept at 30 and 120 fps with positions every update: every action lasts the same, and none rises or
falls fast at either rate (fastest ~800 units/s; Volvidon's body press: 2900 at 30 fps, 7600 at 120 before the fix).
Not covered by the search: gravity added per update to a velocity whose position use is scaled (jumps would come out
lower and shorter at high frame rates rather than faster) - the vertical speed comparison would show that too.
Tools for the next suspect: scratchpad-style test mods (quest 404 in the Arena with another em), MHGU_EMTRACE=2 sweeps
at 30 and 120 fps, then compare the fastest vertical speed per action.
Test setup (scratchpad, not in the repo): quest 404 (Hunt a Volvidon) moved to the Arena by a test mod (stage byte
+0x14 of questData_0000404 = 9 in its arc and in loc\arc\quest\vq.arc, the Village list's copy the counter takes the
stage from; the Arena's b_m09em062_00 spawn), MHGU_QUICKHUNT=404, then the hunter walks from the waiting room (north
2 s, east 2.7 s, north through the gate: an area change, so the hunter can't be placed there by poking its position).

Uroktor's leap out of the ground (2026-11-22): fixed. Reported: alone (not in multiplayer), an Uroktor (ems040, small
monster, species 0x1028) that drills up out of the ground snaps from the drill into standing instead of leaping into the
air and landing; its half-out spit attack is fine. Action 7:44 (update 0x13085e8, sub-state +0x1a1): when the drill
motion ends it stores a launch speed (size x 12.5, 100 here) to the vertical velocity, moves once with it (0x27d718:
pos += vel * t + acc * t^2 / 2, t = the monster's step +0x1c, 2 at 30 fps), then sets the velocity to 25 and the gravity
+0x24 to -0.6. The airborne sub-state lands (0x2bf5a0, then mode 0 via 0x2bc8b0 puts it on the ground height +0x5b4)
as soon as it is below ground + size x a species height (~150), rising or not. At 30 fps the launch lifts it 200 and it
arcs up to 724 (4.8 s action); at 240 fps it lifts 25 and lands the next update (peak 29, 3.4 s). Fix (emjump.c
emjump_launch, gen.py PATCHES 0x1308838, the launch speed's store): the speed that makes that one move 2v + 2a, as long
as the 30 fps update's; untouched at 30 fps and below; MHGU_NO_EMJUMP=1 turns it off too. Checked at 240 fps: five
natural leaps peak at 724-726, 4.8 s, and the height every 100 ms matches the 30 fps run within 1-2 units. Seen right in
game by the user. Searched: no other call of the one-update move (0x27d718 / 0x27d7c4, 131 calls) is followed by a reset of
the vertical velocity. Rig (scratchpad, C:\MHGURecompile\scratch-urok): quest 427 (Uroktor quest, Volcano), start area 4,
then out and back in (STICK_DOWN 700 / STICK_UP 900 at 240 fps): small monsters aren't spawned in the area a hunt starts
in with MHGU_START_AREA, only after an area change. MHGU_EMTRACE_ZAKO=2, acts.py (per action: length, height range) and
curve.py (height every 100 ms of the leap). Finding the code: the zako set lists (quest\zako\emSetList, "ESD" blocks per
area, species byte = ems number) gave 0x28 for Volcano / Volcanic Hollow only; interpwatch on status +0x44 with the
class's vtable entries (0x1a15944) as the function list showed the writers.

Plesioth at 30 against 60 fps (2026-12-05): its hop out of the water fixed; the rest small, not fixed. Reported: online,
Plesioth "teleports" slightly more often than other monsters; players suspected a host at 60 fps and a client at 30 (the
owner sends each new action with the monster's position; the others put it there). Sweep (rig scratchpad
C:\MHGURecompile\scratch-ples: Hub quest 10656, MHGU_START_AREA=1, MHGU_EMACT_PLACE=700_0, every action forced with
emsweep, 30 and 60 fps alternated back to back per action, 3 pairs each; one sweep at 30 then 60 then 90 misled: the
water moves 6:4-6:7 pick a heading from the target, so compare only back to back): of 24 moving actions most paths match
within 10-40 units. 6:14, the hop out of the water, peaked ~136 higher at 60 fps (~180 at 90); landing the same. It is
launched from under the water (speed 144, gravity -6 a frame) and moved by 0x27d7c4, which ends in the ground lift
0x2bf0f4 (below the ground: set there, returns 1; the hop's code at 0xf69f78 ignores that while it rises): the first
move ends below the ground, so the arc starts from the ground one update into the hop, 2 frames at 30 fps (speed 132),
1 at 60 (138). Fix (runtime/hle/emjump.c, hook on 0x2bf0f4 for that caller only): while less than 2 frames of the hop
have gone by, a lift leaves the monster as far under the ground as the arc still rises by frame 2, so it is at the ground
at frame 2 with speed 132, as at 30 fps. Peak 2164-2165 at 30, 60 and 90 fps (3 hops each; before 2251-2263 / 2366-2398
/ 2445). MHGU_NO_EMJUMP=1: the original; MHGU_LOG_EMJUMP=1 logs the lifts. No other of the 131 calls of 0x27d7c4 /
0x27d718 is followed by that "landed while rising" test. Not fixed, small: the lunges 7:34 / 7:36 ~70 units (5-7%)
shorter at 60 fps, 6:0's leap ~100, 6:5 / 6:10 ~20-30. Traced (MHGU_MOTRACE=1, now with "[setmo]": every motion set on
a large monster, 0xb54640: layer, motion, flags, blend, the frame it replaced; all through 0x73a38c): the motions
themselves end the same (frame = length at both rates) and their root motion covers the same frames. The difference is
when the monster's own code cuts a motion short: 7:34's wind-up (motion 4) was cut at frame 12.015 at 60 fps and 14.000
at 30 (a check like frame > 12; 60 fps frames drift above whole numbers when a frame runs long, step 1.015 then, ~3.5%
of updates here), so the lunge starts 2 frames sooner, and the old motion's last root delta, applied in the new motion's
first update, is 1 frame of movement at 60 fps and 2 at 30. These checks are in each monster's action code, evaluated
on the 2-frame grid at 30 fps and every frame at 60: up to a frame of movement apart per cut, in either direction, and
they differ between two 30 fps players too when one has long frames. No single place to align them (the motion player's
own end test, 0xb51f2c / 0xb51f68, isn't where they come from). Dead end: the wall push (0x2a74b8, sphere sweep
0x249a84) behaves the same at both rates.

Running with the Moofy (2026-11-22): fixed. Reported: in Bherna, carrying the Moofy and running (R held) is far too
fast at 240 fps; walking with it is right. The carry run (action function 0x494200, motions 0xc91 / 0xc92) moves the
hunter by the animation (cModel root motion, 0xb55aa0, step-based) and in its state 1, every update the stick is held,
also pushes them along their facing: 0x494308, `pos += (sin, 0, cos) * 2.5` (angle = player +0xfec x 2pi / 65536), no
frame step: 75 units a second at 30 fps, 600 at 240. Walking has no push. Fix (runtime/hle/plcarry.c, gen.py PATCHES
0x49430c, the `vmov.f32 s6, #2.5`): 2.5 x the player's step +0x1c / 2; the same at 30 fps. 0x49028c is the same code
with motion 0x138f (not identified), patched the same (0x490380). MHGU_NO_PLCARRY=1: the original. Measured (one game,
fps switched live, the test save; the user picked the Moofy up): 405 units/s at 30, 60, 120 and 240 fps (the original
at 240: ~930). A scan of the player code (0x470000-0x4d0000) for `pos += ...` stores without the step found only these
two per-update pushes (0x4ae390, 0x4be178, 0x4c89dc are one-off placements). Found with interpwatch on player +0x40
(the town hunter, r0 of 0x48d1f0) with the player's vtable entries (0x1948534) as the function list. Not checked: the
0x138f twin in game, eggs carried in a hunt.

Ballista aim (2026-11-29): fixed. Reported (controller): in quests with a ballista (Nakarkos) left / right aim is fine,
up / down far too fast at high frame rates; and does the mouse aim it? On a ballista (common action 0001:145 /
0001:146, function 0x4d9720 via the dispatcher 0x4cc98c; a weapon-class copy at 0x140fa1c) the aim reader 0x4a07a8 runs
with mode 2 and calls 0x4a1738: the yaw arrives scaled by the step (`* step * 0.5`), but mode 2 adds the pitch step s0
to the aim (player +0x14b8, -100..100) once per update (0x4a1894), truncates it to a whole number and makes +0x2714
from it (45 degrees up at 100, 35 down at -100). Fix (runtime/hle/ballista.c, gen.py PATCHES 0x4a1894): s0 x the
player's step +0x1c / 2, the fraction carried per player (2.3 x 0.125 an update at half tilt would otherwise truncate to
nothing). The mouse already reached the ballista through mousecam.c's aim-turn hook (mode 2), but with the bowguns'
scale and fractional aims, which the game's truncation dragged back toward 0 (the aim drifted to 0 by itself and the
mouse couldn't raise it past 0); mode 2 now gets whole aim units at the ballista's own scale (ballista_pitch). Measured
(MHGU_BALLISTA_LOG=2, the stick by the control file's new `vpad <n> a<axis> <value>`): the stick's step is 4.2 an update
at full tilt, 2.315 at half, at 30 and 240 fps alike; the aim moved 126 a second at full tilt at 30 fps and with the
fix at 240 (1008 a second before: 0 to the limit in 0.1 s), half tilt 71.8 vs 68.6 in 0.98 s. Mouse: 250 counts (20
degrees) up = +44 aim units (0.45 degree each), down the same back, below 0 at 0.35 degree a unit; no drift while still.
Yaw: the stick turns it 69 degrees a second with no limit, the mouse 2250 counts = 180 degrees, 4500 = a full turn.
Rig (C:\MHGURecompile\scratch-ballista, route.sh <tag>, FPS=, MHGU_DUMMY=3000 so Nakarkos stays put): quest 1026 Grave
Peril; poking the hunter's position outside the camp takes it to the arena (area 1), poked again next to ballista 2
(2047, 400, 5985; the gimmick manager *0x1a977a0 lists ballistas at +0x318, position +0x40, id +0x15a4), then the
use-point byte player +0x32b0 = 2 and `plact 0001 145` mount it. (Pressing A there showed a crossed-out ballista prompt
and only crouched, with or without Ballista Ammo, item 0x6ba, in the pouch: not found out why, likely something the
quest unlocks.) Not tested: by hand with a real controller and mouse, the aim invert settings, firing, other gimmicks
(cannons use mode 1, whose pitch was already step-scaled), the weapon-class copy 0x140fa1c.

Monster turns and the frame rate (2026-11-21): Duramboros fixed, Deviljho not reproduced. Reported: one of Duramboros'
spinning attacks far too fast at high frame rates; a Deviljho bite (calm, not enraged; not confirmed by the reporter).
Rig (scratchpad, C:\MHGURecompile\scratch-emspeed): quest 627 (Duramboros alone) / 1007 (Deviljho alone),
MHGU_START_AREA=1, MHGU_SUMMON=1200, MHGU_EMTRACE=2 (now with the heading, status +0x54, and the motion speed, status
+0x398, every update), `emsweep 7 0 90` at 30 and 240 fps side by side, then per action: length, path, peak speed,
total turn and peak turn rate. Duramboros 7:32 (a charge ending in a long turn on the spot): at 30 fps 225 degrees in
all, peak 180 deg/s; at 240 fps 1168 degrees, peak 1308 deg/s. Writer (interpwatch on +0x54): 0x10dc75c, turning by
`C / ((C2 / speed) * step / 2)` per update, where the block before it (0x10dc6a8) has `C / (C2 / speed) * step / 2`:
the same at 30 fps, 8x per update (64x in real time) at 240. Fix (runtime/hle/emturn.c, tools/gen.py PATCHES
0x10dc744, its vdiv): the quotient times (step / 2)^2, the integer fraction carried per monster; MHGU_NO_EMTURN=1 the
original. Checked: 7:32 at 240 fps 224 degrees, peak 179 deg/s (3 runs); 30 fps unchanged (225, 180). The other
group 7 actions of Duramboros last, move and turn the same at both rates. A scan of main for a division by
something made from the step (vldr [rN, #0x68] then vdiv within 16 instructions) finds this one only in monster code;
the other heading writes that use the step (0x109a0dc, 0x109a3e8, 0x10e8b0c) multiply. Deviljho (em043, action code
around 0x1075000-0x1085000): all 91 group 7 actions at 30 and 240 fps last the same, have the same motion speeds,
paths and turns (differences only where the AI-driven aim differs between runs); his turns and moves go through the
shared 0x277114 (heading) and 0x2c2864 (root motion), both stepped; his own unscaled +0x54 / +0x40 writes (0x107ca6c,
0x107d9c8, 0x1079b00, 0x1079da8) are one-off offsets when a motion starts. Not covered: actions the sweep plays with
the hunter straight ahead, so a bite that homes in on a hunter at its side was not seen turning; enraged vs calm
variants were not told apart.
Akantor's tail swipe (2026-12-07): fixed. Reported (issue #442): Akantor's "Attack ID 0700" tail swipe does a slow spin at
high frame rates, normal at 30 fps. That ID is action 7:0 (7:36 is the same move). Quest 1017 (Akantor alone, Ingle Isle),
emsweep 7 0 60 at 30 and 240 fps: everything matches except 7:0 / 7:36, 91 degrees turned at 30 fps and 730 at 240
(no movement, 6.7 s). Writer (interpwatch on status +0x54): 0x103e0e8 in 0x103e054 (sub-state 1), every update
`heading -= (int)(16384 / (motion length / 2))`, a quarter turn spread over the motion's 30 fps updates (length +0x504
in 60 fps frames, via 0x2b09f0) with no frame step. Fix (emturn.c emturn_per_update, tools/gen.py PATCHES 0x103e0d0, its
vdiv): the quotient times step / 2, the fraction carried. Checked: 91 / 91 / 92 degrees at 30 / 60 / 240 fps, both
actions. Scan of main for the motion-length getters (0x2b09f0 / 0x2b09e4) followed by a vdiv and a heading store: the
other hits (0x1181204, 0x1183e64) set the heading from the motion frame (absolute), not per update. Rig (scratchpad,
C:\MHGURecompile\scratch-akan): run.sh <tag> 1017 <fps>, ana.py, scan.py.
Seltas Queen hauled up by Seltas (2026-12-07): fixed. Reported (issue #442): when Seltas bails the Queen out of a pitfall
trap and drops her on the hunter, at high frame rates the drop is skipped: she "teleports out of the air" and charges.
Seltas Queen is em069 (species 0x45), Seltas em076 (0x4c); quest 628 (both, Primal Forest; area 2 has dry ground, area 1
is all water where traps can't be set). The lift: while Seltas rides her, she starts 7:58 (Seltas 3:66), is put 500 x
her size above where she stood, rises for 1.4 s, then 7:51 (mode 5, from Seltas): falls (vy -30, gravity -3) and lands
at the ground (0x2bf178: the collision's ground under her, landed when at or below it). Natural chains also go through
7:50 (Seltas 3:60 lifts her), the same fall. 7:58's sub-state 1 (0x1198be4) sets the velocity afresh each update to k x d
(k from 0x2b0a24 on the motion, 1 here; d at status +0x20, y 5, which is also the acceleration) and moves with 0x27d718
(pos += v t + a t^2 / 2, v += a t): with the velocity reset every update the a t^2 / 2 term doesn't add up the same at
other steps, 5 + 2.5 t height a 60 fps frame: vy logged 15 at 30 fps and 6.25 at 240, she rose 338 a second against 600
(gain over the lift 928 against 1225 at the same size), and the drop started ~450 lower: from a pit hardly out of it.
Fix (runtime/hle/emjump.c lift_move, a hook on 0x27d718 for the caller 0x1198c44 only): the acceleration counts as a x
2 / t in that move (term a t, v += 2a, as at 30 fps), then is put back. Checked (forced 7:58 once merged, liftx.sh):
vy 15 at 30, 60 and 240 fps, height against time the same rise (~600 a second) at all three; the instant start offset is
500 x the Queen's size (446 / 0.891, 455 / 0.909, 473 / 0.945, 463 / 0.927), so runs differ by the quest's size roll.
30 fps unchanged (gain 1225 before and after at size 0.891). MHGU_NO_EMJUMP=1: the original. A natural pitfall
bail-out was never seen in these runs (the trap only caught her unmerged, and Seltas didn't come; merged she wasn't
caught), so the end-to-end case is untested; the 7:50 / 7:51 drop itself was already the same at 30 and 240 fps (vy and
landing, also with MHGU_NO_EMJUMP / NO_ATKSTEP / NO_EMTURN). Beware the root arch at area 2's camp exit: a drop over it
lands on its top (~1200, at either rate). Other calls of 0x27d718 with a velocity store in the 12 instructions before
(scanmove.py, 42 sites, most one-off launches like Uroktor's) were not checked for this per-update reset. Debug: the
[em] trace (MHGU_EMTRACE=2) now ends with the ground height (status +0x5b4), the sub-state (+0x1a1) and vy (+0x14).
Rig (C:\MHGURecompile\scratch-akan): seltas.sh <tag> <fps> <area> (quest 628, 5 Pitfall Traps poked into pouch slot 0
and selected: pouch *(*0x1a3a828) +0x1a + 4n item id u16, +0x1c count; Pitfall Trap is item 0x53, names in
eng/table/itemData_eng.gmd at 25 + 2 x id), liftx.sh / dropx.sh (wait until Seltas rides her: whenmerged.sh, then
emact), nat.py, pair.py (Seltas sweeps with MHGU_EMACT_SPECIES=4c), mergetrap.sh.

Hellblade Glavenus' tail slam (2026-11-25): no frame-rate difference found. Reported (the Pierce reporter, recomp at 60
fps, a GIF): in the black-tail state, the overhead tail slam (rears back, pivots ~90 degrees, tail down beside the
hunter) "loses its hit"; players also say Glavenus misses this slam slightly now and then on its own. Rig
(C:\MHGURecompile\scratch-glav, run.sh <tag> <fps>): Hub quest 41201 can't start from the Village (0x2125b8 crash),
so the scratch-qlist save goes to the Hunters' Pub (X, RIGHT, A, DOWN, A) and `depart 41201` from there;
MHGU_START_AREA=1, MHGU_SUMMON=1200, MHGU_EMTRACE=2. New debug aids: MHGU_EMACT_PLACE="<cm>_<deg>;..." puts the monster
that far from the hunter, the hunter that many degrees off its facing, before each emact (cycling the list); the
[em] trace has the hunter's x z ("pl"); emact logs the monster's status block and scale (+0x60); MHGU_SUMMON logs
"hunter hit" when the hunter lost HP (not the game's resets of HP to its maximum, +0x13d8). The slam is 7:82
(2.9 s; two variants: ~240 units with a turn of up to ~50 degrees, or ~900 straight on). All 24 group 7 actions last
the same at 30 and 240 fps. Moves first seemed 7% shorter at 60 / 240 fps (7:82 straight: 944 against 882), but
that was the quest's random size: 7:82 at 900 cm straight on, 30 fps scale 1.177 path 942, 60 fps scale 1.133 path
907, 800.3 / 800.5 per unit of scale; turns 24.8 / -10.9 against 24.8 / -10.4. Position writers (interpwatch): the
motion's root motion 0x271e70 (from 0xb52c38), copied to status +0x40 at 0x2c2864, then the slope factor 0x4330b8
(max(1 + dot(move dir, slope) * k, 0.1), direction only).
Hits on the hunter, same day (follow-up report: "melee hit detection disappears for some monsters"): no difference.
One run (same monster size) alternating 30 and 240 fps live (control "fps") between attempts, each from the same start
(MHGU_EMACT_PLACE), hunter pinned with MHGU_SUMMON_HP=max (topped up to its own maximum, +0x13d8, every update; each
loss below it logged as a hit; the default 5000 left the HUD's bar empty and hid most hits). Real hits only (more
than 2 HP: Hellblade's fireblight ticks 2 every 0.67 s), 100 ms or more into the attempt: 7:15 (a tail attack)
15/28 at 30 fps, 16/28 at 240; 7:82 (the slam) 16/28 and 17/28; 7:13 8/8 and 7/8; 7:20 8/8 and 8/8 with the same
damage at the same times. A first small run (8 each) looked like fewer tail hits at 240 (3/8, 4/8): chance, gone with
20 more each (9/20 vs 13/20, 10/20 vs 13/20). Hunter attacks for comparison: the attack object (0x368960 sets it up;
player +0x3020) has +0x5c / +0x60 = frames to open / open, as floats from its data, counted down by the step (seen at
240 fps: 10.0 down to -0.026, no whole numbers). Monster attacks don't go through 0x368960 (its callers: 0x4b737c,
hunter; 0x1337300, kind 3) nor through 0x370968 against the hunter (MHGU_LOG_PLHITS=1 in hitsync.c logged none while
the hunter lost HP); their timing wasn't traced, only measured as above. Scripts: scratch-glav run_fps.sh (ACTS,
STARTS, REPS, GAP), hits2.py. Not covered: the black-tail state (the quest's Glavenus had its tail glowing from the
start in every run), other monsters, 60 fps (only 30 and 240), the reporter's own setup.
Found and fixed (2026-11-27, not yet confirmed by the reporter): monster attack windows end later on the Switch. The
reporter's video (60 against 30 fps, the hunter standing at the base of the tail) and their Forge plugin (black tail at
the start: status +0x1bb bit 3, copied to monster +0xcac8 so the action-start callback 0x100242c leaves it, countdown
monster +0xcafc; the game's own way in is 7:248, the sharpening; always enraged: status +0x518 = 1, timer +0x514; every
attack request 0x75574 turned into 7:247, the black-tail tail slam) pointed at the black-tail slam, which the tests above
never used (7:82 is the glowing-tail one, and the sweep stopped at action 90). The hit test (0x36bb38: an attack's shapes,
spheres and capsules at their current positions, against the target's capsule, 0x368198 / 0x367b5c / 0x3683dc; target
+0x13cc bit 2 skips it, 0x47c6f8; a hit goes to 0x378b00, which writes the hunter's hit record, applied in the hunter's
update 0x49b6c0 -> 0x4f121c) has no previous positions, and the slam's shapes match at 30 and 60 fps at the same point
of its window, so 60 fps tests a superset of 30's positions within the window. The difference is at its end: the attack
update 0x36919c counts the delay (+0x5c) and then the window (+0x60) down by step x the owner's motion speed (+0x50c,
+0x31 bit 1), and switches the attack off (+0x05 = 0) only on the update after the one that took the window below 0;
that one still tests, with the shapes where it has moved them, up to 2 frames x speed past the window's end at 30 fps,
1 at 60, 1/4 at 240. 7:247's tail reaches the ground at the very end of its window (delay 82, window 20, speed 1.207
enraged): the last test at 30 fps was at -1.85 frames with the tail 64-128 units into the hunter's capsule, at 60 fps at
-0.65 with it from 8 units into it to 229 short (rig, forced misses, MHGU_COLLTRACE=2). Fix (runtime/hle/atkstep.c,
runtime only): a monster attack's (+0x6d == 2) window is stretched when it starts to end at the first multiple of 2 x
speed from its start at or past its end, where the 30 fps game's last test is; at 60 fps that test then lands at 0.00
with the tail 66-139 units in, as at 30. Hit counts stay noisy either way (black slam landed 12-14/18 at 30 fps and
12/18 at 60 before, ~15/18 after), so the per-update geometry is the evidence. MHGU_NO_ATKSTEP=1: the original,
MHGU_LOG_ATKSTEP=1/2 logs. The hunter's own attacks (same update, +0x31 = 7: by the motion speed) were checked and left
alone: every one measured (Great Sword testsave/save_0, Charge Blade testsave/ninja/save_guild, rig C:\MHGURecompile\
scratch-melee, run.sh with SAVES / SEQ) has delay and window in whole 2-frame steps (4-60, 8-22) at speed 1, so the last
test is at the window's end at 30 and 60 fps alike (MHGU_PLCOLL=2 at 30 / 60: last tests at -0.02 / -0.01); hitstop
(speed 0.1 for ~10 frames) can put a window up to ~0.4 frames off that grid at 30 fps, after the swing has hit. The start
of a window (high rates opened it up to a step before the Switch's first test) is covered since 2026-11-28 (below).
Debug aids (dummy.c / emtrace.c): MHGU_COLLTRACE=1/2 (MHGU_COLLTRACE_PL=1: our hunter's attacks against hunters' targets
instead), MHGU_PLCOLL=1/2 (our hunter's attacks against monsters, 0x36c0c0, hits via 0x370968; =2 drops the hits),
MHGU_HB_BLACK=1 / MHGU_HB_RAGE=1 (before each emact), MHGU_SUMMON_NOPIN=1,
MHGU_SUMMON_WALK=<units/s>; Hellblade's group 7 actions 200-252 (seen: 200, 227, 228, 234, 240, 245-248, 252).
Explosions: the spawned blast objects (vtable 0x19f3104, window 9990) live ~300 ms at 30 fps and ~325 at 240, untouched.

Critical Juncture against Hellblade Glavenus (2026-11-28, runtime/hle/atkstep.c, same reporter, issue #23): "at 30 fps
Critical Juncture hits the head easily, at 60 it is very inconsistent", in damage and in whether the monster flinches.
Two GIFs: Hellblade's sharpen-and-spin (7:251: hops back, turns to the hunter, sharpens ~2 s, a spinning lunge at
~3.7 s; the game follows it with 7:233) countered at 30 fps slashes the head and Glavenus stops, at 60 the slash catches
the body or tail as it spins past and it carries on. The counter: the stance is player action 0010:060 (the Long Sword
Art in slot 1 of scratch-glav's save), a monster hit in it starts 0010:061, whose slash (an attack with no delay, window
15, +0x38 000100b4) is made in the hunter's update after the hit and tests in that same update, after one countdown: 2
frames after the hit at 30 fps (open 13), 1 at 60 (open 14). The monster hits the hunter with 7:251's lunge (attack
+0x38 00030064, delay 237 at speed 1.05) at the same moment at both rates (2.1 is twice 1.05), so the slash came a
frame sooner at 60, with Glavenus ~54 units less far along its lunge: the same start and heading gave x 509 at 30 fps
and 455 at 60, and the part in front of the blade changed (counters on part 1: 5 of 12 at 30 fps, 0 of 10 at 60, one
Glavenus with the rate switched live). Fix: atkstep.c now also moves a window's start, for hunter weapon attacks
(+0x6d 1, +0x10 0: not shells, kinsects, phials) and monster attacks: when a window starts its delay goes to where
the 30 fps game first tests (the first whole number of 2-frame steps x speed at or past the delay, at least one;
half an update short of it, so float error can't make it an update late), the window shortened by as much so its
end stays (monster windows still stretched at the end as before). Checked (scratch-glav, 30 / 60 / 120 fps live in
one run): the slash's first test at open 13 at all three (the hunter's counter motion at frame 2.000 in each), the
monster at the same place at the hit for the same start (300_45: 513, 2836 at all three). Which part a slash over two
parts takes varies on its own (same rate, same place: part 6 one time, part 2 the next), so per-part counts stay
noisy. Glavenus' long spin window (delay 227 at 1.05) now opens on the Switch's update too (it opened one 60 fps
update sooner); 237 already did. What stays different: a monster attack is tested every update, so at high rates it
can connect between two of the 30 fps game's tests (seen: the counter set off by the earlier spin window at 60 / 120
fps where at 30 the later one did). Things ruled out on the way: Glavenus' position and pose (its attack shapes in its
own frame and its position are the same at the same moment at 30 and 60 fps; its motion layer's frame counter, +0x4fc,
runs one update ahead after a blend-in, +0x500 / the pose don't), and the "shorter hop at 60 fps" first seen, which was
the quest's random size (compare 30 and 60 only within one run, with "fps"). Rig: scratch-glav seq_cjf.sh (STARTS,
REPS, F2 "60 120", KD = when the Art is asked for), cjtrig.py (per attempt: the open value at the trigger, the part,
the monster's reaction and place), cjev.py, cjshape.py; debug aids MHGU_ART_FULL=1, control "art <n>", MHGU_CJTRACE=1,
MHGU_MOTRACE=1 (emtrace.c, need MHGU_EMTRACE), MHGU_PLCOLL's hit lines now with the parts' damage (+0x488) and the
hunter's motion frame.

Spirit Reckoning's last slash (2026-12-06, runtime/hle/atkstep.c, report: "at 60 fps and above the final hit almost
always misses when facing the monster, hits only with my back turned; at 30 fps it works"). Valor Long Sword in the
Valor state (player +0x274a bit 0x40; the Valor gauge is player +0x2790, max 1000, 0x4a33a8 adds to it) with a full
Spirit Gauge: R gives 0010:130, 023, 136, then 0010:117, two attacks: +0x38 00010029 (a vertical slash from behind to
in front) and 00010046 (window 10: from in front up over the head to behind, ~55 units of tip a frame). Cause: the
Critical Juncture start rule above, which delayed every hunter attack's first test. An attack's shapes are placed from
the hunter's pose of the update before (the 30 fps game's at motion frame 50.0 equal the 240 fps game's at 48.28), and
the 30 fps game counts a whole step in the update that makes the attack, with that pose unmoved; so the 30 fps game
tested 00010046 over poses 84-92, the 240 fps game (with the start rule) over 86.5-94.5: the in-front part lost, more
behind. Fix: an attack made while its motion is at most one update in (Critical Juncture's slash: motion frame 1.0 at
60 fps, 0.5 at 120, 0.25 at 240, checked with plact 0010:061) keeps the start rule; one its motion makes along the way
instead has (2 - step) x speed taken off its countdown when it starts (the delay first). 60 fps then tests 00010046
over poses 84-92 with the tip within a few units of 30 fps', 240 fps over 84.75-92.75. Before 2026-11-28 high rates
tested from the same start but ran ~2 frames further along at the end. Rig C:\MHGURecompile\scratch-spirit: run.sh
<tag> <fps> (testsave/save_0, quest 605 area 1, MHGU_DUMMY at DIST, hidden, its own exe in bin/), seq_valor.sh (VBIT=1
pokes the Valor state, Spirit Gauge player +0x2780 = 100), seq_rates.sh (FL rates live), local117.py (each test's blade
in the hunter's frame; needs MHGU_PLCOLL=2 MHGU_COLLTRACE=1: dummy.c now traces our hunter's shape tests too and logs
its position and heading), rates.py, seq_cjact.sh (SAVES=saves_glav). MHGU_ATKSTEP_GRID=1 brings back the 11-28 rule.
Not checked: the real counter against a monster's hit after this (plact only), a reporter's own setup; quest 605's
monster is too large to show the miss (its head sits behind a hunter 300 cm away), so the evidence is the geometry.

Great Sword charged slashes (2026-12-17, runtime/hle/atkstep.c, issue #23, 0.22.2 report with screenshots: "at 240 fps
the Great Sword loses its damage hitbox above the head when performing charged slashes", fine at 30 and 60). The
charged slash (0010:027 after the charge 0010:019 or the draw charge 026) makes its attack (+0x38 00010041 at full
charge, 00010030 from the draw) as its motion begins, with delay 38 and window 10. That put it under the start rule
(whole steps at speed 1: nothing changed) and not under the 12-06 pose rule, which only took attacks made along the
way. Both rates first test it at motion frame 34, but the shapes come from the update before: pose 32 at 30 fps (blade
at 128 degrees, tip 324 up and 134 behind the hunter), 33.75 at 240 (112 degrees, tip 74 behind), so 240 fps never
tested the start of the arc over and behind the head. Same for every attack made as its motion begins with a delay
(the wide slash, delay 54: 30 fps tested poses 46-62, 240 fps 47.75-63.75). Fix: such an attack whose delay is over one
step has its first and last tests put on the 30 fps game's (whole steps from the update that makes it), each
(2 - step) x speed sooner. Checked (rig C:\MHGURecompile\scratch-gscharge: run.sh <tag> with BIN, MODS, EXTRA env;
go2.sh to area 1 of quest 404 with the dummy; charge.sh <tag> <fps> <out>; blade.py <seg> [+38]: each test's blade in
the hunter's frame; testsave/gs/save_a, Alchemy): charged slash poses 32-42 at 30, 60 and 240 fps, tip within a unit;
wide slash 46-62 at 30 and 46.03-62.05 at 240. Attacks with no delay or one step of it (Critical Juncture's counter)
keep the start rule; attacks made along the way keep the 12-06 rule. Not checked: real hits on a monster above the
hunter (the dummy stands in front; MHGU_PLCOLL=2 drops hits so whole windows are traced), other weapons' moves.

Body pushes between hunters and monsters (2026-12-13, runtime/hle/pushstep.c, issue #23: "attacks from many monsters
displace the hunter a considerable distance", and rolling into a monster changes where the roll ends; GIFs on yuzu at
60 fps and 0.21.2 at 120 fps, Boltreaver Astalos, move 7:160). The body-push pass 0x37c518 runs once an update: 0x37c540
clears every character's push (hunter +0x1040 vector, +0x1050 flag; monster status +0x530), then 0x37c9d0 tests each
hunter's sphere (radius 50) against each large monster's body shapes (0x37cf40, also other objects 0x37d7d8 / 0x37dfb4),
0x37cbf0 hunters against hunters, 0x37ce14 monsters against monsters. The push is the whole overlap (the sum of the
shape tests' directions at the deepest one's length), handed by 0x37f188 and its twins to the lighter of the two by
weight class (0x2aa278; half each when equal), and a hunter's is added to its position in its next update (0x49c644).
Found by watching hunter +0x40 under the interpreter (writers: root motion 0xb55aa0, velocity 0x739f4c, rotated root
motion 0x73a794, and 0x49c644 adding +0x1040) and a scan for stores to +0x1040..+0x1048. No step in any of it: the 30 fps
game samples the overlap 30 times a second, and a body part sweeping through the hunter (Astalos' spin) is caught on
one or two of its updates; at 240 fps on every update, each pushing the hunter out by the little the part moved, so it
is carried along with the part. Measured (scratch-push rig, quest 41611, 7:160 forced 400 cm from the hunter,
MHGU_PUSHTRACE=1): thrown by the hit (0040:25), the hunter took 46-93 units of push at 30 fps (2 updates) and 240-1232
at 240 fps (up to 45 updates of 5-11 units in the air beside the spinning body); where it landed varied from 674 to
1098 units away at 240, 811-927 at 30. Fix: below a step of 2, the clearing runs every update and the tests only on the
updates that end one of the 30 fps game's 2-frame steps (step summed). After: 31-154 units of push at 240 fps, landing
805-838 away (30 fps: 811). The cost: a hunter pressed into a monster sinks in for up to a 30 fps step before it is
pushed out (seen: 0.5 units an update, popped out every 8th at 240 fps), as on the Switch between two of its frames.
MHGU_NO_PUSHSTEP=1: the original; MHGU_LOG_PUSHSTEP=1: passes run / skipped a second. Debug aids added: dummy.c
MHGU_PUSHTRACE=1 (every push our hunter is part of, with both vectors and its action), MHGU_DUMMY_FIXED=1 (the held
monster placed once, again at each "dummy" command, the hunter free; MHGU_DUMMY_NOSTOP=1 keeps its motion running: with
its motion stopped the dummy takes no body pushes at all), emtrace level 2 also logs the hunter's action and height
("pa", "py"), MHGU_SUMMON_NOPIN keeps the first spot for MHGU_EMACT_PLACE. Rig C:\MHGURecompile\scratch-push: run.sh
<tag> <fps> [quest] (default 41611, the scratch-glav Pub route, hidden), seq_act.sh (emact $ACT), seq_roll.sh /
seq_walk.sh (with MHGU_DUMMY_FIXED), seq_watch.sh (interpwatch over $FNS at hunter +$OFF), tot.py (pushes per forced
move), ana2.py / path.py (hunter paths). Not checked: by the reporter or in real play; the roll itself only against an
animating held monster (noisy: it still attacks); hunters pushing each other, monsters pushing each other, Palicoes.

Start in an area (2026-11-18, debug, runtime/hle/quickhunt.c): MHGU_START_AREA=<n> starts every hunt in area n of its map, by replacing the area the random start picked (town +0xc9, copied to sGameControl +0x49 by the town's move 0x8bdfd0 when departing) for low rank's camp too. With MHGU_QUICKHUNT=<quest>, straight from start-up into that area, e.g. MHGU_QUICKHUNT=204 MHGU_START_AREA=8 (Harvest Tour: Arctic Ridge). Checked on that: the game's pick was area 0, the hunter arrived on the snowfield of area 8 ("hunter in area 8" in the camera trace). An area number the map doesn't have is not checked. Not a teleport: it only acts when departing.

Training dummy (2026-11-02, debug, runtime/hle/dummy.c): MHGU_DUMMY=1 holds the zone's first large monster in front of the hunter (240 cm, or MHGU_DUMMY=<cm>), in the hunter's area, its motion stopped, outside the camp: nothing can be hit in the camp. Every hit on it takes 1 HP and logs the damage it would have done, so attacks can be tested without chasing a monster; GU has no training area. Tested hidden on the unmodded game, quest 404 (Volvidon), Charge Blade: walk out of camp, hits logged per part. What it rests on: a player's weapon attack is one object at player+0x3020 (+0xc owner, +0x34 u16 its number, +0x38 s16 its motion value: damage is proportional to it, +0x5c / +0x60 frames until its hitbox opens and how long it stays open). A monster remembers the numbers that hit it (status +0x448, a fixed list; 0x36ba4c checks it in the collision update 0x36b15c): one hit per number, so a new number makes a new hit while the hitbox is open.

Buff icons and the frame rate (2026-10-28): fixed. Reported: with two or more buffs the icon beside a name on the HUD's status plates (yours, the other hunters', the Palicoes') takes turns far too fast at 240 fps. The plates (cUIOStatusPlate / cUIOStatusPlateGuests, update 0x834314) call 0x834d00 once per update for each of their two icon slots ({index, countdown, shown} at plate +0xf0 / +0xfc; tables of 54 and 36 icons at image 0x1839250 / 0x18395b0, tested against the player's buff flags +0x2840..+0x2864, rebuilt from the buff timers each update at 0x49f0xx): the countdown drops by 1 per update and is reloaded with 20, 0.67 s at 30 fps, 0.08 s at 240. Fix (runtime/hle/buffcycle.c, tools/gen.py PATCHES): the decrement (0x834d20) takes step / 2 updates (at most 1) in 1/65536 units and the reload (0x834ef4) is 20 of those. Checked at 240 fps (test save, quest 101, two buffs from their timers: player +0x287c and +0x2880 poked to 3000): the two icons change every 0.667 s, 12 times in 8 s.

Camera stuck after a cut-in at high frame rates (2026-11-15): fixed, not yet confirmed by the reporter. Reported (also on emulators, only at high frame rates): a ledge breaking in the Ancestral Steppe's area 7 takes the camera for a cut-in, which then stays looking down at the area for the rest of the hunt. The Steppe is stage 11 (m11d; stage 22 is the Desert, 5 the old Desert): its breakable ledges (uKowareModel, listed by the gimmick manager *0x1a977a0 at +0x21c, count +0x27c; area +0x182, id +0x188 = the area's sub-area, type +0x189, state +0x184, machine 0x713260) are 2:1-4, 3:1, 4:1-2, 7:1 (type 6, 200 damage) and 9:1. They collapse from hits (+0xd0 adds to +0x180 against +0x17e, 0x715a54) or a command (0x714f9c; cmd 0x18 breaks an id 1 ledge at once). A monster in the ledge's area and sub-area is told to fall with it (0x2a5900, status +0x91b); a hunter there falls (0x13e51bc), and the cut-in comes from the common script's camera helper 0x5d6df0 (state s16 at r1: 0, 10 showing, 100 done): every update the script says "show" it pushes its view on the stage camera's stack (camera +0x490, push 0x2162a8, pop 0x21635c, count +0x39c; the quest camera only drives itself with the stack empty), and it pops once at the end. It never checks that its view is already up: at 30 fps the script says "show" for one update (1 push, 1 pop), at 240 fps for 4 (4 pushes, 1 pop), and the 3 views left hold the camera on the cut-in's view for good. Fix (runtime/hle/stageview.c, tools/gen.py PATCHES 0x5d6e74): in state 10 the push is skipped. Checked (quest 924 started in area 7, the hunter dropped into sub-area 1 at -437, 100, ledge 7:1 broken with cmd 0x18): 240 fps before, 4 pushes / 1 pop and the camera stuck looking down at the area (as in the report); after, 1 push / 1 pop and the camera back behind the hunter 1.5 s later; 30 fps, 1 / 1 before and after. MHGU_NO_STAGEVIEW=1: the original. Not tested: the other users of 0x5d6df0 (common script cameras: village NPC cameras, the other ledges), a real monster ramming the ledge, Hub / multiplayer. Ruled out on the way (all step-based): monster cut-ins (vfunc +0x1c0 / +0x1c4 0x26f87c, sequencer 0x26f3a4 with +0xb621 / +0xb622, slot 1 type 5), the motion camera slots (+0x230 / +0x2f0, play 0x21d4a0, stop 0x21d728), the hunter-driven modes +0xa98 / +0xacc / +0x470. Debug aid: MHGU_CAMTRACE=1 (runtime/hle/camtrace.c) logs every camera play / stop, stage view push / pop, mode change and ledge state with its caller; for tests MHGU_START_AREA=<n> (now in quickhunt.c: the hunt's random start area, town +0xc9 at 0x8bdfd0), MHGU_CAMTRACE_HUNTER_AT=<x>:<z>:<s>, MHGU_CAMTRACE_LEDGE=<area>:<id>:<cmd>:<s>, MHGU_CAMTRACE_SCAN=<s> (sub-areas on a grid), MHGU_CAMTRACE_MONTAGE=<s> (a monster cut-in).

Oversized decorations crash the equipment view (2026-11-10): fixed, not tested in game. Reported from emulators: a hunter whose armor is modded for more slots slots a decoration bigger than the unmodded piece allows (a 3-slot decoration in a 2-slot piece); other hunters crash when they view that hunter's equipment in the UI (confirmed by the user on emulators; the console runs the same code). Cause, in the game's code: 0x2db66c gives a piece's free slots, its slot count (from your own unmodded data) minus each decoration's size (`subne r8, r1, r0` at 0x2db770), returned as a u8, so 2 - 3 = 255. The slot icons (0x750570) keep the piece's three slot widgets in an array on the stack (sp+0x10) and draw `free` empty slots after the decorations (loop 0x750680): 255 reads past the array, each word handed to the UI calls (0x76e6a8 / 0x76e6fc) as a widget. Nothing checks another hunter's decorations on arrival. Fix (tools/gen.py PATCHES): the free count is clamped at 0 at 0x2db778 (`ldrh r1, [r4, #0xa]`, which every subtraction reaches), so all of 0x2db66c's callers (0x750570, 0x780a60's slot widget, 0x5c1be0...) see 0. Such a piece then shows its decorations' icons without an empty slot; skills are unaffected (0x2ddd48 reads all three decoration ids without the slot count). Also covers your own save after a slot mod is removed. To test: two instances, one save with a 3-slot decoration in a 2-slot piece (decoration ids at the piece's entry +6/+8/+0xa), view that hunter's equipment from the other.

Unknown weapon types show a red X (2026-11-26, runtime/hle/equipcheck.c): a hunter with a mod's new weapon type (Magnet Spike, class 5) played as a Great Sword user on games without the mod, and their weapon icon was empty in Search Hubs and a Great Sword in the Hub's player list, so a hub host couldn't tell. Weapon icons come from 0x760918 (kind 4 = weapon type, value = class -> rect in eng\GUI\99_texture\HD_cmn_icon_GSM_NOMIP, x0 y0 x1 y1 floats); a class without a hunter in this game now gets that sheet's X, tinted red (0x74700c, after 0x76e6a8 puts the icon on). Join Hub list and hub details read the class raw from the advertise data (+0x64; +0x68 HR, +0x70 host name); the Hub's player list (cUIOPlayerInfoPanel, 0x80dfb8) reads the hunter's record, which equipcheck_swap rewrites to the Great Sword (on the host the game refills it from the network a moment later, on a joiner seeing a modded host never), so equipcheck remembers the real class for those records (gen.py PATCHES). The mod's own players keep its icon. Tested with two instances (Magnet Spike v0.1.0-beta.5 save in run3\magnet, backup run3\magnet_save_equipped): modded hunter joining a vanilla host, and hosting while a vanilla hunter searches and joins. Not changed: other kind-4 icon places that read the record (e.g. 0x834274, 0x8a4da8) still show the Great Sword.

KO (stun) and the frame rate (2026-10-29): not found yet. Reported: KO from head hits with blunt weapons much harder at
high frame rates (a 240 fps player: Alatreon hammer solo, horns broken early, 0-1 KOs). Suspected status decay counted
per update: it isn't. Status data (dt_tune, rEnemyDtTune; monster +0x75ec -> the resource, entry pointers at +0x98:
poison, sleep, paralysis, stun, exhaust, mount, blast, ...): per status s16 initial threshold, decay interval (60 fps
frames), decay amount, duration, increase per KO, max (poison two more). The status block *(monster + 0x1428): stun
buildup +0x5d76, threshold +0x5d78, decay timer f32 +0x5d7c, KO count +0x5d80, stunned bit 0x10 of +0x5e08, time left
f32 +0x5e0c. A head hit adds KO x part multiplier / 100 (at least 1) to +0x4d2 (0x29db54); the monster's update applies
it (0x29a34c -> 0x2a2e18: buildup += it, decay timer reloaded; at the threshold the KO starts, 0x2a2f0c, unless one of
the u8 counters +0x3a2..+0x3a4 (set to 2 by 0x2c0410 / 0x2c0438 / 0x2c044c, -1 per update at 0x2c957c) or vtable
+0x39c (overridden by 3 monsters: 0x110d8f4, 0x11c266c, 0x11e3298) holds it back at threshold - 1); after a KO the
threshold rises (0x2a2f80). Decay (0x2a398c, all statuses) and the KO's duration (0x2c9254) count down by the
monster's step (+0x1c, via 0x272128 / 0x73aa84). Measured (Arena Volvidon, buildup poked to 90): 5 every 10 s at 30 and
at 120 fps; a KO (pending KO poked) lasts 10.0 s at 30 and 60 fps. Next: MHGU_KOTRACE=1 (runtime/hle/kotrace.c) logs
every hit's KO, the buildup / threshold, KOs held back at the threshold, KO start / end and decay, for a player's
30 vs 60 fps hammer session. Debug aid added: the control file's "interpread <lo>:<hi> <file of entries>" (interp.c:
logs the instructions of the listed functions and their callees that read a guest range).

KO in multiplayer (2026-11-07/08): the monster's owner decides, no frame-rate cause found. Theory tested: KOs harder only
online. How hits work: every game computes hits for every hunter's melee attacks against its own copy of the monster
(hit dispatch 0x370968 sends a player's hit to 0x376ad0 whether the attacker is local or not; attack types 8 / 9 / 0x45,
likely shots, only on the owner: 0x36b4e0 / 0x3709a0 test +0x7420). Only the owner applies a KO (0x29a34c -> 0x2a2e18):
its buildup (+0x5d76, with the other statuses +0x5c94..+0x5daa) goes out in netEmAction (send 0x2cbb74, at each new
monster action) and overwrites the others' copies (receive 0x2cca0c). So a client's head blow counts only if the
host's copy of the client (built from its network updates) also lands it on the head. Measured (two instances, two
copies of a hammer save, Tackling the Tetsucabra, MHGU_DUMMY_SLOT=1 + MHGU_DUMMY_FACE=1 on both, the client pinned):
the host registered every client head blow at 60/60 (26 of 26), 30/30 (24 of 26) and host 240 / client 60 (27 of 27);
host 240 / client 30 once 2 of 26, but this PC can't run both games at those rates (median real rate during hits ~10
fps on the host), so that is overload, not a frame-rate result. Single player at 30 and 240 fps: same KO per blow.
Network sends are paced by game time, not frames (MHGU_NETRATE, real 30 / 60 / ~130 fps): ~12 UDP datagrams/s,
~1.2 KB/s per game; netPlPositionQuest (send 0x400438, from 0x49ca48) ~7.5/s, netPlAction (0x3ffbf8) on new actions,
netEmAction (0x3eb868) on monster actions. The remote hunter: a position update (apply 0x3ffff4: target +0x1480, facing
+0x14a0) starts a 20-frame glide (0x480548: counter +0x147c, velocity +0x1490; each update 0x4806e0 moves it by
velocity x step and counts down by the step, so it takes the same time at any frame rate; 800+ units off, or every 40th
update, it snaps); an action (netPlAction apply 0x3ff308) snaps the copy to where and how the attacker started it, then
plays the move from its first frame. So the host checks a client's swing about one network delay after it was made,
against a monster the client saw about one delay late: misses grow with the round trip and with how fast the head
moves (the frozen dummy hides this). Internet hubs added the server's legs to that delay until direct UDP (above).
Debug aids: MHGU_DUMMY_SLOT=<0..3> (the dummy in front of that player on every game), MHGU_DUMMY_FACE=1 (it faces the
hunter: heading status +0x54, 65536 = a full turn, rebuilt into the rotation each update), control file "dummy <cm>
<degrees>" (distance and heading; pins our hunter, held for, in place with its HP topped up) and "fps <n>" (frame rate
target from now on); KO trace lines say "own 1" on the game that runs the monster; MHGU_NETRATE=1 (runtime/hle/netrate.c:
real fps, UDP datagrams / bytes and RPC sends per send site every 5 s; RPC send 0xbfc3d8, the return address names the
message type). Caveat: the dummy (motion speed 0) also stops the KO's countdown, so a KO on it lasts minutes. Two-instance
route (both from the airship save, Hub Low 1 star quest 7): session da3c4186 scratchpad mp_go.ps1, mp_attack.ps1,
rate_phase.ps1.

Lag compensation (2026-11-08, branch feat/lag-compensation, prototype, tested with two instances on one PC): a hunter's melee hits count as that hunter saw them. runtime/net/hitsync.c, ini [Multiplayer] LagCompensation (default On), env MHGU_LAGCOMP; the file's header has the design. Only the owner applies a hit, for HP and parts as well as KO: 0x370968 -> 0x376ad0 (every game, one attack against one target) only adds to per-update fields of the status block, and 0x297ddc (consumes them into HP +0x370, parts, KO via 0x29a34c) returns at once when +0x7420 is 0; netEmAction overwrites the others' HP (0x2cc7dc). The fields: +0x484..+0x4ff, +0x3a0, +0x444, monster +0x142c.. (list in hitsync.c). Order: the collision update's start (0x36b15c -> 0x37260c) clears them if bit 30 of monster +0x1408 is set, hits add to them, the monster's update (0x2adb3c -> 0x2a5900 -> 0x2a59d0 -> 0x297ddc) consumes them and sets that bit. So a report added at 0x297ddc's entry is consumed once and cleared, without setting anything else (measured below). The design: the hunter's game snapshots the fields around 0x370968 and sends the change (F_AUX, reliable link, magic 0xE7); the owner restores the fields after its copy of a reporting hunter hits (sparks still show) and adds received reports at 0x297ddc's entry. Aggro doesn't go through the fields: 0x29dd40 is recorded and called on the owner (+0x254 + 4 x slot: 50 + damage x 20 before multipliers, measured 730 for damage 34). The per-swing list (+0x448, one hit per attack number) is left alone. Direct weapon hits on large monsters only (attack +0x6d = 1, +0x10 = 0; bow and bowgun shells were added later, see the next paragraph): kinsects, phials, thrown items and Palicoes (+0x6d = 4) stay as they are. Mixed versions without touching PROTO_VERSION: each game with it on sends a Hello every second, an owner ignores a copy and applies its reports only while it hears that hunter's Hello (3.5 s) and has it on itself; emsync.c's and hpscale.c's handlers check their magic and ignore the rest, and the host relays every F_AUX frame. Off in crossplay. Reports are range-checked (MAX_ADD); a hostile client can still report fake hits within range. Checked: it builds; one game with an earlier build (only the tracer, MHGU_HITSYNC_DIFF=1), quest 404, MHGU_DUMMY=1, Great Sword: 14 hits (7 hunter, 7 Palico), every byte each one changed logged, all in the list above except the aggro score +0x254 / +0x268 and +0x2c9 (a byte the aggro code sets), plus monster +0x1432 on Palico hits only. No status or KO weapon in that run, so those fields come from the code. Two instances (host owns the monster, Hub 3 star Flames of Glavenus Passion, two copies of testsave/save_0, Great Sword, MHGU_DUMMY=1 + MHGU_DUMMY_SLOT=1 + MHGU_DUMMY_FACE=1, 1 damage per hit, the client swinging): on / on, 10 reports sent, 10 applied, 10 of the owner's copy's hits ignored; then a counted stretch: host HP -27 = 16 hits it applied itself (Palicoes) + 11 reports, its 11 copy hits adding nothing, so no double hits and no repeated damage. Owner on / client off: no reports, nothing filtered, HP -12 for 12 hits. Owner off / client on: 10 reports sent, none applied, HP -13 for 13 hits. With the released 0.15.5 (dist zip, no hitsync, MHGU_DATA_DIR at build/data): 0.15.5 owner, this branch's client: 10 reports sent and ignored, HP -19 for 19 hits; this branch's owner, 0.15.5 client: nothing filtered, HP -19 for 20 hits counted a moment apart (a Palico hit between the two readings is the likely reason). Both stayed connected. Free monster (MHGU_SUMMON=300, no dummy, real damage, hunters pinned, 70 scripted swings): 100 ms added each way: the client saw 7 hits (damage 302), the owner's copy of it 9 (422); no added lag: 6 (319) against 8 (402). Too few hits to say how often swings are lost, and these are totals, not matched hit by hit; both runs had the copy landing more than the hunter saw, the case where this feature lowers damage against the original. A real session with MHGU_LOG_HITSYNC=1 ("slot N so far: reports sent ..., its copy hit ...") would give the figure. Who owns a large monster: the quest's poster, not the hub's host. Measured with the second player posting and departing the quest: on the hub host's game +0x7420 was 0 and +0x7424 slot 1, on the poster's 1 and slot 1. The owner is set at start-up (0x2b167c) and claimed once (0x2b16e0, the only sender of an owner change found); nothing moves it by zone. With the hub host then swinging and each game holding the monster in front of its own hunter (MHGU_DUMMY without MHGU_DUMMY_SLOT, so its copy missed every time on the owner): 9 reports sent, 9 applied, 0 copy hits, owner's HP -9, where the original game would have done nothing. Hub host in camp, client alone in zone 1 with the held dummy (host also the owner): 10 reports sent and applied, HP exact. netEmMasterSelect / Inquire have only vtable senders: when they run is not known (a disconnect is a guess). Not tested: a KO or status weapon (those fields are from the code), the aggro replay's effect on targets (the call runs, the scores were not read), 3-4 players, two PCs, an owner handover mid-hit. Open: species overrides of the on-hit vtable slots +0x2f8 / +0x98 run for the copy's hit, not for a report; a hit arriving during an owner handover can be lost. Scripts: testsave/lagcomp_test (outside the repo): full.sh <tag> <host on> <client on> runs the whole route and prints the counts; full_old.sh with OH=1 / OJ=1 runs 0.15.5 as that side; full_free.sh is the free monster run. A save for the joiner must be high enough rank for the hub (testsave/urgent_joiner isn't). MHGU_SUMMON now waits for a quest (it fired in the hub, zone 255).

Lag compensation for bows and bowguns (2026-11-09, two instances on one PC, 30 fps, 640x360): the same design as melee, because shells go through the same 0x370968 on every game. An earlier note here said they are hit-checked on the owner only; the trace shows otherwise: 6 shots, 13 arrow hits on the shooter's game (+0x7420 0) and 13 on the owner's copy (+0x7420 1), each with attack +0x10 = 2, +0x6e = 0, +0x70 = the player, +0xc = the shell, and the same fields changed as a melee hit (status block +0x444, +0x484.., +0x4e4, +0x4f0, the per-swing list; +0x2cc changes too and is not reported, like a melee hit's). Reported per hit, so a Rapid shot's arrows or a Pierce shot's hits are counted one by one. Which shells: by vtable (SHOT_VT in hitsync.c), uShellPlw10_000 / _001 (bow) and uShellPlw04_000 / _100 / _101 (w04 for both bowguns); every other player shell stays as it was. A copy's arrows still fly and spark on the owner, with no damage. Mixed versions: shots are their own message kind (M_SHOT, which a melee-only build drops) and the Hello gets a fifth byte, caps bit 0 = this hunter reports shots (older builds send and read only four bytes); the owner ignores a copy's shots only from a hunter with that flag. Checked (host owns the monster, MHGU_DUMMY=300 + MHGU_DUMMY_SLOT=1 + MHGU_DUMMY_FACE=1, control "dummy 800 180" on both, the client shooting, 1 damage per hit): on / on, 8 shots: 24 reports sent, 24 applied, the owner's copy landed 16 hits, all ignored; owner HP -33 between the first and the last report = 23 reports + 10 Palico hits. Client off: no reports, nothing filtered. Owner off / client on: 19 sent, none applied. Melee-only owner (the build before this change) / this client: 21 sent, none applied, nothing filtered. This owner / melee-only client: no shot reports, nothing filtered. Not tested: a bowgun (the vtables come from the class list and the bow's was confirmed live; the only save had a bow), uShellPlw10_001, Pierce and other shot types, bow / bowgun Hunter Arts, real damage on a free monster or with added lag, 3-4 players, two PCs. Explosions that bowgun ammo may spawn through other shell classes (uShellPlEffect*) stay as they were. The user's bow save (run3/bowsave, Rapid bow) fires with X held about 1 s, then R; X alone only charges.

Lag compensation in crossplay, with the emulators' Forge plugin (2026-11-10, branch feat/lagcomp-plugin-interop): hitsync.c ported to a Forge plugin for emulator players (lagcomp.nro, "Lag Compensation", kept outside this repo in C:\MHGURecompile\lagcomp-forge with its notes). The plugin can't use F_AUX, so it sends the same messages (magic 0xE7, Hello / Report / Shot, same layout) as UDP broadcasts on port 47318 of the local play network, through the game's own nn::socket; Ryujinx's LDN proxy carries any port. Now the port does the same in crossplay (ldn_crossplay(): a Ryujinx LDN lobby or a room): hitsync sends there with ldn_send (UDP broadcast, port HITSYNC_UDP_PORT) instead of ldn_send_aux, and vsock_deliver hands datagrams to that port to hitsync_aux_received; outside crossplay it stays F_AUX, so older builds keep working with this one. LagCompensation is no longer off in crossplay. A Hello or report carrying our own slot is dropped (a broadcast can come back). forge.c doesn't start a plugin named "Lag Compensation" (logged): the port has it built in, and with both on every hit would be reported twice. Checked: recomp-only hub, two instances, testsave/lagcomp_test/full.sh: 10 reports sent, 10 applied, 10 copy hits ignored, as before. Crossplay, one PC, this build with RyuServe = On as the LDN server and a Ryujinx 1.2.82 copy (C:\Ryujinx\lc1, Forge 1.5.1 + the plugin's test build that holds the monster like MHGU_DUMMY_SLOT=1), Great Sword, 1 HP per hit: the port's log "slot N reports its hits (crossplay, UDP)" and the plugin's Hello both ways. Port host owns the monster, Ryujinx swings: 6 reports sent by the plugin, 6 applied by the port, 6 copy hits ignored, HP -10 for 10 damage calls. Ryujinx posts the quest and owns it, the port's hunter swings: 9 sent by the port over UDP, 9 applied by the plugin, 9 copy hits ignored, each report consumed as one hunter damage call (3 more kind-1 calls of 10-13 damage on another part came with no swing, on both games: not weapon hits, left as they were). The plugin with the port's built-in one on the same machine: "plugin lagcomp.nro (Lag Compensation) not started". Not tested: suyu-style rooms, 3-4 players, two PCs.

Lag compensation: hits from another quest in the same hub (2026-11-19). Reported against 0.17.7 as monsters "spamming one attack" in single player, and gone with LagCompensation off. The messages go to everyone in the hub (F_AUX, relayed by the host), not only to those in the quest, and a hunter keeps its hub slot in any quest. A report was matched only by monster network id, which is 0 for the first large monster of any quest, and by slot. So an owner alone in its own quest applied the reports of a hunter in another quest (one who doesn't run that quest's monster) to its own monster: damage, part damage on that monster's part numbers, KO and statuses, and the flinch with the other map's hit direction and position. Aggro for that slot stayed 0 (the game seems to drop aggro for a hunter not in the quest). Measured with three instances in one hub (testsave/lagcomp_test/three.sh, leak3.sh): host and joiner share the host's quest with the dummy held for the joiner, who swings; join2 posts its own quest and departs alone. Before: the joiner sent 70 reports, the host applied 70, and join2 applied 37 to its own monster, its HP falling. In a quest, sPlayer's slots (+0x1c) hold only that quest's hunters (join2: only slot 2; host and joiner: 0 and 1), so the owner now applies a report only from a slot that has a hunter in its quest (in_quest in hitsync.c), and drops the others (logged with MHGU_LOG_HITSYNC=1). Each game's own Hellos needed no change: an owner ignores only its copies of hunters in its quest, and a hunter's slot is unique in the hub. The emulators' Forge plugin (lagcomp-forge, outside this repo) has the same receive code and needs the same check. An A/B with the monster action trace (Hub 3 star Glavenus, free monster, HP topped up, 100 ms added each way, the joiner swinging, 20 min per arm, about 450 actions each) found no attack repeating with the setting on or off in a shared quest.

Lag compensation: whose reports to use (2026-11-30). Reports are the hunter's own game's word, so with them a +attack cheat code counts on the owner (it didn't in the original game, where the owner works out damage from its copy and its own data), and so does a mod's weapon the owner doesn't have. The owner now stops using one hunter's reports for the rest of the quest, and counts that hunter's copy's hits as the original game does, when (hitsync.c trust_*; the log says which, always): the hunter's weapon class has no hunter here (equipcheck_class now remembers the class it stood a Great Sword in for at quest load, as equipcheck_swap did in the Hub), or its weapon isn't in this game's data (0x33c208 lookup; id 0 = the game swapped it for an empty one), or its style has no player/quest/w<class>_m<style>.arc here; or two weapon actions within a minute that this game has nothing for; or after 20 reports paired with the copy's hit on the same monster within 1.5 s, the reports add up to more than 1.3 times the copy's (unpaired hits, lag, don't count either way; since 2026-12-23 only pairs on the same part count, and 3/4 of them must each be over 1.3: issue 591, the next entry). Actions: netPlAction's apply (0x3ff308, outer hook) sets the copy's action through "do"; group 0x10 runs the weapon's switch on +0x250a (0x4b8178: below 800 vtable +0x324, else +0x7cc), whose default case ends the action (0x482f7c -> vtable +0x2f4). An action counts only if it is past the switch's last case or on a default case, this game's own hunter hasn't run it, and the copy then left it at once with no new action arriving: nothing is a fixed list, so a mod here that adds cases, runs the action some other way (the copy keeps it going 300 ms+) or hooks the switch (not judged then; a mod's class switch in its subsdk isn't read either) makes it known. The original switches (14 classes): from 0 to 18 default cases each, e.g. the Long Sword 0-153 with 35, 36 empty, the Charge Blade 0-169 with 12 empty. Tested with two instances (scratch-trust: full.sh / moves.sh, from testsave/lagcomp_test; MHGU_LOG_TRUST=1 logs each copy action's verdict and the switches read, MHGU_HITSYNC_FAKE_X=<n> makes a game's reports n times the damage): plain hunt, 10 reports paired 10 against 10, every action known, nothing cut; joiner forced into 0010:300 twice (plact): cut on the second, its later reports not applied, the copy's hits counted; FAKE_X=2: cut at 20 pairs (40 against 20); Magnet Spike beta75 joiner, unmodded host: cut on class 5, 0 of 8 reports applied; Magnet Spike on both games: 8 of 8 applied, 8 against 8. Real mods (scratch-trust/modmoves.sh: the joiner plays MOVES; testsave/save_0's hunter is a Long Sword): Wilds Long Sword v0.353 (Forge plugin + w07.arc) sends weapon actions 240 and 241 (the switch ends at 153): an unmodded host ended both and cut it off; with Wilds on the host too, its Long Sword vtable entry points into the plugin (not judged), 10 of 10 reports applied. Frontier Style's Extreme Long Sword (mhgu-sdk.nro + long_sword_extreme.nro; on through its save mhgu-sdk-<slot>.json, `"weapons"` = a style id per weapon class, 12 at index 7) sends 0010:32800, 32846, 32853, 32854: an unmodded host ended them and cut it off (the copy stands still there); with Frontier on the host too, the switch is still the original one (no case) but the copy kept each running, so nothing counted and 3 of 3 reports applied. Not tested: a style the host lacks (the lookup's found path ran on every action), OKTONFAS (class 6 turned into a Tonfa), 3-4 players, real lag (the pairing window and the 1.3 margin need a real session's MHGU_LOG_HITSYNC=1 pairs). The emulators' Forge plugin (lagcomp-forge, outside this repo) got the same checks 2026-12-01, tested in two recomp instances with the built-in off and a renamed test build (all of the above, Magnet Spike via the Great Sword stand-in); it also now hooks late, because the Wilds Long Sword plugin turns itself off when main+0x170968 is already hooked at its start, and accepts a function another plugin hooked first (Frontier's SDK hooks 0x3ff308). Details in its NOTES.md.

Lag compensation "only works on one monster of a multi-monster quest" (issue 591, 2026-12-23): not the monster but the damage check in the entry above. Network ids are 10 x wave + place (0x5a1a58; 0 and 1 for a pair, 10 / 11 / 30 / 40 seen in quest 10433), the same on every game, and the poster runs them all. Two instances: quest 10316 (Rathalos and Rathian at once) and 10433 (five monsters, 30 and 40 spawning after 10 and 11 died): every report on every id was applied, also with an earlier monster dead. The damage check: with lag the monster stands and turns differently on the two games, so one swing hits different parts, and a hunter who aims at weak spots reports more than its copy does without any cheat. After 20 pairs over 1.3 the owner stopped using that hunter's reports for the rest of the quest, so the next monsters had none. In a 20-minute log of blind swings with 100 ms of lag, 89% of the pairs differed, and resampled about 6% of hunts crossed 1.3 with no aiming at all. Now only pairs on the same part count (the largest of the report's 8 part damages; the message is unchanged), and 3/4 of the pairs must each be over 1.3 as well as the sum. Tested in 10316 with the host's monster turned away from the joiner (stands in for lag: 104 at the head against 31-48 elsewhere), 0 then 1: old check, 20 of 31 reports on monster 0 applied, then 0 of 6 on monster 1; new check, 25 of 25 and 6 of 6. MHGU_HITSYNC_FAKE_X=2 (a damage cheat) is still cut at 20 pairs. Not tested: a real session with lag and aiming, bows and bowguns. The emulators' Forge plugin (lagcomp-forge, outside this repo) got the same fix the same day. Debug aids: MHGU_DUMMY_ID=<id> and the control file's "dummyid <id>" (which large monster the dummy is), MHGU_DUMMY_REAL=1 (hits do their real damage). Rig: C:\MHGURecompile\scratch-i591 (repro.sh).

Autokick (2026-12-09, [Multiplayer] AutokickCheaters, default Off, Network tab; hitsync.c decides, ldn.c kicks). A hub host with it on sends away a hunter caught with a gameplay mod it lacks, judged by the trust checks above (they now also run with lag compensation off while autokicking), but only on the sure signs: an unknown weapon class (TRUST_CLASS, split off TRUST_WEAPON), an unknown style, or two weapon actions with no case here. Never the damage check (real lag can trip it) nor an unknown weapon piece. It works whoever posted the quest. In the Hub the copies get no netPlAction, so there the class and style of sPlayer's slots are polled twice a second. The game's own Kick Players (Start Menu, Hub Settings, "Kick other players from your Hub. (Only Hosts can do this.)") only shows in the Hub; through Pia (0x1551ed0, the only caller) it ends in nn::ldn::Reject, which is the end the autokick uses too (reject_ip), so it works in a quest. Order: an F_AUX notice (magic 0xEB, kind 2) to that station, the link cut 1.5 s later (F_DESTROY, reason Rejected: the game shows 2618-6 "Connection lost"), then 5 minutes of refusals at the hello. The ban matches the account id, which the link Hello now carries after its old 52 bytes (older hosts read only those, and older joiners' 52 are still taken), or the MAC (random per ldn Initialize). A ban refusal is F_REFUSE + "KICK" + the seconds left, so 0.21.8+ joiners show why. Which station has the player slot: each station sends F_AUX 0xEB kind 1 with its slot every 2 s, and older builds' lag compensation Hello also counts. The host doesn't relay 0xEB. A slot nobody claims goes to the one station that claims none. Two claims, or several unknown stations: no kick (logged). After a kick the slot is left alone for 60 s, because the game keeps the gone hunter's copy there for 10-20 s. Crossplay hubs have no F_AUX: the kick works by elimination only (no notice), and a banned MAC is sent away again. Tested with two instances (scratch-trust: AUTOKICK=1, two.sh JBUILD/HBUILD pick a build per side): a Wilds Long Sword joiner got cut mid-quest on actions 240/241, with the notice received, reason 5 and the host still running; a Magnet Spike joiner was cut in the Hub 4 s after joining, and its rejoin was refused ("can join again in 191 s", the game showed "Unable to enter Hub."); a plain joiner went through the Hub, a quest and 16 swings without a kick; an old-build (master 2737d52) Wilds joiner joined the new host and was cut mid-quest (no notice there); a new joiner joined an old host and played normally. Not tested: crossplay, 3-4 players, the poster being kicked mid-quest (the host loses the monsters' owner), a relayed internet join, whether the overlay notice is easy to read (the rig's SDR screenshots are taken before the overlay).

Autokick: honest hunters sent away after a hunt (2026-12-29, a player's report without a log: "very rarely", back in the Hub, reason unknown). The Hub's look at a copy's weapon class and style acted on a single reading. Back from a quest the game makes the Hub's copies from the records it kept (sPlayer +0x1b5c + slot * 0x560; at 0x474ae0, for every slot with a player in the Hub and a record marked valid), and data from the hunters' own games can replace a record and make the copy again a moment later. Measured with class 5 written into the host's kept record: a copy with class 5, 1 ms later another with the right class 7, and the first one was enough for a kick. How a wrong value gets into a kept record on its own wasn't found: normally a player leaving clears it (0x4776d4), and a returning joiner's data also arrives while the host is still at the rewards. A two-game return without the poke read right throughout (sampled about every 50 us), and no weapon's original code was found to start an action its switch has no case for (constants only, not table-driven ones). Now the same unknown class or style on the same copy must hold for 10 s in the Hub (TOWN_NS; a gap of 2 s, i.e. a loading screen, starts anew), and in a quest nobody is sent away unless the hunt is on (sQuest +0x50 = 2: not in the countdown after it, at the rewards or while loading). A pending action from the last quest is also dropped before it can count in the next. The lag compensation's own distrust is unchanged. Tested with two instances (scratch-akfix: t.py, ret.py): class 5 in the host's Hub record for 5 s, then put right: the build before kicked at once, this one doesn't; for good: sent away after 10.4 s, with its notice; two unknown actions (0010:300) in the hunt: still kicked on the second; the same two after "Quest Complete": not kicked.

Autokick: two mods that send nothing unknown (2026-12-30, hitsync.c autokick_action / pl_pos; on top of the entries above, only with AutokickCheaters on, only a kick: the hunter's hit reports stay in use). (1) Walking while drinking ("Rise" potion mod, rise_mobile_medicine.nro): no new action. It keeps the game's own 0001:085 (taking the item out, 0.6 s with the mod, 1.4 s without) and 0001:087 (drinking), moves and turns the hunter during them and lets it roll out (087 -> 0001:006), so the host gets ordinary position messages (netPlPositionQuest, apply 0x3ffff4: +0x10 position, +0x20 heading) for a copy that is drinking. In the original a drink has no command table and takes no input: over all stick directions and a mashed roll the hunter moved 0 and turned 0.0 degrees. A monster's body put onto a drinking hunter does move it (up to 63 units measured) but turns it 0.0 degrees, and another hunter running into it does nothing. Checked further on the user's doubt (2026-12-30, the honest joiner drinking over and over with the stick held and turning, MHGU_LDN_LAG 150-200 and MHGU_LDN_LOSS 10-15): some 200 drinks, a monster attacking and pushing (up to 161 units), Speed Eating (skill 0xe3: the drink takes 2.1 s, not 3.5): 0.0 degrees in all of them, on the joiner's own game too; a hit ends the drink with an action of its own (group 0040), which reached the host before any position after it. The first rule (turned 25 degrees and moved 30 from the start, for 0.4 s) stood on the turn alone, since pushes move further than that; now the hunter must walk: a drink counts at three steps (4-60 units from one position message to the next; the mod's are 14-22) the way the hunter faces, within 45 degrees, while it faces 25 degrees or more away from where the drink began, during 0001:087 (here too), up to 1.4 s after its start. Honest drinks had none, the mod's mostly 3-7 in that time. The limit is below the fastest honest drink (the user's point): a Guild hunter in SP State (player +0x2844 bit 0x4000, latched per action at +0x2b20) has both halves cut short at a set frame, 2.58 s with the second half as 0001:312 instead of 087; that stacks with Speed Eating: 1.53 s. Two such drinks in a quest are a kick. Not Prowlers. MHGU_LOG_TRUST=1 logs each position of a drink ("[drink]"). Someone who only ever walks straight ahead while drinking isn't caught. (2) Changing the style in a hunt (Flex Style, style_swap_mid_hunt.nro): it writes the style byte of the hunter's own record (+0x13c4 -> +0x4d9) in its own game and loads that style's archives; nothing is sent, the host keeps the old style and gets the new one's moves. w<class>_m<style>.arc / com_m<style>.arc hold one file per command, named after the action it starts (plcmd_com_0x0001_166a), so the host knows which styles can start an action. Eight actions no code starts and every weapon's archives give to one style only are used: Aerial 166 169 (the hop), Adept 171-173 (its evade), Valor 276-278 (the sheathe stance); three of a style that isn't the hunter's in a quest are a kick. Alchemy has such actions too, but the code (0x4ce51c and others) starts some by itself; it is told by the barrel instead: taking it out is 0001:270 (then 272, the shake), in no style's archives, started only by using item 246, the Alchemy Barrel (the item switch at 0x4f8190). Guild and Striker have nothing of their own: a change to those two doesn't show. Checked in the game: a real Adept dodge through a monster's attack is 0001:171, then its run 0001:174; Hunter Arts are groups of their own, Absolute Evasion 4000:001, Absolute Readiness 4000:002 (arts 1 and 2; art ids at record +0x240, entry id x 4 of hunterArtsData_eng). A hunter whose class doesn't read its style from the record (vtable +0x168 other than 0x468818) isn't judged. The host has the mod too (user decision: then it's friends on the same mods): not counted when a plugin here hooks 0x4fafc4 (what the potion mod hooks), when the style menu's row map has a seventh row (u32 at 0x182c5b8 no longer 0x000e0013: Flex Style patches it as it loads, whether Flex is chosen or not), or when this game's own hunter has done it, whatever other mods the player runs; and not kicked when every mod and cheat code in that player's mod list (link version 5) is on here too (ldn.c only_our_mods).

Autokick in the Create Hub window (2026-12-10, runtime/hle/hubak.c). AutokickCheaters is also the last row of the game's own Create Hub window, page 1, under Passcode (and of the Hub's Hub Settings, the same window): "Autokick Cheaters  On / Off", A turns it on or off and saves mhgurecomp.ini at once, so the settings menu shows the same value (config_store.c now locks its saved copy and one save at a time, since this saves from the game's thread). Nothing about the hub changes. The window's layout (eng\GUI\04_lobby\common\mtgP_set.gui in village/common_<lang>.arc, the same in all 7 languages) gets two more instances as rGUI's fixup (0xd7f988) is about to read it: copies of Passcode's label and a value, 36 units lower, each with params and a root sequence entry of its own (without one an instance is never placed nor drawn); the header's section offsets are moved, everything inside the sections being indices or section-relative. A layout without the expected instances (a mod's) is left alone, with a log line. While the row shows, the window is a row taller (Anm_window SclY + 1.8), the Create Hub button a row lower, and the window's own hidden tenth line (Pol_line09) is the line under Passcode; page 2 and the search windows, which share those instances, get them back. The cursor (a grid cursor, 10 cells: the rows and the button) has 11 during each of its updates (0x7530b8 from 0x7e2e74), so Up / Down, the wrap and the mouse go through the row the game's way; the mouse geometry for that call is now built in with 11 rows (menuptr.c). On the row the game's cell is Passcode's, with the highlight (0x77033c) and help line (0x85e5bc, CommonMsg 14 "%s") ours, and A is taken out of the pad's menu words in sFestaPad::update (0x5ddf1c) until let go, because the menu's controller reads it before the window's update. Tested (scratch-akmenu: run.sh / tohub.sh, testsave/save_0, also with the user's mods): keys, wrap, page 1 / 2 back and forth, toggling (ini written, the value shown), On at start, mouse hover and click, Hub Settings in a hosted hub, Create Hub after it. Not tested: the touch screen mode (+0x59 0: the row is shown but the game's touch buttons don't know it), the online search window (state 5), Korean and Chinese texts in game (Chinese falls back to English unless the game itself is in Chinese).

Kick Player in a hunt (2026-12-30, runtime/hle/questkick.c, ldn.c ldn_kick). The game can only kick in the Hub (Hub Settings, Kick Players). The host of the hub now has a row "Kick Player" in the hunt's own Start Menu, page 2 under Options (that page had one row free; Abandon Quest stays the last), whoever posted the quest. It opens a list of the other hunters in this quest, each with their weapon's icon in their colour of the hunter list (<COL ...><ICON GreatSword></COL>, tags the game's texts have; colour from the hunter's vtable +0x1a0 and the table at *0x1a3f1c4; no icon for a Prowler or a mod's weapon type: the name is coloured), then the game's Yes / No window, No first. Yes ends as an autokick does: a notice, the link cut 1.5 s later, 5 minutes of refusals. The notice is a kind of its own (0xEB kind 3) and the refusal has a fourth word (1: by hand), so the player reads "kicked", not "autokicked for cheating"; a build that doesn't know them shows no notice, and "autokicked" at the refusal. The row is only there while this game hosts the hub and somebody else is in the quest with it (sNetwork +0xa90 = 3); it comes and goes with the menu open, the cursor staying on its item. The header of questkick.c has the menu's layout: 13 rows made room for a 14th in the constructor, the game's two last rows moved one down after each fill and their numbers put back while they run.

Kick Player, who is who (ldn_kick_target): the station that says it has the slot (AK_MEMBER), as an autokick. If none does (an older build; any player in a crossplay hub), only when it is the one station without a slot AND that hunter the one player in the hub nobody claims: a hunter who has just left stays in the list for some seconds, and somebody else must not go in their place. Otherwise the player is greyed out, with a help line that says why: in a crossplay hub that is always so with two or more others. The station chosen is looked at again at Yes.

Kick Player, tested in game (hidden games on one PC, scratch-kick): three hunters, the poster kicked by the hub's host: gone from the host's quest after 2 s, the list row after ~15 s, the other two killed both monsters and the quest was complete; the kicked game goes on alone in its copy of the quest, as after any lost connection, and joining again was refused ("again in 3 minutes"). No goes back to the list; Abandon Quest and End via Subquest are still themselves; a joiner's menu has no such row. The mouse alone (row, name, Yes) with the Definitive Edition 3.x mod on; a Ryujinx LDN hub: greyed out with two others, kicked with one; Spanish texts; weapon types by poking the host's copies. Not tested: a real Ryujinx player, a relayed internet join, kicking a player who is still loading in (late join), a real Prowler, an older build as the kicked one, Linux and Android at run time.

Save mounts: RenameFile of a file created since the last commit (2026-11-30, services/fs.c journal_rename). A new file's content lives in <path>.mhgu-tmp until the commit, so RenameFile's plain rename() found no file: Frontier Style's mhgu-sdk.nro writes mhgu-sdk-<slot>.tmp, renames it to .json and commits, and logged `rename "savedata:/mhgu-sdk-0.tmp" rc=0x00000202` (its style choice never reached the .json, so it was lost at the next start). Now RenameFile on a save mount moves the source's content (the uncommitted one, else a copy of the file) to the destination's pending content and drops the source, both at the commit; FS_PATH_NOT_FOUND / FS_PATH_EXISTS as nn::fs. Directory renames and other mounts as before. Not yet seen working with the plugin: a save in which its data changed (only an unchanged save ran since).

Part breaks while a monster is down (2026-11-16, runtime/net/partsync.c; fixed 2026-11-17 after a report that it did nothing): the 0.17.6 version never applied anything on a client, for two reasons. 0x297ddc is only reached for a monster the game runs (the monster update branches off before 0x2a5900 -> 0x297ddc on a client), so packs waited there forever; and the vtable check used the heap range, but vtables are in main (0x019f1d44), so slot 0x428 would not have been called anyway. Now the client applies packs from an outer hook on the collision update 0x36b15c (every game, every update; dummy.c's hook sits behind it), finding the monster by id in sEnemy +0x1c. Tested (two instances, testsave/lagcomp_test rig, Glavenus held by MHGU_DUMMY, so one long action like a down; MHGU_LOG_PARTSYNC=1; the host's part 0 break count poked 0 -> 1): host "sent", client "received" then "applied, breaks now 1" within 3 s, and the client's party list showed the break icons at once. Before the fix the same run logged "received" and nothing more. Not tested: a real break by hits during a KO / trap / topple, the broken mesh itself (the head was off camera), a sever, 3-4 players. Original notes: Reported: in multiplayer a part broken while the monster is downed or staggered breaks at once on the host and only once the monster stands up on the clients. The original game does this: a client learns the parts only from netEmAction (dmPack[8] = break count << 12 | flinch HP & 0xfff, spPack[2] the same for the severs of the first two parts whose dtbase entry (monster +0x75ec, +0x68, 10 bytes each) has sever HP at +6), which the game running the monster sends from its set-action function 0x276154 (0x2765f8, through the type switch 0x2cafe8: type 1 = slot 0x42c 0x2cb330, packing at 0x2cb8a8) when an action starts. A break of a standing monster comes with a flinch (a new action); a down is one long action. The client's receive 0x2cc154 hands the packs to vtable slot 0x428 (0x2cb22c: the game's break 0x299d64 / 0x299f98 until each count, 0x29d428, is the received one; it stores the HPs) and then sets the action again (0x276154), so resending netEmAction would restart the knockdown. Fix: an outer hook on 0x297ddc (every game calls it for every large monster each update; hitsync.c's hook sits behind it): after it, the game that runs the monster (+0x7420) compares the 8 break counts (status block +0x3bc, 12-byte records) with the last update's and, when one went up, sends the packs as netEmAction would (F_AUX, magic 0xE8); before it, a game that doesn't run the monster takes a waiting pack with more breaks than it shows and calls slot 0x428 with it (dropped if +0x7424 names another slot as the owner). The next netEmAction then finds the counts there and breaks nothing twice. Older builds drop the message; off in crossplay (F_AUX). MHGU_NO_PARTSYNC=1: the original; MHGU_LOG_PARTSYNC=1 logs sends and applies. To test: two instances, a hunt, break a part while the monster is down (KO, trip, trap, mount topple) and watch the client; also a part break reward, a tail cut while down (the severs travel as in netEmAction, the cut itself is not part of this), the monster dying while down.

Two-button inputs and the frame rate (2026-10-28): fixed. Reported: the Hunting Horn's X+A (and the Lance's R+X+A)
need both buttons almost together at high frame rates. The player's input update (0x47ca28, every weapon; called
from the player update at 0x4a7dec) holds a new attack-button press (the key config's mask from 0x85f93c, | 0x1b0)
to see whether another joins it: bit 0 of the player's input bits +0x1444 and a countdown +0x1448 = 2.0
(0x47d558), less 1.0 each update (0x47ca84 `vmov.f32 s2, #-1.0`, 0x47ca90 `vadd`); at 0 the press counts alone.
Measured (MHGU_LOG_MOVES, quest 101 with the user's HH, X then A d frames later): at 30 fps X+A (0010:006) for
d <= 2, X alone (0010:000) 2 frames after the press otherwise; at 120 fps the same 2 frames (17 ms). The command
tables (rPlBaseCmd: act_st / act_no / act_param, cmd_type, cmd_param0..3; cmd_type 8 = key param0 just pressed)
read logical keys the weapon's key function (0x1360058 and its siblings, one per weapon) sets from +0x1444: held
+0x1414, pressed +0x1424 (0x485e2c / 0x485e78 test, 0x485de4 / 0x485e54 set). Fix (runtime/hle/combowin.c, tools/gen.py
PATCHES): the constant is -step / 2 updates (at most 1). Checked: at 120 fps X+A for d <= 8 and X alone 8 frames
(67 ms) after the press; 30 fps unchanged. A lone attack button is read 67 ms after the press at any frame rate,
as on the Switch (it was 17 ms at 120 fps).

Three-button inputs at high frame rates (2026-11-08): fixed in Lenient. Reported: R+X+A (Lance charge, Wyvern's Fire)
inconsistent, by a player with the Better Inputs plugin; SDL's side was clean. The window in 0x47ca28 ends on the second
attack-button press and resolves saved | new at once (0x47cb44), so the third button had to come in the same update,
7 ms wide at 150 fps. Lenient's longer window made R pressed just before X and A resolve as R+X (flags +0x1444: 0x400
R+X+A, 0x40 X+A, R held at that update is R+X+A too, 0x80 R+X). Better Inputs (no source; hooks the pad update 0x5de064)
ORs held & mask into the pad's new-press word every update for its hold-to-repeat, so a window closed after one
update and R held earlier + X was R+X at once. Fix (runtime/hle/combowin.c, tools/gen.py PATCHES at 0x47ca38 and
0x47cc58, local player, step < 2.0, Lenient only): that code decides on a corrected word: R / ZR new only on a real
press (word & ~last held), a running window sees real presses only, and a press making two of R, X, A with the third
not held waits for it up to 2.0 of the step with the countdown stopped; the word is put back for the rest of the
function. Measured (scripted R/X/A, MHGU_PLSNAP, player flags, not on a physical controller): 8 timings at 150 fps, 5
failed without mods before, 6 with the plugin, none now in either; 240 fps with the plugin none. Plain R+X, R+A, X+A
come up to 33 ms later (X+A pressed together 0 -> 33 ms); a lone press is unchanged (53 ms for a tap); Strict and 30 fps
are as before. The plugin's held X fired ~40 times in 0.6 s at 150 fps, now 7-8 (one per 67 ms window, as at 30 fps).
Follow-up (2026-11-09), reported with the plugin at 60 fps: R held, X+A pressed together gave a guard poke. Measured on
a Lance (every weapon of a save copy changed to one; act 0010:010 from the guard is the poke): when A goes up a moment
before X the plugin goes on repeating X alone, which opens a window, expires as an X tap (flags bit 1) and, R held, is
the poke (the Lance's key function 0x137731c). With the plugin 6 of 6, without 0 of 6. Now a button left over from an
input of two or more doesn't repeat until it goes up: 0 of 6. Not fixed, the original game's: with R held, A a whole
update before X sets X's tap bit with X+A and pokes, with or without the plugin. That save copy's Lance starts no charge
from R+X+A or guard + X+A even without mods (its style not checked), so the charge itself wasn't seen.
R+X and R+A at high frame rates (2026-12-18, issue #557, 0.22.2, 120 fps, no mods, Lenient): the Charge Blade's R+X,
sword to axe, often gave a guard; R+A and axe R+X fine. The guard (and every other R-hold: f_47e774's timer, the weapon
mappers' "R held + X new" = R+X) reads R in the held word, so it starts in the update R goes down; the window doesn't
cover it. Measured (scratch-i557: Guild Charge Blade from testsave/ninja/save_guild, quest 101, R / X tapped 80 ms from
the control file, MHGU_LOG_MOVES, three tries each): 240 fps, R 8, 17, 25 or 33 ms before X gave the guard, then the
guard's morph 0010:011 (R and X in one update gives the Morph Slash 0010:006), X 8 or 17 ms before R a guard with no
morph at all; 30 fps, R one update (33 ms) before X the guard morph, X one or two updates before R the Morph Slash. The
second was the 11-08 fix: its wait for A kept R's press from the window while R was already held. Fix (combowin_pad,
tools/gen.py PATCH at 0x4a7b68, where f_4a79cc has copied cur / prev / trig into the player; Lenient, local player,
step < 2.0): a new R / ZR (and the split WeaponR bit) is held back from all three words for one 30 fps update at most,
X or A pressed meanwhile with it; shown when X and A are both held, a held-back button goes up (a tap: shown for that
update), another button goes down, or the time is up; a running window is stopped meanwhile. The wait for a third
button in combowin_begin now applies only to X+A. Measured the same way: 240 fps, all of R 0-33 ms before X and X 8-33
ms before R gave the Morph Slash (27 of 27); a lone R (held 1 s, or a 20 ms tap) the guard, R held then X 0.5 s later
the guard morph, R+A either order the phial load 0010:036, axe R+X back to sword; 30 fps unchanged (layer off). Rolled
R/X/A at 240 fps, 8 ms apart, every order and together: R+X+A resolved every time (MHGU_LOG_COMBOWIN=1 logs held-back
R and each input resolved); X first then R+A one update later also sets R's and A's tap bits, as the game does for that
timing (at 30 fps those come in one update). Cost: a lone R comes 33 ms late (guard, HBG aim, R dash), within what the
Switch's update gave. Not checked: a Lance charge seen in game (save edits and the `weapon` command left the hunter on
the Charge Blade), ZR as the R role (second Control Type), Better Inputs, online, a physical controller.

Mashing out of a stun and the frame rate (2026-10-30): fixed. Reported: at high frame rates mashing buttons and
turning the stick ends a stun far sooner than at 30 fps. The stun (dizzy) is act 0x40:026 (update 0x4bcfd0, motion
0x1a; the knockback before it is 1:085 / 1:087, not part of it): up to 4 rounds of 750 (60 fps frames, counted down
by the step, so it lasts up to ~50 s untouched); every update 0x47f590 says the player mashed adds 1 to the round's
count (byte 6 of player +4; rounds left: byte 7), and 13 (fewer in later rounds) end the round. 0x47f590 is 1 when
the input state (player +0x13fc: buttons in the low half, the left stick's direction bits 16-19; +0x1400 the last
update's) gained a button of 0x5f0 or a stick direction (+0x13f8 / +0x1406 = state & ~last), local player only
(+0x13cc bit 0): at most once per update, so 30 a second on the Switch, where a quick press or stick turn between
two updates isn't seen. 13 callers share it (other holds mashed out of: pins, snowman, paralysis, as the user
describes them; only the stun checked). Found from the user's play (MHGU_PLSNAP: the player's memory every update,
the act change at their two stuns; mashing visible as +0x13f8 / +0x1406 bursts). Fix (runtime/hle/mashrate.c, a
hook of 0x47f590): below 2.0 of the player's step it looks at the input state once per 30 fps update (2.0 of the
step) against its copy from the last look, as the 30 fps game does; nothing counts in between. Measured (forced
stun, quest 101, mashing from the control file, time from the stun to the last round): input in whole 33 ms steps
(A held 33 ms every 66 ms, the stick turned every 66 ms) 1.74 s at 30 fps, 1.66 s at 120 fps with the fix, 1.47 s
without; faster input (stick every 17 ms) 1.5 s at 30 fps, 0.83 s at 120 without the fix. The first try (count at
most once per 30 fps update, a mash in between kept for later) still ended them as fast as without it; the second
(any new press within the 30 fps update counts) was in between. MHGU_NO_MASHRATE=1 turns it off. Debug aids added:
MHGU_LOG_MOVES also logs every act change ("is", with the time) and the stun's rounds; the control file's
"plact <act_st hex> <act_no> [param]" / "plsweep" start player actions; MHGU_PLSNAP=<file> + "plsnap [updates]"
(also from a knockback) save the player's memory every update; "interpread" now also sees register-offset loads and
VLDR (interp.c). Not tested yet: by the user at a high frame rate; the other holds.

Khezu drops off walls (2026-12-17, runtime/hle/poslock.c, issue #571, 0.22.2, Steam Deck at 90 fps: "when Khezu jumps to a
wall and sticks to it, he immediately falls", ceilings fine). Khezu is em003; quest 831 (Village, Frozen Seaway, area 6) has
the walls. The wall cling comes from its leap (7:17): when the leap meets a wall it turns into 3:36, which turns Khezu to the
wall and slides it there by root motion (68 a frame, motion frames ~3 to ~8.5). Then the cling state (status +0x1ba = 5) tests
the wall every update (0x2a62d4: moved 50 into the wall, 0x2a71ac's contact in status +0x7a4); each update without one adds the
step to status +0x924, and at 8 the request 41 (status +0x3ae) drops it (10:178). 3:36 holds Khezu in place while its motion is
before frame 3 (0xf164bc: 0x2c0644 every update, monster +0x13a0 = 1 frame; the motion update 0x271d6c holds the root motion
while that is above 0 and counts it down by the monster's step). 1 frame ends inside the update at 30 and 60 fps; above 60
it lasts 1 - step more (0.5 at 120 fps, 0.83 at 144, 0.75 at 240), so the slide started late and was short: 344 at 60 and 120
fps (ends ~9 from the wall), 288 at 144, more than the test's 50 short. At 144 fps 19 of 19 clings dropped after 62 ms; none
of 14 at 120, 3 at 90, 2 at 60, 2 at 30 (90 fps here is a steady 0.667 step, 0.33 late; the reporter's Deck with VSync on
may not hold one). Fix: above 60 fps the hold is the monster's step, so it ends with its update as at 30 and 60 fps (its
callers renew it every update they want it; flag-gated ones in the generic monster code do the same). With it, 144 fps 5 and
240 fps 3 clings, none dropped, 5.5-48 s on the wall with its wall moves (7:50, 3:55 / 3:54, 1:32) and the leap off (3:85 ->
7:68), as at 120; 120 fps still holds (1 cling). MHGU_NO_POSLOCK=1: the original. Rig C:\MHGURecompile\scratch-i571 (run.sh <tag> 831 6
<fps> with EXTRA="MHGU_EMTRACE=2 MHGU_SUMMON=400 MHGU_SUMMON_KEEPHP=1", fight.sh <tag> <s>: X every 2 s so Khezu leaps at the
hunter; prof.py / seq.sh). In passive runs (the hunter still) Khezu only clung to ceilings (3:24 -> 3:86, the same at 30 and
240): the wall cling needs the leap at a hunter near a wall. Ported to the emulator plugin the same day (hook on 0x2c0644;
recomp test with MHGU_NO_POSLOCK=1: 3 clings at 144 fps, none dropped; not run on an emulator). Not done: other monsters that use 0x2c0644
(53 call sites) checked one by one, the user in game.

The frame-rate fixes for emulators, as a Forge plugin (2026-11-11, branch feat/highfps-plugin-skip): emjump.c, emstall.c,
hatestep.c, combowin.c (Lenient), mashrate.c and buffcycle.c ported to "High Frame Rate Fixes" (highfps.nro, kept outside this
repo in C:\MHGURecompile\highfps-forge with its NOTES.md), for emulator players on a 60 / 240 fps mod or cheat. The PATCHES sites
become Forge hooks inside their functions: each site's two words jump to a stub that saves every register, runs the C, runs the
second word (or emulates it when it reads pc or branches) and goes on. forge.c doesn't start a plugin of that name (both would
scale the same counters twice); MHGU_FORGE_HFR=1 starts it anyway, for tests with MHGU_NO_EMJUMP=1 MHGU_NO_EMSTALL=1
MHGU_NO_HATESTEP=1 MHGU_NO_MASHRATE=1 (its hooks then take the patched sites over, their functions interpreted). Checked here,
quest 404 with MHGU_SUMMON, Volvidon's 7:92 / 7:98 forced, MHGU_EMTRACE=2: at 240 fps with the plugin the body press is in the air
1.06-2.18 s, apex ~900 at 1.67 s, the drop hop 0.03-0.90 s, apex 532 at 0.50 s; at 30 fps 1.03-2.10 s / 1.63 s and 0.03-0.87 s /
0.50 s; at 240 fps with nothing 1.14 s to the apex and the hop 0.03-0.11 s. Ryujinx 1.2.82 at 240 fps: see the plugin's notes.

## Fidelity audit (2026-10-20)

Silent-bug sweep after the shimmer and shadow fixes (the two classes found: a driver needing explicit barriers, and a
translator ignoring condition codes). Diagnostics now built in: MHGU_NVN_NOOP_LOG=1 logs the first call of every NVN
command the port ignores; the translator warns when a branch tests zero / sign flags last written by a .CC
instruction whose flags it doesn't model ("[shader] ... condition-code test"); MHGU_VK_STATS=1 counts skipped draws.
Village run + the user's hunt logs: the game calls only nvnCommandBufferAddControlMemory and SetShaderScratchMemory
(both harmless); no CC warnings, translation failures or unsupported formats. Audio effects are now complete for
MHGU: I3DL2 reverb (type 5; mix 1 chains three mono I3DL2 reverbs with buffer mixers, the environmental reverb) is a
port of Ryujinx's Reverb3d, with yuzu's max + 1 delay-line ring (Ryujinx's re-reads a stale sample every 400 ms); Aux
(type 2, 6 channels on the final mix) sends each frame into the game's guest ring and plays its return, as Ryujinx's
AuxiliaryBuffer: the game keeps up in lockstep (MHGU_AUDIO_LOG=1 logs the ring offsets; MHGU_NO_AUX=1 bypasses it).
Splitter updates skipped the 12 unused bytes after each splitter's destination ids, so everything after the first
splitter in an update was dropped: stereo sounds made of two mono voices (menu confirm, load fanfare) played left only.
docs/SWITCH_COMPARE.md lists what to check against the Switch version by ear.
Draws skipped while their shaders / pipeline build (the main remaining cause of transient glitches: a flashing status
bar, missing lens-flare pieces on entering an area). MHGU_VK_STATS=1 now also logs a "2s builds" line (skips by
cause and in how many frames, the waits, build times per stage, request -> ready latency, the slowest frame). Entering
the village needed 112 new programs and ~140 pipelines at once: translation (one thread, the translator isn't
re-entrant, ~2.3 ms each) + GLSL -> SPIR-V / modules (~3.6 ms, three workers) dominate, pipelines take ~0.2 ms (Vulkan
pipeline cache), so ~1100-1230 draws were skipped over 13 frames. Now (exec.c):
- a draw whose program / pipeline is still building waits for it, up to MHGU_PIPE_WAIT_MS (default 6) per frame in
  all, and its job moves to the front of its queue;
- cache/programs.bin keeps every translated program (GLSL + reflection, keyed by a hash of the guest code the
  translator reads + the shader keys; tied to the translator: the Makefile's SHADER_ID, a hash of
  runtime/nvn/maxwell/translate.c + shader.h, and exec.c's CACHE_FORMAT, so updates that leave the translator alone
  keep it, as Ryujinx's cache does; until 2026-10-28 any rebuild started it afresh), and
  cache/pipelines.bin each pipeline's state (program by content key, render pass by formats). The next run builds them
  all on the workers at its first draw (~130 programs + ~170 pipelines: well under a second, during the logos), like
  Ryujinx's shader cache. Both are appended as they grow, so a killed run keeps them. MHGU_NO_PROGRAM_CACHE=1: off.
Village load on the R9 (warm caches): 0 skipped draws on entering (was 1064 / 1230), 6 in a whole 60 s run (the first
logo frames), slowest frame 56-62 ms (was 83, the load hitch itself), steady 57 fps unchanged. First run ever (empty
caches): 761 skipped over 9 frames (was 1230 over 13): translation throughput bound, waits cap at 6 ms a frame.
Known gaps that remain:
- A program never seen before (first run, or after the translator changed) can still be missing for a few frames when many arrive
  at once (fewer since the start-up prewarm: next section).
- R9 200 approximations: no custom border colours (nearest standard colour), D24S8 stored as D32F_S8 (polygon-offset
  units differ for decals).

## Fixed (2026-10-28): black quest-end photo; shader prewarm at start-up

The Quest Rewards / Reward Box screen shows a photo of the moment the quest was cleared. A player saw it fully black
on a first run, with the user's screenshot also showing junk blocks. How the game does it: sScreenShot (cSystem,
setup 0xa6f854 at quest start) makes its buffers (nScreenShot::Buffer, 0x2c bytes; Buffer::create 0xe48814: an
rTexture of the 3D size / 1, 2 or 4); at the clear, uFestaScreenShot (0x7628d8) calls the request 0xa6f97c, and the
unit's draw copies the scene once into the buffer: one draw, never repeated. The reward screen draws the buffer each
frame (pass vs 77e9f300 fs 79c6ef00). Evidence (R9, Harvest Tour: Jurassic Frontier, quest 11119, finished by
delivering the Paw Pass Ticket from the camp's supply box): with empty caches the capture draw (vs 78515c00 fs 7a2ac600,
into a 960x540 RGBA8 target) was skipped two frames after the delivery, its program needed 9 ms and the per-frame
wait budget is 6 ms; the buffer was never drawn, and a texture never drawn is read from its guest memory (zeros or
whatever the pool held before: black, or junk). With that program and its pipeline in cache/ (the next run) the photo
was right.

Fix: prewarm every program at start-up (exec.c "prewarm", backend_program_created). The game makes all its programs
before its first frame (nvnProgramSetShaders: ~6300 vertex / fragment pairs, 5589 distinct; the shader code is in GPU
memory by then, so nothing is read from AppShaderPackage.mfx). Each one not in cache/programs.bin is translated with
the keys most draws use (float vertex inputs and colour targets, no alpha test, the game's window origin / depth mode)
on the translate thread and its SPIR-V compiled into cache/spirv on the workers, all behind any build a draw asked for
(low-priority job lists; a draw waiting for one promotes it), recorded in programs.bin (the sources in programs.src)
and left dormant (state 3): the first draw that needs one loads its sources back and makes its modules from the
SPIR-V cache in ~1-3 ms. At start-up only the programs earlier runs drew (those with pipelines in pipelines.bin) are
built; the rest stay dormant. Draws never wait past the 6 ms per-frame budget (942d7ee's 2 s wait for a target's first
draw is gone): a program the prewarm has not reached yet is skipped as before. Measured on the R9 (960x540 window, hidden):
- Cold (empty cache/): the prewarm takes 16-18 s from the first program (5581 translated, 730 duplicates, 0 failed),
  done ~29 s after launch, about when the opening movie starts (the health notice is up from ~18 s). Opening movie at
  27.9 s vs 26.4 s without the prewarm; 48-58 fps while it runs (the no-prewarm start ran 36-46 fps over the same
  stretch: this machine's fps is noisy), slowest frames 135 / 124 / 91 ms in the first seconds.
- Warm: programs.bin (the index, 20 MB) read in 42-47 ms at the first frame (with the sources in the same file it took
  650-1140 ms when the OS file cache was cold: hence programs.src), the prewarm's check of all 6311 programs 0.8 s in
  the background, 5-6 skipped draws in the first frames; opening movie 26.0 s vs 26.3 s without the prewarm (this
  machine varies 22-28 s between runs).
- Disk: programs.bin 20 MB, programs.src 164 MB (GLSL), cache/spirv 157 MB (2388 shaders). Memory: +28 MB working
  set (609 vs 581 MB). Building the modules of every program at start-up instead was measured and rejected: 2.0 GB
  working set.
- Photo on a cold cache: the capture program came from the prewarm (dormant), ready 1 ms after the draw asked, 0
  skipped draws at the clear, photo right.
- Skipped draws over the whole test route (boot, Pub, quest in Jurassic Frontier, reward) on a cold cache: 379-385 in
  21 frames (was 476 in 36). What remains: the first frames of the boot while the prewarm runs; area loads, where ~70
  dormant programs and ~100 pipelines are needed in the same frame (1-4 frames of skips, need -> ready 1-4 ms average
  instead of 35-200 ms); variants with other keys (integer vertex inputs: skinned models; alpha-tested materials, ~15%
  of the programs draws use) are translated on first use as before; new pipelines on a cold driver cache.
Not covered: draws of the scene itself skipped in the very frame the photo is taken stay missing from it (a "half
black" photo may be that; not reproduced). Debug aids: MHGU_SKIP_LOG=1 (each skipped draw with its shaders and colour
target), the ini's [Performance] ShaderPrewarm = Off (default On; a restart setting, in the F1 menu's Graphics & Audio
page) or MHGU_NO_PREWARM=1, the prewarm's progress in MHGU_VK_STATS's 2 s builds line ("prewarm N new, N cached, N
queued") and a "[shader] prewarm:" line when it is done. MHGU_QUICKHUNT from the airship (an HR save in the Hub)
crashes (null function in the town's depart path), so the test route walks: scratchpad scripts hstart.ps1 (scratch
MHGU_HOME / save), to_pub_quest.ps1, to_depart.ps1, to_box.ps1.

Follow-up (2026-10-29): a Steam Deck player (0.10.8, warm program cache but only 14 pipelines in pipelines.bin) saw
the photo garbled, often: stripes of other textures (wood, clouds, ground) behind an intact reward UI. Same cause, a
skipped capture draw; RADV hands the never-drawn buffer recycled memory where the R9 gives zeros. The prewarm makes
programs, not every pipeline, and a dormant program still needs 1-3 ms to load: the 6 ms budget can be gone by the
capture in a busy clear frame. Reproduced here with MHGU_PIPE_WAIT_MS=0 and no pipelines.bin / vk_pipelines.bin: the
capture (vs 78515c00 fs 7a2ac600, 960x540) skipped for its program, photo black. Fix: tools/gen.py hooks the request
(0xa6f9ac, the `mov r1, #1` stored to sScreenShot+0x2c) to backend_photo_requested (exec.c); for PHOTO_FRAMES (8)
frames after it every draw waits for its build up to PHOTO_WAIT_NS (2 s) instead of being skipped, so the capture and
the scene it copies are complete (also covers the "half black" case above). Same test with the fix: one "[vk] quest
photo requested" line, 2 waits (2 ms) at the clear, 0 skips, photo right. The reward screen's own draw of the buffer
still skips its first frame (redrawn every frame: unseen).

Shipped pipeline list (2026-10-29). Surfaces black for a moment on entering an area the first time, with the prewarm
done: not programs missing but pipelines (a program with the draw's blend / depth / vertex layout / target formats:
Vulkan 1.2 bakes all of it in; NVN has it as state) and dormant programs loading, past the 6 ms budget. The game
never lists its combinations, so they are recorded: extras/pipelines.list (make copies it beside the executable,
dist ships it) holds the pipelines recorded while playing the common areas (first: the user's town and three hunts,
904). A record names its program by the game's shader code hashes (code_hash) and shader keys, not by a translated
program, so it outlives translator changes (unlike pipelines.bin, tied to SHADER_ID) and other GPUs: DEPTH24_STENCIL8
and vertex formats are made again for the GPU at load (D32S8 on AMD; widened vertex formats). Records whose program is
in programs.bin are attached at start-up like pipelines.bin's; the others when the prewarm meets their shader code
(plist_seen on the translate thread, plist_drain on the render thread makes the variant and its pipelines). The
header checks sizeof ShaderKey / PipeKey / ListRec: a change there needs a new recording. Matches only the settings
it was recorded with for MSAA (Off) and anything else in PipeKey. Measured (R9, empty cache\, quick start into quest
101 with the user's save, skipped draws over the same 40 s): 1398 without, 163 with (the quest area's load 1225 -> 51;
what is left is the town's first frames while the prewarm still runs); the next start 6. Recording more:
MHGU_PIPELIST_EXPORT=<file> writes pipelines.bin's records plus the loaded list's at the first draw, then copy it
over extras/pipelines.list (MHGU_PIPELIST=<file>: read another list; MHGU_NO_PIPELIST=1: none).

Scenery and models missing for good, with any MSAA setting (#617, 2026-12-26): fixed. The table of pipelines (exec.c
pipe_tab) had 8192 slots and a draw whose pipeline found none was skipped without a word in the log. Each MSAA setting has
its own pipelines for most of the scene (2300 at 4x in one player's cache), pipelines.bin brings all of them back at every
start, and the shipped list comes on top: the reporter's log has 7241 + 951, exactly 8192, before the first frame. Restarting
didn't help, deleting cache/ did until it filled up again. The table now doubles when half full. Reproduced with a forged
pipelines.bin of 7241 records without any at 2x, Arctic Ridge at 2x: 22000 draws skipped every 2 s and a black scene, after a
restart too; now none, and live switches between 2x, 8x, 4x and Off are right.

## Updater (2026-10-28)

`mhgurecomp-updater(.exe)` (updater/, built by `make` beside the game) is a separate program that is started instead
of the game. It installs GitHub's latest release over its own folder when it is newer, then starts the game. The game
itself has no networking for this and never changes: `mhgurecomp` always just starts the game.
- Flow (updater/updater.c):
  - It reads `[Application] Updates` from mhgurecomp.ini. `Ask` (the default) or `Auto` checks for an update, `Off`
    goes straight to the game. The setting is a g_settings row and is in the settings menu; the game ignores it.
  - It asks for `GET /repos/morerokk/MHGURecomp/releases/latest`, which never returns drafts or pre-releases (the
    `draft` / `prerelease` fields are checked as well), with a 5 s timeout and the last ETag (`update/latest.etag`,
    `latest.json`: a 304 reuses the saved JSON).
  - It compares the tag numerically with its own MHGU_VERSION and only installs a strictly newer one.
  - It picks the asset by name prefix (`Windows-`, `Linux-` / `ArchLinux-`, the name up to 0.11.4; `.tar.gz` before `.zip`), downloads it to
    `update/<asset>.part` and checks the size and the `sha256:` digest GitHub keeps per asset. An asset without a
    digest is not installed.
  - It extracts to `update/new/`, dropping the archive's single top folder. Unsafe paths (`..`, absolute, `:`) are
    refused, and the player's own files are never written (`data mods cheats bonus cache shots save update
    mhgurecomp.ini log.txt`).
  - It moves each file it replaces to `update/backup/` and renames the new one in. On a failure everything is put
    back. update/backup and update/new are removed at the next start; Windows can't delete the running updater's own
    exe and SDL3.dll, but it can rename them, which is how the updater replaces itself.
  - Before installing it refuses if the game is running from that folder (Windows: the exe or game DLL can't be
    opened for writing; Linux: /proc/*/exe).
  - On Linux it sets 0755 on the programs and `.so` files, taken from the tar's modes or by name, since a zip made on
    Windows has none.
  - It starts the game with the arguments it was given, minus its own (`--update-force`, `--update-no-launch`).
    Windows: CreateProcess with CREATE_NO_WINDOW, so the game logs to log.txt as it does from Explorer, then waits for
    it and returns its exit code, so Steam sees the game run. Linux: execv, the same process.
  - No connection, GitHub's rate limit (403/429; 60 an hour unauthenticated, and a 304 still counts), no asset or
    digest, or "Not now": it starts the game without a word. A failed download or install shows the reason, then
    starts the game after 10 s.
- Version: the Makefile's `VERSION ?= git describe --tags` goes into the updater and the game's log ("MHGU Recomp
  <version>", runtime/main.c). Only an exact tag (`0.10.4`) updates itself: a build between tags or `unknown` is left
  alone unless `--update-force` is given. `make dist VERSION=x.y.z` packs the release (tools/dist.py): a .zip for
  Windows, a .tar.gz for Linux (modes kept). It refuses a VERSION that isn't x.y.z and an updater built with another
  version.
- HTTPS: WinHTTP on Windows; on Linux the system's libcurl loaded with dlopen (libcurl.so.4 /
  libcurl-gnutls.so.4), retried with the usual CA bundle paths when a runtime's libcurl can't find its own. Archives:
  zlib (static on Windows, libz.so.1 on Linux). On Linux SDL3 is linked in (the Makefile's SDL3), so the updater
  needs glibc 2.38 at most, checked like the game (GLIBC_CHECK). Window: SDL3 with SDL_RenderDebugText, shown only when there is something to say (after 0.7 s of
  checking, or a question); keyboard, mouse and controller (South: choose, East / Back: not now). Without a display it
  installs in Auto mode and doesn't ask in Ask mode.
- Tested 2026-10-28 on throwaway copies:
  - A 0.9.0 updater installed GitHub's latest release on Windows (zip) and on Linux in WSL (zip on ext4: the
    programs came out 0755). The installed files were byte-identical to the release, and the player's files were
    unchanged.
  - A local fake GitHub served a `make dist` 0.99.0 release (Windows zip, Linux tar.gz). The 0.9.0 updater replaced
    itself, then reported "up to date" on the next run and removed the backup.
  - Correctly refused or skipped: wrong digest, no digest, draft, 403, closed port, game running, newer than GitHub,
    development build. When 0.10.3 was turned into a pre-release mid-test, the updater took 0.10.2.
  - Arguments with spaces, quotes, trailing backslashes and empty strings reach the game unchanged, and its exit
    code comes back. A second check got a 304 from GitHub.
- Not covered: a release that drops a file leaves the old copy behind, and a new `bonus/system` is never installed,
  since bonus/ belongs to the player.
- Release notes (2026-11-19): after an install the updater writes `update/changelog.txt` from the release JSON it
  installed (`body`, updater/json.c json_body; save_changelog in updater.c). Line 1 is the tag; the rest is the
  notes up to the `## Installation` line, as plain text: the `# ` title, the `**This is a pre-release` line, `**`,
  `*` and backticks are dropped, `## ` headings keep their words, `* ` bullets become `- `, CRLF becomes LF. No
  extra request: it's the JSON the update check already fetched. The game's settings menu (Menu Options, General)
  shows "What's new in <version>" only when line 1 equals MHGU_VERSION (runtime/settings_panel.cpp changelog(),
  read once from the working folder, i.e. the game folder or MHGU_HOME). It opens View::Changelog: the notes in a box
  that fits the window and scrolls (wheel, up / down, Page Up / Down), `- ` lines drawn as bullets indented by their
  leading spaces, and Back. A release installed by hand, a pre-release, a development build or Android has no
  matching file, so no row.
  - Tested 2026-11-19: a fake release (0.99.0, the 0.17.9 notes with CRLF) served locally to a copy of the updater
    with its error box turned off: installed, notes saved as intended. In the game with a matching file: the row,
    the dialog, Back, and scrolling notes 4x as long at 1280x720. Not tested: Korean / Chinese / Spanish menus.
  - Seen while testing: started from the Claude app's tools, `make`-built updaters (this change's and HEAD's alike)
    and sometimes a hand-built one stop at "mhgurecomp.exe is not here" and create no update/ folder, though the
    file is there; a hand-built copy succeeded in other runs. Not seen from Explorer so far; cause not found.

## Fixed (2026-10-28): Linux sleeps were busy loops

Reported (Fedora, Intel N100, 4 cores): all four cores saturated, 40-50% of it kernel time, not smooth at any render
size. plat_sleep_until_ns (runtime/platform/linux.c) gave clock_nanosleep(TIMER_ABSTIME) the time left as if it were
the absolute deadline: long past, so it returned at once and every sleep spun on syscalls until its deadline. Every
sleeping thread did this: the 60 Hz vblank timer (hle/vi.c), svcSleepThread (every game thread that sleeps), Local
Play. Fix: sleep until 200 us before the deadline, then yield as designed. Measured (WSL, 200 sleeps of 5 ms): before
60% of a core (0.5 s sys a second), after 2%, still on time (1 us late on average, 42 us at worst). Windows was not
affected (its own sleep). Since the Linux port began; a 4-core machine shows it the most.

## Fixed (2026-10-30): the Linux release needed the system's SDL3 and shaderc

Reported (Linux Mint 22.3): `./mhgurecomp: error while loading shared libraries: libSDL3.so.0`, before log.txt. The
Linux build linked libSDL3.so.0 and libshaderc_shared.so.1 from the system; Ubuntu 24.04 (Mint 22's base) has no
SDL3 package at all, and shaderc (`libshaderc1`) isn't installed by default. Arch's own SDL3 could not be shipped
instead: it needs glibc 2.43 (sqrtf, acosf, asinf, atan2f, log10f).
- The Makefile now builds SDL 3.4.18 and shaderc 2026.4 (glslang 16.6.0, SPIRV-Tools / SPIRV-Headers 1.4.363.0: the
  versions MSYS2 has for the Windows build) from their release sources like FFmpeg (third_party/sdl3, third_party/
  shaderc, checked against their SHA-256; cmake, into obj/) and links them in statically: the game and the updater.
  SDL still loads X11, Wayland, libdecor, PipeWire / PulseAudio / ALSA, udev and D-Bus from the system when it runs;
  the build stops when SDL's configure didn't find one of those (SDL3_NEED). `SDL3=system` / `SHADERC=system` link
  the system's instead. Windows is unchanged (MSYS2's DLLs).
- The glibc wrappers moved to runtime/platform/linux_glibc.c (also linked into the updater), with asinf and log10f
  added; GLIBC_MAX went from 2.41 to 2.39 (Ubuntu 24.04), and the check now also holds libstdc++ to GLIBCXX_3.4.32
  (GCC 13; shaderc needs that one). `-Wl,--exclude-libs,ALL`: the executable exports none of the static libraries'
  symbols (SDL, glslang, FFmpeg), so a Vulkan layer with its own glslang or SDL doesn't bind to ours (see the ImGui
  note on IMGUIFLAGS).
- The newer SDL wins (runtime/platform/linux_sdl.c, the game and the updater): a constructor, before anything uses
  SDL, opens the system's libSDL3.so.0, and when its SDL_GetVersion is ours or newer sets SDL3_DYNAMIC_API, so the
  built-in SDL hands every call to it: Arch keeps Arch's SDL (controllers newer than ours) as before. No system SDL3
  or an older one: ours. MHGU_SDL=bundled keeps ours; a player's own SDL3_DYNAMIC_API is left alone. Logged as
  `[ui] SDL 3.4.18, the system's (/usr/lib/libSDL3.so.0; built in: 3.4.18); video x11`. Checked in WSL: Arch maps
  /usr/lib/libSDL3.so.0 (with MHGU_SDL=bundled it doesn't), Ubuntu 24.04 runs the built-in one.
- The game now needs from the system: libc, libm, libstdc++, libgcc_s and libvulkan.so.1; the updater libc, libm and
  libz (and libcurl, opened at run time). Both at most glibc 2.38. New licenses: licenses/SDL3.txt, shaderc.txt.
- Tested in WSL: Arch (the game runs to the title, its shaders compiled by the bundled shaderc, 0 failed; the settings
  tests pass) and an Ubuntu 24.04.5 root file system with Ubuntu's own Mesa, where 0.11.3 stops with that same error.
  Not tested on a real Mint desktop or with a real GPU on Linux.

## Keybinds (2026-10-30)

The keyboard and mouse controls were fixed in runtime/host_input.c. Now each is a setting of the ini's `[Keybinds]`
(MoveUp/Down/Left/Right, Walk, A..ZR, Plus, Minus, DpadUp..Right, LeftStickClick, RightStickClick; config.h BIND_*),
up to two keys or mouse buttons each: `Plus = Return, Keypad Enter`, `X = Mouse Left`, `None`. The defaults are the old
fixed keys. SDL's key names, but the file's own for the keys whose name has a ',' (the separator) or ';' / '#' (a
comment): Comma, Keypad Comma, Semicolon, Keypad Hash; Mouse Left / Right / Middle / 4 / 5 (KEY_MOUSE + SDL_BUTTON_*).
The recomp's own keys (keymap.h: Escape, Insert, F1, F7..F12) are refused, in the file and in the menu. Live: a save
applies them at once (config_live_bind). An older ini gets the section added with the defaults (as other sections).
- Settings (F1), Controls, Keybinds: a submenu with a row per keybind; Confirm: Set key / Add a second key / None, then
  a key, or a mouse button clicked away from the menu's rows (ImGui counts the controller-focused row as hovered, so
  this asks ImGuiHoveredFlags_NoNavOverride). A key that is also another keybind's, the chat key or the recomp's shows
  red with what else uses it. The Chat key row moved there (still `[Controls] ChatKey`); Reset this tab and the
  submenu's Reset keybinds reset both.
- Any mouse button captures the mouse now (only left / right did); the capturing click is still not a button press.
- Tests: test_settings (names, aliases, two keys, refused keys, save and reload, live values), test_settings_panel
  (a key and a mouse button chosen for B, F12 refused, saved, reset). Not tried in the game by hand: the game started
  with an older ini, which got the section.

## exefs code mods: subsdk modules and code patches (2026-10-30)

Asked for the MH4U Port (github.com/Scrimas/MH4U-port-to-MHGU, core 1.7.1: exefs/subsdk1 and an IPS32 of main, 209
records: 154 hook jumps `add pc, pc, #x << 18`, 16 pc-relative literals into subsdk1, 39 immediates). Before, the
loader ran main and sdk only and code patches were skipped (logged as not applied).
- Code patches of main and sdk (runtime/mods.c): kept at load, written by mods_patch_code once the dispatch tables are
  set up (boot, before Forge); every function they touch runs in the interpreter from then on (dispatch_interpret, as
  cheats' code changes). Data patches as before. MH4U Port: 170 functions interpreted.
- Mods' subsdk0..9 (runtime/loader.c): on the console and in emulators the modules sit one after another (main, the
  subsdks, sdk; Ryujinx: main 0x704000, subsdk0, subsdk1 at 0x2E19000). MH4U Port's subsdk1 finds main as its own base
  minus MAIN_GAP = size(main) + size(subsdk0) = 0x2715000, and its hooks jump there: here 0x2915000, inside sdk
  (0x2400000-0x2D41000). So a subsdk goes where expected when that is free, else in the room between sdk and
  HLE_BASE at a multiple of 256 KiB from it (0x2D55000: `add pc` offsets are multiples of that), with Module.expected:
  its R_ARM_RELATIVE words outside its own image get the expected base (main's addresses), and mods_patch_code moves
  the patches' B / BL, `add` / `sub pc, pc, #imm` and pc-relative offsets (within 4 KiB) into it by the difference
  (loader_moved; MH4U Port: 169). Its code is interpreted; its DT_INIT runs after main's (rtld_init_main). The
  game's own subsdk0 (movies) still isn't loaded, but takes its room in the layout.
- Interpreter: integer VPMAX / VPMIN (also in tools/neon.py), the only instruction of subsdk1's code it lacked
  (checked: every word of its text through tools/lifter.py).
- Checked (hidden window, a test save): the mod's module_init finds main ("main 200000: ok"), its tables, gear, text
  and quest lists load; GU quest 101 departs and plays with it. Its own Tigerstripe Zamtrios quest (11493), by hand
  (the user, a progressed save): listed at the Hub counter, departs, the monster fights. (MHGU_QUICKHUNT can't depart
  a Hub quest from the Village: a plain GU Hub quest stops the same way with no mods.) Not measured: the frame rate
  cost of the interpreted functions in a hunt.
- Forge's own module (2026-10-30, a 0.11.6 regression): mods with Forge plugins bring Forge's loader as
  exefs/subsdk9 (Forge itself, and e.g. a Sharpness Bar mod that bundles it with its plugin). 0.11.6 loaded it as a
  code module: "no room for exefs/subsdk9 (0x1a6000 bytes)" and FATAL at the start. Now a mod's subsdk whose module
  name (start of rodata: u32 0, u32 length, the name) is "mhguForge" is passed over with a log line, as before:
  the port runs the plugins itself (runtime/forge.c). Checked (hidden window): MH4U Port + Forge + Sharpness Bar +
  Key Quest Markers start, both Forge subsdk9s passed over, the sharpness bar on the HUD in quest 101. Key Quest
  Markers then reports "MHGU 1.4.0 code mismatch at a required function" and stays off: MH4U Port's IPS patches the
  same two instructions it hooks (main +0x3b2174 and +0xa4faf0), a conflict between the two mods on the console as
  well (before 0.11.6 the port skipped MH4U Port's code patches, so they didn't meet). Without MH4U Port it loads.
- Its cost (2026-10-31, a report: much slower from 0.11.3 to 0.11.7 on a laptop, GeForce 920MX, with MH4U Port and
  7 Forge plugins; the lag gone while talking to an NPC or in the item box). MHGU_INTERP_STATS=1 (interp.c: every 5 s
  the interpreted instructions a second, and per function a run started in, callees included, with the calls) on the
  Ryzen 7 9800X3D, MH4U Port only: town 3.7 M instructions/s, 26 ms/s in the interpreter (60 fps), all of it in one
  function: main 0x2e0da0, the game's "has skill" bit test (14 instructions), called 87 times a frame in town and
  142 in quest 101 (6.1 M instructions/s). MH4U Port hooks its entry (gear_has_skill_c, module/gear.c: Enlightened
  Blade answering for the GU skills it grants) and that looks up every ported monster's SKIL section on each call
  (port_section: a scan of the data file's section table, 7 monsters): ~715 instructions a call, almost always "no".
  Before 0.11.6 the hook didn't run (and the mod's monsters didn't work). Port side: interp_owns, asked after every
  interpreted instruction, scanned all ~180 interpreted ranges (MH4U Port's 170 functions and its subsdk1, the
  plugins): it now tries the last hit's range first, 26 -> 22 ms/s. The rest is the mod's: keeping the 7 SKIL
  pointers after the first lookup (the data never changes once loaded) would cut the hook to a few dozen
  instructions. A laptop dual-core is perhaps 2-3x slower a thread: ~1 ms a frame in town, more in quests, on the
  game thread.

## Loading screens (2026-10-31)

Noticed: loading screens take about as long on this PC (Ryzen 7 9800X3D) as on the oldest one (the minimum spec), and
longer with MH4U Port. Measured on quest 101 (Village, no large monster; MHGU_QUICKHUNT), seconds after Depart on
Quest, from screenshots every 0.1 s, the logged file reads and a sampling profiler (below):
- 0 - 0.4: fade to black. 0.4 - 1.9: black, the town area's depart states (aVillage, mode 4, 0x8bd720) waiting for
  the departure's fade object (0x5f85fc) and the music to stop.
- 1.9 - 4.2: the quest's card on the loading screen, and nothing loads: state 9 (0x8bdac0) counts area +0xe4 (150, 60 fps
  frames, less the engine step each update: 2.5 s at any frame rate, on the Switch too) down to 0 before it jumps to
  the quest's area.
- 4.2 - 5.4: the loading itself (62 files). 5.5: the quest fades in.
So 1.2 s of 5.5 is work; the rest is the game's own timing, the same on every PC. (A 2 s wait after the reads seen first
was the measurement's: screenshots every 0.4 s, each a PNG encoded while the game ran.) The CPU is nearly idle outside
the reads.
- Of the loading, the loader thread (main 0xdc74e0) was the work: 80% in zlib's inflate (the archives are zlib streams;
  the game's zlib is 1.2.8, "1.2.8.f-NINTENDO-SDK-v1"), 72% in inflate_fast (0x1422ce8) alone. Now inflate_fast and
  adler32 (0x1422774) are host code (runtime/hle/inflate.c: zlib 1.2.8's on the game's structures, whose inflate_state
  is 8 bytes shorter at the front; modes TYPE 11, BAD 27; no `sane` test, as the game's). The loader thread from start-
  up to a quest: 9.3 -> 5.4 Gcycles (inflate_fast 7.1 -> 3.2, adler32 0.9 -> 0.45); the quest's reads 1.14 -> 0.86 s
  here, more on a slower CPU. MHGU_INFLATE=check runs both on every call and compares (the output, z_stream and state):
  16384 calls and as many adler32s from start-up to the quest, none different. MHGU_INFLATE=game: the game's.
- MH4U Port: its hook quest_group_fix (module/quest.c, at the quest list loader step, the mod's 0x3b7de8 = main
  0x5b7de8 here) runs quest_group_rename on every step: every entry of the quest list (~1500) against every monster's
  12 quest slots, ~1 M instructions a call, in the interpreter (the mod's code). The town's load calls the step ~1000
  times, on a thread of its own (from main 0x5b7cf8): 21 Gcycles, all of it in the interpreter (MHGU_INTERP_STATS:
  up to 127 M instructions/s). The town's load (its first read to the town) took 7.4 s with MH4U Port, 2.5 s without:
  5 s of it the mod's, here; a laptop's CPU several times that. The mod's to change (e.g. its slot IDs' range worked
  out once, and an entry outside it skipped before the loops); the time is in the mod's own code, which only the
  interpreter runs (~20 cycles an instruction: faster would take pre-decoding, not a quick change). Quest 101 itself
  loads as fast with it as without.
- The game's waits, shortened when not in a network session (2026-11-08, runtime/hle/fastload.c; gate: !ldn_net_up(),
  checked with a local hub: the waits stay; MHGU_NO_FASTLOAD=1 for the game's timing). Three, none of them loading:
  state 9's count; the music streams' stop fade, 1500 ms leaving a town (0x6de8f4) and 1000 ms for a zone change
  (0x6de048), both through 0x6e3ecc, now 300 ms; and the counter 0x6dee48 polls on the black screen (sound +0x1c, to
  60 or 90 steps), now 4.5 times as fast. 0x6dee48 still waits until the streams and voices have stopped. Measured at 60
  fps, the fade's start to the arrival: Depart on Quest 5.0 -> 1.8 s, village to village 2.6 -> 1.4, zone change 1.4 ->
  0.7. The count is 150 updates of at least 1 each (the int drops the step's fraction): 2 - 2.5 s up to 60 fps, 1 s at
  150 fps. Title to village: none of these waits from the village area's creation to its start (2.4 s, reading files; the
  character select before that wasn't timed). Not
  changed: returning from a quest (other callers of 0x6dee48: 0x8a12e4, 0x20fcb8, 0x2121c8, not timed).
- Tools: MHGU_SAMPLE=<file> (runtime/sampler.c, Windows): a sampling profiler, every thread's call stack about every
  millisecond with the CPU cycles it used; tools/samples.py reads it (timeline / top / wait, game functions as their
  guest addresses). Sleeping threads are sampled every 16th round, for where they wait.

## Discord Rich Presence (2026-10-31, branch feat/discord-rich-presence)

ini [Discord] RichPresence / ShowHunter (settings menu: Network tab), both live. runtime/net/discord.c talks to the
Discord app over its local RPC (named pipe `\\.\pipe\discord-ipc-N`; on Linux the discord-ipc-N socket in
$XDG_RUNTIME_DIR, Flatpak and Snap paths too) as application 1566091085493571724 ("Monster Hunter GU Recomp", owned by
morerokk): handshake, then SET_ACTIVITY with the latest state at most every 4 s (Discord's rate limit); turning it off
closes the connection, which clears the profile. No Discord: a try every 15 s. runtime/hle/presence.c reads the game
once a second from the input polling (game thread): town / quest, map and zone, quest targets, hunter, party; field
addresses are in its header comment. A town shows "Bherna Village" / "Hub (online)" and "Name, HR 83 - Long Sword";
a quest "Hunting Great Maccao, Yian Kut-Ku, Malfestio" and "Jurassic Frontier, Area 1", the quest's name and the
hunter in the images' hover texts, the time since departing; (2 of 4) in a hub (ldn_party: the hub's
NetworkInfo node count, its session id as the party id) or a multiplayer quest (sQuestSelector join count).
Texts: monster and quest names from the game's English GMDs (romfs_host_path, so mods' copies count); map names and
weapon type names are tables in presence.c (the game draws map names as pictures; stage 15 and town type 5 unknown).
Tested on Windows (2026-10-31, test save, Discord running): town (Wycademy = town type 6), quest 404 (Volvidon, camp
then Area 1 while walking), quest 521 (all large monsters: the large monster list), both settings toggled in the menu.
Not tested yet: online hubs and the party size, Linux, the Hub / Pub / other villages' names in game.
Monster names since 2026-12-10: the game's own 0x75bda4 (monsterName entry = registry index; the old table walk
through 0x182e7f8 named Valstrax "Rathalos" and most monsters added late in the registry wrongly), then the English
GMD, or the game's loaded monsterName for an entry a mod named (MHGU Definitive Edition replaces 0x75bda4 and names
its monsters in the loaded text: Gogmazios was left out). Stage: the game's quest info fill 0x814898 called into a
buffer on the guest stack once per quest; its +0xf8 entry differs from the stage table 0x1834f74 when a mod runs its
own map on a GU stage (DE: Battlequarters on the Fortress...), and that entry's loaded questMessage text is shown
(DE's own short names, "S. Hollow"). Tested with DE 4.0.0 (scratch-drp/run.sh, quickhunt): quest 738 "Hunting
Purple Gypceros | S. Hollow", 1023 Stygian Zinogre on the Volcanic Hollow; 404 without mods as before. The G-rank
Hub quests of the report (11401 Sky Render, 11492 Act of Gog) not run: Hub quests can't be quickhunted.
Images are art assets of the Discord application (uploaded in its Developer Portal, used by key): "logo" as
the large image, a pixel-art icon per weapon type as the small one (presence.c g_weapon_icons; a fan-made sprite
sheet, used with permission). Next: map pictures as the large image in quests.

## Mouse look on the camera's angles (2026-10-31)

In a hunt the captured mouse turns the camera itself (runtime/hle/mousecam.c): each count is 0.08 degrees x
[Mouse] MouseSensitivity, at once (no dead zone, no speed curve, no smoothing lag), where the stick emulation it
replaces had a minimum turn speed. The quest camera (uQuestCamera, DTI 0x184d8b8, 0xb00 bytes; code 0x218000-0x22a400)
keeps its angles as 16-bit units: +0x9e8 / +0x9ec the pitch / yaw it heads for, +0x9e0 / +0x9e4 the smoothed ones
(0x225308: stepped toward those by 0x21c3cc), +0x9d8 / +0x9dc the ones the eye is placed by (the smoothed ones, the
pitch then lifted off the ground, 0x223d80). Its right stick handler 0x2255cc (r0 = camera, r1 = invert bits; called
by the normal update 0x224e54 with +0x97c, and at 0x22713c with +0x980) reads the player's camera actions 1-4 (up,
down, left, right: vfunc 0x2e8 of the player at camera +0x85c, bits of player +0x1434) and the stick's tilt (vfunc
0x238), turns by a speed from the camera's parameters at options byte +0x65 (camera speed), and clamps the pitch to
+-0x3f00; later code clamps it again to -0x2f00..0x2800 (down 66, up 56 degrees, measured). The game only calls it
while the player may turn the camera, so it is hooked: after it, the counts moved since the last update are added to
the heading and smoothed angles together. The game's invert option (options byte +0x64: bit 0 up / down, bit 1 left /
right; copied to camera +0x97c by 0x2220f8, and +0x68 to +0x980) is applied from r1. The game's camera speed is not
(MouseSensitivity is). Options object: *0x1a8ca48 (+0x63, 0-4, is copied to camera +0x434 too; not identified).
host_input.c gives the mouse to the camera while the handler ran in the last 200 ms (mousecam_active); otherwise
(villages, whose camera doesn't turn; other cameras; cutscenes) to the right stick as before.
Tested 2026-10-31 in quest 101 with the control file's mousemove: 500 counts = 40 degrees left and right, 20 counts
turn 1.6 degrees, 1 count a second still turns; pitch stops at the game's limits and comes back at once; all four
invert settings; the in-quest start menu (the camera turns there with the stick too). Not tried by hand with a real
mouse, nor with mounting or the second camera type (+0x980).

Aiming (2026-11-08): while aiming (the Bow's R, action 0010:011 and the charging actions) the stick turns the hunter
and the camera follows, so 0x2255cc doesn't run and the mouse fell back to the stick emulation. The aim camera
(0x226e84) takes its yaw from the hunter's +0x14a0 and its pitch from the float at +0x14bc (-100 to 100, spread over
camera parameters 0x1d up and 0x1e down, 56 degrees each), and steps its eye angles +0x9d8 / +0x9dc straight toward
them. 0x4a1738 (r0 = player, r1 = mode: the weapon's kind of aim, 3 for the Bow, r2 = yaw) applies the turn, reached
from the stick reader 0x4a07a8 only while the player may turn, so it is hooked too: the counts go to the yaw, the pitch
(+0x14b8 / +0x14bc) and the eye's angles, with the aim's own invert option (options byte +0x66). It stands aside when
0x2255cc also ran since its last call (camera options that keep the stick on the camera). Tested 2026-11-08 with a Bow
at 30 and 120 fps: 500 counts = 40.1 degrees aiming and charging, as out of aiming; 150 counts up = 12 degrees; the eye
within 3 units of the aim while turning; pitch stops at +-56 degrees. Not tried by hand with a real mouse, nor with
the Bowguns' aim (other modes; mode 1's pitch is +0x2714 instead), nor the aim invert settings.

Aiming on the move (2026-11-24, report: with the mouse, LBG / HBG aim turned left and right while walking but not up
and down; the stick did both): walking aimed (bowguns 0002:016, the Bow's R 0002:000) runs 0x4a1738 and then the
camera's stick handler 0x2255cc in each update, so 0x4a1738's hook stood aside and the mouse went to the camera. Its
yaw stays (the hunter follows the camera), but the aim camera 0x226e84 (r0 = the camera) still runs after them and puts
+0x9e8 back from the hunter's aim pitch, so the mouse's pitch was lost. 0x226e84 is hooked too: when it ran for the
camera since the stick handler's last run, the stick handler's hook gives the mouse's pitch to the aim (as 0x4a1738's
hook does, mode from its last call, the aim invert option) and the yaw to the camera as before. The Bow charging on the
move (X held, 0010:002 / 0010:013) also runs both, but not the aim camera: its pitch is the camera's own and stays on
the camera path. The yaw in that state went only to the camera, and the hunter's yaw and the eye's (+0x9dc) eased
toward it over 10+ updates, still turning after the mouse stopped (the user: "floaty", like the stick); it now goes
to both straight away too (traced per update in ttest.sh: the eye matches the camera's yaw every update and stops with
the mouse; the hunter keeps the game's own small offset while walking). The user checked it by hand: feels right.
Tested (scratch-hbg mtest.sh / ltest.sh / btest.sh, `MHGU_MOUSECAM_LOG=1`, W held + mousemove 0 -400):
HBG walking aimed, camera pitch 0439 -> 1683 (was stuck at 0442 before); LBG (control `weapon 6 1` in town, then
`depart 101`) 0445 -> 1688, mode 0 as the HBG; Bow R walking 043a -> 167a (was stuck too); Bow charging walk still on
the camera path; standing aim unchanged. Not tested: the aim invert settings, a real mouse by hand.

## Mouse wheel on the item bar (2026-10-31)

The captured mouse's wheel turns the item bar directly (runtime/hle/itembar.c): up the item to the left, down to the
right, one item per notch, without holding L; middle click is a second default key for Y (use the item / sheathe;
existing ini files keep their `Y = R` until changed). The player keeps the selected pouch slot at +0x3298 (u16; 0x28
the empty "(No Item)" place at the bar's left end, else the pouch slot). Found by diffing the player's memory around
L+A / L+Y (control file `memsave`), then the writers of +0x3298 in the lifted code: the item bar handler 0x4f7f38
(r0 = the player, every update from 0x49baf4) checks f_47bcd0 == 1, f_47b918 == 0 and vfunc +0x230(player, 1) == 1,
then, with the bar open (vfunc +0x25c(player, 1); L held) or for the actions 0x43 / 0x44 (vfunc +0x2e8; no L
needed), actions 0xa / 0x44 go right and 9 / 0x43 left: +0x3298 = f_4880fc(player, slot, 0 right / 1 left) (through
0x39bfcc on the pouch: skips empty and unusable slots, stops at the left end) and +0x253c |= 2 (right) / 4 (left).
The handler is hooked; after it a waiting notch does the same past the same checks (one per update, at most 4
waiting; dropped when the player may not pick an item or outside a hunt). Note: vtables are in main's image (below
0x08000000), so a heap-range check on them fails. Tested 2026-10-31 in quest 101 (test save, John Rise) with the
control file's new `wheel <notches>`: 0x28 -> 0 Potion -> 1 Mega Potion -> 2 3 4 -> 7 (5 and 6 empty, skipped) -> 8
-> 9 and back, the HUD's item and count following. Tried by hand with a real mouse by the user: works.

Rebindable since: [Keybinds] ItemLeft / ItemRight (BIND_ITEM_LEFT / RIGHT, defaults Wheel Up / Wheel Down) turn the
bar one item per press of their keys or buttons, or per notch of the wheel. The wheel is a key of its own
(KEY_WHEEL_UP / DOWN = KEY_MOUSE + 0x10 / 0x11, "Wheel Up" / "Wheel Down"), usable on any keybind: on the others a
notch is a 70 ms press. The settings menu takes a turn of the wheel when choosing a key (settings_panel_wheel).
Existing ini files get the two lines when the settings are next saved, and keep their defaults until then. The
default ini text now has `Y = R, Mouse Middle` (the first commit changed only the built-in default). Tested in quest
101: defaults, and ItemLeft = Wheel Down / ItemRight = Wheel Up from the ini, through the control file's `wheel`.
The menu shows the Item bar rows. Not tested: choosing the wheel in the menu (needs a real wheel event), a keyboard
key on ItemLeft / ItemRight, the wheel on a button keybind.

Prowler (2026-11-10): uOtomo has its own bar handler, 0x1417d68 (vtable +0x5c4, called from the player update right
after the hunters' 0x4f7f38, which also runs for a Palico and passes its checks: without a test there the notch only moved
the unused pouch slot +0x3298). Selected slot u16 +0x3336 (0-8, wraps, skips the empty ones: f_1417efc(palico, slot, 0
right / 1 left)), turn bits +0x3338 (2 right, 4 left), select check vfunc +0x230(palico, 0x10), actions 0x47 / 0x48
without L. itembar.c hooks it too; a Palico is told apart by that vtable slot. Tested with the user's Prowler save in
quest 101 (uOtomo found with control `find ec159501`, vtable 0x19515ec; `peek` +0x3334): `wheel` -1 / 1 move the slot one each
way, HUD name and count following, 0 <-> 7 wraps (slot 8 empty in that save), 9 notches at once = 4 (MAX_WAITING). Hunter save (bow)
retested the same way: the bar still turns. Not tested: a Prowler in multiplayer.

Sound and a look at the bar (2026-12-29, #621): a notch without L was silent, because the HUD's bar widget (0x762f60; a
Prowler's 0x83c0e8; state +0x4c: 0 closed, 1 opening, 2 open, 3 closing) plays the turn's sound (0x74f260(0, 7)) only
while it is open. After a notch the widget alone is now told that the bar is open (0x4a3018, by the return address) until
0.5 s after the last notch (PEEK_NS), so it opens as with L, and A / Y still act as with it closed. Its opening / closing sounds (6 / 2)
are left out then; one turn sound per notch, also while it is still opening. L pressed meanwhile: the game's own bar again.
Checked with `MHGU_ITEMBAR_LOG=1` and `wheel` in quest 101 at 30, 120 and 240 fps: single notches, bursts, L held, A during
it (the item stays), the start menu open (nothing), and a Prowler without moves (class 0xf poked into both player records,
+0x4d4, in town, then `depart 101`). Muted runs: the sound was checked by its call, not by ear. Not checked: a second screen.

The item's icon above the hunter (2026-12-30, #621): with L it floats there while the bar is open; a notch left it out. It is
one of the balloons that also show "gather" and the like: 0x500424 picks one into +0x32b8 / +0x32b4 (7 = the item) and asks
0x4a3018 itself (return address 0x500644), so that call is told the bar is open too, for the player who turned it. The rest
only draws it (0x80ebc0), except 0x5011b8, which ends the ballista's camera after stepping off one, as with L. Checked in
quest 101 at 30, 120 and 240 fps: +0x32b4 is 7 from the notch until 0.5 s after the last one, icon and count in the picture,
none for "(No Item)" (as with L). A Prowler without moves gets the 7 as well, but has nothing to draw: not seen with moves.

## BC textures without GPU support (2026-10-31, branch feat/android-build)

First step of the Android build (docs/research/android.md): Adreno and Mali drivers on Android have no
textureCompressionBC, and the renderer then made an RGBA8 image and uploaded nothing into it (textures.c only decoded
ASTC on the CPU): with BC off, the terrain, models and most of the HUD were black. `MHGU_NO_BC=1` now makes a desktop
GPU report no BC (g_vk.bc; format_supports refuses the BC formats), to test it on PC.
- Which formats: a title -> town -> quest 101 run made 115 BC1 (nvn 0x42), 115 BC3 (0x44), 23 BC4 UNORM (0x49) and
  13 BC5 UNORM (0x4b) textures; no BC2, BC6H, BC7 or ASTC. The village (MHGU_QUICKHUNT=town) asked for nothing else
  (the "not supported: RGBA8 instead" line is now logged once per format, so a missing one shows in the log).
- runtime/nvn/bcn.c decodes BC1-BC5 (UNORM and SNORM) on upload as the ASTC path does: BC1-3 to RGBA8 (sRGB kept),
  BC4 to R8, BC5 to RG8 (TexBackend.bcn). vk_tex_decoded / vk_tex_decode cover both decoders. BC6H / BC7 are not
  decoded (none seen): they would still be the blank RGBA8 image.
- Copies from a buffer into such a texture (exec.c copy_buffer_to_texture) were dropped for ASTC; they now decode
  too, for ASTC and BC.
- Result (quest 101, 1280x720, no MSAA / FXAA): looks the same as the GPU's decode, also zoomed 3x. Pixel
  differences against a native run, ground region: mean 1.2 codes, 26% of pixels more than 2 apart, 0.3% more than 8
  (two native runs: 0.2, 4%, 0.1%). That is rounding: NVIDIA interpolates BC1 / BC4 with its own precision, bcn.c
  with the spec's rounded 8-bit formula. With BC on, the build matches the previous one within run-to-run noise.

## Android build (2026-10-31, branch feat/android-build)

`make PLATFORM=android ABI=x86_64|arm64-v8a` builds an APK (android/android.mk, android/apk.mk: the NDK, the SDK's
CMake and build tools, no Gradle). In the Android 15 x86_64 emulator the game boots, translates its shaders and
quick-hunts into quest 101, drawn as on PC, also with MHGU_NO_BC=1. Build and test instructions, how it is put
together and what is left: docs/research/android.md. Runtime changes for it, all under `__ANDROID__` (or per
architecture) except the shared ones noted: GUEST_BASE 64 GB on Android (cpu.h: the desktop game library's id changes
once with it); libmhgugame.so loaded by name; SDL_main; runtime/platform/android.c (the app's folder, env.txt for the
debug variables, the message box) beside linux.c; linux.c's fault handler reads arm64 registers too, and bionic gets
the unwinder's backtrace; umask 007; the startup messages name the Android folder; screenshots by absolute path.
VulkanMemoryAllocator 3.4.0's header vendored in third_party/vk_mem_alloc (the Windows build keeps MSYS2's). Windows
rebuilt and quick-hunted after it: unchanged.

## Vulkan 1.1 path (2026-11-02, branch feat/vulkan-1.1)

The backend now also runs on Vulkan 1.1 devices, which many Android devices are stuck on: `g_vk.api11` (device below
1.2, or `MHGU_VK11=1`) and `g_vk.fences` (no timeline semaphores). A Vulkan 1.2 device takes neither branch: same features,
timeline semaphore and SPIR-V as before, and its cache/spirv keys are unchanged. On api11: a fence per submission
(exec.c), SPIR-V 1.3 in its own cache keys (shaders.c), no 1.2 feature structures (device.c), no FSR 3.1 (fsr.c).
`MHGU_DATA_DIR=<folder>` puts only the game files elsewhere, e.g. on a USB drive (main.c). Results: R9 270X 53.6 fps
(1.2) and 53.7 fps (1.1, forced) over 14 minutes of quest 101, same picture; Shield TV Pro 2019 (first real device,
Vulkan 1.1.178, 3 GB): 41-45 fps at 1080p, 0 of 5518 programs failed. Details: docs/research/android.md "Vulkan 1.1".

## Android TV and game files on a drive (2026-11-02, branch feat/android-tv)

The app is on an Android TV home screen (LEANBACK_LAUNCHER and a banner; phones unaffected), and `[Android] GameFolder` uses
the game files where they are, for example on a USB drive: Game files folder in the settings' Android tab, or Use where they are
at the first start. Details and what is untested: docs/research/android.md "Android TV and game files on a drive".

## FSR 4 removed (2026-11-01)

`Upscaler = FSR4` is gone: fsr4.c / fsr4.h, third_party/ffx-api, docs/FSR4-PORT.md, the FSR4_DRIVER_PATCH build option
and the settings row. A release could only use it with a loader DLL the player supplied, the maintainer's GPU can't test
it, and bundling AMD's SDK DLLs (PR 168) would add 36 MB (uncompressed) for few players. FSR 3.1 stays. An ini that still
has `Upscaler = ...` loads as before: the line is logged as an unknown setting, ignored and kept. The instance asks for
Vulkan 1.2 in every case now.

## Interpreter: pre-decoded blocks (2026-11-06, branch perf/interp-blocks)

Asked for MH4U Port (reports: slow loading screens, frame drops with a bowgun even in the village, a laggy item box;
slower than on emulators, which JIT the mod's code). The costs are the ones measured above (the "has skill" hook,
quest_group_rename): the mod's own code, which only the interpreter runs. It took ~25 cycles a guest instruction
(4.95 ns here), decoding every instruction each time it ran. Now (runtime/interp.c "pre-decoded blocks") a run
decodes a straight stretch once into ops (up to an instruction that may branch, the end of its interpreted range, or
32): the class function the decode picks, called without decoding again, and fast handlers for the common forms
(data processing with an immediate or LSL'd register, CMP / CMN / TST, ADDS / SUBS, LDR / STR / LDRB / STRB / LDRH /
STRH / LDRSB / LDRSH with an immediate or LSL'd register offset and writeback forms, literal loads, MOVW / MOVT, B /
BL / BX / BLX). Anything else runs interp_exec as before. Blocks are per thread (no locks), direct-mapped by pc in a
2 MiB arena (dropped when full) and link to the last two blocks they went on to. Changed code: each op compares the
word in memory it was decoded from before it runs; fnhook_set / fnhook_keep_entry bump g_code_gen (code_word reads
the hook bits), which drops a thread's blocks at its next block. interpwatch / interpread step one instruction the
old way while on.
- Checked: tools/test_lift.py --interp-ops (new: the ops through interp_exec_op) against Unicorn, 20000 instructions
  of main and of sdk, and 20000 more of the fast-path forms each: none different from --interp and the lifted C (the
  one sdk failure, `and r3, r5, r3` at 0x2451bd4, fails the lifted C and --interp too: the test's). The test harness
  had bit-rotted for --interp (interp.c's newer externs): stubs added.
- Standalone (a scratch harness running the game's own code interpreted): adler32 over 1 MiB 20.4 -> 5.7 ms,
  the SDK's qsort of 20000 ints 203 -> 98 ms (2.5 ns an instruction, branchy code: blocks are ~5 instructions).
- In the game (hidden window, MH4U Port core 1.8.0 + its 4 monster packages from the releases, testsave/save_0,
  MHGU_QUICKHUNT=101, the master build at 6d81cc3 against this): the town's load with the mod 6.2 -> 3.0 s (from
  "tigerstripe_zamtrios installed" to the town, two runs each, within 0.2 s); quest_group_rename's stretch 4.95 ->
  2.3 ns an instruction; in quest 101 the interpreter 160 -> 82 ms a second of play (28 M instructions/s, 99% the
  "has skill" hook at 34000 calls/s, 240 fps). The mod's log the same (710 lines), no faults. Not tried by hand: a
  bowgun, the item box, a laptop CPU, Android / Linux builds (plain C, nothing platform-specific added).
- Still the mod's to fix for most of the rest: gear_has_skill_c rescans every monster's sections per call (~820
  instructions, almost always "no"); keeping the SKIL pointers once loaded cuts it to a few dozen. Further on our side:
  tail-call threaded ops (each handler jumping to the next) might give another ~1.5x; matching an emulator would take a
  JIT (AArch32 -> x86-64 and -> AArch64), a project of its own.

## Interpreter: JIT on x86-64 and AArch64 (2026-11-24)

Report: every loading screen slow with MHGU Definitive Edition 3.1.0 (MH4U Port renamed; now 15 monster entries).
Its quest_group_fix hook (quest_group_rename, module/quest.c, the quest list loader step 0x3b7de8: every list entry
against every monster's 12 slots, ~2 M instructions a call, ~1000 calls a town load, ~2.2 G instructions in all) made
the town's load (title -> town, quickhunt) 18.6 s without the mod -> 23.5 s with it, 18.9 s with only that patch
taken out of the IPS. A fix is the mod's (slot pairs made once, an ID range check first: a PR to its author). Since
bigger code mods will come, the interpreted code now runs as x86-64 code (runtime/interp_jit.h, included by interp.c;
runtime/jit_mem.c the executable memory):
- Blocks are interp.c's (block_build's rules, the same decode_op), translated: data processing (every shift form;
  register-specified shifts unless their carry is needed), MOVW / MOVT, every LDR / STR / LDRB / STRB / LDRH / STRH /
  LDRSB / LDRSH / LDRD / STRD addressing mode, LDM / STM, B / BL / BX / BLX, MUL / MLA / MLS / UMULL / SMULL / UMLAL /
  SMLAL, CLZ, SXTB / SXTH / UXTB / UXTH (+ add), REV, UBFX / SBFX / BFI / BFC, conditions. Anything else (VFP, NEON,
  SVC, exclusives, MRS / MSR ...) is a call from the block to the interpreter's own op for it. All state stays in the
  Cpu (registers, 0 / 1 flag words) as before, so the two mix freely. Baseline x86-64 only (no LZCNT / BMI).
- jit_run is interp_run_inner's loop around them. A direct branch's exit is patched into a jump to its target's block
  once the loop has found the target interpreted (chaining), after a check of the run's return address (it ends the
  run, as in the interpreter) and, going backward, of g_code_gen; indirect branches go back to the loop. Each block
  compares its guest words on entry (as each op did) and is rebuilt when one changed; the old one jumps to the new.
- Per thread: an 8 MiB arena (freed at thread exit), started over when full or for a new code generation, but only
  while none of the thread's blocks is running (a nested run then uses the interpreter). Windows: the arena has a
  function table entry (one frame layout), so ExitThread's longjmp unwinds through a block (tested: without it, a
  crash).
- Bad accesses: gchk's checks with g_ip_pc set, except for sp-based ones; g_ip_last is the block's first instruction.
  Flags are read back a byte at a time: a dword load of a byte SETcc just stored stalls (no store forwarding), which
  first made it only 2.3x the interpreter, then 5.4x after that change.
- Measured (Ryzen 7 9800X3D, testsave/save_0, quickhunt, two runs each): title -> town 18.6 s without the mod, 23.5 s
  with it interpreted, 19.2 s with the JIT. The quest list thread 21 -> 1.1 Gcycles (~0.5 cycles an instruction). In a
  hunt with the Stygian Zinogre quest (1023) the mod's code 82 -> 36 ms a second (callees included), the same
  instruction counts. Forge plugins (KatLib, KatSmithy in the second plugin region, KatEquipmentBox, Ninja Style,
  key-quest-markers, better-inputs, NoFlinch) together with the mod: no faults, plugin logs the same.
- Checked: tools/test_lift.py --jit (each instruction as a block of its own) against Unicorn, 4000-instruction runs on
  four seeds of main: none different (a planted ADD -> SUB was caught at once); a JIT vs interpreter-op comparison on
  random states, Windows and Linux (archlinux WSL, the System V calls), 18000 runs: none different.
- MHGU_JIT=0: the interpreter alone. MHGU_JIT_DUMP=<file>: every block's code (for a disassembler, with MHGU_SAMPLE).
- Not done: registers kept in host registers across a block (the next big step if a mod needs it); not tried on a
  laptop CPU or by hand in a fight.

AArch64 back end (2026-11-24, same day): Android phones (and AArch64 Linux) get the JIT too. interp_jit.h is now the
shared part (arena, blocks, run loop); interp_jit_x64.h and interp_jit_a64.h emit the code, the same translations
one for one. AArch64 notes: AArch32's condition codes and carry are AArch64's, so ADDS / SUBS / ADCS / SBCS leave the
guest's NZCV in the host's flags (CSET stores them, a byte each); guest memory is [x20, wN, uxtw]; a block's words
are checked against a literal pool after it, two at a time; written or patched code gets an instruction cache flush;
x18 is left alone. Not on Apple hosts (MAP_JIT and write protection per thread: for the Mac port); a device that
refuses RWX memory keeps the interpreter (jit_tls, logged).
- Also fixed in both: LDM / STM / LDRD / STRD stepped their addresses in 64 bits (a block near the top of the 4 GB
  window ran past it); each word's address now wraps at 32 bits as the guest's.
- Checked: tools/test_jit.py (new: tools/test_jit.c), the JIT against the interpreter: `words`, instruction words of
  main as blocks of their own on random states (registers, flags, VFP, memory), and `prog`, whole runs from main's
  function entries on random registers and memory, forked, once interpreted and once JITted, results compared (Linux).
  --a64 cross-builds with clang + the aarch64-linux-gnu sysroot and runs under qemu-aarch64; --wsl archlinux from
  here (pacman: aarch64-linux-gnu-gcc, qemu-user). AArch64: 18000 word runs and 700 whole runs, none different (a
  planted ADD -> SUB gave 1991 differences); x86-64 (Windows, Linux): the same, and 1100 whole runs with one
  difference, explained: random pointers had a loop store into its own block (the interpreter checks each word before
  it runs, a block its words on entry). Android x86_64 in the emulator: the JIT runs (Definitive Edition, town and
  quest 1023). The arm64 APK can't be tried there: the emulator's arm64 translation (berberis) aborts on the game's
  first SIGSEGV with or without the JIT ("Cannot process signal 11"), so a real phone is the open check.

## Even letter spacing in the game's text: [Graphics] FixKerning (2026-11-07)

- The UI text (cGUI, font_festa.gfd) looked unevenly spaced, on the console too. Three causes, all fixed with
  FixKerning (default On, live; runtime/hle/textlayout.c has the details):
  - The 2D canvas is 1280x720 and the game snaps each glyph's x to it after aligning a line (0xc45548:
    floor(x + 0.5) + 0.5). At 1080p a unit is 1.5 px: letters start on whole and half pixels by turns, so the same
    pair ("he" in "sheathe" / "sheathing") is up to 1.5 px further apart in one word. tools/gen.py PATCHES 0xc45554 /
    0xc4555c skip the snap of x (y keeps it).
  - The font's cells hold their letters with uneven blank columns, and its signed x offsets (entry +0x10: -1 on c f m r
    s t, +1 on i l E H M N ( : ') only move the glyph, not the pen: "r elies", "ent er". The glyph placement
    (0xc45e64, hooked) places each Latin letter as if its cell held one blank column either side of its ink.
  - No kerning in the font: pairs whose ink stays 2+ px apart beyond the plain 2 px ("Va", "To", "LT", "r.") get
    closer, at most 3 px; never with a digit.
- Measured from the font the game reads (loc/arc/resident.arc through the RomFS, so a font mod's own): the font file and
  its first glyph page (RGBA8, block linear), at the first text (~15 ms; "[text] ... glyphs measured, N kerning pairs").
  The runtime links zlib for it (Windows static, Linux / Android the system's libz). MHGU_FIX_KERNING=0|1 overrides the
  file. How it was found: MHGU_CONTROL "interpwatch" on a glyph node's x showed the layout's write and the snap's.
- Checked by the user in game (1080p, the style descriptions of the Equipment Box); Linux / Android builds not yet.
  An aside found on the way: a tab whose longest help runs three lines at 640x480 makes End in the settings menu stop
  with the last row partly under the pinned help (test_settings_panel.cpp line 653); FixKerning's help is two lines.
- [Graphics] BoldText (default Off, On on Android for a phone's small screen; live, independent of FixKerning;
  MHGU_BOLD_TEXT=0|1): the glyph quad writers
  (0xc3f8c4, 0xc55524, 0xea757c: obj, list, glyph node) draw the whole cell but take the texture from half a texel
  inside each edge (list +0x38), so every letter is stretched about one font pixel each way: bolder, wider, 4% taller
  ('l' 25% wider, 'e' 8%; measured in the vertex dump: 'o' texels 926.5-938.5 over a 13-texel quad). Off moves the quad
  in by the inset for the write (hooks, node put back after): letters at true size, thinner and crisper. The user's
  side by side (Equipment Box, 1080p): better, but the stretched one reads more easily for some, so it stays an option
  ("Bold text"; its help names dyslexia).

## The village walk's lurch: [Graphics] FixWalkCycle (2026-12-05)

- Walking in the village, the hunter, and the camera that follows them, lurched forward once every stride (every 1.23 s
  of game time, at any frame rate). The cause is the game's data: the root motion of lco_3 motion 2
  (player\mot\co\lco_3 in arc/player/lobby/com.arc, codec 4) moves the hunter 2.73 units a frame until frame 103 of
  the loop (36..110), then 2.87 3.15 4.71 3.89 2.56 2.56 2.38: the keys from frame 103 to 109 are dense and uneven.
  Player snapshots (the hunter's +0x40 at every update) matched the decoded keys to 0.05.
- runtime/hle/walkcycle.c fixes it in memory as the game loads a motion list (rMotionList::load 0xd49e78, after the
  file's offsets are made pointers): only a root track whose 30 keys and bounds hash (FNV-1a) to the game's data is
  changed, and the result must hash to the data that was tested, or the keys are put back. The keys at frames 103-107
  and 109 go onto the straight line between the keys at frames 96 and 110, which are kept: 2.95 units a frame to the
  loop's end, the loop's displacement (212.3) and so the walking speed unchanged, the same keys and bytes. A mod that
  changes the walk is left as it is. (The first version, PR #532, wrote the fixed entry to cache/datafix as a partial
  archive under the mods at start; the in-memory one gives the same keys, checked against that version's tested file
  hash, with no files and no RomFS layer.)
- [Graphics] FixWalkCycle (default On, in the settings menu's Graphics tab, after a restart; MHGU_FIX_WALK=0/1
  overrides it).
- Checked in the game: no lurch left in 600 updates (16 before). A scan of every motion in lobby/com.arc found no other
  root track like it. Not checked: other regions' or versions' data (a different hash leaves the track as it is).

## 5.1 surround output: [Audio] Output (2026-11-14)

- MHGU always mixes in 5.1: its device sink has six inputs (FL FR FC LFE BL BR, the final mix's buffers 0-5) and it
  never asks IAudioDevice for the channel count (only cmds 4, 7, 10) or set:sys for the TV sound mode. Measured per
  channel over 5 s in quest 101: center about as loud as the fronts, rears ~30-60 with peaks ~300 when a sound is
  behind, LFE always 0 (the game sends no bass to it). Before, audio.c folded it to stereo and opened a 2-channel stream.
- [Audio] Output = Stereo (default, the same fold as before: center and rears -3 dB, LFE -12 dB) or 5.1 (aliases
  Surround, "5.1 surround"); settings menu Graphics & Audio > Output, live: the audio thread reopens the SDL stream when
  the saved value changes (open_stream / pacing in renderer_tick; the queue levels are in sample frames now). SDL's 5.1
  order is the sink's, so 5.1 is passed as it is; SDL converts to the device (a stereo device: SDL folds it down; 7.1:
  SDL_Convert51To71 puts the six on their speakers and leaves the sides silent). The game has no more than 5.1, so
  that's all the port sends: a 7.1 upmix is left to the system / receiver (decided 2026-11-14). The log says "[audren] output 5.1; device ... N channels".
- MHGU_AUDIO_WAV writes WAVE_FORMAT_EXTENSIBLE float with the channel mask, in the Output it was opened with (6 tracks
  in Audacity for 5.1).
- Checked here (stereo device): both modes into quest 101, no underruns; the 5.1 dump's channels as measured above;
  Stereo -> 5.1 and 5.1 -> Stereo through the menu with Save, reopened, no underruns. Not yet heard on real surround
  speakers (the user's other PC, before release). Without speakers: the WAV dump, or Windows Sonic for Headphones
  (the device then reports 7.1 and SDL places the 5.1 on it).

## Anisotropic filtering: [Graphics] AnisotropicFiltering (2026-11-16)

- What GU does (MHGU_SAMPLER_LOG=1, title screen then quest 101): the game makes ~14 samplers; one (LINEAR_MIPMAP_LINEAR,
  repeat) asks for 16x, every other one 1x (plain trilinear). The 16x one is the terrain's: the debug control "af 0"
  (no anisotropy at all, not even the game's) blurs the ground in quest 101, so vanilla already has 16x on the ground.
- AnisotropicFiltering = Off (the game's own), 2x, 4x, 8x, 16x (aliases Anisotropy, AF; env MHGU_AF): textures.c
  sampler_aniso raises, never lowers, the game's value on mipmapped samplers with a linear min filter (3 / 5), not on
  depth compares or point-sampled ones, within maxSamplerAnisotropy (1 without the samplerAnisotropy feature: the game's
  16x was passed to Vulkan unchecked before). Live: vk_sampler keys VkSamplers by desc + anisotropy + FSR LOD bias, so a
  change picks other samplers (created once, reused; never destroyed). Settings menu Graphics & Audio > Anisotropic filtering.
- Checked here: control "af 16" turned the four 1x trilinear samplers in quest 101 into 16x, "af 1" took the cached ones
  back; at 16x the camp view looked the same as Off (the ground was already 16x). Not measured: GPU cost on the R9.
- Only on depth-tested draws (2026-11-17): the loading screen's backdrop showed light vertical seams where its tiles
  meet, flickering as they scroll (reported at the tile line about a quarter in from the left). The tiles come from one
  1024x1024 mipmapped atlas through the game's trilinear repeat sampler, slightly minified, and the setting made it 16x.
  exec.c draw_aniso: a draw without a depth test (HUD, menus, loading screen) keeps the game's own anisotropy; the same
  sampler still gets the setting on 3D draws (MHGU_SAMPLER_LOG: "used 1" in the loading screen, "used 16" in town).
  Checked with frames shot every 0.12 s at 16x: before, 3 of 5 loading frames had a seam; after, 0 of 16.

## Pause/Suspend: [Controls] PauseKey (2026-11-22)

- runtime/pause.c: the key (Pause by default; Esc and Enter also resume) holds the game's render thread in
  nvnQueuePresentTexture after its present. The main thread then waits for it within a frame: a player-update fntrace
  sent while paused fired only after the resume. The held thread presents the same image again at 60 Hz and builds the
  overlay's frames itself (overlay_frame with its cpu), so the F1 menu and Forge's work meanwhile; the plugins'
  forge_onNvnRender is not called for those (they would draw into the image again). PAUSED over a dimmed picture:
  overlay.cpp draw_paused, on ImGui's background list (under the menus).
- The guest's clock stops: rt_ticks reads pause_clock_ns (a seqlock over the paused time; now is read inside it, so a
  time is never earlier than the stop). Checked: the game's frame step (Forge's dt, app +0x68) was 0.25 right after a
  5.4 s pause at 240 fps. The audio mixer renders nothing while held (voices keep their place; the game's audio thread
  still gets its events): the mixer's frame counter did not advance over a 6.9 s pause in quest 101.
- Refused (a notice says why): ldn_offline false - a network in any state past Initialize, and for 15 s after one
  closes, since Hunter Search closes its network for each scan and opens it again - or fs_writing (files open for
  writing, a save mount with uncommitted changes, a commit and its backup). Checked: refused with Hunter Search on (12
  presses over 24 s), allowed 16 s after turning it off; a press during Quit Game's save was refused, the next one after
  it paused. Not checked: in an online Hub (same ldn state check), a movie, an area load.
- Settings: the Pause/Suspend row in Keybinds and in Game actions' Keys (capture view CAPTURE_PAUSE = -2; Esc, Enter,
  mouse buttons and the recomp's keys refused), shown on the keyboard drawing, red when the chat key or a keybind has
  the same key. Forge's setKeybind refuses it as it does the chat key. Not on a controller (by design).
- tests/test_settings_panel.cpp stops at its "fps" focus assertion; it does so on HEAD before this change too.

## Android: CPU and GPU work not overlapping on an Adreno 725 (issue #444, 2026-11-22; workaround 2026-11-24)

- Report: POCO F5 (Turnip fork PurpleVK on KGSL), 37.7 fps in the village while the GPU is 69% busy and the submitting
  thread waits in the GPU fence wait 67% of the time. CPU clocks barely change the frame rate.
- Measured here (scratch-subs rig, town, MHGU_VK_STATS plus temporary counters, since removed): the game makes 2
  submissions a frame (its command list, then our present), so the 8-slot submission ring (exec.c SUBS) is 4 frames
  deep and never waited. Its one nvnSyncWait a frame comes right after submitting frame N and waits for frame N-1's
  present submission: one frame of overlap, as on the Switch. With a temporary CPU spin and GPU buffer fills in
  backend_execute, 10 ms CPU + 11 ms GPU ran at 89 fps (11 ms alone: 89), and 6 ms + ~17 ms at 58.7 fps at the 60
  cap: frame time is max(CPU, GPU) here, and no snapping to 30 fps. A thread blocked 67% in the fence wait is also
  what an overlapped GPU-bound frame looks like. What doesn't fit is the 31% of the phone's GPU time that is idle.
- Mesa's Turnip on KGSL emulates timeline semaphores, which puts its queue in deferred submit mode; deferral only
  holds submissions that wait on a timeline, and ours wait on nothing but the acquire semaphore, so nothing there
  explains it either (read, not run).
- MHGU_CONTROL `gpuprof` now covers two frames and every submission: a top-of-pipe timestamp where each main command
  buffer begins ("GPU idle: waiting for this submission", shown when it's 0.5 µs or more), the end of each submission
  and of the present's, per-frame "GPU busy / idle", and the CPU's submit times and its GPU waits in that time.
  Frame 2's idle time before the game's work is the number that says whether the CPU keeps the GPU fed; idle before
  the present submission points at the acquire semaphore (the display) instead. At the 60 cap on the desktop: 15.4 ms
  idle before the game's work, as expected for 1.1 ms of GPU work. Next: that output from the reporter's phone.
- Cause (the reporter, 2026-11-23, frame-pointer simpleperf on 0.18.3): a Turnip driver bug. On KGSL, Turnip emulates
  timeline semaphores, and vkGetSemaphoreCounterValue checks each pending point with a 0 timeout, which the kernel
  takes as "wait forever" until Mesa e984ef29 (26.3.0). PurpleVK 26.3.0-devel (git-62ac221a33) lacks it, and so do the
  newest public purple-turnip (T30) and AdrenoToolsDrivers (v26.0.0 R8). Our vk_collect_dead check after each
  submission waited there for the GPU: 66% of the submitting thread. With a Turnip that has the fix: 59.8-60.0 fps
  at 2400x1080 (35.3 before), CPU game submit -> present submit 0.3 ms (19.7), kgsl busy 95%.
- Workaround (g_vk.no_poll, exec.c "No status polls"): on Turnip on Android (driverID MESA_TURNIP), or with
  MHGU_VK_NO_POLL=1, no completion check reaches the driver. Fences per submission (the Vulkan 1.1 path), and a
  thread waits for them in order and moves fence_done; vk_completed_seq only reads it. Not the timeline: Mesa's
  vkWaitSemaphores checks every pending point the same way before it waits (read in vk_sync_timeline.c, not run),
  and vkGetFenceStatus does too. Checked on the desktop with MHGU_VK_NO_POLL=1: town at 60 (gpuprof as before), a hunt
  at 240 fps with memory flat over a minute (the transient memory and dead objects are freed). Not checked: a phone
  with the old driver (the reporter can), the game's own quit with the thread waiting (it exits by _exit after
  vkDeviceWaitIdle; the thread doesn't wait once vk_exiting).
- PurpleVK's timestampPeriod is 33.11 ns where its counter runs at 19.2 MHz (52.08 ns): gpuprof reads 1.57x too low
  there. A driver bug; nothing for us to do.
- FSR 3.1 fails with -7 on both drivers (FFX_VK_PORTABLE_ERROR_BACKEND: every FidelityFX code the wrapper doesn't
  list). Now logged: each FFX_ERROR_BACKEND_API_ERROR's file:line (third_party/fsr-vulkan/src/ffx_error_site.hpp, a
  macro over the enum value, -include'd into every FSR C++ source), the raw FidelityFX code, a pass shader whose
  resources couldn't be reflected, and FidelityFX's own messages (MHGU_FSR_DEBUG=1), which went to stderr with
  fwprintf before and so never reached log.txt or logcat. The Makefile now rebuilds the FSR C++ objects when those
  forced headers change (header dependencies aren't tracked). Next: that log from the reporter.

## Steam Deck: terrain flickering black in Deserted Island area 6 (issue #232, fixed 2026-11-25, again 2026-12-05)

- Symptom (RADV only: Steam Deck, Mesa 26.0.0-devel VANGOGH): terrain and its decals, sometimes parts of monsters,
  flicker black for a frame, two or three times every few seconds. Either a square around the hunter or everything but
  that square: one shadow cascade at a time. Needs shadow casters at ground level: small monsters in the area (it
  stopped when they died), and more of it once area 6's breakable rock has sunk into the ground. It keeps going on the
  pause screen. Repro: MHGU_QUICKHUNT=837 (The Way of the Nargacuga, Village high rank) MHGU_START_AREA=6, no monster
  debug options (MHGU_SUMMON pins the hunter in place).
- Debugged live on the user's Deck over SSH (the game started by `systemd-run --user` with a scratch MHGU_HOME and save,
  driven through MHGU_CONTROL). Screenshots, bursts (up to 300 frames) and pass dumps never caught it.
- Ruled out on the Deck: fast clears, DCC and HiZ (RADV_DEBUG=nofastclears / nohiz; early runs without them looked
  clean only because the rock wasn't broken yet), colour and depth clears done as draws, zeroing of new images, FXAA,
  FMZ (0 x Inf) on every fragment-shader multiply, the depth bias representation alone (D24 steps for decals vs. the
  default for the terrain, PR 235), and waiting for the GPU after each frame or each submission.
- RADV_DEBUG=syncshaders (idle after every draw) hid it: a race between draws inside one render pass, where the port
  puts no barriers. Bisected with temporary barrier modes, toggled live in the same flickering pause screen: a new
  pass (full barrier) before every draw hid it; before only the draws that sample rendered textures didn't; only in
  depth-only passes did, only in colour passes didn't; only where the polygon offset or polygon state (st.poly:
  offset enable, culling, winding) differs from the draw before did, and in depth-only passes alone too. Sending all
  pipeline and dynamic state again at those draws without a barrier didn't. Each result checked by switching back.
  Likely a RADV bug: depth bias changes between draws of a depth-only pass (the shadow cascades, the depth pre-pass)
  should not need a barrier.
- Workaround (g_vk.bias_sync, device.c / exec.c draw): on RADV (driverID MESA_RADV), in a depth-only pass, a draw whose
  polygon offset or polygon state differs from the draw before starts a new render pass behind a full barrier.
  MHGU_VK_BIAS_SYNC=1 / 0 turns it on / off on any driver. Cost on the Deck (paused in area 6, gpuprof): GPU busy
  5.34 -> 5.92 ms a frame, 60 fps unchanged. Off on the R9 (AMD's Windows driver). Checked on the Deck: rock broken,
  small monsters around, the pause screen: no flicker.
- Still there in 0.20.3 - 0.21.4 (2026-12-05), with the workaround on: reports from Deserted Island harvest tours (Hub
  10201 on an LCD Deck with Mesa 26.1.99; on the user's Deck in area 6 after a while, no rock needed). Repro now:
  MHGU_QUICKHUNT=822 (Harvest Tour: Deserted Island, Village high rank) MHGU_START_AREA=6, pause where it flickers.
  Bisected live again (MHGU_CONTROL "biassync" modes, temporary): a barrier before every draw and clear of a depth-only
  pass hid it; the 0.20.3 rule didn't (switching back brought it straight back); adding depth / stencil state changes
  didn't; adding program changes (st.program differs from the draw before) did. RADV_DEBUG=nobinning didn't (this
  Mesa has no switch for out-of-order rasterization). So the workaround now also starts a new pass where a depth-only
  pass's program changes. Cost (paused, gpuprof, 3D at 1920x1080): GPU busy 15.0 -> 15.75 ms a frame.

## Switch 2 controllers on Windows: SDL3 built with libusb (2026-11-26)

- Reported (0.18.3, Windows 11): a Switch 2 Pro Controller (057e:2069) over USB never shows up, no `[input] gamepad`
  line. SDL's Switch 2 driver (SDL_hidapi_switch2.c) must send an init sequence over the bulk endpoints of USB
  interface 1 before the controller reports anything, and does that through libusb; the Switch 2 controllers are on
  SDL's libusb list (SDL_hidapi.c SDL_libusb_required), so without libusb they're skipped altogether. MSYS2's SDL3.dll
  is built without it (no `SDL_HIDAPI_LIBUSB` string in it). Steam Input was the workaround.
- The Windows build now makes SDL 3.4.18 from third_party/ like Linux and Android, as SDL3.dll (cmake, SDL3_CONF), with
  libusb loaded at run time (SDL_LIBUSB_DYNAMIC "libusb-1.0.dll"); SDL3_NEED checks HIDAPI_LIBUSB(_SHARED) on both
  desktops. bundle_dlls.py takes our SDL3.dll (--own) and MSYS2's libusb-1.0.dll (--load: not in any import table),
  LGPL-2.1, in licenses/README.txt's written offer. libiconv-2.dll is gone (only MSYS2's SDL3 imported it). New build
  needs: mingw-w64-ucrt-x86_64-cmake and -libusb; `SDL3=system` links MSYS2's SDL3.dll as before.
- The Linux release already had libusb (Arch's libusb found by SDL's configure); it needs read/write access to the
  device under /dev/bus/usb (udev rules such as Steam's).
- Only devices on that libusb list are opened through libusb (the whitelist is on by default where a platform HID
  backend exists); every other controller goes through SDL's usual Windows paths. Bluetooth Switch 2 is still a stub in
  SDL 3.4.18. Checked: the game starts and loads libusb-1.0.dll and the new SDL3.dll; no Switch 2 controller here, so
  the controller itself is untested.

## Stick dead zones: [Controls] LeftStickDeadzone / RightStickDeadzone (2026-12-02)

- The game itself ignores either stick below about 39% tilt: a round dead zone, the same on both sticks (the camera
  measured 2026-10-23; the left stick 2026-12-02 with scripted tilts in Bherna: the hunter stands at 39.0% and walks at
  39.3%, diagonals the same, so the threshold is about 12800 of 32767). Before this the port added a fixed 9%-per-axis
  dead zone under it, which mattered only as a pull onto the straight directions; the felt dead zone was the game's 39%.
- Now each stick has a round dead zone of the settings (percent, 0-90, default 39 = the game's own, live at Save):
  below it the stick is centred, from it the tilt is rescaled to start just past the game's dead zone (0.395) and
  reach full tilt with the stick (host_input.c stick_deadzone). The old per-axis dead zone is gone. Keyboard movement,
  the mouse's right stick and scripted sticks don't go through it (`STICK_UP@30` in MHGU_INPUT / the control file now
  tilts a scripted stick 30%).
- Checked with the control file's virtual pad, LeftStickDeadzone = 15: the hunter stands at 14% and walks at 16%, 30%
  and full tilt. Not checked: a real controller, the right stick in a hunt (same function), menus (they see the
  rescaled stick, so a stick direction counts at a smaller tilt when the setting is lowered).

## Controller picker: [Controls] Controller (2026-12-02)

- Asked for by players running two copies of the game on one computer (separate install folders, so separate inis),
  a controller each: every copy opened every controller and followed the one a button was last pressed on, and with
  BackgroundInput both windows took both controllers. MHGU_PAD (part of the name, or vendor:product) can't tell two of
  one model apart.
- Controls tab, first row: Automatic (as before, the default), each connected controller (two of one name numbered
  "(1)", "(2)" in the order they connected), the saved one marked "(not connected)" while it isn't, and "Press a button
  on it": the next press on any controller (View::PadPick; Esc / Cancel leaves it) picks that one, the press swallowed.
  Live at Save. With one chosen only it is read: other controllers' presses neither take over nor count as the
  controller being used (prompts, menu pointer), and while it isn't connected none is read (keyboard and F1 still work).
- Value: "<vendor>:<product> <key> <name>" (host_input.c pad_value), compared on vendor:product and key: s<hash> of the
  serial number (most Bluetooth / HIDAPI controllers), else p<hash> of the device path (stays while it is in the same
  USB port), else n<k>, the k-th of that model and name in connection order. No fallback to "the same model": with two
  of one model that would take the other window's controller. MHGU_PAD still decides which controllers are opened.
- Steam Input's virtual controllers have no serial: they are told apart by path or order.
- Tested with two identical SDL virtual controllers (control file `vpad` + `vpad same`, new): the menu lists both,
  "Press a button on it" with the second picked "1234:0001 n2", after Save the first one's stick and buttons do nothing
  and the second moves the hunter; after a restart the first is "not the one chosen" and the second is matched again.
  Not tested: real controllers (serial / path keys), two game windows at once, unplugging the chosen one.

## Reload mods (PR 623, 2026-12-29)

For mod makers: the Mods tab's "Reload mods" reads the running mods again without a restart (forge.c reload_plugins, on the
game's thread after an update; mod_reload.c, mods.c mods_reload_patches, romfs.c romfs_reload). Refused in any network
and with Hunter Search (ldn_offline, as Pause/Suspend) and while the game saves; asked again right before it runs.
- Files: after the first reload the game's nn::fs opens of app:/ read the host files of a new tree. What is loaded stays
  until its screen or area loads again. Only the mods the game started with; a mod turned on waits for a restart.
- Code patches: put back and applied again, at the sites patched at the start only. Data patches need a restart.
- Forge plugins: one whose file changed gets its hooks, patches, sockets and files undone and the new file loaded and
  started. forge_onUnload (the port's own, optional; not 0: refused) runs first; without it a plugin holding memory needs
  a restart. log.txt says "restart needed" and why.
- A plugin that exports a function ending in _on_register, before or after the change, needs a restart (PR 624): library mods
  (Purple-lib's purplelib_on_register, WishFinder's wishfinder_on_register) find it by name, call it once and may keep
  pointers into the plugin. A new library's callback should be named <library>_on_register: under another name it is missed.
- The lists of what a plugin made (reload_hooks, patch_notes, reload_sockets) never refuse the plugin anything: with one
  full, that plugin needs a restart to change. As merged, the 257th forge_patch_create of a normal game did nothing.
- The open menu's Cheats tab follows the cheats folder read again (cheats_version), by file and name.

Checked in game: a plugin swapped four times with 300 to 400 patches and a hook, files added / changed / deleted, refused in a
hub and with Hunter Search. Not checked: during a quest, changed exefs patches, Linux, Android.

## Forge plugin limit: 256 (PR 613, 2026-12-29)

At most 256 plugins (rt.h MAX_PLUGINS; was 126, and 510 as PR 613 was merged): what Eden loads. Ryujinx and the console
stop at 64 loaded modules, so a bigger set of plugins does not fully load there. The ones past the limit are skipped, and
log.txt names them.
- MAX_MODULES is larger than the plugins need: a reloaded plugin keeps its older copy, and the new file loads into a free slot.
- The kernel's region table (kernel.c MAX_REGIONS) has to be 2048: 256 plugins take about 800 regions in town and in a quest,
  1308 once all of them were reloaded. A reload used to add a region every time; a slot used again no longer does.
- Fixed with it: the plugins' malloc count kept the module's number in a byte, so from number 256 on (the 255th plugin) what
  a plugin freed was taken off another one, and log.txt warned of 10 MB held by a plugin that held 4 KB.
- The Forge menu's Loaded Plugins list named only the first 16 (the overlay's own array; the others loaded and ran). It now
  holds MAX_PLUGINS, which moved to forge.h for it.

Checked on Windows with 258 small test plugins: 256 loaded and 2 skipped, in town and in quest 101, all 256 reloaded eight
times in a row in town. Not checked: that many real plugins with their hooks, Linux, Android.

## Forge menu scale: [Application] ForgeMenuScale (issue #607, 2026-12-26)

- Report: the Forge menu is hard to read on a 4K screen, and Forge's config.ini had a font size. Not a scaling bug: the
  overlay is 12 px at 720 lines and grows with the window (36 px at 2160), so it takes the same share of a 4K picture as
  of a 1080p one. It was small everywhere, and only the settings menu had a scale (MenuScale). A mod's own
  nativeNX/forge/config.ini [menu] font_size is still read, and still sizes every overlay text.
- ForgeMenuScale, 50 to 300 percent (default 100), Forge menu scale in the settings' Mods tab, live as it is set. It scales
  the Forge window alone: text, spacing, the plugins' settings in it, and the window's size (kept inside the screen).
  overlay.cpp forge_scale_begin / _end swap the ImGui style around that window; what a plugin writes to the style meanwhile
  stays. Not scaled: what plugins draw over the game (forge_onImGuiFreeRender, placed to the game's picture), and widths a
  plugin gives in pixels.
- Checked in hidden windows made 3840x2160 (SetWindowPos past the desktop's size): 100% is as before, 50 / 200 / 300 with
  Damage Numbers' and Key Quest Markers' settings, and changed live from the Mods tab and back.

## Forge menu key: [Controls] ForgeMenuKey (issue #519, 2026-12-03)

- Report: the Forge menu opened only on the Insert key's scancode; keyboards without an Insert key reach Insert as
  Numpad 0 with Num Lock off, which SDL reports as SDL_SCANCODE_KP_0 (its keycode stays SDLK_KP_0: SDL's hide_numpad
  keycode option is off by default), so the menu never opened.
- Now a setting like ChatKey / PauseKey: [Controls] ForgeMenuKey (default Insert, "" none: the Mods tab's Open the Forge
  menu row still opens it), live (config_live_forge_key), a Forge menu row in Keybinds and in Game actions' Keys
  (CAPTURE_FORGE = -3, BV_KEY_FORGE = 997; the recomp's own keys refused). Insert left keymap.h's key_reserved list:
  key_use marks a keybind on the Forge key red, forge_input_setKeybind refuses it, getKeyPressed doesn't report it.
- overlay.cpp is_menu_key: the scancode, or with Num Lock off (SDL_KMOD_NUM clear: SDL tracks it on Windows, X11 and
  Wayland) the keypad key standing for it (KP_0 Insert, KP_PERIOD Delete, KP_7 Home, KP_1 End, KP_9/KP_3 Page Up/Down,
  KP_8/2/4/6 arrows).
- Forge's own config.ini [menu] key is no longer used (logged when a mod's file sets one other than Insert); its
  [log] level and font_size still are.
- Checked (hidden boots, control sdlkey; it now takes num+ for Num Lock on and '_' for a space): Insert opens and
  closes; Keypad_0 does too; num+Keypad_0 does nothing; with ForgeMenuKey = Home, Insert and Keypad_0 do nothing, Home
  and Keypad_7 open it, num+Keypad_7 doesn't; with "" nothing opens it. tests/test_settings_panel.cpp: F12 refused,
  Home saved live, Reset keybinds back to Insert. Not checked on a real keyboard without an Insert key.

## Camera keys: CameraLeft / Right / Up / Down game actions (2026-12-10)

- Players asked for the camera on the arrow keys; only some of the game's Control Types turn it with the D-pad. Four
  hunt actions with no default and no button (runtime/actions.c, own rows in the Simple layout). While one is held,
  `runtime/hle/mousecam.c` turns the hunt camera's angles in the same place the mouse does (`take_turn`, so aiming too),
  at `[Controls] CameraKeySpeed` degrees a second (settings menu Controls tab, default 165, live at Save), up / down at
  3/8 of it: the right stick at full tilt measured 166 / 62 degrees a second. Directions as the mouse and stick, with the
  game's invert options. docs/GAME-ACTIONS.md has the details.
- Checked (scratch-cam, testsave/save_0, quest 101, 240 fps): `act CameraRight 240` turned the yaw 120 degrees at speed
  120, each key the same way as that stick direction; K / I bound in [Actions.Kbm] turned 170 and 64 degrees in ~1 s at
  165. Not checked: aiming, the Prowler, a controller button bound to them, a real player's arrow keys.

## Compatibility mode: [Graphics] CompatibilityMode (issue #541, 2026-12-10)

- "vkQueueSubmit failed: -4" (VK_ERROR_DEVICE_LOST) keeps coming from Intel UHD drivers and nowhere else: #502 (UHD 630,
  house doors), #535 (Ice Lake UHD, entering the village), #541 (UHD 630, sending four Hunters for Hire). None of them
  happens on NVIDIA or AMD here, and validation is clean. A setting lets players try the safer paths themselves.
- [Graphics] CompatibilityMode (default Off; settings menu, Graphics tab, after a restart; MHGU_COMPAT=0/1 overrides it).
  On, runtime/nvn/vulkan/device.c (vk_compat) leaves off what has a fallback of its own already: native ASTC (decoded on
  the CPU, textures.c), VK_EXT_custom_border_color (the nearest standard colour), timeline semaphores (a fence per
  submission, the Vulkan 1.1 devices' path); and takes VK_EXT_robustness2's robustBufferAccess2 / robustImageAccess2
  where the GPU has them (reads past a buffer's or image's end give zeros). The log says which:
  `[vk] compatibility mode: native ASTC off, custom border colours off, fences for submissions, robustness2 ...`.
- To find which part a driver needs, each has a variable that wins over the setting (1 on, 0 off): MHGU_VK_NO_ASTC,
  MHGU_VK_NO_CUSTOM_BORDER, MHGU_VK_FENCES, MHGU_VK_ROBUST2. Left out: the instancing divisor fallback (it changes
  what is drawn). Later crash-only workarounds of this kind belong in vk_compat too.
- Checked (scratch-compat, testsave/save_0, RTX 5070 Ti): on through MHGU_COMPAT=1 and through the ini, the Airship
  under validation with no errors, the picture the same as with it off. Not checked: an Intel GPU (none here), and
  whether it helps #541; a title -> town -> hunt run made no ASTC textures (BC only), so that part may never matter.
- No 64-bit integers in shaders (issue #535: an Ice Lake UHD with no shaderInt64, device lost entering the village).
  The translator wrote `uint64_t` for IADD32I / IADD3 carries, SHF funnel shifts and LDG / STG addresses, and the
  int64 extension went into every shader's prelude whether the GPU has shaderInt64 or not (36 vertex shaders in a
  full cache use it, all for carries). With maxwell_no_int64 (part of the mode; MHGU_VK_NO_INT64=1 / 0 alone) those
  are done in 32-bit words: uaddCarry chains (the carry out is the carries' sum's low bit, as bit 0 of the high word
  was), shf_r / shf_l helpers in the prelude, and for global memory the address's high word kept apart (`gaH`; the
  heap's base + size fit in 32 bits, so `ga < size` with a zero high word is the same test). The int64 extension line
  is left out and shaderInt64 is not enabled. The programs get cache keys of their own (exec.c prog_content_key), so
  turning the mode on or off translates once more but keeps both sets in programs.bin.
- Checked (2026-12-10, RTX 5070 Ti): 200,000 random cases of each formula against the 64-bit forms, 0 differences;
  the 29 converted programs in a town run's cache compile with glslc and pass spirv-val with no Int64 capability; a
  hand-written LDG / SHF shader in the emitted form compiles; a town run with MHGU_VK_NO_INT64=1 under validation
  showed nothing new, 0 prewarm failures. Not checked: a scene that draws one of the converted shaders (the town
  draws none of them, with the mode off either), a real LDG / STG shader, an Intel GPU.
- The 32-bit shaders without the setting (2026-12-16): a GPU without shaderInt64 gets them with Compatibility mode off
  too, after a second Ice Lake report (i3-1005G1, 0.22.4, no mods, default settings: device lost 2.8 s into Bherna). The
  64-bit ones aren't valid Vulkan there. The log says `[vk] no shaderInt64: shaders in 32-bit integers`, not the
  "compatibility mode" line (that one still means the setting, or one of its variables). MHGU_VK_NO_INT64=0 still wins;
  MHGU_VK_FAKE_NO_INT64=1 acts as if the GPU had no shaderInt64. The translator's sources are unchanged, so only those
  GPUs translate their programs again (once).
- Checked (RTX 5070 Ti, faked, an empty cache, validation on): title -> Airship with the same picture, prewarm 0
  failed, the shipped pipeline list all met; none of the 5818 cached programs has a 64-bit integer, the 22 vertex
  shaders with the 32-bit forms pass spirv-val. The same run with MHGU_VK_NO_INT64=0 (the old way): 7 validation errors
  "Capability Int64 was declared". Not checked: an Intel GPU.
- It does not stop that i3-1005G1's crash: their second log (0.22.4, 1280x720) has the whole mode on, 32-bit shaders
  included, and the device was lost again in Bherna, 6.4 s after it loaded instead of 2.8 s. They say 0.17 was fine (not
  which 0.17.x, nor tried again since). Ruled out: the translator (the same sources from 0.17.9 to 0.22.0, apart from
  log timestamps), shader loops that never end (no shader Bherna drew here has a loop; 2 vertex shaders of all the
  cached ones do), the shader cache (the first crash began with an empty one). Read 0.17.9..0.22.4 of runtime/nvn: no
  change that runs on a Windows PC looks like a GPU hang. Next: the reporter tries releases in between.
- Where the GPU was (2026-12-16, runtime/nvn/vulkan/gpusteps.c): "device lost" only surfaces at a later vkQueueSubmit,
  so the log said nothing about what hung. With Compatibility mode on (MHGU_GPU_STEPS=1 / 0 alone) the GPU writes a
  number into host memory as it gets to each render pass, dispatch, copy and the window picture, and the log then names
  the step it stopped in, the steps around it and a pass's programs (hashes of the game's shader code: ProgRec.chash in
  any cache/programs.bin finds the source), or says that the GPU had finished everything it was given (a driver reset
  from elsewhere, or memory). Also RAM and how much is left, with the mode off too. The writes sit behind the barriers
  that are there anyway, so they add no waiting between steps that could hide a hang.
- Checked (RTX 5070 Ti; MHGU_GPU_LOST_TEST=<frame>,<step> makes a loss up, no real one was tried): the report names the
  step the test stopped in, and "finished everything" for step 0; no new validation messages; GPU time 2.9 ms a frame off,
  3.1 ms on (as much as runs differ). Not checked: a real device loss, and an Intel GPU.

## Steam Deck fixes: [Graphics] SteamDeckFixes (2026-12-18)

- Missing triangles on the Steam Deck (RADV, Van Gogh), with the depth-pass barriers above already in: a triangle in the
  Ruined Pinnacle sky, a dark patch on a rock in Desert area 7. A player's RenderDoc work on the Deck (0.22.0 fork,
  not merged): both are indexed uint16 triangle strips with primitive restart (the sky 99 indices, the rock `k01m01`
  270 indices with 13 restarts) losing coverage at random in full replays of one captured frame; drawing the strips
  apart, or splitting the rock's draw at its last restart, gave the clean picture every time, and so did bypassing
  RADV's NGG culling; turning hierarchical depth off didn't. Their fix matched those two meshes by index hash.
- Instead, the setting turns NGG culling off for the whole game: RADV_DEBUG=nonggc ("disable NGG culling for GFX10 and
  GFX10.3", Mesa's envvars page), added to whatever RADV_DEBUG the player has, before the Vulkan instance is created
  (device.c deck_fixes). MHGU's meshes are light, so the culling saved little. Linux builds only (the menu row and
  the ini key too). Off / On / Auto (default): Auto = on when the DMI identity is a Steam Deck (board_vendor Valve,
  product_name Jupiter or Galileo). MHGU_DECK_FIXES=0|1|2 overrides it. A restart; the log says "[vk] Steam Deck
  fixes: ...". Other drivers ignore the variable.
- Not checked on a Deck yet (no Deck here): that it hides the sky and rock triangles, its GPU cost, and whether the
  shadow flicker (bias_sync above) goes with it too, which would let those barriers go (MHGU_VK_BIAS_SYNC=0 to try).

## Stick camera smoothing: [Controls] StickCameraSmoothing (2026-12-11, issue #443)

- Controller players found the hunt camera floaty. The right stick handler (0x2255cc) only moves the camera's heading
  (+0x9e8 / +0x9ec); the camera update (0x225308) eases the angles it is at (+0x9e0 / +0x9e4) toward it with 0x21c3cc,
  a share of the gap times the frame time. Mouse look and the camera keys already skip that (mousecam.c).
  `StickCameraSmoothing = Off` (settings menu Controls tab, default On, live at Save) adds the handler's turn to the
  eased angles too, after it runs (mousecam.c stick_unsmoothed); not while the aim camera has the camera. Only the turn
  is applied, so a gap the camera was already easing through (the L reset) still eases.
- Checked (scratch-cam seq_smooth*.sh, testsave/save_0, quest 101, 240 fps, hidden window): right stick held 2 s, On
  the eased yaw trails the heading by 0xF42 units (21 degrees) and settles ~0.6 s after release; Off they are equal
  every sample and it stops on release. Off, the stick's pitch matches too, and L's reset behind the hunter still eases.
  Host tests pass. Not checked: a real controller, aiming / walking while aimed, the Prowler, the D-pad camera of the
  Control Types that have one (the same handler), Android.

## NEON two-register misc group: interpreter, JIT and lifter (2026-12-12)

- A Forge plugin built with plain clang `-O2 -mcpu=cortex-a57` stopped the port at a Hunter Art (exit 20: `interp:
  unsupported neon 2misc (f3f90460 ...)`): clang's auto-vectorizer made `VCGT.F32 q8, q8, #0` out of a loop over 32
  floats. The decoder (interp.c, and the same in tools/neon.py) read the A = 01 operation from bits 10:7, which hold
  the F (float) bit too, so every float compare with zero, VABS.F32 and VNEG.F32 fell through to "unsupported". The
  group's gate also took bits 11:8 = 10xx, which is VTBL / VTBX: a 4-register VTBL failed to lift (the sdk's
  0x2658778) and a shorter one would have run as a 2misc op; VQMOVN ran as VMOVN (no saturation).
- The group now lives in runtime/neon.c `neon_2misc` (the interpreter's two_misc calls it, so the JIT does too) with
  what was missing: VPADDL / VPADAL, VCLS / VCLZ, VQABS / VQNEG, VSWP, VQMOVN / VQMOVUN, VSHLL #size, VCVT f16 <-> f32,
  and ARMv8 VRINTN / X / A / Z / M / P and VCVTA / N / P / M. The lifter keeps its inline forms and calls neon_2misc for
  the rest. Still unsupported: SHA1H / SHA1SU1 / SHA256SU0, VRECPE / VRSQRTE on integers, half-precision lanes.
- make gen changes two sdk functions (0x2658778's VTBL, 0x27225a0's VCGE.F32 #0, both rt_udf before); main is
  unchanged. A release needs make gen.
- Checked: tools/test_lift.py `--neon-misc` (new: every 2misc encoding Capstone accepts, in place and between
  registers, plus VTBL / VTBX of each length, on a fixed state of special floats and 8 random ones, against Unicorn):
  374 words, 0 failing as lifted C, --interp, --interp-ops and --jit. The usual 6000-instruction runs on main and sdk
  (lifted, --interp-ops, --jit): 0 failing. test_harness.c had lost two stubs and the interpreter modes jit_mem.c
  (interp.c holds the JIT now); both fixed. Not checked: the plugin itself rebuilt with vectorization, AArch64 JIT
  (it calls the same C), a phone.

## NEON three registers of different lengths: interpreter, JIT and lifter (2026-12-23)

- A Forge plugin whose loops clang had vectorized stopped the port (exit 20: `interp: unsupported neon 3diff (f2e001a2
  ...)`, VADDW.S32 q8, q8, d18): the interpreter and the lifter had only VMLAL / VMLSL / VMULL of the group.
- The whole group (ARM ARM A7.4.2) now lives in runtime/neon.c `neon_3diff`, called by the interpreter and so by both
  JITs, which translate no NEON themselves: added VADDL / VADDW, VSUBL / VSUBW, V{R}ADDHN, V{R}SUBHN, VABAL, VABDL,
  VQDMLAL / VQDMLSL / VQDMULL (FPSCR.QC) and VMULL.P8 / P64. UNDEFINED encodings (odd Q registers, U = 1 or 8-bit
  VQDM*, U = 1 or 16-bit VMULL.P, operation 15) still stop the port. The lifter keeps the three it had inline (all the
  game uses: 21 in sdk, none in main), calls neon_3diff for the rest and refuses the UNDEFINED ones too.
- The generated code is unchanged (compared), but tools/neon.py is part of GEN_ID: a release wants make gen, and
  neon_rt.h is part of GAMELIB_ID, so the game code library is rebuilt.
- Checked: tools/test_lift.py `--neon-3diff` (new: every operation, U and size with 70 register sets: every overlap,
  odd Q registers, both halves of the file; 6720 words, 4488 UNDEFINED), against Unicorn as lifted C, --interp,
  --interp-ops and --jit: 0 failing. Unicorn runs VQDMULL with U = 1, which Capstone and Arm's encoding refuse; so does
  the port. test_lift.py now compares FPSCR.QC in every mode. tools/test_jit.py `--neon 3diff`: JIT against interpreter
  on x86-64 and AArch64 (qemu), 0 different and the same results on both. The usual runs on main and sdk: 0 failing.
  Not checked: the plugin itself rebuilt with vectorization, a phone.

## NEON same length, by scalar, shift by immediate: the rest of data processing (2026-12-23)

- The same crash waited in the other groups: of 525 sampled forms the interpreter refused 225. They are now whole in
  runtime/neon.c, `neon_3same`, `neon_scalar` and `neon_shift`, called by the interpreter (so the JITs) and by the lifter
  for what it does not inline. Added: VFMA / VFMS, VMAXNM / VMINNM, VACGE / VACGT, VABA, VHSUB, VMUL.P8, 64-bit VQADD /
  VQSUB, VQSHL / VRSHL / VQRSHL, VQDMULH / VQRDMULH, VQDML* / VQDMULL by scalar, VRSHR / VRSRA, VSRI / VSLI, VQSHL{U} by
  immediate, VRSHRN, VQ{R}SHR{U}N, VCVT with fixed point.
- Wrong before, not refused: VSHLL.U32 by 16..31 ran as VTBL (that check ignored bit 4; the lifter's too), VRECPS /
  VRSQRTS of infinity and 0 gave NaN, not 2.0 / 1.5 (vfp.h, so the recompiled code's too), and the lifter's float VMLA /
  VMLS didn't flush the product (results near the smallest float; two in the sdk). 64-bit lanes and 8-bit scalars that
  are UNDEFINED ran; now refused.
- Still refused: SHA1 / SHA256, VRECPE / VRSQRTE on integers, and what the Cortex-A57 has not (half-precision lanes,
  VQRDMLAH / VQRDMLSH).
- make gen: main is unchanged; three sdk files change (21 traps in rounding narrow shifts, the audio codec's by the look
  of it, are now code). A release needs make gen.
- Checked: tools/test_lift.py `--neon-3same` / `--neon-scalar` / `--neon-shift` (new: every encoding on a few register
  sets, 23648 words, 12132 to be refused), against Unicorn as lifted C, --interp, --interp-ops and --jit, several seeds:
  0 failing. tools/test_jit.py `--neon GROUP`: 0 different, same results on x86-64 and AArch64 (qemu). The usual runs on
  main and sdk, `--neon-misc` and `--neon-3diff`: 0 failing.
  Quest 101 plain and with the installed mods, about 50 s
  each: nothing refused. Not checked: a plugin built with vectorization, a phone, AArch64 hardware.

## Out of command memory: what the frame was drawing (issue #537, 2026-12-23)

A frame that fills the game's 20 MB of command memory (cmdbuf.c: 8 MB of extra room, then FATAL) now logs what it was
drawing, as the backtrace only ever shows the game's render thread replaying its draw queue (runtime/nvn/frame_report.c):
    [nvn] that frame: 28.0 MB for 33346 draws. What it was drawing, the most first:
    [nvn]    99.3%  33140 draws  model otomo\mod\ot132\o_helm132, of arc\otomo\mod\132\h.arc: from mod Some Mod
- The frame's records are still in memory: each draw's bytes go to the model whose vertex buffer it uses, else to the
  file of the texture bound first for it. The names come from the game's resource manager, the mods from the RomFS
  (romfs_file_info: which overlays a file is from or was merged from).
- Whose the archive is: a mod's (all of them, for a merged one), the game's own, or "another file, loaded by a plugin"
  when its size isn't that of the file of its name (Skin Loader keeps its skins in the save folder). An archive nested
  in another (map_com\m04 holds shell\st000) counts as that one.
- When: before the FATAL's backtrace, and once a session for the first frame that needed the extra room, as its
  recording ends (drawing that many can fail too: "descriptor pools exhausted" with 300000 draws).
- Not told: who asked for the draws. A plugin that has the game draw one of its own models thousands of times shows up
  as that model, from the game.
- Tested on Windows (quest 205, one draw repeated by a test-only build): both cases, with no mods and with three
  (one archive merged from two), a swapped and a nested archive by poking memory. Not tested: with Skin Loader itself,
  a real runaway mod, Android / Linux in game (the arm64 objects compile).

## Mod lists: link protocol 5 (2026-12-13, uncommitted)

Each game tells the others which mods and cheat codes it runs, so a later change can show them (nothing shows them
yet). Not anti-cheat: a game can send what it likes. PROTO_VERSION 5, PROTO_MIN still 3: the link frames are
unchanged, so 5 plays with 4 and 3 as 4 did with 3 (a station says the host's version, hosts take any hello).
- The list (runtime/net/modlist.c, modlist.h has the bytes): format 1; the mods running (mods_loaded: folder names
  in load order as UTF-8, plat_utf8_path, since Windows gives them in its code page) and the cheats running
  (cheats_running: names, master codes flagged; takes cheats_mu, a rescan rebuilds the list). Counts listed and
  running, so a list cut to fit says so; cut to size, the cheats get up to half the room first. A newer game may add
  bytes after it.
- In the hub (ldn.c "mod lists in the hub"): F_AUX 0xEC, u8 1, 0, 0, u32 the sender's address in the network, the
  list (up to 16 KB). Sent from the friends thread's 1 s tick when the hub's players or the list change (a cheat
  turned on or off, which takes effect at the settings menu's rescan). The host drops a station's list that names
  another address, so nobody speaks for another hunter. Kept per address until the hunter leaves:
  ldn_mod_list_ips / ldn_mod_list_of. Older games pass 0xEC over (every handler checks its magic) and relay it.
- With the listing (server/README.md "Link protocol 5"): HOST carries the host's list after the code (u16 n, cut
  to 1024 bytes); a server that keeps lists ends HOSTED with flags byte 1, and only then does the host send MODS
  (frame 9) when its list changes. LIST / FIND answer HUBS5 to 5 (HUBS4 + each host's list; 24 full entries stay
  under the 64 KB frame). Kept from the last answers per hub (session id + BSSID): ldn_listed_mod_list(netinfo).
- Server default link-pool 3-5. The live server has min-proto 4 and link-pool off: it needs link-pool 4-5 when the
  new server is deployed, before a protocol 5 game is released.
- Tested: server go tests (HUBS5, MODS, sizes, pool), tests/test_modlist.c (make test-modlist), test-cheats
  (cheats_running). In game, two instances with a local server (scratch-modlist: rig.sh / hubflow.sh / list5.py;
  build-modlist holds this runtime, with build/'s game library and data): v5 host with two mods (one named
  "Mod B é") and two cheats + v5 joiner: the hub listed with the list, each game got the other's; a cheat file
  added and the host's F1 menu opened: the joiner got "a new one" and the server's copy changed. v5 host + 0.21
  (protocol 4) joiner and 0.21 host + v5 joiner: listed and joined both ways. Against the live server's build
  (private 3a37c96, link-pool off): the v5 hub listed without a list, no MODS after a cheat change, the listing
  kept, in-hub lists as above; a protocol 4 search saw 0 hubs (the split link-pool 4-5 avoids). Not tested: 3-4
  players, crossplay (no F_AUX there: no lists), Android / Linux builds.

## Next steps
1. Modding tools: decode resident.arc tables (weapon00..14 Base/Level data: record layouts derivable from the game
   code that reads them), monster files per `arc/enemy/emXXX_YY.arc` (`attackdata`, `bodydata`, `dtbase`,
   `dttune`), JSON <-> binary converters, and per-member ARC overrides in the virtual RomFS
   (`mods/<name>/romfs/<arc path>.arc.d/<member>`).
2. Play further (hunts work: Bherna Gal -> quest -> gate left of the balloon) and fix what breaks; shader global
   memory if some effect needs it.
3. A README with build instructions; Linux platform layer (runtime/platform/linux.c). It must also give
   plat_user_dir a home for save data: $XDG_DATA_HOME/MHGURecomp, else ~/.local/share/MHGURecomp (see "Save data").
4. Internet hubs: the hub server and client exist, and the public server runs (see "Internet hubs through a hub
   server"). Left: test across two PCs and real NATs, a hunt, 3-4 players; measure the
   relay's traffic per player; direct UDP by hole punching (relay as fallback); the rest of the security audit
   (vsock.c, emsync.c, hpscale / villagehub aux messages, IPC / fs boundary) before public hubs are advertised:
   docs/research/internet-hubs.md.
5. Android build (arm64, controller only, no touch controls): plan in docs/research/android.md.
6. Draw distance ([Graphics] DrawDistance, 2026-10-28): town NPCs (uLobbyNpc, the 15 people in Bherna) fade in
   within a distance and out beyond it (uLobbyNpc 0x8c2d9c: squared distance to the object at a global +0x54 against
   the table at 0x8c2ef0, 2500^2, or 1800^2 with flag 0x40 of +0x186a; fade value +0x1894, copied to the model's
   alpha +0x158). gen.py PATCHES at the load 0x8c2e34 -> config.c npc_fade_dist2: the factor squared times it, 0 =
   no limit; live (settings menu, Graphics & Audio page). Hunts are untouched (monsters are not uLobbyNpc). Found
   by diffing NPC objects at five player positions (+0x158 / +0x1894 1 near, 0 far). Checked in game (R9, 960x540,
   Bherna arrival view): at 2 and 0 the people far up the path are drawn, at 1 not (as the game). Cost: uncapped
   (VSync Off, FPS 240) ~119 fps at 1, ~113 at 0 (+0.4 ms); VSync Off at 60: a steady 60 at 0. With VSync On it
   fell to 33-45 fps: this driver has no mailbox, so VSync On is FIFO, and the game paces to vi.c's own 60 Hz timer,
   not the display's, so a frame that ends a little late waits a whole vblank (a pacing problem any heavier scene
   hits, not the NPCs' cost). Not looked at: gathering spots and other map objects, Hub NPC classes.
   Speech bubbles (reported 2026-10-28: the "new dialogue" bubble over an NPC still used the game's distance): the
   bubble has its own copy of the check (0x8c11f8, table at 0x8c1328, then 0x938530 puts the bubble above the head);
   its load 0x8c127c gets the same npc_fade_dist2. Checked (the user's save, MHGU_QUICKHUNT=town, Bherna arrival
   view): 1 bubble at 1 (as the game), 5 at 0, each on its NPC.
7. A settings launcher for players who don't edit ini files: every [section] / key of runtime/config.c (it already
   knows the names, defaults, ranges and comments) in a window, saved to mhgurecomp.ini. Cheapest: inside the exe
   with the ImGui the port already ships (a `--settings` switch, or a "Settings" shortcut), so no second program or
   toolkit; the same panel can serve item 8 and Android's controller-only settings (docs/research/android.md).
8. Look into the port's options in the game's own Options menu. The menu is the game's GUI (.gui layouts, gmd text,
   per-item code), so adding entries means extending its item tables, text and handlers: find how the Options list
   is built (fnnew while opening it, the gmd its labels come from) and judge the effort. Fallback: the port's own
   overlay panel (item 7) opened in game with a key / controller combination; settings that need a restart
   (resolution, MSAA) say so.
9. Other aspect ratios. Ultrawide is in (PR #6 by dmitsuki, 2026-10-25, then fixed up): [Display] AspectRatio
   (Auto: the window's), FOV, UIAnchor (Center / Edges / 21:9 / 32:9). Wider than 16:9: the 3D cameras made for the
   screen (aspect 16:9 in sCamera / uCamera +0x38) get the picture's shape (Hor+, gen.py PATCHES at the three
   callers of the perspective matrix 0x9c617c that load it; the other 9 callers are untouched), the game's 2D
   canvas gets the HUD's width (0xdbcd48 / 0xdbcd54), and exec.c (cbuf_info, vertex stage cbuf 3 of 2D draws)
   unstretches the HUD and places its parts left / right / center by their layer depth (94 center banners, 96
   dialogue box left, 97 menus by x, 100 / 105 right, 103 status left / item bar right). From 16:10 to 16:9
   (2026-10-25): the camera keeps 16:9's width and gets more height (Vert+: config.c camera_fovy, from the
   perspective matrix's fovy argument, radians: fovy' = 2 atan(tan(fovy / 2) * (16/9) / aspect)), and exec.c
   flattens the HUD to its 16:9 shape (sy) and moves each layer to the top (status, minimap, menus), the bottom
   (dialogue, item bar, Hunter Arts prompts) or the middle (banners), one anchor per layer so a window drawn in
   pieces stays together. Narrower than 16:10 (4:3) gets 16:10 with bars. Tested 1280x720, 1280x800, 1024x768
   (bars), 1680x720 Center, 1792x504 / 1680x840 Edges: hunt HUD, pause menu, help box, equipment windows,
   nameplates. 16:10 fixes by Oddity-git (PR 21, 2026-10-26; tested on a Steam Deck size, Linux): target cam icons
   top, the loading screen as one picture (layer 110 strips at y 168 / 433 / 570), layer 98 with its 97 menu, the
   Request Log / quest card (layer 100 beside a 97 menu) top, the Quest Complete border and results rule bottom,
   the cutscene's top bar top, and the item bar drawn without the game's scissor (that draw only; the next draw and
   clears get it back). 2026-10-27 (issue 58): a window drawn in pieces on one layer (the chat window, the shoutout list,
   the Guild Card greeting, the Hunting Style viewer) takes one anchor when its pieces' rules disagree (exec.c
   ui_group_end: by the nearer edge, or the centre; patched in transient memory before the pass ends; the game's scissor
   of a piece moves with it, as its group was anchored last frame, so the help windows' body is not cut), the village / Hub
   button guides on layer 96 go top, layers below 95 by thirds (the Guild Card name plate), the Meownster Hunters return screen (marked by its map frame, layer 105 at 215, 0) goes top but for
   its prompts (on the launch screen a window is on one side of the map frame's lower edge, y 530: the flight's dots bridged the map and the launcher), the quest results screen (marked by its Time Left bar, layer 99 at y 643) centres its
   middle: the stamp, reward table, item lists' parchment and rows, the title's PRESS A scales
   about the centre with its layout (layer 108), and a model preview follows the frame drawn over it (also from an earlier pass: the Smithy's model is drawn in a pass of
   its own), not the last quad; its camera, made for its box stretched to the taller picture, gets the box's 16:9 shape
   (config.c camera_aspect: only a camera whose aspect is a preview box's the renderer drew), so the model is as big and
   as wide as at 16:9, and a prompt just under its box (the Palico Scout's "Rotate") goes with its frame; a preview window beside the menus (the Smithy's
   parchment, the Poogie costume's) goes Top with them, whichever is drawn first; layer 110 outside the loading screen
   (the bowgun's reticle, lock-on markers) keeps its shape and the game's own place: the game projects it with the camera it draws with, already in the picture's shape, wider or taller (2026-12-24; by thirds of the canvas it jumped sideways on ultrawide); the bowgun's ammo list (layer 103, right side below y 300; above it the HP and stamina bars' end pieces, at x 1062 when full) goes with the item
   bar; a window's pieces up to 470 apart are one group (the Weapon Controls sheet's back parchment, 436 high), and a window stacked right on another of its layer
   that went the other way takes the pair's anchor with it (the chat log's "Chat" label over its box)
   (the Palico Scout's "Rotate" prompt); text of layer 94 drawn on a 97 window right after it, inside it, is part of
   that window (the Hub Info's Canteen rows went Centre, out of their Top box at 16:10, 2026-11-24). In a quest the mounting,
   pinned and fishing bars (layer 101, y 512..520, x 518..774) go Centre whole: their right end went Right (issue 596,
   2026-12-24). In a quest a layer 100
   group wholly above y 240 goes Top, not Bottom (a mod's melody list dropped 80 at 16:10 with the Start menu open, issue
   577, 2026-12-24). Wider than 16:9, a group of windows (97, 98, 100) with some in both halves of the canvas is placed window by
   window, each by its own side (exec.c ui_group_hwindows: a frame is nine pieces in a fixed order): the Trader's inbox and
   menus jumped to the centre while the details window between them was up (2026-12-24). MHGU_CONTROL `hudtrace` logs a frame's HUD quads and their anchors. Left: the HUD's layout elsewhere (title, town, quest board, item box) unverified; at Edges
   the Hunter Arts prompt goes right with its layer; whether an off-screen 3D view (equipment box preview, guild
   card) uses one of the three cameras (they are left alone unless 16:9).
10. Keyboard remapping: an ini [Keyboard] section, one line per Switch button (`A = Mouse2`, `B = Space`; SDL key
   names, several keys per button, mouse buttons too), plus the left stick's four directions and the walk key. Today
   the layout is fixed: key_buttons in runtime/host_input.c, WASD / Shift handled beside it. The current layout stays
   the default, so existing ini files keep working; the settings launcher (item 7) can show it later.
11. Button-combo windows at high frame rates: fixed (2026-10-28), see "Two-button inputs and the frame rate" above.
   Hunter Arts on R+A+B (another control type, 2026-10-29): tested by the user at a high frame rate, works (R and A
   held then B, or all three at once). The countdown starts on A, B, X, Y and R / ZR (pad bits A 0x100, B 0x80,
   X 0x20, Y 0x10, R 0x40, ZL 0x200, ZR 0x800 at player +0x13f4 held / +0x13f8 new) and keeps each press of the
   window (+0x1444 bits 13+, 0x47d574), so the buttons need not be held together. Left: a check elsewhere that
   wants them held at the same moment would still miss a quick finger roll at very high frame rates (30 Hz polling
   hid that); a 30 Hz input polling option would cover it at up to 33 ms of input latency - not needed so far.
   Still to check: other weapons' timed inputs (Charge Blade, Insect Glaive, Styles') for other per-update windows.
   Mashing out of a stun at high frame rates: fixed (2026-10-30), see "Mashing out of a stun and the frame rate".
12. Main Menu without Download / Data Transfer, with a Quit item (on hold, 2026-10-30): the title sequence's state
   machine, the menu cursor, the help line and the bar labels (pictures in HD_title00, no "Quit" among them) are
   mapped; what is left and how: docs/research/title-menu.md.
13. Done when not in a network session (2026-11-08, see "Loading screens"); in one the waits are the game's. What was
   found: departing from a town calls the town area's depart method 0x8c02a4 (area mode +0xb8 = 4, a quest flag
   +0xda = 1). Mode 4's handler 0x8bd720 switches on the state byte at area +5 (byte 1 of the word +4): states 1-3
   start the fade, 4 (0x8bd8e0) waits for the fade object (0x5f85fc: its +0x54 object's +0x60 bit 0) and 0x6dee48
   (the music), 5-7 one update each, 8 (0x8bda88) sets state 9 when +0xda is set (else mode 6), and state 9
   (0x8bdac0) is the wait: area +0xe4 (an int, 150 = 0x96 already in state 4) less the engine step (G_SYSTEM
   0x2326764 +0x68, f32) each update; while > 0 (0x8bdaf0) nothing else; at 0 it reads the stage (sGameControl
   +0x48 / +0x4a), names the quest's area (0x15eff2c, 0x9aeebc -> area +0xc4) and goes to mode 6 (0x8bda98), and the
   jump starts the quest's loading (0x8bdfd0 via 0x8bcc64, mode 7). The quest card's loading screen is up from about
   state 9's start, so the 2.5 s are the card shown with nothing loading (the loader thread idle). Where +0xe4 gets
   its 150 wasn't found (no store to +0xe4 in 0x8bc000-0x8c1000 but state 9's own): a peek showed it 150 from mode
   4's start. A fix: at state 9 (an fnhook on 0x8bd720 seeing state 9, or on the countdown's caller), set +0xe4 to
   0 (or a shorter time) when the option is on: the jump and the loads then start at once. Seen in the Village (the
   area at 0x13800160 in those runs, aVillage); the Hub (aLobbyBase) presumably shares the class (quickhunt.c), not
   checked; nor whether anything (sound, the card's own animation) expects the 2.5 s.
14. Open request, not started (issue #515, 2026-12-02; for when nothing more important is waiting): the game files as one
   romfs.bin (the raw RomFS image, hactool / hactoolnet `--romfs=`) besides the romfs folder of 35,531 files. Aimed at
   Android: copying that many small files over MTP or through ImportActivity's per-file SAF copy is slow, and one file
   copies at full speed; the start-up folder scan (romfs_prescan) would go too. The image has the layout romfs.c already
   builds, so with no mods romfs_read is a read of the .bin at the same offset. What it takes: romfs.c reads the .bin's
   tables into its Dir/File tree, each File an offset in the .bin instead of a host path (read_file reads there; merge()
   layers mods as now); the callers of romfs_host_path that open the game's file by path get an offset-in-the-.bin form
   (movie.c's FFmpeg open: a custom AVIOContext; arcmerge.c's fopen of the game's own arc; prompts.c, textlayout.c,
   presence.c; forge.c's plugin scan skips the base layer, hitsync.c only checks the file is there); main.c's checks take
   the file count from the table (the capital-letters check isn't needed); Android's import and Game files folder accept
   the file. Catches: it must be the 1.4.0 RomFS with the update applied (hactoolnet can do base + update; Ryujinx and
   yuzu extract a folder), so a packer that writes a romfs.bin from a romfs folder would help (romfs.c builds the tables
   already); FAT32 drives can't hold the ~13 GB file, so the folder stays supported; some dumpers write the section with
   its hash levels, which needs recognising or a clear refusal. Held back as a risk to the loading every player uses.
## Build / run

MSYS2 UCRT64 on PATH (`C:\msys64\ucrt64\bin;C:\msys64\usr\bin`):

    make gen GAME=../mhgu/game     # recompile (needs tools/venv: capstone, unicorn, lz4)
    make -j4                       # ~8 min full, incremental (changed chunks only) is fast
    build/mhgurecomp.exe           # or double-click it; run-game.bat / run-debug.bat start it too

`make` also makes build/ the game folder: the MSYS2 DLLs the executable needs beside it (tools/bundle_dlls.py
follows the import tables; ~100 DLLs, most of them FFmpeg's; never vulkan-1.dll: the driver's loader must be used)
and the game files in build/data/exefs + build/data/romfs (target `data`, once: hard links to GAME's files, so no
second copy on disk; plain copies where hard links don't work). Started without a game folder argument, the
executable works in its own folder (runtime/main.c, platform plat_standalone): data/ for the game, cache/, mods/,
shots/, mhgurecomp.ini and log.txt beside it (save data elsewhere, see below); with a console of its own (Explorer, a shortcut) it drops the
console and logs to log.txt, and a fatal error shows a message box. `make clean` keeps all that (it removes the
compiled files only). With a game folder argument (or MHGU_GAME_DIR) it uses the current folder as before; then the
DLLs must be on PATH (C:\msys64\ucrt64\bin) unless it is the bundled build/mhgurecomp.exe.

Save data: the standalone executable keeps saves in the player's own folder, %APPDATA%\MHGURecomp\save\ (save_0/
system + system_backup, sdcard/), so deleting or rebuilding build/ can't take them along (platform plat_user_dir;
the path is in the log: "[fs] mounted host directory"). With a game folder argument (the test scripts in run/) saves
stay in save/ under the current folder, so automated runs never touch the real save. MHGU_SAVE_DIR overrides both.
Linux (not written yet): plat_user_dir should return $XDG_DATA_HOME/MHGURecomp, else ~/.local/share/MHGURecomp.
First start without a save (checked 2026-10-21 with an empty save_0): the game shows "There is no data to load." and
then the language / bonus notices; these boxes have no button prompt and only A (right click; keyboard L before 2026-10-23) closes them, B and Plus
do nothing, so it looks frozen. After that: title, New Game; a fresh system + system_backup is written by then.

Mods (runtime/mods.c, mods.h; tested 2026-10-21 with GU Rebalanced): drop a mod's folder into mods\ in the game folder (the
standalone build creates the empty folder), remove the folder to uninstall; nothing on disk is changed, all is layered
at start. romfs/ is found up to three levels down (Mod/Mod/romfs, atmosphere/contents/<title id>/romfs) or as a bare
nativeNX/ folder; names match in any case; new files are added (GU Rebalanced adds weapon/w11/163.arc). exefs/:
IPSwitch .pchtxt and IPS / IPS32 (<build id>.ips) patches, matched to main / sdk by build id; offsets are the module's
memory offsets (pchtxt with offset_shift 0x100, as all of theboy181's: 0xBBCD34 = runtime 0xdbcd34). Only data patches
(rodata / data) are applied; code patches can't be (the code is compiled ahead and literal pools are folded in), the
log lists them: "[mods] <mod>: <file> for main: ... code patch(es) NOT applied (at ...)". The three common MHGU exefs
mods are covered by the port itself: 4K-2K = ini resolution (gen.py PATCHES at the same two instructions), 60fps = ini
frame rate, Connecting-Error-Fix = nifm HLE'd as no internet. A code mod someone needs can become a gen.py PATCHES
entry (or a build option that reads .pchtxt at `make gen`). Order: folder names, or mods\load_order.txt; '_' prefix
skips a folder. Log lines: "[mods] <mod>: romfs <path>", "[romfs] mod <path>: <n> files".

Partial archives (arcmerge.c arc_partial, 2026-11-03): a mod's .arc that lacks some of the game's entries, but has at
least one of them, is merged over the game's even when it's the first mod to touch that archive; a full one still
replaces the file, and so does one with none of the game's entries (an unrelated or emptied archive). A mod that left
out entries on purpose now gets them back. So mods needn't ship the rest of the game's data; the load order doesn't
matter for this. Checked with quest 101: 85 partial arcs (9 MB, in place of 237 MB) plus a second partial mod over one
of them reached the hunt, the same 88 arcs read as without mods, a weapon texture changed on screen. Merged arcs are
full size in cache/arcmerge; old ones are removed (below). A start with the merges cached reads only the entry tables,
unless a second mod changes the same arc (then all three files are read again, to report overlaps).

Old merged archives (arcmerge.c arc_merge_begin / arc_merge_end, 2026-12-29): nothing removed them, and one cache held
32036 (7.15 GB) of which 7972 were different. Now each start with mods notes the merges it used (cache/arcmerge/used.bin,
those between two mods as well: the next merge's key is made from them) and removes, on a thread of its own, those that
neither it nor the start before used. Only when no other game started from the folder uses them: each holds a shared lock
on cache/arcmerge/lock until it ends (plat_use_begin), a start has it alone while it merges and removes, and a second one
waits for that. The game's own files no longer count by their change stamp (File.added tells a mod's own archive, which
does): hard-linking them for a test had given them all a new one, and every archive was merged again. Checked with the
user's mods: 7929 stale merges removed in 0.5 s, none of the ones in use; two and three games in one folder; a mod's
update with the same size and time, also one other mods merge onto. Linux: compiled, the lock tried, no game run.

Merges on several threads, and the mods indicator on Android (2026-12-30): 0.25.0's new cache names merged every archive
again at its first start, one at a time. A Poco X7 Pro with an HD mod (7600 archives in nativeNX/partial/) did 20 to 35 a
second, so minutes, behind a black screen: Android started the renderer only at the game's nvnDeviceInitialize, after the
mods, so nothing could show them (its log had no [vk] line at all). Now: romfs.c merge_ahead makes one mod's merges on 8
threads (mods still one after another; at most 256 MB of archives held at once); services/fs.c starts the renderer before
the mods on Android, on the thread that did it before; the count goes up as archives are merged (those of nativeNX/partial/
all counted before the first); a merge made by 0.23.1 to 0.24.2 takes the new name instead of being made again
(arc_merge_cached; not those between two mods). The custom driver's marker is away while mods are applied
(vk_driver_mods): an app closed during a long merge isn't the driver's failure. Checked: the user's mods give the same
merges as 0.25.0, byte for byte; emulator, 7627 archives: 28.8 s -> 4.6 s with the count on screen, 0.24's merges taken over in 1.7 s, the app killed or sent to the
background while merging, a stand-in driver. Not measured on a phone. That log also says the cache was in use by another
game (nothing old is removed then); why is unknown, and a lock that fails for another reason is logged now (linux.c).

nativeNX/partial/ (romfs.c take_partial / keep_partial / apply_partial, 2026-12-05, uncommitted): a mod's
romfs/nativeNX/partial/<folder>/<path under nativeNX> archives merge over nativeNX/<path>, after the mod's other files,
folders in alphabetical order (case ignored), and never take the file's place (File.partial = 3; one that can't be
merged is logged and left out; files that aren't archives, or archives the game hasn't, are dropped with a log line).
It's the layout of the emulators' "Partial Archives" Forge plugin (C:\MHGURecompile\partial-forge, no repo, notes in
its NOTES.md): an emulator's LayeredFS puts a mod's file in the game's place, so a trimmed archive at the game's own
path can't be completed there. forge.c doesn't start a plugin named "Partial Archives"; MHGU_FORGE_PARTIAL=1 starts
it and leaves nativeNX/partial/ as plain files (tests). Checked: the user's four trimmed mods moved into partial/
folders (7929 archives) give the same 7927 merges in cache/arcmerge, byte for byte, as an independent Python merge;
quest 101 reached (scratch-partial).

A hunter with no body who can't move (#573, 2026-12-22): the hunter's skeleton is the equipped chest armour's model, looked up
once when its archive is "done", which counts a failed load as done; a lookup that finds nothing reads as "nothing equipped".
Forced (body.arc failing for one quest) it gives what the reports show: only the camp, the map marker and the HUD, the game's own
log of the hunter at 0 0 0. Base game code, no mod needed. Now: (1) runtime/hle/partmodel.c tries every file that
fails to load again, up to 3 times ("[load]" lines): maps, weapons, monsters, all archives and loose files, at the loader
thread's close of a file it couldn't load (0xdc7870), with the file opened anew (forced to fail twice each: 6 of 6 map files, 41
of 41 weapon, monster, hunter and Palico files, 232 of 232 loose ones loaded). The waits are 0.35 s a file at most, and after 20
files that never loaded nothing is tried again, so it can't go on for ever. It also asks again for a part whose model isn't there, up to 3 times: chest, arms, waist, legs, helmet, hair and face, and
a Palico's body, eyes, tail, ears and helmet, which the same code loads (each forced to fail: back in the first area). The
issue's first screenshots are such parts: no legs or hands. Armour without a piece has no archive for it, and every armour,
hair and face archive the game has holds its model, so an archive that's there with no model found is a failed load; (2) a partial archive whose merge failed was used in the game's place, models missing, for the
whole session: now the game's is kept and it's logged; the merge's temporary file has the process id in its name (two games
sharing a cache/ each lost about half the merges, seen on Linux: 268 and 265 of 537; now 537 each) and the move is retried while
something holds the file; (3) romfs reads that fail are tried 4 times and logged (they read as zeros without a word), and a
descriptor is never closed under another thread's read. What failed on the reporter's PC was none of these but the resource
table, full after a few L / R switches at the quest counter: "Village quests in the Hub", 2026-12-26. Ruled out: late files
(reads slowed to 1.5 s each: the loading screen waits), the engine heaps, the request pool, and the loader's threads (~39,000
loads on Windows, ~11,000 on Linux, none bad). One of the issue's
screenshots has the area's map missing together with the legs, so what fails isn't particular to armour. Not covered: data that
is damaged but doesn't make the load fail. Text (.gmd) with a bad header is taken as it is, and a map archive with zeros in
its middle (m01.arc at 0x20000) has the game write over a mutex and its loader thread wait on it for ever, with (1) off and
the game's own inflate too. A map whose archives never load crashes the game (no function at 0, lr=81d6cc), also as before.

Forge plugins (runtime/forge.c, interp.c; 2026-10-21): Forge (github.com/Fexty12573/forge) is a loader for code mods:
its own module (exefs subsdk9) loads .nro plugins from the RomFS folder nativeNX/plugins/ and gives them hooks,
patches, singletons, save data, log and input. The port doesn't use Forge's module (it patches the console's code);
it finds the plugins itself (game RomFS + every mod's romfs, any case), loads them at 0x03200000 (relocated against
main / sdk, imports of forge_* bound to host code) and runs their code in an AArch32 interpreter (runtime/interp.c:
the lifter's semantics instruction for instruction, same Cpu state; tools/test_lift.py --interp checks it against
Unicorn like the lifter: 0 mismatches over 20k sampled game / SDK instructions incl. NEON + VFP). Calls between the
plugin and the recompiled game go through rt_dispatch both ways. Hooks: every generated function's FN_ENTER (cpu.h)
tests a bit in g_fnhook (one bit per code word, dispatch.c fnhook_set) and runs the detour in the function's place;
the "original" is a trampoline in guest memory with Forge's layout (two original words + `ldr pc` to target+8,
plugins verify it) that dispatch.c runs as the unhooked function. forge_hook_create also writes Forge's `ldr pc,
[pc,#-4]; detour` over the entry (plugins verify that too; a hook inside a function: see Damage Numbers below);
patches over code are re-read for that form (or a `b`),
anything else in code is logged as not applicable. Forge's own points: sApp::run (main+0xB8692C: resolve singletons,
forge_onLoad / version check / forge_onInit; every plugin's DT_INIT and DT_INIT_ARRAY run first, as nn::ro runs them
at load: an entry that is 0, -1, a Thumb address or outside the module is skipped and logged, DT_INIT 0 is no
initializer, DT_PREINIT_ARRAY is not run (nn::ro does not for a shared object); while DT_INIT runs the init array holds
no-ops and its constructors run once after it, so a module whose DT_INIT walks __init_array_start__ (Forge's
source/crti.c does) does not run them twice. A plugin with no forge_onLoad still gets update and ImGui calls, as in
Forge), the frame update (main+0x3DA8FC: forge_onUpdate(dt), then the input is read and the overlay drawn, in Forge's
order), cSystem ctor / dtor (singletons: typed at sApp::run, like Forge's; unlike Forge's, ones made later are typed
too, a frame after they are made and once their vtable looks finished, on a lookup or forge_singleton_getAllInstances;
one that never looks finished is given up after 120 frames). forge_socket_*: forwarded to the port's nn::socket (the
virtual local-play network of net/vsock.c; no internet), failures -1; forge_socket_init / deinit are nn::socket's
Initialize / Finalize with the plugin's arguments (no-ops there). Plugins built -mtp=soft -ftls-model=initial-exec get
__aeabi_read_tp (one block per thread: 8-byte TCB, then 4 KiB for each plugin that uses __thread data; a thread's block
goes back to a free list when the thread ends) and R_ARM_TLS_TPOFF32 is resolved against it. An NRO has no PT_TLS and
its link-time symbols for .tdata are not in the dynamic table, so the template cannot be found: __thread variables
start zeroed (a plugin with an initialized one would see zeros; none of the installed plugins uses TLS). A plugin with a
relocation type this port doesn't know, or a damaged NRO, is skipped with a "[loader]" line (the imports nothing
provides are named there too; MOD0, the dynamic section, DT_STRTAB / DT_STRSZ, symbol names and DT_HASH are bounds
checked). Hook creation fails cleanly (no original, a log line) when the trampoline region is full, the tables are
(2048 function hooks, 2048 trampolines, 2048 kept entry words, 1024 interpreted functions), the next function starts
under two words after an entry hook, or an inside-hook's function cannot run in the interpreter (the two words are
put back); hooks may target a plugin's own code; Thumb targets are refused (the interpreter is ARM only; Forge hooks
Thumb code too).
forge_input_* is read once a frame after the plugins' forge_onUpdate, as Forge does when it draws: isConnected is true
from the first frame (the game's player 1 pad is always there), the sticks are clamped to -1..1, the buttons include the
stick-direction bits (16-23) of the game's pad. forge_input_getTouch is the free mouse's left button (not while the
mouse is captured or Forge's menu is open), as the first touch point in whole 1280x720 screen pixels: the pointer must be
on the game's picture (fitted in the window by g_render_aspect, centred; outside it: no touch), and the picture's HUD
canvas (g_ui_anchor_aspect wide at most, centred) spans 0..1279 (beyond it: the edge). The port adds three calls of its
own for mods (not Forge's), read at the same time: forge_input_getMouse(float *x, float *y, uint32_t *buttons) is the
free pointer in the same screen pixels with the buttons held or pressed since the last frame (1 left, 2 middle, 4 right,
8 / 16 the side buttons), false while the mouse is captured, Forge's menu is open or the pointer is off the picture;
forge_input_getMouseMove(float *dx, float *dy) is the movement since the last frame wherever it went, the hunt camera
too (counts while captured, window pixels while free, y down; 0 while Forge's menu is open); forge_input_setMouseFree(bool)
makes the mouse free for a mod's own pointer while true: not captured (let go if it was, captured again after if the
player had clicked in), shown in full screen, and its clicks only the mod's (not a capture, not the game's buttons).
Keybinds for mods, the port's calls too: forge_input_setKeybind(const char *row, const char *keys) gives a [Keybinds] row
other keys for now ("L", "Left Ctrl, Q", "None": spelled as the file has them; NULL: the settings' again; false for an
unknown row or key, an empty string or the chat key), on top of the settings in config_live_bind, so the game reads them at
once; mhgurecomp.ini keeps the player's, and the settings menu's Keybinds rows show the mod's beside them, in red (a key
changed there counts once the mod gives the row back; its "in use" check knows the mod's keys). One mod's keys per row: the
last call wins. forge_input_getKeybind(row, out, size) is the player's own keys for a row, forge_input_getModKeybind(row, out,
size) what a mod has set (false: none); forge_input_getKeyPressed(out, size) the first key, mouse button or wheel notch
pressed since the last frame, by its [Keybinds] name, also one Forge's menu took: never the port's own keys, except Escape
for a mod's menu to cancel with.
Forge's keyboard is 256 HID usages.
Forge's config.ini ([menu] key, font_size; [log] level) is read as iniparser reads it, from one file: the topmost mod's
romfs nativeNX/forge/config.ini (files are not merged; a long line, a stray line or an unreadable file means the defaults:
level info, key Insert, 12 px), key = strtol base 0 (decimal, 0x hex, 0 octal), font_size = atof, a level that is not a
name is error (as in Forge); the default key is Insert (73), not Forge's F9 (66), a choice of the port's author.
Forge's own messages are written at Forge's levels ("[forge] [INFO] ..."); third_party/cimgui's
cimgui.h / cimgui.cpp are byte-identical to cimgui commit d298666 (Forge's pin; checked against GitHub, ImGui itself
being a submodule there is 1.92.8 by its header only).
Extras beyond Fexty's exported.txt, kept as harmless: forge_log_trace(format, ...) (printed at any level, as [DEBUG]), forge_graphics_isInitialized, forge_graphics_isMenuOpen. MHGU_FORGE_LOG=debug|info|warn|error (default info; overrides the file when it names a level). Install = the mod's folder in mods\ (Forge itself is not needed). Log: "[forge] plugin ...",
the plugin's own messages as "[forge] [INFO] ..." (Forge's tags). Plugins are built -mfloat-abi=softfp, as
Forge is: floats in core registers (forge_onUpdate's dt in r0; until 2026-10-23 it went in s0 only).

Save commits from plugins (2026-11-24): nn::fs aborts a commit while any file of the save is open for writing (2002-6457,
WriteModeFileNotClosed). Plugins commit the save on the main thread (forge_fs_unmountSaveData always commits, as Forge's
does; plugins that keep settings in the save also call CommitSaveData themselves, some every few seconds), and the game
writes its save on another thread: a player with 15 plugins had the game close at the end of a hunt. Reproduced with a
plugin committing every frame and the game saving (Quit Game > Save). FileSystemAccessor::Commit now has a host layer
(services/fs.c, commit_guard) that waits, up to 10 s, until no other thread has a save file open for writing (by the
SDK's own open-file list and the host's), and save files opened for writing by other threads wait while it commits; a
thread's own open file is not waited for (nn::fs aborts as on the console). A wait is logged ("[fs] a save commit ...
waited N ms ..."; 17-19 ms in the test). MHGU_NO_COMMIT_GUARD=1 turns it off. Every abort also logs the files open for
writing and those closed in the last 5 s (path, guest thread, the game's and plugins' calls that opened them), plugins'
files from forge_fs_openFile still open, and Forge plugins' code on the stack.

Forge 2.0.0 (2026-11-19; was 1.5.1, the same API plus what 2.0.0 adds): the port reports 2.0.0, so plugins asking for 2.0
start (1.x ones still do). Files: forge_fs_openFile(path, mode, u32 *handle) / getFileSize / readFile(handle, s64 offset, buf,
size) / closeFile are the game's own nn::fs OpenFile / GetFileSize / ReadFile / CloseFile (any mount the game has: "app:/"
is the RomFS with the mods' files over it, "savedata:/" while forge_fs_mountSaveData holds it), false on a failed Result,
the handle nn::fs's. As on the console, a Result nn::fs doesn't let the caller handle aborts the game (reading past the
end: 2002-3005, wholly past it or partly); a missing file is just false. The abort's own lines name no file or plugin, so
readFile first checks the read against GetFileSize and logs "FATAL: Tried to read past the end of a file! Plugin <file>
(<its name>) read N bytes at offset X of <path>, which is M bytes long ..." (and a Forge [ERROR] line), and the abort
handler (hle/abort.c) adds "[abort] inside a Forge mod's file call: <call, path, plugin>" for any abort inside
openFile / readFile / closeFile (forge_abort_context; the paths by handle, from openFile; the plugin from lr). Rendering (runtime/nvn/objects.c tells forge.c what the game made):
forge_onNvnInit(getProcAddress, device, queue) and forge_onNvnReady() at the first present after the plugins started
(Forge: at its first present, with forge_onImGuiInit between them; here forge_onImGuiInit comes with the overlay's first
frame on the game's thread), forge_onNvnRender(window, index) at every nvnQueuePresentTexture before the picture goes out,
on the presenting thread. getProcAddress is the game's nvnDeviceGetProcAddress, so a plugin's NVN calls are the port's
NVN layer, as the game's are. forge_graphics_getSwapChainTextures(&n) is a copy of the array nvnWindowBuilderSetTextures got
(3 textures). forge_graphics_registerTexture(texture, view) returns a tag (0x7E57... | slot, 256 slots) for igImage /
AddImage: each present, device.c makes the texture current outside the render pass (uploaded or MSAA-resolved) and looks up
its sampled 2D view with the registered NVNtextureView (read at registration, as Forge's pool does); overlay_draw draws the
tag as an ImGui Vulkan descriptor set for that view (made again when the view changes; old sets and those of unregistered
textures are freed 10 presents later). A tag with no texture behind it (unregistered, or finalized first) draws nothing.
Tested with a test plugin (C:\MHGURecompile\scratch-forge2, outside this repo; built like lagcomp-forge, softfp) with Key
Quest Markers r20 beside it: fileExists / openFile / getFileSize / readFile of its own .nro in a mod's romfs ("NRO0" at
0x10, MOD0 offset 0x1000, size 12288), a missing file false; onNvnInit with the device and queue, nvnDeviceGetInteger through
its getProcAddress (API 53.207); 3 swap chain textures; the first one registered and drawn with igImage in a window of the
plugin (the game's picture as a thumbnail, upright), unregistered after 14400 presents (the window then empty, the game
going on), an unknown id's unregister a WARN line. Not tested: a plugin that makes its own NVN textures or draws into the
swap chain texture from forge_onNvnRender (it would go through the same NVN layer as the game's own drawing).

Forge's ImGui overlay (runtime/overlay.cpp, forge_imgui.c, tools/imgui_thunks.py; 2026-10-23): Forge's "forge"
window (About, Loaded Plugins, Plugin UI = each plugin's forge_onImGuiRender) and forge_onImGuiFreeRender, on Dear
ImGui 1.92.8 + cimgui (third_party/cimgui, Forge's versions; ImGui's Vulkan backend). The menu starts closed; Insert
opens and closes it (or Forge's config.ini [menu] key / font_size from a mod's romfs nativeNX/forge/, with its Roboto
font from there too; else ImGui's own font). Sizes follow the window: x height/720. The frame is built on the game's
thread after forge_onUpdate (plugin code runs there); texture uploads there too, under vk_lock; the render thread
draws a copy of the draw lists at the end of the window image's pass (device.c). Input: while open, keyboard / mouse
/ text go to ImGui (host_input.c asks overlay_event first; F-keys and Alt+Enter still work), the controller navigates
(A activates, B cancels) and the game gets no input. Plugins call cimgui's C API (ig* / Im*, which Forge exports):
tools/imgui_thunks.py generates runtime/forge_imgui_thunks.inc from cimgui's generator output, 1445 of 1465 functions
(OVERRIDE ones are hand-written in forge_imgui.c; the rest, listed at its end: draw callbacks, size_t* helpers...): softfp arguments
converted, guest data pointers as their host address, printf-style ones formatted from the guest's arguments.
ImGui's objects (ImGuiIO, ImGuiStyle, ImDrawList...) reach plugins as mirrors in guest memory with the 32-bit
layout (computed per struct, checked against the compiler's with static asserts), synced both ways around each
call; internal structs are opaque. Functions taking or returning an ImTextureRef by value (ImDrawList_AddImage /
AddImageQuad / AddImageRounded, ImTextureData_GetTexRef, igImage...) are provided: its 16 bytes (pointer, pad, ImU64: 8-aligned,
so r2:r3 + the stack after a first argument, or the hidden result pointer in r0) are rebuilt field by field, _TexData as the
host ImTextureData behind the plugin's mirror. igNewFrame / igRender / igGetDrawData from a plugin are ignored; igMemAlloc is
the guest's malloc. Tested with Key Quest Markers r18 (its only ImGui is its colour settings): the menu over the
title and in a hunt, mouse (headers, tree node, buttons), typing into its hex colour fields, Save & apply (wrote
key_quest_markers.ini to the save folder), controller navigation; the game unaffected with the menu closed. Callback
trampolines (InputText callbacks, size constraints, list getters), mirrors of structs a plugin owns, and several
ImGui plugins at once are written but not exercised by that plugin. MHGU_CONTROL for tests: `sdlkey [ctrl+]<key>`,
`sdltext <text>`, `mouse <x> <y> [click]`; `mousemove <x> <y> <ms>` moves the camera as mouse look does.

Overlays gone after hours of play (#603, 2026-12-24): fixed. The table of mirrors has 8192 entries and one was let go of
only when a plugin destroyed its object. What ImGui frees by itself kept its entry: the glyphs of a font size
(ImFontBaked_FindGlyph; the size's glyph list moves as it grows and goes when ImGui drops the size) and the font atlas's
textures (a new one per growth or repack). Damage Numbers adds some with hits at new sizes (seen in a hunt); the
reporter's table, with some 20 plugins, was full after three hours ("too many ImGui objects for plugins" in the log); from then on every plugin got NULL for any
object it had not asked for before (numbers without glyphs, a mod's first foreground draw list) until a restart.
mirrors_sweep now drops the mirrors of glyphs no live font size holds and of textures in neither the atlas's nor ImGui's
list, when the mirrors in use reach twice what the last sweep left (512 at least) and when the table is full; one whose
object still exists keeps its address. Still full after that: the log names the types. Rig: C:\MHGURecompile\scratch-i603
(a plugin drawing at random sizes fills the old table in under 20 s; mk.sh builds an exe that logs the counts).

Damage Numbers r30 (2026-10-26; it crashed the port at start, fine on emulators). Four gaps:
- A hook inside a function (main+0x16dd7c, the end of f_36dc6c, which works out a hit's weak-spot flag): Forge writes
  its jump wherever it is asked, and the port hooked function entries only. forge.c hook_inside: the jump goes into
  guest memory as on the console, the trampoline (two moved words + `ldr pc` to target+8) into the interpreted stub
  region, and the function holding it runs in the interpreter from then on (dispatch_interpret, as for cheats), which
  reads the jump and runs the plugin's detour and the trampoline as code. Tested with MHGU_FORGE_TESTHOOK=8bd100 (inside
  the town's mode-1 update, f_8bd0fc): its guest-code detour ran and the same function went on to depart the quest.
- igAddContextHook with the plugin's own ImGuiContextHook (no mirror: igAddContextHook(ctx, NULL), a crash at 0x10):
  hand-written, the struct copied to guest memory and a host hook whose callback runs the plugin's on the frame's
  thread.
- File names: the plugin passes console paths ("app:/nativeNX/plugins/...", forge_fs_getRomFsMountPoint) to
  AddFontFromFileTTF / ImFileOpen; every `*filename` argument now maps app:/ and rom:/ to the RomFS's host file
  (forge_imgui.c ig_path). ImFileOpen / Close / GetSize / Read / Write hand-written: the plugin gets a small handle
  number for the host FILE *.
- ImTextureData_GetPixels returned ImGui's host memory (NULL for the plugin): it now gets a copy in guest memory (its
  malloc), copied over ImGui's on RegisterUserTexture and whenever the texture waits for an upload (tex_sync).
- It also hooks f_36dc6c's entry, and that detour calls the original through the trampoline (rt_dispatch: a run of
  its own) into the now interpreted function, which returns into the detour, interpreted code too: the inner run went
  on into the detour and then hit "no function at" the outer caller's return address (crash when aiming the bow at a
  monster, 2026-10-26). interp_run now also ends at its return address in interpreted code when the stack is back
  where it started. MHGU_FORGE_TESTHOOK=8bd0fc,8bd104 (entry + inside, the town update) reproduces it without the fix.
In a quest with the mod: no crash, "8 Forge hooks", its font and effect atlas load. Left: "visible crop unavailable;
using Forge display bounds" (it falls back to the window); the numbers themselves not yet seen on a hit (quickhunt can't
start Arena quests: "no function at 0" when departing, with or without mods).

Cheats (runtime/cheats.c, 2026-10-24): Atmosphere-format cheat codes (as Ryujinx and a modded Switch read them) from
every .txt in cheats\ beside mods\ (MHGU_CHEATS_DIR; '_' prefix skips a file), all on; "[Name]" starts a cheat, "{Name}"
a master code (run first), '#' / "//" lines are comments (Atmosphere itself rejects those). The VM is written from
Atmosphere's docs/features/cheats.md (every code type; Atmosphere is GPL, its dmnt code is not used): 16 registers and
16 saved, both 0 at the start of every cheat (2026-10-25: before, they carried over from the cheat before it in a frame,
so a cheat leaving r0 set shifted the next one's 0TMR writes: a player's log had the positive-only skill cheat 0x14B0
off, its jump into read-only data: FATAL no function), 128 static (shared); blocks / elses / loops matched when a cheat
loads (a cheat that does not decode is logged and left out); key codes test the buttons the game sees (input_get; stick
directions at half tilt); pause / resume (FF0 / FF1) are ignored, debug log (FFF) goes to the log. Runs once in boot()
before the main thread starts, then on the window loop once per presented frame (as dmnt runs beside the game). Regions:
main 0x200000, heap HEAP_BASE, alias ALIAS_BASE, aslr 0x200000 (GetInfo's), 4 = absolute; kernel_mapped() checks every
access (unmapped: reads 0, writes dropped). A write into main / sdk code that changes it: dispatch_interpret() makes the
function holding the word (dispatch_function_at: nearest entry below, up to the next) run in the interpreter from then
on: its range becomes interpreted and its entry gets a hook to an `ldr pc, [pc, #-4]; .word entry` stub in interpreted
memory (an existing hook stays; fnhook_call_original then interprets). Words in the padding after .text
(main+0x13F1DEC..0x13F2000, zeros) are made interpreted ranges themselves: room for a cheat's new code. Limits: a
function the lifter split (a second entry inside it) has its other part still recompiled; a call already running
finishes the old code; an interpreted function is many times slower (fine for f_2df824, called on equipment changes).
interp.c's ranges went 16 -> 256 and merge when they touch. A function a Forge plugin hooks and a cheat changes
(2026-10-25): Forge's hook writes `ldr pc, [pc, #-4]; detour` over the entry in guest memory, so interpreting it jumped
back into the detour, whose original interpreted it again: a stack overflow. hook_install (and a plugin's code patch
that makes a hook) now keeps the two words it replaced (fnhook_keep_entry) and the interpreter runs those at a hooked
entry (code_word: only where g_fnhook has a bit). Tested both orders with MHGU_FORGE_TESTHOOK=2df824 (a plugin-style
hook at start-up, before the cheats) and the control file's `testhook 2df824` (after them, as plugins hook): the detour
runs, the skill table is the cheat's; without the fix, exception c00000fd. Tested: the skill-point cheats of
docs/research/skill-points.md on the test save in a quest (exact), a VM test cheat (loops, registers, master first, C4
once per press, a bad cheat refused), the Linux build. Log: "[cheats] <file>: <n> cheat(s): ...", "[cheats] <cheat>:
changes the code at main+<x>: the function at main+<y> runs in the interpreter now".

Skill points (docs/research/skill-points.md; extras/cheats): f_2df824 totals them, rows at [obj+0x188] (12 bytes:
+4 activation, +6 tree, +8..+14 points per slot weapon/head/body/arms/waist/legs/talisman, +15 total, s8). "Skill
points x2": 0x2dfab4 `uxtbne r0, r0` -> `lsl r0, r0, #1`, plus Double Talisman's two passes adding `r0, lsl #1`
(talisman x4 with it). "positive only": 0x2dfab4 -> `b` to main+0x13F1F00 (`cmp r0, #0; addgt r0, r0, r0; b back`)
and both Double Talisman passes' `ldrsb` -> the same through two more stubs there. Test save hunter (Double Talisman
and Skill +2 active): base tree 35 (Handicraft) = 1,2,2 + talisman 8 (+2) = 15; positive only 2,4,4,16 (+2) =
28, its negatives unchanged (-5 +2 = -3); full x2 the same positives, negatives -10 +2 = -8.

Bonus content (runtime/services/bonus.c, 2026-10-21): the free downloads (event / challenge quests, item packs,
Palicos) live in the shared part of the save file, not in the game files, and Capcom's server (meteor.capcom.co.jp)
is out of reach. So they are copied from a save that has them: put that save's `system` file in bonus\ in the game folder (next
to the exe, like mods\; the current folder with a game folder argument), else %APPDATA%\MHGURecomp\bonus\ is read;
MHGU_BONUS_DIR overrides. Only with ini [Bonus Content] BonusContent = On (default On again since 2026-10-23, was Off
from 2026-10-22; with Off saves are never touched; tested both ways on an empty save). When the game opens a save whose download regions are empty (0xb2a5-0xb310 unlock flags, 0xc000 to the first character slot: item packs,
Palicos, 160 + 40 quest slots of [id][size][ARC]), the donor's are written in; a save with downloads of its own is
left alone. A brand-new save gets them from the next start (the game writes it without reading it back). Tested with
the user's save (125 event + 40 challenge quests): Low and G Rank Event lists filled (URGENT: COAL MINERS NEEDED in
G Rank), Chamberlyne > Downloadable Content > Claim Items lists the packs and claiming works (Pirate's Booty Pack:
Slickaxe x20). Palico downloads not checked. The quest ARCs equal the RomFS files byte for byte, so a donor-free
version (building the regions from the RomFS) is possible once the flag bits and the pack / Palico records are known.

Controls: see `runtime/host_input.c` (keyboard and mouse: WASD, mouse look (relative mode after a click, Esc releases; in a
hunt the camera's angles directly, runtime/hle/mousecam.c; elsewhere the mouse speed smoothed
over 25 ms as the right stick tilt, offset past the camera's round ~39% stick dead zone; ini [Mouse] MouseSensitivity), clicks = X / A, Space / R = B / Y, Tab / T = ZL / ZR,
arrows = d-pad, Ctrl / Alt = stick clicks, Enter = Plus; SDL gamepads (all open, the one a button was last pressed on is
read: a Steam Deck with a controller plugged in has two, and taking the first one SDL listed left the player's pad dead;
MHGU_PAD=<name part or vid:pid> keeps only that one), face
buttons by position (Switch layout) or label: ini FaceButtons; the controller also works with the window in the
background, ini BackgroundInput = On (default; SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, set before SDL's gamepad
subsystem starts, runtime/ui.c; MHGU_BACKGROUND_INPUT=0|1), keyboard / mouse only with the focus;
F12 screenshot, F11 8-frame burst -> shots\ in the game folder; Alt+Enter windowed / full screen; F7 cycles MSAA). Display mode,
resolution, anti-aliasing and frame rate: mhgurecomp.ini (delete it to get the defaults back).
Game folder: where the settings, caches, mods\, bonus\, shots\ and log.txt are: the exe's folder when started on its
own (build\ itself holds only what the build makes; compiler files go to obj\). MHGU_HOME=<folder> moves them there
(run-game.bat: run\, test scripts: testsave\home); the game files are still read from data\ beside the exe.

When the game quits by itself (2026-10-28, a Fedora report: "ExitProcess" right after GetService acc:u0, no
reason): the SDK's failed checks (every AbortImpl variant ends in nn::diag::detail::VAbortImpl, 0x244a0d0), abort()
and exit() are HLE_SDK in runtime/hle/abort.c and log the condition, function, file and line, the Result (as
2xxx-yyyy) and the message, then the game's lr and callers (kernel_log_guest_stack, the same heuristic as
MHGU_DUMP_THREADS); svcExitProcess logs its caller too. Look the callers up with tools/disasm.py.

Incomplete romfs (2026-10-29, two reports): the update's romfs alone ("[romfs] 12 files", 0.2 GB) quit with the
game's "Shader compile failed. system\app_shader\AppShaderPackage" right after start-up (a black window); the base
game's without the update merged (34149 files, 12.1 GB) got through character creation, then crashed on the way into
town ("no function at 0", lr 0xdd8500: the resource manager at 0xdd84e4 calls a method of a resource whose vtable is
empty). A full 1.4.0 romfs has 35531 files, 2321 folders, 12.3 GB. Started on its own, the game now counts data\romfs
before its window opens (main.c; plat_count_files, the system's directory listing: ~80 ms on Windows, where a stat
per file took 450-900 ms) and stops with a message box below 35000 files or without
nativeNX/system/app_shader/AppShaderPackage.mfx. MHGU_ROMFS_ANY=1 skips the check. Checked on Windows and Linux (WSL):
the full romfs starts; 12 files without the shader package, 51 and 4 with it get the message.

A black screen for good with a full romfs (#644, 2027-01-01, Linux, 0.25.4; 35531 files, no error in the log): the game
could not find sa/NX/root.arc (all its compiled shaders, 58.8 MB unpacked) nor its font, and says nothing about a file
it can't find. The log then has no "[shader] program cache", "[vk] pipeline list" or "[text]" line, while the game goes
on (its main thread in the frame limiter). Files under other capitals (sa/nx, eng/ARC) give the same log, down to the
guest addresses of the threads; a damaged archive does not (other addresses, and "[load] ... failed to load"). Which
names were wrong in the reporter's dump isn't known. The start's check now looks for six files by their exact names
(boot_files in main.c), not only AppShaderPackage.mfx, and refuses a romfs without root.arc.

Debug env: `MHGU_TRACE_SVC`, `MHGU_TRACE_IPC`, `MHGU_LOG_FILES`, `MHGU_FNPROF` (hot functions every 5 s),
`MHGU_FNTRACE=lo-hi[:n]` (calls into a guest address range, with caller and thread), `MHGU_DUMP_THREADS=<s>`
(every guest thread's wait state after s seconds), `MHGU_HLE_SKIP`, `MHGU_AUDIO_LOG`, `MHGU_AUDIO_TRACE=1` (once a
second: audio frames vs game updates, device queue underruns and pacing corrections, aux ring lag, voices in use /
playing; plus every voice that ended without playing (SKIP), only silently or cut short; `=2` every voice),
`MHGU_MOVIE_TRACE` (calls through the movie vtables), `MHGU_HIDDEN=1` (no visible window), `MHGU_SDL=bundled` (Linux: the built-in SDL even when the system's is as new), `MHGU_REGION=<n>` (GetRegionCode; default 2 Europe), `MHGU_NO_WRITE_WATCH=1` (Windows: no page write tracking, textures hashed as on Linux), `MHGU_INPUT="frame:BUTTON:frames,..."` (scripted
controller, frames = presented frames; e.g. `300:A:10`), `MHGU_NAME` (answers every text entry with that text at once),
`MHGU_CONTROL=ctl.txt` (drive a running game: append lines `A`, `DOWN 8`, `STICK_UP 60`, `shot name` -> shots/name.png;
`X 6 25` = X for 6 frames from 25 frames on, lines written together form a timed sequence; `fntrace lo hi n`;
`fnnew lo hi [learn ms]` = log only the first call of each function in [lo, hi) not seen while learning, to find what an
event runs; `peek` / `poke` / `memsave` / `find` for guest memory; `protect <addr> <size>` = that guest memory read-only,
so a wild write crashes at once with the writer named), `MHGU_POOL_LOG=1` (each NVN memory pool the game makes, with its
callers), `MHGU_QUICKHUNT=<quest number>` (from start-up
straight into that quest: A through the menus to the save's town, then the quest is ordered and departed on;
runtime/hle/quickhunt.c has how the game departs; `MHGU_QUICKHUNT=town` stops in the town), `MHGU_KILL_AFTER=<s>`
(the quest's large monster dies by one real hit that long into the quest), `MHGU_FORCE_EVENT=<n>` (the first quest-demo
lookup in entry n's own area plays it; both in quickhunt.c; a forced demo doesn't give the hunter back at its end: to
see a quest's demo as a player would, clear its seen bit instead, see "GPU pool at large render sizes"), `vpad` (control file:
attach an SDL virtual controller; `vpad <n> <button> <0|1>` presses its button), `MHGU_LOG_MOVES=1` (the player's actions and command table
changes, runtime/hle/movelog.c), `MHGU_EMTRACE=1/2/3` (large monster actions with their real-time length, height and
distance; 2: the position every update; 3: the monster object saved on 4 updates once a forced action is 200 up;
MHGU_CONTROL's `emact <group> <index>` starts an action, `emsweep <group> <first> <last>` each in turn;
`MHGU_EMTRACE_ZAKO=1`: small monsters' actions, targets, attention scores and rates; `MHGU_EMTRACE_POS=1`: large monsters' target
kinds and stall timers too; `MHGU_EMDUMP=1`: a large monster's object and status block to files once: runtime/hle/emtrace.c),
`MHGU_RATETRACE=1` (the attention score's rate for our hunter by the hunter's action, 0x2bb828) and `MHGU_AGGROTRACE=1` (aggro
adds by kind and slot, 0x29dd40), both runtime/hle/dummy.c, MHGU_CONTROL's `fntrace lo hi n r0lo r0hi` (only calls with r0 in that range: one object's
methods) and `interpwatch <addr> <file of function entries>` (runs those functions and all game code they call in the
interpreter, logging every instruction that changes the word at addr),
`MHGU_SHOT_AT=<frames>`, `MHGU_FPS=1`, `MHGU_VK_STATS=1`, `MHGU_VK_VALIDATION=1`, `MHGU_SYNC_SHADERS=1`, `MHGU_PIPE_WAIT_MS=n`, `MHGU_SKIP_LOG=1`, `MHGU_NO_PREWARM=1`,
`MHGU_NO_PROGRAM_CACHE=1`, `MHGU_SAVE_GLSL=1`.
`python tools/disasm.py <game dir> <addr | module:symbol> [count] [before]` disassembles guest code.

Plugin bug warnings (runtime/forge.c forge_guest_fault, interp.c gchk / bad_access, platform.h plat_touch_hook): the
port backs any untouched guest page with zeros, so a plugin's null / garbage pointer that crashes on the console
(Ryujinx) runs on here. Quiet `[forge] [WARN]` lines name it (MHGU_FORGE_LOG=error silences them):
`[forge] [WARN] foo.nro: 4-byte read at 0x00000008 (null page) by code at +0x1A4C (pc 03212A4C) r0=0 r1=.. lr=..`.
Detected, for code in a plugin's image (interpreted): any load / store below 0x10000 (the null page); one at
0x3C000000-0x43FFFFFF or 0xBC000000-0xC3FFFFFF (a float bit pattern: 0x3F800000 = 1.0f) that no region maps (the game's
heap counts as mapped); the first touch of any unmapped page, i.e. the fault that makes the port back it (size not
known, "unmapped page"). Not detected: later accesses in an unmapped 64 KB chunk after its first touch, other
unmapped addresses that the interpreter checks cannot see (outside the two float ranges) once their chunk is
backed, atomics (ldrex/strex), bad accesses by the game's own code or by host (HLE) functions, branches to bad
addresses, and a mapped but wrong pointer. Cost: one compare per interpreted load / store plus three thread-local
stores per interpreted instruction; recompiled code and mapped accesses are untouched (the fault hook runs only
when a page is first backed). Limits: once per (plugin, pc); at most 20 lines per plugin, then one "further memory
warnings ... suppressed" line; 128 sites tracked per plugin. Also WARN, once per site: a code patch that lands in
recompiled code is ignored (`foo.nro: code patch at main+0x... cannot apply to recompiled code: ignored`), and at
load `[forge] [WARN] foo.nro: import X is not provided (calls return 0)`. Failed hooks stay ERROR lines
(`Failed to hook ...`), as Forge's own.

Engine modules (runtime/engine_module.c, docs/ENGINE-MODULES.md; 2026-11-04): native libraries in engine_modules/ that extend
the port itself, loaded only when engine_modules/enabled.txt lists them, with no feature-specific seam in the port. Merged as
"engine plugins" (PR 242) and renamed before any release, since "plugin" already means a Forge plugin. Things the loader's own
test can't show: the renderer's atexit handler (nvn/vulkan/device.c exit_handler) is registered later, so it runs first and ends
the process with _exit: a module's shutdown is called from there, after vkDeviceWaitIdle and the pipeline cache. The API version
is an export (mhgu_engine_module_api) read before the entry is called: refused after the entry had run, a newer module could
have written past the host's table and left hooks into a library about to be unloaded. MhguHost.port_version is what a module
checks against the port's internals, which are not an API. The fault report names the modules that were loaded.

## Hitches from slow video memory (2026-12-26, issue #608)

An RTX 3050 Laptop (driver 546.30) hitched every ~28 frames: the transient memory ring sat in video memory the CPU can
write, parts of which take 15 - 24 ms per MB there instead of 0.2 - 0.4 (the reporter's measurements; not reproduced
here). exec.c now has two rings. What is only copied (textures, 1 MB a frame, and vertex cache refreshes) goes through
system RAM. What draws read in place stays in video memory, unless its write speed, measured when a chunk is new and at
its first two reuses, is below 300 MB/s at two places: then that ring moves to system RAM too, with a `[vk] video memory
is slow to write here` line in the log. `MHGU_RING_HOST=1` forces that, `0` never measures. GPU time a frame at 4K on an
RTX 5070 Ti, before / everything in system RAM / only the copies: town 1.05 / 1.14 / 1.05 ms, hunt 1.26 / 1.35 / 1.27.
AMD iGPU: no difference. The switch was tested with a made-up slow result. Not confirmed yet on the reporter's laptop.

## Frame generation: menu windows (2026-12-24)

The item box list's background slid away with the camera in generated frames: every untextured quad before the first
textured one counted as part of the 3D picture. Only screen-wide ones do now. With the camera moving as the box opens,
43% (Light) and 63% (FSR) of the list's pixels were wrong in a generated frame, now none. Menus that draw 3D models over a
scene (the Smithy's preview) have a rule of their own (fsr.c menu_take), not seen at work yet.

## Frame generation: review fixes (2026-12-23)

A second method, `Light` (docs/FSR-PORT.md), and fixes from a code review: the pacer when generation fails mid-frame,
the blended-depth rule limited to the 3D scene and to real blends, FG off back to 3 frames ahead and the game's state
in pipelines.bin, the display-rate check for every VSync mode, Light's edges, Light on Vulkan 1.1. Checked on an RX 9070
XT, Windows: quest 101 and the village, resizes, minimising, the menu, MHGU_VK11=1 with SGSR 2, FSR made to fail while
running; the validation layer reports the same with it off, on and failing. Light's shader was chosen offline against 28
real middle frames: 10% less error at moving edges than its first version, 20% fewer clearly wrong pixels there. Not looked
into: a present that blocks under FIFO holding the queue lock (driver dependent). Untested: other vendors and systems.

## FSR 3.1 frame generation (2026-12-22, branch feat/frame-generation)

`[Upscaler] FrameGeneration` (default Off), runtime/nvn/vulkan/framegen.c; how it works: docs/FSR-PORT.md. Checked on an
RX 9070 XT (Windows, 1280x720): quest 101 at ~34 real + 34 generated frames a second (36 without), presented 15 / 14 ms
apart. The validation layer (with synchronization validation) reports the same messages with it off and on: a shader
output without an attachment, one 1D image viewed as 2D, and PRESENT_AFTER_WRITE on the swapchain (all there before,
not fixed here). Untested: other vendors and systems, window resizes, a large monster in a fight, multiplayer.

## Recent players: recent-players.txt (2026-12-30)
A hunter's friend code only showed while they were in the hub (and in the menu only as a name), so the code of someone
who left, or whose game crashed yours, was gone. ldn.c recent_note_locked now appends a line (local time, code, name)
to recent-players.txt in the save folder when a hunter's hello (F_AUX 0xE9) comes, at once and with the file closed
again, so a crash right after doesn't lose it. One line a stay, another when the code or name in the hello changes, at
most 4, so a game that says a new one each time can't push the others out. At 64 KB (some 1000 lines) the older half
goes. Never in log.txt, which players post. Not in it: games with FriendRequests Off (they send no hello), crossplay
players, games older than link version 4. The code is what the other game says: a modified one can say another's.

## FSR 3.1: static on RADV fixed, faster filter, sharper textures (PR 629 + 630, 2026-12-30)
Issue #529: AMD's Vulkan backend put FSR's own textures in protected (encrypted) memory on RADV with TMZ (Phoenix APUs), so
they read back as noise. Protected types are now skipped (docs/FSR-PORT.md, "Static on RADV"). Confirmed by the PR's author
on a Legion Go; it can't be reproduced on NVIDIA or on Windows. On an older build `RADV_DEBUG=notmz` avoids it.

FFX now gets the GPU's wave sizes and so uses its Lanczos table on AMD: ~1 ms less a frame on a 9800X3D's graphics (Balanced
to 1920x1080, `gpuprof`, run-to-run noise ~0.5 ms). `MHGU_FSR_LUT=0`: the old filter. The texture LOD bias has the - 1 of AMD's
guide, NativeAA included (0 -> -1): `MHGU_FSR_LODBIAS=0` at NativeAA, -0.58 at Quality give the old look. Compared in town and
quest 101: more detail on the ground and wood, the HUD the same, a little more frame-to-frame change standing still (median
0.34-0.38 of 255, before 0.24-0.30). The validation layer reports the same as before on NVIDIA and AMD, frame generation on.
Untested: shimmer while moving (measured), Intel, Android.

`make test-fsr` (the backend's memory types, the upscaler's jobs) builds on Windows too: MinGW's header, and stand-ins for the
functions the memory test never calls.

## A mod's subsdk of up to 7.9 MB: SUBSDK2_BASE (#632, 2026-12-31)
Mods' subsdks had only the room between sdk and HLE_BASE (0x2D55000-0x3000000, 2732 KiB for all of them), and Definitive
Edition is about to outgrow it (6.0.0: 2268 KiB in memory). One that doesn't fit there now goes into the upper part of
the plugins' region (loader.c place_subsdk), Definitive Edition's always at 0x3615000, up to 0x3E00000 (8108 KiB).
- One that fits stays where it was. HLE_BASE and PLUGIN_BASE must not move: released Forge plugins (High Frame Rate Fixes,
  Lag Compensation, Partial Archives) know this port by Forge's functions at 0x3000000-0x3200000 and themselves above it.
- `add pc, pc, #imm` (all 645 of Definitive Edition's hook jumps) reaches the whole region from anywhere in main. A B / BL
  mostly doesn't: such a patch stops the game at start with a message, as it would run sdk's code otherwise.
- The first plugins' region then ends before the subsdk (g_plugin_end, 4.1 MB); plugins past it go to PLUGIN2_BASE, as before.
- Mods that look for Definitive Edition: better by its files (`nativeNX/mhgu_de`) or its patched words, which stay as it wrote
  them, than by its module's address (two here, others in emulators).
- Checked (hidden windows, Windows): 6.0.0 at its old address with the same log as before; copies of it made bigger with bss
  (2736 KiB and 8108 KiB) in quest 101 and in its own quests 11493 and 10790, with 256 test plugins, with KatSmithy, KatLib
  and the three plugins above; two subsdks (the game's subsdk0 as a mod's, and 6.0.0); 8112 KiB is refused. Not checked: a
  module whose code (not only its bss) is that big, multiplayer, Linux, Android.
