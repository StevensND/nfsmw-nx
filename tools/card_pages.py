#!/usr/bin/env python3
"""renut-ultimate (2026-12-27, ports 1288, 1560, 1561): the pages a function's guest stores write to and the store cards marked for them. A module of tools/card_spill.py
(which gives a store without a card one) and of tools/tests/card_pages_test.py (which says what it asks for and tries it on made-up text).

scan(path, hot, text): each function is cut into statements and blocks; registers are followed as sums (an unknown start + a constant) through the blocks and joins; each guest
store puts its bytes on a list, each mark that comes behind it takes off the bytes it speaks for. A byte b is spoken for by a mark m <= b with b - m <= KSPILL, or by two marks
m1 <= b <= m2 no further than 4 KB apart (b's page is then m1's or m2's). What is still on the list at a call out of the function's own members, at an order for other threads or
at a return is a finding: 'front' (only a mark further in front), 'behind' (only one behind the byte), 'none' (no mark on this way), 'order' (the mark stands in front of its
store), 'unknown' (a statement it cannot read that may store). own_marks(path, hot, text): the text with a mark of its own behind every store found.

  python tools/card_pages.py --gen app/generated [--jobs N]     card_spill.py's last step: writes those marks into the tree's functions (hot/n_*.h: the f_ form that runs;
*_recomp.*.cpp). What it cannot settle it prints and lists in <gen>/card_holes.txt, and tools/reset_guard.py takes no loop of a tree with that file. A second run writes nothing."""
import argparse, bisect, collections, functools, glob, heapq, multiprocessing, os, re, sys

KSPILL = 256
SIZE = {'U8': 1, 'U16': 2, 'U32': 4, 'U64': 8, 'F32BE': 4, 'F32ANY': 4, 'F64BE': 8, 'F64ANY': 8, 'F32X2BE': 8, 'V128': 16}
SP = (('sp',), 0)

# ---- numbers: an address as (unknown parts, constant) -------------------------------------------------------------------------------------------------------------------------
_CAST = re.compile(r'\((?:u32|uint32_t|u64|uint64_t|int32_t|int64_t|s32|s64|size_t|uintptr_t)\)|\b(?:u32|uint32_t|u64|uint64_t|int32_t|int64_t)(?=\()|\bREX_(?:RQ|KA|ONE_SUM|SUM_ONE|LOW_|DEAD_DEF)(?=\()')
_MASK = re.compile(r'\s*&\s*(?:~\s*(?:0x[137Ff]|1|3|7|15|0x7[Ff]|127)u?|0xFFFFFFF0u?|0xFFFFFF80u?)(?![\w.])')
_TERM = re.compile(r'\s*(?:(-?(?:0x[0-9A-Fa-f]+|\d+))(?:[uUlL]*)|((?:ctx\.)?[A-Za-z_]\w*)(?:\.(u32|s32|u64|s64))?)(?![\w.(])')
_R1 = re.compile(r'(?:ctx\.)?(?:l_|ll_|t_|m_)?r1l?$')
_RQ = re.compile(r'\bREX_(?:RQ(?:EZ|[EZHN])?|U32Z)\(((?:ctx\.|l_|ll_|t_|m_)?r\d+l?|(?:x|y|rex_t)_r\d+_)(?:, (?:\d+|rex_hs?_\w+))?\)')   # (batch 9: a register read as a host pointer's index; batch 10's 5426: its upper half is zero, 5464 and 5467: its host pointer beside it; batch 11's x_r6_, y_r6_ and rex_t_r6_: locals that stand for ctx.r6 for a while)


# a member's running form: f_sub_82AB0000, or f_ and the name the game's functions list gives it (f_rex_XMemCpy); it goes by its address or that name here
_MEMBER = re.compile(r'f_(?:sub_([0-9A-F]{8})|([A-Za-z_]\w*))$')
def member_name(f): m = _MEMBER.match(f); return m.group(1) or m.group(2)


def split_args(s):
    """the arguments of a macro's text, split at the commas outside brackets"""
    out, d, at = [], 0, 0
    for i, c in enumerate(s):
        if c in '([{': d += 1
        elif c in ')]}': d -= 1
        elif c == ',' and d == 0: out.append(s[at:i].strip()); at = i + 1
    out.append(s[at:].strip()); return out


def call(s, name=None):
    """(name, arguments, rest) of a text that is one macro or function call from its start, or None"""
    m = re.match(r'\s*([A-Za-z_][\w:]*(?:<[^;(){}]*>)?)\(', s)
    if not m or name and m.group(1) != name: return None
    d = 0
    for i in range(m.end() - 1, len(s)):
        if s[i] == '(': d += 1
        elif s[i] == ')':
            d -= 1
            if d == 0: return m.group(1), split_args(s[m.end():i]), s[i + 1:].strip()
    return None


@functools.lru_cache(1 << 18)
def linear(e):
    """(names, constant) of a sum of registers and constants, a name that is taken away as '-name'; 'stack'; None"""
    e = e.strip()
    if re.search(r'\bREX_(?:R1(?:EZ|[PEZ])?|SD)\(', e): return 'stack'
    c = call(e, 'REX_STACK_VEC_EA')
    if c and not c[2]: return linear(c[1][2]) or 'stack'
    e = _MASK.sub('', _CAST.sub('', e)); names, k, sign, base, up, i, n, want = [], 0, 1, 1, [], 0, len(e), True
    while i < n:
        ch = e[i]
        if ch in ' \t': i += 1; continue
        if ch == '(' and want: up.append(base); base *= sign; sign = 1; i += 1; continue
        if ch == ')' and not want and up: base = up.pop(); i += 1; continue
        if want:
            m = _TERM.match(e, i)
            if m:
                if m.group(1) is not None: k += base * sign * int(m.group(1), 0)
                else: names.append(m.group(2) if base * sign > 0 else '-' + m.group(2))
                i = m.end(); want = False; sign = 1; continue
            if ch != '-': return None
            sign = -sign; i += 1; continue
        if ch not in '+-': return None
        sign = 1 if ch == '+' else -1; i += 1; want = True
    return None if want or up else (tuple(names), k)


def s32(k): k &= 0xFFFFFFFF; return k - (1 << 32) if k >> 31 else k


