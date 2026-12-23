// Advanced SIMD (NEON) helpers for recompiled code: the operations the lifter (tools/neon.py) lowers to calls.
#pragma once
#include "cpu.h"

// ARMv8 AES on q registers given as their first d register number
void neon_aese(Cpu *c, int d, int m);
void neon_aesd(Cpu *c, int d, int m);
void neon_aesmc(Cpu *c, int d, int m);
void neon_aesimc(Cpu *c, int d, int m);

// Advanced SIMD "two registers, miscellaneous" instruction w (ARM ARM A7.4.5): 1 when done, 0 when not supported
// (the crypto ones, VRECPE / VRSQRTE on integers, half-precision lanes); then nothing was written.
int neon_2misc(Cpu *c, uint32_t w);

// Advanced SIMD "three registers of different lengths" instruction w (ARM ARM A7.4.2), the whole group: 1 when done,
// 0 when the encoding is UNDEFINED (an odd Q register included); then nothing was written.
int neon_3diff(Cpu *c, uint32_t w);

// The rest of Advanced SIMD data processing, the same way (0: UNDEFINED, or not on the Switch's Cortex-A57:
// half-precision lanes, VQRDMLAH / VQRDMLSH; the SHA instructions are not supported either).
int neon_3same(Cpu *c, uint32_t w);   // three registers of the same length (A7.4.1)
int neon_scalar(Cpu *c, uint32_t w);  // two registers and a scalar (A7.4.3)
int neon_shift(Cpu *c, uint32_t w);   // two registers and a shift amount (A7.4.4)
