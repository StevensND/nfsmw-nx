#!/usr/bin/env python3
"""renut-ultimate (2026-12-13, game-code ideas 159 and 179): the 360 compiler's unaligned vector loads as one load.

The Xenon has no unaligned vector load: the compiler reads both aligned blocks (lvlx vA at e, lvrx vB at e + 16) and ors
them. The generated code makes each half from an aligned load and a table shuffle whose mask is loaded too, the right half
behind a test: about fourteen instructions and four loads for what one `ldr q; rev` reads. Port 438 (localize_native.py,
merge_vector_loads) merges the triples whose two addresses are the same register or test equal at run time with nothing but
plain register arithmetic in between, 452 of them in Beautiful Katamari's copies; about 1,900 pairs stay, most of them
because the compiler computes e and e + 16 in two registers (r10 = r31 + 576 and r11 = r31 + 576, offsets 16 and 32).

Here the addresses are followed as symbols (tools/guest_values.py: a register's value at some line, plus a constant,
through the whole function). Where vC = vA | vB, vA is lvlx's value at e, vB is lvrx's at e + 16, the three stand in one
stretch without a label, and no statement between the two loads writes memory,

    rex_uv0 = REX_LOAD_UNALIGNED(temp.u32 - 16u);               after the later of the two loads (temp: its address)
    simde_mm_store_si128((simde__m128i*)vC.u8, rex_uv0);        in the `or`'s place

vA and vB keep their statements: where nothing reads them the compiler drops them, loads and all.

Idea 179: vspltw vD, vA, 0 of an lvlx's value (the compiler's way to spread one float over a vector) is the word at e in
every lane: one word load and a dup, for an address with e & 15 <= 12 (every 4-aligned one; the rare other keeps the
original form at run time, REX_LOAD_SPLAT).

Exact: the same bytes of the same two blocks (for an e that is a multiple of 16 lvrx gives zero and lvlx the whole block:
the same 16 bytes), read where the later load was, with no store in between. On Windows, whose physical view from
0xE0000000 on lies 4 KB higher, a load across that border takes the two-block form (rex/ppc/vec_unaligned_loads.h).
Runs on the generated functions and the copies' running bodies (f_...); the guard's o_... keep the original statements.
Idempotent (--restore). RENUT_VEC_UNALIGNED=0: nothing; RENUT_VEC_SPLAT_LOAD=0: idea 179 alone off.

  python tools/vec_unaligned_loads.py --gen app/generated [--restore] [--check]
"""
import argparse
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import guest_values as gv  # noqa: E402

