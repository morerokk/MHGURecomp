/*
 * Copyright (c) 2026 Q2RTX FSR Vulkan contributors
 * SPDX-License-Identifier: MIT
 */

#ifndef FFX_FG_GLSL_H
#define FFX_FG_GLSL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The FSR 3.1 frame interpolation and optical flow GLSL, embedded in the executable (ffx_fg_glsl.c): the text of a pass
 * shader ("frameinterpolation/ffx_frameinterpolation_<pass>_pass.glsl", "opticalflow/...") or of a header it includes,
 * NULL when unknown. */
const char *ffxFsrFgGlslFile(const char *name, size_t *length);
/* A hash of all of it (and of the core headers): part of the key of the host's compiled-shader cache. */
uint64_t ffxFsrFgGlslHash(void);

#ifdef __cplusplus
}
#endif

#endif
