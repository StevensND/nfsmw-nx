#!/usr/bin/env python3
"""Port 537 (from pgr3-nx, 2026-12-03): are two GLSL texts the same shader once uam has compiled
them? Runs uam's final nv50 IR (UAM_IR_DEBUG=1, the code its Maxwell emitter takes: fused multiply-adds, ftz, the
selects and branches as they will run) for both on thousands of random inputs at once and compares what each pixel
writes, bit for bit (and whether it is discarded). The inputs: every interpolant, constant-buffer word and texel
is a deterministic hash of the lane and its address (or the fetch's coordinates), with zeros, -0, ones, NaN, infinities,
denormals and huge values among them, so both texts read the same values wherever they ask for the same thing.

The arithmetic follows Maxwell where a rewrite relies on it: FMNMX returns the operand that is not NaN (and -0 < +0),
.SAT and the saturate op give +0 for NaN, ordered comparisons are false with a NaN, ftz flushes denormal inputs and
results. Fused mad is computed in double and rounded once more to float (deterministic; a mul + add pair and a mad
give different results on most inputs, so a rewrite that changes which pairs fuse shows up as a difference).
MUFU ops (rcp, rsq, ex2, lg2, sqrt) are the exact functions, the same on both sides.

    python tools/nvir_equiv.py A.glsl B.glsl [--stage frag] [--lanes 4096]
    (module) compare_texts(text_a, text_b, stage) -> (same, detail)

No loops (the shaders this port ships have none in their console variants: back edges are refused).
"""
import argparse
import os
import zlib
import re
import subprocess
import sys
import tempfile

import numpy as np

np.seterr(all="ignore")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
UAM = os.path.join(ROOT, 'out', 'deko3d_tools', 'uam-build', 'uam.exe' if os.name == 'nt' else 'uam')  # port 956
TYPES = {'f32', 'f64', 'u32', 's32', 'u16', 's16', 'u8', 's8', 'b32', 'b64', 'b96', 'b128', 'u64', 's64', 'f16'}
CCS = {'lt', 'le', 'gt', 'ge', 'eq', 'ne', 'ltu', 'leu', 'gtu', 'geu', 'equ', 'neu', 'num', 'nan', 'never', 'always'}
F32_MIN_NORMAL = np.float32(1.17549435e-38)


# --------------------------------------------------------------------------------------------------------------------
# compile

def ir_of(text, stage='frag', flags=None):
    """uam's final nv50 IR of a GLSL text (the first printout: the later ones repeat it), or raise."""
    with tempfile.TemporaryDirectory() as tmp:
        src, dst = os.path.join(tmp, 'v.glsl'), os.path.join(tmp, 'v.dksh')
        open(src, 'w', encoding='utf-8', newline='\n').write(text)
        env = dict(os.environ, UAM_IR_DEBUG='1', NV50_PROG_DEBUG_NO_COLORS='1', UAM_IR_PHI_PREDS='1', UAM_IR_HEX_IMM='1')
        if flags is not None:
            env['UAM_BANJO_FLAGS'] = str(flags)
        r = subprocess.run([UAM, '-s', stage, '-o', dst, src], capture_output=True, text=True, env=env)
        if r.returncode or not os.path.isfile(dst):
            raise RuntimeError('uam failed: ' + (r.stderr or r.stdout)[-400:])
        out = r.stdout + r.stderr
    at = out.find('MAIN:')
    if at < 0:
        raise RuntimeError('no IR printed')
    nxt = out.find('MAIN:', at + 5)
    return out[at:nxt if nxt > 0 else len(out)]


# --------------------------------------------------------------------------------------------------------------------
# parse

class Ins:
    __slots__ = ('op', 'flags', 'pred', 'pneg', 'dtype', 'stype', 'cc', 'dsts', 'srcs', 'target', 'tex', 'text', 'sat',
                 'subop', 'phipreds')

    def __init__(self):
        self.flags, self.pred, self.pneg, self.dtype, self.stype, self.cc = [], None, False, None, None, None
        self.dsts, self.srcs, self.target, self.tex, self.sat, self.subop = [], [], None, None, False, 0
        self.phipreds = []


SRC_RX = re.compile(r'(%[rp]\d+|\$[rps]\d+|c\d+\[[^\]]*\]|a\[[^\]]*\]|0x[0-9a-fA-F]+|-?(?:inf|nan)|-?\d+\.\d+(?:e[-+]?\d+)?'
                    r'|-?\d+)')


def parse_src(tokens, i):
    mods = []
    while i < len(tokens) and tokens[i] in ('neg', 'abs', 'not'):
        mods.append(tokens[i])
        i += 1
    return (tokens[i], tuple(mods)), i + 1


