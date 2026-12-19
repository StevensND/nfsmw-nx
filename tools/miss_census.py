#!/usr/bin/env python3
"""renut-ultimate (2026-12-13, game-code batch 3): the last lines of the generated pch include the cache-miss census's
access macros (app/src/cpu/miss_census.h) in a build with RENUT_MISS_CENSUS; nothing otherwise. Run by
tools/post_codegen.py after every step that writes an access macro. Idempotent.

  python tools/miss_census.py --gen app/generated
"""
import argparse
import glob
import os

MARKER = '// renut-ultimate: the cache-miss census (tools/miss_census.py)\n'
BLOCK = MARKER + '''#if defined(RENUT_MISS_CENSUS)
#include "cpu/miss_census.h"
#endif
// (end of tools/miss_census.py)
'''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', default=os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'app', 'generated'))
    a = ap.parse_args()
    pch = glob.glob(os.path.join(a.gen, '*_pch.h'))[0]
    text = open(pch, encoding='utf-8').read()
    if MARKER in text:
        i = text.index(MARKER)
        j = text.index('// (end of tools/miss_census.py)\n', i) + len('// (end of tools/miss_census.py)\n')
        text = text[:i] + text[j:]
    new = text.rstrip('\n') + '\n' + BLOCK
    if new != open(pch, encoding='utf-8').read():
        open(pch, 'w', encoding='utf-8', newline='\n').write(new)
    print('miss_census: %s includes the census in a RENUT_MISS_CENSUS build' % os.path.basename(pch))


if __name__ == '__main__':
    main()
