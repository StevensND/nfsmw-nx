#!/usr/bin/env python3
"""memcpy / memset calls of a constant size up to 64 bytes inline at the call site (from sasrt-nx's tool of
2026-10-14, idea 6 of sa2-nx's list, also sonic-unleashed-nx's SWITCH_INLINE_MEMCPY; banjo-nx's copy).
A call of the C runtime's memcpy (sub_82C111C0) or memset (sub_82C116F0; title update 3, the base's sub_82BB4510 / sub_82BB4A40) whose size register r5 is set to a constant
(li r5,N) earlier in the same straight line, with nothing in between that writes r5, a label or a call, becomes
    REX_MEMCPY_CONST(N, <the call as it was>);      REX_MEMSET_CONST(N, <the call as it was>);
The helpers (in the generated pch, below; the pure parts in sdk/include/rex/ppc/memcalls.h, tested by
sdk/tests/memcalls_test.cpp) copy or fill the N bytes with a few loads and stores and run the original call (in Banjo:
through its hook, the hand-written native of app/src/cpu/hot/banjo_hand_natives.h) when they must not:
  - memcpy: the CRT routine copies FORWARD, so when dst > src and the ranges overlap it smears already-copied bytes;
  - memcpy: a destination over the save slot at r1 - 8 (the original stores r3 there first and reloads r3 from it
    at its return: the copy would come back in r3). banjo-nx's addition, the same test its hand-written memcpy makes;
  - both: a range in 0x7F000000-0x7FFFFFFF (hardware registers) or from 0xA0000000 (the physical views), or one
    that wraps around 4 GB;
  - memcpy keeps the original's first instruction, `std r3,-8(r1)`; r3 is left as it came, as both originals leave
    it (memset does not write it); r0 and r4-r12 are scratch the callers do not read after the call.
Banjo (2026-10-14): 2,227 memcpy and 1,365 memset call sites in the generated code.
REX_INLINE_MEMCALLS_OFF (compile time) gives the calls back.

  python tools/inline_memcalls.py --gen app/generated [--memcpy 82BB4510] [--memset 82BB4A40] [--check]
"""
import argparse
import collections
import glob
import os
import re
import sys

SET_R5 = re.compile(r'^\t(?:ctx\.)?r5\.s64 = (-?\d+);$')
WRITES_R5 = re.compile(r'(?:ctx\.|l_|ll_|\b)r5\.[su](?:64|32) =|REX_LOOP_(?:IN|OUT)\(ll_r5|\(ctx, base\)|'
                       r'REX_CALL_INDIRECT|ppc_trap|REX_PROMOTED|\bctx\.r5 =')
DONE = re.compile(r'REX_MEM(?:CPY|SET)_CONST\((\d+), ([^;]*\(ctx, base\))\);')
MARKER = '// rexglue ports: memcpy / memset of a constant size inline (tools/inline_memcalls.py)'
END = '// (end of the macros of tools/inline_memcalls.py)\n'
MACROS = MARKER + r'''
#ifndef REX_MEMCPY_CONST
#if defined(REX_INLINE_MEMCALLS_OFF)
#define REX_MEMCPY_CONST(n, call) call
#define REX_MEMSET_CONST(n, call) call
#else
#include <rex/ppc/memcalls.h>
// The decisions and the copy are in rex/ppc/memcalls.h (tested by sdk/tests/memcalls_test.cpp); here only what needs
// the guest memory macros.
template <uint32_t N>
[[gnu::always_inline]] static inline bool RexMemcpyConst(PPCContext& ctx, uint8_t* base) noexcept {
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32;
  if (rex::ppc::CopySmears<N>(dst, src)) return false;      // dst > src, overlapping: the original smears
  if (!rex::ppc::PlainRange<N>(dst) || !rex::ppc::PlainRange<N>(src)) return false;
  // banjo-nx: the original reloads r3 from -8(r1) at its return: a destination over that slot returns copied bytes.
  if (rex::ppc::CoversSlot<N>(dst, ctx.r1.u32 - 8u)) return false;
  REX_STORE_U64(ctx.r1.u32 - 8, ctx.r3.u64);                // std r3,-8(r1), the original's first instruction
  rex::ppc::CopyConst<N>(REX_RAW_ADDR(dst), REX_RAW_ADDR(src));
  return true;
}
template <uint32_t N>
[[gnu::always_inline]] static inline bool RexMemsetConst(PPCContext& ctx, uint8_t* base) noexcept {
  const uint32_t dst = ctx.r3.u32;
  if (!rex::ppc::PlainRange<N>(dst)) return false;
  __builtin_memset(REX_RAW_ADDR(dst), int(ctx.r4.u32 & 0xFF), N);
  return true;
}
#define REX_MEMCPY_CONST(n, call) do { if (!RexMemcpyConst<n>(ctx, base)) { call; } } while (0)
#define REX_MEMSET_CONST(n, call) do { if (!RexMemsetConst<n>(ctx, base)) { call; } } while (0)
#endif  // REX_INLINE_MEMCALLS_OFF
#endif  // REX_MEMCPY_CONST
''' + END