def parse(ir):
    """{'order': [bb names], 'bbs': {name: {'ins': [...], 'succ': [(name, kind)]}}}"""
    bbs, order, cur = {}, [], None
    for line in ir.split('\n'):
        m = re.match(r'^BB:(\d+) ', line)
        if m:
            cur = int(m.group(1))
            bbs[cur] = {'ins': [], 'succ': []}
            order.append(cur)
            continue
        m = re.match(r'^ -> BB:(\d+) \((\w+)\)', line)
        if m and cur is not None:
            # a back edge is refused only if a lane takes it (Run.run: 'a branch backwards'); the loops Mesa makes of a
            # switch or a do-while(false) never go round
            bbs[cur]['succ'].append(int(m.group(1)))
            continue
        m = re.match(r'^\s*\d+: (.*?)\s*(?:- #\s*)?\(\d+\)\s*$', line)
        if not m or cur is None:
            continue
        body = m.group(1).strip()
        bbs[cur]['ins'].append(parse_ins(body))
    return {'order': order, 'bbs': bbs}


def parse_ins(body):
    phipreds = [int(x) for x in re.findall(r'<BB:(\d+)>', body)]
    body = re.sub(r'<BB:\d+>', '', body)
    t = body.replace('{', ' { ').replace('}', ' } ').split()
    ins = Ins()
    ins.phipreds = phipreds
    ins.text = body
    i = 0
    if t[i] == 'not' and t[i + 1].startswith('%p'):
        ins.pred, ins.pneg = t[i + 1], True
        i += 2
    elif t[i].startswith('%p') and len(t) > i + 1 and not t[i + 1].startswith('%'):
        ins.pred = t[i]
        i += 1
    if t[i] == 'sat' and len(t) > i + 1 and t[i + 1] not in TYPES and t[i + 1] != 'ftz':
        ins.sat = True
        i += 1
    ins.op = t[i]
    i += 1
    if ins.op in ('bra', 'break', 'cont'):  # break / cont: to the prebreak / precont block
        ins.target = int(t[i].split(':')[1])
        return ins
    if ins.op in ('prebreak', 'precont'):
        return ins
    if ins.op in ('discard', 'exit', 'join', 'joinat', 'quadon', 'quadpop', 'nop'):
        return ins
    if ins.op in ('preret', 'ret', 'call', 'precall'):
        raise RuntimeError('a loop or call (' + ins.op + '): not supported')
    if ins.op in ('vfetch', 'export'):
        # vfetch u64 { %r %r } a[0x2fc] / vfetch u32 %r a[..]; export b128 # o[0x80] %r %r %r %r
        while i < len(t) and t[i] not in TYPES:
            ins.flags.append(t[i])
            i += 1
        ins.dtype = t[i]
        i += 1
        if t[i] == '{':
            i += 1
            while t[i] != '}':
                ins.dsts.append(t[i])
                i += 1
            i += 1
        elif t[i] == '#':
            i += 1
        else:
            ins.dsts.append(t[i])
            i += 1
        while i < len(t):
            s, i = parse_src(t, i)
            ins.srcs.append(s)
        return ins
    if ins.op.startswith('tex') or ins.op.startswith('tx') or ins.op in ('tld4',):
        # tex 2D $r420 $s0 rgba f32 { dsts } srcs
        ins.tex = [t[i], t[i + 1], t[i + 2], t[i + 3]]
        i += 4
        while i < len(t) and t[i] != '{' and t[i] not in TYPES:
            ins.flags.append(t[i])
            i += 1
        ins.dtype = 'f32'
        if i < len(t) and t[i] in TYPES:
            ins.dtype = t[i]
            i += 1
        if i < len(t) and t[i] == '{':
            i += 1
            while t[i] != '}':
                ins.dsts.append(t[i])
                i += 1
            i += 1
        else:  # one component: `tex 2D $r428 $s0 r___ f32 %r415 coords`
            ins.dsts.append(t[i])
            i += 1
        while i < len(t):
            s, i = parse_src(t, i)
            ins.srcs.append(s)
        return ins
    while i < len(t) and t[i] not in TYPES:
        if t[i].startswith('(SUBOP:'):
            ins.subop = int(t[i][7:-1])
        ins.flags.append(t[i])
        i += 1
    ins.dtype = t[i]
    i += 1
    while i < len(t) and not (t[i].startswith('%') or t[i].startswith('$')):  # cvt ftz s32 rz %r f32 %r
        ins.flags.append(t[i])
        i += 1
    ins.dsts.append(t[i])
    i += 1
    if ins.op in ('set', 'slct', 'setp', 'set_and', 'set_or', 'set_xor'):
        ins.cc = t[i]
        i += 1
        if i < len(t) and t[i] in TYPES:
            ins.stype = t[i]
            i += 1
        else:
            ins.stype = ins.dtype if ins.op != 'set' or ins.dtype not in ('u8',) else 'f32'
    elif ins.op == 'cvt':
        ins.stype = t[i]
        i += 1
    while i < len(t):
        s, i = parse_src(t, i)
        ins.srcs.append(s)
    return ins


# --------------------------------------------------------------------------------------------------------------------
# values