# ---- a statement as events ---------------------------------------------------------------------------------------------------------------------------------------------------
# ('set', name, sum or None)  ('store', sum, bytes, own mark)  ('mark', sum)  ('out',)  ('member', address, arguments)  ('odd', text)
_ST = re.compile(r'(?:BANJO_HOT|REX)_STORE_(D_)?(U8|U16|U32|U64|F32BE|F32ANY|F64BE|F64ANY|F32X2BE)(_C)?$')
_REG = r'(?:ctx\.)?(?:l_|ll_|t_|rex_)?(?:r\d+l?|ea|temp|ctr|c[a-z]\d+)'
_ASSIGN = re.compile(r'\s*(?:(?:const|\[\[maybe_unused\]\])\s+)*(?:(?:PPCRegister|uint32_t|u32|u64|uint64_t|auto)\s*(&)?\s*)?((?:ctx\.)?[A-Za-z_]\w*)(?:\.(\w+))?\s*(=|\+=|-=|\|=|&=|\^=|<<=|>>=)(?!=)\s*(.*)$', re.S)
_ANYSET = re.compile(r'((?:ctx\.)?[A-Za-z_]\w*)(?:\.\w+)?(?:\[[^\]]*\])?\s*(?:[-+|&^]|<<|>>)?=(?!=)')
_STEP = re.compile(r'(?:\+\+|--)\s*((?:ctx\.)?\w+)|((?:ctx\.)?\w+)(?:\.\w+)?(?:\+\+|--)')
_BARE = re.compile(r'(?<![\w.])((?:l_|ll_|t_)?r\d+l?|(?:x|y|rex_t)_r\d+_|ctx\.r\d+)\b(?!\s*[.=\w(])')
_OUT = re.compile(r'\b(?:sub_[0-9A-F]{8}\(|__imp__\w+|REX_CALL(?!_FWD_)\w*\(|REX_TINY\(|\w*Native\(|__savegprlr|__restgprlr|ppc_trap\(|\w+\(ctx, base\b)')
_SYNC = re.compile(r'\b(?:REX_MM_LOAD\w*|REX_GUEST_\w*(?:SYNC|EIEIO)|__sync_synchronize|lwsync|REX_SYNC\w*|REX_LWSYNC\w*|REX_EIEIO\w*|atomic_thread_fence|__atomic_thread_fence)\b')
_STORELIKE = re.compile(r'\b(?!simde_mm_store_(?:ps|ss|si128)\b)\w*(?:STORE|STV[LR]X|DCBZ|Dcbz|_CAS|MEMCPY|MEMSET|memcpy|memset|memmove|vst1|vst2|vst3|vst4|storeu|store_|BULK|InterlockedAdd|SKIP_COPY|SKIP_STRCPY|ToBigEndian|UNALIGNED)\w*\s*\(')
_QUIET = re.compile(r'\b(?:REX_STACK_VEC_CARD|REX_CARD_FLUSH(?:_G)?|REX_LOAD_UNALIGNED\w*|\w*LoadUnaligned\w*|REX_LEAF_STORE|REX_SILENT_\w+|REX_INTERLOCKED_SOON|REX_SINGLE_AS_STORED|REX_HOLD)\(')   # (.. SINGLE_AS_STORED: a value rounded, no store)


_ON = re.compile(r'\+\s*(0x[0-9A-Fa-f]+|\d+)[uU]?$')


def host(e):
    """the guest address of a host pointer's text: REX_RAW_ADDR(sum), REX_ADDR_D(r, d); 'stack'; None"""
    e = re.sub(r'^\s*(?:\((?:[\w:]+\s*\*+|void\s*\*)\)\s*|reinterpret_cast<[^>]*>\s*)*', '', e.strip())
    # Port 2096 (rr6-nx, 2026-12-29): (REX_RAW_ADDR(X) + 16), a byte pointer moved on, in brackets of its own and with no cast in them (a cast would make the number blocks, not bytes).
    c = call('x' + e) if e.startswith('(') else None
    c = call(e[1:-1].strip()) if c and not c[2] else None
    if c and c[0] == 'REX_RAW_ADDR' and (m := _ON.match(c[2].strip())): a = linear(c[1][0]); return a if a in (None, 'stack') else (a[0], a[1] + int(m[1], 0))
    while e.startswith('(') and call('x' + e) and not call('x' + e)[2]: e = re.sub(r'^\s*\((?:[\w:]+\s*\*+)\)', '', e[1:-1].strip()).strip()
    c = call(e)
    if not c or c[2]: return None
    if c[0] == 'REX_RAW_ADDR': return linear(c[1][0])
    if c[0] == 'REX_ADDR_D': a = linear(c[1][0]); d = linear(c[1][1]); return a if a in (None, 'stack') else (a[0], a[1] + d[1]) if d and d != 'stack' and not d[0] else None
    if c[0] in ('REX_STACK_VEC', 'REX_STACK_ADDR'): return 'stack'
    return None


def commas(s):
    p = split_args(s); return p if len(p) > 1 else None


