"""Port 1266 (after MPayne3-nx, 2026-12-26): the guest instruction forms of a generated tree that the register liveness
(tools/leaf_dead_stores.py, tools/reg_liveness.py) does not know. An unknown form is safe but dear: a general or float one
reads every register, a vector one reads its destination, so the functions around it keep registers for nothing.

    python tools/liveness_unknown_forms.py --gen app/generated

A form listed here goes into the tables only after its builder (sdk/src/codegen/builders) was read: a pure one writes its
whole destination from the listed operands alone. vrlimi128 and the like do read their destination and stay out.
"""
import argparse
import collections
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import leaf_dead_stores as lds  # noqa: E402
import reg_liveness as rl  # noqa: E402

FORM = re.compile(r'^\t// ([a-z][a-z0-9.]*[+-]?)(?:[ \t]+(\S.*))?$')


def unknown(mn, operands):
    """Why the tables hold this form for one that reads more than its operands, or ''."""
    base = mn.rstrip('.').rstrip('+-')
    if lds.TRAPS.match(base) or base in ('trap', 'sc') or base.startswith('b'):
        return ''
    _, used = rl.defuse_rfv(mn, operands)
    if used & lds.ALL == lds.ALL:
        return 'reads every register'
    dest, _, rest = operands.partition(',')
    kept = rl.regs(dest) & rl.VMASK
    if kept & used and not kept & rl.regs(rest):
        if base in lds.VLOADS or (base.startswith('v') and base != 'vrlimi128'):
            return 'reads its destination'
    return ''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True)
    a = ap.parse_args()
    count, first, forms = collections.Counter(), {}, set()
    for path in sorted(glob.glob(os.path.join(a.gen, '*.cpp'))):
        with open(path, encoding='utf-8', errors='ignore') as f:
            for line in f:
                m = FORM.match(line.rstrip())
                if not m:
                    continue
                forms.add(m.group(1))
                why = unknown(m.group(1), m.group(2) or '')
                if why:
                    count[m.group(1), why] += 1
                    first.setdefault(m.group(1), m.group(2) or '')
    for (mn, why), n in count.most_common():
        print(f'{n:7d}  {mn} {first[mn]}: {why}')
    print(f'liveness_unknown_forms: {len(forms)} forms, {len(count)} the tables do not know')


if __name__ == '__main__':
    main()
