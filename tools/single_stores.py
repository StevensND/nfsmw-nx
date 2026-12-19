"""Game-code idea 88 (renut-ultimate, 2026-12-09; docs/game-code-ideas.md): a guest single stored from the vector unit.

An `stfs` whose value needs no any-mode helper is written
    temp.f32 = float(f1.f64);
    REX_STORE_D_U32(r31.u32, 5268, temp.u32);           fcvt s0, d1; fmov w0, s0; rev w0, w0; str w0
so the converted single crosses to an integer register (`fmov w, s`: the 5-cycle move between the register files on the
Cortex-A57) to be swapped and stored. blur-nx's M-23 (tools/float_loads.py --any-mode) stores the any-mode forms of
CG-13 from the vector unit (REX_STORE_D_F32ANY); these plain ones it left, because its swap then took as many
instructions (game-code idea 87 made rex::ppc::FloatToBigEndian a bare `rev32`). This step writes
    REX_STORE_D_F32BE(r31.u32, 5268, f1.f64);           fcvt s0, d1; rev32 v0.8b, v0.8b; str s0
The same conversion (fcvt under the same FPCR), the same four bytes. Not where `temp` is read again before it is
written (a later load forwarded from the store: `r3.u32 = temp.u32;  /*fwd*/`). The copies' forms
(BANJO_HOT_STORE[_D]_F32BE[_C], app/src/cpu/banjo_hot_common.h) record their store for the guard as before.

A late step (after tools/store_cards.py; --restore first gives the two statements back). RENUT_SINGLE_STORES=0: not
written; compile switch REX_SINGLE_STORES_INTEGER (CMake RENUT_SINGLE_STORES_VECTOR=OFF): the integer form.

    python tools/single_stores.py --gen app/generated [--restore] [--check]
"""
import argparse
import glob
import os
import re
import sys

ON = os.environ.get('RENUT_SINGLE_STORES', '1') != '0'
CONVERT = re.compile(r'^\ttemp\.f32 = float\(((?:ctx\.|l{1,2}_)?f\d+\.f64)\);$')
STORE = re.compile(r'^\t((?:REX|BANJO_HOT)_STORE(?:_D)?)_U32(_C)?\((.*), temp\.u32\);$')
NEW = re.compile(r'^\t((?:REX|BANJO_HOT)_STORE(?:_D)?)_F32BE(_C)?\((.*), ((?:ctx\.|l{1,2}_)?f\d+\.f64)\);$')
FUNC_END = re.compile(r'^\}')
TEMP = re.compile(r'(?<![\w.])temp\.')
TEMP_WRITE = re.compile(r'^\ttemp\.\w+ = (.*)$')
MARKER = '// renut-ultimate: single stores from the vector unit (tools/single_stores.py, game-code idea 88)'
END = '// (end of the single stores of tools/single_stores.py)\n'
MACROS = MARKER + '''
#include <rex/ppc/float_be.h>
#ifndef REX_STORE_D_F32BE
#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(REX_SINGLE_STORES_INTEGER)
#define REX_STORE_F32BE(x, f) rex::ppc::FloatToBigEndian(base + (u32)(x) + REX_PHYS_HOST_OFFSET(x), float(f))
#define REX_STORE_D_F32BE(r, d, f) rex::ppc::FloatToBigEndian(REX_ADDR_D(r, d), float(f))
#else
#define REX_STORE_F32BE(x, f) REX_STORE_U32(x, std::bit_cast<u32>(float(f)))
#define REX_STORE_D_F32BE(r, d, f) REX_STORE_D_U32(r, d, std::bit_cast<u32>(float(f)))
#endif
#define REX_STORE_F32BE_C(x, f) ({ const u32 rex_card_x_ = (u32)(x); REX_STORE_F32BE(rex_card_x_, f); REX_CARD(rex_card_x_); })
#define REX_STORE_D_F32BE_C(r, d, f) \\
  ({ const u32 rex_card_r_ = (u32)(r); REX_STORE_D_F32BE(rex_card_r_, d, f); REX_CARD(rex_card_r_ + (u32)(d)); })
#endif
''' + END


def temp_dead_after(lines, k):
    """`temp` is written before it is read again after lines[k] (or the function ends first)."""
    for q in range(k + 1, len(lines)):
        line = lines[q]
        if FUNC_END.match(line):
            return True
        if line.lstrip().startswith('//') or not TEMP.search(line):
            continue
        w = TEMP_WRITE.match(line)
        return bool(w) and not TEMP.search(w.group(1))
    return True


def rewrite(text, on):
    """Returns the new text, the stores rewritten and the ones kept for a later read of temp."""
    lines = text.split('\n')
    out = []
    for line in lines:  # back to the two statements first (idempotent; --restore)
        m = NEW.match(line)
        if m:
            out.append('\ttemp.f32 = float(%s);' % m.group(4))
            out.append('\t%s_U32%s(%s, temp.u32);' % (m.group(1), m.group(2) or '', m.group(3)))
        else:
            out.append(line)
    if not on:
        return '\n'.join(out), 0, 0
    lines, out = out, []
    n = kept = 0
    i = 0
    while i < len(lines):
        c = CONVERT.match(lines[i])
        s = STORE.match(lines[i + 1]) if c and i + 1 < len(lines) else None
        if s:
            if temp_dead_after(lines, i + 1):
                out.append('\t%s_F32BE%s(%s, %s);' % (s.group(1), s.group(2) or '', s.group(3), c.group(1)))
                n += 1
                i += 2
                continue
            kept += 1
        out.append(lines[i])
        i += 1
    return '\n'.join(out), n, kept


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True)
    ap.add_argument('--restore', action='store_true')
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    files = sorted(glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')) + glob.glob(os.path.join(a.gen, 'hot', 'n_*.h')))
    pchs = glob.glob(os.path.join(a.gen, '*_pch.h'))
    if not files or len(pchs) != 1:
        sys.exit('ERROR (post-codegen patch): single_stores: no generated files or no single *_pch.h in %s' % a.gen)
    on = ON and not a.restore
    total = kept = changed = 0
    for path in files:
        text = open(path, encoding='utf-8').read()
        if 'temp.u32);' not in text and 'F32BE' not in text:
            continue
        new, n, k = rewrite(text, on)
        total += n
        kept += k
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
            sys.exit('ERROR (post-codegen patch): single_stores: no %s in %s' % (anchor, pchs[0]))
        new = new.replace(anchor, MACROS + anchor, 1)
    if new != text and not a.check:
        open(pchs[0], 'w', encoding='utf-8', newline='\n').write(new)
    if a.restore:
        print('single_stores: the two statements back (%d files)' % changed)
    else:
        print('single_stores%s: %d single stores from the vector unit, %d kept (temp read again: a forwarded load); '
              '%d files changed (game-code idea 88%s)' % (' (check only)' if a.check else '', total, kept, changed,
                                                          '' if ON else ': OFF'))


if __name__ == '__main__':
    main()
