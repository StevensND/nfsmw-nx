#!/usr/bin/env python3
"""Port 906: game-code batch 8's 27 universal codegen edits (docs/game-code-ideas.md, ideas 295 to 456) as one post-codegen
step. The last step that touches app/generated: it works on the finished tree (every other step has run), so each edit sees
the text the console-tested tree had.

  python tools/codegen_batch8.py --gen <app/generated folder> [--list] [--only a,b] [--skip a,b]

What it is. The recompiler writes C++ for the Xbox 360 game's PowerPC code; tools/post_codegen.py rewrites it in ~114 steps.
Batch 8 looked for edits of that final text that GCC (AArch64, -O3) compiles into less code and wrote each as a text edit
(a name and a number, i310 ...); a predictor (every hot unit compiled with the edit) kept the ones that did not slow the main
thread or the draw thread down, and a Switch build of the 27 kept ones ran on the console (Beautiful Katamari: main thread
-1.4 %, job thread -1.5 %, render thread -2.0 % against the same tree without them). This file is those 27 edits, ported
from the batch's scratch scripts unchanged in effect: on the console-tested tree the output is byte for byte what the
scripts made (tools/tests/codegen_batch8_test.py checks that when the tree is at hand).

The edits (the order is the tested one; each is named by its idea number):

  i310  stack accesses with a negative displacement share the base add (REX_R1, REX_ADDR_D in the pch)
  i319  displacement-0 loads and stores nothing else addresses nearby take the plain register-indexed form
  i295  a load of bytes the same straight stretch just stored is made from the stored values (the A57 cannot forward it)
  i297  a group's store card at the base register's page (card P covers P + 1)
  i348  two stfs with plain arithmetic between them as one 8-byte store
  i349  fmadds's exact-single test as float compares
  i350  constant word shuffles 27, 17, 51, 84 as two permutes
  i351  constant word shuffles 73, 158, 203, 199, 141, 120 as two permutes
  i352  a two-lane blend as two lane copies
  i353  the three-lane dot product's mask as a lane insert
  i354  vperm by an lvsl control: no AND with 0x1F
  i355  lvx, lvx, lvsl, vperm of one address as one unaligned load
  i356  the byte reversal of a vector load as REV64 + EXT closed to the combiner
  i358  the XDK memcpy's unaligned copy loop: the vperm as an unaligned load
  i359  the vec3 load (lvlx, lvrx, vsldoi, vor) as one unaligned load
  i361  vslh / vsrah after the generator's own mask: no clamp
  i362  vslb after the generator's own mask: no clamp
  i380  the indirect-call site words keep the target in the low half
  i381  RexSiteAnchor on a page of its own, the function address by one adrp
  i382  RexCallTarget as a function that only looks up and jumps (the miss path is its own)
  i384  the calls through a pointer with no site word share RexCallTarget
  i412  one card statement for the stores a branch exit or a pointer bump cut in two
  i414  two to four trail visits of a stretch in one asm
  i451  x == 0 / x != 0: probability .5 on the goto
  i449  the branch after a floating compare: probability .7
  i454  the compare-and-swap retry: probability .05 / .95
  i456  the promoted-call chain's later arms [[unlikely]]

Switches (the repository's convention: an environment variable per step, 0 turns it off; a list names the parts, as
RENUT_LATE_FORMS does):

  RENUT_CODEGEN_BATCH8=0                  the whole step off (nothing is changed)
  RENUT_CODEGEN_BATCH8=i310,i412,...      only these edits (default: all 27)
  RENUT_CODEGEN_BATCH8_OFF=i414,i295      these edits off, the others on (a number, 'i414' or the full name)

With an edit off, the output is what the other edits give: each edit reads the text the earlier ones left and adapts
where two touch the same lines (i382 reads whether i380 ran). Every edit is exact (the idea's note says why, next to it
below); none needs a source file: the macros they use are appended to the pch here, and every other name they use the
tree has already.

Run twice on its own output it changes nothing: a rewritten shape is not matched again and every pch addition has its
marker. An edit whose pch anchor is not there, or whose pch cannot be read, is reported and skipped whole (the sites are
not touched without their macros); an edit that fails on a file is taken back as a whole. Nothing is written to disk until
every edit has run, and then only the files whose text changed.

The step does not take its own work back out (no --restore): post_codegen.py runs it on a tree the code generator has just
written (the PC build re-runs the generator before every post_codegen run).
"""
import argparse
import glob
import hashlib
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from named_functions import Copies  # noqa: E402

# ---------------------------------------------------------------------------------------------------------------------------
# The tree: every file read once, every edit works on the text in memory, the changed files written at the end
# ---------------------------------------------------------------------------------------------------------------------------


def _universal(raw):
    """What open(path, encoding='utf-8').read() (text mode) makes of a file's characters."""
    return raw.replace('\r\n', '\n').replace('\r', '\n')


def find_pch(gen):
    """The generated header: <project>_pch.h, the project named by the first <project>_recomp.N.cpp (post_codegen.gen_file's
    rule); renut_pch.h when there is none."""
    if os.path.isdir(gen):
        for name in sorted(os.listdir(gen)):
            m = re.fullmatch(r'(\w+)_recomp\.\d+\.cpp', name)
            if m:
                return os.path.join(gen, m.group(1) + '_pch.h')
    return os.path.join(gen, 'renut_pch.h')


class Tree:
    """app/generated as text. raw() is a file's characters as they are, text() is what a text-mode read gives (the
    batch's edits read both ways: the card and trail edits keep a file's line ends, the others read as text and write
    LF). put() replaces a file; flush() writes the files whose text is not the one read."""

    def __init__(self, gen):
        self.gen = os.path.abspath(gen)
        self.pch = find_pch(self.gen)
        self._orig = {}
        self._cur = {}
        self._journal = None
        self._names = Copies(self.gen)  # the edits know a function by sub_<address>: a hot copy is in memory with the addresses, on disk with the names

    def hot(self, pattern):
        """The hot copies' files, in the order the batch's scripts walked them."""
        return sorted(glob.glob(os.path.join(self.gen, 'hot', pattern)))

    def has_pch(self):
        return os.path.isfile(self.pch)

    def raw(self, path):
        if path not in self._cur:
            with open(path, encoding='utf-8', newline='') as f:
                s = f.read()
            if os.path.basename(os.path.dirname(path)) == 'hot':
                s = self._names.by_address(s.encode('utf-8')).decode('utf-8')
            self._orig[path] = s
            self._cur[path] = s
        return self._cur[path]

    def text(self, path):
        return _universal(self.raw(path))

    def put(self, path, s):
        old = self.raw(path)
        if s == old:
            return
        if self._journal is not None and path not in self._journal:
            self._journal[path] = old
        self._cur[path] = s

    def begin(self):
        self._journal = {}

    def commit(self):
        self._journal = None

    def rollback(self):
        for path, old in (self._journal or {}).items():
            self._cur[path] = old
        self._journal = None

    def on_disk(self, path):
        """The file's text as flush() writes it."""
        return self._names.by_name(self.raw(path).encode('utf-8'))

    def flush(self):
        n = 0
        for path, s in self._cur.items():
            if s != self._orig[path]:
                with open(path, 'wb') as f:
                    f.write(self.on_disk(path))
                n += 1
        return n


def pch_add(t, marker, block):
    """Append a block of macros to the pch once (the marker comment identifies it)."""
    s = t.text(t.pch)
    if marker in s:
        return
    if not s.endswith('\n'):
        s += '\n'
    t.put(t.pch, s + marker + '\n' + block.strip('\n') + '\n// end of ' + marker.lstrip('/ ') + '\n')


# Port 987 (spacemarine-nx's pull request 4, BanhMi93P; reworked): REX_LOAD_UNALIGNED, which ideas 355, 358 and 359 write,
# comes from tools/vec_unaligned_loads.py, which leaves it out when it is off (RENUT_VEC_UNALIGNED=0): Space Marine's build
# then failed where idea 355 matched. The same definition here, when one of them wrote it and the pch lacks it: token for token
# the same as that tool's (a second identical #define is no error and no warning), with its PC view-border handling
# (rex::ppc::LoadBlockUnaligned), under #ifndef. RENUT_BATCH8_LOAD_UNALIGNED=0: not added, as before.
_M_LU = "// batch 8: REX_LOAD_UNALIGNED (tools/vec_unaligned_loads.py's own, when that tool did not define it)"
_B_LU = """#include <rex/ppc/vec_unaligned_loads.h>
#ifndef REX_LOAD_UNALIGNED
#define REX_LOAD_UNALIGNED(ea) REX_BSWAP128(rex::ppc::LoadBlockUnaligned(base, (u32)(ea)))
#endif"""


def need_load_unaligned(t, n):
    # only when the pch has no definition: with tools/vec_unaligned_loads.py on (the base's default) the pch is unchanged
    if n and os.environ.get('RENUT_BATCH8_LOAD_UNALIGNED', '1') != '0' and '#define REX_LOAD_UNALIGNED' not in t.text(t.pch):
        pch_add(t, _M_LU, _B_LU)
    return n


def each_hot(t, pattern, fn):
    """fn(text) -> (new text, places) on each hot file; the file is written when it has places and the text changed.
    Returns the places of the files that were written."""
    n = 0
    for p in t.hot(pattern):
        s = t.text(p)
        new, k = fn(s)
        if k and new != s:
            n += k
            t.put(p, new)
    return n


def each_hot_lines(t, pattern, fn):
    """fn(lines) -> (new lines, places) on the file as a list of lines."""
    def g(s):
        out, k = fn(s.split('\n'))
        return '\n'.join(out), k
    return each_hot(t, pattern, g)


# ---------------------------------------------------------------------------------------------------------------------------
# The registry: the edits in the order of the console-tested set, each with its number
# ---------------------------------------------------------------------------------------------------------------------------
EDITS = []   # [(number, name, one line, function(tree) -> places)]


def edit(number, name, line):
    def deco(fn):
        EDITS.append((number, name, line, fn))
        return fn
    return deco


def log(msg):
    print('codegen_batch8: ' + msg, flush=True)


# ===========================================================================================================================
# i310: the stack pointer's negative displacements share the base add
# ===========================================================================================================================
# REX_ADDR_D(r, d) was `(u32)(r + d)` computed by its own `sub` for a negative d, and an asm barrier on base + zext(r) for the
# others. For r1 a negative d is as good as a positive one: REX_STACK_RANGE tells the compiler r1 lies in [0x10000,
# 0x7F000000), so r1 + d with |d| < 0x8000 never wraps and base + zext(r1) + d is the address of (u32)(r1 + d). The pch's
# REX_ADDR_D learns a wrapper type for r1 (RexR1U32) that takes the shared form; the sites with `l_r1.u32, -N` hand it over.
# Prologue saves, the back chain, the LR slot and the XDK helpers' slots: 32,071 sites in Katamari's tree. Predictor: main
# -0.27 %, draw -0.94 % (-0.023 ms, -0.074 ms a frame).
_I310_OLD = ('#define REX_ADDR_D(r, d) ((int64_t)(d) < 0 ? base + (uint64_t)(u32)((u32)(r) + (u32)(int32_t)(d)) \\\n'
             '    : ({ auto rex_p_ = base + (uint64_t)(u32)(r); __asm__("" : "+r"(rex_p_)); rex_p_ + (int64_t)(d); }))')
_I310_NEW = ('struct RexR1U32 { u32 v; constexpr explicit operator u32() const noexcept { return v; } };  // batch 8, idea 310: r1 as a base\n'
             'template <class T> inline constexpr bool rex_is_r1_v = std::is_same_v<std::remove_cvref_t<T>, RexR1U32>;\n'
             '#define REX_R1(x) (RexR1U32{(u32)(x)})\n'
             '#define REX_ADDR_D(r, d) (((int64_t)(d) < 0 && !rex_is_r1_v<decltype(r)>) ? base + (uint64_t)(u32)((u32)(r) + (u32)(int32_t)(d)) \\\n'
             '    : ({ auto rex_p_ = base + (uint64_t)(u32)(r); __asm__("" : "+r"(rex_p_)); rex_p_ + (int64_t)(d); }))')
# The PC's and the Mac's branch of the pch (REX_PLATFORM_WIN32 || REX_PLATFORM_MAC && REX_ARCH_ARM64) builds D-form addresses as
# (u32)(r) + d and has no REX_ADDR_D: REX_R1 there is the plain u32, the same address (pgr3-nx, 2026-12-18: without it every PC
# build of a regenerated tree stopped at "use of undeclared identifier 'REX_R1'"). The Switch's code is unchanged.
_I310_WIN_ANCHOR = '#define REX_LOAD_D_U8(r, d) REX_LOAD_U8((u32)(r) + (d))\n'
_I310_WIN_DEF = '#define REX_R1(x) ((u32)(x))  // batch 8, idea 310: the PC\'s form (no shared base here)\n'
_I310_SITE = re.compile(r'\b(REX_LOAD_D_[A-Z0-9_]+|BANJO_HOT_STORE_D_[A-Z0-9_]+|REX_STORE_D_[A-Z0-9_]+|REX_STACK_VEC)\(l_r1\.u32, (-\d+)(?=[,)])')


@edit(310, 'i310_r1_neg_shared', 'stack accesses with a negative displacement share the base add')
def i310_r1_neg_shared(t):
    if not t.has_pch():
        log('i310: no pch, skipped')
        return 0
    s = t.text(t.pch)
    if 'RexR1U32' not in s:
        if _I310_OLD not in s:
            log('i310: REX_ADDR_D not found in the pch, skipped')
            return 0
        s = s.replace(_I310_OLD, _I310_NEW, 1)
        t.put(t.pch, s)
    if _I310_WIN_DEF not in s and _I310_WIN_ANCHOR in s:
        t.put(t.pch, s.replace(_I310_WIN_ANCHOR, _I310_WIN_DEF + _I310_WIN_ANCHOR, 1))

    def sites(s):
        cnt = [0]

        def repl(m):
            d = int(m.group(2))
            if d < -0x8000:
                return m.group(0)
            cnt[0] += 1
            return '%s(REX_R1(l_r1.u32), %d' % (m.group(1), d)
        return _I310_SITE.sub(repl, s), cnt[0]
    total = 0
    for p in t.hot('n_*.h'):
        s = t.text(p)
        new, c = sites(s)
        if new != s:
            t.put(p, new)
        total += c
    return total


# ===========================================================================================================================
# i319: displacement-0 accesses take the plain register-indexed form
# ===========================================================================================================================
# REX_ADDR_D ties base + zext(r) to a register by an empty asm so that neighbouring accesses of one register share one add;
# for a lone displacement-0 access that is `add x, x20, w; ldr w, [x]` where the plain form is the one `ldr w, [x20, w, uxtw]`.
# A displacement-0 access (loads and stores of 1, 2, 4, 8 bytes, the carded stores too) is rewritten to the plain macro (the
# same address (u32)r) where no access with a nonzero displacement through the same register follows or precedes it before
# the register is written or handed over. Predictor: main -0.03 %, draw -0.28 %.
_F_DEF = re.compile(r'^(?:\[\[gnu::[^\]]*\]\] )*(?:BANJO_HOT_ROOT_SPEC )?(?:static )?(?:inline )?void f_sub_[0-9A-F]+\(.*\{\s*$')
_Z_NAMES = ['REX_LOAD_D_U8', 'REX_LOAD_D_U16', 'REX_LOAD_D_U32', 'REX_LOAD_D_U64',
            'BANJO_HOT_STORE_D_U8', 'BANJO_HOT_STORE_D_U16', 'BANJO_HOT_STORE_D_U32', 'BANJO_HOT_STORE_D_U64',
            'BANJO_HOT_STORE_D_U8_C', 'BANJO_HOT_STORE_D_U16_C', 'BANJO_HOT_STORE_D_U32_C', 'BANJO_HOT_STORE_D_U64_C']
_Z_PLAIN = {n: n.replace('_D_', '_', 1) for n in _Z_NAMES}
_Z_ALT = '|'.join(sorted(_Z_NAMES, key=len, reverse=True))
_Z_ANY = re.compile(r'\b(?:REX_LOAD_D_[A-Z0-9_]+|BANJO_HOT_STORE_D_[A-Z0-9_]+|REX_STORE_D_[A-Z0-9_]+)\(([A-Za-z_]\w*)\.u32, (-?\d+)(?=[,)])')
_Z_SITE = re.compile(r'\b(' + _Z_ALT + r')\(([A-Za-z_]\w*)\.u32, 0(?:, (?=\S)|(?=\)))')