# renut-ultimate (2026-12-09, game-code idea 59; docs/game-code-ideas.md): the C runtime's memcpy and memset found by
# their code, so the pass works in every port without its addresses. The XDK's two routines begin with the same 14
# instructions in N&B (82C111C0 / 82C116F0) and Beautiful Katamari (827E6F50 / 827E7A40), their branches the same
# distance from the start; Katamari passed no address, so none of its 335 constant-size calls of 1-64 bytes was inline.
# A function whose first 14 instructions are these (branch targets taken from the function's start) is that routine.
# --memcpy / --memset still take explicit addresses ("auto" adds the ones found; RENUT_MEMCALLS_AUTO=0: only the
# explicit ones, N&B's by default, as before).
SIG_MEMCPY = ['std r3,-8(r1)', 'clrlwi r6,r3,29', 'dcbt r0,r4', 'cmplwi r6,0', 'subfic r6,r6,8', 'beq +0x64',
              'cmplw r5,r6', 'ble +0x80', 'cmplwi r6,4', 'beq +0x50', 'addi r3,r3,-1', 'addi r4,r4,-1',
              'subf r5,r6,r5', 'mtctr r6']
SIG_MEMSET = ['addi r0,r5,1', 'mtctr r0', 'ori r6,r3,0', 'b +0x1c', 'addi r5,r5,-1', 'stb r4,0(r6)', 'addi r6,r6,1',
              'andi. r0,r6,3', 'bdnzf eq,+0x10', 'rlwimi r4,r4,8,16,23', 'rlwinm. r0,r5,28,4,31',
              'rlwimi r4,r4,16,0,15', 'beq+ +0x50', 'mtctr r0']
AUTO = os.environ.get('RENUT_MEMCALLS_AUTO', '1') != '0'
# renut-ultimate (2026-12-09, game-code idea 64): constant sizes up to 256 bytes (rex/ppc/memcalls.h copies 65-256 as
# up to sixteen 16-byte chunks, every load before every store; Beautiful Katamari: 388 calls of 65 bytes or more,
# 52 of them a 256-byte memset). RENUT_MEMCALLS_MAX=64: the limit as before.
MAX_SIZE = max(1, min(256, int(os.environ.get('RENUT_MEMCALLS_MAX', '256'))))
FUNC = re.compile(r'^DEFINE_REX_FUNC\(sub_([0-9A-F]{8})\) \{')
INSN_COMMENT = re.compile(r'^\s*// (\S+)(?: (.*))?$')


def normalised(addr, op, args):
    """An instruction comment with absolute branch targets as offsets from the function's start."""
    def rel(m):
        return '+0x%x' % (int(m.group(0), 16) - addr)
    args = re.sub(r'0x8[0-9a-f]{7}\b', rel, (args or '').strip())
    return (op + ' ' + args).strip()


