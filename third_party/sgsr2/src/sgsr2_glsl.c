/*
 * The GLSL of Qualcomm's SGSR 2 (the two 2-pass-fs shaders) as data in the
 * executable. SGSR2_GLSL_DIR comes from the Makefile; the files are kept
 * verbatim next to this source and compiled with shaderc when first used. The embedded bytes are named
 * sgsr2_glsl_data_* so they do not clash with the accessor functions sgsr2_glsl_convert/upscale.
 */
#include <string.h>

#include "sgsr2_glsl.h"

#ifdef __APPLE__
// (Mach-O: no .pushsection; C symbols carry a leading underscore)
#define EMBED(n, file)                                                                                  \
    __asm__(".section __TEXT,__const\n.globl _sgsr2_glsl_data_" #n "\n_sgsr2_glsl_data_" #n ":\n.incbin \"" \
            SGSR2_GLSL_DIR "/" file "\"\n.globl _sgsr2_glsl_data_" #n "_end\n_sgsr2_glsl_data_" #n       \
            "_end:\n.text");                                                                            \
    extern const char sgsr2_glsl_data_##n[], sgsr2_glsl_data_##n##_end[];
#else
#define EMBED(n, file)                                                                                  \
    __asm__(".pushsection .rodata\n.globl sgsr2_glsl_data_" #n "\nsgsr2_glsl_data_" #n ":\n.incbin \"" \
            SGSR2_GLSL_DIR "/" file "\"\n.globl sgsr2_glsl_data_" #n "_end\nsgsr2_glsl_data_" #n       \
            "_end:\n.popsection");                                                                      \
    extern const char sgsr2_glsl_data_##n[], sgsr2_glsl_data_##n##_end[];
#endif

EMBED(convert, "sgsr2_convert.fs")
EMBED(upscale, "sgsr2_upscale.fs")

const char *sgsr2_glsl_convert(size_t *len) {
    *len = (size_t)(sgsr2_glsl_data_convert_end - sgsr2_glsl_data_convert);
    return sgsr2_glsl_data_convert;
}
const char *sgsr2_glsl_upscale(size_t *len) {
    *len = (size_t)(sgsr2_glsl_data_upscale_end - sgsr2_glsl_data_upscale);
    return sgsr2_glsl_data_upscale;
}