def _f_bodies(lines):
    """(first line index, closing-brace index) of every f_sub_X body (the machine copies' Fast/Logged template functions)."""
    i = 0
    n = len(lines)
    while i < n:
        if _F_DEF.match(lines[i]):
            j = i + 1
            while j < n and lines[j] != '}':
                j += 1
            yield i, j
            i = j
        i += 1


def _zero_disp_text(text):
    L = text.split('\n')
    cnt = 0
    for i, j in list(_f_bodies(L)):
        body = range(i + 1, j)
        nzlines = {}   # register -> the lines of its accesses with a nonzero displacement
        for k in body:
            for m in _Z_ANY.finditer(L[k]):
                if int(m.group(2)) != 0:
                    nzlines.setdefault(m.group(1), []).append(k)
        cache = {}

        def bnds(reg):
            """The lines that write the register or hand it over (a boundary: two accesses on either side do not share)."""
            if reg in cache:
                return cache[reg]
            b = []
            wre = re.compile(r'^\t+' + re.escape(reg) + r'\.\w+ = |(?<![\w.])' + re.escape(reg) + r' = |--' + re.escape(reg) + r'\.|\+\+' + re.escape(reg) + r'\.')
            mre = re.compile(r'(?<![\w.])' + re.escape(reg) + r'(?![\w.])')
            for k in body:
                ln = L[k]
                if wre.search(ln) or mre.search(ln):
                    b.append(k)
            cache[reg] = sorted(b)
            return cache[reg]

        def seg(reg, k):
            return sum(1 for x in bnds(reg) if x < k)
        for k in body:
            ln = L[k]
            if '_D_' not in ln:
                continue

            def repl(m, k=k):
                name, reg = m.group(1), m.group(2)
                s0 = seg(reg, k)
                for kk in nzlines.get(reg, []):
                    if seg(reg, kk) == s0:
                        return m.group(0)
                return _Z_PLAIN[name] + '(' + reg + '.u32' + (', ' if m.group(0).endswith(', ') else '')
            new = _Z_SITE.sub(repl, ln)
            if new != ln:
                L[k] = new
                cnt += 1
    return '\n'.join(L), cnt


@edit(319, 'i319_zero_disp_plain', 'displacement-0 accesses of a register nothing else addresses nearby: the plain form')
def i319_zero_disp_plain(t):
    total = 0
    for p in t.hot('n_*.h'):
        s = t.text(p)
        new, c = _zero_disp_text(s)
        if new != s:
            t.put(p, new)
        total += c
    return total


# ===========================================================================================================================
# i295: a load made of the stores the straight stretch just made
# ===========================================================================================================================
# The A57 cannot forward a store to a load of another size (a word or a halfword read out of a doubleword just stored; a
# doubleword read after two word stores or after a halfword patch): the load waits until the stores have left the store
# buffer, and GCC leaves such loads alone. In a straight stretch (no label, call, other store, vector store, atomic or write of
# the base register between) the load takes its bytes from the latest store that covers each of them, the stored values
# captured at the stores (`(u32)(rex_c2 = (u64)(u32)(v))`) so the registers may change in between. The stores stay. Exact:
# the bytes are the ones the load reads (checked on 23,000 random layouts of 1-5 stores of 1, 2, 4 and 8 bytes against a byte
# model, `_compose`). A load the very same store covers whole is left to GCC (it forwards those). 93 sites in Katamari's
# tree (the XDK's copysign, frexp, ldexp: 827DC8E0 is 1.5 % of the main thread). Predictor: neutral (-0.00 %).
_A_FUNC_START = re.compile(r'^(?:(?:\[\[[\w:, ]+\]\]|BANJO_HOT_ROOT_SPEC) )?static (?:inline )?void f_sub_[0-9A-F]+\(.*\{\s*$')
_A_REGX = r'(?:ctx\.)?(?:l_|ll_)?r\d+'
_A_BREAK = re.compile(r'^\s*\w+:\s*$|\bgoto\b|\breturn\b|\bf_sub_|\bo_sub_|REX_CALL|s\.Open\(|Native\(|REX_LOOP_|\{|\}|REX_GUEST_CAS|'
                      r'REX_INTERLOCKED|REX_PROMOTED|REX_TINY|sub_[0-9A-F]{8}|REX_DCBZ|REX_FUNC_PROLOGUE')
_A_NEUTRAL = re.compile(r'^\s*(if \(s\.Stopped\(\)\) return;|s\.Hit\(\d+\);|//.*)?\s*$')
_A_W = {'U8': 1, 'U16': 2, 'U32': 4, 'U64': 8, 'F32BE': 4, 'F64BE': 8, 'F32': 4, 'F64': 8}
_A_SST = re.compile(r'^(\s*)BANJO_HOT_STORE_D_(U8|U16|U32|U64|F32BE|F64BE)(_C)?\((%s)\.u32, (-?\d+), (.*)\);\s*(//.*)?$' % _A_REGX)
_A_SLD = re.compile(r'REX_LOAD_D_(U8|U16|U32|U64|F32|F64)\((%s)\.u32, (-?\d+)\)' % _A_REGX)   # (the _R reloads of a copy's epilogue stay as they are)
_A_SSIMPLE = re.compile(r'^(?:(?:ctx\.)?(?:l_|ll_)?(?:r|f|fb)\d+|temp)\.(?:u8|u16|u32|u64|f64)$|^(?:0x[0-9A-Fa-f]+u?|\d+)$')
_A_ANYSTORE = re.compile(r'STORE|Note\(|simde_mm_store|REX_STVL|REX_STVR|REX_DCBZ|memcpy|memset|REX_MM_|CAS|INTERLOCKED')


def _compose(pcs, lo, width):
    """pcs: [(off, w, capture variable or None)] in program order; the load's big-endian value as an expression, or None"""
    owner = [None] * width
    for idx in range(len(pcs) - 1, -1, -1):
        off, w, cap = pcs[idx]
        for j in range(width):
            if owner[j] is None and off <= lo + j < off + w:
                owner[j] = idx
    if any(o is None for o in owner):
        return None
    terms = []
    j = 0
    while j < width:
        idx = owner[j]
        j1 = j
        while j1 < width and owner[j1] == idx:
            j1 += 1
        off, w, cap = pcs[idx]
        if cap is None:
            return None
        i0 = lo + j - off
        i1 = lo + j1 - off
        sh = 8 * (w - i1)
        nbits = 8 * (i1 - i0)
        part = '(%s)' % cap
        if sh:
            part = '(%s >> %d)' % (part, sh)
        if nbits < 64:
            part = '(%s & 0x%Xull)' % (part, (1 << nbits) - 1)
        out_sh = 8 * (width - j1)
        terms.append('(%s << %d)' % (part, out_sh) if out_sh else part)
        j = j1
    return ' | '.join(terms)


@edit(295, 'i295_fwd_all', 'a load of bytes the stretch just stored is made from the stored values')
def i295_fwd_all(t):
    n = [0]
    for p in t.hot('*.h'):
        s = t.text(p)
        if 'f_sub_' not in s:
            continue
        L = s.split('\n')
        out = []
        i = 0
        ch = False
        while i < len(L):
            if not _A_FUNC_START.match(L[i]):
                out.append(L[i])
                i += 1
                continue
            j = i + 1
            while j < len(L) and L[j] != '}':
                j += 1
            B = L[i + 1:j]
            pieces = {}    # base register -> the stores of the stretch, newest last
            nb = []
            c0 = 1 + max([int(x) for l in B for x in re.findall(r'^\s*\[\[maybe_unused\]\] u64 rex_c(\d+);', l)] or [-1])
            ncap = [c0]
            for l in B:
                if _A_NEUTRAL.match(l):
                    nb.append(l)
                    continue
                if _A_BREAK.search(l) and not re.match(r'^\s*if \(s\.Stopped', l):
                    pieces = {}
                    nb.append(l)
                    continue

                def repl(m):
                    kind, base, off = m.group(1), m.group(2), int(m.group(3))
                    if base not in pieces:
                        return m.group(0)
                    wd = _A_W[kind]
                    lst = pieces[base]
                    owner = [None] * wd
                    for idx in range(len(lst) - 1, -1, -1):
                        for jj in range(wd):
                            if owner[jj] is None and lst[idx]['off'] <= off + jj < lst[idx]['off'] + lst[idx]['w']:
                                owner[jj] = idx
                    if any(o is None for o in owner):
                        return m.group(0)
                    used = sorted(set(owner))
                    if any(lst[u]['val'] is None for u in used):
                        return m.group(0)
                    if len(used) == 1 and lst[used[0]]['off'] == off and lst[used[0]]['w'] == wd:
                        return m.group(0)   # the same store, whole: GCC forwards these
                    for u in used:
                        q = lst[u]
                        if q['cap'] is None:
                            q['cap'] = 'rex_c%d' % ncap[0]
                            ncap[0] += 1
                            k = q['kind']
                            v = q['val']
                            mm = _A_SST.match(nb[q['line']])
                            if k == 'F64BE':
                                newv = 'std::bit_cast<double>(%s = std::bit_cast<u64>((double)(%s)))' % (q['cap'], v)
                            elif k == 'F32BE':
                                newv = 'std::bit_cast<float>((u32)(%s = (u64)std::bit_cast<u32>(float(%s))))' % (q['cap'], v)
                            else:
                                ct = {'U8': 'u8', 'U16': 'u16', 'U32': 'u32', 'U64': 'u64'}[k]
                                newv = '(%s)(%s = (u64)(%s)(%s))' % (ct, q['cap'], ct, v)
                            nb[q['line']] = '%sBANJO_HOT_STORE_D_%s%s(%s.u32, %d, %s);%s' % (mm.group(1), k, mm.group(3) or '', q['base'], q['off'], newv, (' ' + mm.group(7)) if mm.group(7) else '')
                    res = _compose([(q['off'], q['w'], q['cap'] if u in used else None) for u, q in enumerate(lst)], off, wd)
                    if not res:
                        return m.group(0)
                    n[0] += 1
                    if kind == 'F32':
                        return 'std::bit_cast<float>((u32)(%s))' % res
                    if kind == 'F64':
                        return 'std::bit_cast<double>((u64)(%s))' % res
                    return '((u%d)(%s))' % (wd * 8, res)
                l2 = _A_SLD.sub(repl, l)
                st = _A_SST.match(l2)
                if st:
                    ind, kind, card, base, off, val, tail = st.groups()
                    v = val.strip()
                    lst = pieces.setdefault(base, [])
                    lst.append({'off': int(off), 'w': _A_W[kind], 'kind': kind, 'base': base, 'val': v if _A_SSIMPLE.match(v) else None, 'cap': None, 'line': len(nb)})
                    if len(lst) > 12:
                        del lst[0]
                    nb.append(l2)
                    continue
                if _A_ANYSTORE.search(l2):
                    pieces = {}
                    nb.append(l2)
                    continue
                mw = re.match(r'^\s*((?:ctx\.)?(?:l_|ll_)?(?:r|f|fb)\d+|temp|ea)\.?\w* = ', l2)
                if mw:
                    w_ = mw.group(1)
                    for b in list(pieces):
                        if b == w_ or b.split('.u32')[0] == w_:
                            pieces.pop(b)
                elif re.search(r'(?<![\w.])(?:ctx\.)?(?:l_|ll_)?(?:r|f|fb)\d+\b(?!\.)', l2) or re.search(r'REX_LR_READ|REX_LOOP|REX_STACK_RANGE', l2):
                    pieces = {}
                nb.append(l2)
            if nb != B:
                ch = True
            out.append(L[i])
            out.extend('\t[[maybe_unused]] u64 rex_c%d;' % k for k in range(c0, ncap[0]))
            out.extend(nb)
            i = j
        if ch:
            t.put(p, '\n'.join(out))
    return n[0]


# ===========================================================================================================================
# i297: a group's card at the base register's page
# ===========================================================================================================================
# card_groups.py ends a group of stores to one base register with `REX_CARD((u32)(r.u32) + (u32)(dmin));`. A store at
# r + d with 0 < d and d + size <= 4096 lies in page(r) or page(r) + 1, and card P covers P + 1 (game-code idea 15:
# render/draw.cpp's PagesCleanImpl reads a range's cards from the page before its first), so when the group's uncarded
# stores all lie within the first 4096 bytes above the register the card is `REX_CARD((u32)(r.u32));`: no add of d in front
# of the card's page shift. 2,923 group cards in Katamari's tree. Predictor: neutral (+0.00 % main, -0.02 % draw).
_A_CW = {'U8': 1, 'U16': 2, 'U32': 4, 'U64': 8, 'F32BE': 4, 'F64BE': 8, 'F32ANY': 4}
_A_STC = re.compile(r'^\s*BANJO_HOT_STORE_D_(U8|U16|U32|U64|F32BE|F64BE|F32ANY)_C\((%s)\.u32, (\d+), ' % _A_REGX)
_A_STU = re.compile(r'^\s*BANJO_HOT_STORE_D_(U8|U16|U32|U64|F32BE|F64BE|F32ANY)\((%s)\.u32, (\d+), ' % _A_REGX)
_A_CARD = re.compile(r'^(\s*)REX_CARD\(\(u32\)\((%s)\.u32\) \+ \(u32\)\((\d+)\)\);\s*$' % _A_REGX)


@edit(297, 'i297_card_base_groups', "a group's store card at the base register's page")
def i297_card_base_groups(t):
    ng = 0
    for p in t.hot('*.h'):
        s = t.text(p)
        if 'f_sub_' not in s:
            continue
        L = s.split('\n')
        i = 0
        ch = False
        while i < len(L):
            if not _A_FUNC_START.match(L[i]):
                i += 1
                continue
            j = i + 1
            while j < len(L) and L[j] != '}':
                j += 1
            ends = {}   # register -> the highest d + size of the group's uncarded stores since the last break
            for k in range(i + 1, j):
                l = L[k]
                if _A_BREAK.search(l) and not re.match(r'^\s*if \(s\.Stopped', l):
                    ends = {}
                    continue
                if _A_STC.match(l):
                    continue
                m = _A_STU.match(l)
                if m:
                    r = m.group(2)
                    ends[r] = max(ends.get(r, 0), int(m.group(3)) + _A_CW[m.group(1)])
                    continue
                m = _A_CARD.match(l)
                if m:
                    r = m.group(2)
                    d = int(m.group(3))
                    top = ends.get(r)
                    if top is not None and d > 0 and top <= 4096:
                        L[k] = '%sREX_CARD((u32)(%s.u32));' % (m.group(1), r)
                        ng += 1
                        ch = True
                    continue
                mw = re.match(r'^\s*((?:ctx\.)?(?:l_|ll_)?r\d+)\.\w+ = ', l)
                if mw:
                    ends.pop(mw.group(1), None)
            i = j
        if ch:
            t.put(p, '\n'.join(L))
    return ng


# ===========================================================================================================================
# Floating point and vector code (ideas 348 to 362): the forms GCC compiles into more instructions than they need
# ===========================================================================================================================
# a label, a call, a goto or a return ends the straight code the scans below look at
_C_STOP = re.compile(r'^loc_\w+:|\{ ctx\.|\{ if \(s\.Open|f_sub_\w+\(|o_sub_\w+\(|REX_CALL|REX_PROMOTED|Native\(|__imp|goto |return;|REX_MEMCPY|REX_MEMSET')
# the same for scans that only need the stretch to be one path: a conditional goto out of it is fine, a label, a call or a memory write is not
_C_STOP2 = re.compile(r'^loc_\w+:|\{ ctx\.|\{ if \(s\.Open|f_sub_\w+\(|o_sub_\w+\(|REX_CALL|REX_PROMOTED|Native\(|__imp|REX_MEMCPY|REX_MEMSET|BANJO_HOT_STORE|REX_STORE|REX_STVL|REX_STVR|REX_DCBZ|REX_SKIP_COPY|REX_INTERLOCKED|REX_GUEST_CAS|simde_mm_store\w*\(\(simde__m128i\*\)REX_(?:RAW_ADDR|STACK_VEC)|simde_mm_storeu|s\.Note|REX_SD\(')
_C_QUIET = re.compile(r'^\s*(?:s\.Hit\(\d+\);|if \(s\.Stopped\(\)\) return;|REX_FLUSH_KNOWN_(?:OFF|ON)\(\);|REX_FLUSH_HOIST_KNOWN_(?:OFF|ON)\(\);|ctx\.fpscr\.\w+\(\);|REX_LOOP_BARRIER\w*\(\);|REX_CHAIN_STORE\(.*\);)\s*$')


