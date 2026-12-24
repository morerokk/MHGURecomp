/*
 * Copyright (c) 2026 Q2RTX FSR Vulkan contributors
 * SPDX-License-Identifier: MIT
 */

// FidelityFX's blob accessor for the FSR 3.1 upscaler (backends/shared/blob_accessors/ffx_fsr3upscaler_shaderblobs.cpp)
// with the shaders compiled from the SDK's GLSL when first asked for, instead of read from pre-built SPIR-V headers.
// The macros and the size optimisation are those of AMD's FidelityFX_SC run (one blob per pass, FFX_HALF and the six
// permutation options). The reflection FfxShaderBlob carries (names, bindings, counts) is read from the SPIR-V: the
// resources the optimised module still uses, named by the same shader compiled without optimisation (which strips names).
#include <FidelityFX/host/ffx_util.h>
#include "ffx_fsr3upscaler_shaderblobs.h"
#include "fsr3upscaler/ffx_fsr3upscaler_private.h"

#include "ffx_glsl_blob.hpp"

namespace {

struct PassInfo {
    const char* glsl;
    bool        half;  // has an FFX_HALF=1 build (the others ignore FSR3UPSCALER_SHADER_PERMUTATION_ALLOW_FP16)
};

const PassInfo passes[] = {
    {"ffx_fsr3upscaler_prepare_inputs_pass.glsl", false},
    {"ffx_fsr3upscaler_luma_pyramid_pass.glsl", false},
    {"ffx_fsr3upscaler_shading_change_pyramid_pass.glsl", false},
    {"ffx_fsr3upscaler_shading_change_pass.glsl", true},
    {"ffx_fsr3upscaler_prepare_reactivity_pass.glsl", true},
    {"ffx_fsr3upscaler_luma_instability_pass.glsl", false},
    {"ffx_fsr3upscaler_accumulate_pass.glsl", true},
    {"ffx_fsr3upscaler_rcas_pass.glsl", false},
    {"ffx_fsr3upscaler_debug_view_pass.glsl", false},
    {"ffx_fsr3upscaler_autogen_reactive_pass.glsl", true},
};

// index into passes, or -1
int passIndex(FfxFsr3UpscalerPass pass)
{
    switch (pass) {
    case FFX_FSR3UPSCALER_PASS_PREPARE_INPUTS: return 0;
    case FFX_FSR3UPSCALER_PASS_LUMA_PYRAMID: return 1;
    case FFX_FSR3UPSCALER_PASS_SHADING_CHANGE_PYRAMID: return 2;
    case FFX_FSR3UPSCALER_PASS_SHADING_CHANGE: return 3;
    case FFX_FSR3UPSCALER_PASS_PREPARE_REACTIVITY: return 4;
    case FFX_FSR3UPSCALER_PASS_LUMA_INSTABILITY: return 5;
    case FFX_FSR3UPSCALER_PASS_ACCUMULATE:
    case FFX_FSR3UPSCALER_PASS_ACCUMULATE_SHARPEN: return 6;
    case FFX_FSR3UPSCALER_PASS_RCAS: return 7;
    case FFX_FSR3UPSCALER_PASS_DEBUG_VIEW: return 8;
    case FFX_FSR3UPSCALER_PASS_GENERATE_REACTIVE: return 9;
    default: return -1;
    }
}

// (pass shader, FFX_HALF, the six option bits) -> blob
Entry* table[10][2][64];

const Entry* get(FfxFsr3UpscalerPass pass, uint32_t options)
{
    const int       index = passIndex(pass);
    const PassInfo& info = passes[index];
    const int       half = info.half && (options & FSR3UPSCALER_SHADER_PERMUTATION_ALLOW_FP16) ? 1 : 0;
    const uint32_t  key = options & 0x3F;  // wave64 selects the same SPIR-V (only the subgroup size at pipeline creation differs)

    static const char* const optionNames[6] = {"REPROJECT_USE_LANCZOS_TYPE", "HDR_COLOR_INPUT", "LOW_RESOLUTION_MOTION_VECTORS",
                                               "JITTERED_MOTION_VECTORS", "INVERTED_DEPTH", "APPLY_SHARPENING"};
    std::vector<std::string> defs = {"FFX_GPU=1", "FFX_GLSL=1", std::string("FFX_HALF=") + (half ? "1" : "0"),
        "FFX_FSR3UPSCALER_OPTION_UPSAMPLE_SAMPLERS_USE_DATA_HALF=0", "FFX_FSR3UPSCALER_OPTION_ACCUMULATE_SAMPLERS_USE_DATA_HALF=0",
        "FFX_FSR3UPSCALER_OPTION_REPROJECT_SAMPLERS_USE_DATA_HALF=1", "FFX_FSR3UPSCALER_OPTION_POSTPROCESSLOCKSTATUS_SAMPLERS_USE_DATA_HALF=0",
        "FFX_FSR3UPSCALER_OPTION_UPSAMPLE_USE_LANCZOS_TYPE=2"};
    for (int i = 0; i < 6; i++)
        defs.push_back(std::string("FFX_FSR3UPSCALER_OPTION_") + optionNames[i] + (key >> i & 1 ? "=1" : "=0"));
    return cachedBlob(table[index][half][key], info.glsl, defs,
                      std::string("fsr3 ") + info.glsl + (half ? " half" : "") + " options " + std::to_string(key),
                      ffxFsr3GlslFile, ffxFsr3GlslHash());
}

}  // namespace

FfxErrorCode fsr3UpscalerGetPermutationBlobByIndex(
    FfxFsr3UpscalerPass passId,
    uint32_t permutationOptions,
    FfxShaderBlob* outBlob)
{
    // The first request starts the other passes' builds in parallel (the first one's options, sharpening only for its
    // pass: what getPipelinePermutationFlags gives them), so the context creation waits for the slowest one only.
    static std::once_flag once;
    std::call_once(once, [permutationOptions] {
        for (int pass = 0; pass < FFX_FSR3UPSCALER_PASS_TCR_AUTOGENERATE; pass++) {
            uint32_t o = permutationOptions & ~(uint32_t)FSR3UPSCALER_SHADER_PERMUTATION_ENABLE_SHARPENING;
            if (pass == FFX_FSR3UPSCALER_PASS_ACCUMULATE_SHARPEN) o |= FSR3UPSCALER_SHADER_PERMUTATION_ENABLE_SHARPENING;
            std::thread([pass, o] { get((FfxFsr3UpscalerPass)pass, o); }).detach();
        }
    });
    const Entry* e = passIndex(passId) >= 0 ? get(passId, permutationOptions) : nullptr;
    if (!e) {
        memset(outBlob, 0, sizeof(FfxShaderBlob));
        return FFX_ERROR_BACKEND_API_ERROR;
    }
    memcpy(outBlob, &e->blob, sizeof(FfxShaderBlob));
    return FFX_OK;
}

FfxErrorCode fsr3UpscalerIsWave64(uint32_t permutationOptions, bool& isWave64)
{
    isWave64 = FFX_CONTAINS_FLAG(permutationOptions, FSR3UPSCALER_SHADER_PERMUTATION_FORCE_WAVE64);
    return FFX_OK;
}
