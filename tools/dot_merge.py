#!/usr/bin/env python3
"""renut-ultimate (2026-12-13, game-code idea 146): dot products merged into vectors by vmrghw / vmrglw as one pairwise-add
tree, whatever registers hold them. The XDK's matrix code (XMMatrixMultiply, XMVector4Transform and the like) makes each
element as a broadcast dot product (vmsum3fp128 / vmsum4fp128) and merges four of them; on the A57 that is eight dependent
pairwise adds and three zips where three pairwise adds give the same bits.

tools/vec_dp_merge.py (blur-nx's) does this only for registers that are a copy's own locals (vN) and proven dead after the
merge; the matrix code keeps its values in v0-v13, which a copy writes back, so in Beautiful Katamari it matches none of the
5,632 dot products. Here nothing has to be proven dead. A dot product

    simde_mm_store_ps(R.f32, simde_mm_dp_ps(A, B, IMM));

keeps its masked products in a temporary of the function and still writes R:

    simde_mm_store_ps(R.f32, REX_DP_SUM(rex_dp3 = REX_DP_PRODUCTS(A, B, IMM)));

and a merge whose two sources hold such sums (or pairs of them) takes the products instead of the registers:

    simde_mm_store_ps(D.f32, REX_DP_PAIR(rex_dp3, rex_dp4));          [d3 d4 d3 d4]
    simde_mm_store_ps(D.f32, REX_DP_QUAD(rex_dp3, rex_dp5, rex_dp4, rex_dp6));      of two pairs

The sums and pairs nothing else reads are dead and the compiler drops them; one something reads stays as it was.

Idea 149: four dot products of one vector B with the columns of a matrix whose rows the code had just transposed
(vmrghw / vmrglw) are the matrix product's row, and need neither the transposition nor pairwise adds (rex/ppc/vec_matrix.h:
the same products and sums, lane by lane). The pass follows every register's lanes through the merges of a straight stretch
(which word of which loaded vector each lane holds); where lane i of the four columns' lane j is lane i of one vector Rj:

    simde_mm_store_ps(D.f32, REX_MAT_ROW(B, R0, R1, R2, R3));

Exact: every lane is (p0 + p1) + (p2 + p3) of the same products in the same operand order (rex/ppc/vec_batch2.h). What a
register holds is followed only through a straight stretch: any other statement that writes the register, a label, a call, a
block and a statement that may change the floating-point mode forget it (the adds run at the merge, so in the dots' mode).
Runs on the generated functions and the copies' running bodies (f_...); the copies' original bodies (o_..., the guard's
reference) keep the dot products. Idempotent (--restore puts the plain forms back). RENUT_DOT_MERGE=0: nothing;
RENUT_MATRIX_ROWS=0: idea 149 alone off.

  python tools/dot_merge.py --gen app/generated [--restore] [--check]
"""
import argparse
import glob
import os
import re
import sys

R = r'(?:ctx\.|l_|ll_|m_)?v\d+'
DP = re.compile(r'^(?P<ind>\s*)simde_mm_store_ps\((?P<r>%s)\.f32, simde_mm_dp_ps\((?P<args>.*), (?P<imm>0x[0-9A-Fa-f]F)\)\);\s*$' % R)
DONE = re.compile(r'^(?P<ind>\s*)simde_mm_store_ps\((?P<r>%s)\.f32, REX_DP_SUM\(rex_dp\d+ = REX_DP_PRODUCTS\((?P<args>.*), (?P<imm>0x[0-9A-Fa-f]F)\)\)\);\s*$' % R)
MERGE = re.compile(r'^(?P<ind>\s*)simde_mm_store_si128\(\(simde__m128i\*\)(?P<d>%s)\.u32, simde_mm_unpack(?P<hl>hi|lo)_epi32\('
                   r'simde_mm_load_si128\(\(simde__m128i\*\)(?P<a>%s)\.u32\), simde_mm_load_si128\(\(simde__m128i\*\)(?P<b>%s)\.u32\)\)\);\s*$' % (R, R, R))