# --- i348: two single stores (stfs, stfs) with arithmetic between them as one 8-byte store -------------------------------
# GCC cannot pair two `fcvt s; rev32; str s` with plain arithmetic between them (its stores may alias). One store of both
# singles at the second's place: `uzp1; rev32 v.8b; str d`. Taken where 1 to 7 statements stand between (no load, store, call,
# label, no write of the first value or of the base register); the first store becomes a comment line. Exact: both values
# are in hand at the second store's place, the bytes written are the same, the two stores are one 8-byte store of the same
# addresses (nothing between reads or writes guest memory). 789 pairs in Katamari's tree. Predictor: neutral.
_M348 = '// batch 8 idea 348: two adjacent stfs as one store'
_B348 = r"""
#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(REX_FLOAT_LOADS_INTEGER)
// `fcvt s; fcvt s; uzp1; rev32 v.8b; str d`: both singles swapped in the vector unit and stored at once.
[[gnu::always_inline]] static inline void RexStoreF2(void* p, float lo, float hi) noexcept {
  const float32x2_t v = {lo, hi};
  vst1_u8((uint8_t*)p, vrev32_u8(vreinterpret_u8_f32(v)));
}
#define BANJO_HOT_STORE_D_F32X2BE(r, d, flo, fhi) \
  (s.Note((u32)(r) + (u32)(d), 8) ? (void)RexStoreF2(REX_ADDR_D(r, d), float(flo), float(fhi)) : (void)0)
#else
#define BANJO_HOT_STORE_D_F32X2BE(r, d, flo, fhi) (BANJO_HOT_STORE_D_F32BE(r, d, flo), BANJO_HOT_STORE_D_F32BE(r, (d) + 4, fhi))
#endif
"""
_C_STFS = re.compile(r'^(\s*)BANJO_HOT_STORE_D_F32BE\(([\w.]+\.u32), (-?\d+), ((?:l_|ctx\.)?f\d+\.f64)\);(\s*//.*)?$')


@edit(348, 'i348_stfs_pair_near', 'two stfs with arithmetic between them as one 8-byte store')
def i348_stfs_pair_near(t):
    window, min_gap = 8, 3

    def fn(lines):
        out = list(lines)
        k = 0
        i = 0
        n = len(lines)
        while i < n:
            m = _C_STFS.match(lines[i])
            if not m:
                i += 1
                continue
            ind, r, o1, f1 = m.group(1), m.group(2), int(m.group(3)), m.group(4)
            base = r.split('.u32')[0]
            j = i + 1
            found = None
            while j < n and j - i <= window:
                lj = lines[j]
                m2 = _C_STFS.match(lj)
                if m2:
                    if m2.group(2) == r and abs(int(m2.group(3)) - o1) == 4:
                        found = (j, m2)
                    break
                if lj.strip() == 'if (s.Stopped()) return;':
                    j += 1
                    continue
                if _C_STOP.search(lj) or re.search(r'BANJO_HOT_STORE|REX_STORE|REX_STVL|REX_STVR|REX_CARD|REX_DCBZ|REX_SKIP_COPY|simde_mm_store|REX_LOAD|REX_RO|REX_SD\(|ea = |s\.Note|REX_PF_|REX_PREFETCH', lj):
                    break
                j += 1
            if not found or found[0] - i < min_gap:
                i += 1
                continue
            j, m2 = found
            o2, f2 = int(m2.group(3)), m2.group(4)
            f1w = re.escape(f1.split('.f64')[0])
            ok = True
            for tx in lines[i + 1:j]:
                if re.search(r'(?<![\w.])' + f1w + r'\.(?:f64|s64|u64|u32)\s*=[^=]', tx) or re.search(r'(?<![\w.])' + re.escape(base) + r'\.(?:u64|s64|u32|s32|u16|u8|f64)\s*=[^=]', tx) or re.search(r'(?<![\w.])' + f1w + r'\b', tx) and not _C_QUIET.match(tx) and 'Stopped' not in tx:
                    ok = False
                    break
            if not ok:
                i += 1
                continue
            lo, flo, fhi = (o1, f1, f2) if o1 < o2 else (o2, f2, f1)
            # the pair goes where the second store stood (both values are in hand there); the first becomes a comment
            out[i] = '%s// (the stfs of %s at %d is in the pair below)' % (ind, f1, o1)
            out[j] = '%sBANJO_HOT_STORE_D_F32X2BE(%s, %d, %s, %s);  // stfs pair (idea 348)' % (m2.group(1), r, lo, flo, fhi)
            k += 1
            i = j + 1
        return out, k
    n = each_hot_lines(t, '*.h', fn)
    if n:
        pch_add(t, _M348, _B348)
    return n


# --- i349: fmadds on operands that are not proven singles: the single-ness test by float compare -------------------------
# rex::ppc::FmaddsSingle tests that its three operands are exactly singles with six moves to the general registers and a
# CMP / CCMP chain on the bits. `double(float(x)) == x` as FCMP / FCCMP / FCCMP is the same test for every x but a NaN: a
# quiet single NaN passed the bit test and now takes the double form, which gives the same bits (the NaN operand comes out
# unchanged either way). Off with REX_FMADDS_DOUBLE_ROUNDING, REX_SSASR_SINGLE_LOOSE, REX_NX_CENSUS_ON or REX_FMADDS_BIT_TEST
# (the macro keeps the old form there). 650 sites. Predictor: -0.04 % main.
_I349_OLD = '#define REX_FMADDS(a, b, c) rex::ppc::FmaddsSingle((a), (b), (c))'
_I349_NEW = r"""#if !defined(REX_FMADDS_DOUBLE_ROUNDING) && !defined(REX_SSASR_SINGLE_LOOSE) && !defined(REX_NX_CENSUS_ON) && !defined(REX_FMADDS_BIT_TEST)
// batch 8 idea 349: rex::ppc::FmaddsSingle with the exact-single test as float compares (fcmp, fccmp, fccmp) instead of six
// moves to the general registers and bit compares; the branch is the same for every operand but a NaN, and a NaN gives the
// same result on either path (the NaN operand, made quiet and unchanged, by the fused form in float or in double).
[[gnu::always_inline]] static inline double RexFmaddsFcmp(double a, double b, double c) {
  const float fa = float(a), fb = float(b), fc = float(c);
  if (__builtin_expect((double(fa) == a) & (double(fb) == b) & (double(fc) == c), 1)) return double(__builtin_fmaf(fa, fb, fc));
  return double(float(std::fma(a, b, c)));
}
#define REX_FMADDS(a, b, c) RexFmaddsFcmp((a), (b), (c))
#else
#define REX_FMADDS(a, b, c) rex::ppc::FmaddsSingle((a), (b), (c))
#endif"""


@edit(349, 'i349_fmadds_exact_test_fcmp', "fmadds's exact-single test as float compares")
def i349_fmadds_exact_test_fcmp(t):
    if not t.has_pch():
        log('i349: no pch, skipped')
        return 0
    s = t.text(t.pch)
    if 'RexFmaddsFcmp' in s:
        return 0    # done already
    if s.count(_I349_OLD) != 1:
        log('i349: the pch form of REX_FMADDS not found, skipped')
        return 0
    t.put(t.pch, s.replace(_I349_OLD, _I349_NEW))
    return sum(len(re.findall(r'\bREX_FMADDS\(', t.text(q))) for q in t.hot('*.h'))


# --- i350 / i351: constant word shuffles GCC writes as TBL + a literal: two NEON permutes ----------------------------------
# vpermwi128-style constant word shuffles (simde_mm_shuffle_epi32 of a loaded register) with ten of the immediates the game
# code uses. GCC writes each as `adrp; ldr q (literal); tbl` (and keeps a register for the constant); two permutes (REV64 +
# EXT / DUP, DUP + INS, EXT + ZIP / UZP) need no constant. The first permute is closed to the combiner by an empty asm (GCC
# merges two permutes into the one TBL again). Exact: the lane maps (checked for all four lanes against the original),
# only bits move. i350 takes 27 (3 2 1 0), 17 (1 0 1 0), 51 (3 0 3 0), 84 (0 1 1 1): 86 sites; i351 takes 73 (1 2 0 1), 158
# (2 3 1 2), 203 (3 2 0 3), 199 (3 1 0 3), 141 (1 3 0 2), 120 (0 2 3 1): 266 sites. Predictor: -0.03 % main each.
_M351 = '// batch 8 idea 350/351: shuffle helpers (constant word shuffles as two permutes)'
_M351D = '// batch 8 idea 350/351: shuffle immediates'
_B351 = r"""
#if defined(__aarch64__) || defined(_M_ARM64)
// The first permute is closed to the combiner (an empty asm on the register): GCC merges two permutes into the one TBL with a
// constant from memory (adrp + ldr q + tbl, and a register to keep the constant in), which is what these immediates were.
#define REX_PERM_CLOSE_(t) __asm__("" : "+w"(t))
#define REX_SHUF_U32_(x) simde__m128i_to_neon_u32(x)
#define REX_SHUF_OUT_(v) simde__m128i_from_neon_u32(v)
[[gnu::always_inline]] static inline simde__m128i RexShuf27(simde__m128i a) noexcept {   // 3 2 1 0
  uint32x4_t x = REX_SHUF_U32_(a), t = vrev64q_u32(x); REX_PERM_CLOSE_(t); return REX_SHUF_OUT_(vextq_u32(t, t, 2)); }
[[gnu::always_inline]] static inline simde__m128i RexShuf17(simde__m128i a) noexcept {   // 1 0 1 0
  uint32x4_t x = REX_SHUF_U32_(a), t = vrev64q_u32(x); REX_PERM_CLOSE_(t);
  return REX_SHUF_OUT_(vreinterpretq_u32_u64(vdupq_laneq_u64(vreinterpretq_u64_u32(t), 0))); }
[[gnu::always_inline]] static inline simde__m128i RexShuf51(simde__m128i a) noexcept {   // 3 0 3 0
  uint32x4_t x = REX_SHUF_U32_(a), t = vextq_u32(x, x, 3); REX_PERM_CLOSE_(t);
  return REX_SHUF_OUT_(vreinterpretq_u32_u64(vdupq_laneq_u64(vreinterpretq_u64_u32(t), 0))); }
[[gnu::always_inline]] static inline simde__m128i RexShuf84(simde__m128i a) noexcept {   // 0 1 1 1
  uint32x4_t x = REX_SHUF_U32_(a), t = vdupq_laneq_u32(x, 1); REX_PERM_CLOSE_(t); return REX_SHUF_OUT_(vcopyq_laneq_u32(t, 0, x, 0)); }
[[gnu::always_inline]] static inline simde__m128i RexShuf73(simde__m128i a) noexcept {   // 1 2 0 1
  uint32x4_t x = REX_SHUF_U32_(a), t = vextq_u32(x, x, 1); REX_PERM_CLOSE_(t);
  return REX_SHUF_OUT_(vreinterpretq_u32_u64(vzip1q_u64(vreinterpretq_u64_u32(t), vreinterpretq_u64_u32(x)))); }
[[gnu::always_inline]] static inline simde__m128i RexShuf158(simde__m128i a) noexcept {  // 2 3 1 2
  uint32x4_t x = REX_SHUF_U32_(a), t = vextq_u32(x, x, 1); REX_PERM_CLOSE_(t); return REX_SHUF_OUT_(vextq_u32(x, t, 2)); }
[[gnu::always_inline]] static inline simde__m128i RexShuf203(simde__m128i a) noexcept {  // 3 2 0 3
  uint32x4_t x = REX_SHUF_U32_(a), t = vextq_u32(x, x, 1); REX_PERM_CLOSE_(t); return REX_SHUF_OUT_(vzip2q_u32(t, x)); }
[[gnu::always_inline]] static inline simde__m128i RexShuf199(simde__m128i a) noexcept {  // 3 1 0 3
  uint32x4_t x = REX_SHUF_U32_(a), t = vrev64q_u32(x); REX_PERM_CLOSE_(t); return REX_SHUF_OUT_(vextq_u32(x, t, 3)); }
[[gnu::always_inline]] static inline simde__m128i RexShuf141(simde__m128i a) noexcept {  // 1 3 0 2
  uint32x4_t x = REX_SHUF_U32_(a), t = vrev64q_u32(x); REX_PERM_CLOSE_(t); return REX_SHUF_OUT_(vuzp1q_u32(t, x)); }
[[gnu::always_inline]] static inline simde__m128i RexShuf120(simde__m128i a) noexcept {  // 0 2 3 1
  uint32x4_t x = REX_SHUF_U32_(a), t = vextq_u32(x, x, 3); REX_PERM_CLOSE_(t); return REX_SHUF_OUT_(vuzp1q_u32(x, t)); }
#endif
"""
_SHUF_REV = {27, 17, 51, 84}
_SHUF_EXT = {73, 158, 203, 199, 141, 120}
_RX_SHUF = re.compile(r'simde_mm_shuffle_epi32\((simde_mm_load_si128\(\(simde__m128i\*\)[\w.]+\.u32\)), (0x[0-9A-Fa-f]+|\d+)\)')


def _shuf(t, which):
    def f(s):
        k = [0]

        def rep(m):
            imm = int(m.group(2), 0)
            if imm in which:
                k[0] += 1
                return 'REX_SHUF_%d_(%s)' % (imm, m.group(1))
            return m.group(0)
        return _RX_SHUF.sub(rep, s), k[0]
    n = each_hot(t, '*.h', f)
    if n:
        defs = ''.join('#define REX_SHUF_%d_(a) RexShuf%d(a)\n' % (i, i) for i in sorted(which))
        fb = ''.join('#define REX_SHUF_%d_(a) simde_mm_shuffle_epi32((a), %d)\n' % (i, i) for i in sorted(which))
        pch_add(t, _M351D + ' (%s)' % ','.join(str(i) for i in sorted(which)),
                '#if defined(__aarch64__) || defined(_M_ARM64)\n' + defs + '#else\n' + fb + '#endif\n')
        pch_add(t, _M351, _B351)
    return n


@edit(350, 'i350_shuffle_rev_dup', 'constant word shuffles 27, 17, 51, 84 as two permutes')
def i350_shuffle_rev_dup(t):
    return _shuf(t, _SHUF_REV)


@edit(351, 'i351_shuffle_ext_zip', 'constant word shuffles 73, 158, 203, 199, 141, 120 as two permutes')
def i351_shuffle_ext_zip(t):
    return _shuf(t, _SHUF_EXT)


# --- i352: a two-lane vrlimi / blend as two lane copies ----------------------------------------------------------------------
# simde_mm_blend_ps(a, simde_mm_permute_ps(b, p), m) with exactly two lanes in m that GCC does not turn into one ZIP / EXT
# (the masks 5 and 9: vrlimi128 of two non-adjacent lanes): GCC writes a two-source TBL2 with a literal and two register
# moves; two lane copies (INS, INS) give the same four lanes. Exact: the bits of four lanes move, no arithmetic. 52 sites.
# Predictor: -0.03 % main.
_M353 = '// batch 8 idea 352: two-lane blend as two lane copies'
_B353 = r"""
#if defined(__aarch64__) || defined(_M_ARM64)
// blend_ps(a, permute_ps(b, p), m) with two lanes i0 < i1 in m: lane i of the result is b[(p >> 2 i) & 3]; a two-source TBL2 with a
// literal and both registers copied into a pair when GCC chooses, two INS here.
#define REX_BLEND2(a, b, p_, m_, i0, j0, i1, j1) \
  simde__m128_from_neon_f32(vcopyq_laneq_f32(vcopyq_laneq_f32(simde__m128_to_neon_f32(a), i0, simde__m128_to_neon_f32(b), j0), i1, simde__m128_to_neon_f32(b), j1))
#else
#define REX_BLEND2(a, b, p_, m_, i0, j0, i1, j1) simde_mm_blend_ps((a), simde_mm_permute_ps((b), p_), m_)
#endif
"""
_RX_BLEND = re.compile(r'simde_mm_blend_ps\((simde_mm_load_ps\([\w.]+\)), simde_mm_permute_ps\((simde_mm_load_ps\([\w.]+\)), (\d+)\), (\d+)\)')


@edit(352, 'i352_blend_two_lanes', 'a two-lane blend as two lane copies')
def i352_blend_two_lanes(t):
    def f(s):
        k = [0]

        def rep(m):
            p, mask = int(m.group(3)), int(m.group(4))
            lanes = [i for i in range(4) if (mask >> i) & 1]
            if len(lanes) != 2 or mask in (3, 12):
                return m.group(0)
            i0, i1 = lanes
            k[0] += 1
            return 'REX_BLEND2(%s, %s, %d, %d, %d, %d, %d, %d)' % (m.group(1), m.group(2), p, mask, i0, (p >> (2 * i0)) & 3, i1, (p >> (2 * i1)) & 3)
        return _RX_BLEND.sub(rep, s), k[0]
    n = each_hot(t, '*.h', f)
    if n:
        pch_add(t, _M353, _B353)
    return n