@functools.lru_cache(1 << 18)
def events(t):
    t = _RQ.sub(r'\1.u32', t.strip())
    if not t or t == '(void)0': return ()
    ev = []
    def store(a, n, own):
        if a == 'stack': return
        ev.append(('odd', t) if a is None else ('store', a, n, own))
    def part(q):
        q = q.strip(); c = call(q); rest = q
        if c and not c[2]:
            f, A, _ = c
            if f.startswith('BANJO_HOT_STORE_B_') and len(A) == 4: f = f.replace('_B_', '_D_'); A = A[1:]   # (batch 10's 5456: base + d made once; what is left names the register and d)
            m = _ST.match(f)
            if f in ('REX_DEAD_SAVE', 'REX_DEAD_LR_SAVE', 'REX_CHAIN_STORE', 'REX_MEMCPY_CONST', 'REX_MEMSET_CONST', 'REX_STACK_RANGE', 'REX_LEAF_STORE') or f.startswith('REX_MM_STORE'):
                if 'MEM' in f: ev.append(('out',))
                return
            if f in ('void',): return
            if m and m.group(1) and len(A) >= 3:
                a = linear(A[0]); d = linear(A[1]); a = a if a in (None, 'stack') else (a[0], a[1] + d[1]) if d and d != 'stack' and not d[0] else None
                store(a, SIZE[m.group(2)], bool(m.group(3))); rest = ' '.join(A[2:])
            elif m and not m.group(1) and len(A) >= 2: store(linear(A[0]), SIZE[m.group(2)], bool(m.group(3))); rest = ' '.join(A[1:])
            elif f in ('simde_mm_store_si128', 'simde_mm_storeu_si128', 'memset', 'vst1q_u8', 'vst1_u8', 'REX_SL4_STORE', 'REX_SL2_STORE', 'REX_SP_STORE'):
                h = host(A[0])
                if h is None and f == 'simde_mm_store_si128' and re.search(r'\.\w+$', A[0]): pass
                elif f == 'simde_mm_store_si128': store(h, 1, False)      # (a whole aligned block: all of it on the page of the address before its mask)
                elif f == 'memset': store(h, 1 if A[2].rstrip('u') in ('128', '32') else 1 << 20, False)
                else: store(h, 8 if f in ('vst1_u8', 'REX_SL2_STORE') else 16, False)
                rest = ' '.join(A[1:])
            elif f in ('REX_DCBZ128', 'REX_DCBZ'): store(linear(A[0]), 1, False); return
            elif f in ('REX_STVLX', 'REX_STVRX', 'REX_STVLX_C', 'REX_STVRX_C'): store(linear(A[0]), 1, f.endswith('_C')); return   # (ea to its block's end, the block's start to ea: ea's page)
            elif f == 'REX_STORE_UNALIGNED': store(linear(A[0]), 16, True); return
            elif f == 'REX_STORE_RUN2': d = linear(A[4]); a = linear(A[3]); store((a[0], a[1] + d[1]) if a not in (None, 'stack') and d else a, SIZE.get(A[1], 8), False); rest = ' '.join(A[5:])
            elif f in ('REX_STORE_WORDS_UP', 'REX_STORE_SINGLES_UP'): d = linear(A[1]); a = linear(A[0]); store((a[0], a[1] + d[1]) if a not in (None, 'stack') and d else a, 4 * int(A[4]), False); return   # (batch 9's 5536b: n words one after the other)
            elif f.startswith('REX_BULK_FILL'): store(linear(A[0]), 1, True); rest = ''    # (looks at the card of every page it touched: all_macros below asks for that loop)
            elif f == 'REX_CARD_PAIR' and len(A) == 2:   # (batch 10's 5477: the group's first byte and its last)
                a = linear(A[0])
                for d in (0, int(A[1])): ev.append(('mark', (a[0], a[1] + d)) if a not in (None, 'stack') else ('odd', t) if a is None else ('set', '', None))
                return
            elif f == 'REX_CARD' or re.match(r'REX_CARDS\d$', f):
                for a in A: a = linear(a); ev.append(('mark', a) if a not in (None, 'stack') else ('odd', t) if a is None else ('set', '', None))
                return
            elif f in ('REX_SKIP_COPY', 'REX_SKIP_STRCPY'):
                if A[4 if f == 'REX_SKIP_COPY' else 3] != '1': store(linear(A[0]), 1 << 20, False)   # (0: the loop's stores have no mark, a buffer on the stack; REX_SD: see scan)
                ev.append(('moved', re.sub(r'^REX_SD\((.*)\)$', r'\1', A[0]))); ev.append(('moved', A[1]))
                if f == 'REX_SKIP_COPY': ev.append(('set', A[2], None))
                return
            elif f == 'REX_SKIP_STRLEN' and len(A) == 1: ev.append(('moved', A[0])); return
            elif f in ('REX_INTERLOCKED_ADD', 'REX_INTERLOCKED_SET'):
                if A[-1] != 'REX_CARD': ev.append(('odd', t))
                rest = ' '.join(A[:-1])
            elif f == 'REX_LOOP_LOCAL': ev.append(('set', A[1], None)); return
            elif f == 'REX_LOOP_IN': ev.append(('set', A[0], linear(A[1]))); return
            elif f == 'REX_LOOP_OUT': ev.append(('set', A[1], linear(A[0]))); return
            elif _MEMBER.match(f) and A[:3] == ['ctx', 'base', 's']: ev.append(('member', member_name(f), tuple(A[3:]))); return
        if _OUT.search(rest): ev.append(('out',))
        elif _SYNC.search(rest): ev.append(('sync',))
        m = _ASSIGN.match(rest) if rest is q else None
        if m and not _STORELIKE.search(_QUIET.sub('(', rest)):
            ref, x, fld, op, e = m.groups(); v = linear(e) if op == '=' and fld in (None, 'u64', 's64', 'u32', 's32') else None
            if op in ('+=', '-=') and fld in ('u64', 's64', 'u32'):
                k = linear(e); v = ((x,), k[1] if op == '+=' else -k[1]) if k and k != 'stack' and not k[0] else None
            for y in _ANYSET.findall(e): ev.append(('set', y, None))
            for a, b in _STEP.findall(e): ev.append(('set', a or b, None))
            for y in _BARE.findall(e):
                if v is None: ev.append(('set', y, None))
            if x == 'rex_card_run' and v not in (None, 'stack') and v[0]: ev.append(('hold', x, v)); ev.append(('hand',))
            if x[:6] == 'rex_cj' and v not in (None, 'stack') and v[0]: ev.append(('hold', x, v))
            ev.append(('set', x, v))
            if ref: ev.append(('ref', x))
            return
        # (port 2096: a function of the game that has a name, rex_j_memcpy(ctx, base), is a call out, whatever its name says; its own body is read where it stands)
        cas = re.sub(r'\bREX_GUEST_CAS_C\(', '(', _QUIET.sub('(', re.sub(r'\brex_\w+(?=\(ctx, base\))', 'f', rest)))
        if _STORELIKE.search(re.sub(r'simde_mm_store_(?:si128|ps|ss)\((?:\(\w+\*\))?(?:ctx\.)?\w+\.\w+', '(', cas)): ev.append(('odd', t))
        for y in _ANYSET.findall(rest): ev.append(('set', y, None))
        for a, b in _STEP.findall(rest): ev.append(('set', a or b, None))
        for y in _BARE.findall(rest): ev.append(('set', y, None))
        m = re.match(r'\s*(?:PPC\w*Register|uint32_t|uint64_t|u32|u64)\s+(\w+)(?:\{\})?$', rest)
        if m: ev.append(('set', m.group(1), None))
    p = commas(t) if not _ASSIGN.match(t) else None
    front = None
    for q in p or [t]:
        k = len(ev); part(q)
        if p:
            for x in ev[k:]:
                if x[0] == 'mark': front = x
                elif x[0] == 'store' and front and front[1] == x[1] and not x[3]: ev.append(('early', t)); ev.append(front); front = None
    return tuple(ev)


