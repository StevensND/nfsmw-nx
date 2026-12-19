"""Game-code idea 86 (renut-ultimate, 2026-12-09; docs/game-code-ideas.md): a guest double stored from the vector unit.

A `stfd` is written `REX_STORE_D_U64(r, d, fN.u64)`: the register's bits byte-swapped in an integer register, so GCC
moves the double across (`fmov x, d`, the 5-cycle move between the register files on the Cortex-A57), swaps it and
stores it. blur-nx's #231 (tools/float_loads.py --doubles, rex/ppc/float_be.h's DoubleFromBigEndian) did the loads the
other way round; this is the stores' counterpart: REX_STORE_D_F64BE(r, d, fN.f64), rex::ppc::DoubleToBigEndian
(`rev64 v.8b; str d`). Only the bits move (no floating-point operation, so no NaN is quieted): the same bytes in guest
memory. The carded form (REX_STORE_D_F64BE_C) marks its card as REX_STORE_D_U64_C does; the copies' forms
(BANJO_HOT_STORE_D_F64BE[_C], app/src/cpu/banjo_hot_common.h) record their store for the guard as before. Not where
the register was last set as an integer on the same straight stretch (`f0.s64 = ...`: fctiwz / fctidz before the stfd
that moves the result to an integer register through the stack): GCC keeps that value in an integer register, and
storing it from the vector unit would add the move instead of saving it.
Beautiful Katamari: 3,185 such stores in the generated tree, 1,916 in the copies.

A late step (after tools/card_groups.py; --restore first gives REX_STORE_D_U64 back). RENUT_DOUBLE_STORES=0: not
written; compile switch REX_DOUBLE_STORES_INTEGER (CMake RENUT_DOUBLE_STORES_VECTOR=OFF): the integer form.

    python tools/double_stores.py --gen app/generated [--restore] [--check]
"""
import argparse
import glob
import os
import re
import sys

ON = os.environ.get('RENUT_DOUBLE_STORES', '1') != '0'
FORWARD = re.compile(r'\b(REX_STORE_D_U64|BANJO_HOT_STORE_D_U64)(_C)?\(((?:REX_SD\()?[\w.]+\)?), (-?\d+), ((?:ctx\.|l{1,2}_)?f\d+)\.u64\)')
BACK = re.compile(r'\b(REX_STORE_D_F64BE|BANJO_HOT_STORE_D_F64BE)(_C)?\(((?:REX_SD\()?[\w.]+\)?), (-?\d+), ((?:ctx\.|l{1,2}_)?f\d+)\.f64\)')
MARKER = '// renut-ultimate: double stores from the vector unit (tools/double_stores.py, game-code idea 86)'
END = '// (end of the double stores of tools/double_stores.py)\n'
MACROS = MARKER + '''
#include <rex/ppc/float_be.h>
#ifndef REX_STORE_D_F64BE
#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(REX_DOUBLE_STORES_INTEGER)
#define REX_STORE_D_F64BE(r, d, f) rex::ppc::DoubleToBigEndian(REX_ADDR_D(r, d), (f))
#else
#define REX_STORE_D_F64BE(r, d, f) REX_STORE_D_U64(r, d, std::bit_cast<u64>((double)(f)))
#endif
#define REX_STORE_D_F64BE_C(r, d, f) \\
  ({ const u32 rex_card_r_ = (u32)(r); REX_STORE_D_F64BE(rex_card_r_, d, f); REX_CARD(rex_card_r_ + (u32)(d)); })
#endif
''' + END


STRETCH_END = re.compile(r'^\s*(?:loc_\w+:|case\b|default:)|[{}]|\(ctx, base\)|REX_CALL')


def integer_value(lines, k, reg):
    """Whether the float register `reg` was last set, on the same straight stretch before lines[k], as an integer
    (`.u64 =`, `.s64 =`: a conversion's result, which GCC keeps in an integer register: storing it from the vector unit
    would add the move it saves elsewhere)."""
    write = re.compile(r'(?<![\w.])' + re.escape(reg) + r'(\.\w+)?\s*=[^=]')
    for q in range(k - 1, max(-1, k - 60), -1):
        l = lines[q]
        if l.lstrip().startswith('//'):
            continue
        w = write.search(l)
        if w:
            return w.group(1) in ('.u64', '.s64', '.u32', '.s32')
        if STRETCH_END.search(l):
            return False
    return False


def rewrite(text, on):
    n = [0]
    text = BACK.sub(lambda m: '%s%s(%s, %s, %s.u64)' % (m.group(1).replace('F64BE', 'U64'), m.group(2) or '',
                                                        m.group(3), m.group(4), m.group(5)), text)
    if on:
        lines = text.split('\n')

        def fwd(m, k):
            if integer_value(lines, k, m.group(5)):
                return m.group(0)
            n[0] += 1
            return '%s%s(%s, %s, %s.f64)' % (m.group(1).replace('U64', 'F64BE'), m.group(2) or '', m.group(3),
                                             m.group(4), m.group(5))
        for k, l in enumerate(lines):
            if 'U64' in l and '.u64)' in l:
                lines[k] = FORWARD.sub(lambda m: fwd(m, k), l)
        text = '\n'.join(lines)
    return text, n[0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True)
    ap.add_argument('--restore', action='store_true')
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    files = sorted(glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')) + glob.glob(os.path.join(a.gen, 'hot', 'n_*.h')))
    pchs = glob.glob(os.path.join(a.gen, '*_pch.h'))
    if not files or len(pchs) != 1:
        sys.exit('ERROR (post-codegen patch): double_stores: no generated files or no single *_pch.h in %s' % a.gen)
    on = ON and not a.restore
    total = changed = 0
    for path in files:
        text = open(path, encoding='utf-8').read()
        new, n = rewrite(text, on)
        total += n
        if new != text:
            changed += 1
            if not a.check:
                open(path, 'w', encoding='utf-8', newline='\n').write(new)
    text = open(pchs[0], encoding='utf-8').read()
    new = text
    if MARKER in new:
        s = new.index(MARKER)
        new = new[:s] + new[new.index(END, s) + len(END):]
    if on:
        anchor = '#define REX_MEMORY_SIZE'
        if anchor not in new:
            sys.exit('ERROR (post-codegen patch): double_stores: no %s in %s' % (anchor, pchs[0]))
        new = new.replace(anchor, MACROS + anchor, 1)
    if new != text and not a.check:
        open(pchs[0], 'w', encoding='utf-8', newline='\n').write(new)
    if a.restore:
        print('double_stores: REX_STORE_D_U64 forms back (%d files)' % changed)
    else:
        print('double_stores%s: %d double stores from the vector unit (%d files changed; game-code idea 86%s)' %
              (' (check only)' if a.check else '', total, changed, '' if ON else ': OFF'))


if __name__ == '__main__':
    main()