# --- i353: the three-lane dot product's mask (vmsum3fp128, 0xEF) as a lane insert ----------------------------------------------
# rex_dp_ps_ with an immediate that leaves one lane out (vmsum3fp128: 0xEF) zeroes that lane by an AND with a literal mask
# (adrp + ldr q + and, four instructions); one lane out is a lane insert of zero (INS Vd.S[k], WZR), the same bits. Any other
# immediate keeps the mask. Predictor: -0.09 % main (214 uses of the dot product).
_I353_OLD = """  if ((imm8 & 0xF0) != 0xF0) {
    const uint32x4_t m = {(imm8 & 0x10) ? ~0u : 0u, (imm8 & 0x20) ? ~0u : 0u, (imm8 & 0x40) ? ~0u : 0u,
                          (imm8 & 0x80) ? ~0u : 0u};
    p = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(p), m));
  }
  p = vpaddq_f32(p, p);"""
_I353_NEW = """  if ((imm8 & 0xF0) != 0xF0) {
    // batch 8 idea 353: one lane left out = that lane's bits set to zero (INS Vd.S[k], WZR), no literal mask
    const unsigned out = (~imm8 >> 4) & 0xF;
    if (out == 1 || out == 2 || out == 4 || out == 8) {
      const uint32x4_t z = vreinterpretq_u32_f32(p);
      p = vreinterpretq_f32_u32(out == 1 ? vsetq_lane_u32(0, z, 0) : out == 2 ? vsetq_lane_u32(0, z, 1) : out == 4 ? vsetq_lane_u32(0, z, 2) : vsetq_lane_u32(0, z, 3));
    } else {
    const uint32x4_t m = {(imm8 & 0x10) ? ~0u : 0u, (imm8 & 0x20) ? ~0u : 0u, (imm8 & 0x40) ? ~0u : 0u,
                          (imm8 & 0x80) ? ~0u : 0u};
    p = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(p), m));
    }
  }
  p = vpaddq_f32(p, p);"""


@edit(353, 'i353_dp3_mask_insert', "the three-lane dot product's mask as a lane insert")
def i353_dp3_mask_insert(t):
    if not t.has_pch():
        log('i353: no pch, skipped')
        return 0
    s = t.text(t.pch)
    if 'batch 8 idea 353' in s:
        return 0    # done already
    if s.count(_I353_OLD) != 1:
        log('i353: rex_dp_ps_ not found in the pch, skipped')
        return 0
    t.put(t.pch, s.replace(_I353_OLD, _I353_NEW))
    return sum(len(re.findall(r'simde_mm_dp_ps\(simde_mm_load_ps\([\w.]+\), simde_mm_load_ps\([\w.]+\), 0x[0-9A-E][0-9A-F]\)', t.text(q))) +
               len(re.findall(r'REX_DP_PRODUCTS\(simde_mm_load_ps\([\w.]+\), simde_mm_load_ps\([\w.]+\), 0x[0-9A-E][0-9A-F]\)', t.text(q))) for q in t.hot('*.h'))


# --- i354: vperm whose control came from lvsl in the same stretch ----------------------------------------------------------
# vperm's index is (c & 0x1F) ^ 0x0F; the rows of VectorShiftTableL (what lvsl loads) are 0x00..0x1E, so the AND with 0x1F is
# the identity when the control register was just loaded from that table (a few statements before in the same stretch, no
# label, call or write of the register between): the control byte is its own index once it is XORed, no AND and no constant
# for it. 320 sites. Predictor: -0.0x % main (below the bar alone, kept with the group).
_M355 = '// batch 8 idea 354: vperm with an lvsl control'
_B355 = r"""
#if defined(REX_VMX_HELPERS_NEON)
// vperm's index is (c & 0x1F) ^ 0x0F; the rows of VectorShiftTableL are 0x00..0x1E: the AND is the identity, the control byte is its own index
// once it is XORed. TBL2 reads the 32 bytes of the two sources.
[[gnu::always_inline]] static inline simde__m128i RexPermLt32(simde__m128i a, simde__m128i b, simde__m128i c) noexcept {
  const uint8x16x2_t table = {{simde__m128i_to_neon_u8(a), simde__m128i_to_neon_u8(b)}};
  return simde__m128i_from_neon_u8(vqtbl2q_u8(table, veorq_u8(simde__m128i_to_neon_u8(c), vdupq_n_u8(0x0F))));
}
#define REX_VPERM_LT32(a, b, c) RexPermLt32((a), (b), (c))
#else
#define REX_VPERM_LT32(a, b, c) rex::ppc::simde_mm_perm_epi8_((a), (b), (c))
#endif
"""
_LVSL = re.compile(r'^\s*simde_mm_store_si128\(\(simde__m128i\*\)([\w.]+)\.u8, simde_mm_load_si128\(\(simde__m128i\*\)&VectorShiftTableL\[\(temp\.u32 & 0xF\) \* 16\]\)\);')
_PERM = re.compile(r'rex::ppc::simde_mm_perm_epi8_\((simde_mm_load_si128\(\(simde__m128i\*\)[\w.]+\.u8\)), (simde_mm_load_si128\(\(simde__m128i\*\)[\w.]+\.u8\)), simde_mm_load_si128\(\(simde__m128i\*\)([\w.]+)\.u8\)\)')


@edit(354, 'i354_vperm_lvsl_control', 'vperm by an lvsl control: no AND with 0x1F')
def i354_vperm_lvsl_control(t):
    def fn(lines):
        out = list(lines)
        k = 0
        n = len(lines)
        for i in range(n):
            m = _LVSL.match(lines[i])
            if not m:
                continue
            v = m.group(1)
            for j in range(i + 1, min(n, i + 14)):
                lj = lines[j]
                if re.match(r'^loc_\w+:', lj) or _C_STOP.search(lj):
                    break
                m2 = _PERM.search(lj)
                if m2 and m2.group(3) == v:
                    out[j] = _PERM.sub(lambda mm: 'REX_VPERM_LT32(%s, %s, simde_mm_load_si128((simde__m128i*)%s.u8))' % (mm.group(1), mm.group(2), mm.group(3)), lj, count=1)
                    k += 1
                    break
                # a write of v (other than the perm above) ends the search
                if re.search(r'\(\(simde__m128i\*\)' + re.escape(v) + r'\.(?:u8|u32|u16|s16|s32|f32)\s*,', lj) or re.search(r'simde_mm_store_(?:si128|ps)\(\(?(?:simde__m128i\*\))?' + re.escape(v) + r'\.', lj):
                    break
        return out, k
    n = each_hot_lines(t, '*.h', fn)
    if n:
        pch_add(t, _M355, _B355)
    return n


# --- i355: lvx + lvx + lvsl + vperm of one address = an unaligned load -------------------------------------------------------
# `lvx A ; lvx A + 15 (or 16) ; lvsl A ; vperm of the two blocks by that control` is the 16 bytes at A in the guest's order
# (the memcpy's head): the vperm becomes REX_LOAD_UNALIGNED(A) (one `ldr q` + the swap; it reads only A .. A+15, inside the two
# blocks the original read). The three loads stay (dead where nothing else reads them) in front. 102 sites. Predictor: below
# the bar alone, kept with the group.
_PERM_ANY = re.compile(r'^(\s*)simde_mm_store_si128\(\(simde__m128i\*\)([\w.]+)\.u8, (?:rex::ppc::simde_mm_perm_epi8_|REX_VPERM_LT32)\(simde_mm_load_si128\(\(simde__m128i\*\)([\w.]+)\.u8\), simde_mm_load_si128\(\(simde__m128i\*\)([\w.]+)\.u8\), simde_mm_load_si128\(\(simde__m128i\*\)([\w.]+)\.u8\)\)\);')
_LVX = re.compile(r'^\s*simde_mm_store_si128\(\(simde__m128i\*\)([\w.]+)\.u8, REX_BSWAP128(?:_TWO)?\(simde_mm_load_si128\(\(simde__m128i\*\)REX_RAW_ADDR\(ea\)\)\)\);')
_EA = re.compile(r'^\s*ea = \(([\w.]+\.u32)(?: \+ ([\w.]+\.u32|\d+))?\) & ~0xF;')
_TMP = re.compile(r'^\s*temp\.u32 = ([\w.]+\.u32);')


def _const_of(lines, i, reg, limit=60):
    """the value of integer register `reg` (r27.u32 -> r27) just before line i if a constant 15 / 16 set it in the same stretch"""
    name = reg.split('.u32')[0]
    volatile = bool(re.match(r'(?:l_|ctx\.)?r(?:\d|1[0-2])$', name))
    for j in range(i - 1, max(-1, i - limit), -1):
        tx = lines[j].strip()
        if re.match(r'^loc_\w+:', tx) or (volatile and _C_STOP.search(tx) and 'goto ' not in tx):
            return None
        m = re.match(re.escape(name) + r'\.(?:s64|u64) = (-?\d+);', tx)
        if m:
            return int(m.group(1))
        if re.match(re.escape(name) + r'\.(?:s64|u64|s32|u32) = ', tx):
            return None
    return None


@edit(355, 'i355_lvsl_pair_unaligned_load', 'lvx, lvx, lvsl, vperm of one address as one unaligned load')
def i355_lvsl_pair_unaligned_load(t):
    def fn(lines):
        out = list(lines)
        k = 0
        for j, l in enumerate(lines):
            m = _PERM_ANY.match(l)
            if not m:
                continue
            ind, vd, va, vb, vc = m.groups()
            if len({va, vb, vc}) != 3:
                continue
            # backward: the lvsl of vc (with its `temp.u32 = R;`), the lvx of vb at R + K, the lvx of va at R
            R = None
            seen = {'vc': None, 'vb': None, 'va': None}
            kval = None
            for i in range(j - 1, max(-1, j - 40), -1):
                tx = lines[i]
                if re.match(r'^loc_\w+:', tx) or _C_STOP2.search(tx):
                    break
                if re.search(r'\(\(simde__m128i\*\)' + re.escape(vc) + r'\.u8, simde_mm_load_si128\(\(simde__m128i\*\)&VectorShiftTableL', tx) and seen['vc'] is None:
                    if i == 0:
                        break
                    mt = _TMP.match(lines[i - 1])
                    if not mt:
                        break
                    R = mt.group(1)
                    seen['vc'] = i
                    continue
                if seen['vc'] is not None and _LVX.match(tx):
                    dst = _LVX.match(tx).group(1)
                    if i == 0:
                        break
                    me = _EA.match(lines[i - 1])
                    if not me or me.group(1) != R:
                        continue
                    if dst == vb and seen['vb'] is None and me.group(2):
                        kk = me.group(2)
                        kv = int(kk) if kk.isdigit() else _const_of(lines, i - 1, kk)
                        if kv in (15, 16):
                            seen['vb'] = i
                            kval = kv
                    elif dst == va and seen['va'] is None and not me.group(2):
                        seen['va'] = i
                    continue
            if None in seen.values() or R is None:
                continue
            lo = min(seen['va'], seen['vb'], seen['vc']) - 1
            # nothing between the first of the four and the vperm may write R, or write va / vb / vc beyond these statements
            ok = True
            rname = R.split('.u32')[0]
            for i in range(lo, j):
                tx = lines[i]
                if re.search(r'(?<![\w.])' + re.escape(rname) + r'\.(?:u64|s64|u32|s32)\s*=[^=]', tx):
                    ok = False
                    break
                for v in (va, vb, vc):
                    if re.search(r'\(\(simde__m128i\*\)' + re.escape(v) + r'\.(?:u8|u32|u16|f32)\s*,', tx) and i not in (seen['va'], seen['vb'], seen['vc']):
                        ok = False
                if not ok:
                    break
            if not ok:
                continue
            out[j] = '%ssimde_mm_store_si128((simde__m128i*)%s.u8, REX_LOAD_UNALIGNED(%s));  // was a vperm of lvx(%s), lvx(%s + %d) by lvsl(%s) (idea 355)' % (ind, vd, R, R, R, kval, R)
            k += 1
        return out, k
    return need_load_unaligned(t, each_hot_lines(t, '*.h', fn))  # port 987


# --- i356: the 16-byte reversal of a vector load as two permutes (no mask register) -----------------------------------------
# REX_BSWAP128(load) is REV64 + EXT, which GCC merges into one TBL with a 16-byte mask from memory (adrp + ldr q, or a
# register kept for it: 34 reloads in one hot function). Closed to the combiner by an empty asm between them: two permutes,
# no constant. The load-to-use path is one permute longer, the table lookup's mask load is gone. Exact: the same 16 bytes
# in the same order. 3,910 sites. Predictor: -0.04 % main.
_M357 = '// batch 8 idea 356/357: REX_BSWAP128 as REV64 + EXT'
_B357 = r"""
#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(REX_BSWAP128_TABLE)
// RexByteReverse128 as the tools wrote it (REV64 + EXT) which GCC merges into one TBL with a 16-byte mask from memory (adrp + ldr q, or a
// register kept for it: 34 reloads in one hot function). Closed to the combiner here: two permutes, no constant.
[[gnu::always_inline]] static inline simde__m128i RexByteReverse128Two(simde__m128i v) noexcept {
  uint8x16_t r = vrev64q_u8(simde__m128i_to_neon_u8(v));
  __asm__("" : "+w"(r));
  return simde__m128i_from_neon_u8(vextq_u8(r, r, 8));
}
#define REX_BSWAP128_TWO(v) RexByteReverse128Two(v)
#else
#define REX_BSWAP128_TWO(v) REX_BSWAP128(v)
#endif
"""
_RX_BS_LOAD = re.compile(r'REX_BSWAP128\((simde_mm_load_si128\(\(simde__m128i\*\)REX_(?:RAW_ADDR\(ea\)|STACK_VEC\([^;]*?, ea\))\))\)')


@edit(356, 'i356_bswap128_load_two_permutes', 'the byte reversal of a vector load as REV64 + EXT closed to the combiner')
def i356_bswap128_load_two_permutes(t):
    n = each_hot(t, '*.h', lambda s: _RX_BS_LOAD.subn(r'REX_BSWAP128_TWO(\1)', s))
    if n:
        pch_add(t, _M357, _B357)
    return n


# --- i358: the memcpy loop that copies from an unaligned source ----------------------------------------------------------------
# The XDK memcpy's loop for an unaligned source: a block is `lvx v13,0,rS ; lvx v12,rS,rK ; addi rS,rS,16 ; vperm v13,v13,v12,vC
# ; stvx v13,0,rD ; addi rD,rD,16`, vC set from lvsl(rS) in front of the loop, rK = 15. The vperm becomes REX_LOAD_UNALIGNED(rS
# - 16): the 16 bytes at the source, byte for byte, which the store then writes (GCC folds the two reversals): `ldur q` + `str
# q` for two block loads, two reversals, a TBL2, a register pair, a reversal and a store. Needs: the label has the one back
# edge as its only goto, the lvsl in the straight chain in front of the label with the source register untouched since, rK
# assigned only to 15 (or 16) in the function and a local of it, vC and rK not written in the loop. 78 sites. Predictor:
# -0.02 % main.
def _function_bodies(lines):
    """(first, last) line indexes of every f_ / o_ function body (the line after `... {` to the closing `}`)."""
    out = []
    start = None
    for i, l in enumerate(lines):
        if start is None:
            if re.search(r'\b(?:f|o)_sub_\w+\(.*\) \{$', l):
                start = i + 1
        elif l == '}':
            out.append((start, i))
            start = None
    return out


_GOTO = re.compile(r'goto (loc_\w+);')
_ADD16 = re.compile(r'^\s*([\w.]+)\.(?:s64|u64) = \1\.(?:s64|u64) \+ (-?\d+);')