def find_by_signature(gen):
    """({memcpy addresses}, {memset addresses}) whose first instructions are the C runtime's."""
    found = {'memcpy': set(), 'memset': set()}
    n = len(SIG_MEMCPY)
    for path in sorted(glob.glob(os.path.join(gen, '*_recomp.*.cpp'))):
        addr = None
        seq = []
        for line in open(path, encoding='utf-8'):
            m = FUNC.match(line)
            if m:
                addr, seq = int(m.group(1), 16), []
                continue
            if addr is None or len(seq) >= n:
                continue
            c = INSN_COMMENT.match(line)
            if c:
                seq.append(normalised(addr, c.group(1), c.group(2)))
                if len(seq) == n:
                    if seq == SIG_MEMCPY:
                        found['memcpy'].add('%08X' % addr)
                    elif seq == SIG_MEMSET:
                        found['memset'].add('%08X' % addr)
    return found['memcpy'], found['memset']


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True)
    # renut-ultimate (2026-11-20, port 200; deadpool-nx's 8c90b5ca): each takes a comma-separated list (a game with two
    # memsets: deadpool-nx's 82F88DF0,82D71E58). The defaults are N&B's addresses (banjo-nx's): Katamari has neither,
    # so the pass inlined nothing there until game-code idea 59 ("auto": found by their code).
    ap.add_argument('--memcpy', default='auto,82C111C0')
    ap.add_argument('--memset', default='auto,82C116F0')
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    mc = {x.strip().upper() for x in a.memcpy.split(',') if x.strip() and x.strip().lower() != 'auto'}
    ms = {x.strip().upper() for x in a.memset.split(',') if x.strip() and x.strip().lower() != 'auto'}
    if AUTO and ('auto' in a.memcpy.lower() or 'auto' in a.memset.lower()):
        fc, fs = find_by_signature(a.gen)
        if 'auto' in a.memcpy.lower():
            mc |= fc
        if 'auto' in a.memset.lower():
            ms |= fs
        print('inline_memcalls: by their code: memcpy %s, memset %s' % (', '.join(sorted(fc)) or '-',
                                                                       ', '.join(sorted(fs)) or '-'))
    # port 200 (deadpool-nx's): a call followed on its line by an r1 macro (REX_R1_...();, from the r1 passes) is
    # taken too, the macro kept after the inline form.
    call = re.compile(r'^(\t+)((?:__imp__)?sub_(%s)\(ctx, base\));(\s*REX_R1_\w+\(\);)?$' % '|'.join(sorted(mc | ms)))
    counts = collections.Counter()
    sizes = collections.Counter()
    changed = 0
    for path in sorted(glob.glob(os.path.join(a.gen, '*_recomp.*.cpp'))):
        text = open(path, encoding='utf-8').read()
        lines = text.split('\n')
        known = None
        for i, line in enumerate(lines):
            if line.startswith(('loc_', 'DEFINE_REX_FUNC', '}')):
                known = None
                continue
            m = SET_R5.match(line)
            if m:
                known = int(m.group(1))
                continue
            c = call.match(line)
            if c:
                which = 'memcpy' if c.group(3) in mc else 'memset'
                counts[which + ' calls'] += 1
                if known is not None and 1 <= known <= MAX_SIZE:
                    lines[i] = '%sREX_%s_CONST(%d, %s);%s' % (c.group(1), which.upper(), known, c.group(2),
                                                             c.group(4) or '')
                    counts[which] += 1
                    sizes[(which, known)] += 1
                known = None
                continue
            if known is not None and line.strip() and not line.strip().startswith('//') and WRITES_R5.search(line):
                known = None
        counts['already'] += sum(1 for _ in DONE.finditer(text))
        new = '\n'.join(lines)
        if new != text:
            changed += 1
            if not a.check:
                open(path, 'w', encoding='utf-8', newline='\n').write(new)
    pchs = glob.glob(os.path.join(a.gen, '*_pch.h'))
    if len(pchs) != 1:
        sys.exit('ERROR (post-codegen patch): inline_memcalls: no single *_pch.h in %s' % a.gen)
    text = open(pchs[0], encoding='utf-8').read()
    if MACROS not in text and not a.check:
        anchor = '#define REX_LOAD_U8(x)'
        if MARKER in text:
            start = text.index(MARKER)
            text = text[:start] + text[text.index(END, start) + len(END):]
        # After the load / store macros the helpers use (REX_STORE_U64, REX_RAW_ADDR): before the first function
        # declaration block, i.e. at the end of the pch's macro section.
        anchor2 = '#define REX_MEMORY_SIZE'
        if anchor2 not in text:
            sys.exit('ERROR (post-codegen patch): inline_memcalls: no REX_MEMORY_SIZE in %s' % pchs[0])
        text = text.replace(anchor2, MACROS + anchor2, 1)
        open(pchs[0], 'w', encoding='utf-8', newline='\n').write(text)
    top = ', '.join('%s %d x%d' % (w, n, c) for (w, n), c in sizes.most_common(8))
    print('inline_memcalls%s: %d of %d memcpy and %d of %d memset calls have a constant size of 1-%d bytes and are '
          'inline (%d files; %d already); most common: %s' % (
              ' (check only)' if a.check else '', counts['memcpy'], counts['memcpy calls'], counts['memset'],
              counts['memset calls'], MAX_SIZE, changed, counts['already'], top))


if __name__ == '__main__':
    main()
