"""renut-ultimate (2026-12-28, codegen batch 10, idea 5808): the calls by name that run most, for the rule that builds a busy callee into its caller;
with --once also the calls that run about once a frame, for the rule that asks for their code early (idea 5812).

The counts are the hot copies' own block counts (tools/hot_arm_compare.py's file: `<function> <block> <entries>`, a build with the counters, PC or console). A pair of files is one scene: the later one
less the earlier one. A call stands in a block and runs as often as the block (a block that stands several times in the text shares its count); a block that ends early makes it an upper bound, and the
callee's own entries are another, so the smaller of the two is taken. Listed are the pairs with at least --least of 10,000 calls by name in one of the scenes, both functions with a hot copy.

    python tools/busy_calls.py --gen app/generated --counts BEFORE AFTER [--counts BEFORE AFTER ..] --out app/busy_calls.txt [--least 25] [--once app/once_calls.txt]
A new port: once, when the hot copies stand; again when they are chosen anew. Without the lists the rules do nothing.
Text and counts are those in front of batch 9 (generate, and build the counting build, with RENUT_CODEGEN_BATCH9=0): behind it the calls that were built in are gone, and the bodies built in have no block
numbers. A text that has been through batch 9 is refused."""
import argparse
import collections
import glob
import os
import re
import sys

HIT = re.compile(r's\.Hit\((\d+)\)')
CALL = re.compile(r'(?<!\w)(?:__imp__)?sub_([0-9A-F]{8})\(ctx, base\)')


def counts(path):
    out = {}
    with open(path, encoding='utf-8') as f:
        for line in f:
            m = re.match(r'sub_([0-9A-F]{8}) (\d+) (\d+)', line)
            if m:
                out[m[1], int(m[2])] = int(m[3])
    return out


def batch9(gen):
    """has the text been through tools/codegen_batch9.py"""
    p = gen + '/renut_pch.h'
    if not os.path.isfile(p):
        return False
    with open(p, encoding='utf-8', errors='replace') as f:
        return 'tools/codegen_batch9.py has run' in f.read()


def scene(before, after):
    a, b = counts(before), counts(after)
    return {k: v - a.get(k, 0) for k, v in b.items() if v > a.get(k, 0)}


def calls(gen, scenes):
    """{(caller, callee): [calls, one number a scene]}"""
    paths = {os.path.basename(p)[2:10]: p for p in glob.glob(gen + '/hot/n_*.h')}
    out = collections.defaultdict(lambda: [0] * len(scenes))
    ran = {c for s in scenes for c, b in s if b == 0}
    for c in sorted(ran & set(paths)):
        with open(paths[c], encoding='utf-8') as f:
            text = f.read()
        at = [(int(m[1]), m.start()) for m in HIT.finditer(text)] + [(-1, len(text))]
        times = collections.Counter(b for b, _ in at)
        for (b, i), (_, j) in zip(at, at[1:]):
            v = [s.get((c, b), 0) / times[b] for s in scenes]
            if any(v):
                for x in CALL.findall(text, i, j):
                    if x in paths and x != c:
                        for k, s in enumerate(scenes):
                            out[c, x][k] += min(v[k], s.get((x, 0), 0))
    return {k: v for k, v in out.items() if any(v)}


def frames(s):
    """how many frames a scene has: many functions run exactly once a frame, so it is the number of entries that most functions share"""
    n = collections.Counter(v for (c, b), v in s.items() if b == 0 and v > 100).most_common(1)
    return n[0][0] if n else 1


def once(gen, scenes, most=2.0, least=0.3):
    """[(caller, callee, [runs a frame, one number a scene])]: calls by name that run about once a frame, from a function that runs at most `most` times a frame. A callee without a hot copy has no count of its own: its call's
    block counts for it."""
    paths = {os.path.basename(p)[2:10]: p for p in glob.glob(gen + '/hot/n_*.h')}
    out = collections.defaultdict(lambda: [0] * len(scenes))
    for k, s in enumerate(scenes):
        n = frames(s)
        for c in sorted(c for (c, b), v in s.items() if b == 0 and v <= most * n and c in paths):
            with open(paths[c], encoding='utf-8') as f:
                text = f.read()
            at = [(int(m[1]), m.start()) for m in HIT.finditer(text)] + [(-1, len(text))]
            times = collections.Counter(b for b, _ in at)
            for (b, i), (_, j) in zip(at, at[1:]):
                v = s.get((c, b), 0) / times[b] / n
                if least <= v <= most:
                    for x in CALL.findall(text, i, j):
                        if x != c and (x not in paths or 0 < s.get((x, 0), 0) <= most * n):
                            out[c, x][k] = max(out[c, x][k], v)
    return sorted((c, x, v) for (c, x), v in out.items())


def busy(pairs, scenes, least):
    total = [sum(v[k] for v in pairs.values()) or 1 for k in range(scenes)]
    rows = [(c, x, [round(1e4 * n / t) for n, t in zip(v, total)]) for (c, x), v in pairs.items()]
    return sorted((r for r in rows if max(r[2]) >= least), key=lambda r: (-max(r[2]), r[0], r[1]))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', default='app/generated')
    ap.add_argument('--counts', nargs=2, action='append', required=True, metavar=('BEFORE', 'AFTER'))
    ap.add_argument('--out', required=True)
    ap.add_argument('--least', type=float, default=25, help='of 10,000 calls by name of a scene')
    ap.add_argument('--once', metavar='FILE', help='also the calls that run about once a frame (app/once_calls.txt)')
    a = ap.parse_args()
    if batch9(a.gen):
        print('busy_calls: %s has been through tools/codegen_batch9.py; generate with RENUT_CODEGEN_BATCH9=0. Nothing written' % a.gen)
        return 1
    scenes = [scene(*x) for x in a.counts]
    rows = busy(calls(a.gen, scenes), len(a.counts), a.least)
    with open(a.out, 'w', encoding='utf-8', newline='\n') as f:
        f.write('# The calls by name that run most (tools/busy_calls.py): at least %g of 10,000 calls by name of one scene.\n# <caller> <callee> <of 10,000 calls, a column a scene>\n' % a.least)
        for c, x, v in rows:
            f.write('%s %s %s\n' % (c, x, ' '.join(map(str, v))))
    print('busy_calls: %d pairs -> %s' % (len(rows), a.out))
    if a.once:
        rows = once(a.gen, scenes)
        with open(a.once, 'w', encoding='utf-8', newline='\n') as f:
            f.write('# The calls by name that run about once a frame, from functions that do (tools/busy_calls.py --once).\n# <caller> <callee> <runs a frame, a column a scene>\n')
            for c, x, v in rows:
                f.write('%s %s %s\n' % (c, x, ' '.join('%.1f' % n for n in v)))
        print('once a frame: %d pairs (%s frames) -> %s' % (len(rows), ', '.join(str(frames(s)) for s in scenes), a.once))
    return 0


if __name__ == '__main__':
    sys.exit(main())
