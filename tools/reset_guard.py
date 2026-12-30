#!/usr/bin/env python3
"""Puts app/src/cpu/reset_guard.h in front of the loops that clear the same fields of every object of a list (RENUT_RESET_GUARD).

After tools/silent_stores.py --apply, on its loops ("game-code idea 272": one block, no calls, only stores that mostly change nothing). A loop is taken when
  - its stores all go through one pointer P read this round from a list, at fixed offsets, with values the loop does not change;
  - P is the word at A + I: A stays, I goes on by 4 a round;
  - the way back counts: a register going on by a constant against a value that stays, or the count register;
  - everything else the round needs from the round before goes on by a constant, too.
The guard does all rounds but the last; the registers that go on are moved on by as many rounds; the loop itself makes the last one and leaves every other
register as it always did. When the guard says no, nothing was moved and the loop runs whole. Only in the running form of a copy (struct Fast), only with
RENUT_RESET_GUARD defined (the Switch). RENUT_RESET_GUARD=0 in the environment: nothing. A second run changes nothing; --restore takes it out.
The guard counts on a card for every page a store touches: a tree for which tools/card_pages.py left stores open (card_holes.txt) gets none.
"""
import argparse
import glob
import os
import re
import sys

BEGIN, END = '#if defined(RENUT_RESET_GUARD)  // tools/reset_guard.py', '#endif  // reset guard'
HEAD = '\t{  // game-code idea 272: the list and its count stay'
KEEP = re.compile(r'^\tu(?:8|16|32) (rex_keep_\d+) = REX_LOAD_(?:D_)?U\d+\((.*)\);$')
SET = re.compile(r'^\t(\w+)\.([us]64) = (.*);$')
IGNORED = re.compile(r'^\t(?:s\.Hit\(\d+\);|REX_LOOP_BARRIER\w*\(\);|REX_PF_\w+\(.*\);|//.*)?$')
TEST = re.compile(r'REX_CHANGED_(D_)?U(\d+)\(')
CMP = re.compile(r'^\t(\w*cr\d)\.compare<(u?int32_t)>\((\w+)(?:\.[us]32)?, (-?\w+)(?:\.[us]32)?, \w+\);$')
BACK = re.compile(r'^\tif \((!?)(\w*cr\d)\.(lt|gt|eq)\) goto (loc_[0-9A-F]{8});$')
CTR = re.compile(r'^\tif \((\w*ctr)\.u32 != 0\) goto (loc_[0-9A-F]{8});$')
SIZE = {'8': 1, '16': 2, '32': 4, '64': 8}


def split_args(s):
    out, depth, cur = [], 0, ''
    for c in s:
        depth += (c == '(') - (c == ')')
        if c == ',' and not depth:
            out.append(cur.strip())
            cur = ''
        else:
            cur += c
    return out + [cur.strip()]


def inner(s, i):
    """The text between the bracket at s[i] and its partner."""
    d = 0
    for j in range(i, len(s)):
        d += (s[j] == '(') - (s[j] == ')')
        if not d:
            return s[i + 1:j]
    raise ValueError


class No(Exception):
    pass


