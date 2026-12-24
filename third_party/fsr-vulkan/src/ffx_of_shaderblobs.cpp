/*
 * Copyright (c) 2026 Q2RTX FSR Vulkan contributors
 * SPDX-License-Identifier: MIT
 */

// FidelityFX's blob accessor for optical flow (backends/shared/blob_accessors/ffx_opticalflow_shaderblobs.cpp) with the
// shaders compiled from the SDK's GLSL when first asked for. The macros are those of AMD's
// CMakeCompileOpticalflowShaders.txt and the size optimisation that of its FidelityFX_SC run.
#include <FidelityFX/host/ffx_util.h>
#include "ffx_opticalflow_shaderblobs.h"
#include "opticalflow/ffx_opticalflow_private.h"

#include "ffx_fg_glsl.h"
#include "ffx_glsl_blob.hpp"

namespace {

// the pass's shader (without "opticalflow/ffx_opticalflow_" and ".glsl"), or NULL
const char* passShader(FfxOpticalflowPass pass)
{
    switch (pass) {
    case FFX_OPTICALFLOW_PASS_PREPARE_LUMA: return "prepare_luma_pass";
    case FFX_OPTICALFLOW_PASS_GENERATE_OPTICAL_FLOW_INPUT_PYRAMID: return "compute_luminance_pyramid_pass";
    case FFX_OPTICALFLOW_PASS_GENERATE_SCD_HISTOGRAM: return "generate_scd_histogram_pass";
    case FFX_OPTICALFLOW_PASS_COMPUTE_SCD_DIVERGENCE: return "compute_scd_divergence_pass";
    case FFX_OPTICALFLOW_PASS_COMPUTE_OPTICAL_FLOW_ADVANCED_V5: return "compute_optical_flow_advanced_pass_v5";
    case FFX_OPTICALFLOW_PASS_FILTER_OPTICAL_FLOW_V5: return "filter_optical_flow_pass_v5";
    case FFX_OPTICALFLOW_PASS_SCALE_OPTICAL_FLOW_ADVANCED_V5: return "scale_optical_flow_advanced_pass_v5";
    default: return nullptr;
    }
}

// (pass, FFX_HALF, HDR_COLOR_INPUT) -> blob
Entry* table[FFX_OPTICALFLOW_PASS_COUNT][2][2];

const Entry* get(FfxOpticalflowPass pass, uint32_t options)
{
    const char* shader = passShader(pass);
    if (!shader) return nullptr;
    const int half = options & OPTICALFLOW_SHADER_PERMUTATION_ALLOW_FP16 ? 1 : 0;
    const int hdr = options & OPTICALFLOW_HDR_COLOR_INPUT ? 1 : 0;  // wave64 selects the same SPIR-V

    const std::vector<std::string> defs = {"FFX_GPU=1", "FFX_GLSL=1", std::string("FFX_HALF=") + (half ? "1" : "0"),
                                           std::string("FFX_OPTICALFLOW_OPTION_HDR_COLOR_INPUT=") + (hdr ? "1" : "0")};
    const std::string glsl = std::string("opticalflow/ffx_opticalflow_") + shader + ".glsl";
    return cachedBlob(table[pass][half][hdr], glsl.c_str(), defs,
                      "fsr3 " + glsl + (half ? " half" : "") + (hdr ? " hdr" : ""), ffxFsrFgGlslFile, ffxFsrFgGlslHash());
}

}  // namespace

FfxErrorCode opticalflowGetPermutationBlobByIndex(
    FfxOpticalflowPass passId,
    uint32_t permutationOptions,
    FfxShaderBlob* outBlob)
{
    // the first request starts all the passes' builds in parallel, so context creation waits for the slowest one only
    static std::once_flag once;
    std::call_once(once, [permutationOptions] {
        for (int pass = 0; pass < FFX_OPTICALFLOW_PASS_COUNT; pass++)
            if (passShader((FfxOpticalflowPass)pass))
                std::thread([pass, permutationOptions] { get((FfxOpticalflowPass)pass, permutationOptions); }).detach();
    });
    const Entry* e = get(passId, permutationOptions);
    if (!e) {
        memset(outBlob, 0, sizeof(FfxShaderBlob));
        return FFX_ERROR_BACKEND_API_ERROR;
    }
    memcpy(outBlob, &e->blob, sizeof(FfxShaderBlob));
    return FFX_OK;
}

FfxErrorCode opticalflowIsWave64(uint32_t permutationOptions, bool& isWave64)
{
    isWave64 = FFX_CONTAINS_FLAG(permutationOptions, OPTICALFLOW_SHADER_PERMUTATION_FORCE_WAVE64);
    return FFX_OK;
}
