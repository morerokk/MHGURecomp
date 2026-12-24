"""Differential test of the lifter: instructions sampled from a module's reachable code are run on Unicorn (the
reference) and as lifted C (tools/test_harness.c) from the same random register / memory state, and every
register, flag, VFP register and the scratch memory are compared.

Usage: test_lift.py <nso> <base> [--tests N] [--vectors K] [--seed S] [--only REGEX] [--interp | --interp-ops]
--interp runs the same instructions through the interpreter (runtime/interp.c) instead; --interp-ops through the
pre-decoded ops its runs use (interp_exec_op); --jit as the JIT's x86-64 code (interp_exec_jit: runtime/interp_jit.h).
--neon-misc tests a fixed battery (neon_misc_words: NEON two-register misc, VTBL / VTBX) instead of the module's words,
with a known-input state first (SPECIAL_F lanes) and then --vectors random ones; the module only gives the image.
--neon-3diff: the same for the NEON "three registers of different lengths" group (neon_3diff_words), on --vectors states
of random and boundary lanes; its UNDEFINED encodings must be refused by Unicorn (but VQDMULL with U = 1, which
only Capstone refuses) and by what is tested.
--neon-3same / --neon-scalar / --neon-shift: the same for the groups "three registers of the same length", "two
registers and a scalar" and "two registers and a shift amount" (neon_group_words). What Capstone refuses must be
refused; so must what the Switch's Cortex-A57 has not (half-precision lanes, ARMv8.1) and the SHA instructions (not
supported).
Needs clang on PATH (MSYS2 UCRT64). Exit status 0 when everything matches.
"""
import argparse
import collections
import os
import platform
import random
import re
import struct
import subprocess
import sys

import capstone
import unicorn as uc
from unicorn import arm_const as A

from gen import Module

DATA = 0x40000000
DATA_SIZE = 0x2000
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


def pattern():
    out = bytearray(DATA_SIZE)
    x = 12345
    for i in range(DATA_SIZE):
        x = (x * 1103515245 + 12345) & 0xFFFFFFFF
        out[i] = (x >> 16) & 0xFF
    return bytes(out)


PATTERN = pattern()
NICE_F = [0.0, -0.0, 1.0, -1.0, 0.5, 2.0, 3.25, -7.75, 100.0, 1e-3, 65536.5, 1e9, -1e9, 2147483648.0,
          4294967296.0, float('inf'), float('-inf'), 1e-40]


def rand_float(rng):
    r = rng.random()
    if r < 0.3:
        return rng.choice(NICE_F)
    if r < 0.8:
        return rng.uniform(-1000, 1000)
    return rng.uniform(-1e6, 1e6)


def f32bits(f):
    return struct.unpack('<I', struct.pack('<f', f))[0]


def f64bits(f):
    return struct.unpack('<Q', struct.pack('<d', f))[0]


def rand_state(rng, mem_insn):
    regs = []
    for i in range(15):
        if mem_insn and rng.random() < 0.6:
            regs.append((DATA + 0x1000 + rng.randrange(-0x400, 0x400)) & ~3)
        elif mem_insn:
            regs.append(rng.randrange(0, 0x100) & ~3)
        else:
            r = rng.random()
            if r < 0.25:
                regs.append(rng.randrange(0, 64))
            elif r < 0.35:
                regs.append(rng.choice([0, 1, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0xFFFF, 0x10000]))
            else:
                regs.append(rng.getrandbits(32))
    flags = rng.getrandbits(4)  # NZCV
    q = rng.getrandbits(1)
    ge = rng.getrandbits(4)
    fpscr = rng.getrandbits(4) << 28
    d = []
    for i in range(32):
        r = rng.random()
        if r < 0.5:
            d.append(f32bits(rand_float(rng)) | (f32bits(rand_float(rng)) << 32))
        elif r < 0.85:
            d.append(f64bits(rand_float(rng)))
        else:
            d.append(rng.getrandbits(64))
    return regs, flags, q, ge, fpscr, d


MEM_MN = re.compile(r'^(ldr|str|ldm|stm|push|pop|vldr|vstr|vldm|vstm|vpush|vpop|vld|vst|swp|lda|stl|ldrex|strex|pld)')

