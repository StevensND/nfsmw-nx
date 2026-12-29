#!/usr/bin/env python3
"""cast_sites.py --gen app/generated --image IMAGE [--list]: port 1863 (2026-12-28, game-code idea 3830): each dynamic_cast in the hot copies remembers its last answer.

The compiler's library function (__RTDynamicCast) is found by its instructions, never by an address: it loads the object's first word, the word in front of the table
that points to, that one's third, second and fifth words, and the second word of the last, whose lowest bit it asks for. The two functions like it in the library
(typeid, dynamic_cast<void*>) do not. A game without it: nothing is changed.

At a call in a hot copy whose four constants (the object's offset 0 or another, the two types, no exception wanted) are set in the straight stretch in front of it,
    { .. REX_CARD_FLUSH(); sub_827E8D20(ctx, base); REX_FORGET(); l_r3 = ctx.r3; .. }
becomes
    { .. REX_CAST_SITE(0x82000600u, 0x821D0320u, REX_CARD_FLUSH(); sub_827E8D20(ctx, base); REX_FORGET();); l_r3 = ctx.r3; .. }
(app/src/cpu/cast_sites.h says why the answer is the same). The registers handed over before the call and taken back behind it stay as they are. Both types must be types
of the image (a type's name begins with ".?A"). A site with anything else stays a call. Runs behind every step that reads the copies' calls; a second run finds nothing.
RENUT_CAST_SITES=0 in post_codegen.py's environment: not run. Key: renut_cast_sites."""
import argparse, glob, os, re, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import guest_image  # noqa: E402
import ro_constants  # noqa: E402

FUNC = re.compile(r'^DEFINE_REX_FUNC\((?:__imp__)?sub_([0-9A-F]{8})\) \{(.*?)^\}', re.M | re.S)
_G = r'(?:(?!\n\t// (?:b|bl|bctrl|blr|blrl)\b).)*?'  # (what may stand between two of the instructions: no call and no plain jump)
SHAPE = re.compile(r'\n\t// lwz (r\d+),0\(r3\)' + _G + r'\n\t// lwz (r\d+),-4\(\1\)' + _G + r'\n\t// lwz r\d+,8\(\2\)' + _G + r'\n\t// lwz r\d+,4\(\2\)' + _G +
                   r'\n\t// lwz (r\d+),16\(\2\)' + _G + r'\n\t// lwz (r\d+),4\(\3\)' + _G + r'\n\t// (?:clrlwi\.? r\d+,\4,31|andi\. r\d+,\4,1|rlwinm\.? r\d+,\4,0,31,31)\s', re.S)
LABEL = re.compile(r'^\s*\w+:')
STOP = re.compile(r'\bgoto\b|\breturn\b|sub_[0-9A-F]{8}\(|CALL|Native\(|^[^\t]')
SET = re.compile(r'^\t((?:l_|ctx\.)?r\d+)\.[su]64 = (-?\d+)(?:u?l?l?)?;\s*(?://.*)?$')
SUM = re.compile(r'^\t((?:l_|ctx\.)?r\d+)\.[su]64 = ((?:l_|ctx\.)?r\d+)\.[su]64 \+ (-?\d+);\s*(?://.*)?$')
TOKEN = re.compile(r'(?<![\w.])((?:l_|ctx\.)?r\d+)(?!\w)')


def cast_functions(gen):
    """addresses of the functions with the shape, as the generator's names write them"""
    out = []
    for p in sorted(glob.glob(os.path.join(gen, '*_recomp.*.cpp'))):
        with open(p, encoding='utf-8', newline='') as f:
            s = f.read().replace('\r\n', '\n')
        for m in FUNC.finditer(s):
            if ',-4(r' in m[2] and SHAPE.search(m[2]):
                out.append(m[1])
    return sorted(set(out))


def constants(L, i):
    """{register: value} of what the straight stretch in front of line i sets and nothing else names behind that"""
    j = i
    while j > 0 and not LABEL.match(L[j - 1]) and not STOP.search(L[j - 1]) and L[j - 1].strip() not in ('{', '}'):
        j -= 1
    K = {}
    for l in L[j:i]:
        m, q = SET.match(l), SUM.match(l)
        if m:
            K[m[1]] = int(m[2])
        elif q and q[2] in K:
            K[q[1]] = K[q[2]] + int(q[3])
        else:
            for r in TOKEN.findall(l):
                K.pop(r, None)
    return K


