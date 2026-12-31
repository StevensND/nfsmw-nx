#!/usr/bin/env python3
"""Port 1168 (clos2-nx, jetstrike94, 2026-12-26): guest addresses in a port's sources that are still the base's game's.

A port hooks and calls the game's functions by address (sub_82123456, 0x82123456). An address of the base's game left in
place is found by the linker only when the new game has no function there; when it has one, the build links and that
other function is called or replaced (clos2-nx: GameXMemFree would have been). This lists every line of app/src that has an
address the base's copy of the same file has too, comments and strings left out, and says for each whether the new game
has a function there.

  python tools/leftover_addresses.py --base <the base's folder> [--port .] [--ninja app/out/pc/build.ninja] [--quiet]

--ninja: only the files that build compiles (headers always). --quiet: only the functions the new game has. Exit 1 when a
REX_IMPORT, REX_HOOK or REX_EXTERN line names one of those: look at each; the rest is for reading (the base
keeps the files of other games beside its own, not built).
"""
import argparse
import glob
import os
import re
import sys

ADDRESS = re.compile(r'(?:sub_|0x)(8[2-4][0-9A-Fa-f]{6})\b')
BINDING = re.compile(r'\bREX_(IMPORT|HOOK|EXTERN)\w*\s*\(')


def code_lines(path):
    """The file's lines without comments and strings."""
    text = open(path, encoding='utf-8', errors='replace').read()
    text = re.sub(r'"(?:\\.|[^"\\\n])*"|/\*.*?\*/|//[^\n]*',
                  lambda m: '""' if m.group(0)[0] == '"' else '\n' * m.group(0).count('\n'), text, flags=re.S)
    return text.split('\n')


def functions(gen):
    out = set()
    for path in glob.glob(os.path.join(gen, '**', '*_init.cpp'), recursive=True):
        out |= {int(x, 16) for x in re.findall(r'\{ 0x([0-9A-Fa-f]{8}), \w+ \}', open(path, errors='replace').read())}
    return out


def leftovers(port, base, built=None):
    """[(file, line number, address, the line)]"""
    out = []
    for path in sorted(glob.glob(os.path.join(port, 'app', 'src', '**', '*'), recursive=True)):
        rel = os.path.relpath(path, port).replace(os.sep, '/')
        old = os.path.join(base, rel)
        if not rel.endswith(('.cpp', '.h', '.inc')) or not os.path.isfile(old):
            continue
        if built is not None and rel.endswith('.cpp') and os.path.basename(rel) not in built:
            continue
        theirs = {x.upper() for line in code_lines(old) for x in ADDRESS.findall(line)}
        for i, line in enumerate(code_lines(path), 1):
            for x in dict.fromkeys(x.upper() for x in ADDRESS.findall(line)):
                if x in theirs:
                    out.append((rel, i, int(x, 16), line.strip()))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--base', required=True)
    ap.add_argument('--port', default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    ap.add_argument('--ninja')
    ap.add_argument('--quiet', action='store_true')
    a = ap.parse_args()
    if os.path.realpath(a.base) == os.path.realpath(a.port):
        ap.error('--base and the port are the same folder')
    built = None
    if a.ninja:
        text = open(a.ninja, encoding='utf-8', errors='replace').read()
        built = {os.path.basename(p) for p in re.findall(r'([^/\\\s]+\.cpp)\b', text)}
    known = functions(os.path.join(a.port, 'app', 'generated'))
    if not known:
        print('no app/generated/*_init.cpp in %s: every address is taken for a function' % a.port)
    found = leftovers(a.port, a.base, built)
    bad = 0
    for rel, i, address, line in found:
        is_function = not known or address in known
        binds = is_function and bool(BINDING.search(line))
        bad += binds
        if is_function or not a.quiet:
            print('%s:%d: %08X %s%s | %s' % (rel, i, address, 'a function here' if is_function else 'no function here',
                                             ', BOUND' if binds else '', line[:110]))
    print('%d addresses of the base in %d files; %d bound to a function of this game'
          % (len(found), len({f[0] for f in found}), bad))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
