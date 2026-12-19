"""renut-ultimate (2026-12-14, from pgr3-nx's GitHub issue 1): Direct3D functions a game links whose hook is in the base but has to be bound by
the port, found by their shape in the generated code, and whether the port binds them.

D3DVertexDeclaration_GetDeclaration reads the element count and the elements out of the Xbox's declaration object. Renut's declarations are
records of its own with no elements there, so unhooked the game gets zeros (Angry Birds' search for the end marker ran off the stack) or
someone else's fields (Project Gotham Racing 3 sorts car parts by it and drew them with the wrong vertex layout: striped lights and
plates). The hook, D3DVertexDeclaration_GetDeclaration_hook (port 173), is compiled into every port and does nothing until it is bound.

  python tools/unhooked_d3d_check.py [--gen app/generated] [--hooks app/src] [--strict]
Run by tools/post_codegen.py, which only warns. --strict: exit code 1 when one is linked and not bound. The shape, not a signature: 32
instructions of the same form in the XDK 2.0.2099 (count at +8, elements at +36) and 2.0.11164 (+24, +52). A copy the 360's compiler
inlined is not found."""
import argparse
import glob
import os
import re
import sys

FUNC = re.compile(r'^DEFINE_REX_FUNC\((sub_[0-9A-F]{8})\) \{')
INSN = re.compile(r'^\s*// ([a-z][\w.+-]*(?: .*)?)$')
# banjo-nx (2026-12-19): a hook of a named function too (N&B: REX_HOOK_RAW(rex_WmvideoC9DecDecode)).
BIND = re.compile(r'\b(\w*HOOK\w*)\(\s*(sub_[0-9A-F]{8}|[A-Za-z_]\w*)')
# macros that take an address and leave the game's own function running: _UNHOOKED_, native copies, the censuses, the recorder, the question
NOT_BOUND = re.compile(r'UNHOOK|_HOT_|CENSUS|RECORD|_RUNS$')


def get_declaration(code):
    """(count's offset, elements' offset) when these instructions are D3DVertexDeclaration_GetDeclaration, else None"""
    if not 20 <= len(code) <= 48:
        return None
    text = '\n'.join(c.strip() for c in code) + '\n'
    count = re.search(r'^lwz (r\d+),(\d+)\(r3\)$', text, re.M)                       # the declaration's element count
    given = re.search(r'^lwz r\d+,0\(r5\)$', text, re.M)                             # *pNumElements in
    if not count or not given:
        return None
    one_more = re.search(r'^addi (r\d+),%s,1$' % count.group(1), text, re.M)
    back = one_more and re.search(r'^stw %s,0\(r5\)$' % one_more.group(1), text, re.M)  # count + 1 out
    elements = re.search(r'^addi r4,r3,(\d+)$', text, re.M)                          # memcpy's source
    twelve = len(re.findall(r'^mulli r\d+,r\d+,12$', text, re.M))                    # sizeof(D3DVERTEXELEMENT9), for the copy and the end marker
    copies = len(re.findall(r'^bl ', text, re.M))                                    # (the registers' save, memcpy)
    if back and elements and twelve >= 2 and copies in (1, 2) and int(elements.group(1)) == int(count.group(2)) + 28:
        return int(count.group(2)), int(elements.group(1))
    return None


CHECKS = [('D3DVertexDeclaration_GetDeclaration', 'D3DVertexDeclaration_GetDeclaration_hook', get_declaration)]


def functions(gen):
    """(name, its instructions) of every generated function"""
    for path in sorted(glob.glob(os.path.join(gen, '**', '*_recomp*.cpp'), recursive=True)):
        name, code = None, []
        for line in open(path, encoding='utf-8', errors='replace'):
            m = FUNC.match(line)
            if m:
                name, code = m.group(1), []
            elif name and line.startswith('}'):
                yield name, code
                name = None
            elif name:
                m = INSN.match(line.rstrip())
                if m:
                    code.append(m.group(1))


def callers(gen, name):
    n = 0
    for path in glob.glob(os.path.join(gen, '**', '*_recomp*.cpp'), recursive=True):
        n += len(re.findall(r'\b(?:__imp__)?%s\(ctx, base\)' % name, open(path, encoding='utf-8', errors='replace').read()))
    return n


def bound(hooks):
    """the addresses a hook is bound at anywhere in the port's sources (comment lines aside)"""
    out = set()
    for path in glob.glob(os.path.join(hooks, '**', '*.cpp'), recursive=True) + glob.glob(os.path.join(hooks, '**', '*.h'), recursive=True):
        for line in open(path, encoding='utf-8', errors='replace'):
            if 'HOOK' in line and not line.lstrip().startswith('//'):
                out.update(name for macro, name in BIND.findall(line) if not NOT_BOUND.search(macro))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    here = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
    ap.add_argument('--gen', default=os.path.join(here, 'app', 'generated'))
    ap.add_argument('--hooks', default=os.path.join(here, 'app', 'src'))
    ap.add_argument('--strict', action='store_true')
    a = ap.parse_args()
    has = bound(a.hooks)
    found, missing, seen = [], 0, 0
    for name, code in functions(a.gen):
        seen += 1
        for what, hook, test in CHECKS:
            hit = test(code)
            if hit:
                found.append((what, hook, name, hit))
    if not seen:
        print('unhooked_d3d_check: no generated functions in ' + a.gen)
        return 1 if a.strict else 0
    for what, hook, name, hit in found:
        if name in has:
            print('unhooked_d3d_check: %s is %s (count at +%d, elements at +%d), hooked' % ((what, name) + hit))
            continue
        missing += 1
        print('WARNING unhooked_d3d_check: the game links %s (%s, %d direct calls) and nothing is bound there: it reads the fields of an Xbox '
              'object that Renut does not make.\n    Bind it in d3d/hooks/shader.cpp, then run tools/post_codegen.py again (direct calls pass a hook '
              'added later):\n    BANJO_RENUT_HOOK(%s, %s);' % (what, name, callers(a.gen, name), name, hook))
    if not found:
        print('unhooked_d3d_check: %d functions, none that needs a hook of its own' % seen)
    return 1 if missing and a.strict else 0


if __name__ == '__main__':
    sys.exit(main())