def is_type(image, base, a):
    a -= base
    return 0 <= a <= len(image) - 12 and image[a + 8:a + 11] == b'.?A'


def edit(text, functions, first, last, image, base):
    """(the copy's text with its sites, sites taken, [(line, why not)])"""
    call = re.compile(r'(?:(?:REX_CARD_FLUSH|REX_CARD_FLUSH_\w+)\(\); )?(?<![\w:])sub_(?:%s)\(ctx, base\);(?: REX_FORGET\(\);)?' % '|'.join(functions))
    nl = '\r\n' if '\r\n' in text else '\n'
    L = text.split(nl); n = 0; left = []
    for i, l in enumerate(L):
        if 'REX_CAST_SITE(' in l or l.lstrip().startswith('//') or not l.startswith('\t{ '):
            continue
        found = list(call.finditer(l))
        if not found:
            continue
        if len(found) != 1:
            left.append((i + 1, 'two calls in a line')); continue
        m = found[0]; front = l[:m.start()]
        K = constants(L, i); V = []
        for r in ('r4', 'r5', 'r6', 'r7'):
            over = re.findall(r'\bctx\.%s = (\w+);' % r, front)
            named = [x for x in TOKEN.findall(front) if x == 'ctx.' + r]
            V.append(K.get('ctx.' + r) if not named else K.get(over[0]) if len(over) == 1 == len(named) else None)
        if None in V:
            left.append((i + 1, 'not constant: ' + ', '.join(r for r, v in zip(('r4', 'r5', 'r6', 'r7'), V) if v is None))); continue
        if V[3] != 0:
            left.append((i + 1, 'it may throw')); continue
        if not all(is_type(image, base, v & 0xFFFFFFFF) for v in V[1:3]):
            left.append((i + 1, 'no types: %08X %08X' % (V[1] & 0xFFFFFFFF, V[2] & 0xFFFFFFFF))); continue
        L[i] = '%sREX_CAST_SITE(0x%Xu, 0x%Xu, %s);%s' % (front, first, last, m[0], l[m.end():]); n += 1
    return nl.join(L), n, left


def include(text):
    """the header in front of the copy's first namespace"""
    line = '#include "cpu/cast_sites.h"  // port 1863'
    if line in text:
        return text
    nl = '\r\n' if '\r\n' in text else '\n'
    m = re.search(r'^namespace ', text, re.M)
    if not m:
        raise SystemExit('ERROR (post-codegen patch): cast_sites: a copy without its namespace')
    return text[:m.start()] + line + nl + text[m.start():]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True); ap.add_argument('--image', required=True); ap.add_argument('--list', action='store_true')
    a = ap.parse_args()
    functions = cast_functions(a.gen)
    if not functions:
        print('cast_sites: the game has no dynamic_cast function: nothing to do'); return
    image = open(a.image, 'rb').read()
    pch = [p for p in glob.glob(os.path.join(a.gen, '*_pch.h'))]
    ranges, base = ro_constants.read_only_ranges(image, guest_image.pch_image_base(open(pch[0], encoding='utf-8').read()) if pch else None)
    if len(ranges) != 1:
        print('cast_sites: no single read-only section in the image: nothing done'); return
    first, last = ranges[0]; sites = files = 0; left = []
    for p in sorted(glob.glob(os.path.join(a.gen, 'hot', 'n_*.h'))):
        with open(p, encoding='utf-8', newline='') as f:
            s = f.read()
        if not any('sub_%s(ctx, base);' % x in s for x in functions):
            continue
        t, n, no = edit(s, functions, first, last, image, base)
        left += [(os.path.basename(p),) + x for x in no]
        if n:
            sites += n; files += 1
            if not a.list:
                with open(p, 'w', encoding='utf-8', newline='') as f:
                    f.write(include(t))
    print('cast_sites: dynamic_cast is sub_%s: %d places in %d copies remember their last answer, %d stay calls%s' % (
        ', sub_'.join(functions), sites, files, len(left), ''.join('\n  %s:%d: %s' % x for x in left)))


if __name__ == '__main__':
    main()
