#!/usr/bin/env python3
"""Game-code batch 4 (renut-ultimate, 2026-12-14; docs/game-code-ideas.md): the last forms written into the generated functions and
the machine copies, after every step that reads their statements. Each is exact and has a switch; --restore takes them all back
(tools/post_codegen.py does that first).

  stack (231)      the stack pointer's arithmetic in 64 bits, and its range told to the compiler where a function takes it from the
                   context: a guest stack lies in [0x10000, 0x7F000000) and is aligned to 16 (the kernel allocates them from
                   0x70000000 up to 0x7F000000). The generator works r1's addresses out in 32 bits: `ea = -96 + r1.u32`, then
                   base + (uint64_t)ea. The compiler has to allow for a wrap at 4 GB there, so base + (uint64_t)(r1 - 96) + 80 and
                   base + (uint64_t)(r1 - 16) were two addresses it could not tell to be one: a value stored through one and read back
                   through the other went through memory (the argument slots of every inlined callee), each slot's address was made
                   twice, and stores to the stack tested the cards of pages that have none.
  cold (248)       a promoted indirect call's last branch, what its guards let through, calls RexCallTarget (tools/indirect_calls.py).
  shifts (235)     slw, srw and sraw as one shift of 64 bits: an amount of 32 to 63 gives 0 (or the sign) by itself, without the
                   branch or the clamp the 32-bit forms need.
  zeros (236)      cntlzw as CLZ (A64 gives 32 for 0); where only "was it zero" is read from it, that.

    python tools/late_forms.py --gen app/generated [--restore] [--check]
RENUT_LATE_FORMS: a comma list of the forms to write (default all; 0: none).
"""
import argparse
import collections
import glob
import os
import re
import sys

ALL = ('stack', 'cold', 'shifts', 'zeros')
MARKER = '// rexglue ports: the late forms of the generated code (tools/late_forms.py, game-code ideas 231, 235, 236, 248)\n'
END = '// (end of tools/late_forms.py)\n'
BLOCK = MARKER + '''#ifndef REX_STACK_RANGE
#if defined(REX_STACK_RANGE_CHECK)  // a PC build that looks whether it holds (cpu/banjo_hot_guest.cpp)
extern "C" void RexStackRangeBroken(unsigned long long r1) noexcept;
#define REX_STACK_RANGE(r) \\
  do { if ((r).u64 - 0x10000ull >= 0x7EFF0000ull || ((r).u64 & 15)) [[unlikely]] RexStackRangeBroken((r).u64); } while (0)
#elif defined(__SWITCH__) && !defined(REX_STACK_RANGE_OFF)
#define REX_STACK_RANGE(r)                                          \\
  do {                                                              \\
    if ((r).u64 - 0x10000ull >= 0x7EFF0000ull) __builtin_unreachable(); \\
    if ((r).u64 & 15) __builtin_unreachable();                      \\
  } while (0)
#else
#define REX_STACK_RANGE(r) ((void)0)
#endif
#endif
#ifndef REX_CALL_INDIRECT_FUNC_AT_COLD
#define REX_CALL_INDIRECT_FUNC_AT_COLD(function, site, x) REX_CALL_INDIRECT_FUNC_AT(function, site, x)
#endif
#ifndef REX_CNTLZW
#if defined(__has_builtin) && defined(__aarch64__)
#if __has_builtin(__builtin_clzg)
#define REX_CNTLZW(x) ((uint32_t)__builtin_clzg((uint32_t)(x), 32))
#endif
#endif
#ifndef REX_CNTLZW
#define REX_CNTLZW(x) ((uint32_t)(x) == 0 ? 32u : (uint32_t)__builtin_clz((uint32_t)(x)))
#endif
#define REX_CNTLZW_ZERO(x) ((uint64_t)((uint32_t)(x) == 0) << 5)  // only bit 5 of it is read
#endif
''' + END
X = r'((?:ctx\.|l_|ll_)?r\d+l?)'
S = r'(r1l|l_r1|ll_r1|ctx\.r1)'
MARK41 = '  // game-code idea 41'
BIT5 = r'(?:>> 5\) & 0x1u?\)|>> 4\) & 0x2u?\)|>> 3\) & 0x4u?\)|>> 2\) & 0x8u?\)|>> 1\) & 0x10u?\)|>> 5\);|, 27\) & 0x1|, 28\) & 0x2|, 29\) & 0x4|, 30\) & 0x8|, 31\) & 0x10)'