def _mix(x):
    x = x.astype(np.uint64)
    x ^= x >> np.uint64(33)
    x *= np.uint64(0xff51afd7ed558ccd)
    x ^= x >> np.uint64(33)
    x *= np.uint64(0xc4ceb9fe1a85ec53)
    x ^= x >> np.uint64(33)
    return x


def special_f32(h, kind):
    """Floats from a hash: mostly ordinary, a few of each special value."""
    sel = (h & np.uint64(0xFF)).astype(np.int64)
    u = ((h >> np.uint64(8)) & np.uint64(0xFFFFFF)).astype(np.float64) / float(1 << 24)
    if kind == 'tex':
        v = np.where(sel < 170, u, np.where(sel < 200, u * 3.0 - 1.0, 0.0))
    else:
        v = np.where(sel < 120, u * 4.0 - 2.0, np.where(sel < 170, u, np.where(sel < 200, (u - 0.5) * 2000.0, 0.0)))
    v = v.astype(np.float32)
    bits = v.view(np.uint32).copy()
    specials = [(200, 0x00000000), (206, 0x80000000), (212, 0x3f800000), (218, 0xbf800000), (222, 0x7fc00000),
                (225, 0x7f800000), (228, 0xff800000), (231, 0x00000123), (234, 0x80000456), (238, 0x7f7fffff),
                (242, 0x3f000000), (246, 0x40000000), (250, 0x5f000000), (253, 0xdf000000)]
    for k, (edge, pat) in enumerate(specials):
        nxt = specials[k + 1][0] if k + 1 < len(specials) else 256
        bits = np.where((sel >= edge) & (sel < nxt), np.uint32(pat), bits)
    return bits.astype(np.uint32)


class Inputs:
    def __init__(self, lanes, seed):
        self.lanes = lanes
        self.lane = (np.arange(lanes, dtype=np.uint64) + np.uint64(seed) * np.uint64(0x9E3779B97F4A7C15))

    def word(self, space, addr, kind='const'):
        key = np.uint64((zlib.crc32(space.encode()) & 0xFFFFFFF) * 1000003)
        a = np.asarray(addr).astype(np.uint64)
        h = _mix(self.lane * np.uint64(0x100000001B3) ^ (a * np.uint64(0x9E3779B1) + key))
        if kind == 'raw':
            return (h >> np.uint64(16)).astype(np.uint32)
        # constant words: half the time a plain bit pattern (masks, counts, bools), else a float
        f = special_f32(h, 'const')
        if kind == 'const':
            raw = (h >> np.uint64(20)).astype(np.uint32)
            small = (h >> np.uint64(40)).astype(np.uint32) & np.uint32(31)
            pick = ((h >> np.uint64(56)) & np.uint64(7)).astype(np.int64)
            return np.where(pick == 0, raw, np.where(pick == 1, small, f)).astype(np.uint32)
        return f

    def texel(self, key, coords, comp):
        h = self.lane * np.uint64(0x100000001B3) ^ np.uint64(key)
        for c in coords:
            h = _mix(h ^ (c.astype(np.uint64) * np.uint64(0x9E3779B1)))
        h = _mix(h ^ np.uint64(comp * 0x51ED27))
        return special_f32(h, 'tex')


def f32(bits):
    return bits.view(np.float32)


def bits_of(x):
    return np.asarray(x, dtype=np.float32).view(np.uint32)


def ftz(x):
    return np.where((np.abs(x) < F32_MIN_NORMAL) & (x != 0), np.copysign(np.float32(0), x), x).astype(np.float32)


def fmax(a, b):
    r = np.fmax(a, b)
    both0 = (a == 0) & (b == 0)
    return np.where(both0, np.where(np.signbit(a), b, a), r).astype(np.float32)


def fmin(a, b):
    r = np.fmin(a, b)
    both0 = (a == 0) & (b == 0)
    return np.where(both0, np.where(np.signbit(a), a, b), r).astype(np.float32)


def sat(x):
    return np.where(np.isnan(x), np.float32(0), np.clip(x, 0, 1)).astype(np.float32)


def fcmp(cc, a, b):
    nan = np.isnan(a) | np.isnan(b)
    base = cc.rstrip('u') if cc not in ('num', 'nan') else cc
    if cc == 'num':
        return ~nan
    if cc == 'nan':
        return nan
    r = {'lt': a < b, 'le': a <= b, 'gt': a > b, 'ge': a >= b, 'eq': a == b, 'ne': a != b,
         'never': np.zeros_like(nan), 'always': np.ones_like(nan)}[base]
    if cc.endswith('u') and cc not in ('never',):
        return r | nan
    return r & ~nan


def icmp(cc, a, b, signed):
    if signed:
        a, b = a.view(np.int32), b.view(np.int32)
    base = cc.rstrip('u')
    return {'lt': a < b, 'le': a <= b, 'gt': a > b, 'ge': a >= b, 'eq': a == b, 'ne': a != b,
            'never': np.zeros(a.shape, bool), 'always': np.ones(a.shape, bool)}[base]