# --neon-misc: fixed words instead of the module's, run from CODE. Every encoding of the Advanced SIMD "two registers,
# miscellaneous" group (ARM ARM A7.4.5: A = bits 17:16, B = bits 10:6, size = bits 19:18) Capstone accepts, in place
# (q8 <- q8: f3f90460, VCGT.F32 q8, q8, #0, aborted the interpreter in a Forge plugin's vectorized loop) and between
# registers, then VTBL / VTBX of every length (they share the group's top bits). Not here: the crypto ones and the
# VRECPE / VRSQRTE estimates (ARM's tables; the port divides exactly).
CODE = 0x50000000
MISC_SKIP = re.compile(r'^(aes|sha|vrecpe|vrsqrte)')
SPECIAL_F = [0.0, -0.0, 1.0, -1.0, 1e-40, -1e-40, float('inf'), float('-inf'), float('nan'), 0.5, -2.5, 3e9, -3e9,
             65504.0, 1e-5, 2.5, -0.4, 1.5, 2147483520.0, -2147483904.0]


def neon_misc_words(cs):
    out = []
    for A in range(4):
        for B in range(32):
            for sz in range(3):
                for D, Vd, M, Vm in ((1, 0, 1, 0), (1, 0, 1, 2)):
                    w = 0xF3B00000 | D << 22 | sz << 18 | A << 16 | Vd << 12 | B << 6 | M << 5 | Vm
                    dis = next(cs.disasm(struct.pack('<I', w), CODE), None)
                    if dis is None or MISC_SKIP.match(dis.mnemonic) or w in out:
                        continue
                    if 'f16' in dis.mnemonic and dis.mnemonic not in ('vcvt.f16.f32', 'vcvt.f32.f16'):
                        continue  # (ARMv8.2 half-precision lanes: not on the Switch's A57)
                    if dis.mnemonic[:4] in ('vtrn', 'vuzp', 'vzip') and Vm == Vd:
                        continue  # (UNPREDICTABLE in place)
                    out.append(w)
    for length in range(4):
        for tbx in range(2):  # VTBL / VTBX d16, {d18...}, d20
            out.append(0xF3F20800 | length << 8 | 1 << 7 | tbx << 6 | 1 << 5 | 4)
    assert 0xF3F90460 in out
    return out


# --neon-3diff: the "three registers of different lengths" group (ARM ARM A7.4.2), by operation (bits 11:8) and U.
# f2e001a2, VADDW.S32 q8, q8, d18, stopped the interpreter in a Forge plugin's vectorized loop.
DIFF3 = {0: ('vaddl', 'vaddl'), 1: ('vaddw', 'vaddw'), 2: ('vsubl', 'vsubl'), 3: ('vsubw', 'vsubw'),
         4: ('vaddhn', 'vraddhn'), 5: ('vabal', 'vabal'), 6: ('vsubhn', 'vrsubhn'), 7: ('vabdl', 'vabdl'),
         8: ('vmlal', 'vmlal'), 9: ('vqdmlal', None), 10: ('vmlsl', 'vmlsl'), 11: ('vqdmlsl', None),
         12: ('vmull', 'vmull'), 13: ('vqdmull', None), 14: ('vmull.p', None), 15: (None, None)}
Dis = collections.namedtuple('Dis', 'mnemonic op_str')


def neon_3diff_words():
    """(word, Dis, valid) for every operation, U and size, with every d, n, m out of d16..d19 (each overlap of the
    64-bit and 128-bit operands, and odd Q registers) and a few from both halves of the register file."""
    regs = [(d, n, m) for d in range(16, 20) for n in range(16, 20) for m in range(16, 20)]
    regs += [(2, 20, 8), (30, 4, 27), (8, 29, 15), (31, 31, 31), (15, 14, 12), (0, 31, 31)]
    out = []
    for op in range(16):
        for u in range(2):
            for sz in range(3):
                for d, n, m in regs:
                    w = 0xF2800000 | u << 24 | (d >> 4) << 22 | sz << 20 | (n & 15) << 16 | (d & 15) << 12 | op << 8 | \
                        (n >> 4) << 7 | (m >> 4) << 5 | (m & 15)
                    name = DIFF3[op][u]
                    q = (n, m) if op in (4, 6) else (d, n) if op in (1, 3) else (d,)  # (the Q operands: even)
                    valid = name is not None and not any(r & 1 for r in q) and \
                        not (name.startswith('vqdm') and sz == 0) and not (name == 'vmull.p' and sz == 1)
                    typ = ('' if name == 'vmull.p' else 'i' if op in (4, 6) else 'su'[u]) + \
                        ('64' if op == 14 and sz == 2 else str((16 if op in (4, 6) else 8) << sz))
                    out.append((w, Dis(f'{name}{"" if name == "vmull.p" else "."}{typ}' if name else 'undefined',
                                       f'd{d}, d{n}, d{m}'), valid))
    assert any(w == 0xF2E001A2 and v for w, _, v in out)
    return out


