#!/usr/bin/env python3
"""renut-ultimate port 1511 (memory round 3, 2026-12-27): the walks over big objects that lie a fixed step apart, found in a game's miss
recordings, as `run` rules of mode 0 for the run-ahead helper (rex/runahead.h; docs/memory-predictor.md, "The run-ahead helper").

A game that keeps its objects in one block walks them by a pointer or a list, but the addresses step by the object's size: a load whose
address moves by the same --least bytes or more at --steady per cent of its visits. The helper can then ask for objects far ahead without
reading a pointer. Smaller steps are the processor's own prefetcher's, and the rules' `array` and `ahead`.

For every such load: how often it is visited, its step, and the lines around the walk's place that the thread touches cold (not in its last
--warm accesses) while the walk is there, as offsets from the load's address. Loads that walk the same objects together are one walk: the
rule stands at the one with the most visits. An offset is worth a place in the rule where at least --share per cent of the objects have it.

  python tools/steady_walks.py TRACE.bin [TRACE.bin ...] --sites logs/miss_trace_sites.txt --gen GEN --raw RAW [--thread N] > walks.txt
  (GEN and RAW as for tools/miss_left.py; or --table FILE with lines "SITE ADDRESS")
Its lines are candidates: append them to app/src/cpu/hot/prefetch_ahead.txt one by one, keep what tools/miss_replay.cpp and then the
console's in-run A/B 614 say is a gain, and watch the helper's share of its core ("[runahead] the helper's busiest second").
"""
import argparse
import array
import collections
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
SITE, STORE_OR_HINT, HINT = 0xFFFFF, 3 << 20, 2 << 20
PIECE = 1 << 20  # accesses read at once