OURS = re.compile(r'^(?P<ind>\s*)simde_mm_store_ps\((?P<d>%s)\.f32, REX_(?:DP_PAIR2|DP_QUAD2|MAT_ROW[12]?)\(.*\)\);  // was: (?P<was>.*)$' % R)
CAPTURE = re.compile(r'^\s*rex_mv\d+ = simde_mm_load_ps\(%s\.f32\);\s*$' % R)
OPERAND = re.compile(r'^simde_mm_load_ps\((%s)\.f32\), simde_mm_load_ps\((%s)\.f32\)$' % (R, R))
DECL = re.compile(r'^\tsimde__m128 rex_(?:dp|mv)\d+(?:, rex_(?:dp|mv)\d+)*;\s*$')
REG = re.compile(r'(?<![\w.])%s(?=\.|\b)' % R)
LOADED = re.compile(r'simde_mm_load_(?:ps|si128)\((?:\(simde__m128i\*\))?%s\.\w+\)' % R)
FUNC = re.compile(r'^(?:DEFINE_REX_FUNC\w*\(|(?:template|static|\[\[|inline|REX_)[^;]*\)[^;]*\{\s*$)')
FORGET = re.compile(r'^\s*(?:[A-Za-z_]\w*:|case\b|default\b|switch\b|while\b|for\b|do\b|else\b|\}|\{)|\bsub_[0-9A-Fa-f]{8}\b|__imp__|REX_CALL|'
                    r'REX_INL|REX_LEAF|Native\(|setjmp|longjmp|asm\b|\bf_|\bo_')
MODE = re.compile(r'fpscr\.|REX_FLUSH')
MODE_OK = ('ctx.fpscr.enableFlushMode();', 'REX_FLUSH_KNOWN_ON();', 'REX_FLUSH_HOIST_KNOWN_ON();')

ROWS = os.environ.get('RENUT_MATRIX_ROWS', '1') != '0'      # idea 149
MARKER = '// renut-ultimate: dot products merged whatever register holds them (tools/dot_merge.py, game-code idea 146)\n'
END = '// (end of tools/dot_merge.py)\n'
MACROS = MARKER + '''#include <rex/ppc/vec_batch2.h>
#include <rex/ppc/vec_matrix.h>
#define REX_DP_PRODUCTS(a, b, imm) rex::ppc::DpProd<(imm)>((a), (b))
#define REX_DP_SUM(p) rex::ppc::DpSum(p)
#define REX_DP_PAIR2(p, q) rex::ppc::DpPair((p), (q))
#define REX_DP_QUAD2(p, q, r, s) rex::ppc::DpQuad((p), (q), (r), (s))
#define REX_MAT_ROW1(b, r0, r1, r2, r3) rex::ppc::VecMatRow((b), (r0), (r1), (r2), (r3))
#define REX_MAT_ROW2(b, r0, r1, r2, r3) rex::ppc::VecMatRowSwapped((b), (r0), (r1), (r2), (r3))
''' + END


class Lanes:
    """Which word of which value each lane of a register holds, through a straight stretch. A value is named by the line
    that wrote it (or by the stretch's start, for a register read before any write): a temporary can take it there."""

    def __init__(self):
        self.start, self.of = 0, {}

    def reset(self, line):
        self.start, self.of = line, {}

    def get(self, r):
        if r not in self.of:
            self.of[r] = tuple(((self.start, r), k) for k in range(4))
        return self.of[r]

    def write(self, r, line):
        self.of[r] = tuple(((line, r), k) for k in range(4))


def row_of(dots, quad):
    """(swapped, B, [R0..R3]) when the four dot products quad = (p, q, r, s) are lane 0..3 of a row times a matrix."""
    d = [dots.get(t) for t in quad]
    if any(x is None for x in d):
        return None
    for side in (0, 1):         # the operand all four share
        common = d[0][side]
        if any(x[side] != common for x in d) or len({v for v, _ in common}) != 1 or [k for _, k in common] != [0, 1, 2, 3]:
            continue
        rows = []
        for j in range(4):
            col = [d[i][1 - side][j] for i in range(4)]
            if len({v for v, _ in col}) != 1 or [k for _, k in col] != [0, 1, 2, 3]:
                break
            rows.append(col[0][0])
        if len(rows) == 4:
            return side == 1, common[0][0], rows
    return None


LABEL = re.compile(r'^\s*(?:[A-Za-z_]\w*\s*:(?!:)|case\b|default\b|switch\b)')
LOOPS = re.compile(r'^\s*(?:while|for|do)\b')