# ---- a function's text as blocks ---------------------------------------------------------------------------------------------------------------------------------------------
_VB = re.compile(r'(\bif \(s\.Note\(\(u32\)\((\w+)\), 16\)\) simde_mm_store_si128\()(\(simde__m128i\*\)\(rex_vb\d+ \+ \(-?\d+\)\))(?=,)')   # (batch 10's 808b: a vector store off a run's host pointer; the look in front of it names its guest address)
_DROP = re.compile(r'(?:\belse\s+)?\bif \(s\.(?:Stopped|Open)\(\)\) return;|\bREX_CARD_RUN_DECL(?:_G)?\b|\[\[(?:un)?likely\]\]')
def _by_look(s): return _VB.sub(lambda m: m[1] + ('REX_RAW_ADDR(%s)' % m[2]).ljust(len(m[3])), s) if 'rex_vb' in s else s   # (as long as before)
_LAB = re.compile(r'([A-Za-z_]\w*)\s*:(?!:)')
_WORD = re.compile(r'[A-Za-z_]\w*')


# Port 2096: a jump table as computed gotos (tools/switch_goto.py): `static const void* const rex_jt_X[N] = { &&loc_A, .. };`, then `goto *rex_jt_X[index];` anywhere in the function.
_TABLE = re.compile(r'\bstatic const void\s*\*\s*const (\w+)\[\d*\]\s*=\s*\{([^{}]*)\}')
_ASM_GOTO = re.compile(r'__asm__\s*(?:(?:__)?volatile(?:__)?\s*)?goto\s*\(')
_BY_TABLE = re.compile(r'\*\s*(\w+)\s*\[[\w.]+\]$')


class Block:
    __slots__ = ('ev', 'to')
    def __init__(b): b.ev, b.to = [], []


class Odd(Exception): pass


def strip(L):
    """the lines without comments; preprocessor lines stay lines of their own"""
    s = '\n'.join(L)
    if '//' in s and '"' in s: s = re.sub(r'"(?:[^"\\\n]|\\.)*"', '""', s)
    if '/*' in s: s = re.sub(r'/\*.*?\*/', lambda m: '\n' * m.group(0).count('\n'), s, flags=re.S)
    return _by_look(_DROP.sub('', re.sub(r'//[^\n]*', '', s)))


def graph(s, line0, ends=False):
    """blocks of the body text s; every event with the number of its line (ends: with the place of its statement's semicolon, None in a condition)"""
    B = [Block()]; cur = B[0]; lab = {}; pend = []; pp = []; brk = []; n = len(s); i = 0
    nl = [m.start() for m in re.finditer('\n', s)]
    def line(i): return line0 + bisect.bisect_left(nl, i)
    def new(*frm):
        b = Block(); B.append(b)
        for f in frm:
            if f is not None: f.to.append(b)
        return b
    def ws(i):
        nonlocal cur
        while i < n:
            if s[i] in ' \t\r\n;': i += 1; continue
            if s[i] == '#':
                j = s.find('\n', i); j = n if j < 0 else j
                while s[j - 1] == '\\' and j < n: j = s.find('\n', j + 1); j = n if j < 0 else j
                w = s[i + 1:j].strip()
                if w.startswith('if'): pp.append([cur, [], False]); cur = new(cur)
                elif w.startswith('el') and pp: pp[-1][1].append(cur); cur = new(pp[-1][0]); pp[-1][2] |= w.startswith('else')
                elif w.startswith('endif') and pp: h, E, full = pp.pop(); cur = new(*(E + [cur] + ([] if full else [h])))
                i = j; continue
            return i
        return i
    def paren(i):
        d = 0
        for j in range(i, n):
            if s[j] == '(': d += 1
            elif s[j] == ')':
                d -= 1
                if d == 0: return j + 1
        raise Odd('brackets')
    def put(t, i, j=None):
        k = j if ends else line(i)
        for e in events(' '.join(t.split())): cur.ev.append((k, e))
    def stmt(i):
        nonlocal cur
        i = ws(i)
        if i >= n: return i
        if s[i] == '{':
            i += 1
            while True:
                i = ws(i)
                if i >= n: raise Odd('no end of a block')
                if s[i] == '}': return i + 1
                i = stmt(i)
        m = _WORD.match(s, i); w = m.group(0) if m else ''
        if w == 'if':
            j = s.index('(', i); k = paren(j); put(s[j + 1:k - 1], j); h = cur; cur = new(h); k = stmt(k); e = cur; z = ws(k)
            if s.startswith('else', z) and not s[z + 4:z + 5].isalnum(): cur = new(h); k = stmt(z + 4); cur = new(e, cur)
            else: cur = new(e, h)
            return k
        if w in ('while', 'for'):
            j = s.index('(', i); k = paren(j); h = cur = new(cur); put(s[j + 1:k - 1].replace(';', ' , ') if w == 'for' else s[j + 1:k - 1], j); x = new(h); brk.append(x); cur = new(h); k = stmt(k); cur.to.append(h); brk.pop(); cur = x; return k
        if w == 'do':
            h = cur = new(cur); x = Block(); B.append(x); brk.append(x); k = ws(stmt(i + 2)); brk.pop(); j = s.index('(', k); k = paren(j); put(s[j + 1:k - 1], j); cur.to += [h, x]; cur = x; return k
        if w == 'switch':
            j = s.index('(', i); k = paren(j); put(s[j + 1:k - 1], j); h = cur; x = Block(); B.append(x); brk.append((x, h)); cur = Block(); B.append(cur); k = stmt(k); brk.pop(); cur.to.append(x); h.to.append(x); cur = x; return k
        if w in ('case', 'default'):
            j = s.index(':', i); h = next((b[1] for b in reversed(brk) if isinstance(b, tuple)), None)
            if h is None: raise Odd('a case outside a switch')
            cur = new(cur, h); return j + 1
        if w == 'break':
            b = brk[-1]; cur.to.append(b[0] if isinstance(b, tuple) else b); cur = Block(); B.append(cur); return s.index(';', i) + 1
        if w == 'continue': raise Odd('continue')
        if w == 'goto': j = s.index(';', i); pend.append((cur, s[i + 4:j].strip())); cur = Block(); B.append(cur); return j + 1
        if w == 'REX_TGOTO': j = s.index('(', i); k = paren(j); pend.append((cur, s[j + 1:k - 1].strip())); cur = Block(); B.append(cur); return s.index(';', k) + 1   # (banjo-nx: tools/switch_goto.py's goto in a repeated table jump, by a macro)
        if w == 'return': j = s.index(';', i); put(s[i + 6:j], i); cur.ev.append((line(i), ('ret',))); cur = Block(); B.append(cur); return j + 1
        m = _LAB.match(s, i)
        if m: cur = new(cur); lab[m.group(1)] = cur; return m.end()
        d = 0; j = i
        while j < n:
            c = s[j]
            if c in '([{': d += 1
            elif c in ')]}':
                d -= 1
                if d < 0: raise Odd('brackets')
            elif c == ';' and d == 0: break
            elif c == '\n' and d == 0 and s[j + 1:j + 2] == '#': raise Odd('a statement over a preprocessor line')
            j += 1
        put(s[i:j], i, j)
        if 'loc_' in s[i:j] and not _TABLE.match(s, i):   # (port 2098: whatever else names a label may jump there; what is not known to is said, never passed over)
            if not _ASM_GOTO.match(s, i):
                if not ends: raise Odd('a jump it does not know: ' + ' '.join(s[i:j].split())[:120])
            else: pend.extend((cur, x) for x in dict.fromkeys(re.findall(r'\bloc_\w+', s[i:j]))); cur = new(cur)   # (rule 5315's table jump; its other build's switch stands beside it)
        return j + 1
    while True:
        i = ws(i)
        if i >= n: break
        i = stmt(i)
    cur.ev.append((line(n - 1), ('ret',)))
    tables = {m[1]: list(dict.fromkeys(re.findall(r'&&\s*(\w+)', m[2]))) for m in _TABLE.finditer(s)} if '&&' in s else {}
    for b, t in pend:
        m = _BY_TABLE.match(t)
        for x in tables.get(m[1], [t]) if m else [t]:
            if x not in lab:
                if ends: continue
                raise Odd('no label ' + x)
            b.to.append(lab[x])
    return B