def accesses(path):
    """The recording in pieces of flat [ea, value, what, ea, ...] words."""
    with open(path, 'rb') as f:
        while True:
            a = array.array('I')
            b = f.read(12 * PIECE)
            a.frombytes(b[:len(b) // 12 * 12])
            if not a:
                return
            yield a


def signed(x):
    return ((x + 0x80000000) & 0xFFFFFFFF) - 0x80000000


def steps(paths, thread):
    """{site: [visits, the step most of them make, how many make it]} of the thread's loads (0: the thread with the most accesses), and the thread."""
    if not thread:
        n = collections.Counter()
        for a in accesses(paths[0]):
            n.update(w >> 24 for w in a[2::3 * 16])  # (every 16th tells)
        thread = n.most_common(1)[0][0]
    most, seen = {}, {}
    for turn in (0, 1):  # the only step that can be the majority, then its count
        for p in paths:
            last = {}
            for a in accesses(p):
                for ea, w in zip(a[0::3], a[2::3]):
                    if w >> 24 != thread or w & STORE_OR_HINT:
                        continue
                    s = w & SITE
                    if s in last:
                        d = ea - last[s]
                        if turn:
                            q = seen.get(s)
                            if q is None:
                                q = seen[s] = [0, most[s][0], 0]
                            q[0] += 1
                            q[2] += d == q[1]
                        else:
                            m = most.get(s)
                            if m is None:
                                most[s] = [d, 1]
                            elif m[0] == d:
                                m[1] += 1
                            elif m[1]:
                                m[1] -= 1
                            else:
                                m[0], m[1] = d, 1
                    last[s] = ea
    return seen, thread


def walks(paths, thread, seen, least, steady, visits, warm):
    """The steady loads, those of one walk together: [(site, step, visits, steady %, {offset: cold touches}, other sites)]."""
    picks = {s: q[1] for s, q in seen.items() if q[0] >= visits and abs(q[1]) >= least and q[2] * 100 >= steady * q[0]}
    if not picks:
        return []
    # one walk: the same step, and an address that keeps its distance from the other's at nearly every visit
    order = sorted(picks, key=lambda s: -seen[s][0])
    lead, kept = {}, []
    place, near, hits, tries = {}, {}, collections.Counter(), collections.Counter()
    for a in accesses(paths[0]):
        for ea, w in zip(a[0::3], a[2::3]):
            s = w & SITE
            if w >> 24 != thread or w & STORE_OR_HINT or s not in picks:
                continue
            place[s] = ea
            for o in order:
                if seen[o][0] < seen[s][0] or o == s:
                    if o == s:
                        break
                    continue
                if picks[o] == picks[s] and o in place:
                    d = ea - place[o]
                    tries[s, o] += 1
                    hits[s, o] += near.get((s, o)) == d and abs(d) < 2 * abs(picks[s])
                    near[s, o] = d
    for s in order:
        o = next((o for o in kept if tries[s, o] >= visits // 2 and hits[s, o] * 100 >= steady * tries[s, o]), None)
        if o is None:
            kept.append(s)
        else:
            lead.setdefault(o, []).append(s)
    # the cold lines around each walk's place, by their offset in the walk's own lattice
    offs = {s: collections.Counter() for s in kept}
    for p in paths:
        cur, touched, n = {}, {}, 0
        for a in accesses(p):
            for ea, w in zip(a[0::3], a[2::3]):
                if w >> 24 != thread or w & HINT:
                    continue
                n += 1
                line = ea >> 6
                cold = n - touched.get(line, -warm) >= warm
                touched[line] = n
                s = w & SITE
                if s in offs and not w & STORE_OR_HINT:
                    cur[s] = ea
                if cold:
                    for q, at in cur.items():
                        step = abs(picks[q])
                        d = ea - at
                        if -2 * step < d < 2 * step:
                            offs[q][(d + step // 2) % step - step // 2] += 1
            if len(touched) > 1 << 20:
                touched = {l: t for l, t in touched.items() if n - t < warm}
    return [(s, picks[s], seen[s][0], 100 * seen[s][2] / seen[s][0], offs[s], lead.get(s, [])) for s in kept]


def offsets(cold, visits, share, most=12, reach=16):
    """The offsets worth asking for: one stands for the touches within `reach` bytes of it (an object lies anywhere in its line)."""
    left, out = dict(cold), []
    while left and len(out) < most:
        best = max(left, key=lambda o: (sum(left.get(o + d, 0) for d in range(-reach, reach + 1)), -abs(o)))
        n = sum(left.get(best + d, 0) for d in range(-reach, reach + 1))
        if n * 100 < share * visits:
            break
        out.append((best, n))
        for d in range(-reach, reach + 1):
            left.pop(best + d, None)
    return out


def addresses(a):
    """{site: guest address}: from --table, or as tools/miss_left.py finds them."""
    if a.table:
        return {int(q[0]): int(q[1], 16) for q in (l.split() for l in open(a.table, encoding='utf-8')) if len(q) > 1 and q[0].isdigit()}
    import tempfile
    import miss_report as mr
    number = {}
    for l in open(a.sites, encoding='utf-8'):
        i, _, rest = l.strip().partition(' ')
        f, _, line = rest.rpartition(' ')
        number[f, int(line)] = int(i)
    with tempfile.TemporaryDirectory() as tmp:
        every = os.path.join(tmp, 'all.txt')
        with open(every, 'w') as f:
            f.writelines('%d %s %d 1 0 0 0\n' % (i, k[0], k[1]) for k, i in number.items())
        return {number[s['path'], s['line']]: int(s['pc'], 16) for s in mr.sites(every, a.gen, a.raw) if s['pc'] and '?' not in s['pc']}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('traces', nargs='+')
    for x in ('--sites', '--gen', '--raw', '--table'):
        ap.add_argument(x, default='')
    ap.add_argument('--thread', type=int, default=0, help='this thread (its number in the recording); 0: the busiest')
    ap.add_argument('--least', type=int, default=256, help='the smallest step, in bytes')
    ap.add_argument('--steady', type=float, default=90, help='per cent of the visits that make the step')
    ap.add_argument('--visits', type=int, default=2000, help='of the load, in all recordings')
    ap.add_argument('--share', type=float, default=25, help='per cent of the objects an offset has to be cold in')
    ap.add_argument('--warm', type=int, default=200000, help='accesses of the thread after which a line counts as cold again')
    ap.add_argument('--count', type=int, default=128)
    ap.add_argument('--skip', type=int, default=48)
    a = ap.parse_args()
    if not a.table and not (a.sites and a.gen and a.raw):
        ap.error('--sites, --gen and --raw, or --table')
    at = addresses(a)
    seen, thread = steps(a.traces, a.thread)
    found = walks(a.traces, thread, seen, a.least, a.steady, a.visits, a.warm)
    rows = [(sum(n for _, n in o), s, step, v, st, o, more) for s, step, v, st, cold, more in found for o in [offsets(cold, v, a.share)] if o]
    print('# tools/steady_walks.py: thread %d, %d steady loads of %d; the most cold lines first' % (thread, len(found), len(seen)))
    for n, s, step, v, st, o, more in sorted(rows, reverse=True):
        where = '%08X' % at[s] if s in at else '# site %d (no address)' % s
        print('%s run %d %d %d 0 %s    # %d visits, %.0f %% steady, %d cold lines (%s)%s' % (
            where, step, a.count, a.skip, ' '.join(str(x) for x, _ in o), v, st, n, ' '.join('%d:%.0f%%' % (x, 100 * c / v) for x, c in o),
            ''.join(', with %08X' % at[m] for m in more if m in at)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
