#!/usr/bin/env python3
"""Port 2043 (brazuca-nx, xsaja, 2026-12-28): the second round of Newton of a game's own 1 / x, left out where it changes nothing.

A 360 game works 1 / x out as vrefp and two rounds of Newton: the console's estimate has 12 bits and needs both. This base's vrefp on the Switch
(REX_VMX_FAST_ESTIMATES: FRECPE and two FRECPS steps) has 23 or so already. After ONE of the game's rounds, with one rounding a multiply-add,
the number is the final one, to the bit, for every x (tools/tests/newton_once_test.py tries all 2^32); the second round adds 18 cycles to a chain
of 69 that everything behind it waits for. Where this step can prove the whole shape

    r0 = vrefp(x)    e0 = 1 - x * r0    r1 = r0 + r0 * e0    e1 = 1 - x * r1    r2 = r1 + r1 * e1

the last statement gets another name: REX_NEWTON_LAST(a, b, r1), which is r1 on such a build and the round itself on any other (the PC). e1
stays where it stands, for the compiler to drop when nothing else reads it.

The proof. Inside a block (label to label) every register's value is followed from write to write; a line this step does not know forgets the
registers it names, a call all that the 360's convention does not keep. That a register holds 1.0 is followed through the whole function: the
games make it from vspltisw / vcfsx, or from vupkd3d128 of zeros. Not for square roots: there the last round does change the last bit of one
number in ten.

The peer's idea and shape; the call list turned round (an unknown name is a call), a jump on a line that writes, the names in the loops' local
form and the way back are this base's. A late step of tools/post_codegen.py. A second run changes nothing; --restore gives the text back.
RENUT_NEWTON_ONCE=0: not run. -DREX_NEWTON_TWICE: the round compiled.

  python tools/newton_once.py --gen app/generated [--restore]
"""
import argparse
import glob
import os
import re

REG = r'(?:ctx\.|m_|l{1,2}_)?v\d+'
LD = r'simde_mm_load_ps\((%s)\.f32\)' % REG
LOAD = re.compile(r'simde_mm_load_(?:ps\(|si128\(\(simde__m128i\*\))%s\.\w+\)' % REG)
ANY = re.compile(r'(?<![\w.])%s\b' % REG)
REF = re.compile(r'^\tsimde_mm_store_ps\((%s)\.f32, REX_VREFP\(%s\)\);$' % (REG, LD))
MUL = re.compile(r'^\tsimde_mm_store_ps\((%s)\.f32, REX_(VMADDFP|VNMSUBFP|NEWTON_LAST)\(%s, %s, %s\)\);$' % (REG, LD, LD, LD))
COPY = re.compile(r'^\tsimde_mm_store_si128\(\(simde__m128i\*\)(%s)\.u8, simde_mm_load_si128\(\(simde__m128i\*\)(%s)\.u8\)\);$' % (REG, REG))
LOOP = re.compile(r'^\tREX_LOOP_(IN|OUT)\((%s), (%s)\);$' % (REG, REG))  # IN(a, b): a = b; OUT(a, b): b = a
SPLAT = re.compile(r'^\tsimde_mm_store_si128\(\(simde__m128i\*\)(%s)\.u32, simde_mm_set1_epi32\(int\((0x[0-9A-F]+)\)\)\);$' % REG)
FLOAT = re.compile(r'^\tsimde_mm_store_ps\((%s)\.f32, (?:simde_mm_cvtepi32_ps|rex::ppc::simde_mm_cvtepu32_ps_)\(simde_mm_load_si128\(\(simde__m128i\*\)(%s)\.u32\)\)\);$' % (REG, REG))
UNPACK = re.compile(r'^\tREX_VUPKD3D_SHORT2\(vTemp, temp, (%s)\);$' % REG)  # of zeros: (3, 3, 0, 1), 1 in the lane a 0x0 shuffle spreads
TAKE = re.compile(r'^\t(%s) = vTemp;$' % REG)
LAST = re.compile(r'^\tsimde_mm_store_si128\(\(simde__m128i\*\)(%s)\.u32, simde_mm_shuffle_epi32\(simde_mm_load_si128\(\(simde__m128i\*\)(%s)\.u32\), 0x0\)\);$' % (REG, REG))
LABEL = re.compile(r'^(\w+):')
GOTO = re.compile(r'\bgoto\s+(\w+);')
NAME = re.compile(r'(?<![\w:])([A-Za-z_][\w:]*(?:\.\w+)*)(?:<[\w:]+>)?\(')
# What is no call into the game's code. (REX_CALL..., REX_INL(...)(...) and whatever is not here: a call.)
PLAIN = re.compile(r'^(?:simde_\w+|(?:rex::ppc::|vec_|__builtin_)\w+|REX_(?!CALL|INL|DIRECT|MUSTTAIL|GUEST_CALL|SAFE_CALL)\w+|BANJO_HOT_STORE\w*|if|while|for|switch|sizeof|void|double|float|int|char|bool|'
                   r'u?int\d+_t|(?:ctx\.)?fpscr\.\w+|(?:ctx\.|l_|ll_|m_)?(?:cr\d|xer|r\d+|f\d+)\.\w+|s\.\w+|memcpy|memset|std::\w+)$')
