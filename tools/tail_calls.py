#!/usr/bin/env python3
"""Port 469 (2026-12-01; upstream ReXGlue SDK v0.12's 55dd9b0b56,
BSD-3-Clause, made in the code generator there): a call to another guest function that is the last thing a function does
(`sub_X(ctx, base);` right before `return;`, from a PowerPC branch to a function) becomes a guaranteed tail call,
`REX_MUSTTAIL return sub_X(ctx, base);` (rex/ppc/func.h: [[clang::musttail]], [[gnu::musttail]] with GCC 15 or later).
A chain of such branches then runs in constant host stack, and each one is a jump. The same meaning in C++ (`f; return;`
is `return f;` for a void function); the compilers did it at -O2 where they could, and now must.

Last of the post-codegen steps (tools/post_codegen.py), on the final text, so no other step sees the new form. Only:
  - in a function of the standard signature (DEFINE_REX_FUNC, and inline_leaves.py's `static inline void inl_sub_X(
    PPCContext& __restrict ctx, uint8_t* base)`): a machine copy (localize_native, hot/*.inc) takes other arguments, and
    a tail call needs the caller's and the callee's to match;
  - a direct call of a guest function or a kernel export with exactly (ctx, base), the next line `return;` at the same
    indent: nothing runs after it;
  - not REX_INL(...) (inline_leaves.py's inlinable leaf calls: a tail call would keep GCC from inlining them), not an
    indirect call (REX_CALL_INDIRECT_FUNC's missing-function path), not setjmp / longjmp.
BANJO_GEN_TAIL_CALLS=0 in post_codegen's environment: none (the calls and returns as before).

  python tools/tail_calls.py --gen app/generated [--check]
"""
import argparse
import glob
import os
import re
import sys

STANDARD = re.compile(r'^(?:DEFINE_REX_FUNC\(\w+\)|static inline void inl_sub_[0-9A-F]+\(PPCContext& __restrict ctx, '
                      r'uint8_t\* base\))\s*\{\s*$')
OTHER_HEADER = re.compile(r'^[A-Za-z_][^;]*\)\s*(?:const\s*)?\{\s*$')
CALL = re.compile(r'^(\t+)((?:__imp__)?sub_[0-9A-F]+|__imp__[A-Za-z_][A-Za-z0-9_]*)\(ctx, base\);$')
EXCLUDE = re.compile(r'setjmp|longjmp')


def rewrite(text):
    lines = text.split('\n')
    out = []
    eligible = False
    n = 0
    i = 0
    while i < len(lines):
        line = lines[i]
        if STANDARD.match(line):
            eligible = True
        elif line.startswith('}'):
            eligible = False
        elif OTHER_HEADER.match(line) and not line.startswith(('loc_', '#', '//')):
            eligible = False
        m = CALL.match(line) if eligible else None
        if m and i + 1 < len(lines) and lines[i + 1] == m.group(1) + 'return;' and not EXCLUDE.search(m.group(2)):
            out.append(f'{m.group(1)}REX_MUSTTAIL return {m.group(2)}(ctx, base);')
            n += 1
            i += 2
            continue
        out.append(line)
        i += 1
    return '\n'.join(out), n


UNDO = re.compile(r'^(\t+)REX_MUSTTAIL return ((?:__imp__)?sub_[0-9A-F]+|__imp__[A-Za-z_][A-Za-z0-9_]*)\(ctx, base\);$')


def undo(text):
    """nfsmw-nx (2026-12-05): back to `X(ctx, base);` and `return;`. post_codegen.py runs this first: on a tree it had
    already processed, localize_native.py copied a `REX_MUSTTAIL return sub_X(ctx, base);` into a machine copy as
    `REX_MUSTTAIL return { f_sub_X(ctx, base, s, ...); if (s.Stopped) return; }`, which does not compile (28 lines in
    NFSMW's hot copies), so a second post_codegen run was not idempotent."""
    lines = text.split('\n')
    out = []
    n = 0
    for line in lines:
        m = UNDO.match(line)
        if m:
            out.append(f'{m.group(1)}{m.group(2)}(ctx, base);')
            out.append(f'{m.group(1)}return;')
            n += 1
        else:
            out.append(line)
    return '\n'.join(out), n


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True)
    ap.add_argument('--check', action='store_true', help='count only, write nothing')
    ap.add_argument('--undo', action='store_true', help='every guaranteed tail call back to a call and a return')
    # nfsmw-nx (2026-12-12): port 739's name for the same step (post_codegen.py calls it so, as the base does).
    ap.add_argument('--restore', action='store_true', help='the same as --undo (port 739)')
    a = ap.parse_args()
    a.undo = a.undo or a.restore
    if a.undo:
        total = files = 0
        for path in sorted(glob.glob(os.path.join(a.gen, 'renut_recomp.*.cpp'))):
            raw = open(path, 'rb').read()
            crlf = b'\r\n' in raw
            text = raw.decode('utf-8').replace('\r\n', '\n')
            new, n = undo(text)
            if n:
                total += n
                files += 1
                if not a.check:
                    open(path, 'wb').write((new.replace('\n', '\r\n') if crlf else new).encode('utf-8'))
        print(f'tail_calls --undo: {total} guaranteed tail calls back to a call and a return in {files} files'
              + (' (check only)' if a.check else ''))
        return 0
    if os.environ.get('BANJO_GEN_TAIL_CALLS') == '0':
        print('tail_calls: off (BANJO_GEN_TAIL_CALLS=0)')
        return 0
    total = files = 0
    for path in sorted(glob.glob(os.path.join(a.gen, 'renut_recomp.*.cpp'))):
        raw = open(path, 'rb').read()
        crlf = b'\r\n' in raw
        text = raw.decode('utf-8').replace('\r\n', '\n')
        new, n = rewrite(text)
        if n:
            total += n
            files += 1
            if not a.check:
                open(path, 'wb').write((new.replace('\n', '\r\n') if crlf else new).encode('utf-8'))
    print(f'tail_calls: {total} calls in tail position made guaranteed tail calls in {files} files'
          + (' (check only)' if a.check else ''))
    return 0


if __name__ == '__main__':
    sys.exit(main())
