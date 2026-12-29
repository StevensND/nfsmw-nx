#!/usr/bin/env python3
"""Port 1550: which generated bodies behind hand natives does the console really run?

  python tools/declined_bodies.py <the build's ELF, or its `nm -S` text> <rex_profile.log ...> [--hand hand.txt] [--least 0.1]

A hand native (app/src/cpu/hot/hand.txt) that declines a call leaves it to the generated copy, which is compiled as cold code: right where that
happens hardly ever. This reads the PC samples of a console run (renut_profile, the log beside the NRO) with the symbols of the same build, and
prints each thread's share in such bodies and in the stub that calls them (RexKeptCall). One with --least per cent or more of a thread belongs on
its line of hand.txt as `runs`; a native that is off in the settings file is found by the codegen itself (tools/batch9/mo.py). Exit code 1: there
is one that is not marked."""
import argparse
import bisect
import collections
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, 'batch9'))


def symbols(path):
    """[(address, size, name)] of the functions"""
    if open(path, 'rb').read(4) == b'\x7fELF':
        dkp = next((d for d in (os.environ.get('DEVKITPRO') or '', 'C:/devkitPro', '/opt/devkitpro') if os.path.isdir(d + '/devkitA64')), '')
        nm = shutil.which('aarch64-none-elf-nm') or dkp + '/devkitA64/bin/aarch64-none-elf-nm'
        text = subprocess.run([nm, '-S', '--defined-only', path], capture_output=True, text=True, check=True).stdout
    else:
        text = open(path, encoding='utf-8', errors='replace').read()
    return sorted((int(m[1], 16), int(m[2], 16), m[3]) for m in re.finditer(r'(?m)^([0-9a-f]+) ([0-9a-f]+) [tTwW] (\S+)', text))


def samples(paths):
    """{thread: {image offset: samples}} of the logs' normal windows"""
    out = collections.defaultdict(collections.Counter)
    for p in paths:
        thread = None
        for l in open(p, encoding='utf-8', errors='replace'):
            m = re.match(r'-- thread \d+ "([^"]*)"', l)
            if m:
                thread = re.sub(r'#.*| \(F.*', '', m[1])
            elif l.startswith(('==', '-- ')):
                thread = None
            elif thread is not None:
                m = re.match(r'\s+[\d.]+%\s+pc image\+0x([0-9a-f]+) x(\d+)', l)
                if m:
                    out[thread][int(m[1], 16)] += int(m[2])
    return out


def shares(syms, by_thread, hand):
    """[(thread, its samples, {address or 'RexKeptCall': samples})]"""
    at, out = [s[0] for s in syms], []
    for thread, c in by_thread.items():
        found = collections.Counter()
        for a, k in c.items():
            i = bisect.bisect_right(at, a) - 1
            if i < 0 or a >= syms[i][0] + max(syms[i][1], 4):
                continue
            m = re.search(r'L\d+f_sub_([0-9A-F]{8})I', syms[i][2])
            if m and m[1] in hand:
                found[m[1]] += k
            elif syms[i][2] == 'RexKeptCall':
                found['RexKeptCall'] += k
        out.append((thread, sum(c.values()), found))
    return sorted(out, key=lambda x: -x[1])


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('elf')
    ap.add_argument('log', nargs='+')
    ap.add_argument('--hand', default=os.path.join(HERE, '..', 'app', 'src', 'cpu', 'hot', 'hand.txt'))
    ap.add_argument('--least', type=float, default=0.1, help='per cent of a thread')
    a = ap.parse_args(argv)
    import mo
    hand = mo.hand_text(open(a.hand, encoding='utf-8').read())
    options = {x: o for x, o in hand.values()}
    new = set()
    for thread, n, found in shares(symbols(a.elf), samples(a.log), options):
        if n < 500 or not found:
            continue
        print('%s: %d samples, %.2f %% behind declined natives' % (thread, n, 100.0 * sum(found.values()) / n))
        for x, k in found.most_common():
            mark = '' if x not in options else 'runs' if 'runs' in options[x] else 'prefetch' if 'prefetch' in options[x] else ''
            if x in options and not mark and 100.0 * k / n >= a.least:
                new.add(x)
            print('   %-12s %6.2f %%  %s' % (x, 100.0 * k / n, mark or ('<-' if x in new else '')))
    for x in sorted(new):
        print('%s: write `runs` on its line of hand.txt, unless its key is off in the settings file' % x)
    return 1 if new else 0


if __name__ == '__main__':
    sys.exit(main())