KEPT = re.compile(r'v(\d+)$')
MARKER = '// renut-ultimate: the last round of Newton of 1 / x (tools/newton_once.py, port 2043)\n'
MACROS = MARKER + '''#if (defined(__aarch64__) || defined(_M_ARM64)) && defined(REX_VMX_FUSED_MADD) && defined(REX_VMX_FAST_ESTIMATES) && !defined(REX_VMX_ESTIMATE_ONE_STEP) && \\
    !defined(REX_NEWTON_TWICE)
#define REX_NEWTON_LAST(a, b, r) (r)
#else
#define REX_NEWTON_LAST(a, b, r) REX_VMADDFP(a, b, r)
#endif
'''


def kept(reg):
    """v14-v31 and v64-v127 come through a call."""
    n = int(KEPT.search(reg)[1])
    return 14 <= n <= 31 or n >= 64


def is_call(line):
    return any(not PLAIN.match(n) for n in NAME.findall(line))


def names(line):
    """The registers a line names outside a plain load: written, or used in a way this step does not know."""
    return set(ANY.findall(LOAD.sub('', line)))


def copied(line):
    """(to, from) of a line that only copies a register."""
    m = COPY.match(line)
    if m:
        return m[1], m[2]
    m = LOOP.match(line)
    return (m[2], m[3]) if m and m[1] == 'IN' else (m[3], m[2]) if m else None


def put(state, reg, value):
    state = {r: v for r, v in state.items() if r != reg}
    if value is not None:
        state[reg] = value
    return state


def constants(line, st):
    """What the registers hold behind the line: 1 (1.0 in all lanes), 0 (zeros), 'i' (the integer 1), 'w' (vupkd3d's 3, 3, 0, 1)."""
    m = SPLAT.match(line)
    if m:
        return put(st, m[1], {0x3F800000: 1, 0: 0, 1: 'i'}.get(int(m[2], 16)))
    m = copied(line)
    if m:
        return put(st, m[0], st.get(m[1]))
    m = FLOAT.match(line)
    if m:
        return put(st, m[1], {'i': 1, 0: 0}.get(st.get(m[2])))
    m = UNPACK.match(line)
    if m:
        return put(st, 'vTemp', 'w' if st.get(m[1]) == 0 else None)
    m = TAKE.match(line)
    if m:
        return put(st, m[1], st.get('vTemp'))
    m = LAST.match(line)
    if m:
        v = st.get(m[2])
        return put(st, m[1], 1 if v == 'w' else v)
    if is_call(line):
        return {} if 'restvmx' in line else {r: v for r, v in st.items() if r != 'vTemp' and kept(r) and r not in names(line)}
    gone = names(line) | ({'vTemp'} if 'vTemp' in line else set())
    return {r: v for r, v in st.items() if r not in gone} if gone & st.keys() else st


def meet(a, b):
    return b if a is None else {r: v for r, v in a.items() if r in b and b[r] == v}