def blocks_of(lines, i, j):
    """{opening line: closing line} of the blocks without a label, a loop, a call, a change of the floating-point mode or
    a dot product: what they write is all that matters to the statements around them."""
    out, open_, bad = {}, [], []
    for x in range(i + 1, j):
        l = lines[x]
        s = l.split('//')[0].strip()
        if not s or s.startswith('#'):
            continue
        hard = (LABEL.match(l) or LOOPS.match(l) or 'simde_mm_dp_ps(' in l or (MODE.search(l) and s not in MODE_OK) or
                re.search(r'\bsub_[0-9A-Fa-f]{8}\b|__imp__|REX_CALL|REX_INL|REX_LEAF|Native\(|setjmp|longjmp|asm\b|\bf_|\bo_', l))
        if hard:
            bad = [True] * len(bad)
        if s.startswith('}'):
            if not open_:
                return {}
            a, b = open_.pop(), bad.pop()
            if not b and s == '}':
                out[a] = x
            if not s.endswith('{'):
                continue
        if s.endswith('{') and s.count('{') == s.count('}') + 1 or s in ('} else {',):
            open_.append(x)
            bad.append(bool(hard) or s.startswith('}'))
        elif s.count('{') != s.count('}') and not s.startswith('}'):
            return {}
    return out


def rewrite(lines, i, j, st):
    """One function's body, lines[i:j] (its opening line first): returns the new lines."""
    n, state, dots, lanes = 0, {}, {}, Lanes()
    new_line, after, captured, merged = {}, {}, {}, False
    lanes.reset(i)

    def capture(value):
        if value not in captured:
            captured[value] = 'rex_mv%d' % len(captured)
            after.setdefault(value[0], []).append('\t%s = simde_mm_load_ps(%s.f32);' % (captured[value], value[1]))
        return captured[value]

    blocks, skip, other, last, parts = blocks_of(lines, i, j), i, False, set(), []
    for x in range(i + 1, j):
        l = lines[x]
        if x <= skip:
            continue
        if x in blocks:     # one statement, as far as the registers go: a value they leave is there after the closing brace
            skip = blocks[x]
            for r in {r for y in range(x, skip + 1) for r in REG.findall(LOADED.sub('', lines[y]))}:
                state.pop(r, None)
                lanes.write(r, skip)
                if parts:
                    parts[-1].add(r)
            last, other = set(), False
            continue
        s = l.strip()
        if s.startswith('#'):       # what a conditional part writes is there after its #endif (a capture never goes inside)
            if s.startswith('#if'):
                parts.append(set())
            elif s.startswith('#endif') and parts:
                regs = parts.pop()
                if parts:
                    parts[-1] |= regs
                if other:
                    last |= regs
                else:
                    for r in regs:
                        state.pop(r, None)
                        lanes.write(r, x)
            continue
        if parts:
            parts[-1] |= set(REG.findall(LOADED.sub('', l)))
        if s == 'else':     # the next statement ends an if: what either branch writes is there after it
            other = True
            continue
        if other:
            other = False
            if not FORGET.search(l):
                for r in last | set(REG.findall(LOADED.sub('', l))):
                    state.pop(r, None)
                    lanes.write(r, x)
                last = set()
                continue
        m = DP.match(l)
        if m:
            t = 'rex_dp%d' % n
            n += 1
            o = OPERAND.match(m.group('args'))
            if o and m.group('imm') == '0xFF':
                dots[t] = (lanes.get(o.group(1)), lanes.get(o.group(2)))
            new_line[x] = '%ssimde_mm_store_ps(%s.f32, REX_DP_SUM(%s = REX_DP_PRODUCTS(%s, %s)));' % (
                m.group('ind'), m.group('r'), t, m.group('args'), m.group('imm'))
            state[m.group('r')] = ('dot', t)
            lanes.write(m.group('r'), x)
            st['dots'] += 1
            continue
        m = MERGE.match(l)
        if m:
            a, b, d = state.get(m.group('a')), state.get(m.group('b')), m.group('d')
            new = val = None
            if a and b:
                if a[0] == 'dot' and b[0] == 'dot':
                    new, val = 'REX_DP_PAIR2(%s, %s)' % (a[1], b[1]), ('pair', a[1], b[1])
                    st['pairs'] += 1
                else:       # [a0 b0 a1 b1]; a lone dot is the pair of itself
                    a0, a1 = (a[1], a[1]) if a[0] == 'dot' else a[1:]
                    b0, b1 = (b[1], b[1]) if b[0] == 'dot' else b[1:]
                    row = row_of(dots, (a0, b0, a1, b1)) if ROWS else None
                    if row:
                        new = 'REX_MAT_ROW%d(%s, %s)' % (2 if row[0] else 1, capture(row[1]), ', '.join(capture(v) for v in row[2]))
                        st['rows'] += 1
                    else:
                        new = 'REX_DP_QUAD2(%s, %s, %s, %s)' % (a0, b0, a1, b1)
                        st['quads'] += 1
            la, lb = lanes.get(m.group('a')), lanes.get(m.group('b'))
            k = 2 if m.group('hl') == 'hi' else 0
            state.pop(d, None)
            if new:
                merged = True
                new_line[x] = '%ssimde_mm_store_ps(%s.f32, %s);  // was: %s' % (m.group('ind'), d, new, l.strip())
                lanes.write(d, x)
                if val:
                    state[d] = val
            else:
                lanes.of[d] = (la[k], lb[k], la[k + 1], lb[k + 1])
            continue
        if not s or s.startswith('//'):
            continue
        if FORGET.search(l) or (MODE.search(l) and s not in MODE_OK):
            state.clear()
            dots.clear()
            lanes.reset(x)
            continue
        last = set(REG.findall(LOADED.sub('', l)))
        for r in last:
            state.pop(r, None)
            lanes.write(r, x)
    if not merged:      # nothing to gain: the function as it was
        return lines[i:j], 0
    out = []
    for x in range(i, j):
        out.append(new_line.get(x, lines[x]))
        if x == i:
            out.append('\tsimde__m128 ' + ', '.join(['rex_dp%d' % k for k in range(n)] + ['rex_mv%d' % k for k in range(len(captured))]) + ';')
        out += after.get(x, [])
    return out, 1