# --------------------------------------------------------------------------------------------------------------------
# run

class Run:
    def __init__(self, prog, inputs):
        self.prog, self.inp = prog, inputs
        self.n = inputs.lanes
        self.reg = {}
        self.alive = np.ones(self.n, bool)
        self.out = {}

    def read(self, s, ftz_in=False, as_float=True):
        name, mods = s
        if name.startswith('%r') or name.startswith('$r'):
            v = self.reg.get(name)
            if v is None:
                v = np.zeros(self.n, np.uint32)
        elif name.startswith('%p'):
            v = self.reg.get(name, np.zeros(self.n, bool))
            return ~v if 'not' in mods else v
        elif name.startswith('c'):
            m = re.match(r'c(\d+)\[(?:(%r\d+)\+)?(0x[0-9a-fA-F]+|\d+)\]', name)
            addr = int(m.group(3), 0)
            if m.group(2):
                addr = self.read((m.group(2), ()), as_float=False).astype(np.uint64) + np.uint64(addr)
            else:
                addr = np.full(self.n, addr, np.uint64)
            v = self.inp.word('c' + m.group(1), addr)
        elif name.startswith('g['):  # global memory (the vertex fetch from memory): inputs by address
            m = re.match(r'g\[(?:(%r\d+d?)\+)?(0x[0-9a-fA-F]+|\d+)\]', name)
            addr = np.full(self.n, int(m.group(2), 0), np.uint64)
            if m.group(1):
                addr = addr + self.read((m.group(1), ()), as_float=False).astype(np.uint64)
            v = self.inp.word('g', addr)
        elif name.startswith('a['):
            m = re.match(r'a\[(?:(%r\d+)\+)?(0x[0-9a-fA-F]+|\d+)\]', name)
            v = self.inp.word('a', np.full(self.n, int(m.group(2), 0), np.uint64), 'float')
        elif name.startswith('0x'):
            v = np.full(self.n, int(name, 16) & 0xFFFFFFFF, np.uint32)
        elif name.startswith('f0x'):  # a float immediate's exact bits (UAM_IR_HEX_IMM)
            v = np.full(self.n, int(name[1:], 16) & 0xFFFFFFFF, np.uint32)
        elif name.startswith('$'):
            v = np.zeros(self.n, np.uint32)
        else:
            try:
                fv = float(name)
            except ValueError:
                raise RuntimeError('operand ' + name)
            if '.' in name or 'inf' in name or 'nan' in name:
                v = np.full(self.n, np.float32(fv), np.float32).view(np.uint32)
            else:
                v = np.full(self.n, int(name) & 0xFFFFFFFF, np.uint32)
        v = np.asarray(v, dtype=np.uint32)
        if not as_float:
            if 'not' in mods:
                v = ~v
            if 'neg' in mods:
                v = (np.uint32(0) - v).astype(np.uint32)
            if 'abs' in mods:
                v = np.abs(v.view(np.int32)).view(np.uint32)
            return v
        x = f32(v)
        if 'abs' in mods:
            x = np.abs(x)
        if 'neg' in mods:
            x = -x
        if ftz_in:
            x = ftz(x)
        return x.astype(np.float32)

    def write(self, name, val, mask):
        old = self.reg.get(name)
        if old is None:
            old = np.zeros(self.n, val.dtype)
        self.reg[name] = np.where(mask, val, old)

    def exec_bb(self, b, mask, via):
        bb = self.prog['bbs'][b]
        taken = {}
        for ins in bb['ins']:
            m = mask & self.alive
            if ins.pred is not None and ins.op not in ('bra', 'break', 'cont'):
                p = self.reg.get(ins.pred, np.zeros(self.n, bool))
                m = m & (~p if ins.pneg else p)
            op = ins.op
            if op in ('join', 'joinat', 'nop', 'quadon', 'quadpop', 'prebreak', 'precont'):
                continue
            if op in ('bra', 'break', 'cont'):
                if ins.pred is None:
                    taken[ins.target] = taken.get(ins.target, np.zeros(self.n, bool)) | m
                    mask = mask & False
                else:
                    p = self.reg.get(ins.pred, np.zeros(self.n, bool))
                    c = ~p if ins.pneg else p
                    taken[ins.target] = taken.get(ins.target, np.zeros(self.n, bool)) | (m & c)
                    mask = mask & ~c
                continue
            if op == 'discard':
                self.alive &= ~m
                continue
            if op == 'exit':
                for r in list(self.reg):
                    if r.startswith('$r'):
                        cur = self.out.get(r, np.zeros(self.n, np.uint32))
                        self.out[r] = np.where(m, self.reg[r], cur)
                self.exited = getattr(self, 'exited', np.zeros(self.n, bool)) | m
                mask = mask & False
                continue
            if op == 'phi':
                # uam prints each source's incoming block (UAM_IR_PHI_PREDS, nv50_ir_print.cpp); the printed edge order
                # is only a fallback for an older uam.
                preds = ins.phipreds if len(ins.phipreds) == len(ins.srcs) else self.prog['preds'][b]
                val = np.zeros(self.n, np.uint32)
                for k, s in enumerate(ins.srcs):
                    if k < len(preds):
                        val = np.where(via.get(preds[k], False), self.read(s, as_float=False), val)
                self.write(ins.dsts[0], val, m)
                continue
            self.exec_alu(ins, m)
        return mask, taken

    def exec_alu(self, ins, m):
        op, dt = ins.op, ins.dtype
        fl = 'ftz' in ins.flags
        isf = dt in ('f32',)
        if ins.tex is not None:
            key = zlib.crc32(' '.join(ins.tex[:3] + [op]).encode())
            coords = [self.read(s, as_float=False) for s in ins.srcs]
            mask = ins.tex[2]
            comps = [k for k, ch in enumerate(mask) if ch != '_'] if mask not in TYPES else list(range(len(ins.dsts)))
            for d, comp in zip(ins.dsts, comps):
                self.write(d, self.inp.texel(key, coords, comp), m)
            return
        if op == 'set':
            st = ins.stype or 'f32'
            if st == 'f32':
                a, b = (self.read(s, fl) for s in ins.srcs[:2])
                r = fcmp(ins.cc, a, b)
            else:
                a, b = (self.read(s, as_float=False) for s in ins.srcs[:2])
                r = icmp(ins.cc, a, b, st.startswith('s'))
            # nfsmw-nx (2026-12-04): SET's combining form (AlgebraicOpt's `set or ftz u32 %r eq f32 a b %p`, two
            # compares and their OR as one): the compare joined with its third operand, a predicate. It was ignored:
            # the combined set read as its compare alone.
            if len(ins.srcs) > 2 and ins.srcs[2][0].startswith('%p'):
                p = self.read(ins.srcs[2])
                if 'and' in ins.flags:
                    r = r & p
                elif 'or' in ins.flags:
                    r = r | p
                elif 'xor' in ins.flags:
                    r = r ^ p
                else:
                    raise RuntimeError('set with a predicate operand: ' + ins.text)
            if ins.dsts[0].startswith('%p'):
                self.write(ins.dsts[0], r, m)
            elif dt == 'f32':
                self.write(ins.dsts[0], np.where(r, np.uint32(0x3f800000), np.uint32(0)), m)
            else:
                self.write(ins.dsts[0], np.where(r, np.uint32(0xFFFFFFFF), np.uint32(0)), m)
            return
        if op == 'slct':
            a, b = (self.read(s, as_float=False) for s in ins.srcs[:2])
            st = ins.stype or dt
            if st == 'f32':
                c = fcmp(ins.cc, self.read(ins.srcs[2], fl), np.float32(0))
            else:
                c = icmp(ins.cc, self.read(ins.srcs[2], as_float=False), np.uint32(0), st.startswith('s'))
            self.write(ins.dsts[0], np.where(c, a, b), m)
            return
        if op in ('linterp', 'pinterp'):
            a = self.read(ins.srcs[0])
            if op == 'pinterp' and len(ins.srcs) > 1:
                r = (a * self.read(ins.srcs[1])).astype(np.float32)
            else:
                r = a
            self.write(ins.dsts[0], bits_of(r), m)
            return
        if op == 'mov':
            v = self.read(ins.srcs[0], as_float=False)
            self.write(ins.dsts[0], v, m)
            return
        if op == 'cvt':
            v = self.read(ins.srcs[0], as_float=False)
            stp = ins.stype
            if stp == 'f16':  # a half (low, or SUBOP 1: high) to float
                hv = ((v >> np.uint32(16 * (ins.subop & 1))) & np.uint32(0xFFFF)).astype(np.uint16)
                v = hv.view(np.float16).astype(np.float32).view(np.uint32)
                stp = 'f32'
            if stp in ('u16', 's16'):
                v = (v >> np.uint32(8 * ins.subop)) & np.uint32(0xFFFF)
                if stp == 's16':
                    v = ((v ^ np.uint32(0x8000)).astype(np.int64) - 0x8000).astype(np.int32).view(np.uint32)
                stp = 'u32' if stp == 'u16' else 's32'
            if stp in ('u8', 's8'):
                v = (v >> np.uint32(8 * ins.subop)) & np.uint32(0xFF)
                stp = 'u32'
            if dt == 'f32':
                if stp == 'u32':
                    r = v.astype(np.float32)
                elif stp == 's32':
                    r = v.view(np.int32).astype(np.float32)
                else:
                    r = f32(v)
                    for mode, fn in (('floor', np.floor), ('ceil', np.ceil), ('trunc', np.trunc), ('rni', np.rint),
                                     ('rzi', np.trunc), ('rmi', np.floor), ('rpi', np.ceil)):
                        if mode in ins.flags:
                            r = fn(r)
                    if 'sat' in ins.flags or ins.sat:
                        r = sat(r)
                self.write(ins.dsts[0], bits_of(r.astype(np.float32)), m)
            else:
                x = f32(v) if stp == 'f32' else (v.view(np.int32).astype(np.float64) if stp == 's32' else v.astype(np.float64))
                with np.errstate(all='ignore'):
                    rnd = np.floor if 'rm' in ins.flags else np.ceil if 'rp' in ins.flags else \
                        np.rint if ('rn' in ins.flags or 'rni' in ins.flags) else np.trunc  # rz / rzi / none
                    x = np.nan_to_num(rnd(x), nan=0.0)
                    if dt.startswith('s'):
                        r = np.clip(x, -2**31, 2**31 - 1).astype(np.int64).astype(np.int32).view(np.uint32)
                    else:
                        r = np.clip(x, 0, 2**32 - 1).astype(np.uint64).astype(np.uint32)
                self.write(ins.dsts[0], r, m)
            return
        if op == 'ld':
            self.write(ins.dsts[0], self.read(ins.srcs[0], as_float=False), m)
            return
        if op == 'vfetch':  # the vertex's attribute words: inputs like any other
            mm = re.match(r'a\[(?:(%r\d+)\+)?(0x[0-9a-fA-F]+|\d+)\]', ins.srcs[0][0])
            base = np.full(self.n, int(mm.group(2), 0), np.uint64)
            if mm.group(1):
                base = base + self.read((mm.group(1), ()), as_float=False).astype(np.uint64)
            for k, d in enumerate(ins.dsts):
                self.write(d, self.inp.word('va', base + np.uint64(4 * k)), m)
            return
        if op == 'export':  # the vertex's outputs, by output address
            mm = re.match(r'o\[(0x[0-9a-fA-F]+|\d+)\]', ins.srcs[0][0])
            at = int(mm.group(1), 0)
            for k, s in enumerate(ins.srcs[1:]):
                name = f'o{at + 4 * k:x}'
                cur = self.out.get(name, np.zeros(self.n, np.uint32))
                self.out[name] = np.where(m, self.read(s, as_float=False), cur)
            return
        if op == 'xmad':  # Maxwell XMAD: 16-bit halves (h0 / h1 for a then b), .PSL, .CBCC, .CLO / .CHI, .MRG
            a_, b_, c_ = (self.read(s, as_float=False).astype(np.uint64) for s in ins.srcs[:3])
            hs = [f for f in ins.flags if f in ('h0', 'h1')]
            ha = len(hs) > 0 and hs[0] == 'h1'
            hb = len(hs) > 1 and hs[1] == 'h1'
            M16, M32 = np.uint64(0xFFFF), np.uint64(0xFFFFFFFF)
            a16 = ((a_ >> np.uint64(16)) if ha else a_) & M16
            b16 = ((b_ >> np.uint64(16)) if hb else b_) & M16
            if dt.startswith('s'):  # signed 16-bit halves
                a16 = np.where(a16 >= np.uint64(0x8000), a16 + np.uint64(0xFFFFFFFFFFFF0000), a16)
                b16 = np.where(b16 >= np.uint64(0x8000), b16 + np.uint64(0xFFFFFFFFFFFF0000), b16)
            p = (a16 * b16) & M32
            if 'psl' in ins.flags:
                p = (p << np.uint64(16)) & M32
            cv = c_ & M32
            if 'clo' in ins.flags:
                cv = cv & M16
            elif 'chi' in ins.flags:
                cv = cv >> np.uint64(16)
            elif 'cbcc' in ins.flags:
                cv = (cv + (b_ << np.uint64(16))) & M32
            r = (p + cv) & M32
            if 'mrg' in ins.flags:
                r = (r & M16) | ((b_ & M16) << np.uint64(16))
            self.write(ins.dsts[0], r.astype(np.uint32), m)
            return
        if op == 'permt':  # PRMT, default mode: byte k of d = byte (sel >> 4k) & 7 of {b, a}
            a_, sel, b_ = (self.read(s, as_float=False).astype(np.uint64) for s in ins.srcs[:3])
            both = a_ | (b_ << np.uint64(32))
            r = np.zeros(self.n, np.uint64)
            for k in range(4):
                n = (sel >> np.uint64(4 * k)) & np.uint64(7)
                r |= ((both >> (n * np.uint64(8))) & np.uint64(0xFF)) << np.uint64(8 * k)
            self.write(ins.dsts[0], r.astype(np.uint32), m)
            return
        if op == 'shladd':  # (a << b) + c
            a_, b_, c_ = (self.read(s, as_float=False) for s in ins.srcs[:3])
            self.write(ins.dsts[0], ((a_ << (b_ & np.uint32(31))) + c_).astype(np.uint32), m)
            return
        with np.errstate(all='ignore'):
            if isf and 'dnz' in ins.flags and op in ('mul', 'mad', 'fma'):
                # nfsmw-nx (2026-12-04): FMUL / FFMA .FMZ, D3D9's multiply (uam's GuardedProducts, banjo flag
                # 268435456): denormal inputs flushed, and a product with a zero operand is zero whatever the other
                # (infinity and NaN included). Its sign is the console's to say: NVIR_FMZ_ZERO=plus (always +0, the
                # translator's select) or signed (the IEEE product's sign).
                xs = [self.read(s, True) for s in ins.srcs]
                zero = (xs[0] == 0) | (xs[1] == 0)
                if os.environ.get('NVIR_FMZ_ZERO', 'plus') == 'signed':
                    neg = np.signbit(xs[0]) ^ np.signbit(xs[1])
                    z = np.where(neg, np.float32(-0.0), np.float32(0.0)).astype(np.float32)
                else:
                    z = np.zeros(self.n, np.float32)
                if op == 'mul':
                    r = np.where(zero, z, xs[0] * xs[1])
                else:
                    full = (xs[0].astype(np.float64) * xs[1].astype(np.float64) + xs[2].astype(np.float64)).astype(np.float32)
                    r = np.where(zero, (z + xs[2]).astype(np.float32), full)
                r = ftz(r.astype(np.float32))
                if ins.sat:
                    r = sat(r)
                self.write(ins.dsts[0], bits_of(r), m)
                return
            if isf:
                xs = [self.read(s, fl) for s in ins.srcs]
                if op == 'add':
                    r = xs[0] + xs[1]
                elif op == 'sub':
                    r = xs[0] - xs[1]
                elif op == 'mul':
                    r = xs[0] * xs[1]
                elif op in ('mad', 'fma'):
                    r = (xs[0].astype(np.float64) * xs[1].astype(np.float64) + xs[2].astype(np.float64)).astype(np.float32)
                elif op == 'max':
                    r = fmax(xs[0], xs[1])
                elif op == 'min':
                    r = fmin(xs[0], xs[1])
                elif op == 'sat':
                    r = sat(xs[0])
                elif op == 'floor':
                    r = np.floor(xs[0])
                elif op == 'ceil':
                    r = np.ceil(xs[0])
                elif op == 'trunc':
                    r = np.trunc(xs[0])
                elif op == 'rcp':
                    r = (1.0 / xs[0].astype(np.float64)).astype(np.float32)
                elif op == 'rsq':
                    r = (1.0 / np.sqrt(xs[0].astype(np.float64))).astype(np.float32)
                elif op == 'sqrt':
                    r = np.sqrt(xs[0].astype(np.float64)).astype(np.float32)
                elif op in ('preex2', 'presin', 'mov'):
                    r = xs[0]
                elif op == 'ex2':
                    r = np.exp2(xs[0].astype(np.float64)).astype(np.float32)
                elif op == 'lg2':
                    r = np.log2(xs[0].astype(np.float64)).astype(np.float32)
                elif op == 'sin':
                    r = np.sin(xs[0].astype(np.float64)).astype(np.float32)
                elif op == 'cos':
                    r = np.cos(xs[0].astype(np.float64)).astype(np.float32)
                elif op == 'neg':
                    r = -xs[0]
                elif op == 'abs':
                    r = np.abs(xs[0])
                else:
                    raise RuntimeError('float op ' + ins.text)
                r = r.astype(np.float32)
                if fl:
                    r = ftz(r)
                if ins.sat:
                    r = sat(r)
                self.write(ins.dsts[0], bits_of(r), m)
                return
            xs = [self.read(s, as_float=False) for s in ins.srcs]
            sgn = dt.startswith('s')
            if op == 'add':
                r = xs[0] + xs[1]
            elif op == 'sub':
                r = xs[0] - xs[1]
            elif op == 'mul':
                r = xs[0] * xs[1]
            elif op == 'mad':
                r = xs[0] * xs[1] + xs[2]
            elif op == 'and':
                r = xs[0] & xs[1]
            elif op == 'or':
                r = xs[0] | xs[1]
            elif op == 'xor':
                r = xs[0] ^ xs[1]
            elif op == 'not':
                r = ~xs[0]
            elif op == 'shl':
                r = np.where(xs[1] < 32, xs[0] << (xs[1] & np.uint32(31)), np.uint32(0))
            elif op == 'shr':
                if sgn:
                    r = (xs[0].view(np.int32) >> np.minimum(xs[1], 31).astype(np.int32)).view(np.uint32)
                else:
                    r = np.where(xs[1] < 32, xs[0] >> (xs[1] & np.uint32(31)), np.uint32(0))
            elif op == 'max':
                r = np.maximum(xs[0].view(np.int32), xs[1].view(np.int32)).view(np.uint32) if sgn else np.maximum(xs[0], xs[1])
            elif op == 'min':
                r = np.minimum(xs[0].view(np.int32), xs[1].view(np.int32)).view(np.uint32) if sgn else np.minimum(xs[0], xs[1])
            elif op == 'extbf':
                pos = xs[1] & np.uint32(0xFF)
                ln = (xs[1] >> np.uint32(8)) & np.uint32(0xFF)
                v = np.where(pos < 32, xs[0] >> (pos & np.uint32(31)), np.uint32(0))
                msk = np.where(ln >= 32, np.uint32(0xFFFFFFFF), (np.uint32(1) << (ln & np.uint32(31))) - np.uint32(1))
                r = v & msk
                if sgn:
                    top = np.where(ln > 0, (r >> (np.maximum(ln, 1) - np.uint32(1))) & np.uint32(1), np.uint32(0))
                    r = np.where((top == 1) & (ln < 32), r | ~msk, r)
            elif op == 'neg':
                r = np.uint32(0) - xs[0]
            elif op == 'abs':
                r = np.abs(xs[0].view(np.int32)).view(np.uint32)
            elif op == 'popcnt':
                r = np.array([bin(int(x)).count('1') for x in xs[0]], np.uint32)
            else:
                raise RuntimeError('int op ' + ins.text)
            self.write(ins.dsts[0], np.asarray(r).astype(np.uint32), m)

    def run(self):
        order, bbs = self.prog['order'], self.prog['bbs']
        incoming = {b: {} for b in order}
        incoming[order[0]][-1] = np.ones(self.n, bool)
        pos = {b: k for k, b in enumerate(order)}
        for b in order:
            via = incoming[b]
            mask = np.zeros(self.n, bool)
            for v in via.values():
                mask |= v
            mask &= self.alive
            if not mask.any():
                continue
            rest, taken = self.exec_bb(b, mask, via)
            succ = bbs[b]['succ']
            for t, v in taken.items():
                if pos.get(t, -1) <= pos[b]:
                    raise RuntimeError('a branch backwards')
                incoming[t][b] = incoming[t].get(b, np.zeros(self.n, bool)) | v
            fall = [s for s in succ if s not in taken]
            if rest.any():
                if len(fall) == 1:
                    incoming[fall[0]][b] = incoming[fall[0]].get(b, np.zeros(self.n, bool)) | rest
                elif len(fall) > 1:
                    raise RuntimeError(f'BB:{b}: unclear fall-through {fall}')
        exited = getattr(self, 'exited', np.zeros(self.n, bool))
        return self.alive & exited, self.out


