#!/usr/bin/env python3
"""banjo-nx (package 27, codegen round): the generated functions the console's profile samples, together in the ELF.

The game code is about 60 MB of .text, written in the generator's order. The console profile of the game threads
(package 21b's diagnostics and fragments runs, 8,323 samples, out/cpu_proposals/prof_steady) puts its samples in
about 600 pages: every hot function on a page of its own among cold ones, which the A57's instruction TLB (48 entries
at the first level) and its 48 KB instruction cache keep missing. A declaration with __attribute__((hot)) in front of
each function app/config/hot_functions.txt names makes GCC put it in .text.hot.<name>, which devkitA64's switch.ld
gathers in one run (`*(.text.hot .text.hot.*)`) ahead of the rest of .text.

Exact: where the code is placed (and GCC's optimisation of those functions within -O3's rules), not what it does.
Only hot: unsampled functions are not marked cold, as cold also means optimised for size and the profile does not
cover every level. REX_HOT_LAYOUT_OFF (CMake BANJO_GEN_HOT_LAYOUT=OFF) leaves the declarations empty.

  hot_layout.py --gen <app/generated> [--list app/config/hot_functions.txt] [--restore]
  hot_layout.py --make-list <game_pcs.json> --out app/config/hot_functions.txt [--min 1]
  hot_layout.py --make-list-pgo pgo-inplace --out app/config/hot_functions.txt [--coverage 0.999]   (game-code idea 67)
"""
import glob
import json
import os
import re
import sys


def gen_file(gen, suffix):
    """renut-ultimate (2026-11-19, port 186; found by sasrt-nx's sync): the generator names its files after the project
    (<project>_pch.h, <project>_init.cpp, <project>_recomp.N.cpp): renut_ in the base, a port's own name otherwise."""
    for name in sorted(os.listdir(gen)):
        m = re.fullmatch(r'(\w+)_recomp\.\d+\.cpp', name)
        if m:
            return os.path.join(gen, m.group(1) + '_' + suffix)
    return os.path.join(gen, 'renut_' + suffix)


MARK = '// banjo-nx: hot (tools/hot_layout.py)'
FUNC_RE = re.compile(r'^DEFINE_REX_FUNC\((\w+)\) \{$')
PCH_MACRO = '''
// banjo-nx (package 27): tools/hot_layout.py. A function the console's profile samples is declared hot first, so GCC
// places it in .text.hot.*, which switch.ld gathers ahead of the rest of .text.
#ifndef REX_HOT_DECL
#if defined(__GNUC__) && !defined(__clang__) && !defined(REX_HOT_LAYOUT_OFF)
#define REX_HOT_DECL(name) extern "C" void __imp__##name(PPCContext& __restrict, uint8_t*) __attribute__((hot))
#else
#define REX_HOT_DECL(name) static_assert(true)
#endif
#endif
'''


def make_list(pcs_path, out, minimum):
    pcs = json.load(open(pcs_path))
    totals = {}
    for sym, d in pcs.items():
        name = sym[7:] if sym.startswith('__imp__') else sym
        name = name.split('.')[0]
        totals[name] = totals.get(name, 0) + sum(d.values())
    names = sorted(n for n, s in totals.items() if s >= minimum)
    with open(out, 'w', encoding='utf-8', newline='\n') as f:
        f.write('# banjo-nx (tools/hot_layout.py): the generated functions the console profile of the game threads samples\n'
                f'# (package 21b, out/cpu_proposals/prof_steady/game_pcs.json, at least {minimum} sample), placed together.\n')
        for n in names:
            f.write(n + '\n')
    print(f'hot_layout: {len(names)} functions listed')


def make_list_pgo(pgo, out, coverage):
    """renut-ultimate (2026-12-09, game-code idea 67; docs/game-code-ideas.md): the list from a PGO run's counts
    (tools/pgo_activity.py): the generated functions the run entered, the busiest first, until they hold `coverage` of
    the activity of those that are not copies. The copies' lists (app/src/cpu/hot/localized*.txt) stay out: in place
    the copy is the symbol that runs (game-code ideas 60 and 25 place it), and its original is dropped."""
    import pgo_activity
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    act, matched, _ = pgo_activity.activity(pgo, os.path.join(root, 'app', 'generated'))
    copies = set()
    for lst in glob.glob(os.path.join(root, 'app', 'src', 'cpu', 'hot', 'localized*.txt')):
        copies |= {'sub_' + m.upper() for m in re.findall(r'^\s*([0-9A-Fa-f]{8})\b', open(lst, encoding='utf-8').read(),
                                                          re.M)}
    rest = sorted(((v, s) for s, v in act.items() if v and s not in copies), reverse=True)
    total = sum(v for v, _ in rest) or 1
    names, cum = [], 0
    for v, s in rest:
        if cum >= coverage * total:
            break
        names.append(s)
        cum += v
    with open(out, 'w', encoding='utf-8', newline='\n') as f:
        f.write(f'# renut-ultimate (game-code idea 67, tools/hot_layout.py --make-list-pgo): the generated functions the PGO run\n'
                f'# of {os.path.basename(os.path.normpath(pgo))} entered (the 1.0.2 console run), the busiest first until '
                f'{100 * coverage:g} % of the activity\n# of those that are not copies: {len(names)} of {len(rest)}.\n')
        for n in sorted(names):
            f.write(n + '\n')
    print(f'hot_layout: {len(names)} functions listed (of {len(rest)} that ran and are not copies)')


def main():
    args = sys.argv[1:]
    if '--make-list-pgo' in args:  # game-code idea 67
        make_list_pgo(args[args.index('--make-list-pgo') + 1], args[args.index('--out') + 1],
                      float(args[args.index('--coverage') + 1]) if '--coverage' in args else 0.999)
        return
    if '--make-list' in args:
        make_list(args[args.index('--make-list') + 1], args[args.index('--out') + 1],
                  int(args[args.index('--min') + 1]) if '--min' in args else 1)
        return
    gen = args[args.index('--gen') + 1]
    root = os.path.abspath(os.path.join(gen, '..', '..'))
    listed = args[args.index('--list') + 1] if '--list' in args else os.path.join(root, 'app', 'config', 'hot_functions.txt')
    hot = set()
    if os.path.isfile(listed):
        hot = {l.strip() for l in open(listed, encoding='utf-8') if l.strip() and not l.startswith('#')}
    restore = '--restore' in args
    pch = gen_file(gen, 'pch.h')
    if not restore and os.path.isfile(pch):
        p = open(pch, encoding='utf-8').read()
        if 'REX_HOT_DECL' not in p:
            open(pch, 'w', encoding='utf-8', newline='\n').write(p + PCH_MACRO)
    marked = 0
    for path in sorted(glob.glob(os.path.join(gen, '*_recomp.*.cpp'))):
        lines = open(path, encoding='utf-8').read().split('\n')
        out = []
        for l in lines:
            if l.endswith(MARK):
                continue  # an earlier run's declaration: made again below where it still applies
            m = FUNC_RE.match(l)
            if m and not restore and m.group(1) in hot:
                out.append(f'REX_HOT_DECL({m.group(1)}); {MARK}')
                marked += 1
            out.append(l)
        if out != lines:
            open(path, 'w', encoding='utf-8', newline='\n').write('\n'.join(out))
    if not restore:
        print(f'hot_layout: {marked} functions declared hot (of {len(hot)} listed)')


if __name__ == '__main__':
    main()