# (form, there, back): line by line but for the stack's frames and the zeros' pair
LINES = {
    'shifts': [
        (re.compile(r'\.u64 = ' + X + r'\.u8 & 0x20 \? 0 : \(' + X + r'\.u32 << \(\1\.u8 & 0x3F\)\);$'), r'.u64 = uint32_t(uint64_t(\2.u32) << (\1.u8 & 0x3F));',
         re.compile(r'\.u64 = uint32_t\(uint64_t\(' + X + r'\.u32\) << \(' + X + r'\.u8 & 0x3F\)\);$'), r'.u64 = \2.u8 & 0x20 ? 0 : (\1.u32 << (\2.u8 & 0x3F));'),
        (re.compile(r'\.u64 = ' + X + r'\.u8 & 0x20 \? 0 : \(' + X + r'\.u32 >> \(\1\.u8 & 0x3F\)\);$'), r'.u64 = uint64_t(\2.u32) >> (\1.u8 & 0x3F);',
         re.compile(r'\.u64 = uint64_t\(' + X + r'\.u32\) >> \(' + X + r'\.u8 & 0x3F\);$'), r'.u64 = \2.u8 & 0x20 ? 0 : (\1.u32 >> (\2.u8 & 0x3F));'),
    ],
    'zeros': [
        (re.compile(r'\.u64 = ' + X + r'\.u32 == 0 \? 32 : __builtin_clz\(\1\.u32\);$'), r'.u64 = REX_CNTLZW(\1.u32);',
         re.compile(r'\.u64 = REX_CNTLZW(?:_ZERO)?\(' + X + r'\.u32\);$'), r'.u64 = \1.u32 == 0 ? 32 : __builtin_clz(\1.u32);'),
    ],
}
SRAW_N = re.compile(r'^\ttemp\.u32 = ' + X + r'\.u32 & 0x3F;$')
SRAW = re.compile(r'^(\t' + X + r'\.s64 = )' + X + r'\.s32 >> temp\.u32;$')
SRAW_BACK = re.compile(r'^(\t' + X + r'\.s64 = )int64_t\(' + X + r'\.s32\) >> \(' + X + r'\.u32 & 0x3F\);  // sraw$')
CLZ = re.compile(r'^(\t' + X + r'\.u64 = )REX_CNTLZW\(' + X + r'\.u32\);$')
PROMOTED = re.compile(r'REX_PROMOTED_IS\(')
DOWN = re.compile(r'^\tea = (-\d+) \+ ' + S + r'\.u32;$')
CHAIN = re.compile(r'^(\t.*?)(REX|BANJO_HOT)_STORE_U32\(ea, ' + S + r'\.u32\)(.*)$')
CHAIN_BACK = re.compile(r'^(\t.*?)(REX|BANJO_HOT)_STORE_D_U32\(' + S + r'\.u32, (-\d+), \3\.u32\)(.*)  // stack$')
SET = re.compile(r'^\t' + S + r'\.u64 = ea;(.*)$')
SET_BACK = re.compile(r'^\t' + S + r'\.u64 = \1\.u64 - (\d+);(.*)  // stack$')
TAKEN = re.compile(r'(?<![\w.])(l_r1 = ctx\.r1;)(?! REX_STACK_RANGE)')


def restore(lines):
    out = []
    for l in lines:
        if ' REX_STACK_RANGE(' in l:
            l = re.sub(r' REX_STACK_RANGE\((?:l_r1|r1l)\);', '', l)
        if 'REX_CALL_INDIRECT_FUNC_AT_COLD(' in l:
            l = l.replace('REX_CALL_INDIRECT_FUNC_AT_COLD(', 'REX_CALL_INDIRECT_FUNC_AT(')
        if l.endswith('  // stack'):
            m = CHAIN_BACK.match(l)
            if m:
                l = '%s%s_STORE_U32(ea, %s.u32)%s' % (m.group(1), m.group(2), m.group(3), m.group(5))
            m = SET_BACK.match(l)
            if m:
                l = '\t%s.u64 = ea;%s' % (m.group(1), m.group(3))
        m = SRAW_BACK.match(l)
        if m:
            l = '%s%s.s32 >> temp.u32;' % (m.group(1), m.group(3))
        for form in LINES.values():
            for _, _, back, text in form:
                l = back.sub(text, l)
        out.append(l)
    return out


