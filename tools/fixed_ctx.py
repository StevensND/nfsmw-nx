"""renut-ultimate (2026-12-14, game-code idea 267; sdk/include/rex/ppc/fixed_ctx.h): the generated code ready for the guest registers' address in
a register of its own (Switch, CMake RENUT_FIXED_CTX). The very last step of tools/post_codegen.py; nothing of it changes what any other
build compiles (the macros are then the plain names).

  - every function's first argument is called REX_CTX_NAME instead of ctx, so that `ctx` in its body can be x27's registers;
  - rex/ppc/fixed_ctx_on.h is the last thing each generated file's own header includes, and stands in front of each copy's first declaration
    (an empty line gives its place up: the maps from lines to blocks stay right); fixed_ctx_off.h is a copy's last line.

  python tools/fixed_ctx.py --gen app/generated [--restore]"""
import argparse
import glob
import os
import re
import sys

ARGUMENT = re.compile(r'(PPCContext& (?:__restrict )?)ctx(?=, uint8_t\* base\b)')
BACK = re.compile(r'(PPCContext& (?:__restrict )?)REX_CTX_NAME(?=, uint8_t\* base\b)')
ON = '#include <rex/ppc/fixed_ctx_on.h>  // game-code idea 267'
OFF = '#include <rex/ppc/fixed_ctx_off.h>  // game-code idea 267'
JMP = ('  PPCContext ctx;\n};', '  PPCContext saved;  // (not `ctx`: a macro in the generated code, rex/ppc/fixed_ctx_on.h)\n};')


def restore(text, kind):
    text = BACK.sub(r'\1ctx', text)
    if kind == 'copy':
        text = text.replace(ON + '\n', '\n', 1)
        return text.replace(OFF + '\n', '', 1)
    return text.replace(ON + '\n', '', 1)


def change(text, kind, name):
    if kind == 'header':
        return text + ('' if text.endswith('\n') else '\n') + ON + '\n'
    text = ARGUMENT.sub(r'\1REX_CTX_NAME', text)
    if kind == 'copy':
        space = text.index('\nnamespace banjo::hot::n_')
        # the empty line in front of the declarations (or of the namespace, when there are none)
        first = text.find('\nREX_EXTERN(')
        at = (first if 0 <= first < space else space)
        if text[at - 1:at] != '\n':
            sys.exit('ERROR (post-codegen patch): fixed_ctx: %s: no empty line in front of its first declaration' % name)
        text = text[:at] + ON + text[at:] + ('' if text.endswith('\n') else '\n') + OFF + '\n'
    return text


def pch(text):
    """the precompiled header of a tree the old template wrote: no member called ctx. It must not declare the register (rex/ppc/fixed_ctx.h)"""
    text = re.sub(r'#include <rex/ppc/fixed_ctx\.h>[^\n]*\n', '', text)
    return text.replace(*JMP).replace('rex_jmp_entry_.ctx', 'rex_jmp_entry_.saved')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True)
    ap.add_argument('--restore', action='store_true')
    a = ap.parse_args()
    work = [(p, 'source') for p in glob.glob(os.path.join(a.gen, '*_recomp.*.cpp'))]
    work += [(p, 'header') for p in glob.glob(os.path.join(a.gen, '*_funcs.*.h'))]
    work += [(p, 'copy') for p in glob.glob(os.path.join(a.gen, 'hot', 'n_*.h'))]
    if not work:
        sys.exit('ERROR (post-codegen patch): fixed_ctx: no generated files in %s' % a.gen)
    changed = named = 0
    for path, kind in sorted(work):
        old = open(path, encoding='utf-8', newline='').read()
        text = restore(old.replace('\r\n', '\n'), kind)
        if not a.restore:
            text = change(text, kind, os.path.basename(path))
            named += text.count('REX_CTX_NAME')
        if text != old:
            changed += 1
            open(path, 'w', encoding='utf-8', newline='').write(text)
    if not a.restore:
        for path in glob.glob(os.path.join(a.gen, '*_pch.h')):
            old = open(path, encoding='utf-8', newline='').read()
            text = pch(old.replace('\r\n', '\n'))
            if text != old:
                changed += 1
                open(path, 'w', encoding='utf-8', newline='').write(text)
    print('fixed_ctx: %s' % ('taken out' if a.restore else '%d functions and declarations whose first argument may be x27' % named) + ' (%d files changed)' % changed)


if __name__ == '__main__':
    main()
