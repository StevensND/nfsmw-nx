"""Game-code idea 41 (renut-ultimate, 2026-12-09; docs/game-code-ideas.md): the stack pointer's update forms write the
whole register.

The generator writes a `stwu r1,-N(r1)` (and the other update forms on r1) as `ea = -N + r1.u32; ...; r1.u32 = ea;`:
the low half of the 64-bit register, its high half kept. On the 360 an update form puts the effective address in the
whole register, and r1's high half is zero in every state the game reaches (the kernel starts each thread's stack in
the 32-bit space, and every write of r1 is such an update, a small add or a 32-bit load). So `r1.u64 = ea;` (ea is
32 bits: zero-extended) is the same value, closer to the hardware, and cheaper:
  - in a register (the r1 local of tools/r1_local.py, the copies' l_r1) a 32-bit write into a 64-bit union is a
    bit-field insert (bfxil) instead of nothing (a w-register write zero-extends);
  - in the context (ctx.r1.u32 = ea) it is a 4-byte store into the 8-byte field, which the callee's 8-byte load of
    ctx.r1 (its r1 local, its prologue) cannot take forwarded from the store queue on the Cortex-A57.
Beautiful Katamari: 27,620 r1l, 2,180 ctx.r1 and 2,159 l_r1 writes.

A late step, after every analysis that reads these lines, before tools/tail_calls.py; --restore (first) takes them
back. RENUT_R1_FULL_WRITES=0: not written.

    python tools/r1_full_writes.py --gen app/generated [--restore] [--check]
"""
import argparse
import glob
import os
import re
import sys

ON = os.environ.get('RENUT_R1_FULL_WRITES', '1') != '0'
MARK = '  // game-code idea 41'
FORWARD = re.compile(r'^(\s*)(r1l|l_r1|ll_r1|ctx\.r1)\.u32 = ea;((?: REX_R1_SYNC\(\);)?)$')
BACK = re.compile(r'^(\s*)(r1l|l_r1|ll_r1|ctx\.r1)\.u64 = ea;((?: REX_R1_SYNC\(\);)?)' + re.escape(MARK) + '$')


def rewrite(lines, on):
    n = 0
    out = []
    for l in lines:
        m = BACK.match(l)
        if m:
            l = '%s%s.u32 = ea;%s' % (m.group(1), m.group(2), m.group(3))
        if on:
            m = FORWARD.match(l)
            if m:
                l = '%s%s.u64 = ea;%s%s' % (m.group(1), m.group(2), m.group(3), MARK)
                n += 1
        out.append(l)
    return out, n


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True)
    ap.add_argument('--restore', action='store_true')
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    files = sorted(glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')) + glob.glob(os.path.join(a.gen, 'hot', 'n_*.h')))
    if not files:
        sys.exit('ERROR (post-codegen patch): r1_full_writes: no generated files in %s' % a.gen)
    total = changed = 0
    for path in files:
        text = open(path, encoding='utf-8').read()
        lines, n = rewrite(text.split('\n'), ON and not a.restore)
        total += n
        new = '\n'.join(lines)
        if new != text:
            changed += 1
            if not a.check:
                open(path, 'w', encoding='utf-8', newline='\n').write(new)
    if a.restore:
        print('r1_full_writes: r1 low-half writes back (%d files)' % changed)
    else:
        print('r1_full_writes%s: %d writes of r1 as the whole register (%d files changed; game-code idea 41%s)' %
              (' (check only)' if a.check else '', total, changed, '' if ON else ': OFF'))


if __name__ == '__main__':
    main()