# --neon-3same, --neon-scalar, --neon-shift: every encoding of the group on a few register sets (distinct, in place, half
# of a wide operand, odd Q registers, both halves of the register file)
NOT_A57 = re.compile(r'^(vqrdmla|vqrdmls|sha)|f16')


def neon_group_words(group, cs):
    """(word, Dis, valid) as neon_3diff_words; valid: Capstone knows it and the Cortex-A57 has it (SHA left out)."""
    def vd(r): return (r >> 4) << 22 | (r & 15) << 12
    def vn(r): return (r >> 4) << 7 | (r & 15) << 16
    def vm(r): return (r >> 4) << 5 | (r & 15)
    words = []
    if group == '3same':
        regs = [(16, 18, 20), (16, 16, 18), (16, 18, 16), (16, 18, 18), (16, 16, 16), (17, 19, 21), (16, 19, 20),
                (16, 18, 31), (2, 20, 8), (30, 4, 26)]
        words = [0xF2000000 | u << 24 | sz << 20 | op << 8 | q << 6 | b << 4 | vd(d) | vn(n) | vm(m)
                 for u in range(2) for op in range(16) for b in range(2) for sz in range(4) for q in range(2)
                 for d, n, m in regs]
    elif group == 'scalar':
        regs = [(16, 18, m) for m in range(32)] + [(0, 2, 2), (2, 0, 18), (0, 0, 0), (0, 0, 16), (1, 2, 3), (2, 1, 19),
                                                    (0, 1, 1), (0, 1, 0), (2, 20, 8), (30, 4, 26), (31, 31, 31)]
        words = [0xF2800040 | u << 24 | sz << 20 | op << 8 | vd(d) | vn(n) | vm(m)
                 for u in range(2) for op in range(16) for sz in range(3) for d, n, m in regs]
    else:
        for imm in range(8, 128):  # (L:imm6; below 8: a modified immediate)
            regs = [(16, 20)]
            if imm in (8, 9, 13, 15, 16, 19, 31, 32, 35, 50, 63, 64, 65, 99, 127):
                regs += [(16, 16), (16, 17), (17, 16), (17, 17), (2, 24), (30, 4), (31, 31)]
            words += [0xF2800010 | u << 24 | (imm & 63) << 16 | op << 8 | (imm >> 6) << 7 | q << 6 | vd(d) | vm(m)
                      for u in range(2) for op in range(16) for q in range(2) for d, m in regs]
    out = []
    for w in words:
        dis = next(cs.disasm(struct.pack('<I', w), CODE), None)
        out.append((w, Dis(dis.mnemonic, dis.op_str) if dis else Dis('undefined', ''),
                    dis is not None and not NOT_A57.search(dis.mnemonic)))
    return out


