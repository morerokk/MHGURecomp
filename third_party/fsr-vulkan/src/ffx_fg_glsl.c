/*
 * Copyright (c) 2026 Q2RTX FSR Vulkan contributors
 * SPDX-License-Identifier: MIT
 */

/* The GLSL of AMD's FidelityFX SDK 1.1.4 frame interpolation and optical flow as data in the executable: their pass
 * shaders and their own headers. The core headers and SPD they include are the upscaler's (ffx_fsr3_glsl.c), looked up
 * there. Kept apart from that table so that the upscaler's hash (its cached shaders' key) does not change. The
 * directories come from the Makefile (FFX_GPU_DIR, FFX_VK_SHADER_DIR, relative to where the compiler runs). */
#include <string.h>

#include "ffx_fg_glsl.h"
#include "ffx_fsr3_glsl.h"

#define EMBED(n, dir, file)                                                                                         \
    __asm__(".pushsection .rodata\n.globl ffx_fg_glsl_" #n "\nffx_fg_glsl_" #n ":\n.incbin \"" dir "/" file "\"\n" \
            ".globl ffx_fg_glsl_" #n "_end\nffx_fg_glsl_" #n "_end:\n.popsection");                                 \
    extern const char ffx_fg_glsl_##n[], ffx_fg_glsl_##n##_end[];
#define ROW(n, dir, file) {file, ffx_fg_glsl_##n, ffx_fg_glsl_##n##_end},

#define HEADERS(X)                                                                                                     \
    X(0, FFX_GPU_DIR, "frameinterpolation/ffx_frameinterpolation.h")                                                   \
    X(1, FFX_GPU_DIR, "frameinterpolation/ffx_frameinterpolation_callbacks_glsl.h")                                    \
    X(2, FFX_GPU_DIR, "frameinterpolation/ffx_frameinterpolation_common.h")                                            \
    X(3, FFX_GPU_DIR, "frameinterpolation/ffx_frameinterpolation_compute_game_vector_field_inpainting_pyramid.h")      \
    X(4, FFX_GPU_DIR, "frameinterpolation/ffx_frameinterpolation_compute_inpainting_pyramid.h")                        \
    X(5, FFX_GPU_DIR, "frameinterpolation/ffx_frameinterpolation_debug_view.h")                                        \
    X(6, FFX_GPU_DIR, "frameinterpolation/ffx_frameinterpolation_disocclusion_mask.h")                                 \
    X(7, FFX_GPU_DIR, "frameinterpolation/ffx_frameinterpolation_game_motion_vector_field.h")                          \
    X(8, FFX_GPU_DIR, "frameinterpolation/ffx_frameinterpolation_inpainting.h")                                        \
    X(9, FFX_GPU_DIR, "frameinterpolation/ffx_frameinterpolation_optical_flow_vector_field.h")                         \
    X(10, FFX_GPU_DIR, "frameinterpolation/ffx_frameinterpolation_reconstruct_dilated_velocity_and_previous_depth.h")  \
    X(11, FFX_GPU_DIR, "frameinterpolation/ffx_frameinterpolation_reconstruct_previous_depth.h")                       \
    X(12, FFX_GPU_DIR, "frameinterpolation/ffx_frameinterpolation_resources.h")                                        \
    X(13, FFX_GPU_DIR, "frameinterpolation/ffx_frameinterpolation_setup.h")                                            \
    X(14, FFX_GPU_DIR, "opticalflow/ffx_opticalflow_callbacks_glsl.h")                                                 \
    X(15, FFX_GPU_DIR, "opticalflow/ffx_opticalflow_common.h")                                                         \
    X(16, FFX_GPU_DIR, "opticalflow/ffx_opticalflow_compute_luminance_pyramid.h")                                      \
    X(17, FFX_GPU_DIR, "opticalflow/ffx_opticalflow_compute_optical_flow_v5.h")                                        \
    X(18, FFX_GPU_DIR, "opticalflow/ffx_opticalflow_compute_scd_divergence.h")                                         \
    X(19, FFX_GPU_DIR, "opticalflow/ffx_opticalflow_filter_optical_flow_v5.h")                                         \
    X(20, FFX_GPU_DIR, "opticalflow/ffx_opticalflow_generate_scd_histogram.h")                                         \
    X(21, FFX_GPU_DIR, "opticalflow/ffx_opticalflow_prepare_luma.h")                                                   \
    X(22, FFX_GPU_DIR, "opticalflow/ffx_opticalflow_resources.h")                                                      \
    X(23, FFX_GPU_DIR, "opticalflow/ffx_opticalflow_scale_optical_flow_advanced_v5.h")

#define PASSES(X)                                                                                                                 \
    X(40, FFX_VK_SHADER_DIR, "frameinterpolation/ffx_frameinterpolation_compute_game_vector_field_inpainting_pyramid_pass.glsl")  \
    X(41, FFX_VK_SHADER_DIR, "frameinterpolation/ffx_frameinterpolation_compute_inpainting_pyramid_pass.glsl")                    \
    X(42, FFX_VK_SHADER_DIR, "frameinterpolation/ffx_frameinterpolation_debug_view_pass.glsl")                                    \
    X(43, FFX_VK_SHADER_DIR, "frameinterpolation/ffx_frameinterpolation_disocclusion_mask_pass.glsl")                             \
    X(44, FFX_VK_SHADER_DIR, "frameinterpolation/ffx_frameinterpolation_game_motion_vector_field_pass.glsl")                      \
    X(45, FFX_VK_SHADER_DIR, "frameinterpolation/ffx_frameinterpolation_inpainting_pass.glsl")                                    \
    X(46, FFX_VK_SHADER_DIR, "frameinterpolation/ffx_frameinterpolation_optical_flow_vector_field_pass.glsl")                     \
    X(47, FFX_VK_SHADER_DIR, "frameinterpolation/ffx_frameinterpolation_pass.glsl")                                               \
    X(48, FFX_VK_SHADER_DIR, "frameinterpolation/ffx_frameinterpolation_reconstruct_and_dilate_pass.glsl")                        \
    X(49, FFX_VK_SHADER_DIR, "frameinterpolation/ffx_frameinterpolation_reconstruct_previous_depth_pass.glsl")                    \
    X(50, FFX_VK_SHADER_DIR, "frameinterpolation/ffx_frameinterpolation_setup_pass.glsl")                                         \
    X(51, FFX_VK_SHADER_DIR, "opticalflow/ffx_opticalflow_compute_luminance_pyramid_pass.glsl")                                   \
    X(52, FFX_VK_SHADER_DIR, "opticalflow/ffx_opticalflow_compute_optical_flow_advanced_pass_v5.glsl")                            \
    X(53, FFX_VK_SHADER_DIR, "opticalflow/ffx_opticalflow_compute_scd_divergence_pass.glsl")                                      \
    X(54, FFX_VK_SHADER_DIR, "opticalflow/ffx_opticalflow_filter_optical_flow_pass_v5.glsl")                                      \
    X(55, FFX_VK_SHADER_DIR, "opticalflow/ffx_opticalflow_generate_scd_histogram_pass.glsl")                                      \
    X(56, FFX_VK_SHADER_DIR, "opticalflow/ffx_opticalflow_prepare_luma_pass.glsl")                                                \
    X(57, FFX_VK_SHADER_DIR, "opticalflow/ffx_opticalflow_scale_optical_flow_advanced_pass_v5.glsl")

HEADERS(EMBED)
PASSES(EMBED)

static const struct { const char *name, *begin, *end; } files[] = {HEADERS(ROW) PASSES(ROW)};

static const char *file_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

const char *ffxFsrFgGlslFile(const char *name, size_t *length) {
    for (int pass = 0; pass < 2; pass++)  // (the exact name, then the file name: headers include their neighbours by it)
        for (size_t i = 0; i < sizeof files / sizeof *files; i++) {
            if (strcmp(pass ? file_name(name) : name, pass ? file_name(files[i].name) : files[i].name)) continue;
            *length = (size_t)(files[i].end - files[i].begin);
            return files[i].begin;
        }
    return ffxFsr3GlslFile(name, length);
}

uint64_t ffxFsrFgGlslHash(void) {
    static uint64_t cached;
    if (cached) return cached;
    uint64_t h = ffxFsr3GlslHash();
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) {
        for (const char *p = files[i].name; *p; p++) h = (h ^ (uint8_t)*p) * 0x100000001B3ull;
        for (const char *p = files[i].begin; p < files[i].end; p++) h = (h ^ (uint8_t)*p) * 0x100000001B3ull;
    }
    return cached = h | 1;  // (all threads compute the same value)
}