# ---- the walk -------------------------------------------------------------------------------------------------------------------------------------------------------------------


def get(st, x): return st.get(x) or (SP if _R1.match(x) else ((('in', x),), 0))


def value(st, v):
    """a sum's value; None where nobody can say (something less a stack address)"""
    if v == 'stack': return SP
    T, k, sp = [], v[1], False
    for x in v[0]:
        less = x[0] == '-'; a = get(st, x[1:] if less else x)
        if a[0] == SP[0]:
            if less: return None
            sp = True; continue
        if less:
            for t in a[0]: T.append(t[1] if t[0] == 'less' else ('less', t))
        else: T += a[0]
        k += -a[1] if less else a[1]
    if sp: return SP
    for t in [t for t in T if t[0] == 'less']:
        if t[1] in T: T.remove(t); T.remove(t[1])
    return tuple(sorted(T, key=repr)), s32(k)


def bare(t): return t[1] if t[0] == 'less' else t


def meet(at, a, b):
    """the values known on both ways"""
    r = {}
    for x in set(a) | set(b):
        p, q = get(a, x), get(b, x); r[x] = p if p == q else ((('phi', at, x),), 0)
    return r


# A store that waits for its mark: (its address in every way it can be said: {(parts, constant)}, bytes, line) -> (nearest mark in front of it: how far, nearest behind it). An address in a local that
# somebody has to look at (rex_card_run from a member, rex_cj.. of batch 9's card rules) waits as {((('hold', local),), 0)}.
def hold(x): return ((('hold', x),), 0)


class Count(collections.Counter):
    calls = None   # a list: (member, which of its arguments are the stack) of every call
    entered = frozenset()   # a set: the members that get an address in rex_card_run nobody has looked at
    hands = through = False   # an address waits in rex_card_run at a return: one of its own, the one it came with


def step(ev, at, st, P, F, member, out, gives=False):
    """one block's events on the values st and on the waiting stores P"""
    keep = []
    def change(q, w): m = P.pop(q); P[(frozenset(w),) + q[1:]] = m
    def define(x, v, key, y=None):
        """x gets the value v (None: one nobody knows), y: the local it is a copy of"""
        if _R1.match(x): return   # (the stack pointer: every function gives it back as it was)
        if x[:4] == 'rex_' and x != y:
            for q in [q for q in P if hold(x) in q[0] or hold(y) in q[0]]: change(q, (q[0] - {hold(x)}) | ({hold(x)} if hold(y) in q[0] else set()))
        while keep: z, l = keep.pop(); P[(frozenset({hold(z)}), 1, l)] = (None, None)
        old = (key, x); st[x] = ((old,), 0) if v is None else v
        if v is None:
            for q in [q for q in P if any(old == bare(y) for t, c in q[0] for y in t)]: change(q, [z for z in q[0] if all(old != bare(y) for y in z[0])])   # (the same line in an earlier round of its loop)
    def leave(k, why):
        for (w, n, src), (m1, m2) in P.items(): F.setdefault(('front' if m1 is not None else 'behind' if m2 is not None else 'none', src), (k, why, None if m1 is None else m1 + n - 1))
        P.clear()
    def mark(v, x=None):
        for q in list(P):
            if x and hold(x) in q[0]: del P[q]; continue
            c = next((c for t, c in q[0] if t == v[0]), None)
            if c is None: continue
            if q not in P: continue
            m1, m2 = P[q]; d = v[1] - c; n = q[1]
            if 0 < d < n - 1 and n - 1 - d <= KSPILL: del P[q]; q = (q[0], d) + q[2:]; m2 = d; n = d; P[q] = (m1, m2)   # (a mark inside a pair or a vector: it speaks for the bytes from there on, the ones in front stay)
            if d <= 0: m1 = -d if m1 is None else min(m1, -d)
            if d >= n - 1: m2 = d if m2 is None else min(m2, d)
            if m1 is not None and (m1 + n - 1 <= KSPILL or m2 is not None and m1 + m2 <= 4096): del P[q]
            else: P[q] = (m1, m2)
    def other():
        for x in [x for x in st if x[:4] == 'ctx.'] + list(st.get('&', ())): define(x, None, ('d', at, j))
    for j, (k, e) in enumerate(ev):
        o = e[0]
        if o == 'set':
            v = e[2]
            if e[1]: define(e[1], None if v is None else value(st, v), ('d', at, j), v[0][0] if v not in (None, 'stack') and len(v[0]) == 1 and v[1] == 0 and v[0][0][0] != '-' else None)
        elif o == 'moved':   # somewhere else in the same buffer
            if get(st, e[1])[0] != SP[0]: define(e[1], None, ('d', at, j))
        elif o == 'store':
            v = value(st, e[1])
            if v is None: F.setdefault(('unknown', k), (k, 'an address less a stack address', None)); continue
            if v[0] == SP[0] or not v[0] and 0x82000000 <= v[1] & 0xFFFFFFFF < 0xA0000000: continue
            out['stores'] += 1
            if not e[3] or e[2] > 16: P[(frozenset({v}), e[2], k)] = (None, None)
        elif o == 'mark': out['marks'] += 1; v = value(st, e[1]); mark(v, e[1][0][0] if len(e[1][0]) == 1 else None) if v else None
        elif o == 'hold': keep.append((e[1], k)); v = value(st, e[2]); mark(v) if v else None   # an address kept for a look behind the next join: as good as a mark here, and that local has to be looked at from here on
        elif o == 'early': F.setdefault(('order', k), (k, '', None))
        elif o == 'odd': F.setdefault(('unknown', k), (k, e[1][:160], None))
        elif o == 'ref': st['&'] = st.get('&', frozenset()) | {e[1]}
        elif o == 'out': leave(k, 'a call out'); other()
        elif o == 'sync': leave(k, 'an order for other threads')
        elif o == 'member':
            f, A = e[1], e[2]; q = member.get(f)
            if out.calls is not None: out.calls.append((f, [get(st, x)[0] == SP[0] for x in A]))
            H = [w for w in P if hold('rex_card_run') in w[0]] if q and 'rex_card_run' in A else []
            for w in [w for w in H if len([z for z in w[0] if z[0][:1] and z[0][0][0] == 'hold']) > 1]: change(w, w[0] - {hold('rex_card_run')}); H.remove(w)   # (kept in another local, too: looked at here)
            # what waits in rex_card_run alone is that member's to look at, from its first line on: walk's `first`
            if H: out.entered.add(f)
            H = [(w, P.pop(w)) for w in H]
            if not q or not q[0]: leave(k, 'the call of f_%s%s' % ('sub_' if re.match(r'[0-9A-F]{8}$', f) else '', f))
            for x, w in zip(A, q[1] if q and q[1] else [True] * len(A)):
                if w and x != 'rex_card_run': define(x, None, ('d', at, j))
            other()
            if q and q[2] and 'rex_card_run' in A: define('rex_card_run', None, ('d', at, j)); P[(frozenset({hold('rex_card_run')}), 1, k)] = (None, None)   # (one of its own)
            if H and q[3]: P.update(H if not q[2] else [((frozenset({hold('rex_card_run')}), 1, H[0][0][2]), (None, None))])   # (a way through it on which it does not look)
        elif o == 'ret':
            for q in [q for q in P if gives and hold('rex_card_run') in q[0]]:   # (its caller's to look at)
                del P[q]
                if q[2]: out.hands = True
                else: out.through = True
            leave(k, 'a return')


