#!/usr/bin/env python3
"""Port 1164 (after smwos-nx's tools/smwos_hook_interp.py, 2026-12-26): where the Renut hooks probably are that
tools/xdk_sigmatch.py did not find, by the order the Direct3D library is linked in.

The XDK links Direct3D in the same order in every game of nearby builds, so a function lies about as far from its
neighbours here as in the table's game. The hooks found once are the anchors (those out of the common order are left
out: a wrong match, or a function link-time code generation moved). For each hook not found the anchors below and above
it predict an address, and the generated functions that start near it are ranked by their distance and by how far their
instruction count is from the table's. Every line is a LEAD: read the function before you bind the hook. It needs
the table only, not the other game's image; with both games' images tools/d3d_align.py says more.

  python tools/xdk_sigmatch.py find app/generated out/renut_image.bin tools/xdk_2.0.5632_renut_sigs.json --xdk 2.0.NNNN > found.txt
  python tools/hook_interp.py tools/xdk_2.0.5632_renut_sigs.json found.txt [--gen app/generated] [--top 3] [--out FILE]

A line: name, the best address, its instructions / the table's, how far from the prediction, and the next ones. SAME SIZE
means the counts agree. Check above all D3DDevice_Clear and ClearF: left unhooked, no clear of the game's reaches the
renderer (Web of Shadows: a black radar, stale depth), and nothing says so.
Measured on Katamari (XDK 2.0.5632), whose hooks are known, with Poker Smash's table (2.0.6534): xdk_sigmatch.py's 185
hits had 11 wrong ones; of the 135 hooks it missed this places 87 right, and 84 of the 86 it marks SAME SIZE. With
Katamari's own table and all but one hook in twenty forgotten, 308 of 308.
"""
import argparse
import bisect
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from xdk_sigmatch import sizes  # noqa: E402

LINE = re.compile(r'^(\S+)\s+([0-9A-F]{8})(, [0-9A-F]{8})*\b(.*)$')


def read_found(text):
    """{name: address} of the hooks found once; those with several places or read by hand are not anchors."""
    out = {}
    for line in text.splitlines():
        m = LINE.match(line.strip())
        if m and not m.group(3) and 'read by hand' not in m.group(4):
            out[m.group(1)] = int(m.group(2), 16)
    return out


def in_order(pairs):
    """The longest run of (table address, address here) in which both rise."""
    pairs = sorted(pairs)
    tails, at, back = [], [], [-1] * len(pairs)
    for i, (_, b) in enumerate(pairs):
        k = bisect.bisect_left(tails, b)
        if k == len(tails):
            tails.append(b)
            at.append(i)
        else:
            tails[k], at[k] = b, i
        back[i] = at[k - 1] if k else -1
    out, i = [], at[-1] if at else -1
    while i >= 0:
        out.append(pairs[i])
        i = back[i]
    return out[::-1]


def leads(table, found, size, top=3, near=8):
    """[(name, table address, table's instructions, [(score, address, instructions, distance)])], by table address."""
    addr = {n: int(e['address'], 16) for n, e in table.items()}
    anchors = in_order([(addr[n], a) for n, a in found.items() if n in addr and a in size])
    if not anchors:
        sys.exit('no hook of the table was found: nothing to measure from')
    ref = [a for a, _ in anchors]
    starts = sorted(size)
    taken = {b for _, b in anchors}
    out = []
    for name in sorted((n for n in table if n not in found), key=lambda n: (addr[n], n)):
        a, n = addr[name], table[name]['instructions']
        i = bisect.bisect_left(ref, a)
        lo = anchors[i - 1] if i else None
        hi = anchors[i] if i < len(anchors) else None
        # (between two anchors nothing outside them is in order)
        first = bisect.bisect_right(starts, lo[1]) if lo else 0
        last = bisect.bisect_left(starts, hi[1]) if hi else len(starts)
        best = {}
        for k in (lo, hi):
            if not k:
                continue
            want = k[1] + (a - k[0])
            j = bisect.bisect_left(starts, want)
            for s in starts[max(first, j - near):min(last, j + near)]:
                if s in taken:
                    continue
                d = abs(s - want)
                score = d + 16 * abs(size[s] - n)
                if s not in best or score < best[s][0]:
                    best[s] = (score, s, size[s], d)
        out.append((name, a, n, sorted(best.values())[:top]))
    return out, anchors


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('table')
    ap.add_argument('found')
    ap.add_argument('--gen', default='app/generated')
    ap.add_argument('--top', type=int, default=3)
    ap.add_argument('--out')
    a = ap.parse_args()
    table = json.load(open(a.table, encoding='utf-8'))
    found = read_found(open(a.found, encoding='utf-8-sig', errors='replace').read())
    size = sizes(a.gen)
    if not size:
        sys.exit('no generated function in ' + a.gen)
    rows, anchors = leads(table, found, size, a.top)
    text = ['%d of %d hooks found once, %d of them in the common order; leads for the other %d:'
            % (len(found), len(table), len(anchors), len(rows))]
    for name, _, n, c in rows:
        if not c:
            text.append('%-52s none between its neighbours' % name)
            continue
        text.append('%-52s %08X %d/%d instructions, %d bytes off%s%s' % (
            name, c[0][1], c[0][2], n, c[0][3], ' SAME SIZE' if c[0][2] == n else '',
            ''.join('  | %08X %d' % (x[1], x[2]) for x in c[1:])))
    text = '\n'.join(text) + '\n'
    if a.out:
        open(a.out, 'w', encoding='utf-8').write(text)
    print(text, end='')


if __name__ == '__main__':
    main()
