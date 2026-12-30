#!/usr/bin/env python3
"""renut-ultimate (2026-12-13, game-code idea 207): the 360 compiler's interlocked loops as one pair of exclusives.

InterlockedIncrement, -Decrement, -ExchangeAdd and -Exchange are written out in place in every Xbox 360 game (reference counts,
locks): `lwarx; addi; stwcx.; bne-`, 2,715 of Beautiful Katamari's 2,736 lwarx loops, in three shapes the generator and the
passes leave alike everywhere. Each becomes one line (rex/ppc/interlocked.h: REX_INTERLOCKED_ADD, REX_INTERLOCKED_SET), which
asks for the word's cache line once, to be written; what the loop left in its registers is left there too. The old statements
stay behind #else for the PC and for builds with the copies' guard forms. A lwarx loop of any other shape (compare and
exchange) gets its line asked for in front. Named: 3 to 4 % of the samples of Beautiful Katamari's draw thread were on these.

Runs last, on the generated functions and the copies' running bodies (f_...); the guard's o_... stay. Idempotent (--restore).
RENUT_INTERLOCKED=0: nothing. CMake RENUT_INTERLOCKED=OFF (REX_INTERLOCKED_OFF): the old statements compiled.

  python tools/interlocked.py --gen app/generated [--restore] [--check]
"""
import argparse
import collections
import glob
import os
import re
import sys

G = r'(?:(?:ctx\.|l_|ll_|m_)?r\d+)'
LABEL = re.compile(r'^(loc_[0-9A-F]{8}):\s*$')
SKIP = re.compile(r'^(?:s\.Hit\(\d+\);|REX_LOOP_BARRIER(?:_W)?\(\);|REX_PF_TRAIL\(.*\);|//.*|)$')     # (a trail rule's visit, port 1856: it stays where it is)
GUARD = r'(?:\{ if \(s\.Open\(\)\) return; )?'
END = r'(?: \})?'
STEPS = [
    re.compile(r'^((?:ctx\.)?ea) = (%s)\.u32;$' % G),
    re.compile(r'^%s(\w+(?:\.\w+)?)\.u32 = \*\(uint32_t\*\)REX_RAW_ADDR\((?:ctx\.)?ea\);%s$' % (GUARD, END)),
    re.compile(r'^(%s)\.u64 = __builtin_bswap32\((\w+(?:\.\w+)?)\.u32\);$' % G),
]
ADDI = re.compile(r'^(%s)\.s64 = (%s)\.s64 \+ (-?\d+);$' % (G, G))
ADD = re.compile(r'^(%s)\.u64 = (%s)\.u64 \+ (%s)\.u64;$' % (G, G, G))
FLAG = re.compile(r'^((?:ctx\.)?cr0)\.(lt|gt) = 0;$')
CAS = re.compile(r'^%s((?:ctx\.)?cr0)\.eq = (REX_GUEST_CAS(?:_C|_CG|_G)?)\((?:(?:ctx\.)?ea, )?reinterpret_cast<uint32_t\*>\(REX_RAW_ADDR\((?:ctx\.)?ea\)\), '
                 r'(\w+(?:\.\w+)?)\.s32, __builtin_bswap32\((%s)\.s32\)\);%s$' % (GUARD, G, END))
SO = re.compile(r'^((?:ctx\.)?cr0)\.so = ((?:ctx\.)?xer)\.so;$')
BACK = re.compile(r'^if \(!((?:ctx\.)?cr0)\.eq\) goto (loc_[0-9A-F]{8});$')
NEW, OLD, DONE = '#if defined(REX_INTERLOCKED)', '#else  // (tools/interlocked.py)', '#endif  // (tools/interlocked.py)'
SOON = re.compile(r'^\tREX_INTERLOCKED_SOON\(.*\);\s*$')
MARKER = '// renut-ultimate: the interlocked loops as one pair of exclusives (tools/interlocked.py, game-code idea 207)\n'
TAIL = '// (end of tools/interlocked.py)\n'
MACROS = MARKER + '#include <rex/ppc/interlocked.h>\n' + TAIL