def ctx_names(e):
    """the context's fields an event names"""
    return [x for y in e for x in ctx_names(y)] if isinstance(e, (tuple, list, frozenset, set)) else [e.lstrip('-')] if isinstance(e, str) and re.fullmatch(r'-?ctx\.r\d+l?', e) else []


def walk(B, member, first=False, gives=False, start={}):
    """{(kind, line of the store): (line where it was asked, why, distance)}: the registers' values first, then, with those, the stores that wait for a mark"""
    # (batch 9's 1273: a field of the context written as itself: known by its name from the start, for a call changes it whether or not this function set it before)
    start = {**{x: ((('in', x),), 0) for b in B for _, e in b.ev for x in ctx_names(e) if not _R1.match(x)}, **start}
    N = {id(b): i for i, b in enumerate(B)}; F = {}; cnt = Count(); cnt.calls = []; cnt.entered = set(); none = Count(); none.entered = set(); frm = collections.defaultdict(list)
    for i, b in enumerate(B):
        for x in b.to: frm[N[id(x)]].append(i)
    def rounds(start, turn, join):
        """IN and OUT of every block that can be reached; a join is made of what its ways bring now, not of what they brought in an earlier round"""
        IN, OUT, work, turns = {0: start}, {}, [0], 0
        while work:
            i = heapq.heappop(work); turns += 1; o = turn(i, IN[i])
            if turns > 200 * len(B) + 2000: raise Odd('no end')
            if i in OUT and OUT[i] == o: continue
            OUT[i] = o
            for b in B[i].to:
                j = N[id(b)]; r = join(j, ([(None, start)] if j == 0 else []) + [(k, OUT[k]) for k in dict.fromkeys(frm[j]) if k in OUT], turns > 100 * len(B) + 1000 and IN.get(j))
                if j not in IN or r != IN[j]:
                    IN[j] = r
                    if j not in work: heapq.heappush(work, j)
                elif j not in OUT and j not in work: heapq.heappush(work, j)
        return IN, OUT
    def values(i, st): st = dict(st); step(B[i].ev, i, st, {}, {}, member, none); return st
    def join_values(j, S, old):
        r = dict(S[0][1])
        for k, c in S[1:]:
            a, c = dict(r), dict(c); amp = a.pop('&', frozenset()) | c.pop('&', frozenset()); r = meet(j, a, c)
            if amp: r['&'] = amp
        if old: r.update({x: ((('phi', j, x),), 0) for x, v in old.items() if x != '&' and v == ((('phi', j, x),), 0)})   # (no swinging between two answers)
        return r
    V, VO = rounds(start, values, join_values)
    new = {j: [x for x, v in st.items() if x != '&' and v == ((('phi', j, x),), 0)] for j, st in V.items()}
    def waiting(i, P): P = dict(P); step(B[i].ev, i, dict(V[i]), P, {}, member, none, gives); return P
    folded = set()
    def join_waiting(j, S, old):
        """a waiting store can be named by every register that has its address on this way and another one's on the others"""
        R = {}
        for k, P in S:
            for q, m in P.items():
                w = {z for z in q[0] if not any(bare(r)[0] == 'phi' and bare(r)[1] == j for r in z[0])}
                if new[j] and k is not None:
                    for x in new[j]:
                        t = get(VO[k], x)
                        for z in q[0]:
                            if t[0] and z[0] == t[0]: w.add(((('phi', j, x),), z[1] - t[1]))
                q = (frozenset(w),) + q[1:]
                if q in R and R[q] != m: m = tuple(None if None in (a, b) else max(a, b) for a, b in zip(m, R[q]))
                R[q] = m
        n = collections.Counter(q[1:] for q in R)
        folded.update((j, y) for y, c in n.items() if c > 12)   # (a store in a loop, one address further each time: what all of them can be called by, from here on always)
        for y in [y for y in n if (j, y) in folded]:
            Q = [q for q in R if q[1:] == y]; m = [R.pop(q) for q in Q]; R[(frozenset.intersection(*[q[0] for q in Q]),) + y] = tuple(None if None in z else max(z) for z in zip(*m))
        return R
    W, _ = rounds({(frozenset({hold('rex_card_run')}), 1, 0): (None, None)} if first else {}, waiting, join_waiting)
    for i in V: step(B[i].ev, i, dict(V[i]), dict(W.get(i, {})), F, member, cnt, gives)
    return F, cnt


