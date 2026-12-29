#!/usr/bin/env python3
"""Port 1562 (memory round 3, 2026-12-27): the functions our own threads run in a frame, from their samples: app/config/frame_code.txt, which
tools/hot_data_ld.py --code puts side by side and backend/cold_start.h asks for in one burst.

    python tools/hot_code.py --nm new.nm --pkl carried.pkl [--thread "renut render" --thread "renut stage"] [--least 0.2] [--out app/config/frame_code.txt]
    python tools/hot_code.py --nm renut.nm --log rex_profile.log ...

(tools/hot_data_carry.py makes the listing and carries an older build's profile over; with a profile of the build itself its logs.) A
function is taken by its samples for each 64-byte line it has (--least): a line asked for in the burst costs about 23 ns and saves a wait of
about 150 to 400 ns if it is run, so a function pays from about a tenth of its lines on. The game's own functions stay out (they are
another thread's), and functions the program's libraries hold in unnamed sections cannot be moved.
"""
import argparse
import bisect
import collections
import os
import pickle
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hot_data  # noqa: E402
import hot_data_carry  # noqa: E402

HEAD = '''# What a thread runs in a frame, the busiest lines first (ports 1562, 1564): "function bytes samples" a line, bytes as in the build it was made
# from; a "[thread]" begins its functions, and one that two threads run stands with the first. A name that ends in * stands for the function whatever its arguments are, and for its clones. Made by tools/hot_code.py from a console
# profile; read by tools/hot_data_ld.py --code. A name the build does not have matches nothing.
'''


def pattern(name):
    """A mangled name without its arguments: '_ZN5renut3gpu12_GLOBAL__N_1L9PartCleanE*'. A plain, a template's or a nested local
    name as it is (its arguments are part of what tells it apart)."""
    name = hot_data_carry.stem(name)
    m = re.match(r'_ZNK?', name)
    if not m:
        return name
    i = m.end()
    while i < len(name) and name[i] != 'E':
        q = re.match(r'L?(\d+)', name[i:])
        if not q:
            return name
        i += q.end() + int(q.group(1))
    return name[:i + 1] + '*' if i < len(name) else name


def kept_blocks(path):
    """The "[pass ...]" blocks of an earlier list (port 1889) as they stand there, with the lines of words right before them, and their patterns."""
    text, names, inside, words = '', [], False, ''
    for l in open(path, encoding='utf-8'):
        if l.startswith('#'):
            words = words + l if words or 'Port 1889' in l else ''
            continue
        if l.startswith('['):
            inside = l.startswith('[pass ')
        if inside:
            text += words + l
            if not l.startswith('[') and l.split():
                names.append(l.split()[0])
        words = ''
    return text, names


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--nm', required=True)
    ap.add_argument('--pkl')
    ap.add_argument('--log', action='append', default=[])
    ap.add_argument('--thread', action='append')
    ap.add_argument('--also', action='append', default=[], help='THREAD=PATTERN: a function too new for the profile')
    ap.add_argument('--keep', help='an earlier list (port 1587): its function stays with one sample now, for the two profiles\' samples together')
    ap.add_argument('--least', type=float, default=0.2, help='samples a line')
    ap.add_argument('--samples', type=int, default=2, help='samples in all')
    ap.add_argument('--out')
    a = ap.parse_args()
    F = hot_data.functions(a.nm)
    starts = [f[0] for f in F]
    everything = pickle.load(open(a.pkl, 'rb')) if a.pkl else hot_data.samples(a.log)
    text, passes = kept_blocks(a.keep) if a.keep else ('', [])
    text, taken = HEAD + text, set()
    before = collections.Counter({q[0]: int(q[2]) for q in map(str.split, open(a.keep, encoding='utf-8')) if len(q) == 3 and q[2].isdigit()}
                                 if a.keep else {})
    for wanted in a.thread or ['renut render', 'renut stage']:
        per = collections.Counter()
        for thread, pcs in everything.items():
            if hot_data.group_of(thread) == wanted:
                for p, n in pcs.items():
                    k = bisect.bisect_right(starts, p) - 1
                    if k >= 0 and p < F[k][0] + F[k][1]:
                        per[k] += n
        if not per:
            sys.exit('hot_code: no samples of "%s"' % wanted)
        size, heat = collections.Counter(), collections.Counter()
        for k, n in per.items():
            if hot_data_carry.GUEST.search(F[k][2]) or F[k][2].startswith(('unlikely.', '_ZNSt', '_ZSt')):  # (std's: made anew in every build)
                continue
            size[pattern(F[k][2])] += F[k][1]
            heat[pattern(F[k][2])] += n
        for x in a.also:
            thread, p = x.split('=', 1)
            if thread == wanted and p not in heat:
                at = [f for f in F if pattern(f[2]) == p]
                if not at:
                    sys.exit('hot_code: --also %s: no such function in this build' % x)
                size[p], heat[p] = sum(f[1] for f in at), 10 ** 6
        rows = sorted(((-heat[p] / ((size[p] + 63) // 64), p) for p in heat if p not in taken and
                       heat[p] + before[p] >= a.samples and heat[p] + before[p] >= a.least * ((size[p] + 63) // 64) and
                       not any(p.startswith(x[:-1]) if x.endswith('*') else p == x for x in passes)))
        taken.update(p for _, p in rows)
        text += '[%s]\n' % wanted + ''.join('%s %d %d\n' % (p, size[p], heat[p] % 10 ** 6) for _, p in rows)
        print('hot_code: %d functions, %d bytes (%d lines), %d of %d samples of "%s"' % (
            len(rows), sum(size[p] for _, p in rows), sum((size[p] + 63) // 64 for _, p in rows),
            sum(heat[p] % 10 ** 6 for _, p in rows), sum(per.values()), wanted))
    if a.out:
        with open(a.out, 'w', encoding='utf-8') as f:
            f.write(text)


if __name__ == '__main__':
    main()
