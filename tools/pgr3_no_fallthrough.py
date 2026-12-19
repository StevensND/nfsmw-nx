#!/usr/bin/env python3
"""pgr3-nx (2026-12-01): the translator's control-flow dispatcher without fall-through, for the shaders whose GLSL blows up.

XenosRecomp writes a shader with jumps as `uint pc = 0; while (true) { switch (pc) { case 0: ... case N: ... } }`, each case
falling into the next. DXC and SPIRV-Cross structure the fall-throughs by duplicating the code each one reaches: Project
Gotham Racing 3's ps_807A8326331013D0 (52 cases, a 3 KB container, 2,350 lines of HLSL) became 51,031 lines (2.4 MB) of
GLSL, on which uam worked 29 minutes and 2.6 GB before it was stopped. Here every case ends instead with the jump the fall-
through stood for (`pc = N; continue;` before `case N:`): the same execution (the loop goes back to the switch, which
takes case N), and nothing for the structurizer to duplicate.

It edits the early-alpha HLSL folder that the translation reads back (BANJO_HLSL_OVERRIDE), after tools/renut_early_alpha.py
(tools/switch_shaders.ps1 runs it). Only the shaders named (by hash) or, with --min-cases, the ones whose dispatcher has at
least that many cases: the others keep their form (and their DKSH variants).

  python tools/pgr3_no_fallthrough.py EARLY_ALPHA_DIR [--hash 807a8326331013d0 ...] [--min-cases N]
"""
import argparse
import os
import re
import sys

CASE = re.compile(r'^(\t\tcase (\d+):)\s*$')


def rewrite(text):
    """The dispatcher's fall-throughs as explicit jumps; returns (text, cases changed)."""
    lines = text.split('\n')
    out = []
    in_switch = False
    changed = 0
    for i, line in enumerate(lines):
        if line.strip() == 'switch (pc)':
            in_switch = True
        m = CASE.match(line) if in_switch else None
        if m and int(m.group(2)) > 0:
            # The line before: a jump already ends the case (continue / return / break / an unconditional pc then
            # continue), so nothing falls through; otherwise the fall-through becomes the jump.
            prev = next((l.strip() for l in reversed(out) if l.strip()), '')
            if prev not in ('continue;', 'return;', 'break;'):
                out.append(f'\t\t\tpc = {m.group(2)};')
                out.append('\t\t\tcontinue;')
                changed += 1
        out.append(line)
    return '\n'.join(out), changed


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('folder')
    ap.add_argument('--hash', action='append', default=[], help='a shader hash (16 hex digits, either case)')
    ap.add_argument('--min-cases', type=int, default=0, help='also every dispatcher of at least this many cases')
    # pgr3-nx (2026-12-01): the list of the shaders whose GLSL blew up (tools/pgr3_no_fallthrough_hashes.txt).
    ap.add_argument('--hash-file', action='append', default=[],
                    help='a file of shader hashes, one a line (# starts a comment)')
    a = ap.parse_args()
    wanted = {h.lower() for h in a.hash}
    for path in a.hash_file:
        for line in open(path, encoding='utf-8'):
            line = line.split('#', 1)[0].strip()
            if line:
                wanted.add(line.lower())
    done = 0
    for name in sorted(os.listdir(a.folder)):
        if not name.endswith('.hlsl'):
            continue
        h = name.split('_', 1)[1].rsplit('.', 1)[0].lower() if '_' in name else ''
        path = os.path.join(a.folder, name)
        text = open(path, encoding='utf-8', errors='replace').read()
        cases = len(re.findall(r'^\t\tcase \d+:', text, re.M))
        if h not in wanted and not (a.min_cases and cases >= a.min_cases):
            continue
        new, changed = rewrite(text)
        if changed:
            open(path, 'w', encoding='utf-8', newline='\n').write(new)
            done += 1
            print(f'pgr3_no_fallthrough: {name}: {cases} cases, {changed} fall-throughs made jumps')
    print(f'pgr3_no_fallthrough: {done} shaders rewritten', file=sys.stderr)


if __name__ == '__main__':
    main()