_HEAD_HOT = re.compile(r'^(?!\s).*\bvoid (f_\w+)\((.*)\)\s*\{\s*$')
_HEAD_CPP = re.compile(r'^(?:DEFINE_REX_FUNC\((\w+)\)|(?:\[\[[^\]]*\]\] ?)*static (?:inline )?(?:\[\[[^\]]*\]\] ?)*void (\w+)\(PPCContext.*\)) \{\s*$')
_NEED = re.compile(r'STORE_(?:WORDS|SINGLES)_UP\(|STORE_(?:D_)?(?:U8|U16|U32|U64|F32BE|F32ANY|F64BE|F64ANY|F32X2BE)\((?!REX_R1\(|REX_SD\(|r1l\.|l_r1\.|ctx\.r1\.)|\*\)REX_(?:RAW_ADDR|ADDR_D)\((?=[^;]*;)|DCBZ|REX_CARD(?:_PAIR)?\(|REX_CARDS|STV[LR]X\(|vst1|BULK|SKIP_|RUN2|SL[24]_|SP_STORE|rex_card_run =')


def functions(text, hot):
    """(name, parameters, first line of the body, its lines)"""
    L = text.split('\n'); i = 0; n = len(L)
    while i < n:
        l = L[i]
        if l and l[0] not in ' \t#}/' and l.rstrip().endswith('{'):
            m = (_HEAD_HOT if hot else _HEAD_CPP).match(l.rstrip('\r'))
            if m:
                j = i + 1
                while j < n and L[j][:1] != '}': j += 1
                yield (member_name(m.group(1)) if hot else m.group(1) or m.group(2)), (m.group(2) if hot else ''), i + 2, L[i + 1:j]
                i = j
        i += 1


_SKIPS = re.compile(r'\b(REX_SKIP_(?:COPY|STRCPY)\()([\w.]+)(, [^;]*, 0, [^;]*\);\s*\w+:(?:(?!\bgoto\b).)*?STORE_D_U8\(REX_SD\(\2\.u32\))', re.S)


def scan(path, hot, text=None):
    """findings of one file: [(kind, function, line, line asked, why, distance, the store's text)], numbers"""
    if text is None:
        with open(path, encoding='utf-8', newline='') as f: text = f.read()
    text = text.replace('\r\n', '\n'); R = []; num = collections.Counter(); G = {}; info = {}; entered = set()
    FN = list(functions(text, hot))
    for f, par, a, L in FN:
        if re.match(r'__save(?:gprlr|fpr|vmx)_', f): num['functions'] += 1; continue   # (the caller's frame, through r11 and r12)
        s = strip(L)
        if 'REX_SKIP_' in s: s = _SKIPS.sub(r'\1REX_SD(\2)\3', s)   # (tools/byte_loops.py's macro does the loop that stands behind it: a store tools/stack_stores.py knows to be the stack's)
        if not hot and not _NEED.search(s): num['functions'] += 1; num['no store to ask about'] += 1; continue
        try: G[f, a] = graph(s, a)
        except Odd as x: R.append(('unknown', f, a, a, 'not read: %s' % x, None, '')); continue
        if hot:
            ev = [e for b in G[f, a] for k, e in b.ev]; ps = [p.split(' ')[-1].lstrip('&') for p in split_args(par)][3:]
            info[f] = (ps, {e[1] for e in ev if e[0] == 'set'}, any(e[0] == 'out' for e in ev), [(e[1], e[2]) for e in ev if e[0] == 'member'], any(e[0] == 'hand' for e in ev))
            for b in G[f, a]:
                for (k, e), (k2, e2) in zip(b.ev, b.ev[1:]):
                    if e[0] == 'set' and e[1] == 'rex_card_run' and e[2] and e2[0] == 'member': entered.add(e2[1])
    member = {}
    def quiet(f, up):
        if f in member: return member[f]
        if f not in info or f in up: return (False, None, False, False)
        ps, w, out, C, _ = info[f]; w = set(w); ok = not out
        for g, A in C:
            q = quiet(g, up | {f}); ok = ok and q[0]
            for x, y in zip(A, q[1] or [True] * len(A)):
                if y: w.add(x)
        member[f] = (ok, [p in w for p in ps], False, False); return member[f]
    for f in list(info): quiet(f, frozenset())
    TL = text.split('\n')
    # callers first: an argument that is the stack at every call of a member (one hot copy has all of them) is the stack in it
    want = {f: {g for g in info if any(m == f for m, _ in info[g][3])} for f in info}; stack = collections.defaultdict(list); order = []; seen = set(); done = set()
    def down(f):
        seen.add(f)
        for g, _ in info[f][3] if f in info else ():
            if g in info and g not in seen: down(g)
        order.append(f)
    for f in sorted(info, key=lambda f: len(want[f]) > 0): down(f) if f not in seen else None
    rank = {f: -i for i, f in enumerate(order)}
    if any(x[4] for x in info.values()):   # who leaves an address waiting in rex_card_run, callees first
        at = {f: k for k in G for f in k[:1]}
        for f in order:
            if f not in at or 'rex_card_run' not in info[f][0]: continue
            try: c = walk(G[at[f]], member, True, True)[1]; member[f] = member[f][:2] + (c.hands, c.through)
            except Odd: member[f] = member[f][:2] + (True, True)
    todo = sorted(G, key=lambda k: rank.get(k[0], 0)); res = {}
    while todo:
        k = todo.pop(0); f, a = k; again = k in res; known = again or want.get(f, set()) <= done; done.add(f)
        C = stack[f] if known else []; start = {x: SP for i, x in enumerate(info[f][0]) if C and all(i < len(c) and c[i] for c in C)} if hot else {}
        try: F, c = walk(G[k], member, f in entered, any(member.get(f, ())[2:]), start)
        except Odd as x: res[k] = [('unknown', f, a, a, 'not walked: %s' % x, None, '')], Count(); continue
        res[k] = [(kind, f, src, at, why, far, TL[src - 1].strip()[:150] if src else 'what the caller handed over') for (kind, src), (at, why, far) in F.items()], c
        for g, w in () if again else c.calls: stack[g].append(w)
        for g in c.entered - entered: entered.add(g); todo += [q for q in res if q[0] == g]   # (looked at before anyone knew that it gets an address)
    num['functions'] += len(res)
    for r, c in res.values(): R += r; num += c
    return R, num


