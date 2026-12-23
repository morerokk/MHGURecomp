// Advanced SIMD (NEON) helpers called by recompiled code (runtime/neon_rt.h): the ARMv8 AES instructions, and the
// "two registers, miscellaneous" and "three registers of different lengths" groups (also the interpreter's).
// The state is the 16 bytes of a q register, column-major as in FIPS-197 (byte i = row i % 4, column i / 4).
#include "neon_rt.h"

static const uint8_t sbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82, 0xc9,
    0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f,
    0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15, 0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07,
    0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3,
    0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58,
    0xcf, 0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8, 0x51, 0xa3,
    0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec, 0x5f,
    0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73, 0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88,
    0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac,
    0x62, 0x91, 0x95, 0xe4, 0x79, 0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a,
    0xae, 0x08, 0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a, 0x70,
    0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11,
    0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf, 0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42,
    0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16};

static uint8_t inv_sbox[256];
static void init_inv(void) {  // (concurrent first calls write the same values)
    static volatile int done;
    if (done) return;
    for (int i = 0; i < 256; i++) inv_sbox[sbox[i]] = (uint8_t)i;
    done = 1;
}

static uint8_t xt(uint8_t b) { return (uint8_t)((b << 1) ^ ((b & 0x80) ? 0x1b : 0)); }
static uint8_t mul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    while (b) { if (b & 1) r ^= a; a = xt(a); b >>= 1; }
    return r;
}

static void load(Cpu *c, int d, uint8_t s[16]) { memcpy(s, &c->v.d[d], 16); }
static void store(Cpu *c, int d, const uint8_t s[16]) { memcpy(&c->v.d[d], s, 16); }

void neon_aese(Cpu *c, int d, int m) {
    uint8_t a[16], k[16], o[16];
    load(c, d, a), load(c, m, k);
    for (int i = 0; i < 16; i++) a[i] ^= k[i];
    for (int col = 0; col < 4; col++)
        for (int row = 0; row < 4; row++) o[row + 4 * col] = sbox[a[row + 4 * ((col + row) & 3)]];
    store(c, d, o);
}

void neon_aesd(Cpu *c, int d, int m) {
    init_inv();
    uint8_t a[16], k[16], o[16];
    load(c, d, a), load(c, m, k);
    for (int i = 0; i < 16; i++) a[i] ^= k[i];
    for (int col = 0; col < 4; col++)
        for (int row = 0; row < 4; row++) o[row + 4 * ((col + row) & 3)] = inv_sbox[a[row + 4 * col]];
    store(c, d, o);
}

void neon_aesmc(Cpu *c, int d, int m) {
    uint8_t a[16], o[16];
    load(c, m, a);
    for (int col = 0; col < 4; col++) {
        uint8_t *x = a + 4 * col, *y = o + 4 * col;
        y[0] = mul(x[0], 2) ^ mul(x[1], 3) ^ x[2] ^ x[3];
        y[1] = x[0] ^ mul(x[1], 2) ^ mul(x[2], 3) ^ x[3];
        y[2] = x[0] ^ x[1] ^ mul(x[2], 2) ^ mul(x[3], 3);
        y[3] = mul(x[0], 3) ^ x[1] ^ x[2] ^ mul(x[3], 2);
    }
    store(c, d, o);
}

void neon_aesimc(Cpu *c, int d, int m) {
    uint8_t a[16], o[16];
    load(c, m, a);
    for (int col = 0; col < 4; col++) {
        uint8_t *x = a + 4 * col, *y = o + 4 * col;
        y[0] = mul(x[0], 14) ^ mul(x[1], 11) ^ mul(x[2], 13) ^ mul(x[3], 9);
        y[1] = mul(x[0], 9) ^ mul(x[1], 14) ^ mul(x[2], 11) ^ mul(x[3], 13);
        y[2] = mul(x[0], 13) ^ mul(x[1], 9) ^ mul(x[2], 14) ^ mul(x[3], 11);
        y[3] = mul(x[0], 11) ^ mul(x[1], 13) ^ mul(x[2], 9) ^ mul(x[3], 14);
    }
    store(c, d, o);
}

