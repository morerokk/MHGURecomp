# fsr-vulkan (vendored subset)

AMD FidelityFX Super Resolution 3.1.4 **temporal upscaler** and the SDK's **frame interpolation** 1.1.3 + **optical
flow** 1.1.2, native Vulkan, for MHGU Recomp's Vulkan renderer (`runtime/nvn/vulkan/fsr.c` uses the upscaler,
`runtime/nvn/vulkan/framegen.c` frame generation).

- Upstream: https://github.com/FireBurn/FSR-Vulkan, commit `c64f093404125e960813f95f1996c14780f0dd69`
  ("Validate finite FSR3 frame generation inputs"), MIT.
- That port pins AMD FidelityFX SDK **v1.1.4** (MIT, Copyright (c) 2024 Advanced Micro Devices, Inc.) with its
  documented Linux / compute-only patches; see `UPSTREAM.md`, `NOTICE.md`, `LICENSE.txt` and
  `upstream/ffx-1.1.4/sdk/LICENSE.txt` (all kept unchanged).
- Shaders: compiled from the GLSL under `upstream/ffx-1.1.4/sdk/src/backends/vk/shaders/fsr3upscaler/` at run time,
  with shaderc, when a permutation is first requested (`src/ffx_fsr3_shaderblobs.cpp`, with the same macros and size
  optimisation as AMD's FidelityFX_SC run; compiled modules are cached on disk by the host). The GLSL and the headers it
  includes are embedded in the executable (`src/ffx_fsr3_glsl.c`). No pre-built SPIR-V, no shader compiler at build time.
  Frame interpolation and optical flow work the same way (`src/ffx_fi_shaderblobs.cpp`, `src/ffx_of_shaderblobs.cpp`,
  `src/ffx_fg_glsl.c`), with the macros of AMD's `CMakeCompile{Frameinterpolation,Opticalflow}Shaders.txt`. Their GLSL
  has its own table and hash, so that the upscaler's cached shaders stay valid. For every FI, OF and upscaler pass and
  option value (FP16 on and off, Vulkan 1.1 and 1.2) the reflection matched that of AMD's pre-built headers exactly.

## What is kept

| Path | What |
|---|---|
| `include/ffx_vk_portable.h`, `src/ffx_vk_portable.c`, `src/ffx_vk_fsr3_portable.cpp` | the port's public C API (`ffxVkPortableUpscaleContext*`, `ffxVkPortableFrameGenerationContext*`) |
| `src/ffx_{fsr3,fi,of}_shaderblobs.cpp`, `src/ffx_glsl_blob.hpp` | replace AMD's blob accessors: GLSL -> SPIR-V + reflection on demand (the `.hpp` is what they share) |
| `src/ffx_{fsr3,fg}_glsl.{c,h}` | the embedded GLSL: upscaler; frame interpolation and optical flow |
| `upstream/ffx-1.1.4/sdk/include/FidelityFX/host/*`, `.../gpu/{ffx_core*,ffx_common_types,fsr1,spd,fsr3upscaler,frameinterpolation,opticalflow}` | AMD headers the hosts and shaders use |
| `upstream/ffx-1.1.4/sdk/src/{shared,components/{fsr3upscaler,frameinterpolation,opticalflow},backends/shared,backends/vk/ffx_vk.cpp}` | AMD host schedulers + Vulkan backend |
| `upstream/ffx-1.1.4/sdk/src/backends/vk/shaders/{fsr3upscaler,frameinterpolation,opticalflow}` | the GLSL passes (10, 11, 7) |
| `upstream/ffx-1.1.4/CURRENT_SHA256SUMS` | the port's hash manifest filtered to the kept files (108/108 verified) |

## What was dropped

AMD's combined FSR 3 host (`components/fsr3`, not needed: the wrapper drives frame interpolation and optical flow
itself), the frame interpolation swapchain (Win32), FSR 4 v07 provider and assets contract,
the pre-built SPIR-V headers (`generated/`, 200 files, ~19 MB), the SDK 2.3.0 / FSR 3.1.5-3.1.6 scaffold
(`upstream/ffx-2.3.0`, `generated/ffx-2.3.0`), AMD's `.cpp` blob accessors for the three effects, ray-regeneration and
radiance-cache contracts, temporal-lifecycle helper, frame-generation presenter policy, tests, examples,
capability probe, CI, the vulkaninfo JSON, the port's README/PUBLISHING docs and its CMakeLists (replaced by
`CMakeLists.txt` here). No AMD binaries, no FSR 4 weights.

## Local changes

- `src/ffx_vk_fsr3_portable.cpp`: frame-generation code guarded by `FFX_VK_PORTABLE_HAS_FSR3_FRAMEGEN` (the Makefile
  sets it; without it the four `ffxVkPortableFrameGeneration*` entry points return `FFX_VK_PORTABLE_ERROR_UNSUPPORTED`).
  Creation of a frame generation context fails when a pipeline cannot be built (AMD's FI and OF sources ignore
  `fpCreatePipeline`'s result, which matters with shaders compiled at run time).
- The upstream port's loader shim (for programs that load Vulkan at run time) is not part of this subset; MHGU Recomp
  links the Vulkan loader.
- `CMakeLists.txt` (new): one static library `ffx_vulkan_fsr3_upscaler`.

## Using frame generation

Per rendered frame: `...ContextPrepare` then `...ContextRecordDispatch` (submitted in that order), same `frameId`
(consecutive: a gap or a decrease resets the interpolation history), same source image. Set `structSize` on every image passed,
**also on an unused `distortionField`** (upstream's validator rejects it otherwise).

| Image | Size | Usage | Notes |
|---|---|---|---|
| interpolation source (`currentColor`, or `hudlessColor`) | display | SAMPLED, TRANSFER_SRC | `interpolationSourceFormat`, which `currentColor` must also have |
| `depth`, `motionVectors` | render | SAMPLED | |
| `output` | display | SAMPLED, STORAGE (+ what presenting needs) | `outputFormat`; alpha comes out 0 |

`state` says the layout the image is in, and it is returned to it: `COMPUTE_READ` = SHADER_READ_ONLY_OPTIMAL,
`GENERIC_READ` and `UNORDERED_ACCESS` = GENERAL. The backend's barriers only wait for compute and transfer work on those:
the caller makes graphics writes visible itself. Device features the shaders declare: `shaderStorageImageWriteWithoutFormat`,
`shaderStorageImageReadWithoutFormat`, `shaderStorageImageExtendedFormats`, subgroup quad and arithmetic operations in
compute shaders.
