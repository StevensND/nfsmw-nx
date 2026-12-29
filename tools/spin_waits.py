#!/usr/bin/env python3
"""Port 1188 (mf2_nx, MasaGratoR, 2026-12-05, its tools/spin_waits.py; taken 2026-12-26): listed polling loops of the game sleep on
the word they read.

A loop that reads one word, compares it and goes back ("wait until the barrier's count is set") keeps a core busy: on the 360
six hardware threads, here three cores. The codegen's spin_hint_yield only reaches loops with a spin hint in them (db16cyc, or
r1,r1,r1). The peer's four effect workers took 55 % of a core each in a menu this way.

    loc_824E056C:  lwz r11,11000(r31);  cmpwi cr6,r11,0;  bne cr6,824E056C
    if (!cr6.eq) goto loc_824E056C;   ->   if (!cr6.eq) { RexWaitWhileSame(REX_RAW_ADDR(...), r11.u32, 4); goto loc_824E056C; }

On the way back the thread sleeps in the kernel until the word is another than the one just read, at most
guest_spin_wait_us (rex/ppc/spin_wait.h): the loop itself decides, as before, with any condition (the peer's waited while the
word was zero, in front of the first read). A 32-bit store to the same address expression in the loop's own function wakes the
sleepers (RexWakeWaiters); a store elsewhere is seen at the time limit at the latest.

Off for every loop: which loops are waits for another thread and which are read once is the game's matter, and a sleep has
its own cost where the wait is short. List a loop's first address in app/spin_waits.txt (one a line, '#' comments) after its
thread showed as busy in a profile. --census prints the loops of the shape in the generated code. A listed loop of another
shape is left alone and named. Idempotent; an empty list changes nothing. RENUT_SPIN_WAITS=0: nothing.

  python tools/spin_waits.py --gen app/generated [--list app/spin_waits.txt] [--restore] [--census]
"""
import argparse
import glob
import os
import re
import sys

R = r'(?:ctx\.|l_|ll_|m_)?r\d+'
LABEL = re.compile(r'^loc_([0-9A-F]{8}):\s*$')
FUNC = re.compile(r'^\S.*\{\s*$')
SKIP = re.compile(r'^(?:s\.Hit\(\d+\);|REX_LOOP_BARRIER(?:_W)?\(\);|//.*|)$')
LOAD = re.compile(r'^(%s)\.u64 = REX_LOAD(_D)?_U(32|16|8)\((.+)\);$' % R)
CMP = re.compile(r'^((?:ctx\.)?cr\d)\.compare<u?int32_t>\((%s)\.[us]32, (-?\d+|%s\.[us]32), (?:ctx\.)?xer\);$' % (R, R))
BACK = re.compile(r'^(\s*)if \((!?)((?:ctx\.)?cr\d)\.(lt|gt|eq)\) goto loc_([0-9A-F]{8});\s*$')
DONE = re.compile(r'\{ RexWaitWhileSame\(REX_RAW_ADDR\(.*\), %s\.u32, [124]\); (goto loc_[0-9A-F]{8};) \}' % R)
STORE = re.compile(r'^(\s*)REX_STORE(_D)?_U32(?:_C)?\((.+), (%s)\.u32\);\s*$' % R)
WAKE = re.compile(r'^\s*RexWakeWaiters\(.*\);\s*$')
APPLIED = 'spin_waits.applied'
MARKER = '// Port 1188: listed polling loops sleep on their word (tools/spin_waits.py)\n'
TAIL = '// (end of tools/spin_waits.py)\n'


def address(d, args):
    """The host address expression of a load's or a store's address arguments."""
    if d:
        reg, off = args.rsplit(', ', 1)
        return '(u32)(%s) + (%s)' % (reg, off)
    return args


def loop_at(lines, i):
    """(the way back's line, address, register, bytes) of a pure polling loop whose label is lines[i], or None."""
    body = []
    for k in range(i + 1, min(i + 16, len(lines))):
        t = re.sub(r'\s*//.*$', '', DONE.sub(r'\1', lines[k])).strip()
        if not SKIP.match(t):
            body.append((k, t))
        if len(body) == 3:
            break
    if len(body) < 3:
        return None
    ld, cm, br = LOAD.match(body[0][1]), CMP.match(body[1][1]), BACK.match(body[2][1])
    if not (ld and cm and br) or cm.group(2) != ld.group(1) or br.group(3) != cm.group(1):
        return None
    if br.group(5) != LABEL.match(lines[i]).group(1):
        return None
    # the word read must not move its own address (a walk along a list), nor be compared with itself
    mine = re.compile(r'(?<![\w.])%s\b' % re.escape(ld.group(1)))
    if mine.search(ld.group(4)) or mine.search(cm.group(3)):
        return None
    return body[2][0], address(ld.group(2), ld.group(4)), ld.group(1), int(ld.group(3)) // 8


def restore(text):
    if 'RexWa' not in text:
        return text
    return '\n'.join(DONE.sub(r'\1', l) for l in text.split('\n') if not WAKE.match(l))