// ---------------------------------------------------------------- two registers, miscellaneous
// The whole group for the interpreter (runtime/interp.c two_misc, and so the JIT) and for the forms the lifter does not
// write out inline. Lanes as in interp.c: d registers numbered 0..31, a q register by its first d.
#define BITS(w, lo, n) (((w) >> (lo)) & ((1u << (n)) - 1u))
#define BIT(w, i) (((w) >> (i)) & 1u)
#define QREG(v, x) (((x) << 4) | (v))
static inline uint64_t lget(Cpu *c, uint32_t d, uint32_t i, uint32_t size) {
    switch (size) {
    case 8: return c->v.b[d * 8 + i];
    case 16: return c->v.h[d * 4 + i];
    case 32: return c->v.s[d * 2 + i];
    default: return c->v.d[d + i];
    }
}
static inline void lset(Cpu *c, uint32_t d, uint32_t i, uint32_t size, uint64_t v) {
    switch (size) {
    case 8: c->v.b[d * 8 + i] = (uint8_t)v; break;
    case 16: c->v.h[d * 4 + i] = (uint16_t)v; break;
    case 32: c->v.s[d * 2 + i] = (uint32_t)v; break;
    default: c->v.d[d + i] = v; break;
    }
}
static inline int64_t sx(uint64_t v, uint32_t size) { return size == 64 ? (int64_t)v : (int64_t)(v << (64 - size)) >> (64 - size); }
static inline uint64_t lmask(uint32_t size) { return size == 64 ? ~0ull : (1ull << size) - 1; }
static uint64_t sat_s(Cpu *c, int64_t v, uint32_t size) {  // saturate to a signed lane (FPSCR.QC when clipped)
    int64_t hi = (int64_t)((1ull << (size - 1)) - 1), lo = -hi - 1;
    if (v > hi) { v = hi; c->fpscr |= 1u << 27; }
    if (v < lo) { v = lo; c->fpscr |= 1u << 27; }
    return (uint64_t)v & lmask(size);
}
static uint64_t sat_u(Cpu *c, int64_t v, uint32_t size) {
    int64_t hi = (int64_t)lmask(size);
    if (v > hi) { v = hi; c->fpscr |= 1u << 27; }
    if (v < 0) { v = 0; c->fpscr |= 1u << 27; }
    return (uint64_t)v;
}
static float neon_fround(float f, uint32_t mode) {  // 0 nearest even, 1 ties away, 2 -inf, 3 +inf, 4 zero
    f = nftz(f);
    if (f != f) return u2f(0x7FC00000u);
    float r = mode == 0 ? nearbyintf(f) : mode == 1 ? roundf(f) : mode == 2 ? floorf(f) : mode == 3 ? ceilf(f) : truncf(f);
    return copysignf(r, f);  // (-0.4 rounds to -0)
}

