#!/usr/bin/env python3
"""renut-ultimate port 1515 (memory round 3, 2026-12-27): the `trail` loads that tell the trail's helper nothing (docs/memory-predictor.md, "The trail").

Every visit of a `trail` load costs the game's thread a word in its ring and the helper a look at it, and the helper asks for a line only where it has
not asked for it within the last 7,000 to 8,000 words. Where another `trail` load names the same lines just before or after, or had them a moment
ago, the word tells nothing. tools/trail_tune.py cannot see that: in its model such a load is worth about nothing, so it stays or goes by chance.

From recordings of the game (docs/memory-predictor.md, "Making a game's rules"): each load's words, those that would be asked for, and of these the ones no other
`trail` load of the list names within the next --within words (the helper asks some 1,500 words ahead, so that is soon enough). The load with
the smallest share of such words goes, while it is below --share per cent; then everything is counted anew without it.

  python tools/trail_posts.py TRACE.bin [TRACE.bin ...] --rules app/src/cpu/hot/prefetch_ahead.txt --sites logs/miss_trace_sites.txt --gen GEN --raw RAW
      [--share 10] [--threads 2] [--out FILE]     (GEN and RAW as for tools/miss_left.py; or --table FILE with lines "SITE ADDRESS")
--out: the rules without those loads. Some minutes. Hold the answer against a recording it did not see (tools/miss_replay.cpp), and look on the console at
the `[trail]` lines: the visits a second fall, the lines asked for should not.
"""
import argparse
import array
import collections
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import steady_walks  # noqa: E402  (accesses, addresses)

SITE, HINT = 0xFFFFF, 2 << 20
AGE = 1024, 8  # words a tick, ticks: rex/trail.h, Follower::Recent


def words(paths, load_of, threads):
    """[(loads, lines)]: what each of the busiest threads writes in each recording, in its order."""
    out = []
    for p in paths:
        by = {}
        for a in steady_walks.accesses(p):
            for ea, w in zip(a[0::3], a[2::3]):
                k = load_of.get(w & SITE)
                if k is None or w & HINT:
                    continue
                q = by.get(w >> 24)
                if q is None:
                    q = by[w >> 24] = (array.array('H'), array.array('I'))
                q[0].append(k)
                q[1].append(ea >> 6)
        out += sorted(by.values(), key=lambda q: -len(q[0]))[:threads]
    return out


def count(streams, within):
    """{load: [words, asked for, asked for and named by no other load soon]}"""
    n = collections.defaultdict(lambda: [0, 0, 0])
    tick, ticks = AGE
    for loads, lines in streams:
        when, asked = {}, bytearray(len(loads))
        for i, l in enumerate(lines):
            now = i // tick + ticks
            if now - when.get(l, 0) >= ticks:
                when[l] = now
                asked[i] = 1
        one, two = {}, {}  # by the line: its next word (place, load), and the next by another load than that one's
        for i in range(len(loads) - 1, -1, -1):
            s, l = loads[i], lines[i]
            q = n[s]
            q[0] += 1
            next_one = one.get(l)
            if asked[i]:
                q[1] += 1
                other = next_one if next_one is None or next_one[1] != s else two.get(l)
                if other is None or other[0] - i > within:
                    q[2] += 1
            if next_one is not None and next_one[1] != s:
                two[l] = next_one
            one[l] = (i, s)
    return n


def without(streams, load):
    out = []
    for loads, lines in streams:
        if load in loads:
            keep = [i for i, s in enumerate(loads) if s != load]
            loads, lines = array.array('H', (loads[i] for i in keep)), array.array('I', (lines[i] for i in keep))
        out.append((loads, lines))
    return out


def needless(streams, share, within, say=lambda load, n: None):
    """The loads that go, in their order, and the counts before and after."""
    first = n = count(streams, within)
    out = []
    while n:
        load = min(n, key=lambda s: (n[s][2] / n[s][0], -n[s][0], s))
        if n[load][2] * 100 >= share * n[load][0]:
            break
        say(load, n[load])
        out.append(load)
        streams = without(streams, load)
        n = count(streams, within)
    return out, first, n


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('traces', nargs='+')
    ap.add_argument('--rules', required=True)
    for x in ('--sites', '--gen', '--raw', '--table', '--out'):
        ap.add_argument(x, default='')
    ap.add_argument('--share', type=float, default=10, help='per cent of its words a load has to tell alone to stay')
    ap.add_argument('--within', type=int, default=500, help='words')
    ap.add_argument('--threads', type=int, default=2, help='how many threads have a trail (memory_trail_threads)')
    a = ap.parse_args()
    if not a.table and not (a.sites and a.gen and a.raw):
        ap.error('--sites, --gen and --raw, or --table')
    text = open(a.rules, encoding='utf-8', newline='').read().splitlines(keepends=True)
    rule = {}  # the address of a `trail` rule, and its lines in the file
    for i, l in enumerate(text):
        q = l.split('#')[0].split()
        if len(q) == 2 and q[1] == 'trail':
            rule.setdefault(int(q[0], 16), []).append(i)
    at = sorted(rule)
    number = {pc: k for k, pc in enumerate(at)}
    load_of = {s: number[pc] for s, pc in steady_walks.addresses(a).items() if pc in number}
    streams = words(a.traces, load_of, a.threads)
    gone, first, last = needless(streams, a.share, a.within, lambda load, n: print(
        '%08X    # %d words, %d of them asked for, %d by no other load' % (at[load], *n), flush=True))
    total = lambda n, i: sum(q[i] for q in n.values())  # noqa: E731
    print('# %d of %d loads tell nothing: %d words -> %d (%.1f %%), %d lines asked for -> %d (%.1f %%)' % (
        len(gone), len(first), total(first, 0), total(last, 0), 100 * total(last, 0) / max(1, total(first, 0)) - 100,
        total(first, 1), total(last, 1), 100 * total(last, 1) / max(1, total(first, 1)) - 100))
    if a.out:
        drop = {i for load in gone for i in rule[at[load]]}
        with open(a.out, 'w', encoding='utf-8', newline='') as f:
            f.writelines(l for i, l in enumerate(text) if i not in drop)
    return 0


if __name__ == '__main__':
    sys.exit(main())
