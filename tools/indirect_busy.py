"""renut-ultimate (2026-12-28, codegen batch 10, ideas 5336 and 5342): the busy indirect call sites that no list names, for the rules that send a rare call through the stub that keeps every register.

A site of the census (banjo_diag_indirect_census, the file tools/indirect_promotions.py and tools/indirect_no_cache.py read) with at least --min-share of its calls that is neither in the promotions nor in the
list without a cache: its busiest target takes between a half and nine tenths of the calls, or the list is older than the census. Rule 5342 takes a call without a promotion for a seldom one where the text gives
no other word; the sites of this list it leaves alone. Without the list it only takes calls behind a test that is marked as seldom.

    python tools/indirect_busy.py --census FILE... [--promotions app/indirect_promotions.txt] [--no-cache app/indirect_no_cache.txt] --out app/indirect_busy.txt [--min-share 0.02]
A new port: run it behind the two others, with the same census."""
import argparse
import re

LINE = re.compile(r'([0-9A-Fa-f]{8}) (\d+)\b')


def keys(path):
    return {(m[1].upper(), int(m[2])) for m in map(LINE.match, open(path, encoding='utf-8')) if m}


def busy(censuses, named, min_share):
    """the sites with that share of the calls in one of the censuses at least: a level's run has many times the calls of a menu's or a hub's, which must not hide the smaller one's busy sites"""
    out = {}
    for path in censuses:
        sites = {}
        for line in open(path, encoding='utf-8'):
            p = line.split()
            if len(p) < 3 or line.startswith('#'):
                continue
            s = sites.setdefault((p[0].upper(), int(p[1])), [0, 0])
            s[0] += int(p[2])
            s[1] += max([int(x.split(':')[1]) for x in p[3:] if not x.startswith('other:')] or [0])
        total = sum(s[0] for s in sites.values())
        for k, (n, top) in sites.items():
            if k not in named and n and 100.0 * n >= min_share * total:
                out.setdefault(k, []).append((100.0 * n / total, n, 100.0 * top / n))
    return sorted(out.items(), key=lambda r: (-max(r[1])[0], r[0]))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--census', required=True, nargs='+')
    ap.add_argument('--promotions', default='app/indirect_promotions.txt')
    ap.add_argument('--no-cache', default='app/indirect_no_cache.txt')
    ap.add_argument('--out', required=True)
    ap.add_argument('--min-share', type=float, default=0.02, help='percent of the calls of one census')
    a = ap.parse_args()
    rows = busy(a.census, keys(a.promotions) | keys(a.no_cache), a.min_share)
    with open(a.out, 'w', encoding='utf-8', newline='\n') as f:
        f.write('# The busy indirect call sites that neither the promotions nor the list without a cache names (tools/indirect_busy.py): at least %g %% of the calls of one census.\n'
                '# <function> <site>   # share of a census\'s calls: calls, the share of its busiest target\n' % a.min_share)
        for (fn, site), v in rows:
            f.write('%s %d   # %s\n' % (fn, site, '; '.join('%.2f %%: %d, %.0f %%' % x for x in v)))
    print('indirect_busy: %d sites -> %s' % (len(rows), a.out))


if __name__ == '__main__':
    main()
