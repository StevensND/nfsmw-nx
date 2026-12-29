#!/usr/bin/env python3
"""Port 1225 (the idea of fh1-nx, KazekiKitten, 2026-12-26): does every call of an inlined leaf (tools/inline_leaves.py, REX_INL)
still get its arguments?

A step that looks for dead definitions in code whose leaves are inlined already does not see those calls as calls, and takes
the definitions of their arguments for dead. In fh1-nx, 10,486 calls lost theirs that way in one run of the steps and the game
ended at its start; here port 739 was the same kind of fault (the steps run twice). post_codegen.py asks this after the last
step and stops the build with the names instead.

Looks back from each such call, up to the last label, call or function's start, for a REX_DEAD_DEF of a register the leaf reads
before it writes it. A leaf's text is read from top to bottom, so a register written on one way only is not looked for: it
finds a fault of the steps, which hits thousands of calls, not every single one.

  python tools/check_inlined_args.py --gen app/generated
"""
import argparse
import glob
import os
import re
import sys

DEF = re.compile(r'^DEFINE_REX_FUNC\w*\((sub_[0-9A-F]{8})\) \{$')
CALL = re.compile(r'\bREX_INL\((sub_[0-9A-F]{8})\)\(ctx, base\)')
REG = re.compile(r'\bctx\.([rfv]\d+)\b')
SET = re.compile(r'^\s*ctx\.([rfv]\d+)\.(?:u64|s64|f64) = (.*)$')      # the whole register
DEAD = re.compile(r'\bREX_DEAD_(?:DEF|REC)\(([rfv]\d+), ')
TARGET = re.compile(r'\bREX_DEAD_REC\(([rfv]\d+), ctx\.\1\.\w+ = ')   # (what a dead result with a record bit would have set)
EDGE = re.compile(r'^(?:loc_|\}|DEFINE_)|\(ctx, base\)|REX_CALL_INDIRECT')


def reads_first(body):
    """The argument registers that a leaf's text reads before it sets them."""
    done, reads = set(), set()
    for line in body:
        line = line.split('//', 1)[0]
        if not line.strip() or 'REX_DEAD_DEF' in line:
            continue
        line = TARGET.sub('', line)
        m = SET.match(line)
        reads |= set(REG.findall(m.group(2) if m else line)) - done
        if m:
            done.add(m.group(1))
    return reads


def check(files):
    """files: {name: its lines}. [(file, line number, leaf, register)] of the calls that lost one."""
    bodies = {}
    for lines in files.values():
        name = None
        for i, line in enumerate(lines):
            m = DEF.match(line)
            if m:
                name, start = m.group(1), i + 1
            elif name and line.startswith('}'):
                bodies.setdefault(name, lines[start:i])
                name = None
    needs, lost, calls = {}, [], 0
    for path, lines in files.items():
        for i, line in enumerate(lines):
            m = CALL.search(line)
            if not m or m.group(1) not in bodies:
                continue
            calls += 1
            leaf = m.group(1)
            if leaf not in needs:
                needs[leaf] = reads_first(bodies[leaf])
            still = set(needs[leaf])
            for back in range(i - 1, -1, -1):
                prev = lines[back]
                if not still or EDGE.search(prev):
                    break
                d, s = DEAD.search(prev), SET.match(prev)
                if d and d.group(1) in still:
                    lost.append((path, i + 1, leaf, d.group(1)))
                    break
                if s:
                    still.discard(s.group(1))
    return lost, calls


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    a = ap.parse_args()
    files = {os.path.basename(p): open(p, encoding='utf-8').read().split('\n')
             for p in sorted(glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')))}
    lost, calls = check(files)
    for path, line, leaf, reg in lost[:10]:
        print('check_inlined_args: %s:%d: %s reads %s, whose definition was taken out' % (path, line, leaf, reg))
    print('check_inlined_args: %d calls of inlined leaves, %d without one of their arguments%s' % (
        calls, len(lost), ': a step has to see these calls (see this tool\'s text)' if lost else ''))
    return 1 if lost else 0


if __name__ == '__main__':
    sys.exit(main())