// Two registers, miscellaneous (ARM ARM A7.4.5): A = bits 17:16, B = bits 10:6 (op = bits 10:7, then Q). With A = 1
// bit 10 is F (float lanes) and bits 9:7 the operation.
int neon_2misc(Cpu *c, uint32_t w) {
    uint32_t sz = BITS(w, 18, 2), size = 8u << sz, A = BITS(w, 16, 2), op = BITS(w, 7, 4), Q = BIT(w, 6);
    uint32_t d = QREG(BITS(w, 12, 4), BIT(w, 22)), m = QREG(BITS(w, 0, 4), BIT(w, 5)), nd = Q ? 2 : 1;
    if (sz == 3) return 0;
    uint32_t cnt = (Q ? 128 : 64) / size, wide = size * 2;
    uint64_t t[16], mk = lmask(size);
    if (A == 0 && (op == 4 || op == 5 || op == 0xC || op == 0xD)) {  // VPADDL / VPADAL (bit 7: unsigned)
        uint32_t k = cnt / 2;
        for (uint32_t i = 0; i < k; i++) {
            uint64_t a = lget(c, m, 2 * i, size), b = lget(c, m, 2 * i + 1, size);
            uint64_t s = BIT(w, 7) ? a + b : (uint64_t)(sx(a, size) + sx(b, size));
            t[i] = ((op >= 0xC ? lget(c, d, i, wide) : 0) + s) & lmask(wide);
        }
        for (uint32_t i = 0; i < k; i++) lset(c, d, i, wide, t[i]);
        return 1;
    }
    if (A == 2 && op == 0) {  // VSWP
        for (uint32_t i = 0; i < nd; i++) { uint64_t x = c->v.d[d + i]; c->v.d[d + i] = c->v.d[m + i]; c->v.d[m + i] = x; }
        return 1;
    }
    if (A == 2 && (op == 4 || op == 5)) {  // VMOVN (op 4, Q 0) / VQMOVUN (op 4, Q 1) / VQMOVN (op 5; Q: unsigned)
        uint32_t k = 64 / size;
        for (uint32_t i = 0; i < k; i++) {
            uint64_t a = lget(c, m, i, wide);
            if (op == 4 && !Q) t[i] = a & mk;
            else if (op == 5 && Q) {
                t[i] = a > mk ? mk : a;
                if (a > mk) c->fpscr |= 1u << 27;
            }
            else t[i] = op == 4 ? sat_u(c, sx(a, wide), size) : sat_s(c, sx(a, wide), size);
        }
        for (uint32_t i = 0; i < k; i++) lset(c, d, i, size, t[i]);
        return 1;
    }
    if (A == 2 && op == 6 && !Q) {  // VSHLL (shift = the lane size)
        uint32_t k = 64 / size;
        for (uint32_t i = 0; i < k; i++) t[i] = (lget(c, m, i, size) << size) & lmask(wide);
        for (uint32_t i = 0; i < k; i++) lset(c, d, i, wide, t[i]);
        return 1;
    }
    if (A == 2 && (op == 0xC || op == 0xE) && !Q && size == 16) {  // VCVT.F16.F32 Dd, Qm / VCVT.F32.F16 Qd, Dm
        if (op == 0xC) {
            for (uint32_t i = 0; i < 4; i++) {
                float f = nftz(c->v.f[m * 2 + i]);
                t[i] = f != f ? 0x7E00u : f2h(f);
            }
            for (uint32_t i = 0; i < 4; i++) c->v.h[d * 4 + i] = (uint16_t)t[i];
        } else {
            for (uint32_t i = 0; i < 4; i++) {
                float f = h2f(c->v.h[m * 4 + i]);
                t[i] = f != f ? 0x7FC00000u : f2u(f);
            }
            for (uint32_t i = 0; i < 4; i++) c->v.s[d * 2 + i] = (uint32_t)t[i];
        }
        return 1;
    }
    if (A == 2 && op >= 8 && op != 0xC && op != 0xE && size == 32) {  // VRINTN / X / A / Z / M / P (ARMv8)
        static const uint8_t mode[8] = {0, 0, 1, 4, 9, 2, 9, 3};  // (X: the standard FPSCR's nearest)
        uint32_t k = Q ? 4 : 2, md = mode[op & 7];
        if (md == 9) return 0;
        for (uint32_t i = 0; i < k; i++) t[i] = f2u(neon_fround(c->v.f[m * 2 + i], md));
        for (uint32_t i = 0; i < k; i++) c->v.s[d * 2 + i] = (uint32_t)t[i];
        return 1;
    }
    if (A == 3 && op <= 7 && size == 32) {  // VCVTA / VCVTN / VCVTP / VCVTM to integer (ARMv8; bit 7: unsigned)
        static const uint8_t mode[4] = {1, 0, 3, 2};
        uint32_t k = Q ? 4 : 2, md = mode[BITS(w, 8, 2)];
        for (uint32_t i = 0; i < k; i++) {
            double r = neon_fround(c->v.f[m * 2 + i], md);
            t[i] = BIT(w, 7) ? vcvt_u32_f64(r) : vcvt_s32_f64(r);
        }
        for (uint32_t i = 0; i < k; i++) c->v.s[d * 2 + i] = (uint32_t)t[i];
        return 1;
    }
    if (A == 0 && op == 0xB) {  // VMVN
        for (uint32_t i = 0; i < nd; i++) t[i] = ~c->v.d[m + i];
        for (uint32_t i = 0; i < nd; i++) c->v.d[d + i] = t[i];
        return 1;
    }
    if (A == 2 && (op == 2 || op == 3)) {  // VUZP / VZIP
        uint64_t a[16], b[16], r[32];
        for (uint32_t i = 0; i < cnt; i++) { a[i] = lget(c, d, i, size); b[i] = lget(c, m, i, size); }
        for (uint32_t i = 0; i < cnt; i++) {
            if (op == 3) { r[2 * i] = a[i]; r[2 * i + 1] = b[i]; }
            else {
                uint32_t e = 2 * i, o = 2 * i + 1;
                r[i] = e < cnt ? a[e] : b[e - cnt];
                r[cnt + i] = o < cnt ? a[o] : b[o - cnt];
            }
        }
        for (uint32_t i = 0; i < cnt; i++) { lset(c, d, i, size, r[i]); lset(c, m, i, size, r[cnt + i]); }
        return 1;
    }
    if (A == 2 && op == 1) {  // VTRN
        for (uint32_t i = 0; i < cnt; i += 2) {
            uint64_t x = lget(c, d, i + 1, size), y = lget(c, m, i, size);
            lset(c, d, i + 1, size, y);
            lset(c, m, i, size, x);
        }
        return 1;
    }
    if (A == 3 && BITS(w, 9, 2) == 3 && size == 32) {  // VCVT float <-> integer
        uint32_t opb = BITS(w, 7, 2), k = Q ? 4 : 2;
        for (uint32_t i = 0; i < k; i++) {
            uint32_t s = c->v.s[m * 2 + i];
            t[i] = opb == 0 ? f2u((float)(int32_t)s) : opb == 1 ? f2u((float)s) : opb == 2 ? vcvt_s32_f32(u2f(s)) : vcvt_u32_f32(u2f(s));
        }
        for (uint32_t i = 0; i < k; i++) c->v.s[d * 2 + i] = (uint32_t)t[i];
        return 1;
    }
    uint32_t F = BIT(w, 10), op3 = BITS(w, 7, 3);  // (A = 1)
    for (uint32_t i = 0; i < cnt; i++) {
        uint64_t a = lget(c, m, i, size), r;
        int64_t sa = sx(a, size);
        if (A == 0 && op == 0xA && size == 8) r = (uint64_t)__builtin_popcount((uint32_t)a);  // VCNT
        else if (A == 0 && op <= 2) {  // VREV64 / VREV32 / VREV16
            uint32_t per = (op == 0 ? 64 : op == 1 ? 32 : 16) / size;
            r = lget(c, m, (i / per) * per + (per - 1 - i % per), size);
        } else if (A == 0 && (op == 8 || op == 9)) {  // VCLS / VCLZ
            uint64_t v = op == 8 && sa < 0 ? ~a & mk : a;
            uint32_t n = 0;
            while (n < size && !((v >> (size - 1 - n)) & 1)) n++;
            r = op == 8 ? n - 1 : n;
        } else if (A == 0 && (op == 0xE || op == 0xF)) r = sat_s(c, op == 0xE ? (sa < 0 ? -sa : sa) : -sa, size);  // VQABS / VQNEG
        else if (A == 1 && (op3 == 6 || op3 == 7) && F && size == 32) r = op3 == 6 ? a & 0x7FFFFFFFu : a ^ 0x80000000u;  // VABS / VNEG float
        else if (A == 1 && (op3 == 6 || op3 == 7) && !F) r = op3 == 6 ? (uint64_t)(sa < 0 ? -sa : sa) : (uint64_t)-sa;
        else if (A == 3 && BITS(w, 8, 3) == 5 && size == 32) {  // VRECPE / VRSQRTE float
            r = f2u(BIT(w, 7) ? vrsqrte_f(u2f((uint32_t)a)) : vrecpe_f(u2f((uint32_t)a)));
        } else if (A == 1 && op3 <= 4 && F && size == 32) {  // VCGT / VCGE / VCEQ / VCLE / VCLT #0 (float)
            float f = nftz(u2f((uint32_t)a));
            int x = op3 == 0 ? f > 0.0f : op3 == 1 ? f >= 0.0f : op3 == 2 ? f == 0.0f : op3 == 3 ? f <= 0.0f : f < 0.0f;
            r = x ? 0xFFFFFFFFu : 0;
        } else if (A == 1 && op3 <= 4 && !F) {  // ... #0 (integer)
            int x = op3 == 0 ? sa > 0 : op3 == 1 ? sa >= 0 : op3 == 2 ? sa == 0 : op3 == 3 ? sa <= 0 : sa < 0;
            r = x ? mk : 0;
        } else {
            return 0;  // (unsupported: nothing written)
        }
        t[i] = r & mk;
    }
    for (uint32_t i = 0; i < cnt; i++) lset(c, d, i, size, t[i]);
    return 1;
}