def apply(text, heads, found, refused):
    lines = text.split('\n')
    edits, waits, func, wakes = {}, {}, -1, 0
    funcs = []
    for i, l in enumerate(lines):
        if l and not l[0].isspace() and FUNC.match(l):
            func = i
        funcs.append(func)
        m = LABEL.match(l)
        if not m or m.group(1) not in heads or 'o_sub_' in lines[func]:  # (the guard's reference bodies stay)
            continue
        hit = loop_at(lines, i)
        if not hit:
            refused.add(m.group(1))
            continue
        at, ea, reg, size = hit
        b = BACK.match(re.sub(r'\s*//.*$', '', lines[at]))
        edits[at] = '%sif (%s%s.%s) { RexWaitWhileSame(REX_RAW_ADDR(%s), %s.u32, %d); goto loc_%s; }' % (
            b.group(1), b.group(2), b.group(3), b.group(4), ea, reg, size, b.group(5))
        found.add(m.group(1))
        if size == 4:
            waits.setdefault(func, set()).add(ea)
    if not edits:
        return text, 0
    out = []
    for i, l in enumerate(lines):
        out.append(edits.get(i, l))
        s = STORE.match(l)
        if s and address(s.group(2), s.group(3)) in waits.get(funcs[i], ()):
            out.append('%sRexWakeWaiters(REX_RAW_ADDR(%s));' % (s.group(1), address(s.group(2), s.group(3))))
            wakes += 1
    return '\n'.join(out), wakes


def files(gen):
    return sorted(glob.glob(os.path.join(gen, '*_recomp.*.cpp'))) + sorted(glob.glob(os.path.join(gen, 'hot', 'n_*.h')))


def read(p):
    with open(p, encoding='utf-8', newline='') as f:
        return f.read()


def write(p, text):
    with open(p, 'w', encoding='utf-8', newline='') as f:
        f.write(text)


def heads_of(path):
    heads = set()
    if os.path.isfile(path):
        for line in open(path, encoding='utf-8'):
            line = line.split('#')[0].strip().upper()
            if line.startswith('0X'):
                line = line[2:]
            if re.fullmatch(r'[0-9A-F]{8}', line):
                heads.add(line)
            elif line:
                print('spin_waits: not an address, left out: %s' % line)
    return heads


def pch(gen, on):
    for p in glob.glob(os.path.join(gen, '*_pch.h')):
        text = new = read(p)
        if MARKER in new:
            i = new.index(MARKER)
            new = new[:i] + new[new.index(TAIL, i) + len(TAIL):]
        if on:
            new = new.rstrip('\n') + '\n' + MARKER + '#include <rex/ppc/spin_wait.h>\n' + TAIL
        if new != text:
            write(p, new)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--list')
    ap.add_argument('--restore', action='store_true')
    ap.add_argument('--census', action='store_true', help='print the loops of the shape; nothing is written')
    a = ap.parse_args()
    if a.census:
        n = 0
        for p in files(a.gen):
            if os.path.basename(os.path.dirname(p)) == 'hot':
                continue
            lines = read(p).split('\n')
            func = '?'
            for i, l in enumerate(lines):
                if l and not l[0].isspace() and FUNC.match(l):
                    m = re.search(r'sub_[0-9A-F]{8}|\w+(?=\)?\s*\{)', l)
                    func = m.group(0) if m else l[:40]
                if LABEL.match(l):
                    hit = loop_at(lines, i)
                    if hit:
                        n += 1
                        print('%s  # in %s: %s' % (LABEL.match(l).group(1), func, lines[hit[0]].strip()) + ', reads %s (%d bytes)' % hit[1::2])
        print('spin_waits: %d polling loops of one word' % n)
        return 0
    lst = a.list or os.path.join(os.path.dirname(os.path.abspath(a.gen)), 'spin_waits.txt')
    heads = set() if a.restore or os.environ.get('RENUT_SPIN_WAITS', '1') == '0' else heads_of(lst)
    note = os.path.join(a.gen, APPLIED)
    if not heads:
        if os.path.isfile(note):  # what an earlier run did, taken back (nothing to look for otherwise)
            for p in files(a.gen):
                old = read(p)
                new = restore(old)
                if new != old:
                    write(p, new)
            pch(a.gen, False)
            os.remove(note)
        print('spin_waits: ' + ('taken out' if a.restore else 'no loop listed'))
        return 0
    found, refused, wakes = set(), set(), 0
    write(note, ' '.join(sorted(heads)) + '\n')  # first: a run cut short is taken back too
    for p in files(a.gen):
        old = read(p)
        new = restore(old)
        if any('loc_%s:' % h in new for h in heads):
            new, n = apply(new, heads, found, refused)
            wakes += n
        if new != old:
            write(p, new)
    pch(a.gen, True)
    refused -= found
    print('spin_waits: %d of %d listed loops sleep on their word, %d stores wake them%s%s' % (
        len(found), len(heads), wakes,
        '; another shape, left alone: ' + ' '.join(sorted(refused)) if refused else '',
        '; not in the code: ' + ' '.join(sorted(heads - found - refused)) if heads - found - refused else ''))
    return 0


if __name__ == '__main__':
    sys.exit(main())