def prepare(ir):
    prog = parse(ir)
    preds = {b: [] for b in prog['order']}
    for b in prog['order']:
        for s in prog['bbs'][b]['succ']:
            preds[s].append(b)
    prog['preds'] = preds
    return prog


def outputs(prog, lanes=4096, seed=1):
    r = Run(prog, Inputs(lanes, seed))
    return r.run()


def compare_irs(ir_a, ir_b, lanes=4096, seeds=(1, 2)):
    pa, pb = prepare(ir_a), prepare(ir_b)
    for seed in seeds:
        la, oa = outputs(pa, lanes, seed)
        lb, ob = outputs(pb, lanes, seed)
        if not np.array_equal(la, lb):
            k = int(np.nonzero(la != lb)[0][0])
            return False, f'seed {seed}: lane {k} written {bool(la[k])} against {bool(lb[k])} (discard or exit)'
        if set(oa) != set(ob):
            return False, f'outputs {sorted(oa)} against {sorted(ob)}'
        for r in sorted(oa):
            a, b = oa[r][la], ob[r][lb]
            fa, fb = f32(a), f32(b)
            same = (a == b) | (np.isnan(fa) & np.isnan(fb))
            if not same.all():
                k = int(np.nonzero(~same)[0][0])
                return False, (f'seed {seed}: {r} differs on {int((~same).sum())} of {int(la.sum())} lanes, e.g. '
                               f'{fa[k]!r} (0x{int(a[k]):08x}) against {fb[k]!r} (0x{int(b[k]):08x})')
    return True, f'{lanes * len(seeds)} inputs, {int(la.sum())} written in the last'


def compare_texts(text_a, text_b, stage='frag', lanes=4096, flags_a=None, flags_b=None):
    if text_a == text_b and flags_a == flags_b:
        return True, 'the same text'
    ia, ib = ir_of(text_a, stage, flags_a), ir_of(text_b, stage, flags_b)
    if ia == ib:
        return True, 'the same IR'
    return compare_irs(ia, ib, lanes)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('a')
    ap.add_argument('b')
    ap.add_argument('--stage', default='frag')
    ap.add_argument('--lanes', type=int, default=4096)
    a = ap.parse_args()
    same, detail = compare_texts(open(a.a, encoding='utf-8').read(), open(a.b, encoding='utf-8').read(), a.stage,
                                 a.lanes)
    print(('SAME: ' if same else 'DIFFERENT: ') + detail)
    return 0 if same else 1


if __name__ == '__main__':
    sys.exit(main())