def lanes_state(rng):
    """Random registers; each D register random bits, or lanes of one size at and around the signed / unsigned
    ends or as small as shift counts, or floats."""
    regs, flags, q, ge, fpscr, _ = rand_state(rng, False)
    d = []
    for i in range(32):
        size = rng.choice((8, 16, 32, 64, 0, 1, 1))
        if not size:
            d.append(rng.getrandbits(64))
            continue
        if size == 1:
            f = [f32bits(rng.choice(SPECIAL_F) if rng.random() < 0.4 else rand_float(rng)) for _ in range(2)]
            d.append(f[0] | f[1] << 32)
            continue
        top = 1 << (size - 1)
        v = 0
        for k in range(64 // size):
            x = rng.choice((0, 1, 2, top - 1, top, top + 1, 2 * top - 1, 2 * top - 2, top >> 1, rng.getrandbits(size),
                            rng.randrange(-size - 2, size + 3) & (2 * top - 1)))
            v |= x << (k * size)
        d.append(v)
    return regs, flags, q, ge, fpscr, d


def known_state(rng):
    """Random registers, the D registers' float lanes from SPECIAL_F in turn (d16 / d17: 0, -0, 1, -1)."""
    regs, flags, q, ge, fpscr, _ = rand_state(rng, False)
    n = len(SPECIAL_F)
    d = [f32bits(SPECIAL_F[(2 * i) % n]) | f32bits(SPECIAL_F[(2 * i + 1) % n]) << 32 for i in range(32)]
    d = d[16:] + d[:16]
    return regs, flags, q, ge, fpscr, d


class Runner:
    def __init__(self, m):
        self.m = m
        mu = uc.Uc(uc.UC_ARCH_ARM, uc.UC_MODE_ARM)
        try:
            mu.ctl_set_cpu_model(uc.arm_const.UC_CPU_ARM_MAX)
        except Exception:
            pass
        size = (len(m.nso.image) + 0xFFFF) & ~0xFFFF
        mu.mem_map(m.base, size)
        mu.mem_write(m.base, bytes(m.nso.image))
        mu.mem_map(DATA, DATA_SIZE)
        mu.mem_map(CODE, 0x10000)
        mu.hook_add(uc.UC_HOOK_MEM_UNMAPPED, self.on_unmapped)
        self.writes_outside = False
        mu.hook_add(uc.UC_HOOK_MEM_WRITE, self.on_write)
        # VFP on: CPACR cp10/cp11 full access, FPEXC.EN
        mu.reg_write(A.UC_ARM_REG_C1_C0_2, mu.reg_read(A.UC_ARM_REG_C1_C0_2) | (0xF << 20))
        mu.reg_write(A.UC_ARM_REG_FPEXC, 0x40000000)
        self.mu = mu
        self.lazy = set()

    def on_unmapped(self, mu, access, addr, size, value, data):
        page = addr & ~0xFFF
        for p in (page, (addr + size - 1) & ~0xFFF):
            if p not in self.lazy:
                mu.mem_map(p, 0x1000)
                self.lazy.add(p)
        return True

    def on_write(self, mu, access, addr, size, value, data):
        if not (DATA <= addr and addr + size <= DATA + DATA_SIZE):
            self.writes_outside = True

    def run(self, addr, state):
        mu = self.mu
        regs, flags, q, ge, fpscr, d = state
        for p in self.lazy:
            mu.mem_unmap(p, 0x1000)
        self.lazy.clear()
        self.writes_outside = False
        mu.mem_write(DATA, PATTERN)
        mu.reg_write(A.UC_ARM_REG_CPSR, 0x10)  # user mode first: SP / LR are banked per mode
        for i in range(13):
            mu.reg_write(A.UC_ARM_REG_R0 + i, regs[i])
        mu.reg_write(A.UC_ARM_REG_SP, regs[13])
        mu.reg_write(A.UC_ARM_REG_LR, regs[14])
        mu.reg_write(A.UC_ARM_REG_CPSR, (flags << 28) | (q << 27) | (ge << 16) | 0x10)
        mu.reg_write(A.UC_ARM_REG_FPSCR, fpscr)
        for i in range(32):
            mu.reg_write(A.UC_ARM_REG_D0 + i, d[i])
        mu.emu_start(addr, addr + 4, count=1)
        out_regs = [mu.reg_read(A.UC_ARM_REG_R0 + i) for i in range(13)]
        out_regs += [mu.reg_read(A.UC_ARM_REG_SP), mu.reg_read(A.UC_ARM_REG_LR)]
        cpsr = mu.reg_read(A.UC_ARM_REG_CPSR)
        fps = mu.reg_read(A.UC_ARM_REG_FPSCR)
        dd = [mu.reg_read(A.UC_ARM_REG_D0 + i) for i in range(32)]
        mem = bytes(mu.mem_read(DATA, DATA_SIZE))
        return out_regs, cpsr, fps, dd, mem


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('nso')
    ap.add_argument('base', type=lambda s: int(s, 0))
    ap.add_argument('--tests', type=int, default=3000)
    ap.add_argument('--vectors', type=int, default=4)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--functions', type=int, default=4000)
    ap.add_argument('--only')
    ap.add_argument('--keep', action='store_true')
    ap.add_argument('--interp', action='store_true', help='test runtime/interp.c instead of the lifted C')
    ap.add_argument('--interp-ops', action='store_true', help='test the interpreter\'s pre-decoded ops')
    ap.add_argument('--jit', action='store_true', help='test the interpreter\'s JIT (x86-64 code)')
    ap.add_argument('--neon-misc', action='store_true', help='the NEON two-register misc battery, not the module\'s words')
    ap.add_argument('--neon-3diff', action='store_true', help='the NEON different-lengths battery, UNDEFINED encodings too')
    for g in ('3same', 'scalar', 'shift'):
        ap.add_argument('--neon-' + g, dest='battery', action='store_const', const=g, help=f'the NEON {g} battery (neon_group_words)')
    args = ap.parse_args()
    if args.neon_3diff:
        args.battery = '3diff'
    interp_fn = 'interp_exec_jit' if args.jit else 'interp_exec_op' if args.interp_ops else 'interp_exec' if args.interp else None
    rng = random.Random(args.seed)

    m = Module('t', args.nso, args.base)
    starts = m.boundaries()
    rng.shuffle(starts)
    cs = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_ARM | capstone.CS_MODE_V8)
    order = sorted(starts)
    nxt = {a: (order[i + 1] if i + 1 < len(order) else m.hi) for i, a in enumerate(order)}
    picked, seen_words = [], set()
    for a in [] if args.neon_misc or args.battery else starts[:args.functions]:
        code, labels, ext, tables = m.scan(a, nxt[a])
        for x in sorted(code):
            w = m.word(x)
            ins = m.lift(x)
            if ins.kind != 'op' or w in seen_words:
                continue
            if re.search(r'rt_(svc|ticks|udf|bkpt|thumb)|tpidr|19200000u|ldrex|strex', ins.code):
                continue
            dis = next(cs.disasm(struct.pack('<I', w), x), None)
            if dis is None:
                continue
            if args.only and not re.search(args.only, dis.mnemonic):
                continue
            seen_words.add(w)
            picked.append((x, w, ins, dis))
    rng.shuffle(picked)
    picked = picked[:args.tests]
    run = Runner(m)
    unlifted = []
    refuse = set()  # (a battery's words that must be refused)
    if args.neon_misc:
        picked = []
        words = neon_misc_words(cs)
        run.mu.mem_write(CODE, struct.pack(f'<{len(words)}I', *words))
        for k, w in enumerate(words):
            x = CODE + 4 * k
            dis = next(cs.disasm(struct.pack('<I', w), x))
            try:
                ins = m.lifter.lift(w, x)
            except Exception as e:  # (the lifter's Unsupported: a failure when the lifted C is what is tested)
                ins = None
                if not interp_fn:
                    unlifted.append((x, w, dis, f'not lifted ({e})'))
                    continue
            picked.append((x, w, ins, dis))
    if args.battery:
        picked = []
        words = neon_3diff_words() if args.battery == '3diff' else neon_group_words(args.battery, cs)
        run.mu.mem_write(CODE, struct.pack(f'<{len(words)}I', *(w for w, _, _ in words)))
        unicorn_runs = collections.Counter()  # (words refused all the same)
        for k, (w, dis, valid) in enumerate(words):
            x = CODE + 4 * k
            if not valid:
                refuse.add(x)
            ins = None
            if not interp_fn:
                try:
                    ins = m.lifter.lift(w, x)
                except Exception as e:  # (Unsupported)
                    if valid:
                        unlifted.append((x, w, dis, f'not lifted ({e})'))
                    continue
            picked.append((x, w, ins, dis))
        print(f'{len(words)} words, {len(refuse)} of them to be refused', file=sys.stderr)
    print(f'{len(picked)} instructions, {args.vectors} vectors each', file=sys.stderr)

    work = os.path.join(os.environ.get('TEMP', '/tmp'), 'mhgu_test_lift')
    os.makedirs(work, exist_ok=True)
    src = ['#include "cpu.h"\n#include "neon_rt.h"\n#include "interp.h"\n']
    vecs, expect, meta = [], [], []
    for ti, (x, w, ins, dis) in enumerate(picked):
        if interp_fn:
            body = f'int l; {interp_fn}(c, 0x{x:x}u, 0x{w:x}u, &l);'
        else:
            body = ins.code if not ins.cond else f'if ({ins.cond}) {{ {ins.code} }}'
        src.append(f'static void t{ti}(Cpu *restrict c) {{ {body} }}\n')
        mem_insn = bool(MEM_MN.match(dis.mnemonic))
        for k in range(1 if x in refuse else args.vectors + args.neon_misc):
            st = known_state(rng) if args.neon_misc and k == 0 else lanes_state(rng) if args.battery else \
                rand_state(rng, mem_insn)
            try:
                res = run.run(x, st)
            except uc.UcError as e:
                if x in refuse:  # as it should: nothing changed, and refused here too
                    regs, flags, q, ge, fpscr, d = st
                    vecs.append((ti, st))
                    expect.append((regs, flags << 28 | q << 27 | ge << 16, fpscr, d, PATTERN))
                    meta.append((x, w, dis))
                    continue
                if args.battery:
                    sys.exit(f'Unicorn refuses {w:08x} {dis.mnemonic} {dis.op_str}: the battery is wrong')
                if args.neon_misc and k == 0:
                    print(f'(Unicorn refuses {w:08x} {dis.mnemonic} {dis.op_str}: not checked)', file=sys.stderr)
                continue
            if x in refuse:  # (Unicorn's CPU has more than an A57; and it runs VQDMULL with U = 1 as with U = 0)
                if args.battery == '3diff' and (w & 0xFF800F50) != 0xF3800D00:
                    sys.exit(f'Unicorn runs {w:08x} {dis.op_str}: not UNDEFINED, the battery is wrong')
                unicorn_runs[dis.mnemonic if dis.mnemonic != 'undefined' else f'{w & 0xFFB00FD0:08x}'] += 1
                res = (st[0], st[1] << 28 | st[2] << 27 | st[3] << 16, st[4], st[5], PATTERN)
            if run.writes_outside:
                continue
            vecs.append((ti, st))
            expect.append(res)
            meta.append((x, w, dis))
    src.append('typedef void (*T)(Cpu *);\nT tests[] = {' + ', '.join(f't{i}' for i in range(len(picked))) + '};\n')
    src.append(f'int ntests = {len(picked)};\n')
    open(os.path.join(work, 'tests.c'), 'w').write(''.join(src))
    with open(os.path.join(work, 'vectors.bin'), 'wb') as f:
        f.write(struct.pack('<II', len(vecs), m.base))
        for ti, (regs, flags, q, ge, fpscr, d) in vecs:
            f.write(struct.pack('<I15I4I', ti, *regs, flags, q, ge, fpscr))
            f.write(struct.pack('<32Q', *d))
    with open(os.path.join(work, 'image.bin'), 'wb') as f:
        f.write(bytes(m.nso.image))
    with open(os.path.join(work, 'pattern.bin'), 'wb') as f:
        f.write(PATTERN)
    exe = os.path.join(work, 'harness.exe')
    # the game code's target (Makefile GENARCH): Apple Silicon or x86-64-v2
    arch = '-mcpu=apple-m1' if platform.machine() == 'arm64' and sys.platform == 'darwin' else '-march=x86-64-v2'
    cmd = ['clang', '-O1', '-fno-strict-aliasing', '-ffp-contract=off', arch, '-w',
           f'-I{os.path.join(ROOT, "runtime")}', '-o', exe, os.path.join(HERE, 'test_harness.c'),
           os.path.join(work, 'tests.c'), os.path.join(ROOT, 'runtime', 'simd_int.c'),
           os.path.join(ROOT, 'runtime', 'neon.c')] + ([os.path.join(ROOT, 'runtime', f) for f in ('interp.c', 'log.c')] if interp_fn else []) + \
          ([os.path.join(ROOT, 'runtime', 'jit_mem.c')] if interp_fn else [])  # (interp.c holds the JIT)
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        print(r.stderr[:6000], file=sys.stderr)
        sys.exit(2)
    out = subprocess.run([exe, work], capture_output=True)
    if out.returncode:
        print('harness failed', out.returncode, out.stderr.decode()[:2000], file=sys.stderr)
        sys.exit(2)
    data = out.stdout
    rec = 15 * 4 + 4 * 4 + 32 * 8 + 4 + 4
    hashes = {}
    qc_ops = collections.Counter()
    fails = {}
    nan_diffs = 0
    for i, (res, (x, w, dis)) in enumerate(zip(expect, meta)):
        o = data[i * rec:(i + 1) * rec]
        regs = struct.unpack_from('<15I', o, 0)
        nzcv, q, ge, fpscr = struct.unpack_from('<4I', o, 60)
        dd = struct.unpack_from('<32Q', o, 76)
        memh, refused = struct.unpack_from('<2I', o, 76 + 256)
        eregs, cpsr, efps, edd, emem = res
        problems = []
        for r_ in range(15):
            if regs[r_] != eregs[r_]:
                problems.append(f'r{r_} {regs[r_]:08x} != {eregs[r_]:08x}')
        if nzcv != cpsr >> 28:
            problems.append(f'nzcv {nzcv:x} != {cpsr >> 28:x}')
        if q != (cpsr >> 27) & 1:
            problems.append(f'q {q} != {(cpsr >> 27) & 1}')
        if ge != (cpsr >> 16) & 15:
            problems.append(f'ge {ge:x} != {(cpsr >> 16) & 15:x}')
        if (fpscr >> 28) != (efps >> 28):
            problems.append(f'fpscr nzcv {fpscr >> 28:x} != {efps >> 28:x}')
        if (fpscr ^ efps) >> 27 & 1:
            problems.append(f'fpscr qc {fpscr >> 27 & 1} != {efps >> 27 & 1}')
        if refused != (x in refuse):
            problems.append('refused' if refused else 'UNDEFINED, but it ran')
        qc_ops[dis.mnemonic] += efps >> 27 & 1
        for r_ in range(32):
            if dd[r_] != edd[r_]:
                a, b = dd[r_], edd[r_]
                # NaN payload / sign differences (x86 vs ARM default NaN) are reported separately
                def isnan32(v): return (v & 0x7F800000) == 0x7F800000 and (v & 0x7FFFFF)
                def isnan64(v): return (v & 0x7FF0000000000000) == 0x7FF0000000000000 and (v & 0xFFFFFFFFFFFFF)
                lo_ok = (a & 0xFFFFFFFF) == (b & 0xFFFFFFFF) or (isnan32(a & 0xFFFFFFFF) and isnan32(b & 0xFFFFFFFF))
                hi_ok = (a >> 32) == (b >> 32) or (isnan32(a >> 32) and isnan32(b >> 32))
                if (lo_ok and hi_ok) or (isnan64(a) and isnan64(b)):
                    nan_diffs += 1
                    continue
                problems.append(f'd{r_} {a:016x} != {b:016x}')
        if emem not in hashes:
            h = 2166136261
            for byte in emem:
                h = ((h ^ byte) * 16777619) & 0xFFFFFFFF
            hashes[emem] = h
        if hashes[emem] != memh:
            problems.append('memory')
        if problems:
            key = (x, w)
            if key not in fails:
                fails[key] = (dis, problems, vecs[i][1])
    for (x, w), (dis, problems, st) in list(fails.items())[:80]:
        print(f'FAIL {x:08x} {w:08x}  {dis.mnemonic} {dis.op_str}: {"; ".join(problems[:4])}')
    for x, w, dis, why in unlifted:
        print(f'FAIL {x:08x} {w:08x}  {dis.mnemonic} {dis.op_str}: {why}')
    print(f'{len(picked)} instructions, {len(vecs)} vectors: {len(fails) + len(unlifted)} failing instructions, '
          f'{nan_diffs} NaN-payload differences', file=sys.stderr)
    if args.battery:
        print('run by Unicorn, refused here: ' + ', '.join(f'{k} {v}' for k, v in unicorn_runs.items()), file=sys.stderr)
        print('saturated (QC set): ' + ', '.join(f'{k} {v}' for k, v in sorted(qc_ops.items()) if v), file=sys.stderr)
    sys.exit(1 if fails or unlifted else 0)


if __name__ == '__main__':
    main()