@edit(358, 'i358_unaligned_copy_loop', "the XDK memcpy's unaligned copy loop: the vperm as an unaligned load")
def i358_unaligned_copy_loop(t):
    def fn(lines):
        out = list(lines)
        k = 0
        for (b0, b1) in _function_bodies(lines):
            labels = {}
            for i in range(b0, b1):
                m = re.match(r'^(loc_\w+):', lines[i])
                if m:
                    labels[m.group(1)] = i
            gotos = {}
            for i in range(b0, b1):
                for m in _GOTO.finditer(lines[i]):
                    gotos.setdefault(m.group(1), []).append(i)
            for L, s in labels.items():
                g = gotos.get(L, [])
                if len(g) != 1 or g[0] <= s:
                    continue
                e = g[0]
                if any(re.match(r'^loc_\w+:', lines[i]) for i in range(s + 1, e + 1)):
                    continue
                # find the perm statement and the two lvx in the loop block
                for j in range(s + 1, e):
                    m = _PERM_ANY.match(lines[j])
                    if not m:
                        continue
                    ind, vd, va, vb, vc = m.groups()
                    if len({va, vb, vc}) != 3:
                        continue
                    # lvx of va at (R), lvx of vb at (R + K), between them nothing that moves R; then R += 16 before the perm
                    ia = ib = None
                    R = Kreg = None
                    for i in range(j - 1, s, -1):
                        mm = _LVX.match(lines[i])
                        if not mm:
                            continue
                        me = _EA.match(lines[i - 1])
                        if not me:
                            continue
                        if mm.group(1) == vb and ib is None and me.group(2):
                            ib, R, Kreg = i, me.group(1), me.group(2)
                        elif mm.group(1) == va and ia is None and not me.group(2):
                            ia = i
                    if ia is None or ib is None or ib < ia or not R or not Kreg or Kreg.isdigit():
                        continue
                    me_a = _EA.match(lines[ia - 1])
                    if me_a.group(1) != R:
                        continue
                    rname = R.split('.u32')[0]
                    kname = Kreg.split('.u32')[0]
                    # R's net change in the loop: the add statements after the first lvx up to the perm; none of them between the two lvx
                    delta = 0
                    bad = False
                    for i in range(s + 1, e + 1):
                        tx = lines[i]
                        ma = _ADD16.match(tx)
                        if ma and ma.group(1) == rname:
                            if i < ia:
                                bad = True
                            if ia < i < ib:
                                bad = True
                            if i > ib and i < j:
                                delta += int(ma.group(2))
                            continue
                        if re.search(r'(?<![\w.])' + re.escape(rname) + r'\.(?:u64|s64|u32|s32)\s*=[^=]', tx):
                            bad = True
                        if re.search(r'\(\(simde__m128i\*\)' + re.escape(vc) + r'\.(?:u8|u32|f32)\s*,', tx) or re.search(r'(?<![\w.])' + re.escape(kname) + r'\.(?:u64|s64|u32|s32)\s*=[^=]', tx):
                            bad = True
                    # the whole loop's change of R is 16 (a multiple of 16: the alignment stays)
                    tot = sum(int(_ADD16.match(lines[i]).group(2)) for i in range(s + 1, e + 1) if _ADD16.match(lines[i]) and _ADD16.match(lines[i]).group(1) == rname)
                    if bad or tot % 16 != 0 or tot == 0:
                        continue
                    if any(re.search(r'BANJO_HOT_STORE|REX_STORE|REX_STVL|REX_STVR|REX_DCBZ|REX_SKIP_COPY|s\.Note', lines[i]) and i < j for i in range(ia, j)):
                        continue
                    # K: every assignment to it in the function is `K.s64 = 15;` and it is a local of the function
                    kdef = [i for i in range(b0, b1) if re.match(r'^\s*' + re.escape(kname) + r'\.(?:s64|u64|s32|u32) = ', lines[i])]
                    if not kdef or not all(re.match(r'^\s*' + re.escape(kname) + r'\.s64 = (?:15|16);\s*$', lines[i].split('//')[0]) for i in kdef):
                        continue
                    if len({lines[i].split('//')[0].strip() for i in kdef}) != 1:
                        continue
                    if not any(re.match(r'^\s*PPCRegister ' + re.escape(kname) + r'\{\};', lines[i]) for i in range(b0, b0 + 80)):
                        continue
                    # the lvsl of vc in the straight chain in front of the label, with R untouched since, from `temp.u32 = R`
                    pre = None
                    for i in range(s - 1, max(b0 - 1, s - 40), -1):
                        tx = lines[i]
                        if re.match(r'^loc_\w+:', tx) or re.search(r'\{ ctx\.|\{ if \(s\.Open|f_sub_\w+\(|o_sub_\w+\(|REX_CALL|REX_PROMOTED|Native\(|__imp', tx):
                            break
                        if re.search(r'\(\(simde__m128i\*\)' + re.escape(vc) + r'\.u8, simde_mm_load_si128\(\(simde__m128i\*\)&VectorShiftTableL', tx):
                            mt = _TMP.match(lines[i - 1])
                            if mt and mt.group(1) == R:
                                pre = i
                            break
                        if re.search(r'(?<![\w.])' + re.escape(rname) + r'\.(?:u64|s64|u32|s32)\s*=[^=]', tx):
                            break
                    if pre is None:
                        continue
                    if any(re.search(r'(?<![\w.])' + re.escape(rname) + r'\.(?:u64|s64|u32|s32)\s*=[^=]', lines[i]) for i in range(pre, s)):
                        continue
                    out[j] = '%ssimde_mm_store_si128((simde__m128i*)%s.u8, REX_LOAD_UNALIGNED(%s.u32 - %d));  // was a vperm of the next two blocks by the lvsl of the loop head (idea 358)' % (ind, vd, rname, delta)
                    k += 1
        return out, k
    return need_load_unaligned(t, each_hot_lines(t, '*.h', fn))  # port 987


# --- i359: the vec3 load (lvlx A | vsldoi(lvrx A + 12, 4)) as one unaligned load -----------------------------------------------
# The XDK math library's vec3 load: `lvlx v13,0,A ; lvrx v0,A,12 ; vsldoi v0,v0,v0,4 ; vor v12,v13,v0` (the three floats at A;
# a pointer to a vec3 has any 4-byte alignment). When the two addresses are provably A and A + 12 (a straight stretch, the
# integer registers followed symbolically, constants like `r11.s64 = 12` taken) and the two temporaries are dead after the OR,
# the whole stretch is one `ldr q` + the swap (+ a lane zero) when A & 15 is 0 (the 16 bytes) or 4 to 15 (the 16 bytes with the
# last word zero: derived byte for byte from the two loads); 1 to 3 (a rotation of the block) keeps the original statements,
# which now run only there. 98 sites. Predictor: -0.09 % main (-0.008 ms: just below the bar alone, kept with the group).
_RX_LVLX = re.compile(r'^\s*simde_mm_store_si128\(\(simde__m128i\*\)([\w.]+)\.u8, REX_SHUFFLE_TABLE\(.*&VectorMaskL\[\(temp\.u32 & 0xF\) \* 16\]\)\);\s*$')
_RX_LVRX = re.compile(r'^\s*simde_mm_store_si128\(\(simde__m128i\*\)([\w.]+)\.u8, temp\.u32 & 0xF \? REX_SHUFFLE_TABLE\(.*&VectorMaskR\[\(temp\.u32 & 0xF\) \* 16\]\) : simde_mm_setzero_si128\(\)\);\s*$')
_RX_ROT12 = re.compile(r'^\s*simde_mm_store_si128\(\(simde__m128i\*\)([\w.]+)\.u8, simde_mm_alignr_epi8\(simde_mm_load_si128\(\(simde__m128i\*\)\1\.u8\), simde_mm_load_si128\(\(simde__m128i\*\)\1\.u8\), 12\)\);')
_RX_OR = re.compile(r'^(\s*)simde_mm_store_si128\(\(simde__m128i\*\)([\w.]+)\.u8, simde_mm_or_si128\(simde_mm_load_si128\(\(simde__m128i\*\)([\w.]+)\.u8\), simde_mm_load_si128\(\(simde__m128i\*\)([\w.]+)\.u8\)\)\);\s*$')
_RX_ASG = re.compile(r'^\s*((?:l_|ll_|ctx\.)?r\d+)\.(?:s64|u64) = (.*);')
_RX_TMPA = re.compile(r'^\s*temp\.u32 = (.*);')
_M360 = '// batch 8 idea 359: vec3 load'
_B360 = r"""
// The 16 bytes at A as the register holds them; for A & 15 >= 4 the last guest word (host lane 0) is zero, as lvrx at A + 12 (rotated by vsldoi 4)
// leaves it; for A & 15 == 0 it is the word at A + 12 (as REX_LOAD_UNALIGNED reads it).
#if defined(__aarch64__) || defined(_M_ARM64)
#define REX_VEC3_LOAD(a) ({ const u32 rex_v3a_ = (a); simde__m128i rex_v3_ = REX_LOAD_UNALIGNED(rex_v3a_); \
  if (rex_v3a_ & 0xFu) rex_v3_ = simde__m128i_from_neon_u32(vsetq_lane_u32(0, simde__m128i_to_neon_u32(rex_v3_), 0)); rex_v3_; })
#else
#define REX_VEC3_LOAD(a) ({ const u32 rex_v3a_ = (a); simde__m128i rex_v3_ = REX_LOAD_UNALIGNED(rex_v3a_); \
  if (rex_v3a_ & 0xFu) rex_v3_ = simde_mm_and_si128(rex_v3_, simde_mm_set_epi32(-1, -1, -1, 0)); rex_v3_; })
#endif
"""


class _Sym:
    """Symbolic values of the integer registers along a straight stretch: (symbol, offset) or ('#', constant)."""

    def __init__(self):
        self.v = {}
        self.n = 0

    def get(self, r):
        if r not in self.v:
            self.n += 1
            self.v[r] = ('s%d' % self.n, 0)
        return self.v[r]

    def clear(self):
        self.v.clear()

    def new(self, r):
        self.n += 1
        self.v[r] = ('x%d' % self.n, 0)

    def ev(self, e):
        e = e.strip()
        if re.fullmatch(r'-?\d+', e):
            return ('#', int(e))
        m = re.fullmatch(r'((?:l_|ll_|ctx\.)?r\d+)\.(?:s64|u64|u32|s32)', e)
        if m:
            return self.get(m.group(1))
        m = re.fullmatch(r'((?:l_|ll_|ctx\.)?r\d+)\.(?:s64|u64|u32|s32) \+ (-?\d+)', e)
        if m:
            a = self.get(m.group(1))
            return (a[0], a[1] + int(m.group(2)))
        m = re.fullmatch(r'((?:l_|ll_|ctx\.)?r\d+)\.(?:s64|u64|u32|s32) \+ ((?:l_|ll_|ctx\.)?r\d+)\.(?:s64|u64|u32|s32)', e)
        if m:
            a, b = self.get(m.group(1)), self.get(m.group(2))
            if b[0] == '#':
                return (a[0], a[1] + b[1])
            if a[0] == '#':
                return (b[0], b[1] + a[1])
        return None

    def step(self, l):
        s = l.strip()
        if re.match(r'^loc_\w+:', s) or re.search(r'\{ ctx\.|f_sub_\w+\(|o_sub_\w+\(|REX_CALL|REX_PROMOTED|s\.Open|Native\(|__imp', s):
            self.clear()
            return None
        m = _RX_ASG.match(l)
        if m:
            r = m.group(1)
            val = self.ev(m.group(2))
            if val is None:
                self.new(r)
            else:
                self.v[r] = val
            return None
        m = re.match(r'^\s*((?:l_|ll_|ctx\.)?r\d+)\.(?:u32|s32|u16|u8|s16|s8) = ', l)
        if m:
            self.new(m.group(1))
        return None


def _dead_after(lines, i, v, limit=60):
    """True if vector register variable v is overwritten (a store of it that does not read it) before any read of it after line i, in the same stretch."""
    vw = re.escape(v)
    for j in range(i + 1, min(len(lines), i + limit)):
        st = lines[j].strip()
        if st == 'if (s.Stopped()) return;' or not st or st.startswith('s.Hit'):
            continue
        if re.match(r'^loc_\w+:', st) or re.search(r'\{ ctx\.|f_sub_\w+\(|o_sub_\w+\(|REX_CALL|REX_PROMOTED|s\.Open|Native\(|__imp|goto |return', st):
            return False
        m = re.match(r'^simde_mm_store_(?:si128|ps)\(\(?(?:simde__m128i\*\))?' + vw + r'\.(?:u8|u32|f32|s16|u16), (.*)\);', st)
        if m:
            return not re.search(r'(?<![\w.])' + vw + r'\.(?:u8|u32|f32|s16|u16)', m.group(1))
        if re.search(r'(?<![\w.])' + vw + r'\.', st) or re.search(r'(?<![\w.])' + vw + r'\b', st):
            return False
    return False


@edit(359, 'i359_vec3_load_unaligned', 'the vec3 load (lvlx, lvrx, vsldoi, vor) as one unaligned load')
def i359_vec3_load_unaligned(t):
    def fn(lines):
        out = list(lines)
        k = 0
        for (b0, b1) in _function_bodies(lines):
            sym = _Sym()
            spans = []  # the (first, last) lines rewritten in this function: a candidate that overlaps one is left as it was
            pend = {}   # register -> [kind, symbolic value of temp, its text, line of the statement, line of its temp, line of the rotation]
            tmpv = tmpx = None
            tmpi = None
            for i in range(b0, b1):
                l = lines[i]
                mt = _RX_TMPA.match(l)
                if mt:
                    tmpv = sym.ev(mt.group(1))
                    tmpx = mt.group(1)
                    tmpi = i
                    continue
                ml = _RX_LVLX.match(l)
                if ml:
                    pend[ml.group(1)] = ['L', tmpv, tmpx, i, tmpi, None]
                    continue
                mr = _RX_LVRX.match(l)
                if mr:
                    pend[mr.group(1)] = ['R', tmpv, tmpx, i, tmpi, None]
                    continue
                mrot = _RX_ROT12.match(l)
                if mrot:
                    v = mrot.group(1)
                    if v in pend and pend[v][0] == 'R':
                        pend[v][0] = 'ROT'
                        pend[v][5] = i
                    else:
                        pend.pop(v, None)
                    continue
                mo = _RX_OR.match(l)
                if mo:
                    ind, vd, v1, v2 = mo.groups()
                    a, b = pend.get(v1), pend.get(v2)
                    if a and b and {a[0], b[0]} == {'L', 'ROT'} and a[1] and b[1] and a[1][0] == b[1][0] and a[1][0] != '#':
                        lp = a if a[0] == 'L' else b
                        rp = a if a[0] == 'ROT' else b
                        vl = v1 if a[0] == 'L' else v2
                        vr = v2 if a[0] == 'L' else v1
                        if rp[1][1] - lp[1][1] == 12 and vl != vr:
                            first = min(lp[4], rp[4])      # the earlier of the two address lines
                            last = i
                            addr = lp[2]
                            regs = set(re.findall(r'(?:l_|ll_|ctx\.)?r\d+', addr))
                            # the registers of the lvlx address unchanged from the earlier line to its own line
                            ok = True
                            for tt in range(first + 1, lp[4] + 1):
                                for r in regs:
                                    if re.search(r'(?<![\w.])' + re.escape(r) + r'\.(?:u64|s64|u32|s32|u16|u8|s16|s8)\s*=[^=]', lines[tt]):
                                        ok = False
                            # nothing else in the stretch touches the two temporaries; they are dead after it (a temporary that is the destination is overwritten by it)
                            for tt in range(first, last):
                                if tt in (lp[3], rp[3], rp[5]):
                                    continue
                                if re.search(r'(?<![\w.])(?:' + re.escape(vl) + '|' + re.escape(vr) + r')\.', lines[tt]):
                                    ok = False
                            if ok:
                                for v in (vl, vr):
                                    if v != vd and not _dead_after(lines, i, v):
                                        ok = False
                            if ok and any(re.match(r'^\s*loc_\w+:', lines[tt]) for tt in range(first, last + 1)):
                                ok = False
                            # pgr3-nx (2026-12-18): two interleaved loads were rewritten into nested scopes of the same names, the
                            # outer one's REX_VEC3_LOAD then reading the inner one's address (a wrong result; its guard run caught
                            # sub_821F1FB0). A stretch that overlaps one rewritten already stays as it was.
                            if ok and any(first <= e and q <= last for q, e in spans):
                                ok = False
                            # and one that holds a vec3 load rewritten by an earlier run (its scope's lines are no candidates any more,
                            # so the spans above do not see them): a second run would nest them the same way
                            if ok and any('rex_a3_' in lines[tt] for tt in range(first, last + 1)):
                                ok = False
                            if ok:
                                out[first] = '{ const u32 rex_a3_ = (u32)(%s); const bool rex_f3_ = ((rex_a3_ & 0xFu) == 0) | ((rex_a3_ & 0xFu) >= 4); %s' % (addr, out[first].lstrip())
                                for tt in (lp[3], rp[3], rp[5]):
                                    if tt != first:
                                        out[tt] = 'if (!rex_f3_) ' + out[tt].lstrip()
                                out[i] = ('if (rex_f3_) simde_mm_store_si128((simde__m128i*)%s.u8, REX_VEC3_LOAD(rex_a3_)); else %s }  // vec3 load (idea 359)' % (vd, l.strip()))
                                k += 1
                                spans.append((first, last))
                    for v in (v1, v2, vd):
                        pend.pop(v, None)
                    sym.step(l)
                    continue
                mv = re.match(r'^\s*simde_mm_store_(?:si128|ps)\(\(?(?:simde__m128i\*\))?([\w.]+)\.(?:u8|u32|f32|s16|u16)', l)
                if mv:
                    pend.pop(mv.group(1), None)
                if re.match(r'^loc_\w+:', l.strip()):
                    pend.clear()
                    tmpv = tmpx = tmpi = None
                sym.step(l)
        return out, k
    n = each_hot_lines(t, '*.h', fn)
    if n:
        pch_add(t, _M360, _B360)
    return need_load_unaligned(t, n)  # port 987: REX_VEC3_LOAD reads with REX_LOAD_UNALIGNED