// ---------------------------------------------------------------- three registers of different lengths
static int64_t qadd(Cpu *c, int64_t a, int64_t b, uint32_t size) {  // a + b saturated to a signed lane (FPSCR.QC)
    int64_t s;
    if (__builtin_add_overflow(a, b, &s)) {  // (64-bit lanes only)
        c->fpscr |= 1u << 27;
        return a < 0 ? INT64_MIN : INT64_MAX;
    }
    return sx(sat_s(c, s, size), size);
}

// Three registers of different lengths (ARM ARM A7.4.2): the operation is bits 11:8, U is bit 24, the size bits 21:20
// (3: other groups). Long forms are Qd, Dn, Dm; wide ones (VADDW / VSUBW) Qd, Qn, Dm; narrow ones (V{R}ADDHN /
// V{R}SUBHN) Dd, Qn, Qm. Every result lane is made before one is written: d may be n, m or half of either.
int neon_3diff(Cpu *c, uint32_t w) {
    uint32_t sz = BITS(w, 20, 2), size = 8u << sz, wide = size * 2, A = BITS(w, 8, 4), U = BIT(w, 24), cnt = 64 / size;
    uint32_t d = QREG(BITS(w, 12, 4), BIT(w, 22)), n = QREG(BITS(w, 16, 4), BIT(w, 7)), m = QREG(BITS(w, 0, 4), BIT(w, 5));
    int narrow = A == 4 || A == 6, wide_n = A == 1 || A == 3;
    if (sz == 3 || A == 0xF) return 0;
    if ((narrow ? n | m : wide_n ? d | n : d) & 1) return 0;  // (the Q operands)
    if ((A == 9 || A == 0xB || A == 0xD) && (U || sz == 0)) return 0;  // (VQDMLAL / VQDMLSL / VQDMULL: S16, S32)
    if (A == 0xE && (U || sz == 1)) return 0;  // (polynomial VMULL: P8, and P64 with ARMv8's AES)
    if (A == 0xE && sz == 2) {  // VMULL.P64
        uint64_t a = c->v.d[n], b = c->v.d[m], lo = 0, hi = 0;
        for (uint32_t i = 0; i < 64; i++)
            if ((b >> i) & 1) { lo ^= a << i; hi ^= i ? a >> (64 - i) : 0; }
        c->v.d[d] = lo;
        c->v.d[d + 1] = hi;
        return 1;
    }
    uint64_t t[8];
    for (uint32_t i = 0; i < cnt; i++) {
        uint64_t a = lget(c, n, i, narrow || wide_n ? wide : size), b = lget(c, m, i, narrow ? wide : size), r;
        if (!U && !narrow && A != 0xE) {  // (lanes widened by their sign)
            if (!wide_n) a = (uint64_t)sx(a, size);
            b = (uint64_t)sx(b, size);
        }
        switch (A) {
        case 0: case 1: r = a + b; break;  // VADDL / VADDW
        case 2: case 3: r = a - b; break;  // VSUBL / VSUBW
        case 4: r = (a + b + (U ? 1ull << (size - 1) : 0)) >> size; break;  // VADDHN / VRADDHN
        case 6: r = (a - b + (U ? 1ull << (size - 1) : 0)) >> size; break;  // VSUBHN / VRSUBHN
        case 5: case 7:  // VABAL / VABDL
            r = (int64_t)a > (int64_t)b ? a - b : b - a;
            if (A == 5) r += lget(c, d, i, wide);
            break;
        case 8: r = lget(c, d, i, wide) + a * b; break;  // VMLAL
        case 0xA: r = lget(c, d, i, wide) - a * b; break;  // VMLSL
        case 0xC: r = a * b; break;  // VMULL
        case 0xE:  // VMULL.P8
            r = 0;
            for (uint32_t k = 0; k < 8; k++) if ((b >> k) & 1) r ^= a << k;
            break;
        default: {  // VQDMLAL / VQDMLSL / VQDMULL: the doubled product saturates, then the sum
            int64_t p = (int64_t)(a * b), acc = sx(lget(c, d, i, wide), wide);
            p = qadd(c, p, p, wide);  // (never the lowest value, so -p is fine)
            r = (uint64_t)(A == 0xD ? p : qadd(c, acc, A == 9 ? p : -p, wide));
        }
        }
        t[i] = r;
    }
    for (uint32_t i = 0; i < cnt; i++) lset(c, d, i, narrow ? size : wide, t[i]);
    return 1;
}