def restore(text):
    out = []
    for l in text.split('\n'):
        if DECL.match(l) or CAPTURE.match(l):
            continue
        m = DONE.match(l)
        if m:
            l = '%ssimde_mm_store_ps(%s.f32, simde_mm_dp_ps(%s, %s));' % (m.group('ind'), m.group('r'), m.group('args'), m.group('imm'))
        else:
            m = OURS.match(l)
            if m:
                l = m.group('ind') + m.group('was')
        out.append(l)
    return '\n'.join(out)


def one(text, st):
    lines, out, i = text.split('\n'), [], 0
    while i < len(lines):
        l = lines[i]
        if not (l and not l[0].isspace() and FUNC.match(l) and l.rstrip().endswith('{')):
            out.append(l)
            i += 1
            continue
        j = i + 1
        while j < len(lines) and not (lines[j].startswith('}')):
            j += 1
        if re.search(r'\bo_sub_|\bo_[0-9A-F]{8}', l) or not any('simde_mm_dp_ps(' in x for x in lines[i:j]):
            out += lines[i:j]
        else:
            new, hit = rewrite(lines, i, j, st)
            out += new
            st['functions'] += hit
        i = j
    return '\n'.join(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--restore', action='store_true')
    ap.add_argument('--check', action='store_true', help='count only')
    a = ap.parse_args()
    on = os.environ.get('RENUT_DOT_MERGE', '1') != '0' and not a.restore
    st = {'dots': 0, 'pairs': 0, 'quads': 0, 'rows': 0, 'functions': 0}
    for path in sorted(glob.glob(os.path.join(a.gen, '*_recomp.*.cpp'))) + sorted(glob.glob(os.path.join(a.gen, 'hot', 'n_*.h'))):
        old = open(path, encoding='utf-8', newline='').read()
        if 'simde_mm_dp_ps(' not in old and 'rex_dp' not in old:
            continue
        new = restore(old)
        if on:
            new = one(new, st)
        if new != old and not a.check:
            open(path, 'w', encoding='utf-8', newline='').write(new)
    pch = glob.glob(os.path.join(a.gen, '*_pch.h'))[0]
    text = open(pch, encoding='utf-8', newline='').read()
    new = text
    if MARKER in new:
        i = new.index(MARKER)
        new = new[:i] + new[new.index(END, i) + len(END):]
    if on:
        new = new.rstrip('\n') + '\n' + MACROS
    if new != text and not a.check:
        open(pch, 'w', encoding='utf-8', newline='').write(new)
    if a.restore:
        print('dot_merge: the plain dot products restored')
    else:
        print('dot_merge: %(dots)d dot products in %(functions)d functions with a merge; %(pairs)d pairs, %(quads)d quads, '
              '%(rows)d matrix rows' % st
              if on else 'dot_merge: off (RENUT_DOT_MERGE=0)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