V = gv.V
LOADV = r'simde_mm_load_si128\(\(simde__m128i\*\)'
STOREV = r'simde_mm_store_si128\(\(simde__m128i\*\)'
BLOCK = r'REX_SHUFFLE_TABLE\(' + LOADV + r'REX_RAW_ADDR\((?P<t>(?:ctx\.)?temp)\.u32 & ~0xF\)\), &VectorMask%s\[\((?P=t)\.u32 & 0xF\) \* 16\]\)'
LEFT = re.compile(r'^(\s*)' + STOREV + r'(?P<d>%s)\.u8, ' % V + BLOCK % 'L' + r'\);\s*$')
RIGHT = re.compile(r'^(\s*)' + STOREV + r'(?P<d>%s)\.u8, (?:ctx\.)?temp\.u32 & 0xF \? ' % V + BLOCK % 'R' + r' : simde_mm_setzero_si128\(\)\);\s*$')
OR = re.compile(r'^(?P<i>\s*)' + STOREV + r'(?P<d>%s)\.u8, simde_mm_or_si128\(' % V + LOADV + r'(?P<a>%s)\.u8\), ' % V + LOADV + r'(?P<b>%s)\.u8\)\)\);\s*$' % V)
SPLAT = re.compile(r'^(?P<i>\s*)' + STOREV + r'(?P<d>%s)\.u32, simde_mm_shuffle_epi32\(' % V + LOADV + r'(?P<a>%s)\.u32\), 0xFF\)\);\s*$' % V)
OURS = re.compile(r'^(?P<i>\s*)' + STOREV + r'%s\.u(?:8|32), rex_uv\d+\);  // was: (?P<was>.*)$' % V)
TAKEN = re.compile(r'^\s*rex_uv\d+ = REX_LOAD_(?:UNALIGNED|SPLAT)\(.*\);\s*$')
DECL = re.compile(r'^\tsimde__m128i rex_uv\d+(?:, rex_uv\d+)*;\s*$')
FUNC = re.compile(r'^(?:DEFINE_REX_FUNC\w*\(|(?:template|static|\[\[|inline|REX_|BANJO_HOT_ROOT_SPEC)[^;]*\)[^;]*\{\s*$)')
STOPPED = re.compile(r'^\s*(?:if \(s\.Stopped\(\)\) return;|s\.Hit\(\d+\);)\s*$')
VREG = re.compile(r'(?<![\w.])%s(?!\w)' % V)
LOADED = re.compile(LOADV + r'%s\.\w+\)|simde_mm_load_ps\(%s\.f32\)' % (V, V))
# What only reads: the loads, and plain arithmetic. Everything else may write memory.
MEMORY = re.compile(r'STORE|Note\(|REX_CARD|REX_STV|DCBZ|memcpy|memset|REX_GUEST|CAS|REX_DEAD|REX_CHAIN|BARRIER|SYNC|MMIO|volatile|REX_RAW_ADDR|\*\(|base\b|ctx\b(?!\.(?:[rvf]\d+|temp|cr\d|xer|ctr|lr|fpscr)\b)')
READS = re.compile(r'REX_LOAD(?:_D)?_(?:U8|U16|U32|U64|F32|F64|F32ANY|F64ANY)(?:_R)?\(|REX_RO_\w+\(')

SPLATS = os.environ.get('RENUT_VEC_SPLAT_LOAD', '1') != '0'
MARKER = '// renut-ultimate: unaligned vector loads as one load (tools/vec_unaligned_loads.py, game-code ideas 159 and 179)\n'
END = '// (end of tools/vec_unaligned_loads.py)\n'
MACROS = MARKER + '''#include <rex/ppc/vec_unaligned_loads.h>
#define REX_LOAD_UNALIGNED(ea) REX_BSWAP128(rex::ppc::LoadBlockUnaligned(base, (u32)(ea)))
#define REX_LOAD_SPLAT(ea) rex::ppc::LoadWordSplat(base, (u32)(ea))
''' + END