def recognise(label, lines):
    """(first, last, text) of a loop's lines (from behind its label to its way back) that one line replaces; or a string, the
    register with the address, for a lwarx loop of another shape; or None."""
    body = [(k, re.sub(r'\s*//.*$', '', l).strip()) for k, l in enumerate(lines)]
    body = [(k, t) for k, t in body if not SKIP.match(t)]
    if len(body) < 3:
        return None
    a, b = STEPS[0].match(body[0][1]), STEPS[1].match(body[1][1])
    if not a or not b or not any(CAS.match(t) for _, t in body):
        return None
    ptr, res, c = a.group(2), b.group(1), STEPS[2].match(body[2][1])
    if not c or c.group(2) != res:
        return ptr
    t, at, plus, total = c.group(1), 3, None, None      # t: the register with the word; total: the one with the sum, often the same
    m = ADDI.match(body[at][1])
    if m and m.group(2) == t:
        total, plus, at = m.group(1), m.group(3), at + 1
    else:
        m = ADD.match(body[at][1])
        if m and t in m.groups()[1:]:
            other = m.group(3) if m.group(2) == t else m.group(2)
            if other in (t, m.group(1)):     # the word twice, or a sum that would grow with every failed turn
                return ptr
            total, plus, at = m.group(1), other + '.s64', at + 1
    rest = [x for _, x in body[at:]]
    if len(rest) != 6 or t == ptr:
        return ptr
    again, lt, gt, cas, so, back = STEPS[0].match(rest[0]), FLAG.match(rest[1]), FLAG.match(rest[2]), CAS.match(rest[3]), SO.match(rest[4]), BACK.match(rest[5])
    if not (again and lt and gt and cas and so and back) or again.group(2) != ptr or {lt.group(2), gt.group(2)} != {'lt', 'gt'}:
        return ptr
    cr = cas.group(1)
    if {lt.group(1), gt.group(1), so.group(1), back.group(1)} != {cr} or back.group(2) != label or cas.group(3) != res:
        return ptr
    v = cas.group(4)
    card = 'REX_CARD' if cas.group(2) == 'REX_GUEST_CAS_C' else '(void)' if cas.group(2) == 'REX_GUEST_CAS' else None
    if card is None or (v != total if plus is not None else v == t) or total == ptr:
        return ptr
    ea = a.group(1)
    if plus is not None:
        op = 'REX_INTERLOCKED_ADD(%s, %s, %s, %s, %s, %s);' % (t, total, res, ea, plus, card)
    else:
        op = 'REX_INTERLOCKED_SET(%s, %s, %s, %s.u32, %s);' % (t, res, ea, v, card)
    first, last = body[0][0], body[-1][0]
    text = ['%s = %s.u32;' % (ea, ptr), op, '%s.lt = 0;' % cr, '%s.gt = 0;' % cr, '%s.eq = 1;' % cr, '%s.so = %s.so;' % (cr, so.group(2))]
    return first, last, ['\t' + x for x in text]


def one(text, st):
    lines, out, skip, x = text.split('\n'), [], False, 0
    while x < len(lines):
        l = lines[x]
        if l and not l[0].isspace() and l.rstrip().endswith('{'):
            skip = bool(re.search(r'\bo_sub_', l))
        out.append(l)
        m = LABEL.match(l)
        x += 1
        if not m or skip:
            continue
        for y in range(x, min(x + 30, len(lines))):
            if lines[y].startswith(('loc_', '}')):
                break
            if lines[y].strip() == 'if (!cr0.eq) goto %s;' % m.group(1) or lines[y].strip() == 'if (!ctx.cr0.eq) goto %s;' % m.group(1):
                hit = recognise(m.group(1), lines[x:y + 1])
                if isinstance(hit, tuple):
                    first, last, new = hit
                    old = lines[x + first:x + last + 1]
                    out += lines[x:x + first] + [NEW] + new + [OLD] + old[:-1] + [DONE, old[-1]] + lines[x + last + 1:y + 1]
                    st['set' if '_SET(' in new[1] else 'add'] += 1
                    x = y + 1
                elif hit:
                    out.insert(len(out) - 1, '\tREX_INTERLOCKED_SOON(%s.u32);' % hit)
                    st['other'] += 1
                break
    return '\n'.join(out)


def restore(text):
    out, state = [], 0
    for l in text.split('\n'):
        if l == NEW:
            state = 1
        elif l == OLD and state == 1:
            state = 0
        elif l == DONE or SOON.match(l):
            continue
        elif state == 0:
            out.append(l)
    return '\n'.join(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--restore', action='store_true')
    ap.add_argument('--check', action='store_true', help='count only')
    a = ap.parse_args()
    on = os.environ.get('RENUT_INTERLOCKED', '1') != '0' and not a.restore
    st = collections.Counter()
    for path in sorted(glob.glob(os.path.join(a.gen, '*_recomp.*.cpp'))) + sorted(glob.glob(os.path.join(a.gen, 'hot', 'n_*.h'))):
        old = open(path, encoding='utf-8', newline='').read()
        if 'REX_GUEST_CAS' not in old:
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
        new = new[:i] + new[new.index(TAIL, i) + len(TAIL):]
    if on:
        new = new.rstrip('\n') + '\n' + MACROS
    if new != text and not a.check:
        open(pch, 'w', encoding='utf-8', newline='').write(new)
    print('interlocked: ' + ('taken out' if a.restore else 'off (RENUT_INTERLOCKED=0)' if not on else
                             '%d adds and %d exchanges as one pair of exclusives, %d other lwarx loops with their line asked for' % (st['add'], st['set'], st['other'])))
    return 0


if __name__ == '__main__':
    sys.exit(main())
