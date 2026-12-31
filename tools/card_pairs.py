#!/usr/bin/env python3
"""card_pairs.py --gen app/generated [--restore]: batch 10's idea 5477 (2026-12-27): two store cards of one pointer by one look.

Two cards that are looked at together (batch 9's REX_CARDS2), and the card of a long store group's end (tools/card_spill.py), often belong to the same pointer:
    REX_CARDS2(r31.u64, r31.u64 + (uint64_t)(int64_t)(268));
    REX_CARD((u32)(r3.u32)); REX_CARD((u32)(r3.u32) + (u32)(1527)); /* the group's end */
Where the second lies less than 4,096 bytes behind the first, its page is the same one or the next, and the two card bytes are the same one or neighbours:
    REX_CARD_PAIR(r31.u64, 268);
    REX_CARD_PAIR((u32)(r3.u32), 1527); /* the group's end */
reads both as one halfword (cpu/banjo_hot_card_runs.h): lsr, ldrh, cbnz for add, lsr, lsr, ldrb, ldrb, orr, cbnz. Only where one of the two is set are the two looks
made one after the other, as they stood. The hot copies only (hot/*.h). REX_CARDS3 and REX_CARDS4 stay. Runs behind tools/card_spill.py and tools/reset_guard.py, which
read the two cards; --restore, the first of the card steps to be taken back, gives them their text: a pair is written only where its text can be made again letter by
letter. A second run finds nothing. RENUT_CARD_PAIRS=0 in post_codegen.py's environment: not run."""
import argparse, glob, os, re

END = " /* the group's end */"
_U64 = r"(?:ctx\.)?\w+\.u64"; _U32 = r"\(u32\)\((?:ctx\.)?\w+(?:\.u32)?\)"
_A = r"(?:(?:%s)(?: \+ \(uint64_t\)\(int64_t\)\(-?\d+\))?|(?:%s)(?: \+ \(u32\)\(-?\d+\))?)" % (_U64, _U32)
TWO = re.compile(r"REX_CARDS2\((%s), (%s)\);(?! /\* the group's end \*/)|REX_CARD\((%s)\); REX_CARD\((%s)\); /\* the group's end \*/" % (_A, _A, _A, _A))
ONE = re.compile(r"REX_CARD_PAIR\((%s), (\d+)\);( /\* the group's end \*/)?" % _A)
_SPLIT = re.compile(r"(.+?)(?: \+ (\(uint64_t\)\(int64_t\)|\(u32\))\((-?\d+)\))?")


def split(a):
    """an address as (the pointer's text, its displacement)"""
    m = _SPLIT.fullmatch(a); return m[1], int(m[3] or 0)


def behind(a, d):
    """the address d bytes behind the address a, in the generators' words"""
    r, k = split(a); k += d
    return r if k == 0 else '%s + %s(%d)' % (r, '(uint64_t)(int64_t)' if r.endswith('.u64') else '(u32)', k)


def two(m):
    """a pair's text -> the two cards'"""
    b = behind(m[1], int(m[2]))
    return "REX_CARD(%s); REX_CARD(%s);%s" % (m[1], b, END) if m[3] else "REX_CARDS2(%s, %s);" % (m[1], b)


def pair(t):
    """(the text with its pairs, how many)"""
    n = 0
    def f(m):
        nonlocal n
        a, b, end = (m[1], m[2], '') if m[1] else (m[3], m[4], END)
        (r, x), (q, y) = split(a), split(b)
        if r != q or not 0 < y - x < 4096: return m[0]
        u = "REX_CARD_PAIR(%s, %d);%s" % (a, y - x, end)
        if two(ONE.fullmatch(u)) != m[0]: return m[0]
        n += 1; return u
    return TWO.sub(f, t), n


def back(t):
    return ONE.subn(two, t)


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter); a.add_argument('--gen', required=True); a.add_argument('--restore', action='store_true')
    a = a.parse_args(); n = k = 0
    for p in sorted(glob.glob(os.path.join(a.gen, 'hot', '*.h'))):
        with open(p, encoding='utf-8', newline='') as f: t = f.read()
        if 'REX_CARD' not in t: continue
        u, c = (back if a.restore else pair)(t)
        if c:
            n += c; k += 1
            with open(p, 'w', encoding='utf-8', newline='') as f: f.write(u)
    print('card_pairs: %d pairs of cards in %d files%s' % (n, k, ' put back' if a.restore else ''))


if __name__ == '__main__': main()