# --- i361 / i362: the variable halfword and byte shifts after the generator's own mask --------------------------------------
# vslh / vsrah mask the count to 0..15 (vslb: 0..7) in the statement before; the clamp the general helpers
# (simde_mm_sllv_epi16 ...) put in front of the NEON shift (UMIN against 16 / 15 / 8) can never act: the NEON shift alone is
# the same value, one vector op and one constant register fewer. No site is among the main thread's top 120 functions (the
# pack / unpack code of other threads); neutral in the predictor (+0.00 %), kept as the sibling of VecSllv31. i361: 1,856
# sites, i362: 62.
_M362 = '// batch 8 idea 361/362: vslh / vsrah / vslb after the mask'
_B362 = r"""
#if defined(REX_VMX_HELPERS_NEON)
// The generator masks the count to 0..15 (vslh, vsrah; 0..7 for vslb) in the statement before: the clamp the general helpers
// (simde_mm_sllv_epi16 ...) put in front of the NEON shift (UMIN against 16 / 15 / 8) can never act: one vector op and one constant register
// fewer. VecSllv31 (vslw) is the same step.
[[gnu::always_inline]] static inline simde__m128i RexSllv16Masked(simde__m128i a, simde__m128i n) noexcept {
  return simde__m128i_from_neon_u16(vshlq_u16(simde__m128i_to_neon_u16(a), vreinterpretq_s16_u16(simde__m128i_to_neon_u16(n))));
}
[[gnu::always_inline]] static inline simde__m128i RexSrav16Masked(simde__m128i a, simde__m128i n) noexcept {
  return simde__m128i_from_neon_i16(vshlq_s16(simde__m128i_to_neon_i16(a), vnegq_s16(vreinterpretq_s16_u16(simde__m128i_to_neon_u16(n)))));
}
[[gnu::always_inline]] static inline simde__m128i RexSllv8Masked(simde__m128i a, simde__m128i n) noexcept {
  return simde__m128i_from_neon_u8(vshlq_u8(simde__m128i_to_neon_u8(a), vreinterpretq_s8_u8(simde__m128i_to_neon_u8(n))));
}
#define REX_SLLV16_M(a, n) RexSllv16Masked((a), (n))
#define REX_SRAV16_M(a, n) RexSrav16Masked((a), (n))
#define REX_SLLV8_M(a, n) RexSllv8Masked((a), (n))
#else
#define REX_SLLV16_M(a, n) rex::ppc::simde_mm_sllv_epi16((a), (n))
#define REX_SRAV16_M(a, n) rex::ppc::simde_mm_srav_epi16((a), (n))
#define REX_SLLV8_M(a, n) rex::ppc::simde_mm_sllv_epi8((a), (n))
#endif
"""


def _shift_masked(t, fname, mask_pat, newname):
    rx = re.compile(r'(simde__m128i shift = simde_mm_and_si128\(b, ' + mask_pat + r'\);\n[^\n]*?)rex::ppc::' + fname + r'\(a, shift\)')
    n = each_hot(t, '*.h', lambda s: rx.subn(lambda m: m.group(1) + newname + '(a, shift)', s))
    if n:
        pch_add(t, _M362, _B362)
    return n


@edit(361, 'i361_shift16_masked', 'vslh / vsrah after the generator mask: no clamp')
def i361_shift16_masked(t):
    n = _shift_masked(t, 'simde_mm_sllv_epi16', r'simde_mm_set1_epi16\(0xF\)', 'REX_SLLV16_M')
    n += _shift_masked(t, 'simde_mm_srav_epi16', r'simde_mm_set1_epi16\(0xF\)', 'REX_SRAV16_M')
    return n


@edit(362, 'i362_shift8_masked', 'vslb after the generator mask: no clamp')
def i362_shift8_masked(t):
    return _shift_masked(t, 'simde_mm_sllv_epi8', r'simde_mm_set1_epi8\(0x7\)', 'REX_SLLV8_M')


# ===========================================================================================================================
# The call boundary (ideas 380 to 384): the indirect-call site words and RexCallTarget in the pch
# ===========================================================================================================================
# The pch's REX_INDIRECT_SHARED branch (game-code ideas 244 and 246): a site's one-entry word cache, the 2,048-word shared
# table rex_targets, RexSiteFind, REX_CALL_INDIRECT_FUNC_AT. A word holds a target and the function's offset from RexSiteAnchor.
def _shared_part(text):
    """(head, shared, tail): the text of the shared branch (from its rex_targets declaration to the end of its
    REX_CALL_INDIRECT_FUNC_AT_COLD), or None"""
    a = text.find('extern "C" __attribute__((visibility("hidden"))) uint64_t rex_targets[2048];')
    b = text.find('#define REX_CALL_INDIRECT_FUNC_AT_COLD(function, site, x) RexCallTarget(ctx, base, (uint32_t)(x))')
    if a < 0 or b < 0 or b < a:
        return None
    return text[:a], text[a:b], text[b:]


def _word_key_forms(s):
    """Which form the shared branch is in: 'high' (key in the high half: the finished tree) or 'low' (i380 ran)."""
    if '(word >> 32) == t' in s:
        return 'high'
    if '(uint32_t)word == t' in s:
        return 'low'
    return None


@edit(380, 'i380_site_word_key_low', 'the site words keep the target in the low half')
def i380_site_word_key_low(t):
    """The one-entry site words and the 2,048-word table keep the target in the LOW half and the function's offset in the HIGH
    half (it was the other way round): the hit test is `cmp w, w` (it was `lsr x, x, 32; cmp x, w, uxtw`, one instruction more
    wherever the compiler could not fold the shift into the compare) and the function is `anchor + (word >> 32)` with an
    arithmetic shift (it was anchor + sxtw(word)). Exact: the same 32-bit target and the same 32-bit signed offset in the same
    word, read and written whole, so never torn; an empty word (the section's zero, what Memory::SetFunction leaves) still reads
    as target 0 at offset 0, which is RexSiteAnchor, as before; the sdk only clears the words. Predictor: main -0.01 %, draw
    -0.03 % (it adds up with i381 and i382: -0.06 % / -0.17 %)."""
    if not t.has_pch():
        log('i380: no pch, skipped')
        return 0
    text = t.text(t.pch)
    sp = _shared_part(text)
    if sp is None:
        log('i380: the shared branch of the pch not found, skipped')
        return 0
    head, s, tail = sp
    s0 = s
    s = s.replace('(PPCFunc*)((intptr_t)&RexSiteAnchor + (intptr_t)(int32_t)(uint32_t)word)',
                  '(PPCFunc*)((intptr_t)&RexSiteAnchor + ((int64_t)word >> 32))')
    s = s.replace('(PPCFunc*)(rex_anchor_() + (intptr_t)(int32_t)(uint32_t)word)', '(PPCFunc*)(rex_anchor_() + ((int64_t)word >> 32))')
    s = s.replace('(uint64_t(t) << 32) | uint32_t(int32_t(off))', '(uint64_t(uint32_t(int32_t(off))) << 32) | t')
    s = s.replace('(word >> 32) == t', '(uint32_t)word == t')
    s = s.replace('(rex_site_c_ >> 32) == rex_site_t_', '(uint32_t)rex_site_c_ == rex_site_t_')
    n = 0
    if s != s0:
        n = (s0.count('(word >> 32) == t') + s0.count('(rex_site_c_ >> 32) == rex_site_t_'))
        t.put(t.pch, head + s + tail)
    return n


def sdk_anchor_on_a_page():
    """Port 1041: does the sdk's definition of RexSiteAnchor (sdk/src/system/function_dispatcher.cpp) start on a page?"""
    path = os.path.join(os.environ.get('REXSDK_DIR') or os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'sdk'),
                        'src', 'system', 'function_dispatcher.cpp')
    try:
        text = open(path, encoding='utf-8').read()
    except OSError:
        return False
    return bool(re.search(r'__attribute__\(\([^;{]*\baligned\(4096\)[^;{]*\)\)\s*void RexSiteAnchor\(PPCContext& ctx, uint8_t\* base\) \{', text))


@edit(381, 'i381_anchor_page', 'RexSiteAnchor on a page of its own, the function address by one adrp')
def i381_anchor_page(t):
    """RexSiteAnchor on a page of its own and the function address made as `adrp page + offset` (one instruction) instead of
    `adrp; add :lo12:` (two) at every indirect call that finds its target in a word. Exact: the anchor is only ever used as a
    base for offsets (encode and decode use the same address), an empty word still reads as offset 0 = the anchor itself (the
    aligned function starts on the page that `adrp` yields). Predictor: main -0.04 %, draw -0.12 %."""
    if not t.has_pch():
        log('i381: no pch, skipped')
        return 0
    text = t.text(t.pch)
    sp = _shared_part(text)
    if sp is None or 'rex_anchor_' in text:
        return 0    # no shared branch, or done already
    head, s, tail = sp
    anchor_old = '#if defined(REX_INDIRECT_SHARED)\n[[gnu::noinline, gnu::used]] inline void RexSiteAnchor(PPCContext& ctx, uint8_t* base) {'
    if anchor_old not in head:
        # Port 1041: the pch only declares it; the program's one definition is the sdk's, which has to be on a page of its own.
        if 'extern "C" __attribute__((visibility("hidden"))) void RexSiteAnchor(' not in head or not sdk_anchor_on_a_page():
            log('i381: no page-aligned RexSiteAnchor in the pch or the sdk, skipped')
            return 0
    head = head.replace(anchor_old, '#if defined(REX_INDIRECT_SHARED)\n[[gnu::noinline, gnu::used, gnu::aligned(4096)]] inline void RexSiteAnchor(PPCContext& ctx, uint8_t* base) {', 1)
    old = '[[gnu::always_inline]] static inline PPCFunc* rex_word_function_(uint64_t word) {'
    n = s.count('(intptr_t)&RexSiteAnchor +')
    s = s.replace(old, '// the anchor is page aligned: its address is the page `adrp` gives (one instruction, no :lo12 add)\n'
                  '[[gnu::always_inline]] static inline intptr_t rex_anchor_() {\n  intptr_t a;\n'
                  '#if defined(__aarch64__)\n  __asm__("adrp %0, %1" : "=r"(a) : "S"(&RexSiteAnchor));\n#else\n  a = (intptr_t)&RexSiteAnchor;\n#endif\n  return a;\n}\n' + old, 1)
    s = s.replace('(PPCFunc*)((intptr_t)&RexSiteAnchor + ', '(PPCFunc*)(rex_anchor_() + ')
    t.put(t.pch, head + s + tail)
    return n


@edit(382, 'i382_call_target_tail', 'RexCallTarget as a function that only looks up and jumps')
def i382_call_target_tail(t):
    """RexCallTarget (the cold side of every promoted indirect call, 3,615 sites) as a function that only looks the word up and
    jumps to it: the miss path is a function of its own that RexCallTarget tail-calls, so the hit path no longer moves ctx and
    base into other registers and back (it was 21 instructions and a frame set up before the lookup, now 14 and no frame).
    Exact: the same lookup, the same call, ctx and base untouched. Predictor: neutral (+0.00 %)."""
    if not t.has_pch():
        log('i382: no pch, skipped')
        return 0
    text = t.text(t.pch)
    old = '[[gnu::noinline]] inline void RexCallTarget(PPCContext& ctx, uint8_t* base, uint32_t t) {\n  rex_target_function_(t, ctx, base)(ctx, base);\n}'
    if old not in text:
        return 0    # done already, or a pch of another form
    form = _word_key_forms(text)
    test = '(uint32_t)word == t' if form == 'low' else '(word >> 32) == t'
    new = ('[[gnu::noinline]] inline void RexCallTargetMiss(PPCContext& ctx, uint8_t* base, uint32_t t) {\n  RexTargetFind(t, ctx, base)(ctx, base);\n}\n'
           '[[gnu::noinline]] inline void RexCallTarget(PPCContext& ctx, uint8_t* base, uint32_t t) {\n'
           '  const uint64_t word = __atomic_load_n(&rex_targets[rex_target_place_(t)], __ATOMIC_RELAXED);\n'
           '  if (' + test + ') [[likely]] return rex_word_function_(word)(ctx, base);\n'
           '  return RexCallTargetMiss(ctx, base, t);\n}')
    t.put(t.pch, text.replace(old, new, 1))
    return 1


@edit(384, 'i384_nc_sites_shared', 'the calls through a pointer with no site word share RexCallTarget')
def i384_nc_sites_shared(t):
    """The calls through a pointer that has no site word (REX_CALL_INDIRECT_FUNC_AT_NC: the polymorphic sites, 1,591 in the
    tree) go through RexCallTarget, the one function that the promoted sites' cold side uses, instead of their own copy of the
    table lookup (about twelve instructions and a call on a miss at each site: 1,018 fewer instructions in sub_82798C08 alone,
    5 % of its code). A call and a jump through a function where the lookup stood inline: the dynamic count goes up by a few
    instructions a call, the code gets smaller (the three big copies are over 80 KB each, the instruction cache 48 KB). Exact:
    the same lookup, same target. Predictor: main -0.34 %, draw -0.28 % (-0.029 ms and -0.022 ms: one of the best)."""
    if not t.has_pch():
        log('i384: no pch, skipped')
        return 0
    text = t.text(t.pch)
    anchor = '#define REX_CALL_INDIRECT_FUNC_AT_COLD(function, site, x) RexCallTarget(ctx, base, (uint32_t)(x))\n'
    if 'REX_CALL_INDIRECT_FUNC_AT_NC_SHARED' in text:
        return 0    # done already
    if anchor not in text:
        log('i384: REX_CALL_INDIRECT_FUNC_AT_COLD not found in the pch, skipped')
        return 0
    new = anchor + ('#undef REX_CALL_INDIRECT_FUNC_AT_NC\n'
                    '#define REX_CALL_INDIRECT_FUNC_AT_NC(function, site, x) RexCallTarget(ctx, base, (uint32_t)(x))  // REX_CALL_INDIRECT_FUNC_AT_NC_SHARED\n')
    t.put(t.pch, text.replace(anchor, new, 1))
    return sum(t.text(q).count('REX_CALL_INDIRECT_FUNC_AT_NC(') for q in t.hot('*.h'))


# ===========================================================================================================================
# Guest stores' machinery (ideas 412, 414): the store cards and the prefetch trail
# ===========================================================================================================================
# The shapes of tools/card_groups.py (its break rule and its register-write test, copied so that this step stands alone).
_E_FUNC_START = re.compile(r'^(?:(?:\[\[[\w:, ]+\]\]|BANJO_HOT_ROOT_SPEC) )?static (?:inline )?void ([fo])_sub_[0-9A-F]+\(.*\{\s*$')
_E_FUNC_END = re.compile(r'^\}\s*$')
_E_BREAK = re.compile(
    r'\b(?:if|else|goto|return|switch|case|default|for|while|do|break|continue)\b|[{}]|^\s*[A-Za-z_]\w*:\s*$|'
    r'\bsub_[0-9A-Fa-f]{8}\b|Native\(|REX_CARD|REX_GUEST_CAS|REX_CALL|PPC_CALL|setjmp|longjmp|REX_DCBZ|s\.Open\(|'
    r'::banjo::hand|__builtin_trap|__builtin_unreachable|TRAP|SYSCALL|REX_KERNEL|REX_BRANCH|REX_LOOP_')
_E_NEUTRAL = ('if (s.Stopped()) return;',)
_E_ASSIGN = re.compile(r'^\s*([A-Za-z_]\w*(?:\.[A-Za-z_]\w*)?(?:\[\d+\])?)\s*=(?!=)\s*(.*);\s*$')


def _word_in(name, text):
    return re.search(r'(?<![\w.])' + re.escape(name) + r'\b', text) is not None


def _writes_root(name, line):
    """True when the statement may change the register `name` (anything but a plain read of it)."""
    if not _word_in(name, line):
        return False
    m = _E_ASSIGN.match(line)
    if not m:
        return True
    lhs, rhs = m.group(1), m.group(2)
    if _word_in(name, lhs):
        return True
    if ('&' + name) in rhs.replace(' ', '') or ';' in rhs or re.search(r'(?<![=!<>])=(?!=)', rhs) or '++' in rhs or '--' in rhs:
        return True
    return False


