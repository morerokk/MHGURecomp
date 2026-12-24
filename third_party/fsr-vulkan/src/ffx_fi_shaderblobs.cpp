/*
 * Copyright (c) 2026 Q2RTX FSR Vulkan contributors
 * SPDX-License-Identifier: MIT
 */

// FidelityFX's blob accessor for frame interpolation (backends/shared/blob_accessors/
// ffx_frameinterpolation_shaderblobs.cpp) with the shaders compiled from the SDK's GLSL when first asked for. The
// macros are those of AMD's CMakeCompileFrameinterpolationShaders.txt and the size optimisation that of its
// FidelityFX_SC run (one blob per pass, FFX_HALF and the three permutation options).
#include <FidelityFX/host/ffx_util.h>
#include "ffx_frameinterpolation_shaderblobs.h"
#include "frameinterpolation/ffx_frameinterpolation_private.h"

#include "ffx_fg_glsl.h"
#include "ffx_glsl_blob.hpp"

namespace {

// the pass's shader (without "frameinterpolation/ffx_frameinterpolation_" and ".glsl"), or NULL
const char* passShader(FfxFrameInterpolationPass pass)
{
    switch (pass) {
    case FFX_FRAMEINTERPOLATION_PASS_RECONSTRUCT_AND_DILATE: return "reconstruct_and_dilate_pass";
    case FFX_FRAMEINTERPOLATION_PASS_SETUP: return "setup_pass";
    case FFX_FRAMEINTERPOLATION_PASS_RECONSTRUCT_PREV_DEPTH: return "reconstruct_previous_depth_pass";
    case FFX_FRAMEINTERPOLATION_PASS_GAME_MOTION_VECTOR_FIELD: return "game_motion_vector_field_pass";
    case FFX_FRAMEINTERPOLATION_PASS_OPTICAL_FLOW_VECTOR_FIELD: return "optical_flow_vector_field_pass";
    case FFX_FRAMEINTERPOLATION_PASS_DISOCCLUSION_MASK: return "disocclusion_mask_pass";
    case FFX_FRAMEINTERPOLATION_PASS_INTERPOLATION: return "pass";
    case FFX_FRAMEINTERPOLATION_PASS_INPAINTING_PYRAMID: return "compute_inpainting_pyramid_pass";
    case FFX_FRAMEINTERPOLATION_PASS_INPAINTING: return "inpainting_pass";
    case FFX_FRAMEINTERPOLATION_PASS_GAME_VECTOR_FIELD_INPAINTING_PYRAMID: return "compute_game_vector_field_inpainting_pyramid_pass";
    case FFX_FRAMEINTERPOLATION_PASS_DEBUG_VIEW: return "debug_view_pass";
    default: return nullptr;
    }
}

// (pass, FFX_HALF, the three option bits) -> blob
Entry* table[FFX_FRAMEINTERPOLATION_PASS_COUNT][2][8];

const Entry* get(FfxFrameInterpolationPass pass, uint32_t options)
{
    const char* shader = passShader(pass);
    if (!shader) return nullptr;
    const int      half = options & FRAMEINTERPOLATION_SHADER_PERMUTATION_ALLOW_FP16 ? 1 : 0;
    const uint32_t key = options & 7;  // wave64 selects the same SPIR-V

    static const char* const optionNames[3] = {"LOW_RES_MOTION_VECTORS", "JITTER_MOTION_VECTORS", "INVERTED_DEPTH"};
    std::vector<std::string> defs = {"FFX_GPU=1", "FFX_GLSL=1", std::string("FFX_HALF=") + (half ? "1" : "0"),
        "FFX_FRAMEINTERPOLATION_OPTION_UPSAMPLE_SAMPLERS_USE_DATA_HALF=0",
        "FFX_FRAMEINTERPOLATION_OPTION_ACCUMULATE_SAMPLERS_USE_DATA_HALF=0",
        "FFX_FRAMEINTERPOLATION_OPTION_REPROJECT_SAMPLERS_USE_DATA_HALF=1",
        "FFX_FRAMEINTERPOLATION_OPTION_POSTPROCESSLOCKSTATUS_SAMPLERS_USE_DATA_HALF=0",
        "FFX_FRAMEINTERPOLATION_OPTION_UPSAMPLE_USE_LANCZOS_TYPE=2"};
    for (int i = 0; i < 3; i++)
        defs.push_back(std::string("FFX_FRAMEINTERPOLATION_OPTION_") + optionNames[i] + (key >> i & 1 ? "=1" : "=0"));
    const std::string glsl = std::string("frameinterpolation/ffx_frameinterpolation_") + shader + ".glsl";
    return cachedBlob(table[pass][half][key], glsl.c_str(), defs,
                      "fsr3 " + glsl + (half ? " half" : "") + " options " + std::to_string(key), ffxFsrFgGlslFile,
                      ffxFsrFgGlslHash());
}

}  // namespace

FfxErrorCode frameInterpolationGetPermutationBlobByIndex(FfxFrameInterpolationPass passId,
    FfxBindStage,
    uint32_t permutationOptions, FfxShaderBlob* outBlob)
{
    // the first request starts all the passes' builds in parallel, so context creation waits for the slowest one only
    static std::once_flag once;
    std::call_once(once, [permutationOptions] {
        for (int pass = 0; pass < FFX_FRAMEINTERPOLATION_PASS_COUNT; pass++)
            if (passShader((FfxFrameInterpolationPass)pass))
                std::thread([pass, permutationOptions] { get((FfxFrameInterpolationPass)pass, permutationOptions); }).detach();
    });
    const Entry* e = get(passId, permutationOptions);
    if (!e) {
        memset(outBlob, 0, sizeof(FfxShaderBlob));
        return FFX_ERROR_BACKEND_API_ERROR;
    }
    memcpy(outBlob, &e->blob, sizeof(FfxShaderBlob));
    return FFX_OK;
}

FfxErrorCode frameInterpolationIsWave64(uint32_t permutationOptions, bool& isWave64)
{
    isWave64 = FFX_CONTAINS_FLAG(permutationOptions, FRAMEINTERPOLATION_SHADER_PERMUTATION_FORCE_WAVE64);
    return FFX_OK;
}