def plan(L, i, j):
    """The guard's lines for the block L[i:j], or No(why)."""
    k, keeps = i + 1, []
    while (m := KEEP.match(L[k])):
        keeps.append((m.group(1), m.group(2)))
        k += 1
    m = re.match(r'^(loc_[0-9A-F]{8}):$', L[k])
    if not m:
        raise No('no label')
    label, names = m.group(1), {n for n, _ in keeps}
    # Values as (what, plus): what = ('in', reg) the register as the round began, ('keep', name), ('load', address), ('num', 0), ('?', n).
    now, count = {}, [0]

    def val(reg):
        return now.get(reg, (('in', reg), 0))

    def unknown():
        count[0] += 1
        return (('?', count[0]), 0)

    def expr(e):
        e = e.strip()
        if e in names:
            return (('keep', e), 0)
        if re.match(r'^-?\d+$', e):
            return (('num', 0), int(e))
        if (m := re.match(r'^(\w+)\.[us]64$', e)):
            return val(m.group(1))
        if (m := re.match(r'^(\w+)\.[us]64 ([+-]) (-?\d+)$', e)):
            w, p = val(m.group(1))
            return (w, p + int(m.group(2) + '1') * int(m.group(3)))
        if (m := re.match(r'^REX_LOAD_U32\((\w+)\.u32 \+ (\w+)\.u32\)$', e)):
            return (('load', (val(m.group(1)), val(m.group(2)))), 0)
        if (m := re.match(r'^REX_LOAD_D_U32\((\w+)\.u32, (-?\d+)\)$', e)):
            return (('load', (val(m.group(1)), (('num', 0), int(m.group(2))))), 0)
        return unknown()

    cells, compare, back = [], {}, None
    k += 1
    while k < j - 1:
        l = L[k]
        k += 1
        if IGNORED.match(l):
            continue
        if (m := SET.match(l)):
            now[m.group(1)] = expr(m.group(3))
            continue
        if (m := re.match(r'^\t--(\w*ctr)\.u64;$', l)):
            w, p = val(m.group(1))
            now[m.group(1)] = (w, p - 1)
            continue
        if l.startswith('\tif (__builtin_expect(('):
            test = inner(l, l.index('__builtin_expect(') + len('__builtin_expect'))
            test = inner(test, 0)
            left = TEST.sub('', test)
            for t in TEST.finditer(test):
                a = split_args(inner(test, t.end() - 1))
                v = re.match(r'^(\w+)\.u(?:8|16|32|64)$', a[-1])
                if not v:
                    raise No('a value that is no register: ' + a[-1])
                if t.group(1):
                    b, off = val(a[0].split('.')[0]), int(a[1])
                else:
                    x = re.match(r'^(\w+)\.u32$', a[0])
                    if not x:
                        raise No('an address of two registers')
                    b, off = val(x.group(1)), 0
                if b[0][0] != 'load':
                    raise No('a store not through a pointer of the list')
                cells.append((b[0], b[1] + off, SIZE[t.group(2)], v.group(1), a[-1]))
            depth = l.count('{') - l.count('}')
            while depth and k < j:
                depth += L[k].count('{') - L[k].count('}')
                k += 1
            continue
        if (m := CMP.match(l)):
            f = lambda x: expr(x) if re.match(r'^-?\d+$', x) or x in names else val(x)
            compare[m.group(1)] = (m.group(2), f(m.group(3)), f(m.group(4)))
            continue
        if (m := BACK.match(l)) and m.group(4) == label:
            back = (m.group(1) + m.group(3), *compare.get(m.group(2), (None, None, None)))
            continue
        if (m := CTR.match(l)) and m.group(2) == label:
            back = ('!eq', 'uint32_t', val(m.group(1)), (('num', 0), 0))
            continue
        raise No('a line it does not know: ' + l.strip())
    if not back or not cells or back[1] is None:
        raise No('no way back or no stores')
    # What goes on from round to round: by a constant, or made anew every round (the last round makes it).
    step = {r: p for r, (w, p) in now.items() if w == ('in', r) and p}
    anew = {r for r, (w, p) in now.items() if w != ('in', r)}

    def stays(v):
        w = v[0]
        return w[0] in ('num', 'keep') or (w[0] == 'in' and w[1] not in step and w[1] not in anew)

    def reads(v):  # registers whose value of the round before is asked for
        w = v[0]
        return {w[1]} if w[0] == 'in' else reads(w[1][0]) | reads(w[1][1]) if w[0] == 'load' else set()
    asked = set().union(*[reads(v) for v in now.values()], *[reads((c[0], 0)) for c in cells], reads(back[2]), reads(back[3]))
    if asked & anew:
        raise No('a round asks what the one before left in ' + ', '.join(sorted(asked & anew)))
    if any(w[0] == '?' for w, _ in now.values()):
        raise No('a statement it does not know')
    ptrs = {c[0] for c in cells}
    if len(ptrs) != 1:
        raise No('two pointers')
    a, b = next(iter(ptrs))[1]
    if not stays(a):
        a, b = b, a
    if not stays(a) or b[0][0] != 'in' or step.get(b[0][1]) != 4:
        raise No('the list does not go on by four bytes a round')
    for c in cells:
        if c[3] in step or c[3] in anew:
            raise No('a value the loop changes')
    if len(cells) > 4 or len(keeps) > 4:
        raise No('too many places')
    # The rounds: the k-th one asks x0 + (k - 1) * d + off against the bound.
    op, kind, x, y = back
    if not stays(y):
        x, y = y, x
        op = {'lt': 'gt', 'gt': 'lt'}.get(op, op)
    if not stays(y) or x[0][0] != 'in' or x[0][1] not in step:
        raise No('a way back that does not count')
    d, off, reg = step[x[0][1]], x[1], x[0][1]
    if not (op == 'lt' and d > 0 or op == 'gt' and d < 0 or op == '!eq' and abs(d) == 1):
        raise No('a way back it does not know')
    f = 's32' if kind == 'int32_t' else 'u32'
    cast = '(int64_t)' + ('(int32_t)' if kind == 'int32_t' else '(uint32_t)')

    def text(v):
        w, p = v
        s = {'num': '0', 'keep': w[1], 'in': '%s.u32' % w[1]}[w[0]] if w[0] != 'num' else '0'
        return '(%s + %d)' % (s, p) if p else s
    left = '%s(%s) - %s.%s - (%d)' % (cast, text(y), '(int64_t)' + reg, f, off)
    if op == '!eq':
        rounds = '(%s) * (%d) + 1' % (left, d)  # d is 1 or -1: the first round that finds them equal
    else:
        rounds = '((%s) * (%d) + %d) / %d + 1' % (left, 1 if d > 0 else -1, abs(d) - 1, abs(d))
    ea = []
    for _, e in keeps:
        x = split_args(e)
        ea.append(' + '.join('(u32)(%s)' % y for y in x))
    pc = '0x' + label[4:] + 'u'
    out = [BEGIN,
           '\tif constexpr (std::is_same_v<std::remove_cvref_t<decltype(s)>, ::banjo::hot::Fast>) {',
           '\t\tconst int64_t rex_n = %s;  // rounds' % rounds,
           '\t\tif (rex_n > ::rex::reset_guard::kLeast && rex_n <= ::rex::reset_guard::kMost && ::rex::reset_guard::On()) {',
           '\t\t\tconst u32 rex_ea[] = {%s};' % (', '.join(ea) or '0'),
           '\t\t\tconst u64 rex_v[] = {%s};' % ', '.join(c[4] for c in cells),
           '\t\t\tconst auto rex_mark = [base](u32 rex_card_ea) { REX_CARD(rex_card_ea); };',
           '\t\t\tif (::rex::reset_guard::Run<decltype(rex_mark), %s>(base, ::rex::reset_guard::site<%s>, %s, (u32)(%s) + (u32)(%s), (u32)(rex_n - 1), rex_v, rex_ea, %d, rex_mark)) {' %
           (', '.join('::rex::reset_guard::Cell<%d, %d>' % (c[1], c[2]) for c in cells), pc, pc, text(a), text(b), len(keeps))]
    out += ['\t\t\t\t%s.s64 = %s.s64 + (rex_n - 1) * (%d);' % (r, r, p) for r, p in sorted(step.items())]
    return out + ['\t\t\t}', '\t\t}', '\t}', END]


