#!/usr/bin/env python3
"""Port 1168 (clos2-nx, jetstrike94, 2026-12-26): the functions that change a register the PowerPC ABI preserves without
saving it first.

BLUR_LOCALIZE_ABI_TRUST=1 (port 150) leaves out the machine copies' reloads of the non-volatile registers (r14-r31,
f14-f31, v14-v31, v64-v127) after a real call: wrong where a callee breaks the ABI. This reads the generated code (the
PowerPC instruction in each comment) and lists every function that writes such a register before any save of it:
exception handlers, longjmp, hand-written assembly, and what link-time code generation gave a convention of its own.
One of them that a copy calls is enough to keep the switch off, or to have its callers looked at.

  python tools/abi_breakers.py [generated folder]

A register the generated function keeps in a local of its own (non_volatile_as_local) cannot reach its caller, so only the
ones it writes in the context count: with that key, pieces of functions that share their parent's registers, and
the registers of non_volatile_as_local_keep and _exclude.

A first look: straight through each function's text, no branches followed; a function not listed may still leave a register
changed (a tail call into a listed one does). The __save / __rest helpers are left out. Counted apart, not listed: exception
funclets (addi r31,r12,-N first: they run on their owner's frame and registers), and functions whose first such write takes the
register back from the stack (the end of another function, split off).

On Katamari 36 of 37,763 functions are listed: 25 whole functions marked share_registers whose own __savegprlr calls the
generator had dropped (port 1047 keeps them), 5 pieces of vector code, 5 exception handlers and one fragment.
"""
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SAVE_CALL = re.compile(r'__save(gprlr|gpr|fpr|vmx)_(\d+)\(')
STORE = re.compile(r'^(st|dcb|icb|b|cmp|fcmp|vcmp\w*\.? *cr|mt|tw|td|sync|isync|lwsync|eieio|nop)')
REG = re.compile(r'([rfv])(\d+)$')
HANDED = re.compile(r'\bs_\w+ = ctx\.|= s_\w+;|^\t+\w+ = ctx\.\w+;')
CONTEXT = re.compile(r'\bctx\.([rfv])(\d+)\b')


def preserved(kind, n):
    return 14 <= n <= 31 or (kind == 'v' and 64 <= n <= 127)


def scan(lines):
    """{function: {register: the first write, as text}} of the functions that write a preserved register unsaved; and the
    number of functions read."""
    out, total, cur = {}, 0, None
    for line in lines:
        if line.startswith('DEFINE_REX_FUNC('):
            cur, saved, wrote, shared = line[16:line.index(')')], set(), {}, set()
            total += 1
            continue
        if cur is None:
            continue
        if line.startswith('}'):
            wrote = {r: w for r, w in wrote.items() if r in shared}
            if wrote and not cur.startswith(('__rest', '__save')):
                out[cur] = wrote
            cur = None
            continue
        m = SAVE_CALL.search(line)
        if m:
            n = int(m.group(2))
            kind = {'gprlr': 'r', 'gpr': 'r', 'fpr': 'f', 'vmx': 'v'}[m.group(1)]
            saved |= {(kind, i) for i in range(n, 128 if n >= 64 else 32)}
            continue
        m = re.match(r'\t// (\S+) (.*)$', line)
        if not m:
            if not HANDED.search(line):  # handed to a callee and put back after it
                shared.update((k, int(n)) for k, n in CONTEXT.findall(line))
            continue
        op, args = m.group(1), [x.strip() for x in m.group(2).split(',')]
        d = REG.match(args[0])
        if not d or not preserved(d.group(1), int(d.group(2))):
            continue
        reg = (d.group(1), int(d.group(2)))
        if op.startswith(('std', 'stw', 'stfd', 'stfs', 'stv')):  # a store before any write of it: a save
            if reg not in wrote:
                saved.add(reg)
        elif not STORE.match(op) and reg not in saved:
            wrote.setdefault(reg, op + ' ' + ', '.join(args))
    return out, total


def main():
    gen = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'app', 'generated')
    files = sorted(glob.glob(os.path.join(gen, '*_recomp.*.cpp')))
    if not files:
        sys.exit('no *_recomp.*.cpp in %s (run the code generator first)' % gen)
    found, total = {}, 0
    for path in files:
        with open(path, encoding='utf-8', errors='replace') as f:
            part, n = scan(f)
        found.update(part)
        total += n
    first = {f: next(iter(w.values())) for f, w in found.items()}
    tails = {f for f, w in first.items() if re.match(r'l\S+ .*\(r1\)$', w)}
    funclets = {f for f, w in first.items() if w.startswith('addi r31, r12, -')}
    for f in sorted(set(found) - tails - funclets):
        regs = ['%s%d' % r for r in sorted(found[f])]
        print('%s  %s%s  | first: %s' % (f, ' '.join(regs[:12]), ' ...' if len(regs) > 12 else '', next(iter(found[f].values()))))
    print('%d functions: %d change a preserved register they did not save; not listed: %d exception funclets, %d that only '
          'restore one from the stack' % (total, len(found) - len(tails) - len(funclets), len(funclets), len(tails)))


if __name__ == '__main__':
    main()
