#!/usr/bin/env python3
"""renut-ultimate (2026-12-10, game-code idea 113; docs/game-code-ideas.md): which guest instructions of each copied
function a counted PC session executed, by the guest instruction (robust to the copies' block numbers, which move
whenever a closure changes).

A counted run (banjo_hot_count=true) writes app/out/pc/logs/hot_counts.txt, `<root> <block> <entries>` per copy, and
tools/localize_native.py writes each copy's map, app/generated/hot/n_<id>.blocks.json: the block of every line of the
generated files its members come from. A line of a generated function belongs to the guest instruction whose comment
(`\t// lwz r11,0(r3)`) is the last one above it; the function's instructions are numbered from 0 in that order.
Written: out/hot_insns.json, {"sub_X": [executed instruction numbers]} for every function a copy holds whose first
block was entered (a function never entered is left out: nothing is known of it). Run right after the counted session,
before the next codegen pass rewrites the maps; tools/localize_native.py reads it (RENUT_LOCALIZE_COLD_REGS).
  python tools/hot_insns.py [--hot app/generated/hot] [--gen app/generated] [--counts app/out/pc/logs/hot_counts.txt]
"""
import argparse
import glob
import json
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FUNC = re.compile(r'^DEFINE_REX_FUNC\((sub_[0-9A-F]{8})\) \{$')
COMMENT = re.compile(r'^\t// ')


def load_counts(path):
    counts = {}
    for line in open(path, encoding='utf-8'):
        if line.startswith('#') or not line.strip():
            continue
        f, b, n = line.split()
        counts.setdefault(f, {})[int(b)] = int(n)
    return counts


def line_insns(path):
    """{line number (1-based): (function, instruction number)} of a generated file's function bodies."""
    out = {}
    cur, k = None, -1
    for number, l in enumerate(open(path, encoding='utf-8'), 1):
        l = l.rstrip('\n')
        m = FUNC.match(l)
        if m:
            cur, k = m.group(1), -1
            continue
        if cur is None:
            continue
        if l == '}':
            cur = None
            continue
        if COMMENT.match(l):
            k += 1
        out[number] = (cur, max(k, 0))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--hot', default=os.path.join(ROOT, 'app', 'generated', 'hot'))
    ap.add_argument('--gen', default=os.path.join(ROOT, 'app', 'generated'))
    ap.add_argument('--counts', default=os.path.join(ROOT, 'app', 'out', 'pc', 'logs', 'hot_counts.txt'))
    ap.add_argument('--out', default=os.path.join(ROOT, 'out', 'hot_insns.json'))
    a = ap.parse_args()
    counts = load_counts(a.counts)
    files = {}  # (unused since the maps carry their instructions)
    executed, entered = {}, set()
    entries = {}  # game-code idea 117: how often each function the copies hold was entered, over all copies
    maps = sorted(glob.glob(os.path.join(a.hot, 'n_*.blocks.json')))
    for path in maps:
        d = json.load(open(path, encoding='utf-8'))
        hits = counts.get(d['root'])
        if not hits:
            continue
        entry = d['entry'] if isinstance(d['entry'], dict) else eval(d['entry'])
        for member, b in entry.items():
            if hits.get(int(b), 0) > 0:
                entered.add(member)
                entries[member] = entries.get(member, 0) + hits[int(b)]
        # Each block's guest instructions, as tools/localize_native.py recorded them ('insns'). The map's generated-file
        # line numbers ('original') are those of the tree localize_native.py read, which later steps of the pipeline
        # change: a map without 'insns' (an older localize_native.py) gives no executed instructions.
        for b, pairs in (d.get('insns') or {}).items():
            if hits.get(int(b), 0) <= 0:
                continue
            for f, k in pairs:
                executed.setdefault(f, set()).add(int(k))
    out = {f: sorted(v) for f, v in executed.items() if f in entered}
    json.dump(out, open(a.out, 'w'))
    json.dump(entries, open(os.path.join(os.path.dirname(a.out), 'hot_entries.json'), 'w'))  # (idea 117)
    print('hot_insns: %d copies, %d functions entered, %d executed instructions -> %s' % (
        len(maps), len(out), sum(len(v) for v in out.values()), a.out))


if __name__ == '__main__':
    main()