# ---- a mark of its own for a store that has none ---------------------------------------------------------------------------------------------------------------------------
MARK = " /* the store's own page */"


def _with_marks(l, after):
    """the line of a store with a mark for the first byte of each of its stores behind that store's statement, or None (after: the text of the next lines)"""
    s = _by_look(_DROP.sub(lambda m: ' ' * len(m.group(0)), re.sub(r'"(?:[^"\\]|\\.)*"|/\*.*?\*/|//.*', lambda m: ' ' * len(m.group(0)), l)))
    try: ev = [e for b in graph(s, 1, True) for e in b.ev]
    except Odd: return None
    A = []
    for i, (k, e) in enumerate(ev):
        if e[0] != 'store' or e[3] or not isinstance(e[1], tuple): continue
        if k is None or e[2] > 16 or re.match(r'\s*else\b', s[k + 1:] + '\n' + after): return None   # (in a condition; a run of stores; between an if and its else)
        if any(k2 == k and (x[0] in ('member', 'out', 'moved') or x[0] == 'set' and (not x[1] or x[1] in e[1][0])) for k2, x in ev[i + 1:]): return None   # (its address is gone)
        if any(x[0] == '-' for x in e[1][0]): return None
        if (k, e[1]) not in A: A.append((k, e[1]))
    def name(x): return x + '.u32' if re.search(r'(?<![\w.])%s\.[us]\d' % re.escape(x), s) or re.search(r'\bREX_(?:RQ(?:EZ|[EZHN])?|U32Z)\(%s[,)]' % re.escape(x), s) else x
    for k, a in sorted(A, key=lambda x: -x[0]): l = l[:k + 1] + ' REX_CARD((u32)(%s) + (u32)(%d));%s' % (' + '.join(map(name, a[0])) or '0', s32(a[1]), MARK) + l[k + 1:]
    return l if A else None


def own_marks(path, hot, text):
    """(the text, marks written, findings that stay)"""
    made = 0; given = set(); eol = '\r\n' if '\r\n' in text else '\n'
    for turn in range(40):
        R, n = scan(path, hot, text); todo = {r[2]: r[1] for r in R if r[0] in ('front', 'behind', 'none') and r[2] and r[2] not in given}
        if not todo: break
        if turn < 32: last = {f: k for k, f in sorted(todo.items())}; todo = {k: f for f, k in last.items()}   # (each function's last one: its mark may speak for the stores in front of it)
        L = text.split(eol)
        for k in todo:
            given.add(k); l = _with_marks(L[k - 1], next((x for x in L[k:k + 8] if x.strip() and not x.strip().startswith('//')), ''))
            if l: L[k - 1] = l; made += l.count(MARK)
        text = eol.join(L)
    return text, made, R


HOLES = 'card_holes.txt'
REACH = 'card_reach.h'   # port 2092: the tree's own word that no store reaches further past a marked page (app/src/cpu/card_reach.h)
REACH_TEXT = ('// Written by tools/card_pages.py: every store of this tree is marked, at most so many bytes in front of what it writes (app/src/cpu/card_reach.h).\n'
              '#pragma once\n#define REX_CARD_REACH %d\n')


def forget(gen):
    """the tree's word taken back: its text is about to change, or a place of it stayed open"""
    if os.path.exists(os.path.join(gen, REACH)): os.remove(os.path.join(gen, REACH))


def vouch(gen):
    p, text = os.path.join(gen, REACH), REACH_TEXT % KSPILL
    if not os.path.exists(p) or open(p, encoding='utf-8', newline='').read() != text:   # (an unchanged file keeps its time: nothing is compiled again)
        with open(p, 'w', encoding='utf-8', newline='\n') as f: f.write(text)


def _one(p):
    try: return _file(p)
    except StopIteration as e: raise RuntimeError(p) from e   # (inside a pool's map it would end the list without a word)


def _file(p):
    with open(p, encoding='utf-8', newline='') as f: text = f.read()
    new, made, R = own_marks(p, os.path.basename(p).startswith('n_'), text)
    if new != text:
        with open(p, 'w', encoding='utf-8', newline='') as f: f.write(new)
    return os.path.basename(p), made, sorted(R, key=lambda r: r[2])


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--gen', required=True); a.add_argument('--jobs', type=int, default=min(12, os.cpu_count() or 1)); a.add_argument('--only', default='', help='files with this in their names')
    a = a.parse_args(); F = [p for p in sorted(glob.glob(os.path.join(a.gen, 'hot', 'n_*.h')) + glob.glob(os.path.join(a.gen, '*_recomp.*.cpp'))) if a.only in p]
    # Port 2096: tools/cast_sites.py runs behind this step and wraps calls in a macro this reader does not know: a run by hand over a finished tree found false places
    # and took the tree's card_reach.h away. Such a tree is left as it is.
    if any('REX_CAST_SITE(' in open(p, encoding='utf-8').read() for p in F if os.path.basename(p).startswith('n_')):
        print('card_pages: this tree is finished (tools/cast_sites.py has run over it): nothing looked at, nothing changed; to look: tools/tests/card_pages_test.py --gen'); return 0
    if a.jobs > 1 and len(F) > 16:
        with multiprocessing.Pool(min(a.jobs, len(F))) as pool: got = pool.map(_one, F, chunksize=4)
    else: got = [_one(p) for p in F]
    left = ['%s:%d %s: %s: %s  [%s, line %d]' % (p, k, f, kind, t, why, at) for p, _, R in got for kind, f, k, at, why, far, t in R]; made = sum(m for _, m, _ in got)
    print('card_pages: %d files, %d stores got a mark of their own in %d of them%s' % (len(F), made, sum(m > 0 for _, m, _ in got), '; %d places stay open (%s, no reset guard): %s' % (len(left), HOLES, ' | '.join(left[:5])) if left else ''))
    p = os.path.join(a.gen, HOLES)
    if a.only: return 0   # (a look at a part of the tree says nothing about the rest)
    if left:
        with open(p, 'w', encoding='utf-8', newline='\n') as f: f.write('\n'.join(left) + '\n')
        forget(a.gen)
    else:
        if os.path.exists(p): os.remove(p)
        if F: vouch(a.gen)
    return 0


if __name__ == '__main__': sys.exit(main())
