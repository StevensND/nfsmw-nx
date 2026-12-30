#!/usr/bin/env python3
"""Port 1561 (memory round 3, 2026-12-27): the block of the runtime's busy variables (tools/hot_data_ld.py) in a linked build, against its list.

    python tools/hot_data_check.py renut.map [app/config/hot_data.txt]

From the link map alone. Fails (exit 1) when the map has no block (port 825's first form lost it without a word: every variable was back where the
linker puts it, and three days of console numbers were of such builds), when a listed variable the build has lies outside it, when a variable is
not on its own size's boundary, or when two groups share a cache line (one thread's writes would then reach another's line). It says how many of the
list's names the build does not have: many, and the list is due to be made again (tools/hot_data_carry.py says how).
"""
import collections
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hot_data  # noqa: E402

MARK = re.compile(r'^\s+0x([0-9a-f]+)\s+__rex_hot_data_(start|end) = \.')


def check(map_path, list_path):
    marks = {}
    for l in open(map_path, encoding='utf-8', errors='replace'):
        m = MARK.match(l)
        if m and int(m.group(1), 16):
            marks[m.group(2)] = int(m.group(1), 16)
    if set(marks) != {'start', 'end'} or marks['end'] <= marks['start']:
        print('hot_data_check: NO BLOCK in %s: the busy variables lie where the linker put them' % map_path)
        return 1
    lo, hi = marks['start'], marks['end']
    at = collections.defaultdict(list)
    for a, n, name in hot_data.sections(map_path):
        at[re.sub(r'\.lto_priv\.\d+$', '', name)].append((a, n))
    lines, faults, inside, gone, outside = collections.defaultdict(set), [], 0, 0, []
    rows = [r for r in hot_data.listed(list_path) if not r[2].startswith('.data.rel.ro')]  # (never in the block: a section of their own)
    for g, _, name in rows:
        if name not in at:
            gone += 1
            continue
        for a, n in at[name]:
            if not lo <= a < hi:
                outside.append('%s at %x' % (name, a))
                continue
            inside += 1
            for x in range(a >> 6, ((a + n - 1) >> 6) + 1):
                lines[x].add(g)
            if n in (2, 4, 8) and a % n:
                faults.append('%s: %d bytes at %x' % (name, n, a))
    faults += ['line %x belongs to %s' % (x << 6, ' and '.join(sorted(g))) for x, g in lines.items() if len(g) > 1]
    print('hot_data_check: %d variables on %d cache lines, %d bytes at %x; %d of the list\'s %d names are not in this build; %d outside, %d faults' % (
        inside, len(lines), hi - lo, lo, gone, len(rows), len(outside), len(faults)))
    if gone * 5 > len(rows):
        print('hot_data_check: more than a fifth of the names are gone: make the list again (tools/hot_data_carry.py)')
    for x in (outside + faults)[:20]:
        print('   ' + x)
    return 1 if outside or faults else 0


if __name__ == '__main__':
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    here = os.path.dirname(os.path.abspath(__file__))
    sys.exit(check(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else os.path.join(here, '..', 'app', 'config', 'hot_data.txt')))
