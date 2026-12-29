#!/usr/bin/env python3
"""nfsmw-nx (2026-12-29): does every argument of a hot copy's member stand in its own place?

tools/batch9/cc.py's fy_file (ideas 5511b and 47) hands words of the frame from member to member through defaulted parameters:
rex_fo_ / rex_fi_ of its first run, rex_go_ / rex_gi_ of its second, given &rex_fw_ / &rex_gw_ by the caller. A call that leaves
the first run's out and is given the second's has them in the wrong places, and it compiles: all are uint64_t pointers. In
sub_82171DE8 a curve's count was the last curve's answer.

  python tools/check_frame_word_args.py --gen app/generated        (1: a call is wrong)
"""
import argparse
import glob
import os
import re
import sys

DECL = re.compile(r'\b(f_sub_\w+)\((PPCContext&[^;{]*?)\)\s*[;{]')
CALL = re.compile(r'\b(f_sub_\w+)\((ctx, base, s[^;]*?)\);')
PLACE = re.compile(r'rex_([fg])([oi])_\w+$')
GIVEN = re.compile(r'(&?)rex_([fg])([ow])_\w+$')


def split(text):
    out, depth, start = [], 0, 0
    for i, c in enumerate(text):
        depth += (c in '([{') - (c in ')]}')
        if c == ',' and not depth:
            out.append(text[start:i].strip())
            start = i + 1
    return out + [text[start:].strip()]


def check(text):
    """[(callee, place, argument)] of the arguments in another's place, and how many calls were looked at."""
    places, wrong, calls = {}, [], 0
    for m in DECL.finditer(text):
        names = [re.sub(r'\s*=.*', '', p, flags=re.S).split()[-1].lstrip('*&') for p in split(m.group(2))]
        if len(names) >= len(places.get(m.group(1), [])):
            places[m.group(1)] = names
    for m in CALL.finditer(text):
        names, args = places.get(m.group(1)), split(m.group(2))
        if not names or not any(GIVEN.match(a) for a in args):
            continue
        calls += 1
        for i, a in enumerate(args):
            g = GIVEN.match(a)
            p = PLACE.match(names[i]) if i < len(names) else None
            if g and (not p or p.group(1) != g.group(2)):
                wrong.append((m.group(1), names[i] if i < len(names) else 'no place', a))
    return wrong, calls


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    a = ap.parse_args()
    bad = total = 0
    for path in sorted(glob.glob(os.path.join(a.gen, 'hot', '*.h')) + glob.glob(os.path.join(a.gen, 'hot', '*.inc'))):
        wrong, calls = check(open(path, encoding='utf-8').read())
        total += calls
        bad += len(wrong)
        for callee, place, arg in wrong[:5]:
            print('check_frame_word_args: %s: %s is given %s at %s' % (os.path.basename(path), callee, arg, place))
    print('check_frame_word_args: %d calls, %d arguments out of place' % (total, bad))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