def rewrite(lines, i, j, st):
    """lines[i:j], a function from its opening line to before its closing brace, with the loads merged."""
    vecs, count = {}, [0]           # count: the statements so far that may have written memory
    taken, new, need = {}, {}, {}

    def visit(x, l, state, maybe):
        m = LEFT.match(l) or RIGHT.match(l)
        if m:
            if maybe:
                vecs.pop(m.group('d'), None)
            else:
                vecs[m.group('d')] = ('L' if 'VectorMaskL' in l else 'R', state.at(m.group('t')), x, count[0], m.group('t'))
            return
        m = OR.match(l)
        if m and not maybe:
            a, b = vecs.get(m.group('a')), vecs.get(m.group('b'))
            if a and b and a[0] != b[0] and a[3] == b[3]:
                a, b = (a, b) if a[0] == 'L' else (b, a)
                if a[1][0] == b[1][0] and (b[1][1] - a[1][1]) & 0xFFFFFFFF == 16:
                    late = a if a[2] > b[2] else b
                    e = '%s.u32' % late[4] + ('' if late is a else ' - 16u')
                    key = (late[2], e)
                    if key not in taken:
                        taken[key] = 'rex_uv%d' % len(taken)
                        need.setdefault(late[2], []).append('%s%s = REX_LOAD_UNALIGNED(%s);' % (m.group('i'), taken[key], e))
                    new[x] = '%ssimde_mm_store_si128((simde__m128i*)%s.u8, %s);  // was: %s' % (m.group('i'), m.group('d'), taken[key], l.strip())
                    st['loads'] += 1
            vecs.pop(m.group('d'), None)
            return
        m = SPLAT.match(l)
        if m and not maybe:
            a = vecs.get(m.group('a'))
            if SPLATS and a and a[0] == 'L':
                key = (a[2], 'splat')
                if key not in taken:
                    taken[key] = 'rex_uv%d' % len(taken)
                    need.setdefault(a[2], []).append('%s%s = REX_LOAD_SPLAT(%s.u32);' % (m.group('i'), taken[key], a[4]))
                new[x] = '%ssimde_mm_store_si128((simde__m128i*)%s.u32, %s);  // was: %s' % (m.group('i'), m.group('d'), taken[key], l.strip())
                st['splats'] += 1
            vecs.pop(m.group('d'), None)
            return
        if STOPPED.match(l) or l.lstrip().startswith('#'):
            return
        if MEMORY.search(READS.sub('', l)) or gv.CTX.search(l) or any(not gv.PURE.match(n) for n in gv.CALLEE.findall(l)):
            count[0] += 1
        if gv.CTX.search(l):
            for r in [r for r in vecs if r.startswith('ctx.')]:
                del vecs[r]
        for r in set(VREG.findall(LOADED.sub('', l))):
            vecs.pop(r, None)

    # a label ends a stretch: what the vectors hold is forgotten (the integers are followed through it)
    def label(x):
        vecs.clear()
        count[0] += 1

    if not gv.run(lines, i, j, visit, label):
        st['refused'] += 1
        return lines[i:j], 0
    if not new:
        return lines[i:j], 0
    out = []
    for x in range(i, j):
        out.append(new.get(x, lines[x]))
        if x == i:
            out.append('\tsimde__m128i ' + ', '.join('rex_uv%d' % k for k in range(len(taken))) + ';')
        out += need.get(x, [])
    return out, 1


def restore(text):
    out = []
    for l in text.split('\n'):
        if DECL.match(l) or TAKEN.match(l):
            continue
        m = OURS.match(l)
        out.append(m.group('i') + m.group('was') if m else l)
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
        while j < len(lines) and not lines[j].startswith('}'):
            j += 1
        if re.search(r'\bo_sub_|\bo_[0-9A-F]{8}', l) or not any('VectorMaskL' in x for x in lines[i:j]):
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
    on = os.environ.get('RENUT_VEC_UNALIGNED', '1') != '0' and not a.restore
    st = {'loads': 0, 'splats': 0, 'functions': 0, 'refused': 0}
    for path in sorted(glob.glob(os.path.join(a.gen, '*_recomp.*.cpp'))) + sorted(glob.glob(os.path.join(a.gen, 'hot', 'n_*.h'))):
        old = open(path, encoding='utf-8', newline='').read()
        if 'VectorMaskL' not in old and 'rex_uv' not in old:
            continue
        new = restore(old)
        if on:
            new = one(new, st)
        if new != old and not a.check:
            open(path, 'w', encoding='utf-8', newline='').write(new)
    pch = glob.glob(os.path.join(a.gen, '*_pch.h'))[0]
    text = new = open(pch, encoding='utf-8', newline='').read()
    if MARKER in new:
        i = new.index(MARKER)
        new = new[:i] + new[new.index(END, i) + len(END):]
    if on:
        new = new.rstrip('\n') + '\n' + MACROS
    if new != text and not a.check:
        open(pch, 'w', encoding='utf-8', newline='').write(new)
    if a.restore:
        print('vec_unaligned_loads: the two-block loads restored')
    elif not on:
        print('vec_unaligned_loads: off (RENUT_VEC_UNALIGNED=0)')
    else:
        print('vec_unaligned_loads: %(loads)d lvlx / lvrx / vor loads as one, %(splats)d lvlx / vspltw as one word, in %(functions)d functions (%(refused)d not readable)' % st)
    return 0


if __name__ == '__main__':
    sys.exit(main())