def _is_neutral(line):
    s = line.strip()
    return (not s) or s.startswith('//') or s in _E_NEUTRAL or re.match(r'^s\.Hit\(\d+\);$', s) is not None


def _e_fbodies(lines):
    """Yield (first, last) so that lines[first:last] are the statements of one f_ body."""
    i = 0
    n = len(lines)
    while i < n:
        m = _E_FUNC_START.match(lines[i])
        if not m:
            i += 1
            continue
        j = i + 1
        while j < n and not _E_FUNC_END.match(lines[j]):
            j += 1
        if m.group(1) == 'f':
            yield i + 1, j
        i = j


def _rewrite_files(t, body_fn):
    """Run body_fn(list of statements) -> (new list, count) on every f_ body of every hot copy (the files read and written
    with their line ends as they are); returns the total count."""
    total = 0
    for p in t.hot('n_*.h'):
        s = t.raw(p)
        lines = s.splitlines(keepends=True)
        out = []
        pos = 0
        changed = False
        for a, b in _e_fbodies(lines):
            new, n = body_fn(lines[a:b])
            if n:
                out.extend(lines[pos:a])
                out.extend(new)
                pos = b
                total += n
                changed = True
        if changed:
            out.extend(lines[pos:])
            t.put(p, ''.join(out))
    return total


# --- i412: one card statement for the stores a branch exit or a pointer bump cut in two ----------------------------------------
# The tree has tools/card_groups.py's groups (the plain stores, then `REX_CARD((u32)(r) + (u32)(dmin));`) and the single
# carded stores (`BANJO_HOT_STORE_D_U32_C(r, d, y);`). Those cards were made inside a straight stretch; a stretch ends at
# any `if`, label or write of the base register. Here two card events of one base register that stand apart only by
#   - `if (cond) goto L;` and `if (cond) { ctx.rN = l_rN; ...; REX_CARD_FLUSH(); return; }` (the exit marks the card first: it is
#     put inside the braces, so no path leaves with a store unmarked), and/or
#   - `rN.s64 = rN.s64 + K;` (the base moved on: the second event's offsets are counted from the first's value of the register)
# share one card statement after the second event, when all the bytes they cover lie within 4096 bytes of the lowest one (the
# rule of game-code idea 15, which card_groups.py applies: Renut counts page P + 1 as written when card P is zero, so the card
# of the lowest byte's page covers every byte of [low, low + 4096)). Exact: a card is only cleared later than before, never
# skipped: it stays before every place where the stores can be seen from another thread (a call, a return, a label, a branch
# exit). 383 merged events in Katamari's tree (the unrolled clear / copy tails of the XDK's memset and memcpy). Predictor:
# -0.02 % main, -0.03 % draw.
_E_SZ = {'U8': 1, 'U16': 2, 'U32': 4, 'U64': 8, 'F32ANY': 4, 'F64ANY': 8, 'F32BE': 4, 'F64BE': 8}
_E_SINGLE = re.compile(r'^(\s*)(BANJO_HOT_STORE_D_(U8|U16|U32|U64|F32ANY|F64ANY|F32BE|F64BE))_C\(([A-Za-z_]\w*\.(?:u8|u16|u32|u64|s8|s16|s32|s64)), (-?\d+), (.*)\);\s*$')
_E_GCARD = re.compile(r'^(\s*)REX_CARD\(\(u32\)\(([A-Za-z_]\w*\.(?:u8|u16|u32|u64|s8|s16|s32|s64))\) \+ \(u32\)\((-?\d+)\)\);\s*$')
_E_INCR = re.compile(r'^\s*([A-Za-z_]\w*)\.(s64|u64) = \1\.\2 ([+-]) (\d+);\s*$')
_E_GOTO = re.compile(r'^(\s*)if \(([^{}]*)\) (goto \w+;)\s*$')
_E_RET = re.compile(r'^(\s*)if \(([^{}]*)\) \{ ((?:ctx\.\w+ = l_\w+; )*(?:REX_CARD_FLUSH\(\); )?return; \})\s*$')
_E_BADCOND = re.compile(r'f_sub_|Native\(|REX_CALL|REX_PROMOTED_CALL|\bs\.|ctx\.|REX_TINY|__imp')


def _card_text(indent, base, lo, nl):
    return '%sREX_CARD((u32)(%s) + (u32)(%d));%s' % (indent, base, lo, nl)


def _card_merge_body(body, exits, incr):
    out = []          # statements (None = deleted)
    opened = {}       # base -> event {'kind','pos','lo','hi','root','exits'}
    exit_marks = {}   # out index of an exit line -> [card texts]
    merged = 0
    nl = '\n'
    i = 0

    def close_all():
        opened.clear()

    while i < len(body):
        line = body[i]
        if line.endswith('\r\n'):
            nl = '\r\n'
        if _is_neutral(line):
            out.append(line)
            i += 1
            continue
        ms = _E_SINGLE.match(line)
        mg = _E_GCARD.match(line) if not ms else None
        if ms and (re.search(r'[{}]|\bgoto\b|\breturn\b', ms.group(6)) or any(_writes_root(e['root'], 'x = ' + ms.group(6) + ';') for e in opened.values())):
            # a value that may write a register of an open event ends that event first (as card_groups.py does); a statement
            # expression or a jump in it is no plain store
            if re.search(r'[{}]|\bgoto\b|\breturn\b', ms.group(6)):
                close_all()
                out.append(line)
                i += 1
                continue
            for b in list(opened):
                if _writes_root(opened[b]['root'], 'x = ' + ms.group(6) + ';'):
                    del opened[b]
        if ms or mg:
            if ms:
                base, d = ms.group(4), int(ms.group(5))
                lo, hi = d, d + _E_SZ[ms.group(3)]
            else:
                base, d = mg.group(2), int(mg.group(3))
                lo, hi = d, d + 4096   # a group card covers its group (the extent is not known here: all of its page window)
            root = base.split('.')[0]
            ev = opened.get(base)
            ok = False
            if ev is not None:
                ulo, uhi = min(ev['lo'], lo), max(ev['hi'], hi)
                ok = uhi - ulo <= 4096
            if ok:
                # the earlier event gives up its card; the exits between get it
                if ev['kind'] == 'S':
                    out[ev['pos']] = out[ev['pos']].replace('_C(', '(', 1)
                else:
                    out[ev['pos']] = None
                for idx, elo in ev['exits']:
                    exit_marks.setdefault(idx, [])
                    mark = (base, elo)
                    if mark not in exit_marks[idx]:
                        exit_marks[idx].append(mark)
                merged += 1
                if ms:
                    out.append(line.replace('_C(', '(', 1))
                    # the card goes after the store and the stop check that follows it, as card_groups.py puts it
                    j = i + 1
                    if j < len(body) and body[j].strip() in _E_NEUTRAL:
                        out.append(body[j])
                        j += 1
                    out.append(_card_text(ms.group(1), base, ulo, nl))
                    opened[base] = {'kind': 'M', 'pos': len(out) - 1, 'lo': ulo, 'hi': uhi, 'root': root, 'exits': []}
                    i = j
                    continue
                out.append(_card_text(mg.group(1), base, ulo, nl))
                opened[base] = {'kind': 'G', 'pos': len(out) - 1, 'lo': ulo, 'hi': uhi, 'root': root, 'exits': []}
                i += 1
                continue
            out.append(line)
            opened[base] = {'kind': 'S' if ms else 'G', 'pos': len(out) - 1, 'lo': lo, 'hi': hi, 'root': root, 'exits': []}
            i += 1
            continue
        mi = _E_INCR.match(line)
        if mi and incr and int(mi.group(4)) < 65536 and any(e['root'] == mi.group(1) for e in opened.values()):
            k = int(mi.group(4)) * (1 if mi.group(3) == '+' else -1)
            for e in opened.values():
                if e['root'] == mi.group(1):
                    e['lo'] -= k
                    e['hi'] -= k
            out.append(line)
            i += 1
            continue
        if exits and opened:
            mgt = _E_GOTO.match(line)
            mrt = _E_RET.match(line) if not mgt else None
            m2 = mgt or mrt
            if m2 and not _E_BADCOND.search(m2.group(2)) and not any(_writes_root(e['root'], 'x = ' + m2.group(2) + ';') for e in opened.values()):
                out.append(line)
                for e in opened.values():
                    e['exits'].append((len(out) - 1, e['lo']))
                i += 1
                continue
        if _E_BREAK.search(line):
            close_all()
            out.append(line)
            i += 1
            continue
        for b in list(opened):
            if _writes_root(opened[b]['root'], line):
                del opened[b]
        out.append(line)
        i += 1
    if not merged:
        return body, 0
    # the exits: `if (c) goto L;` -> `if (c) { REX_CARD(..); goto L; }`
    for idx, marks in exit_marks.items():
        l = out[idx]
        mgt = _E_GOTO.match(l)
        cards = ' '.join('REX_CARD((u32)(%s) + (u32)(%d));' % (b, lo) for b, lo in marks)
        if mgt:
            out[idx] = '%sif (%s) { %s %s }%s' % (mgt.group(1), mgt.group(2), cards, mgt.group(3), nl)
        else:
            mrt = _E_RET.match(l)
            out[idx] = '%sif (%s) { %s %s%s' % (mrt.group(1), mrt.group(2), cards, mrt.group(3), nl)
    return [l for l in out if l is not None], merged


@edit(412, 'i412_card_merge_both', 'one card statement for the stores a branch exit or a pointer bump cut in two')
def i412_card_merge_both(t):
    return _rewrite_files(t, lambda body: _card_merge_body(body, True, True))


# --- i414: two to four visits of one straight stretch in one asm ---------------------------------------------------------------
# REX_PF_TRAIL(ea, site, 0) is `ldr p,[ctx.trail]; str entry,[p],#4; and p,p,#mask; str p,[ctx.trail]`: a load and a store
# of the ring pointer in the context at every visit, the next visit's load waiting for this one's store. Visits that follow
# each other in a stretch with nothing in between that the follower could tell apart (no call, label, branch; the registers
# of the earlier visit's address not written) become one asm: one load of the pointer, the entries stored in the same order,
# the same wrap after each, one store of the pointer. The ring holds the same entries; the follower sees the pointer move on
# by two at once instead of one then one. (The game cannot read the ring.) Up to four visits in one asm. 125 runs in
# Katamari's tree. Predictor: -0.00 % main, -0.02 % draw.
_TRAIL = re.compile(r'^(\s*)REX_PF_TRAIL\((.*), (0x[0-9A-F]+u), 0\);\s*$')
_TRAIL_EA = re.compile(r'^(?:[A-Za-z_]\w*\.u32)(?: \+ (?:-?\d+|[A-Za-z_]\w*\.u32))?$')

_TRAIL_PCH = r'''
// renut-ultimate (batch 8, idea 413): two to four visits in one asm (the ring pointer loaded and stored once)
[[gnu::always_inline]] static inline void rex_pf_trail2_([[maybe_unused]] PPCContext& c, [[maybe_unused]] u32 e1, [[maybe_unused]] u32 e2) {
#if defined(__SWITCH__) && defined(__aarch64__) && !defined(REX_TRAIL_CBZ)
  uint64_t p;
  __asm__ __volatile__("ldr %0, [%1, %2]\n\tstr %w3, [%0], #4\n\tand %0, %0, #0xfffffffffff7ffff\n\tstr %w4, [%0], #4\n\tand %0, %0, #0xfffffffffff7ffff\n\tstr %0, [%1, %2]"
                       : "=&r"(p)
                       : "r"(&c), "i"(__builtin_offsetof(PPCContext, trail)), "r"(e1), "r"(e2));
#else
  rex_pf_trail_(c, e1);
  rex_pf_trail_(c, e2);
#endif
}
[[gnu::always_inline]] static inline void rex_pf_trail3_([[maybe_unused]] PPCContext& c, [[maybe_unused]] u32 e1, [[maybe_unused]] u32 e2, [[maybe_unused]] u32 e3) {
#if defined(__SWITCH__) && defined(__aarch64__) && !defined(REX_TRAIL_CBZ)
  uint64_t p;
  __asm__ __volatile__("ldr %0, [%1, %2]\n\tstr %w3, [%0], #4\n\tand %0, %0, #0xfffffffffff7ffff\n\tstr %w4, [%0], #4\n\tand %0, %0, #0xfffffffffff7ffff\n\tstr %w5, [%0], #4\n\tand %0, %0, #0xfffffffffff7ffff\n\tstr %0, [%1, %2]"
                       : "=&r"(p)
                       : "r"(&c), "i"(__builtin_offsetof(PPCContext, trail)), "r"(e1), "r"(e2), "r"(e3));
#else
  rex_pf_trail_(c, e1);
  rex_pf_trail_(c, e2);
  rex_pf_trail_(c, e3);
#endif
}
[[gnu::always_inline]] static inline void rex_pf_trail4_([[maybe_unused]] PPCContext& c, [[maybe_unused]] u32 e1, [[maybe_unused]] u32 e2, [[maybe_unused]] u32 e3, [[maybe_unused]] u32 e4) {
#if defined(__SWITCH__) && defined(__aarch64__) && !defined(REX_TRAIL_CBZ)
  uint64_t p;
  __asm__ __volatile__("ldr %0, [%1, %2]\n\tstr %w3, [%0], #4\n\tand %0, %0, #0xfffffffffff7ffff\n\tstr %w4, [%0], #4\n\tand %0, %0, #0xfffffffffff7ffff\n\tstr %w5, [%0], #4\n\tand %0, %0, #0xfffffffffff7ffff\n\tstr %w6, [%0], #4\n\tand %0, %0, #0xfffffffffff7ffff\n\tstr %0, [%1, %2]"
                       : "=&r"(p)
                       : "r"(&c), "i"(__builtin_offsetof(PPCContext, trail)), "r"(e1), "r"(e2), "r"(e3), "r"(e4));
#else
  rex_pf_trail_(c, e1);
  rex_pf_trail_(c, e2);
  rex_pf_trail_(c, e3);
  rex_pf_trail_(c, e4);
#endif
}
#define REX_PF_TRAIL2(ea1, ea2, site, ...) rex_pf_trail2_(ctx, (u32)(ea1) >> 6, (u32)(ea2) >> 6)
#define REX_PF_TRAIL3(ea1, ea2, ea3, site, ...) rex_pf_trail3_(ctx, (u32)(ea1) >> 6, (u32)(ea2) >> 6, (u32)(ea3) >> 6)
#define REX_PF_TRAIL4(ea1, ea2, ea3, ea4, site, ...) rex_pf_trail4_(ctx, (u32)(ea1) >> 6, (u32)(ea2) >> 6, (u32)(ea3) >> 6, (u32)(ea4) >> 6)
'''
_TRAIL_VOID = '''#define REX_PF_TRAIL2(ea1, ea2, site, ...) ((void)0)
#define REX_PF_TRAIL3(ea1, ea2, ea3, site, ...) ((void)0)
#define REX_PF_TRAIL4(ea1, ea2, ea3, ea4, site, ...) ((void)0)
'''


def _trail_pch(t):
    """The pch learns the merged visits' macros; False (nothing changed) when its REX_PF_TRAIL definitions are not there once each."""
    if not t.has_pch():
        return False
    s = t.raw(t.pch)
    if 'rex_pf_trail2_' in s:
        return True
    a = '#define REX_PF_TRAIL(ea, site, ...) rex_pf_trail_(ctx, (u32)(ea) >> 6)\n'
    if s.count(a) == 0:  # (port 1850: with rules on trial the entry has their mark; a visit on trial, `.., 1)`, is not merged)
        a = a.replace(')\n', ' | REX_PF_TRIAL_(__VA_ARGS__))\n')
    b = '#define REX_PF_TRAIL(ea, site, ...) ((void)0)\n'
    if s.count(a) != 1 or s.count(b) != 1:
        return False
    t.put(t.pch, s.replace(a, a + _TRAIL_PCH).replace(b, b + _TRAIL_VOID))
    return True