def write(lines, forms, n):
    """One file's lines with the forms; n counts them."""
    out, run, frame, amount = [], True, None, None
    for i, l in enumerate(lines):
        if l and not l[0].isspace():
            frame = amount = None
            if l.rstrip().endswith('{'):      # (a copy's reference form stays what the generator wrote)
                run = not re.search(r'\bo_\w+\(PPCContext', l)
        if not run or not l.startswith('\t') or l.startswith('\t//'):
            out.append(l)
            continue
        if 'cold' in forms and 'REX_CALL_INDIRECT_FUNC_AT(' in l and PROMOTED.search(l):
            n['cold'] += l.count('REX_CALL_INDIRECT_FUNC_AT(')
            l = l.replace('REX_CALL_INDIRECT_FUNC_AT(', 'REX_CALL_INDIRECT_FUNC_AT_COLD(')
        for f in ('shifts', 'zeros'):
            if f in forms:
                for there, text, _, _ in LINES[f]:
                    l, k = there.subn(text, l)
                    n[f] += k
        if 'shifts' in forms:
            m = SRAW_N.match(l)
            if m:
                amount = m.group(1)
            m = SRAW.match(l)
            if m and amount:
                l = '%sint64_t(%s.s32) >> (%s.u32 & 0x3F);  // sraw' % (m.group(1), m.group(3), amount)
                n['shifts'] += 1
                amount = None
        if 'zeros' in forms:
            m = CLZ.match(l)
            if m:
                j = next((j for j in range(i + 1, len(lines)) if not lines[j].startswith('\t//') and lines[j].strip()), None)
                r = re.escape(m.group(2))
                if j is not None and re.match(r'^\t' + r + r'\.u64 = ', lines[j]) and re.search(r'\(' + r + r'\.u32 ' + BIT5, lines[j]) and \
                        len(re.findall(r'(?<![\w.])' + r + r'\.', lines[j])) == 2:
                    l = '%sREX_CNTLZW_ZERO(%s.u32);' % (m.group(1), m.group(3))
                    n['zeros, only whether'] += 1
        if 'stack' in forms:
            if 'REX_R1_LOCAL();' in l and 'REX_STACK_RANGE' not in l:
                l = l.replace('REX_R1_LOCAL();', 'REX_R1_LOCAL(); REX_STACK_RANGE(r1l);', 1)
                n['stack, taken'] += 1
            l, k = TAKEN.subn(r'\1 REX_STACK_RANGE(l_r1);', l)
            n['stack, taken'] += k
            m = DOWN.match(l)
            if m:
                # `ea` has to be read by the two statements below and by nothing else before it is written again
                frame = None
                J = [j for j in range(i + 1, min(len(lines), i + 14)) if not lines[j].startswith('\t//') and 's.Stopped()' not in lines[j]]
                c = next((j for j in J[:3] if CHAIN.match(lines[j]) and CHAIN.match(lines[j]).group(3) == m.group(2)), None)
                e = next((j for j in J[:6] if SET.match(lines[j]) and SET.match(lines[j]).group(1) == m.group(2)), None)
                if c is not None and e is not None and c < e and not any(re.search(r'\bea\b', lines[j]) for j in range(i + 1, e) if j != c and not lines[j].startswith('\t//')):
                    after = next((lines[j] for j in range(e + 1, len(lines)) if re.search(r'\bea\b', lines[j]) or lines[j].startswith('}')), '}')
                    if re.match(r'^\tea = ', after) or after.startswith('}'):
                        frame = (c, e, m.group(1), m.group(2))
            elif frame and i == frame[0]:
                q = CHAIN.match(l)
                l = '%s%s_STORE_D_U32(%s.u32, %s, %s.u32)%s  // stack' % (q.group(1), q.group(2), frame[3], frame[2], frame[3], q.group(4))
            elif frame and i == frame[1]:
                q = SET.match(l)
                l = '\t%s.u64 = %s.u64 - %d;%s  // stack' % (frame[3], frame[3], -int(frame[2]), q.group(2))
                n['stack, frames'] += 1
                frame = None
        out.append(l)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True)
    ap.add_argument('--restore', action='store_true')
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    wanted = os.environ.get('RENUT_LATE_FORMS', ','.join(ALL))
    forms = set() if a.restore or wanted == '0' else {f.strip() for f in wanted.split(',') if f.strip()}
    if forms - set(ALL):
        sys.exit('late_forms: no form %s' % ', '.join(sorted(forms - set(ALL))))
    files = sorted(glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')) + glob.glob(os.path.join(a.gen, 'hot', 'n_*.h')))
    if not files:
        sys.exit('ERROR (post-codegen patch): late_forms: no generated files in %s' % a.gen)
    n, changed = collections.Counter(), 0
    for path in files:
        old = open(path, encoding='utf-8', newline='').read()
        new = '\n'.join(write(restore(old.split('\n')), forms, n))
        if new != old:
            changed += 1
            if not a.check:
                with open(path, 'w', encoding='utf-8', newline='') as f:
                    f.write(new)
    for pch in glob.glob(os.path.join(a.gen, '*_pch.h')):
        s = open(pch, encoding='utf-8', newline='').read()
        t = s
        if MARKER in t:
            i = t.index(MARKER)
            t = t[:i] + t[t.index(END, i) + len(END):]
        if forms:
            t = t.rstrip('\n') + '\n' + BLOCK
        if t != s and not a.check:
            with open(pch, 'w', encoding='utf-8', newline='') as f:
                f.write(t)
    print('late_forms: ' + (', '.join('%d %s' % (v, k) for k, v in sorted(n.items())) or 'none') + ' (%d of %d files changed)' % (changed, len(files)))
    if a.check and changed:
        sys.exit(1)


if __name__ == '__main__':
    main()