INCLUDE = BEGIN + '\n#include "cpu/reset_guard.h"\n' + END + '\n'


def restore(text):
    return re.sub(re.escape(BEGIN) + r'\n.*?\n' + re.escape(END) + r'\n', '', text, flags=re.S)


def apply(text, path, st):
    L, i = text.split('\n'), 0
    while i < len(L):
        if L[i] == HEAD:
            j = next(k for k in range(i, len(L)) if L[k] == '\t}' and re.search(r'\bgoto loc_', L[k - 1])) + 1
            try:
                new = plan(L, i, j)
                k = i + 1
                while KEEP.match(L[k]):
                    k += 1
                L[k:k] = new
                j += len(new)
                st.append((path, new))
            except No as e:
                print('reset_guard: %s line %d left alone: %s' % (os.path.basename(path), i + 1, e))
            i = j
        else:
            i += 1
    return '\n'.join(L)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--restore', action='store_true')
    ap.add_argument('--module', action='append', default=[], help="another module's folder of this game: a store without a card there counts as well")
    ap.add_argument('--out', default='', help='write the changed files here instead (tests)')
    a = ap.parse_args()
    on, st = os.environ.get('RENUT_RESET_GUARD', '1') != '0' and not a.restore, []
    for folder in [a.gen, *a.module]:
        # Port 2092: a module of the game that nobody gave the second marks (it has no card_reach.h) can store past a page's mark as well.
        why = 'card_holes.txt' if os.path.exists(os.path.join(folder, 'card_holes.txt')) else '' if folder == a.gen or os.path.exists(os.path.join(folder, 'card_reach.h')) else 'no card_reach.h'
        if on and why:
            on = False
            print('reset_guard: no loops taken: stores without a card, see %s (%s)' % (folder, why))
    for path in sorted(glob.glob(os.path.join(a.gen, 'hot', 'n_*.h'))):
        old = open(path, encoding='utf-8', newline='').read()
        new = restore(old) if BEGIN in old else old
        if on and HEAD in new:
            made = len(st)
            new = apply(new, path, st)
            if len(st) > made:
                at = new.index('#pragma once\n') + len('#pragma once\n')
                new = new[:at] + INCLUDE + new[at:]
        if new != old:
            to = os.path.join(a.out, os.path.basename(path)) if a.out else path
            open(to, 'w', encoding='utf-8', newline='').write(new)
    print('reset_guard: ' + ('taken out' if a.restore else '%d loops' % len(st)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