def _trail_merge_body(body, maxn):
    out = []
    pend = []   # visits of the run in progress: {'pos','ea','roots','indent','site'}
    n = 0
    nl = '\n'

    def fin(k):
        """Finish the first k visits of the run as one asm (when there are at least two)."""
        nonlocal n
        sub = pend[:k]
        del pend[:k]
        if len(sub) >= 2:
            for e in sub[:-1]:
                out[e['pos']] = None
            last = sub[-1]
            out[last['pos']] = '%sREX_PF_TRAIL%d(%s, %s, 0);%s' % (
                last['indent'], len(sub), ', '.join(e['ea'] for e in sub), last['site'], nl)
            n += 1

    for line in body:
        if line.endswith('\r\n'):
            nl = '\r\n'
        if _is_neutral(line):
            out.append(line)
            continue
        m = _TRAIL.match(line)
        if m and _TRAIL_EA.match(m.group(2)):
            ea = m.group(2)
            out.append(line)
            pend.append({'pos': len(out) - 1, 'ea': ea, 'roots': set(re.findall(r'([A-Za-z_]\w*)\.u32', ea)),
                         'indent': m.group(1), 'site': m.group(3)})
            if len(pend) >= maxn:
                fin(len(pend))
            continue
        if _E_BREAK.search(line) or 'REX_PF_FAN' in line:
            fin(len(pend))
            out.append(line)
            continue
        # a statement that writes a register of an earlier visit's address ends the run at that visit (the order of the entries stays)
        k = -1
        for idx, e in enumerate(pend):
            if any(_writes_root(r, line) for r in e['roots']):
                k = idx
        if k >= 0:
            fin(k + 1)
        out.append(line)
    fin(len(pend))
    if not n:
        return body, 0
    return [l for l in out if l is not None], n


@edit(414, 'i414_trail_run4', 'two to four trail visits of a stretch in one asm')
def i414_trail_run4(t):
    if not _trail_pch(t):
        log('i414: the pch REX_PF_TRAIL definitions not found, skipped')
        return 0
    return _rewrite_files(t, lambda body: _trail_merge_body(body, 4))


# ===========================================================================================================================
# Branch hints (ideas 449, 451, 454, 456): what GCC believes about which way a branch goes, never what the code computes
# ===========================================================================================================================
# GCC's static guess for `if (c) goto L;` is "L is taken 34 %" (its goto predictor). The edits below tell it the branches whose
# shape is biased in Katamari's counted run (the generator's census, 1,283 forward conditional gotos of the top 36 functions
# that ran, taken 57 % weighted, 49 % unweighted): `__builtin_expect_with_probability(c, 1, p)` on the goto, or [[unlikely]]
# on a block. All are exact: no compiler flag, no change of any computed value. A branch that has a hint already is not hinted
# again. Only the machine copies' f_ bodies (hot/n_*.h); the o_ bodies are the guard's originals.
_F_FUNC_START = re.compile(r'^(?:(?:\[\[[\w:, ]+\]\]|BANJO_HOT_ROOT_SPEC) )?static (?:inline )?void f_sub_[0-9A-F]+\(.*\{\s*$')
_F_LABEL = re.compile(r'^(loc_[0-9A-Fa-f_]+|LOC[0-9A-Za-z_]*):\s*$')
# `if (COND) goto L;` (COND without nested braces; one level of parentheses inside)
_F_CGOTO = re.compile(r'^(\s*)if \(((?:[^()]|\([^()]*\))*)\) goto (\w+);(.*)$')
_F_CRCOND = re.compile(r'^(!?)(cr\d)\.(lt|gt|eq)$')
_F_CMP_INT = re.compile(r'\b(cr\d)\.compare<(\w+)>\((.*?),\s*(.*?),\s*xer\);')
_F_CMP_FP = re.compile(r'\b(cr\d)\.compare\(([^<>]*?),\s*([^<>]*?)\);')
_F_NUM = re.compile(r'^-?\d+u?$')
_F_EXPECT = '__builtin_expect_with_probability'


def _f_spans(L):
    out = []
    i = 0
    while i < len(L):
        if _F_FUNC_START.match(L[i]) and not L[i].rstrip().endswith(';'):
            j = i + 1
            while j < len(L) and L[j] != '}':
                j += 1
            out.append((i, j))
            i = j
        i += 1
    return out


def _prev_compare(L, i, cr, a):
    """(kind, lhs, rhs) of the compare into `cr` in the 4 lines above line i: kind 'int:<type>' or 'fp'"""
    for j in range(i - 1, max(i - 5, a), -1):
        s = L[j]
        m = _F_CMP_INT.search(s)
        if m and m.group(1) == cr:
            return ('int:' + m.group(2), m.group(3).strip(), m.group(4).strip())
        m = _F_CMP_FP.search(s)
        if m and m.group(1) == cr and '<' not in s.split('compare', 1)[1][:2]:
            return ('fp', m.group(2).strip(), m.group(3).strip())
    return None


def _f_rewrite(t, fn):
    """apply fn(L, a, b) -> number of changes to each f_ body of every machine copy; fn edits L in place"""
    n = 0
    for p in t.hot('n_*.h'):
        L = t.text(p).split('\n')
        k = 0
        for a, b in _f_spans(L):
            k += fn(L, a, b)
        if k:
            n += k
            t.put(p, '\n'.join(L))
    return n


def _hint(ind, cond, lab, rest, p):
    p = min(max(p, 0.02), 0.98)
    return '%sif (%s(%s, 1, %.3f)) goto %s;%s' % (ind, _F_EXPECT, cond, p, lab, rest)


def _is_hinted(line):
    return _F_EXPECT in line or '__builtin_expect' in line


def _cond_branches(L, a, b):
    """yield (i, indent, cond, label, rest, is_back, label line) for each plain `if (COND) goto L;` of the body that has no hint"""
    pos = {}
    for i in range(a, b):
        m = _F_LABEL.match(L[i])
        if m:
            pos[m.group(1)] = i
    for i in range(a, b):
        m = _F_CGOTO.match(L[i])
        if m and not _is_hinted(L[i]):
            ind, cond, lab, rest = m.groups()
            yield i, ind, cond, lab, rest, (lab in pos and pos[lab] < i), pos.get(lab)


def _static(t, rule):
    """rule(cond, cr match, compare, i, label line, is_back, L, a, b) -> probability or None, for each plain forward conditional goto"""
    def fn(L, a, b):
        k = 0
        for i, ind, cond, lab, rest, is_back, tgt in _cond_branches(L, a, b):
            if is_back:
                continue
            m = _F_CRCOND.match(cond.strip())
            cmp_ = _prev_compare(L, i, m.group(2), a) if m else None
            p = rule(cond.strip(), m, cmp_, i, tgt, is_back, L, a, b)
            if p is None:
                continue
            L[i] = _hint(ind, cond, lab, rest, p)
            k += 1
        return k
    return _f_rewrite(t, fn)


@edit(451, 'i451_zero_compare_neutral', 'x == 0 / x != 0: probability .5 on the goto')
def i451_zero_compare_neutral(t):
    """x == 0 / x != 0 (a compare with a literal 0): the census has them taken 40 - 57 %, GCC says 34 % -> probability .5 (it
    keeps the code in the order the game wrote it). 16,320 sites. Predictor: main -0.25 %, draw -1.36 %."""
    def rule(cond, m, cmp_, i, tgt, back, L, a, b):
        if not m or m.group(3) != 'eq' or not cmp_ or not cmp_[0].startswith('int:'):
            return None
        return 0.5 if cmp_[2].strip().rstrip('u') in ('0',) else None
    return _static(t, rule)


@edit(449, 'i449_fp_compare_taken', 'the branch after a floating compare: probability .7')
def i449_fp_compare_taken(t):
    """the branch after a floating compare (`cr.compare(f1, f2)`): taken 70 - 94 % in the census over 127 branches (the tests
    are mostly 'is it zero' skips of work) -> probability .7. 2,333 sites. Predictor: neutral (-0.01 % main)."""
    def rule(cond, m, cmp_, i, tgt, back, L, a, b):
        return 0.7 if cmp_ and cmp_[0] == 'fp' else None
    return _static(t, rule)


@edit(454, 'i454_cas_retry_expect', 'the compare-and-swap retry: probability .05 / .95')
def i454_cas_retry_expect(t):
    """a compare-and-swap's own flag: `crN.eq = REX_GUEST_CAS_C(...)` (stwcx.) then `if (!crN.eq) goto retry;`: the
    reservation is nearly always still held -> probability .05 for `!eq`, .95 for `eq`. 960 sites. Predictor: neutral."""
    def fn(L, a, b):
        k = 0
        for i, ind, cond, lab, rest, is_back, tgt in _cond_branches(L, a, b):
            m = _F_CRCOND.match(cond.strip())
            if not m or m.group(3) != 'eq':
                continue
            if not any(('%s.eq = REX_GUEST_CAS' % m.group(2)) in L[j] for j in range(max(a, i - 3), i)):
                continue
            L[i] = _hint(ind, cond, lab, rest, 0.05 if m.group(1) == '!' else 0.95)
            k += 1
        return k
    return _f_rewrite(t, fn)


def _match_brace(s, i):
    """index just after the {...} block that starts at s[i] == '{'"""
    d = 0
    while i < len(s):
        if s[i] == '{':
            d += 1
        elif s[i] == '}':
            d -= 1
            if d == 0:
                return i + 1
        i += 1
    return -1


def _match_paren(s, i):
    d = 0
    while i < len(s):
        if s[i] == '(':
            d += 1
        elif s[i] == ')':
            d -= 1
            if d == 0:
                return i + 1
        i += 1
    return -1


def _promoted_chain(line):
    """`if (REX_PROMOTED_IS(..)) [[likely]] { A } else if (REX_PROMOTED_IS(..)) { B } ... else { C }` -> every arm after the
    first [[unlikely]]; returns the new line or None"""
    start = line.find('if (REX_PROMOTED_IS(')
    if start < 0:
        return None
    out = line[:start]
    s = line
    i = start
    first = True
    changed = False
    while True:
        # s[i:] starts with "if ("
        e = _match_paren(s, i + 3)
        if e < 0:
            return None
        out += s[i:e]
        rest = s[e:]
        m = re.match(r'\s*(\[\[likely\]\]\s*)?\{', rest)
        if not m:
            return None
        bstart = e + m.end() - 1
        bend = _match_brace(s, bstart)
        if bend < 0:
            return None
        if first:
            out += s[e:bend]
        else:
            out += ' [[unlikely]] ' + s[bstart:bend] if '[[unlikely]]' not in s[e:bstart] else s[e:bend]
            changed = True
        first = False
        tail = s[bend:]
        m2 = re.match(r'(\s*else\s*)(if \(REX_PROMOTED_IS\()', tail)
        if m2:
            out += m2.group(1)
            i = bend + len(m2.group(1))
            continue
        m3 = re.match(r'(\s*else\s*)\{', tail)
        if m3:
            cstart = bend + len(m3.group(1))
            cend = _match_brace(s, cstart)
            if cend < 0:
                return None
            out += m3.group(1) + '[[unlikely]] ' + s[cstart:cend]
            changed = True
            out += s[cend:]
            return out if changed else None
        out += tail
        return out if changed else None


@edit(456, 'i456_promoted_tail_unlikely', "the promoted-call chain's later arms [[unlikely]]")
def i456_promoted_tail_unlikely(t):
    """the promoted-call chain `if (target == A) [[likely]] {..} else if (target == B) {..} else {..}` (the last arm is the
    shared RexCallTarget, 'under a tenth of the site's calls', game-code idea 248): the later arms [[unlikely]] (only the first
    had a hint). 3,966 sites. Predictor: neutral (+0.01 % main)."""
    def fn(L, a, b):
        k = 0
        for i in range(a, b):
            if 'REX_PROMOTED_IS(' in L[i] and L[i].lstrip().startswith('if (REX_PROMOTED_IS('):
                tx = _promoted_chain(L[i])
                if tx and tx != L[i]:
                    L[i] = tx
                    k += 1
        return k
    return _f_rewrite(t, fn)


# ===========================================================================================================================
# The step
# ===========================================================================================================================
def _names(text):
    return [x.strip() for x in (text or '').split(',') if x.strip()]


def _matches(token, number, name):
    token = token.lower()
    return token in (name, 'i%d' % number, str(number))


def select(wanted='', off='', environ=None):
    """The edits to run, in order. `wanted`: a comma list (an idea number, 'i310' or the full name) or '' for all, '0' for none
    (RENUT_CODEGEN_BATCH8); `off`: edits to leave out (RENUT_CODEGEN_BATCH8_OFF). An unknown name stops with an error."""
    wanted = wanted.strip()
    if wanted == '0':
        return []
    want = _names(wanted)
    skip = _names(off)
    for token in want + skip:
        if not any(_matches(token, n, name) for n, name, _l, _f in EDITS):
            sys.exit('codegen_batch8: no edit "%s" (--list names them)' % token)
    return [e for e in EDITS
            if (not want or any(_matches(tk, e[0], e[1]) for tk in want))
            and not any(_matches(tk, e[0], e[1]) for tk in skip)]


STAMP = 'codegen_batch8.stamp'


def _digest(t):
    """One hash of the files the edits can change (the pch and hot/*.h), as they are in memory now."""
    h = hashlib.sha256()
    for p in [t.pch] + t.hot('*.h'):
        if os.path.isfile(p):
            h.update(os.path.basename(p).encode() + b'\0' + t.on_disk(p) + b'\0')
    return h.hexdigest()


def _read_stamp(gen):
    try:
        with open(os.path.join(gen, STAMP), encoding='utf-8') as f:
            lines = f.read().split('\n')
        return lines[0].replace('edits: ', '', 1), lines[1].replace('digest: ', '', 1)
    except (OSError, IndexError):
        return None


def apply(gen, edits=None, verbose=True):
    """Run the edits on the generated folder `gen` (all of them by default); returns {name: places}. The files are written
    at the end, only those whose text changed. An edit that raises is taken back whole and reported (the rest still run).

    A second run on the tool's own output is a no-op: the end of a run leaves `codegen_batch8.stamp` beside the generated files
    (the names of the edits and a hash of the pch and hot/*.h as the run left them). Every edit is idempotent by itself, with one
    order effect: i297's group cards, run again after i412 has merged cards, would lower 282 of i412's cards (in the tested
    order i297 runs first and never sees them). The stamp keeps a repeat run from doing that. A tree that is not the stamped one
    (generated again, or its hot copies made again by post_codegen.py: the pch keeps its edits then) runs as usual, and
    the pch edits find their markers. A stamped tree met with other switches is refused: generate the code again."""
    t = Tree(gen)
    edits = EDITS if edits is None else edits
    names = ','.join('i%d' % e[0] for e in edits)
    stamp = _read_stamp(t.gen)
    digest = _digest(t) if stamp else None
    if stamp and stamp[1] == digest:
        if stamp[0] == names:
            if verbose:
                log('this tree is the output of the last run (%s): nothing to do' % STAMP)
            return {}
        sys.exit('codegen_batch8: this tree holds the output of a run with other switches (%s): generate the code again '
                 'first (or put the switches back)' % stamp[0])
    done = {}
    for number, name, _line, fn in edits:
        start = time.monotonic()
        t.begin()
        try:
            n = fn(t)
        except Exception as exc:   # an unexpected shape of the text: the edit is skipped whole
            t.rollback()
            log('i%d %s FAILED, taken back: %s: %s' % (number, name, type(exc).__name__, exc))
            done[name] = None
            continue
        t.commit()
        done[name] = n
        if verbose:
            log('i%d %s: %s places (%.1f s)' % (number, name, n, time.monotonic() - start))
    written = t.flush()
    if verbose:
        log('%d files written' % written)
    if written and all(v is not None for v in done.values()):
        with open(os.path.join(t.gen, STAMP), 'w', encoding='utf-8', newline='\n') as f:
            f.write('edits: %s\ndigest: %s\n' % (names, _digest(t)))
    return done


def main():
    ap = argparse.ArgumentParser(description='game-code batch 8: 27 universal codegen edits of the finished generated tree')
    ap.add_argument('--gen', help='the generated folder (app/generated)')
    ap.add_argument('--list', action='store_true', help='name the edits and stop')
    ap.add_argument('--only', help='run only these edits (as RENUT_CODEGEN_BATCH8)')
    ap.add_argument('--skip', help='leave these edits out (as RENUT_CODEGEN_BATCH8_OFF)')
    a = ap.parse_args()
    if a.list:
        for number, name, line, _fn in EDITS:
            print('i%-4d %-34s %s' % (number, name, line))
        return
    if not a.gen:
        ap.error('--gen is required')
    wanted = a.only if a.only is not None else os.environ.get('RENUT_CODEGEN_BATCH8', '')
    off = (a.skip or '') + ',' + os.environ.get('RENUT_CODEGEN_BATCH8_OFF', '')
    edits = select(wanted, off)
    if not edits:
        log('off (RENUT_CODEGEN_BATCH8=0 or every edit left out): nothing changed')
        return
    if not os.path.isdir(os.path.join(a.gen, 'hot')):
        log('no hot folder in %s: only the pch edits can apply' % a.gen)
    apply(a.gen, edits)


if __name__ == '__main__':
    main()