def rounds(lines):
    """The lines of a function (without comments) whose round is the second one of a reciprocal."""
    if any('&&loc_' in l or re.search(r'\bgoto\s*\*', l) for l in lines):
        return []
    cuts = [0] + [i for i in range(1, len(lines)) if LABEL.match(lines[i])] + [len(lines)]
    blocks = list(zip(cuts, cuts[1:]))
    where = {m[1]: n for n, (a, _) in enumerate(blocks) if (m := LABEL.match(lines[a]))}
    ins = [None] * len(blocks)
    ins[0], todo = {}, [0]
    while todo:
        n = todo.pop()
        st = ins[n]
        outs = []
        for i in range(*blocks[n]):
            behind = constants(lines[i], st)
            outs += [(where[g], meet(st, behind)) for g in GOTO.findall(lines[i]) if g in where]  # (the jump may stand before or behind the write)
            st = behind
        if n + 1 < len(blocks):  # (entered from above behind a jump too, as if: less is known then, never more)
            outs.append((n + 1, st))
        for to, s in outs:
            new = meet(ins[to], s)
            if new != ins[to]:
                ins[to] = new
                todo.append(to)
    found = []
    for n, (a, b) in enumerate(blocks):
        one, val, fresh = ins[n] or {}, {}, 0

        def of(reg):  # the value a register holds: a number of its own the first time it is met
            nonlocal fresh
            if reg not in val:
                fresh += 1
                val[reg] = ('v', fresh)
            return val[reg]
        for i in range(a, b):
            line = lines[i]
            if m := REF.match(line):
                val[m[1]] = ('r0', of(m[2]))
            elif m := MUL.match(line):
                p, q, c = of(m[3]), of(m[4]), of(m[5])
                fresh += 1
                new = ('v', fresh)
                if m[2] == 'VNMSUBFP':  # c - p * q
                    for x, r in ((p, q), (q, p)):
                        if one.get(m[5]) == 1 and r in (('r0', x), ('r1', x)):
                            new = ('e', x, r)
                else:  # c + p * q
                    for r, e in ((p, q), (q, p)):
                        if c == r and e[0] == 'e' and e[2] == r:
                            if r[0] == 'r0':
                                new = ('r1', r[1])
                            elif m[2] == 'VMADDFP':
                                found.append(i)
                val[m[1]] = new
            elif m := copied(line):
                val[m[0]] = of(m[1])
            elif is_call(line):
                val = {} if 'restvmx' in line else {r: v for r, v in val.items() if kept(r) and r not in names(line)}
            else:
                for r in names(line):
                    val.pop(r, None)
            one = constants(line, one)
    return found


def rewrite(lines):
    n, i = 0, 0
    while i < len(lines):
        if lines[i][:1] in ('', '\t', ' ', '#', '/', '}') or not lines[i].rstrip().endswith('{'):
            i += 1
            continue
        end = next((k for k in range(i + 1, len(lines)) if lines[k][:1] == '}'), len(lines))
        if any('REX_VREFP(' in l for l in lines[i:end]):
            for k in rounds([re.sub(r'\s*//.*$', '', l) for l in lines[i:end]]):
                lines[i + k] = lines[i + k].replace('REX_VMADDFP(', 'REX_NEWTON_LAST(', 1)
                n += 1
        i = end
    return n


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--gen', required=True)
    a.add_argument('--restore', action='store_true')
    a = a.parse_args()
    done = refs = there = files = 0
    for path in sorted(glob.glob(os.path.join(a.gen, 'hot', '*.h')) + glob.glob(os.path.join(a.gen, '*_recomp.*.cpp'))):
        with open(path, encoding='utf-8', newline='') as f:
            text = f.read()
        if 'REX_VREFP(' not in text:
            continue
        refs += text.count('REX_VREFP(')
        there += (here := text.count('REX_NEWTON_LAST('))
        if a.restore:
            n, new = here, text.replace('REX_NEWTON_LAST(', 'REX_VMADDFP(')
        else:
            nl = '\r\n' if '\r\n' in text else '\n'
            lines = text.split(nl)
            n = rewrite(lines)
            new = nl.join(lines)
        if n:
            done, files = done + n, files + 1
            with open(path, 'w', encoding='utf-8', newline='') as f:
                f.write(new)
    for pch in glob.glob(os.path.join(a.gen, '*_pch.h')):
        with open(pch, encoding='utf-8', newline='') as f:
            text = f.read()
        nl = '\r\n' if '\r\n' in text else '\n'
        block = MACROS.replace('\n', nl)
        new = text.replace(block, '')
        if not a.restore and done + there:
            new += ('' if new.endswith('\n') else nl) + block
        if new != text:
            with open(pch, 'w', encoding='utf-8', newline='') as f:
                f.write(new)
    print('newton_once: %d last rounds of %d reciprocals %s in %d files' % (done, refs, 'put back' if a.restore else 'left out', files))


if __name__ == '__main__':
    main()
