"""Port 1291 (tools/codegen_batch9.py), agent R, second set: i1113b, i1107, i1206, i1154b, i1153b, i1225, i1100, i1101, i1194d, i1164, i1155b, i1203, i1111b, i1161, i1162, i1151, i1204, i1174c, i1217, i1216, i1215b, i1210, i1130, i1250m, i1251, i1141p,
i1255 (and 1261, 1262, an address in the image, in i1206, i1153b and i1194d)."""
import re, glob, collections, ast
def rd(p): return open(p, encoding='utf-8', newline='').read()
def wr(p, t): open(p, 'w', encoding='utf-8', newline='').write(t)
FHEAD = re.compile(r'^(?!\t)(?!//)(?!#)[^\n;=]*\bvoid (f_sub_[0-9A-F]{8})\((.*)\) \{\r?$')
def bodies(lines):
    """(first body line, line of the closing brace, name, parameter text) of every f_ body"""
    out = []; i = 0; n = len(lines)
    while i < n:
        m = FHEAD.match(lines[i])
        if m:
            j = i + 1
            while j < n and not lines[j].startswith('}'): j += 1
            out.append((i + 1, j, m.group(1), m.group(2))); i = j
        i += 1
    return Bodies(out, lines)   # (line_reader: a walk over them says which registers are the context's own)
import os, sys
if (TOOLS_ := os.path.dirname(os.path.dirname(os.path.abspath(__file__)))) not in sys.path: sys.path.append(TOOLS_)
from line_reader import REGT, REG, WFULL, WPART, WVEC, WCMP, WCMP2, INC, strip_cmt, Bodies, own, rw_here, context_written   # what a line reads and writes (one reader for all rules)
FCALL = re.compile(r'\bf_sub_[0-9A-F]{8}\(ctx, base, s(?:, ([^;{}]*?))?\);')
LABEL = re.compile(r'^(loc_[0-9A-Za-z_]+|LOC\w*):')
GOTO = re.compile(r'\bgoto (\w+);')
SHARED = frozenset()   # registers that are references (a parameter, `PPCRegister& l_r4 = ctx.r4`): they may be the context's own, which every call reads and writes
PTR_IS_CALL = False   # 1207e: a call through a pointer (the macros do not show `ctx, base`) is a call as well
_ANYCALL = re.compile(r'ctx, base|\bREX_CALL_INDIRECT|\bRexCallTarget|\brex_target_function_|__imp__')  # any call, a site of an indirect one too
_HANDED = re.compile(r'\bctx\.(\w+) = l_\1;')
def rw(l):
    r, f, w = rw_here(l)
    if SHARED:
        t = strip_cmt(l)
        if _ANYCALL.search(t) or PTR_IS_CALL and re.search(r'\b(?:REX_CALL_INDIRECT\w*|RexCallTarget\w*|rex_target_function_)\s*\(', t): return r | SHARED, f, w | SHARED
        c = {x for x in SHARED if re.search(r'\bctx\.%s\b' % re.sub(r'^l+_', '', x), t)}; h = {x for x in SHARED if re.sub(r'^l+_', '', x) in context_written(t)}   # (h: a macro that is handed the register's name alone)
        if c or h: u = _HANDED.sub('', t); return r | c | h, f, w | h | {x for x in c if x[:2] != 'l_' or re.search(r'\bctx\.%s\b' % x[2:], u)}     # (5720: a hand-over reads the register and changes none)
    return r, f, w
class Blk: __slots__ = ('a', 'b', 'labels', 'succ', 'pred', 'term', 'cond', 'live_in', 'live_out', 'hit', 'use', 'df')
CGO = re.compile(r'^\tif \((?:__builtin_expect_with_probability\()?(!?(?:cr\d|l_cr\d)\.(?:lt|gt|eq|so)|ctr\.u32 [!=]= 0(?: && !?cr\d\.\w+)?)(?:, 1, [\d.]+\))?\) goto (\w+);\r?$')
INSIDE = set()   # lines inside braces that go over several lines (of the body blocks() saw last): they may not run
def ln(L, i):
    '''line i as the analyses may read it: what may not run is shown under a condition, so that nothing it writes counts as written for certain'''
    return '\tif (may) { ' + strip_cmt(L[i]).strip() + ' }' if i in INSIDE else L[i]
def blocks(L, a, b, par):
    """blocks of a body: split at labels and at lines that hold a goto / return at top level. succ holds block indexes; a line inside braces
    with a goto keeps the block going (its target is a successor too)"""
    B = []; cur = None; depth = 0; left = False; INSIDE.clear()
    def new(i):
        x = Blk(); x.a = i; x.b = i; x.labels = []; x.succ = []; x.pred = []; x.term = None; x.cond = None; x.hit = None; B.append(x); return x
    cur = new(a); extra = {}
    i = a
    while i < b:
        l = L[i]; m = LABEL.match(l)
        if m and depth == 0:
            if cur.b > cur.a and any(L[k].strip() and not LABEL.match(L[k]) for k in range(cur.a, cur.b)):
                cur.term = 'fall'; cur = new(i)
            cur.labels.append(m.group(1)); cur.b = i + 1; i += 1; continue
        if m: extra.setdefault(len(B) - 1, []).append(('L', m.group(1)))
        t = strip_cmt(l); was = depth
        depth += t.count('{') - t.count('}')
        cur.b = i + 1; left = left or GOTO.search(t) is not None
        if was > 0: INSIDE.add(i)
        if cur.hit is None:
            h = re.match(r'\ts\.Hit\((\d+)\)', l)
            if h: cur.hit = int(h.group(1))
        if depth == 0:
            m = CGO.match(l)
            if m: cur.term = 'cgoto'; cur.cond = (m.group(1), m.group(2), i); cur = new(i + 1)
            elif re.match(r'^\tgoto \w+;', l): cur.term = 'goto'; cur = new(i + 1)
            elif re.match(r'^\t(return;|\{[^}]*\breturn; \})', l) and 'if (' not in l: cur.term = 'ret'; cur = new(i + 1)
            elif re.match(r'^\t__builtin_trap\(\);', l): cur.term = 'ret'; cur = new(i + 1)
            elif left: cur.term = 'fall'; cur = new(i + 1)   # a line in braces that may leave: what follows it is not on that way
            left = False
        i += 1
    if cur.a == cur.b: B.pop()
    lab = {x: k for k, y in enumerate(B) for x in y.labels}; ok = depth == 0
    for k, y in enumerate(B):
        txt = '\n'.join(L[y.a:y.b])
        S = set()
        for g in GOTO.findall(txt):
            if g in lab: S.add(lab[g])
            else: ok = False
        if y.term in ('cgoto', 'fall', None) and k + 1 < len(B): S.add(k + 1)
        y.succ = sorted(S)
        for q in S: B[q].pred.append(k)
    return B, lab, ok
def liveness(L, B, par):
    live_ret = set(REG.findall(par)) | own(); n = len(B)
    for y in B:
        use = set(); df = set()
        for i in range(y.a, y.b):
            r, f, w = rw(ln(L, i))
            if 'return' in L[i] and not L[i].strip().startswith('if (s.Stopped'): r = r | live_ret
            use |= r - df; use |= (w - f) - df; df |= f
        y.use = use; y.df = df; y.live_in = set(); y.live_out = set()
    ch = True
    while ch:
        ch = False
        for y in reversed(B):
            o = set()
            for q in y.succ: o |= B[q].live_in
            if y.term == 'ret' or not y.succ: o |= live_ret
            i = y.use | (o - y.df)
            if o != y.live_out or i != y.live_in: y.live_out = o; y.live_in = i; ch = True
PCH = lambda root: root + '/app/generated/renut_pch.h'
def idea(f): IDEAS[f.__name__] = f; return f
def off(l):
    '''a line taken out: a comment without its jump or label (blocks() reads jumps in comments too)'''
    return '//' + re.sub(r'\bgoto\b', 'to', l.replace('\t', ' ', 1)).replace('loc_', 'l_oc_') if re.search(r'\bgoto\b|^loc_', l) else '//' + l
def each(root, fn, name):
    """fn(L, a, b, name, par) -> number of places; L edited in place, one list entry a line (an entry may be made '' or hold several lines)"""
    n = 0; nf = 0
    for p in HOT(root):
        s = rd(p); L = s.split('\n'); k = 0
        for a, b, nm, par in bodies(L): k += fn(L, a, b, nm, par)
        if k: wr(p, '\n'.join(L)); n += k; nf += 1
    print('%s: %d places in %d files' % (name, n, nf))
def pch_sub(root, name, pairs, files=None):
    n = 0
    for p in (files or [PCH(root)]):
        s = rd(p); t = s
        for old, new in pairs:
            c = t.count(old); n += c; t = t.replace(old, new)
        if t != s: wr(p, t)
    print('%s: %d places' % (name, n))
NOOP = re.compile(r'^\t(?:s\.Hit\(\d+\);|if \(s\.Stopped\(\)\) return;|//.*|)\r?$')
CONDX = r'!?(?:cr\d|l_cr\d)\.(?:lt|gt|eq)'
CIF = re.compile(r'^\tif \((?:__builtin_expect_with_probability\()?(%s)(?:, 1, ([\d.]+)\))?\) goto (\w+);\r?$' % CONDX)
PUREINT = re.compile(r'^\t((?:l_|ll_)?r\d+)\.([us]64) = ([^;]*);(?:  //.*)?\r?$')
BADEXPR = re.compile(r'LOAD|MM_|RO_CFG|STACK_WORD|divw|\bf_sub|CAS|RESERV|ctx\.|\bs\.|%|/ |\? ')
PUREFP = re.compile(r'^\t((?:l_)?f\d+)\.f64 = ((?:l_)?f\d+)\.f64;\r?$')
@idea
def i1100_select_short_skip(root):
    """`if (c) goto L; R = x; [Q = y;] L:` -> `R = c ? R : x;` (one to three pure integer statements or fp moves between the jump and
    its label). GCC leaves these as jumps (path splitting copies the loop's latch behind each side). Exact: x is a move, a sum, a shift or a mask of
    registers and constants, so working it out when it is not wanted changes nothing; each statement keeps its place in the order."""
    def fn(L, a, b, nm, par):
        k = 0
        for i in range(a, b - 2):
            m = CIF.match(L[i])
            if not m: continue
            st = []; j = i + 1; ok = True
            while j < b and not LABEL.match(L[j]):
                if not NOOP.match(L[j]):
                    x = PUREINT.match(L[j]); y = PUREFP.match(L[j])
                    if x and not BADEXPR.search(x.group(3)): st.append((j, x.group(1), 'u64', '(uint64_t)(%s)' % x.group(3)))
                    elif y: st.append((j, y.group(1), 'f64', y.group(2) + '.f64'))
                    else: ok = False; break
                j += 1
            if not ok or not st or len(st) > 3 or j >= b: continue
            z = j; labs = set()
            while z < b and LABEL.match(L[z]): labs.add(LABEL.match(L[z]).group(1)); z += 1
            if m.group(3) not in labs: continue
            L[i] = '\tconst bool rex_sel_%d = %s;' % (i, m.group(1))
            for q, r, mem, x in st: L[q] = '\t%s.%s = rex_sel_%d ? %s.%s : %s;' % (r, mem, i, r, mem, x)
            L[i] = '\t{ ' + L[i][1:]; L[st[-1][0]] += ' }'; k += 1
        return k
    each(root, fn, 'i1100_select_short_skip')
@idea
def i1107_object_test_one_compare(root):
    """rex_pf_object_: range and alignment in one compare: rotating p - 0xA0000000 right by two puts the two low bits on top, so the
    number is below 0x5FD00000 / 4 exactly when the range holds and both bits are 0. The same truth value for every p."""
    pch_sub(root, 'i1107_object_test_one_compare', [('return p - 0xA0000000u < 0x5FD00000u && (p & 3u) == 0;',
        'const u32 x = p - 0xA0000000u; return ((x >> 2) | (x << 30)) < 0x5FD00000u / 4u;')])
@idea
def i1101_select_diamond(root):
    """`if (c) goto A; R = x; goto B; A: R = y; B:` (A only reached from here) -> `R = c ? y : x`. Exact: x and y are moves, sums, shifts or masks of
    registers and constants; both sides write the same one register."""
    def fn(L, a, b, nm, par):
        k = 0; txt = '\n'.join(L[a:b])
        for i in range(a, b - 5):
            m = CIF.match(L[i])
            if not m: continue
            j = i + 1; s1 = []
            while j < b and (NOOP.match(L[j]) or PUREINT.match(L[j])):
                if not NOOP.match(L[j]): s1.append(j)
                j += 1
            g = re.match(r'^\tgoto (\w+);\r?$', L[j]) if j < b else None
            if not g or len(s1) != 1: continue
            j += 1; la = LABEL.match(L[j])
            if not la or la.group(1) != m.group(3) or len(re.findall(r'\bgoto %s;' % la.group(1), txt)) != 1: continue
            q = j + 1; s2 = []
            while q < b and (NOOP.match(L[q]) or PUREINT.match(L[q])):
                if not NOOP.match(L[q]): s2.append(q)
                q += 1
            lb = LABEL.match(L[q]) if q < b else None
            if not lb or lb.group(1) != g.group(1) or len(s2) != 1: continue
            x = PUREINT.match(L[s1[0]]); y = PUREINT.match(L[s2[0]])
            if x.group(1) != y.group(1) or BADEXPR.search(x.group(3)) or BADEXPR.search(y.group(3)): continue
            L[i] = '\t{ const uint64_t rex_x = (uint64_t)(%s), rex_y = (uint64_t)(%s); %s.u64 = %s ? rex_y : rex_x; }' % (x.group(3), y.group(3), x.group(1), m.group(1))
            for z in range(i + 1, q): L[z] = off(L[z])
            k += 1
        return k
    each(root, fn, 'i1101_select_diamond')
def constants(L, B):
    """for each block the registers that hold one known constant at its start"""
    TOP = None; inn = [None] * len(B); inn[0] = {}
    def step(st, l):
        t = strip_cmt(l); m = PUREINT.match(l); v = None
        if m:
            e = m.group(3)
            if re.fullmatch(r'-?\d+', e): v = int(e)
            else:
                q = re.fullmatch(r'((?:l_|ll_)?r\d+)\.[us]64(?: ([+-]) (-?\d+))?', e)
                if q and q.group(1) in st: v = st[q.group(1)] + (int(q.group(3)) * (1 if q.group(2) == '+' else -1) if q.group(2) else 0)
        r, f, w = rw(l)
        for x in w: st.pop(x, None)
        if m and v is not None: st[m.group(1)] = v
    ch = True
    while ch:
        ch = False
        for k, y in enumerate(B):
            if inn[k] is None: continue
            st = dict(inn[k])
            for i in range(y.a, y.b): step(st, ln(L, i))
            for s in y.succ:
                o = inn[s]
                n = dict(st) if o is None else {r: v for r, v in o.items() if st.get(r) == v}
                if n != o: inn[s] = n; ch = True
    return inn, step
EA = re.compile(r'^\tea = \(((?:l_|ll_)?r\d+)\.u32 \+ ((?:l_|ll_)?r\d+)\.u32\) & ~0xF;\r?$')
@idea
def i1111_mask_through_index(root):
    """lvx / stvx addresses `ea = (A + B) & ~15` where B holds a known multiple of 16 (the li r10,16 / li r9,32 of unrolled code):
    `(A & ~15) + B`, the same number for every A; GCC then has one mask for all accesses on A, and reads them as [p, #B] from one host pointer (for
    B from 0 to 4080: like REX_ADDR_D, an address that passes 4 GB would differ, and no guest address lies there)."""
    def fn(L, a, b, nm, par):
        if not any(EA.match(l) for l in L[a:b]): return 0
        B, lab, ok = blocks(L, a, b, par)
        if not ok: return 0
        inn, step = constants(L, B); k = 0
        for x, y in enumerate(B):
            if inn[x] is None: continue
            st = dict(inn[x])
            for i in range(y.a, y.b):
                m = EA.match(L[i]); hit = None
                if m:
                    A, C = m.groups()
                    if C in st and st[C] % 16 == 0: hit = (A, st[C])
                    elif A in st and st[A] % 16 == 0: hit = (C, st[A])
                old = L[i]
                if hit:
                    r, c = hit; c32 = c & 0xFFFFFFFF
                    L[i] = '\tea = ((%s.u32) & ~0xF) + %du;' % (r, c32)
                    if 0 <= c <= 4080:
                        for q in range(i + 1, min(i + 4, y.b)):
                            if re.match(r'^\tea = ', L[q]) or not L[q].strip(): break
                            if 'REX_RAW_ADDR(ea)' in L[q] and r not in rw(L[q])[2]:
                                L[q] = L[q].replace('REX_RAW_ADDR(ea)', '(REX_RAW_ADDR((%s.u32) & ~0xF) + %d)' % (r, c))
                            if r in rw(L[q])[2]: break
                    k += 1
                step(st, old)
        return k
    each(root, fn, 'i1111_mask_through_index')
CMPI = re.compile(r'^\t(cr\d)\.compare<(\w+)>\(([^;]*), ([^,;]+), xer\);')
CMPF = re.compile(r'^\t(?:(cr\d)\.compare\(|rex::ppc::CompareAnyMode\((cr\d), |REX_COMPARE_SINGLES\((cr\d), )([^;]*), ([^,;]+)\);')
PLAINIF = re.compile(r'^\tif \((%s)\)( goto \w+;| return;| \{ .*(?:goto \w+;|return;) \})\r?$' % CONDX)
def test_of(L, i, a):
    """the compare that sets the flag the jump on line i reads: ('int', type, x, y), ('fp', x, y) or None"""
    cr = re.search(r'(cr\d)\.', L[i]).group(1)
    for j in range(i - 1, a - 1, -1):
        if LABEL.match(L[j]) or CIF.match(L[j]): 
            if LABEL.match(L[j]): return None
            continue
        m = CMPI.match(L[j])
        if m and m.group(1) == cr: return ('int', m.group(2), m.group(3), m.group(4))
        m = CMPF.match(L[j])
        if m and cr in m.groups()[:3]: return ('fp', None, m.group(4), m.group(5))
        if re.search(r'\b%s\b' % cr, strip_cmt(L[j])) and cr in rw(L[j])[2]: return None
    return None
CONST = re.compile(r'-?\d+u?$')
FDEF = re.compile(r'^\t((?:l_)?f\d+)\.f64 = ([^;]*);')
def fconstants(L, B):
    """for each block the float registers (and temp) that hold one known single constant (its bits) at its start"""
    inn = [None] * len(B); inn[0] = {}
    def step(st, l):
        t = strip_cmt(l); m = re.match(r'^\ttemp\.u32 = REX_RO_U32\(0x[0-9A-F]+, (0x[0-9A-F]+)\);', t); v = None; r = None
        if m: r, v = 'temp', int(m.group(1), 16)
        else:
            m = FDEF.match(t)
            if m:
                r = m.group(1); e = m.group(2); q = re.fullmatch(r'((?:l_)?f\d+)\.f64', e)
                if re.fullmatch(r'(?:double\(temp\.f32\)|rex::ppc::SingleToDouble(?:AnyMode|Pure)\(temp\.u32\)|RexSingleToDoubleShared\(temp\.u32\))', e): v = st.get('temp')
                elif q: v = st.get(q.group(1))
        for x in rw(l)[2]: st.pop(x, None)
        if v is not None: st[r] = v
    ch = True
    while ch:
        ch = False
        for k, y in enumerate(B):
            if inn[k] is None: continue
            st = dict(inn[k])
            for i in range(y.a, y.b): step(st, ln(L, i))
            for s in y.succ:
                o = inn[s]; n = dict(st) if o is None else {r: v for r, v in o.items() if st.get(r) == v}
                if n != o: inn[s] = n; ch = True
    return inn, step
@idea
def i1130_prefetch_offset_in_place(root):
    """Prefetch addresses in one instruction. An offset that is no multiple of 8 does not fit prfm and cost an add each: it is rounded down to 8 (the same 64-byte line for every
    object on an 8-byte boundary), and an address `r + N` of a rule is taken as r's host address with N in the offset, not as a 32-bit sum of its own.
    Prefetches only: nothing the game computes or reads changes."""
    p = PCH(root); s = rd(p); n = 0
    t = s.replace('    REX_PF_TWO_(host + (off - REX_PF_FAR));', '    REX_PF_TWO_(host + (off - REX_PF_FAR > 255 ? (off - REX_PF_FAR) & ~7 : off - REX_PF_FAR));').replace('    REX_PF_ONE_(host + off);', '    REX_PF_ONE_(host + (off > 255 ? off & ~7 : off));')
    if t != s: wr(p, t); n += 1
    A = re.compile(r'REX_PF_AHEAD\((\w+(?:\.\w+)*\.u32) \+ (-?\d+), (0x[0-9A-F]+u)((?:, (?:REX_PF_FAR \+ )?-?\d+)+)\)')
    def one(m):
        N = int(m.group(2)); o = re.sub(r', (REX_PF_FAR \+ )?(-?\d+)', lambda q: ', %s%d' % (q.group(1) or '', int(q.group(2)) + N), m.group(4))
        return 'REX_PF_LINES(%s, %s%s)' % (m.group(1), m.group(3), o)
    for f in HOT(root) + [p]:
        s = rd(f); t, c = A.subn(one, s)
        if c: wr(f, t); n += c
    print('i1130_prefetch_offset_in_place: %d places' % n)
GREG = re.compile(r'(?<![\w.])((?:l_|ll_)?r\d+)\b(?:\.(\w+))?')
NARV = {'u32': 'nw', 's32': '((int32_t)nw)', 'u16': '((uint16_t)nw)', 's16': '((int16_t)nw)', 'u8': '((uint8_t)nw)', 's8': '((int8_t)nw)', 'u64': '((uint64_t)nw)', 's64': '((int64_t)(int32_t)nw)'}
NDEF = re.compile(r'^\t((?:l_|ll_)?r\d+)\.([us]64) = ([^;{}]*);(\s*(?://.*)?)$')
def ring(e): return not re.search(r'[^\s+\-*&|^~()\dxa-fA-F]', GREG.sub('', e)) and '->' not in e
FR = r'(?:l_)?f\d+'
ISSINGLE = re.compile(r'(?:double\(REX_LOAD_(?:D_)?F32\(.*\)\)|double\(temp\.f32\)|REX_LOAD_(?:D_)?F64ANY\(.*\)|REX_F(?:ADDS|SUBS|MULS|DIVS|SQRTS|MADDS|MSUBS|NMADDS|NMSUBS)(?:_KNOWN|_L|_R)?\(.*\)|rex::ppc::RoundToSingle\w*\(.*\))$')
def singles(L, B):
    """for each block the float registers whose double is a single's value that is no denormal (or a NaN a single holds) at its start; step(state, line)"""
    inn = [None] * len(B); inn[0] = frozenset()
    def step(st, l):
        t = strip_cmt(l.rstrip('\r')); m = FDEF.match(t); s = False
        if m and t.endswith(';'):
            e = m.group(2).strip()
            if ISSINGLE.match(e) and e.count('(') == e.count(')') and '?' not in e: s = True
            else:
                q = re.fullmatch(r'(?:REX_F(?:NEG|ABS|MR)\(%s, )?(%s)(?:\.f64)?\)?' % (FR, FR), e)
                if q and q.group(1) in st: s = True
                q = re.fullmatch(r'rex::ppc::GeZeroAnyMode\(%s\.f64\) \? (%s)\.f64 : (%s)\.f64' % (FR, FR, FR), e)
                if q and q.group(1) in st and q.group(2) in st: s = True
        w = {r for r in rw(l)[2] if re.fullmatch(FR, r)}
        st = st - w
        if s: st = st | {m.group(1)}
        return st
    ch = True
    while ch:
        ch = False
        for k, y in enumerate(B):
            if inn[k] is None: continue
            st = inn[k]
            for i in range(y.a, y.b): st = step(st, ln(L, i))
            for q in y.succ:
                n = st if inn[q] is None else inn[q] & st
                if n != inn[q]: inn[q] = n; ch = True
    return inn, step
@idea
def i1151_singles_stay_single(root):
    """A whole-function pass over the float registers: which hold a single's value (a result of a single operation, a loaded single, moves, sign changes and choices of those; constants by
    value). A fused multiply-add of three such values needs no test whether they are singles, and a compare of two is made on the singles. Exact: the test would pass (a NaN gives the same result
    on either side of it), and the widening keeps order and equality; values from the exact lfs, which can be denormal, do not count."""
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    if 'REX_COMPARE_FLOATS' not in s:
        wr(p, s.rstrip() + nl + '// batch 9, idea 1151' + nl + '#define REX_COMPARE_FLOATS(cr, a, b) do { const float rex_a_ = float(a), rex_b_ = float(b); (cr).compare(rex_a_, rex_b_); } while (0)' + nl)
    CMP = re.compile(r'^\t(cr\d)\.compare\((%s)\.f64, (%s)\.f64\);[ \t]*(?://.*)?\r?$' % (FR, FR)); FMA = re.compile(r'\bREX_(FN?M(?:ADDS|SUBS))\((-?(%s)\.f64), (-?(%s)\.f64), (-?(%s)\.f64)\)' % (FR, FR, FR))
    def fn(L, a, b, nm, par):
        if not any('REX_FM' in l or CMP.match(l) for l in L[a:b]): return 0
        B, lab, ok = blocks(L, a, b, par)
        if not ok: return 0
        inn, step = singles(L, B); cst, cstep = fconstants(L, B); k = 0
        good = lambda r, st, c: r in st or r in c and 0x00800000 <= (c[r] & 0x7FFFFFFF) <= 0x7F800000 or r in c and (c[r] & 0x7FFFFFFF) == 0
        for x, y in enumerate(B):
            if inn[x] is None: continue
            st = inn[x]; c = dict(cst[x] or {})
            for i in range(y.a, y.b):
                old = L[i]; m = CMP.match(old)
                if m and good(m.group(2), st, c) and good(m.group(3), st, c) and not (m.group(2) in c or m.group(3) in c):
                    L[i] = '\tREX_COMPARE_FLOATS(%s, %s.f64, %s.f64);' % m.groups(); k += 1
                m = FMA.search(old)
                if m and m.group(1) == 'FMADDS' and all(good(m.group(j), st, c) for j in (3, 5, 7)): L[i] = old.replace('REX_FMADDS(', 'REX_FMADDS_KNOWN('); k += 1
                st = step(st, old); cstep(c, old)
        return k
    each(root, fn, 'i1151_singles_stay_single')
LFSD = re.compile(r'^\t((?:l_)?f\d+)\.f64 = (?:REX_STACK_LANE\(((?:l_)?v\d+), (\d), )?rex::ppc::SingleToDoublePure\((fb\d+)\.u32\)\)?;[ \t]*(?://.*)?\r?$')
CMPD = re.compile(r'^\t(?:(cr\d)\.compare\(|rex::ppc::CompareAnyMode\((cr\d), |REX_COMPARE_SINGLES\((cr\d), )((?:l_)?f\d+)\.f64, ((?:l_)?f\d+)\.f64\);\r?$')
def reaching(L, B, r, k, i):
    """the lines that may have written register r last before line i of block k; None among them: the entry"""
    out = set(); seen = set(); st = [(k, i)]
    while st:
        q, j = st.pop(); hit = False; j -= 1
        while j >= B[q].a:
            if r in rw(L[j])[2]: out.add(j); hit = True; break
            j -= 1
        if hit: continue
        if q == 0: out.add(None)
        for z in B[q].pred:
            if z not in seen: seen.add(z); st.append((z, B[z].b))
    return out
@idea
def i1113b_lfs_zero_compare_anywhere(root):
    """A compare with 0.0 of a value that one exact lfs loaded (the same block or another, known singles too) is made on the single's bits, kept in a local of their own at the load: less, greater, equal and
    unordered from the word (checked for every class of pattern: zeros, denormals, normals, infinities, NaNs of both signs). In front of i1112, whose shared form of the load it does not know."""
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    if 'REX_CMP_SINGLE_ZERO' not in s:
        wr(p, s.rstrip() + nl + nl.join(['// batch 9, idea 1113', '#define REX_CMP_SINGLE_ZERO(cr, bits) do { const uint32_t rex_b_ = (bits); (cr).lt = uint32_t(rex_b_ - 0x80000001u) < 0x7F800000u; (cr).gt = uint32_t(rex_b_ - 1u) < 0x7F800000u; (cr).eq = (rex_b_ << 1) == 0; (cr).un = (rex_b_ << 1) > 0xFF000000u; } while (0)',
              '#define REX_CMP_ZERO_SINGLE(cr, bits) do { const uint32_t rex_b_ = (bits); (cr).gt = uint32_t(rex_b_ - 0x80000001u) < 0x7F800000u; (cr).lt = uint32_t(rex_b_ - 1u) < 0x7F800000u; (cr).eq = (rex_b_ << 1) == 0; (cr).un = (rex_b_ << 1) > 0xFF000000u; } while (0)']) + nl)
    zero = lambda c: c is not None and c << 1 & 0xFFFFFFFF == 0
    def fn(L, a, b, nm, par):
        if not any('SingleToDoublePure(fb' in l for l in L[a:b]) or not any(CMPD.match(l) for l in L[a:b]): return 0
        B, lab, ok = blocks(L, a, b, par)
        if not ok: return 0
        cst, cstep = fconstants(L, B); k = 0; names = {}; todo = []
        for x, y in enumerate(B):
            if cst[x] is None: continue
            c = dict(cst[x])
            for i in range(y.a, y.b):
                m = CMPD.match(L[i])
                if m:
                    cr = m.group(1) or m.group(2) or m.group(3); u, v = m.group(4), m.group(5)
                    r, mac = (u, 'REX_CMP_SINGLE_ZERO') if zero(c.get(v)) and u not in c else (v, 'REX_CMP_ZERO_SINGLE') if zero(c.get(u)) and v not in c else (None, None)
                    if r:
                        d = reaching(L, B, r, x, i); q = next(iter(d)); g = LFSD.match(L[q]) if len(d) == 1 and q is not None else None
                        if g: todo.append((i, '\t%s(%s, lfsb_%d);' % (mac, cr, names.setdefault(q, len(names))))); k += 1
                cstep(c, L[i])
        if not k: return 0
        for i, t in todo: L[i] = t
        for q, n in names.items():
            g = LFSD.match(L[q])
            L[q] = '\tlfsb_%d = %s;\n' % (n, 'std::bit_cast<uint32_t>(float(REX_STACK_LANE_PLAIN(%s, %s, double(std::bit_cast<float>(uint32_t(%s.u32))))))' % (g.group(2), g.group(3), g.group(4)) if g.group(2) else '%s.u32' % g.group(4)) + L[q]
        L[a] = '\tuint32_t ' + ', '.join('lfsb_%d{}' % n for n in names.values()) + ';  // 1113b\n' + L[a]
        return k
    each(root, fn, 'i1113b_lfs_zero_compare_anywhere')
ANYIF = re.compile(r'^\tif \((?:__builtin_expect_with_probability\((.*), 1, ([\d.]+)\)|(!?cr\d\.(?:lt|gt|eq|so)))\) (goto \w+;|\{[^{}]*goto \w+; \})\r?$')
PLOAD = re.compile(r'REX_LOAD_(?:D_)?(U8|U16|U32|U64|S8|S16|S32)\(((?:l_)?r\d+)\.u32(?:, (-?\d+))?\)')
P2SET = re.compile(r'^\t((?:l_)?r\d+)\.[us]64 = ([^;{}?]*);$')
P2CMP = re.compile(r'^\tcr\d\.compare<u?int32_t>\([^;{}]*\);$')
NOISE = re.compile(r'^\t(?:s\.Hit\(\d+\);|if \(s\.Stopped\(\)\) return;|)$')
KLOAD = re.compile(r'REX_LOAD_(D_)?(U8|U16|U32|U64|S8|S16|S32)\((?:REX_KA\((0x[0-9A-F]{8})u\)|((?:l+_)?r\d+)\.u32)(?:, (-?\d+)| ([-+]) (\d+))?\)')
KSET = re.compile(r'^\t((?:l+_)?r\d+)\.[su]64 = (?:REX_ONE_SUM\()?(?:((?:l+_)?r\d+)\.[su]64)?(?: ?([-+]) ?|(?<== )|(?<=\())(-?\d+)\)?;$')
def known_loads(L, base, size):
    """The loads whose address the straight stretch knows (a number, or a register that holds one: lis, addi) and that lies in the image: written as `u32(rex_kl_N_)`, a value without a register or a
    load for the rules that look for them (idea 1261: such a load cannot fault: the image is mapped as a whole). Returns the texts by N."""
    K = {}; T = []
    for i, l in enumerate(L):
        t = strip_cmt(l.rstrip('\r'))
        if not t[:1] == '\t': K = {}; continue
        if 'REX_LOAD_' in t and 'STORE' not in t and '#' not in t[:2]:
            def one(m):
                if m.group(3): a = int(m.group(3), 16)
                elif m.group(4) in K: a = K[m.group(4)]
                else: return m.group(0)
                if bool(m.group(1)) != (m.group(5) is not None): return m.group(0)
                a = (a + int(m.group(5) or 0) + (int(m.group(7)) * (1 if m.group(6) == '+' else -1) if m.group(7) else 0)) & M32
                if not base <= a <= base + size - 16: return m.group(0)
                T.append(m.group(0)); return 'u32(rex_kl_%d_)' % (len(T) - 1)
            L[i] = KLOAD.sub(one, l)
        if NOISE.match(t): continue
        m = KSET.match(t)
        if m and (m.group(2) is None or m.group(2) in K):
            K[m.group(1)] = ((K[m.group(2)] if m.group(2) else 0) + int(m.group(4)) * (-1 if m.group(3) == '-' else 1)) & M32; continue
        if re.search(r'sub_|CALL|Native|goto', t) and not re.match(r'^\tif \([^;{}]*\) goto \w+;$', t): K = {}; continue
        for r in [r for r in K if re.search(r'(?<![\w.])%s(?:\.\w+)? = |(?<![\w.])%s(?![\w.])' % (r, r), t)]: del K[r]
    return T
def over_known_loads(rule):
    def f(root):
        p = PCH(root); s = rd(p); b = re.search(r'#define REX_IMAGE_BASE (0x[0-9A-Fa-f]+)', s); z = re.search(r'#define REX_IMAGE_SIZE (0x[0-9A-Fa-f]+)', s)
        if not b or not z: return rule(root)
        back = {}
        for q in HOT(root):
            s = rd(q); L = s.split('\n'); T = known_loads(L, int(b.group(1), 16), int(z.group(1), 16))
            if T: back[q] = T; wr(q, '\n'.join(L))
        try: rule(root)
        finally:
            for q, T in back.items(): wr(q, re.sub(r'u32\(rex_kl_(\d+)_\)', lambda m: T[int(m.group(1))], rd(q)))
    f.__doc__ = rule.__doc__; f.__name__ = rule.__name__; return f
SIZE = {'8': 1, '6': 2, '2': 4, '4': 8}
CALLISH = re.compile(r'sub_|\(ctx, base|CALL_INDIRECT|native|Native|__imp__')
MACC = re.compile(r'(?:REX_LOAD|BANJO_HOT_STORE)_D_(U8|U16|U32|U64|S8|S16|S32|F32\w*|F64\w*)\w*\((?:REX_R1P?\()?((?:l_)?r\d+)\.u32\)?, (-?\d+)')
def accessed(L, a, b):
    """line -> {register: frozenset of (offset, size)}: what has been read or written off the register's present value on every way to the line, since the last call"""
    pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}
    st = [None] * (b - a + 1); st[0] = {}; work = [0]; info = [None] * (b - a)
    def inf(i):
        l = strip_cmt(L[a + i].rstrip('\r'))
        if CALLISH.search(l): kill = None
        else: kill = rw(l)[2]
        acc = []
        cond = l.startswith('\tif') and not l.startswith('\tif (s.Note') or '?' in l or l.startswith('\t\t')
        if kill is not None and not cond:
            for q in MACC.finditer(l):
                t = q.group(1); acc.append((q.group(2), (int(q.group(3)), 8 if '64' in t else 4 if '32' in t else 2 if '16' in t else 1)))
        go = [pos[g] - a for g in GOTO.findall(l) if g in pos]
        end = re.match(r'^\t(?:goto \w+;|return;)', l) is not None
        return kill, acc, go, end
    while work:
        i = work.pop()
        if i >= b - a: continue
        if info[i] is None: info[i] = inf(i)
        kill, acc, go, end = info[i]; s = st[i]
        if kill is None: n = {}
        else:
            n = {r: v for r, v in s.items() if r not in kill}
            for r, x in acc:
                if r not in kill: n[r] = n.get(r, frozenset()) | {x}
        for j in go + ([] if end else [i + 1]):
            o = st[j]
            if o is None: st[j] = n; work.append(j)
            else:
                m = {r: o[r] & n[r] for r in o if r in n and o[r] & n[r]}
                if m != o: st[j] = m; work.append(j)
    return st
PFOK = re.compile(r'^\tREX_(?:PF_LINES|PF_AHEAD|PREFETCH\w*)\([^;{}]*\);$')
def merge_tests2(L, a, b, par, name, maxload=3, both=False):
    if sum(1 for l in L[a:b] if ANYIF.match(l)) < 2: return 0
    pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}
    cand = []; i = a
    while i < b:
        m = ANYIF.match(L[i])
        if not m: i += 1; continue
        j = i + 1; ok = True; loads = []; sets = set(); ns = 0
        while j < b:
            l = strip_cmt(L[j].rstrip('\r'))
            if NOISE.match(l) or l.startswith('//'): j += 1; continue
            if ANYIF.match(L[j]): break
            q = P2SET.match(l)
            if PFOK.match(l): j += 1; continue
            if not (q or P2CMP.match(l)): ok = False; break
            ns += 1
            for g in PLOAD.finditer(l): loads.append((j, g.group(2), int(g.group(3) or 0), SIZE[g.group(1)[-1]], g.group(2) in sets))
            u = PLOAD.sub('', l)
            if re.search(r'[a-zA-Z_]\w*\(', re.sub(r'\b(?:compare<\w+>|uint32_t|int32_t|static_cast<\w+>|__builtin_rotateleft32|__builtin_rotateleft64|int64_t|uint64_t|int8_t|int16_t|u32|s32|u64|s64)\(', '', u)) or 'temp' in u or 'xer.ca' in u: ok = False; break
            if q: sets.add(q.group(1))
            j += 1
        n = ANYIF.match(L[j]) if ok and j < b else None
        if n and len(loads) <= maxload and ns <= 8 and not any(x[4] for x in loads):
            t1, t2 = m.group(4), n.group(4); tgt = re.search(r'goto (\w+);', t1).group(1)
            if both and '{' not in t1 and tgt in pos and pos[tgt] > j and all(NOISE.match(strip_cmt(L[q].rstrip('\r'))) for q in range(j + 1, pos[tgt])): cand.append((i, j, m, n, tgt, loads))
            if not both and t1 == t2 and tgt in pos: cand.append((i, j, m, n, tgt, loads))
        i = max(i + 1, j if n else i + 1)
    if not cand: return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return 0
    liveness(L, B, par); at = {}
    for y in B:
        for i in range(y.a, y.b): at[i] = y
    st = accessed(L, a, b); names = 0; used = set()
    for i, j, m, n, tgt, loads in cand:
        if i in used: continue
        s = st[i - a]
        if s is None: continue
        good = True
        for _, r, o, z, _f in loads:
            v = s.get(r)
            if not v: good = False; break
            lo = min(x[0] for x in v); hi = max(x[0] + x[1] for x in v)
            if not (lo <= o and o + z <= hi and hi - lo <= 4096): good = False; break
        cr = {x for q in range(i + 1, j) for x in rw(L[q])[2]}
        if not good or at[pos[tgt]].live_in & cr or cr & set(REG.findall(m.group(4))): continue
        e = '\r' if L[i].endswith('\r') else ''; v = '%s_%d' % (name, names)
        L[i] = '\t%s = %s;' % (v, m.group(1) or m.group(3)) + e
        L[j] = '\tif ((%s%s) %s (%s)) %s' % ('!' if both else '', v, '&' if both else '|', n.group(1) or n.group(3), n.group(4)) + e
        used |= {i, j}; names += 1
    if names: L[a] = '\tbool ' + ', '.join('%s_%d{}' % (name, q) for q in range(names)) + ';\n' + L[a]
    return names
@idea
@over_known_loads
def i1153b_same_target_tests_merged(root):
    """`if (A) goto L; S; if (B) goto L;` -> `if (A | B) goto L;`: S is register work and loads off a register whose neighbourhood (4 KB) every way to the first test has read or written since the last
    call: such a load cannot fault and may be made before the first jump. Registers that S sets and L reads are kept aside; line prefetches in between go along."""
    each(root, lambda L, a, b, nm, par: merge_tests2(L, a, b, par, 't2b'), 'i1153b_same_target_tests_merged')
@idea
def i1154b_skipped_test_merged(root):
    """`if (A) goto L; S; if (B) goto X; L:` -> `if (!A & B) goto X; L:` under i1153b's conditions."""
    each(root, lambda L, a, b, nm, par: merge_tests2(L, a, b, par, 't2c', 3, True), 'i1154b_skipped_test_merged')
_V = r'(?:l_)?v\d+'
_LV = r'simde_mm_load_si128\(\(simde__m128i\*\)(%s)\.u8\)' % _V
VDEF = re.compile(r'^\tsimde_mm_store_si128\(\(simde__m128i\*\)(%s)\.u8, (.*)\);((?:  //.*)?)\r?$' % _V)
VLD = re.compile(r'REX_BSWAP128(?:_TWO)?\((simde_mm_load_si128\(\(simde__m128i\*\)(?:REX_RAW_ADDR\(ea\)|REX_STACK_VEC\([^;]*\))\))\)$')
VRAWLD = re.compile(r'^\t/\*raw\*/ (rraw_\w+) = (simde_mm_load_si128\(.*?\)); simde_mm_store_si128\(\(simde__m128i\*\)(%s)\.u8, REX_BSWAP128(?:_TWO)?\(\1\)\);[ \t]*(?://.*)?\r?$' % _V)
VPERM3 = re.compile(r'rex::ppc::simde_mm_perm_epi8_\(%s, %s, %s\)$' % (_LV, _LV, _LV))
VALIGN = re.compile(r'simde_mm_alignr_epi8\(%s, %s, (\d+)\)$' % (_LV, _LV))
VSTORE = re.compile(r'REX_BSWAP128(?:_TWO)?\(%s\)' % _LV)
VBITS = re.compile(r'(?:simde_mm_(?:and|or|xor|andnot)_si128\(|%s|[ ,)])+$' % _LV)
def lineflow(L, a, b, transfer):
    """forward must-analysis by lines: transfer(line index, state) -> state; states are frozensets, met by intersection. Returns the state before every line (None: not reached)"""
    pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}
    st = [None] * (b - a + 1); st[0] = frozenset(); work = [a]
    while work:
        i = work.pop()
        if i >= b: continue
        l = strip_cmt(L[i]); n = transfer(i, st[i - a]); nx = [pos[g] for g in GOTO.findall(l) if g in pos]
        if not re.match(r'^\t(?:goto \w+;|return;)', l): nx.append(i + 1)
        for j in nx:
            o = st[j - a]; m = n if o is None else o & n
            if o is None or m != o: st[j - a] = m; work.append(j)
    return st
def raw_vectors(L, a, b, par):
    if not any('perm_epi8_(' in l or 'alignr_epi8(' in l for l in L[a:b]) or not any('REX_BSWAP128(simde_mm_load_si128((simde__m128i*)' in l for l in L[a:b]): return 0
    kind = {}
    for i in range(a, b):
        l = L[i]; m = VRAWLD.match(l)
        if m: kind[i] = ('raw', m.group(3), ()); continue
        m = VDEF.match(l)
        if not m: continue
        v, e = m.group(1), m.group(2)
        if VLD.match(e): kind[i] = ('load', v, ())
        elif VPERM3.match(e): q = VPERM3.match(e); kind[i] = ('perm', v, (q.group(1), q.group(2)))
        elif VALIGN.match(e) and 0 < int(VALIGN.match(e).group(3)) <= 16: q = VALIGN.match(e); kind[i] = ('ext', v, (q.group(1), q.group(2)))
        elif VBITS.match(e) and '(' in e and re.findall(_LV, e): kind[i] = ('bits', v, tuple(re.findall(_LV, e)))
    if not any(k[0] in ('perm', 'ext') for k in kind.values()): return 0
    wrv = {}
    def tr(i, st):
        k = kind.get(i)
        if k:
            st = st - {k[1]} if k[1] in st else st
            # the sources are looked at before the write: a value may be its own source
            return st | {k[1]} if k[0] in ('load', 'raw') or all(x in tr.old for x in k[2]) else st
        if i not in wrv:
            l = strip_cmt(L[i]); w = {r for r in rw(l)[2]}
            if 'ctx.v' in l: w |= {'ctx.' + r for r in w}
            if 'sub_' in l or '(ctx, base' in l: w |= {'ctx.*'}
            wrv[i] = w
        w = wrv[i]
        return frozenset(r for r in st if r not in w and not ('ctx.*' in w and r.startswith('ctx.'))) if w else st
    def tr2(i, st): tr.old = st; return tr(i, st)
    st = lineflow(L, a, b, tr2)
    # which stores can take the raw form, and which shadows they need (backwards over reaching definitions, by blocks of lines)
    pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}
    preds = {}
    for i in range(a, b):
        l = strip_cmt(L[i])
        for g in GOTO.findall(l):
            if g in pos: preds.setdefault(pos[g], []).append(i)
        if not re.match(r'^\t(?:goto \w+;|return;)', l): preds.setdefault(i + 1, []).append(i)
    def defs(i, v):
        out = set(); seen = set(); w = list(preds.get(i, []))
        while w:
            j = w.pop()
            if j in seen: continue
            seen.add(j)
            if kind.get(j) and kind[j][1] == v: out.add(j)
            else: w += preds.get(j, [])
        return out
    # normal readers: a permute whose own value something other than a raw store reads is left alone
    reads = {}
    for i in range(a, b):
        t = strip_cmt(L[i])
        for v in set(re.findall(r'(?<![\w.])(%s)\b' % _V, t)): reads.setdefault(v, []).append(i)
    stores = {}
    for i in range(a, b):
        if st[i - a] is None or i in kind: continue
        m = VSTORE.search(L[i])
        if m and m.group(1) in st[i - a]: stores[i] = m.group(1)
    def readers(d, v):
        out = set(); seen = set(); w = [d + 1]
        while w:
            j = w.pop()
            if j in seen or j >= b: continue
            seen.add(j); l = strip_cmt(L[j]); k = kind.get(j)
            if j in reads_of.get(v, ()):
                if not (k and k[1] == v and v not in k[2] and v not in srcs(j)): out.add(j)
            if k and k[1] == v: continue
            if j in wset(v): continue
            w += [pos[g] for g in GOTO.findall(l) if g in pos]
            if not re.match(r'^\t(?:goto \w+;|return;)', l): w.append(j + 1)
        return out
    reads_of = {v: set(x) for v, x in reads.items()}; cache = {}
    def srcs(j):
        k = kind.get(j)
        if not k: return ()
        return re.findall(_LV, L[j]) if k[0] == 'perm' else k[2]
    def wset(v):
        if v not in cache: cache[v] = {i for i in reads_of.get(v, ()) if i not in kind and v in wrv.get(i, ()) and v not in rw(strip_cmt(L[i]))[0]}
        return cache[v]
    good = {}
    def needed(i, v, seen):
        """the shadow definitions a raw store at i needs, or None when one of them would only double the work"""
        out = set()
        for d in defs(i, v):
            if d in seen: continue
            seen.add(d); k = kind[d]; out.add(d)
            if k[0] in ('perm', 'ext', 'bits'):
                rd_ = readers(d, v)
                if any(not (j in stores and stores[j] == v) and not (j in kind and kind[j][0] in ('perm', 'ext', 'bits') and v in kind[j][2]) for j in rd_): return None
                for x in k[2]:
                    q = needed(d, x, seen)
                    if q is None: return None
                    out |= q
        return out
    take = {}; need = set()
    for i, v in stores.items():
        q = needed(i, v, set())
        if q and any(kind[d][0] in ('perm', 'ext') for d in q): take[i] = v; need |= q
    if not take: return 0
    sh = lambda v: 'rz_' + v
    # normal values nobody reads before the function returns are not made in place: at the returns only, for the caller (the vector registers handed over by reference)
    pv = set(re.findall(r'(?<![\w.])(%s)\b' % _V, par)); last = max((i for i in range(a, b) if L[i].strip()), default=b - 1)
    rets = [i for i in range(a, b) if re.search(r'\breturn;', re.sub(r'if \(s\.\w+\(\)\) return;', '', strip_cmt(L[i])))]      # (`{ ctx.r3 = l_r3; return; }` leaves as well)
    ends = rets + ([b] if not re.match(r'^\t(?:return;|goto )', L[last]) else [])
    def reach_ends(d, v):
        out = set(); seen = set(); w = [d + 1]
        while w:
            j = w.pop()
            if j in seen: continue
            seen.add(j)
            if j in ends: out.add(j)
            if j >= b: continue
            l = strip_cmt(L[j]); k = kind.get(j)
            if k and k[1] == v or j in wset(v): continue
            w += [pos[g] for g in GOTO.findall(l) if g in pos]
            if not re.match(r'^\t(?:goto \w+;|return;)', l): w.append(j + 1)
        return out
    gone = set(need); at_end = {}
    info = {d: (readers(d, kind[d][1]), reach_ends(d, kind[d][1]) if kind[d][1] in pv else set()) for d in gone}
    ch = True
    while ch:
        ch = False
        for d in list(gone):
            v = kind[d][1]; r, e = info[d]
            bad = any(not (take.get(j) == v or j in gone and v in kind[j][2] and not (kind[j][0] == 'perm' and VPERM3.match(VDEF.match(L[j]).group(2)).group(3) == v)) for j in r)
            if bad or any(st[j - a] is None or v not in st[j - a] for j in e): gone.discard(d); ch = True
    for d in gone:
        for j in info[d][1]: at_end.setdefault(j, set()).add(kind[d][1])
    n = 0
    for i, v in take.items():
        L[i] = VSTORE.sub(lambda m: sh(v) if m.group(1) == v else m.group(0), L[i], count=1); n += 1
    for d in sorted(need):
        k, v, s = kind[d]; l = L[d]; own = '' if d in gone else '\n' + l; pre = '' if d in gone else l + '\n'
        if k == 'raw':
            m = VRAWLD.match(l)
            L[d] = '\t/*raw*/ %s = %s; %s = %s;' % (m.group(1), m.group(2), sh(v), m.group(1)) if d in gone else l[:m.end(2) + 2] + '%s = %s; ' % (sh(v), m.group(1)) + l[m.end(2) + 2:]
        else:
            e = VDEF.match(l).group(2)
            if k == 'load': m = VLD.match(e); L[d] = '\t%s = %s;' % (sh(v), m.group(1)) + ('' if d in gone else '\n' + l.replace(m.group(1), sh(v)))
            elif k == 'perm': m = VPERM3.match(e); L[d] = '\trm_ = REX_PERM_RAW(%s, %s, %s.u8);\n' % (sh(m.group(1)), sh(m.group(2)), m.group(3)) + pre + '\t%s = rm_;' % sh(v)
            elif k == 'ext': m = VALIGN.match(e); L[d] = '\t%s = REX_EXT_RAW(%s, %s, %d);' % (sh(v), sh(m.group(1)), sh(m.group(2)), 16 - int(m.group(3))) + own
            else: L[d] = '\t%s = %s;' % (sh(v), re.sub(_LV, lambda q: sh(q.group(1)), e)) + own
    for j, vs in at_end.items():
        t = ''.join('\tsimde_mm_store_si128((simde__m128i*)%s.u8, REX_BSWAP128_TWO(%s));\n' % (v, sh(v)) for v in sorted(vs))
        if j == b: L[last] = L[last] + '\n' + t.rstrip('\n')
        else: L[j] = t + L[j]
    names = sorted({sh(kind[d][1]) for d in need})
    L[a] = '\tsimde__m128i rm_{}, ' + ', '.join('%s{}' % x for x in names) + ';  // 1161\n' + L[a]
    return n
RAWV = '''// batch 9, idea 1161: vectors as they lie in the memory (byte k of the register = byte k of the sixteen)
#if defined(__aarch64__)
#define REX_PERM_RAW(a, b, m) RexPermRaw((a), (b), simde_mm_load_si128((simde__m128i*)(m)))
[[gnu::always_inline]] static inline simde__m128i RexPermRaw(simde__m128i a, simde__m128i b, simde__m128i m) {
  const uint8x16x2_t t = {{simde__m128i_to_neon_u8(a), simde__m128i_to_neon_u8(b)}};
  return simde__m128i_from_neon_u8(vqtbl2q_u8(t, vandq_u8(simde__m128i_to_neon_u8(REX_BSWAP128_TWO(m)), vdupq_n_u8(0x1F))));
}
#define REX_EXT_RAW(a, b, n) simde__m128i_from_neon_u8(vextq_u8(simde__m128i_to_neon_u8(a), simde__m128i_to_neon_u8(b), (n)))
#else
#define REX_PERM_RAW(a, b, m) REX_BSWAP128(rex::ppc::simde_mm_perm_epi8_(REX_BSWAP128(a), REX_BSWAP128(b), simde_mm_load_si128((simde__m128i*)(m))))
#define REX_EXT_RAW(a, b, n) REX_BSWAP128(simde_mm_alignr_epi8(REX_BSWAP128(a), REX_BSWAP128(b), 16 - (n)))
#endif'''
@idea
def i1161_vectors_as_in_memory(root):
    """A whole-function pass: vectors that go from a load over vperm, vsldoi and bit operations to a store keep the byte order of the memory: no reversal at the load, none at the store, the permute's
    control vector reversed once instead (in a loop: before it). The same bytes: vperm's byte k is byte (control k) of the two sources in memory order, which is what one TBL gives on the raw vectors.
    The register's own value is still written wherever something else reads it (dead otherwise)."""
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    if 'REX_PERM_RAW' not in s: wr(p, s.rstrip() + nl + RAWV.replace('\n', nl) + nl)
    each(root, lambda L, a, b, nm, par: raw_vectors(L, a, b, par), 'i1161_vectors_as_in_memory')
STEP = re.compile(r'^\t((?:l+_)?r\d+)\.s64 = \1\.s64 \+ (\d+);\r?$')
SVL = re.compile(r'^\tif \(s\.Note\(\(u32\)\(ea\), 16u - \(\(u32\)\(ea\) & 0xFu\)\)\) REX_STVLX_C\(ea, ((?:l_|ctx\.)?v\d+)\);[ \t]*(?://.*)?\r?$')
SVR = re.compile(r'^\tif \(s\.Note\(\(u32\)\(ea\) & ~0xFu, \(u32\)\(ea\) & 0xFu\)\) REX_STVRX_C\(ea, ((?:l_|ctx\.)?v\d+)\);[ \t]*(?://.*)?\r?$')
GR = r'(?:l_|ctx\.)?r\d+'
class SymOff:
    """register -> (symbol, offset) along straight code"""
    def __init__(o): o.v = {}; o.n = 0
    def new(o): o.n += 1; return ('s%d' % o.n, 0)
    def get(o, r):
        if r not in o.v: o.v[r] = o.new()
        return o.v[r]
    def expr(o, e):
        e = e.strip(); m = re.fullmatch(r'-?\d+', e)
        if m: return ('', int(e))
        m = re.fullmatch(r'\(?(%s)\.[us](?:64|32)\)?' % GR, e)
        if m: return o.get(m.group(1))
        m = re.fullmatch(r'(-?\d+|%s\.[us](?:64|32)) \+ (-?\d+|%s\.[us](?:64|32))' % (GR, GR), e)
        if m:
            x, y = o.expr(m.group(1)), o.expr(m.group(2))
            if x[0] == '': return (y[0], x[1] + y[1])
            if y[0] == '': return (x[0], x[1] + y[1])
            return ('+'.join(sorted((x[0], y[0]))), x[1] + y[1])
        return None
    def line(o, l):
        t = strip_cmt(l.rstrip('\r'))
        m = re.match(r'^\t(%s)\.[us]64 = ([^;]*);$' % GR, t)
        if m: o.v[m.group(1)] = o.expr(m.group(2)) or o.new(); return
        m = re.match(r'^\tea = ([^;]*);$', t)
        if m: o.v['ea'] = o.expr(m.group(1)) or o.new(); return
        for r in rw(t)[2]: o.v.pop(r, None); o.v.pop('ctx.' + r, None)
        if 'ctx.r' in t:
            for m in re.finditer(r'ctx\.r\d+', t): o.v.pop(m.group(0), None)
MSB = re.compile(r'^\tif \(uint32_t\(([^()]*)\) == uint32_t\(([^()]*)\) \+ 16u && ')
MSLINE = re.compile(r'^(?:#if !defined\(SASRT_HOT_MERGED_STORES_OFF\)|#endif|\tif \(uint32_t\([^;{}]*\{|\t\} else \{|\t\}|\t+ea = [^;]*;|\t+if \(s\.Stopped\(\)\) return;|\t+s\.Hit\(\d+\);|'
                    r'\t+if \(s\.Note\([^;{}]*\)\) (?:REX_STV[LR]X_C\([^;{}]*\);|\{ simde_mm_storeu_si128\([^;{}]*\); REX_CARD\(ea\); \}))?[ \t]*(?://.*)?\r?$')
PUREV = re.compile(r'^\t(?:(?:%s)\.[us]64 = [^;(]*;|ea = [^;(]*;|simde_mm_store_(?:si128|ps)\(\((?:simde__m128i\*)\)?(?:l_|ctx\.)?v\d+\.\w+, (?!.*(?:REX_RAW_ADDR|REX_LOAD|REX_STACK_VEC)).*\);|simde_mm_store_ps\((?:l_|ctx\.)?v\d+\.f32, (?!.*(?:REX_RAW_ADDR|REX_LOAD|REX_STACK_VEC)).*\);)$' % GR)
UNAL = '''// batch 9, idea 1162: stvlx and stvrx of one vector at an address and 16 further on, known to be so: one unaligned store (one card: batch 1's idea 57)
#if !defined(REX_STORE_UNALIGNED)
[[gnu::noinline, gnu::cold]] static void RexStoreUnalignedSlow(uint8_t* base, u32 ea, simde__m128i v) {
  PPCVRegister t; simde_mm_store_si128((simde__m128i*)t.u8, v);
  REX_STVLX_C(ea, t); REX_STVRX_C(ea + 16u, t);
}
#define REX_STORE_UNALIGNED(ea_, v) do { const u32 rex_ue_ = (ea_); if (::banjo::hand::detail::Straight(rex_ue_, 16u)) [[likely]] { simde_mm_storeu_si128((simde__m128i*)REX_RAW_ADDR(rex_ue_), REX_BSWAP128(simde_mm_load_si128((simde__m128i*)(v).u8))); REX_CARD(rex_ue_); } else RexStoreUnalignedSlow(base, rex_ue_, simde_mm_load_si128((simde__m128i*)(v).u8)); } while (0)
#endif'''
@idea
def i1162_unaligned_store_pairs(root):
    """stvlx v at E and stvrx v at E + 16 with register work between them: one unaligned 16-byte store at the place of the second. The tree's own merge knows the pair only side by side and asks for the
    distance at run time; here the distance is proven (offsets from one symbol along the straight code). The same sixteen bytes, nothing reads or writes memory in between."""
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    if 'REX_STORE_UNALIGNED' not in s: wr(p, s.rstrip() + nl + UNAL.replace('\n', nl) + nl)
    def fn(L, a, b, nm, par):
        k = 0; o = SymOff(); pend = None
        skip = a
        for i in range(a, b):
            if i < skip: continue
            l = L[i]; t = strip_cmt(l.rstrip('\r'))
            if l.startswith('#if !defined(SASRT_HOT_MERGED_STORES_OFF)') and i + 1 < b:
                m = MSB.match(L[i + 1]); g = re.search(r'REX_BSWAP128\(simde_mm_load_si128\(\(simde__m128i\*\)((?:l_|ctx\.)?v\d+)\.u8\)\)', L[i + 3]) if m else None; e = i + 2
                while e < b and not (L[e].startswith('#endif') and L[e - 1].strip() == '}'): e += 1
                if g and e < b and e - i <= 20 and all(MSLINE.match(q) for q in L[i:e + 1]):
                    x, y = o.expr(m.group(2)), o.expr(m.group(1))
                    if x and y and x[0] == y[0] and y[1] == x[1] + 16:
                        L[i] = '\tea = %s;\n\tif (s.Note((u32)(ea) - 16u, 16u)) REX_STORE_UNALIGNED(ea - 16u, %s);' % (m.group(1), g.group(1))
                        for j in range(i + 1, e + 1): L[j] = ''
                        o.v['ea'] = y; skip = e + 1; k += 1; pend = None; continue
            if LABEL.match(l) or 'goto' in t or 'sub_' in t or l.startswith(('#', '\t\t', '\t}')) or t.count('{') != t.count('}') or t.endswith('{'): o = SymOff(); pend = None; continue
            m = SVL.match(l)
            if m: pend = (i, o.get('ea'), m.group(1)); continue
            m = SVR.match(l)
            if m:
                e = o.get('ea')
                if pend and pend[2] == m.group(1) and pend[1][0] == e[0] and pend[1][1] + 16 == e[1]:
                    L[pend[0]] = ''; L[i] = '\tif (s.Note((u32)(ea) - 16u, 16u)) REX_STORE_UNALIGNED(ea - 16u, %s);' % m.group(1); k += 1
                pend = None; continue
            if NOISE.match(t): continue
            if pend:
                if not PUREV.match(t) or re.match(r'^\tsimde_mm_store_\w+\((?:\(simde__m128i\*\))?%s\.' % re.escape(pend[2]), t): pend = None
            o.line(l)
        return k
    each(root, fn, 'i1162_unaligned_store_pairs')
def rare(m): return m.group(2) is not None and not 0.2 <= float(m.group(2)) <= 0.8
FNEGS = re.compile(r'^\tREX_FNEG\(((?:l_)?f\d+), ((?:l_)?f\d+)\);\r?$')
@idea
def i1164_sign_flip_without_jump(root):
    """`if (c) goto L; f = -f; L:` -> the sign bit is xor'ed with (not c): no jump. The shape of every sin / cos / tan (the parity of the quadrant decides the sign: a coin toss for the branch predictor).
    REX_FNEG turns the sign bit over and leaves the rest, NaN or not; so does the xor. `d = -s` with another source: the same on `c ? d : s`."""
    def fn(L, a, b, nm, par):
        k = 0
        for i in range(a, b - 2):
            m = CIF.match(L[i])
            if not m: continue
            j = i + 1; at = None
            while j < b and not LABEL.match(L[j]):
                if not NOOP.match(L[j]):
                    if at is not None or not FNEGS.match(L[j]): at = -1; break
                    at = j
                j += 1
            if at is None or at < 0 or j >= b: continue
            z = j; labs = set()
            while z < b and LABEL.match(L[z]): labs.add(LABEL.match(L[z]).group(1)); z += 1
            if m.group(3) not in labs: continue
            d, s = FNEGS.match(L[at]).groups()
            L[i] = ''
            L[at] = '\t%s.u64 = %s ^ (uint64_t(!(%s)) << 63);  // 1164' % (d, '%s.u64' % d if d == s else '((%s) ? %s.u64 : %s.u64)' % (m.group(1), d, s), m.group(1)); k += 1
        return k
    each(root, fn, 'i1164_sign_flip_without_jump')
PFOK2 = re.compile(r'^\tREX_(?:PF_LINES|PF_AHEAD|PREFETCH\w*)\([^;{}]*\);$')
def spreg(L, a, b): return 'l_r1' if any(re.search(r'(?<![\w.])l_r1\b', l) for l in L[max(0, a - 3):b]) else None
VALLOAD = re.compile(r'^(\t)((?:l_|ll_)?r\d+)\.u64 = (REX_LOAD_(?:D_)?U32\([^;]*\));(\s*(?://.*)?\r?)$')
def value_loads(L, a, b, par, name, PAT=None, MAC='REX_VALUE_LOAD(%s)', joined=1):
    k = 0
    for i in range(a, b):
        m = (PAT or VALLOAD).match(L[i])
        if not m: continue
        r = m.group(2); rx = re.compile(r'(?<![\w.])%s\b(?:\.(\w+))?' % r); n32 = wide = ptr = 0; live = True
        for j in range(i + 1, min(b, i + 120)):
            l = strip_cmt(L[j])
            if LABEL.match(l): wide += joined; break
            if l.startswith('#'): continue
            if 'REX_SKIP_' in l and rx.search(l): ptr += 1; break
            w = WFULL.match(l.strip()); t = l; memb = [q.group(1) or '' for q in FCALL.finditer(l)]
            if any(re.search(r'(?<![\w.])%s\b' % r, q) for q in memb): n32 += 1; wide += 1; break
            if w and w.group(1) == r: t = l.split(' = ', 1)[1]
            for q in rx.finditer(t):
                mem = q.group(1); aft = t[q.end():q.end() + 14]; bef = t[max(0, q.start() - 40):q.start()]
                if mem in ('u32', 's32'):
                    if re.search(r'_D_\w+\($', bef): ptr += 1
                    elif re.search(r'compare<\w+>\($', bef) and aft.startswith(', 0, xer'): pass
                    elif re.search(r'STORE_\w*U32\w*\(.*, $', t[:q.start()]) and aft.startswith(')'): pass
                    else: n32 += 1
                else: wide += 1
            if w and w.group(1) == r: break
            if re.match(r'^\s*(?:return;|goto )', l): break
        if ptr or not (n32 and wide): continue
        L[i] = '%s%s.u64 = %s;%s' % (m.group(1), r, MAC % m.group(3), m.group(4)); k += 1
    return k
VALSUM = re.compile(r'^(\t)((?!(?:l_)?r1\b)(?:l_|ll_)?r\d+)\.[us]64 = ((?:l_|ll_)?r\d+\.[us]64 [+-] (?:-?\d+|(?:l_|ll_)?r\d+\.[us]64));(\s*(?://.*)?\r?)$')
def _sums(root, name, joined):
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    wr(p, s.rstrip() + nl + '// batch 9, idea 1174' + nl + '#define REX_ONE_SUM(v) ({ uint64_t rex_v_ = (uint64_t)(v); if (!__builtin_constant_p(rex_v_)) __asm__("" : "+r"(rex_v_)); rex_v_; })' + nl)
    each(root, lambda L, a, b, nm, par: value_loads(L, a, b, par, nm, VALSUM, 'REX_ONE_SUM(%s)', joined), name)
@idea
def i1174c_sum_added_once(root):
    """1174, a register that lives on past the next label counted as a use of the whole register too; not the stack pointer, whose lines the later steps know."""
    _sums(root, 'i1174c_sum_added_once', 1)
UPCMPC = re.compile(r'^\t(cr\d)\.compare<int32_t>\(((?:l+_)?r\d+)\.s32, ((?:l+_)?r\d+\.s32|-?\d+), xer\);\r?$')
def counter_gone(L, a, b, par):
    k = 0; pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}
    for i in range(a, b):
        m = re.match(r'^\tif \((?:__builtin_expect_with_probability\()?(cr\d)\.lt(?:, 1, [\d.]+\))?\) goto (loc_\w+);', L[i])
        if not m or not a <= pos.get(m.group(2), b) < i: continue
        s = pos[m.group(2)]; body = range(s + 1, i)
        if any(LABEL.match(L[j]) for j in body) or sum(len(re.findall(r'goto %s;' % m.group(2), L[j])) for j in range(a, b)) != 1: continue
        if LABEL.match(L[s - 1]) or re.search(r'^\t(?:goto \w+|return);', L[s - 1]): continue
        c = [j for j in body if UPCMPC.match(L[j])]
        if not c or UPCMPC.match(L[c[-1]]).group(1) != m.group(1): continue
        c = c[-1]; q = UPCMPC.match(L[c]); cr, A, lim = q.groups(); X = lim[:-4] if lim.endswith('.s32') else None
        st = {}
        for j in body:
            g = STEP.match(L[j])
            if g: st.setdefault(g.group(1), []).append((j, int(g.group(2))))
        use = lambda r: [j for j in body if re.search(r'(?<![\w.])%s\b' % r, strip_cmt(L[j]))]
        wrs = lambda r: [j for j in body if r in rw(L[j])[2] or re.search(r'(?<![\w.])%s\.\w+ = ' % r, strip_cmt(L[j]))]
        if len(st.get(A, ())) != 1 or st[A][0][1] != 1 or st[A][0][0] > c or use(A) != sorted([st[A][0][0], c]) or X == A: continue
        ex = [j for j in body if 'goto' in strip_cmt(L[j]) or 'return' in strip_cmt(L[j]).replace('if (s.Stopped()) return;', '').replace('if (s.Open()) return;', '')]
        if any(not (PLAINIF.match(L[j]) and re.search(r'\)( goto \w+;)\r?$', L[j])) or pos.get(GOTO.search(L[j]).group(1), -1) <= i for j in ex): continue
        if any(re.search(r'\bcr\d\.|sub_', strip_cmt(L[j])) and re.search(r'(?<![\w.])%s\b' % cr, strip_cmt(L[j])) for j in range(c + 1, i)): continue
        B = [r for r in st if r != A and r != X and len(st[r]) == 1 and st[r][0][1] in (1, 2, 4, 8, 16, 32, 64, 128) and len(wrs(r)) == 1 and len(use(r)) > 1]
        if not B: continue
        B = B[0]; sb, sz = st[B][0]; sh = sz.bit_length() - 1; sa = st[A][0][0]; keep = None
        if X:
            w = wrs(X)
            if w:
                g = re.match(r'^\t%s\.u64 = (rex_keep_\d+);' % re.escape(X), L[w[-1]])
                if not g or w[-1] > c or len(w) > 1: continue
                keep = g.group(1)
        E = '(int64_t)(int32_t)%s' % keep if keep else lim
        end = 'cfq_e%d = cfq_b%d + ((uint64_t)((int64_t)(%s) - cfq_z%d) << %d);' % (k, k, E, k, sh)
        back = lambda d: '%s.u64 = cfq_a%d + ((%s.u64 - cfq_b%d) >> %d)%s;' % (A, k, B, k, sh, ' + 1' if d > 0 else ' - 1' if d < 0 else '')
        L[s] = '\tcfq_b%d = %s.u64; cfq_a%d = %s.u64; cfq_z%d = (int64_t)(int32_t)(%s.u32 + 1u) - 1; %s\n' % (k, B, k, A, k, A, end) + L[s]
        if keep:
            for j in body:
                if re.match(r'^\t+%s = ' % keep, L[j]): L[j] = L[j].rstrip('\r') + ' ' + end
        for j in ex:
            d = (1 if sa < j else 0) - (1 if sb < j else 0)
            L[j] = re.sub(r'\) goto (\w+);\r?$', lambda g: ') { %s goto %s; }' % (back(d), g.group(1)), L[j])
        L[sa] = ''; o = '%s.u64%s - cfq_e%d' % (B, '' if sb < c else ' + %d' % sz, k)
        L[c] = '\t%s.lt = (int64_t)(%s) < 0; %s.eq = (%s) == 0; %s.gt = !%s.lt && !%s.eq; %s.so = xer.so;' % (cr, o, cr, o, cr, cr, cr, cr)
        L[i] = L[i].rstrip('\r') + '\n\t%s' % back(0); k += 1
    if k: L[a] = '\tuint64_t ' + ', '.join('cfq_a%d{}, cfq_b%d{}, cfq_e%d{}' % (j, j, j) for j in range(k)) + '; int64_t ' + ', '.join('cfq_z%d{}' % j for j in range(k)) + ';  // 1155b\n' + L[a]
    return k
@idea
def i1155b_counter_from_pointer(root):
    """A counted-up loop that also steps an index or a pointer by a constant: the counter goes, the index is compared with its own end value, worked out in front of the loop; the counter is worked out from the
    index again on every way out. For every start of the counter (z = the 32-bit start + 1, less 1: right even where the first step wraps), a limit in a register or a constant, and exits from the
    middle. Exact: differences in 64 bits, the same number of rounds, the same register behind the loop."""
    each(root, lambda L, a, b, nm, par: counter_gone(L, a, b, par), 'i1155b_counter_from_pointer')
RR1 = r'(?:l+_)?r\d+'
ADDC = re.compile(r'^\t(%s)\.s64 = (%s)\.s64 \+ (-?\d+);\r?$' % (RR1, RR1))
SHR = re.compile(r'^\t(%s)\.u64 = \((%s)\.u32 >> (\d+)\);(\r?)$' % (RR1, RR1))
GUARD = re.compile(r'^\t(cr\d)\.compare<uint32_t>\((%s)\.u32, (\d+), xer\);[ \t]*(?://.*)?\r?$' % RR1)
@idea
def i1203_rounds_of_unrolled_loop(root):
    """An unrolled loop's number of rounds: `((n - 4) >> 2) + 1` behind `if (n < 4) skip`: that is n >> 2. Exact: n >= 4 there (the guard is found in the straight line above, n unchanged), so
    n - 4 does not wrap and (n - 2^s) >> s = (n >> s) - 1."""
    def fn(L, a, b, nm, par):
        k = 0
        for i in range(a, b):
            m = SHR.match(L[i])
            if not m: continue
            R, A, s = m.group(1), m.group(2), int(m.group(3)); g = None; j = i - 1; w = set(); gd = False; N = None
            while j >= a and i - j < 24 and not LABEL.match(L[j]):
                t = strip_cmt(L[j].rstrip('\r'))
                if g is None:
                    g = ADDC.match(t)
                    if g and g.group(1) == A:
                        N = g.group(2); C = -int(g.group(3)); gj = j
                        if C != 1 << s or N in w: break
                        w = set() ; j -= 1; continue
                    g = None
                    if re.search(r'(?<![\w.])%s\b' % A, t): break
                else:
                    q = re.match(r'^\tif \((?:__builtin_expect_with_probability\()?(!?)(cr\d)\.(gt|lt)(?:, 1, [\d.]+\))?\) (?:goto|return)', t)
                    if q:
                        h = j - 1
                        while h >= a and not (GUARD.match(L[h]) and GUARD.match(L[h]).group(1) == q.group(2)) and not LABEL.match(L[h]) and q.group(2) not in rw(L[h])[2] and N not in rw(L[h])[2]: h -= 1
                        z = GUARD.match(L[h])
                        if z and z.group(1) == q.group(2) and z.group(2) == N:
                            K = int(z.group(3)); gd = (q.group(1) == '!' and q.group(3) == 'gt' and K >= C - 1) or (q.group(1) == '' and q.group(3) == 'lt' and K >= C)
                        break
                    if N in rw(t)[2]: break
                w |= rw(t)[2]; j -= 1
            if not gd: continue
            # the + 1 behind the shift, nothing reading R in between
            p = None
            for z in range(i + 1, min(b, i + 12)):
                t = strip_cmt(L[z].rstrip('\r')); h = ADDC.match(t)
                if h and h.group(1) == h.group(2) == R and h.group(3) == '1': p = z; break
                if LABEL.match(t) or 'goto' in t or re.search(r'(?<![\w.])%s\b' % R, t): break
            if p is None: continue
            # N unchanged between the subtraction and the shift; the difference itself read by nobody else
            if any(N in rw(L[z])[2] for z in range(gj + 1, i) ): continue
            if R != A:
                dead = False
                for z in range(i + 1, min(b, i + 60)):
                    t = strip_cmt(L[z]); r, f, q = rw(t)
                    if LABEL.match(t) or 'goto' in t: break
                    if A in r or A in q and A not in f: break
                    if A in f: dead = True; break
                if not dead: continue
            L[i] = '\t%s.u64 = (%s.u32 >> %d);%s' % (R, N, s, m.group(4)); L[p] = ''; k += 1
        return k
    each(root, fn, 'i1203_rounds_of_unrolled_loop')
LDH = re.compile(r'^(\t)((?:l_|ll_)?r\d+)\.u64 = (REX_LOAD_(?:D_)?U16\([^;]*\));(\r?)$')
@idea
def i1204_halfword_known_small(root):
    """A loaded halfword used as 32 or 64 bits (joined, added, compared): GCC clears the upper half after `rev16` although the load left it zero. The swap is one asm whose result is said to be below
    65,536. The same value; loads only looked at as 16 bits or stored again stay as they are."""
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    if 'REX_LOAD_D_H' not in s: wr(p, s.rstrip() + nl + '''// batch 9, idea 1204: a guest halfword's swap whose upper half is known to be zero
#if defined(__aarch64__)
[[gnu::always_inline]] static inline u32 rex_swap16_(u32 raw) { u32 v; __asm__("rev16 %w0, %w1" : "=r"(v) : "r"(raw)); if (v > 0xFFFFu) __builtin_unreachable(); return v; }
#define REX_LOAD_H(ea) rex_swap16_(__builtin_bswap16(REX_LOAD_U16(ea)))
#define REX_LOAD_D_H(r, d) rex_swap16_(__builtin_bswap16(REX_LOAD_D_U16(r, d)))
#else
#define REX_LOAD_H(ea) REX_LOAD_U16(ea)
#define REX_LOAD_D_H(r, d) REX_LOAD_D_U16(r, d)
#endif
'''.replace('\n', nl))
    def fn(L, a, b, nm, par):
        k = 0
        for i in range(a, b):
            m = LDH.match(L[i])
            if not m or 'REX_R1' in L[i] or 'REX_SD' in L[i]: continue
            r = m.group(2); rx = re.compile(r'(?<![\w.])%s\b(?:\.(\w+))?' % r); wide = bad = 0
            for j in range(i + 1, min(b, i + 80)):
                t = strip_cmt(L[j])
                if LABEL.match(t): break
                w = WFULL.match(t.strip()); full = w and w.group(1) == r; u = t.split(' = ', 1)[1] if full else t
                for q in rx.finditer(u):
                    mem = q.group(1); aft = u[q.end():q.end() + 12]
                    if mem in ('u32', 'u64', 's32', 's64') and not re.match(r' & 0x[0-9A-F]{1,4}\b', aft): wide += 1
                    elif mem == 'u16' : bad += 1
                    elif mem is None: bad += 1
                if full: break
            if wide and not bad: L[i] = L[i].replace('REX_LOAD_D_U16(', 'REX_LOAD_D_H(').replace('REX_LOAD_U16(', 'REX_LOAD_H('); k += 1
        return k
    each(root, fn, 'i1204_halfword_known_small')
W_REG = r'(?:l+_)?r\d+'
# (port 2099, sasrt-nx: the closing bracket of REX_R1(..) only with its opening one: `(rex_cf0 = REX_LOAD_U32(x))` of call_reloads.py lost its own, a line that does not compile)
WLOAD = re.compile(r'REX_LOAD_(D_)?(U8|U16|U32|U64|S8|S16|S32)\((REX_R1P?\(%s\.u32\)|%s\.u32)(?:, (-?\d+)|((?: \+ (?:%s\.u32|\d+))+))?\)' % (W_REG, W_REG, W_REG))
WFLOAD = re.compile(r'REX_LOAD_D_F64ANY\((%s\.u32), (-?\d+)\)' % W_REG)
WSET = re.compile(r'^\t(?:((?:l+_)?[rf]\d+)\.(?:[us]64|f64)|xer\.ca|temp\.\w+) = ([^;{}?]*);$')
WCMPF = re.compile(r'^\t(?:cr\d\.compare(?:<u?int32_t>)?\([^;{}?]*\)|rex::ppc::CompareAnyMode\(cr\d, [^;{}?]*\)|REX_COMPARE_SINGLES\(cr\d, [^;{}?]*\));$')
WTRAIL = re.compile(r'^\tREX_PF_TRAIL\(([^,;]*), (0x[0-9A-F]{8}u, \w+)\);$')
WMODE = re.compile(r'^\tctx\.fpscr\.(?:dis|en)ableFlushMode\(\);$')
WPURE = re.compile(r'\b(?:compare(?:<\w+>)?|CompareAnyMode|REX_COMPARE_SINGLES|uint32_t|int32_t|static_cast<\w+>|__builtin_rotateleft32|__builtin_rotateleft64|int64_t|uint64_t|int8_t|int16_t|u32|s32|u64|s64|float|double|REX_F(?:ADDS|SUBS|MULS)(?:_L)?|REX_R1)\(')
def wide_scan(L, i, b, maxload, maxst):
    j = i + 1; body = []; nl = 0
    while j < b:
        l = strip_cmt(L[j].rstrip('\r'))
        if NOISE.match(l) or l.startswith('//') or WMODE.match(l): j += 1; continue
        if ANYIF.match(L[j]): return (j, body, nl) if len(body) <= maxst and nl <= maxload else None
        if PFOK2.match(l): body.append(j); j += 1; continue
        if not (WSET.match(l) or WCMPF.match(l) or WTRAIL.match(l)): return None
        u, k = WLOAD.subn('', l); u, k2 = WFLOAD.subn('', u); nl += k + k2
        if not WTRAIL.match(l) and re.search(r'[a-zA-Z_]\w*\(', WPURE.sub('', u)): return None
        body.append(j); j += 1
    return None
def wide_guard(l, v, sp, s, seen):
    t = WTRAIL.match(strip_cmt(l.rstrip('\r')))
    if t: return '\tREX_PF_TRAIL(%s ? %s.u32 : u32(%s), %s);' % (v, sp, t.group(1), t.group(2)) + ('\r' if l.endswith('\r') else '')
    def one(m):
        r = re.sub(r'^REX_R1P?\(|\)$', '', m.group(3))[:-4]
        if r in ('l_r1', 'r1'): 
            if m.group(5) is None and 0 <= int(m.group(4) or 0) < 4096: return m.group(0)
        w = s.get(r) if s and r not in seen and m.group(5) is None else None
        if w:
            lo = min(x[0] for x in w); hi = max(x[0] + x[1] for x in w); o = int(m.group(4) or 0)
            if lo <= o and o + SIZE[m.group(2)[-1]] <= hi and hi - lo <= 4096: return m.group(0)
        o = int(m.group(4) or 0)
        return 'REX_LOAD_%s(%s ? %s.u32 : %s%s)' % (m.group(2), v, sp, r + '.u32', m.group(5) or (' + %d' % o if o > 0 else ' - %d' % -o if o < 0 else ''))
    l = WLOAD.sub(one, l)
    return WFLOAD.sub(lambda m: 'rex::ppc::SingleToDoubleAnyMode(u32(REX_LOAD_U32(%s ? %s.u32 : %s + %s)))' % (v, sp, m.group(1), m.group(2)), l)
def merge_wide(L, a, b, par, name, maxload, maxst, both, keepmax=0):
    if sum(1 for l in L[a:b] if ANYIF.match(l)) < 2: return 0
    sp = spreg(L, a, b)
    pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}; cand = []
    for i in range(a, b):
        m = ANYIF.match(L[i])
        if not m or rare(m): continue
        r = wide_scan(L, i, b, maxload, maxst)
        if not r: continue
        j, body, nl = r
        if not sp and (nl or any(WTRAIL.match(strip_cmt(L[q].rstrip('\r'))) for q in body)): continue
        n = ANYIF.match(L[j]); t1, t2 = m.group(4), n.group(4); tgt = re.search(r'goto (\w+);', t1).group(1)
        if tgt not in pos or rare(n): continue
        if both:
            if '{' not in t1 and pos[tgt] > j and all(NOISE.match(strip_cmt(L[q].rstrip('\r'))) for q in range(j + 1, pos[tgt])): cand.append((i, j, tgt, body))
        elif t1 == t2: cand.append((i, j, tgt, body))
    if not cand: return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return 0
    liveness(L, B, par); at = {}
    for y in B:
        for i in range(y.a, y.b): at[i] = y
    st = accessed(L, a, b); names = 0; var = {}; decl = []
    for i, j, tgt, body in cand:
        if both and i in var: continue
        m = var[i][0] if i in var else ANYIF.match(L[i]); n = ANYIF.match(L[j]); cr = set()
        if not m or not n: continue
        t1 = m.group(4)
        for q in body: cr |= rw(L[q])[2]
        need = sorted(((at[pos[tgt]].live_in | set(REG.findall(t1))) - {'temp'}) & cr)
        if need and (not keepmax or i in var or len(need) > keepmax or any(not re.match(r'(?:l+_)?[rf]\d+$', w) for w in need)): continue
        # in a chain of tests the loads of the bodies before may have gone to the stack pointer's word: what stands is what was read or written in front of the chain, off registers no body has set
        s, gone = (var[i][2], var[i][3]) if i in var else (st[i - a], frozenset()); s = {r: x for r, x in (s or {}).items() if r not in gone}; e = '\r' if L[i].endswith('\r') else ''; c1 = '(%s)' % (m.group(1) or m.group(3))
        if i in var: v = var[i][1]; L[i] = '\t%s = %s | %s;' % (v, v, c1) + e
        else: v = '%s_%d' % (name, names); names += 1; L[i] = '\t%s = %s;' % (v, c1) + e
        if need and both:
            L[i] = L[i].rstrip('\r') + ''.join(' %s_%s = %s;' % (v, w, w) for w in need) + e; decl += ['PPCRegister %s_%s{};' % (v, w) for w in need]; n4 = n.group(4)
        elif need:
            L[i] = L[i].rstrip('\r') + ''.join(' %s_%s = %s;' % (v, w, w) for w in need) + e; decl += ['PPCRegister %s_%s{};' % (v, w) for w in need]
            n4 = '{ if (%s) { %s} %s }' % (v, ''.join('%s = %s_%s; ' % (w, v, w) for w in need), n.group(4).strip('{} '))
        else: n4 = n.group(4)
        seen = set()
        for q in body: L[q] = wide_guard(L[q], v, sp, s, seen); seen |= rw(L[q])[2]
        L[j] = '\tif ((%s%s) %s (%s)) %s' % ('!' if both else '', v, '&' if both else '|', n.group(1) or n.group(3), n4) + e
        if need and both: L[j] += ''.join('\n\t%s.u64 = %s ? %s_%s.u64 : %s.u64;' % (w, v, v, w, w) for w in need)
        if not both and not need: var[j] = (n, v, s, gone | seen)
    if names: L[a] = '\tbool ' + ', '.join('%s_%d{}' % (name, q) for q in range(names)) + ';' + (' ' + ' '.join(decl) if decl else '') + '\n' + L[a]
    return names
@idea
@over_known_loads
def i1206_skipped_test_merged_widely(root):
    """`if (A) goto L; S; if (B) goto X; L:` -> `S; if (!A & B) goto X; L:`: one jump for two. S may hold register work and loads: what L still reads of the registers S sets is kept aside and put back,
    and a load is made at its own address exactly when it was made before, else at the stack pointer's word (as in 1156, 1205)."""
    each(root, lambda L, a, b, nm, par: merge_wide(L, a, b, par, 't7_', 4, 10, True), 'i1206_skipped_test_merged_widely')
def low_only(L, a, b, par):
    """the lines whose result has only its low 32 bits read (the analysis of 1150)"""
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return set()
    parent = []; wide = []; ndefs = []
    def new(w=False): parent.append(len(parent)); wide.append(w); ndefs.append(0); return len(parent) - 1
    def find(x):
        while parent[x] != x: parent[x] = parent[parent[x]]; x = parent[x]
        return x
    def union(x, y):
        x, y = find(x), find(y)
        if x != y: parent[y] = x; wide[x] = wide[x] or wide[y]; ndefs[x] += ndefs[y]
        return x
    preg = {m.group(1) for m in GREG.finditer(par)}
    info = []   # per line: (def register or None, right side is a ring expression, [(register, view)])
    for y in B:
        depth = 0
        for i in range(y.a, y.b):
            t = strip_cmt(L[i].rstrip('\r')); m = NDEF.match(t) if depth == 0 else None
            us = [(g.group(1), g.group(2)) for g in GREG.finditer(m.group(3) if m else t)]
            if '(' in t or 'return' in t or 'ctx.' in t: us += [(r, None) for r in sorted(rw(L[i])[0] - {r for r, v in us}) if GREG.fullmatch(r) and not (m and r == m.group(1))]   # the context's own registers are read whole by a call that does not name them
            info.append((m.group(1) if m else None, ring(m.group(3)) if m else False, us, depth > 0 or (t.count('{') and not t.startswith('\tswitch'))))
            depth += t.count('{') - t.count('}')
    base = B[0].a
    use = []; df = []
    for y in B:
        u = set(); d = set()
        for i in range(y.a, y.b):
            D, rg, us, br = info[i - base]
            for r, v in us:
                if r not in d: u.add(r)
            if 'return' in L[i] and not L[i].startswith('\tif (s.Stopped'): u |= preg - d
            if D: d.add(D)
        use.append(u); df.append(d)
    live = [set(u) for u in use]; ch = True
    while ch:
        ch = False
        for k in range(len(B) - 1, -1, -1):
            o = set()
            for q in B[k].succ: o |= live[q]
            n = use[k] | (o - df[k])
            if len(n) != len(live[k]): live[k] = n; ch = True
    inn = [{r: new() for r in live[k]} for k in range(len(B))]
    for r in inn[0]: wide[inn[0][r]] = True
    sites = []; cond = []; out = []
    for k, y in enumerate(B):
        cur = dict(inn[k])
        for i in range(y.a, y.b):
            D, rg, us, br = info[i - base]; at = []
            for r, v in us:
                if r not in cur: cur[r] = new(True)
                n = cur[r]
                if v not in NARV or br and not re.match(r'^\t(?:if|REX_|BANJO|switch|\{ if)', L[i]): wide[find(n)] = True
                elif v in ('u64', 's64'):
                    if D and rg: cond.append((n, i))
                    else: wide[find(n)] = True
                at.append(n)
            if 'return' in L[i] and not L[i].startswith('\tif (s.Stopped'):
                for r in preg:
                    if r in cur: wide[find(cur[r])] = True
            dn = None
            if D: dn = new(); ndefs[dn] = 1; cur[D] = dn
            sites.append((at, dn))
        out.append(cur)
    for k, y in enumerate(B):
        for q in y.succ:
            for r, n in inn[q].items():
                if r in out[k]: union(out[k][r], n)
                else: wide[find(n)] = True
    ch = True
    while ch:
        ch = False
        for n, i in cond:
            if wide[find(sites[i - base][1])] and not wide[find(n)]: wide[find(n)] = True; ch = True
    return {i for i in range(B[0].a, B[-1].b) if sites[i - base][1] is not None and not wide[find(sites[i - base][1])]}
SHLX = re.compile(r'^\t((?:l+_)?r\d+)\.u64 = \(\(uint32_t\)\(((?:l+_)?r\d+)\.u32 << (\d+)\)\);[ \t]*(?://.*)?\r?$')
BIN2 = re.compile(r'^\t((?:l+_)?r\d+)\.([us]64) = ((?:l+_)?r\d+)\.([us]64) ([-+|]) ((?:l+_)?r\d+)\.([us]64);[ \t]*(?://.*)?\r?$')
ZX = re.compile(r'^\t((?:l+_)?r\d+)\.u64 = (?:REX_LOAD_(?:D_)?U(?:8|16|32)\([^;]*\)|\(\(uint32_t\)\([^;]*\)\)|(?:l+_)?r\d+\.(?:u32|u16|u8)(?: & 0x[0-9A-Fa-f]+u?)?);[ \t]*(?://.*)?\r?$')
def shift_into_sum(L, a, b, nm, par):
    low = None; k = 0; sh = {}; zx = set()
    for i in range(a, b):
        l = L[i]
        if LABEL.match(l): sh = {}; zx = set(); continue
        if not l.startswith('\t') or NOISE.match(l): continue
        m = BIN2.match(l)
        if m:
            D, dv, A, _, op, S, _ = m.groups()
            if op in '+|' and A in sh and S not in sh: A, S = S, A
            if S in sh and A != S:
                if op == '|' : good = A in zx
                else:
                    if low is None: low = low_only(L, a, b, par)
                    good = i in low
                if good:
                    L[i] = '\t%s.u64 = (uint32_t)(%s.u32 %s %s.u32);' % (D, A, op, S) + l[m.end():]; k += 1
        w = rw(l)[1] | rw(l)[2]
        for r in w: sh.pop(r, None); zx.discard(r)
        if '(ctx, base' in l: sh = {}; zx = set()
        m = SHLX.match(l)
        if m and m.group(1): sh[m.group(1)] = 1
        m = ZX.match(l)
        if m: zx.add(m.group(1))
    return k
@idea
def i1210_shift_into_the_sum(root):
    """slwi and add / or / subf: the sum of a register and a shifted index of which only the low 32 bits are ever read (1150's analysis) is made in 32 bits, and an `or` of two zero-extended values as well:
    then the shift goes into the sum (one instruction for two). The low halves of sums do not depend on the high ones."""
    each(root, shift_into_sum, 'i1210_shift_into_the_sum')
DBL = r'__builtin_rotateleft64\(((?:l+_)?r\d+)\.u32 \| \(\1\.u64 << 32\), (\d+)\)'
RLWW = re.compile(r'^\t((?:l+_)?r\d+)\.u64 = ' + DBL + r' & (0x[0-9A-Fa-f]+);[ \t]*(?://.*)?\r?$')
RLWI = re.compile(r'^\t((?:l+_)?r\d+)\.u64 = \(' + DBL + r' & (0x[0-9A-Fa-f]+)\) \| \(((?:l+_)?r\d+)\.u64 & (0x[0-9A-Fa-f]+)\);[ \t]*(?://.*)?\r?$')
RLWW = re.compile(RLWW.pattern.replace('\\1', '\\2')); RLWI = re.compile(RLWI.pattern.replace('\\1', '\\2'))
def words_only(L, a, b, nm, par):
    c = [i for i in range(a, b) if '<< 32), ' in L[i] and (RLWW.match(L[i]) or RLWI.match(L[i]))]
    if not c: return 0
    low = low_only(L, a, b, par); k = 0
    for i in c:
        if i not in low: continue
        m = RLWI.match(L[i]) or RLWW.match(L[i]); g = m.groups(); n = int(g[2]); M = int(g[3], 16) & 0xFFFFFFFF
        x = '%s.u32' % g[1] if n % 32 == 0 else '__builtin_rotateleft32(%s.u32, %d)' % (g[1], n % 32)
        e = '(%s & 0x%Xu)' % (x, M)
        if len(g) == 6: e += ' | (%s.u32 & 0x%Xu)' % (g[4], int(g[5], 16) & 0xFFFFFFFF)
        L[i] = '\t%s.u64 = (uint32_t)(%s);' % (g[0], e) + L[i][m.end():]; k += 1
    return k
@idea
def i1215_wrapped_mask_in_32_bits(root):
    """rlwinm / rlwimi whose mask wraps round (mb > me) copy the rotated word into the high half as well; the generator writes a 64-bit rotate of the doubled word and a 64-bit mask (constants of up to three
    instructions). Where the high half of the result is never read (1150's analysis) the 32-bit rotate and mask give the same low half."""
    each(root, words_only, 'i1215_wrapped_mask_in_32_bits')
RL64 = re.compile(r'__builtin_rotateleft64\(((?:ctx\.)?(?:l+_)?r\d+)\.u64, (\d+)\) & (0x[0-9A-Fa-f]+)(?:ull)?\b')
def shift_for_rotate(m):
    r, n, M = m.group(1), int(m.group(2)), int(m.group(3), 16); A = (1 << 64) - 1
    if not 0 < n < 64 or M == A: return m.group(0)
    lo = (1 << n) - 1
    if not M & lo: return '(%s.u64 << %d)' % (r, n) + ('' if M == A ^ lo else ' & 0x%XULL' % M)
    if not M & ~lo: return '(%s.u64 >> %d)' % (r, 64 - n) + ('' if M == lo else ' & 0x%XULL' % M)
    return m.group(0)
@idea
def i1216_wide_rotate_is_a_shift(root):
    """rldicr / rldicl with the mask of a plain shift (sldi, srdi: `rotateleft64(r9, 1) & ~1`): GCC keeps a rotate and a mask (ror, and) where the mask leaves one end of the rotated value only. Written as `r9 << 1`,
    `r9 >> 8` or a shift with a mask (one ubfx / ubfiz). The bits kept are the same ones."""
    n = 0; nf = 0
    for p in HOT(root):
        s = rd(p)
        if '__builtin_rotateleft64(' not in s: continue
        k = [0]
        def f(m):
            t = shift_for_rotate(m); k[0] += t != m.group(0); return t
        t = RL64.sub(f, s)
        if k[0]: wr(p, t); n += k[0]; nf += 1
    print('i1216_wide_rotate_is_a_shift: %d places in %d files' % (n, nf))
SRAWI = re.compile(r'^(\t(?:ctx\.)?(?:l+_)?r\d+\.s64 = )((?:ctx\.)?(?:l+_)?r\d+)\.s32 >> (\d+);[ \t]*(?://.*)?\r?$')
def sraw_field(L, a, b, nm, par):
    c = [i for i in range(a, b) if '.s32 >> ' in L[i] and SRAWI.match(L[i])]
    if not c: return 0
    low = low_only(L, a, b, par); k = 0
    for i in c:
        m = SRAWI.match(L[i])
        if i in low or int(m.group(3)) == 0: continue
        L[i] = '%s(int64_t)(%s.u64 << 32) >> %d;' % (m.group(1), m.group(2), 32 + int(m.group(3))) + L[i][m.end():]; k += 1
    return k
@idea
def i1217_shift_and_sign_in_one(root):
    """srawi whose whole 64 bits are read behind it (added to a 64-bit register, handed over): GCC shifts 32 bits and extends the sign (asr w, sxtw); as a pair of shifts on the 64-bit register it is one sbfx.
    (Where only the low half is read, asr w alone folds into the add and stays.)"""
    each(root, sraw_field, 'i1217_shift_and_sign_in_one')
VIEW = {'u64': '%s', 's64': '(int64_t)%s', 'u32': '(uint32_t)%s', 's32': '(int32_t)%s', 'u16': '(uint16_t)%s', 's16': '(int16_t)%s', 'u8': '(uint8_t)%s', 's8': '(int8_t)%s'}
RETB = re.compile(r'^\t(?:\{ (?:ctx\.\w+ = \w+; )*(?:REX_CARD_FLUSH\(\); )?return; \}|return;)\r?$')
CMPIW = re.compile(r'^\t(cr\d)\.compare<(u?int32_t)>\((%s\.[us]32), (%s\.[us]32|-?\d+), xer\);$' % (W_REG, W_REG))
SETI = re.compile(r'^\t(%s)\.[us]64 = ([^;{}?]*);$' % W_REG)
RVIEW = re.compile(r'\b(%s)\.([us]\d+)\b' % W_REG)
CEX = re.compile(r'^(!?)(cr\d)\.(lt|gt|eq)$')
class Pick:
    def __init__(s, L, b, txt, most): s.L = L; s.b = b; s.txt = txt; s.most = most; s.nl = 0; s.ns = 0
    def arm(s, j):
        it = []
        while j < s.b:
            l = strip_cmt(s.L[j].rstrip('\r'))
            if NOISE.match(l) or l.startswith('//'): j += 1; continue
            m = SETI.match(l)
            if m:
                if m.group(1) in ('l_r1', 'r1'): return None
                u, k = WLOAD.subn('', m.group(2)); s.nl += k; s.ns += 1
                if re.search(r'[a-zA-Z_]\w*\(', WPURE.sub('', u)) or s.nl > 7 or s.ns > 14 or re.search(r'\bxer|\btemp|\bctx|\b[fv]\d', u): return None
                it.append(('set', m.group(1), m.group(2))); j += 1; continue
            m = CMPIW.match(l)
            if m: it.append(('cmp',) + m.groups()); j += 1; continue
            if CIF.match(s.L[j]) and len(it) < s.most:
                d = s.dia(j)
                if not d: return None
                it.append(('dia', d)); return it, d['q']
            return it, j
        return None
    def dia(s, i):
        m = CIF.match(s.L[i])
        if not m or not CEX.match(m.group(1)) or (m.group(2) and not 0.2 <= float(m.group(2)) <= 0.8): return None
        r = s.arm(i + 1)
        if not r: return None
        A, j = r; e = s.L[j].rstrip('\r'); g = re.match(r'^\tgoto (\w+);$', e)
        if not g and not RETB.match(e) or j + 1 >= s.b: return None
        la = LABEL.match(s.L[j + 1])
        if not la or la.group(1) != m.group(3) or len(re.findall(r'\b%s\b' % la.group(1), s.txt)) != 2: return None
        r = s.arm(j + 2)
        if not r or r[1] >= s.b: return None
        B, q = r; f = s.L[q].rstrip('\r')
        if g:
            lb = LABEL.match(f)
            if not (lb and lb.group(1) == g.group(1) or f == e): return None
        elif f != e: return None
        return dict(c=m.group(1), A=A, B=B, q=q, M=g.group(1) if g else None)
def d_paths(it, mod=frozenset()):
    """per way through the statements: the (register, offset, size) read off registers that still hold what they held in front"""
    P = [(set(), set(mod))]
    for x in it:
        if x[0] == 'set':
            for S, W in P:
                for h in WLOAD.finditer(x[2]):
                    r = re.sub(r'^REX_R1P?\(|\)$', '', h.group(3))[:-4]
                    if h.group(5) is None and r not in W: S.add((r, int(h.group(4) or 0), SIZE[h.group(2)[-1]]))
                W.add(x[1])
        elif x[0] == 'dia':
            N = []
            for S, W in P:
                for arm in (x[1]['A'], x[1]['B']):
                    for S2, W2 in d_paths(arm, W): N.append((S | S2, W2))
            P = N
    return P
class Emit:
    def __init__(s, T, sp, st, paths): s.T = T; s.sp = sp; s.st = st or {}; s.P = paths; s.out = []; s.n = 0; s.sel = 0; s.picked = 0; s.how = {}; s.inv = {}
    def new(s, ty, e): v = '%s%d' % (s.T, s.n); s.n += 1; s.out.append('const %s %s = %s;' % (ty, v, e)); return v
    def pick(s, q, x, y):
        '''q ? x : y that GCC cannot turn into jumps again'''
        neg = q in s.inv; kc, t, u, v = s.how[s.inv.get(q, q)] if s.inv.get(q, q) in s.how else ('ne', 'uint32_t', '(uint32_t)' + q, '0')
        if neg and s.inv[q] in s.how: x, y = y, x
        return 'REX_PICK(%s, %s, (%s)(%s), (%s)(%s), %s, %s)' % (kc, {'lt': '<', 'gt': '>', 'eq': '==', 'lo': '<', 'hi': '>', 'ge': '>=', 'le': '<=', 'ne': '!=', 'hs': '>=', 'ls': '<='}[kc], t, u, t, v, x, y)
    def safe(s, r, o, z):
        for S, W in s.P:
            w = [(x[1], x[1] + x[2]) for x in S if x[0] == r] + [(x[0], x[0] + x[1]) for x in s.st.get(r, ())]
            if not w: return False
            lo = min(x[0] for x in w); hi = max(x[1] for x in w)
            if not (lo <= o and o + z <= hi and hi - lo <= 4096): return False
        return True
    def force(s, env, r, g):
        v = env[r]
        if v[0] == 'l':
            ty, ad, ok = v[1:4]
            if ok and v[4]: n = s.new('uint64_t', v[4]); env[r] = ('v', n); return n
            if not ok and g and not s.sp: raise ValueError
            n = s.new('uint64_t', 'REX_LOAD_%s(%s)' % (ty, ad if ok or not g else '(uint32_t)' + s.pick(g, ad, s.sp + '.u32'))); env[r] = ('v', n); return n
        return v[1]
    def ren(s, e, env, g):
        def f(m):
            r, v = m.groups()
            return '(' + VIEW[v] % s.force(env, r, g) + ')' if r in env else m.group(0)
        return RVIEW.sub(f, e)
    def load(s, h, env, g):
        r = re.sub(r'^REX_R1P?\(|\)$', '', h.group(3))[:-4]; o = int(h.group(4) or 0); ok = h.group(5) is None and r not in env and s.safe(r, o, SIZE[h.group(2)[-1]])
        if r in ('l_r1', 'r1') and h.group(5) is None and 0 <= o < 4096: ok = True
        ad = s.ren(h.group(3) + (h.group(5) or ''), env, g) + (' + %d' % o if o > 0 else ' - %d' % -o if o < 0 else '')
        return ('l', h.group(2), s.new('uint32_t', ad), ok, h.group(0) if ok and r not in env else None)
    def ev(s, it, env, cr, g):
        for x in it:
            if x[0] == 'set':
                h = WLOAD.fullmatch(x[2])
                if h: v = s.load(h, env, g)
                else:
                    e = x[2]
                    while True:
                        h = WLOAD.search(e)
                        if not h: break
                        t = {'?': s.load(h, env, g)}; e = e[:h.start()] + s.force(t, '?', g) + e[h.end():]
                    v = ('v', s.new('uint64_t', '(uint64_t)(%s)' % s.ren(e, env, g)))
                env[x[1]] = v
            elif x[0] == 'cmp': cr[x[1]] = (x[2], s.ren(x[3], env, g), s.ren(x[4], env, g))
            else: s.dia(x[1], env, cr, g)
    def dia(s, d, env, cr, g):
        n, c, k = CEX.match(d['c']).groups()
        if c in cr: t, x, y = cr[c]; e = '(%s)(%s) %s (%s)(%s)' % (t, x, {'lt': '<', 'gt': '>', 'eq': '=='}[k], t, y)
        else: e = '%s.%s' % (c, k)
        kc = {('lt', 1): 'lt', ('gt', 1): 'gt', ('eq', 1): 'eq', ('lt', 0): 'lo', ('gt', 0): 'hi', ('eq', 0): 'eq'}[(k, 1 if c not in cr or cr[c][0] == 'int32_t' else 0)]
        if n: kc = {'lt': 'ge', 'gt': 'le', 'eq': 'ne', 'lo': 'hs', 'hi': 'ls'}[kc]
        q = s.new('bool', '%s(%s)' % (n, e)); s.how[q] = (kc, cr[c][0], cr[c][1], cr[c][2]) if c in cr else ('ne', 'uint32_t', '(uint32_t)' + q, '0'); gb = s.new('bool', '%s & %s' % (g, q)) if g else q; ga = s.new('bool', '%s & !%s' % (g, q) if g else '!' + q)
        if not g: s.inv[ga] = q
        ea = dict(env); eb = dict(env); s.ev(d['A'], ea, dict(cr), ga); s.ev(d['B'], eb, dict(cr), gb)
        for r in list(dict.fromkeys(list(ea) + list(eb))):
            if r not in s.live or ea.get(r) == eb.get(r): 
                if r not in s.live: env.pop(r, None)
                continue
            x = ea.get(r); y = eb.get(r)
            if x and y and x[0] == 'l' and y[0] == 'l' and x[1] == y[1]:
                env[r] = ('l', x[1], s.new('uint32_t', s.pick(q, y[2], x[2])), x[3] and y[3], None); s.picked += 1
            else:
                va = s.force(ea, r, ga) if x else r + '.u64'; vb = s.force(eb, r, gb) if y else r + '.u64'
                env[r] = ('v', s.new('uint64_t', s.pick(q, vb, va))); s.sel += 1
def pick_macro(root):
    p = PCH(root); s = rd(p)
    if 'define REX_PICK(' in s: return
    s += '''
#if defined(__aarch64__)
// x <op> y ? a : b as cmp + csel: GCC may not turn it into a jump again. cc is the AArch64 condition for op.
#define REX_PICK(cc, op, x, y, a, b) ({ uint64_t rp_; __asm__("cmp %w1, %w2\\n\\tcsel %0, %3, %4, " #cc : "=r"(rp_) : "r"((uint32_t)(x)), "rI"((uint32_t)(y)), "r"((uint64_t)(a)), "rZ"((uint64_t)(b)) : "cc"); rp_; })
#else
#define REX_PICK(cc, op, x, y, a, b) ((x)op(y) ? (uint64_t)(a) : (uint64_t)(b))
#endif
'''
    wr(p, s)
def picked_skips(L, a, b, nm, par, loads, most=6, maxsel=2, known=False):
    '''`if (c) goto T; A; T:` with REX_PICK'''
    txt = '\n'.join(L[a:b]); cand = []
    for i in range(a, b - 2):
        m = CIF.match(L[i])
        if not m or not CEX.match(m.group(1)) or (m.group(2) and not 0.2 <= float(m.group(2)) <= 0.8): continue
        P = Pick(L, b, txt, 0); r = P.arm(i + 1)
        if not r or not r[0] or len(r[0]) > most or not (loads[0] <= P.nl <= loads[1] or known and P.nl < loads[0] and any(x[0] == 'set' and 'rex_kl_' in x[2] for x in r[0])) or r[1] >= b: continue
        la = LABEL.match(L[r[1]])
        if not la or la.group(1) != m.group(3): continue
        cand.append((i, dict(c=m.group(1), A=r[0], B=[], q=r[1], M=la.group(1))))
    return emit_picks(L, a, b, par, cand, maxsel, 0)
def emit_picks(L, a, b, par, cand, maxsel, least):
    if not cand: return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return 0
    liveness(L, B, par); lv = {}
    for y in B:
        for t in y.labels: lv[t] = y.live_in
    st = accessed(L, a, b); sp = spreg(L, a, b); k = 0
    for i, d in cand:
        if d['M'] is not None and d['M'] not in lv: continue
        live = set(lv[d['M']]) if d['M'] else set(REG.findall(L[d['q']])) | set(REG.findall(par)) | own()
        crs = {x for x in re.findall(r'\bcr\d', '\n'.join(L[i + 1:d['q']]))}
        if crs & live: continue
        E = Emit('pk%d_' % i, sp, st[i - a], d_paths([('dia', d)])); E.live = live; env = {}
        cr0 = {}
        for z in range(i - 1, max(a, i - 9), -1):
            l = strip_cmt(L[z].rstrip('\r')); m = CMPIW.match(l)
            if NOISE.match(l): continue
            if m and m.group(1) in d['c']:
                w = set()
                for y in range(z + 1, i): w |= rw(L[y])[2]
                if not w & set(REG.findall(m.group(3) + ' ' + m.group(4))): cr0[m.group(1)] = m.groups()[1:]
                break
            if LABEL.match(l) or not SETI.match(l) and not WCMPF.match(l): break
        try:
            E.dia(d, env, cr0, None)
            if E.picked < least or E.sel > maxsel: continue
            res = [(r, E.force(env, r, None)) for r in list(env)]
        except ValueError: continue
        L[i] = '\t{ ' + ' '.join(E.out) + ' ' + ' '.join('%s.u64 = %s;' % x for x in res) + ' }' + ('\r' if L[i].endswith('\r') else '')
        for z in range(i + 1, d['q']): L[z] = off(L[z])
        k += 1
    return k
@idea
@over_known_loads
def i1194d_short_arm_picked(root):
    """`if (c) goto L; R = load(p); L:` for integer registers, without the jump: the load is made at its own address exactly when it was made before, else at the stack pointer's word, and the result is chosen
    by cmp + csel in one asm (GCC would make a jump of a select again). The old value stays where the arm did not run."""
    pick_macro(root); each(root, lambda L, a, b, nm, par: picked_skips(L, a, b, nm, par, (1, 1), known=True), 'i1194d_short_arm_picked')
M32=(1<<32)-1
FULL=((0,M32),)
def inorm(s):
    s=sorted(x for x in s if x[0]<=x[1]); o=[]
    for a,b in s:
        if o and a<=o[-1][1]+1: o[-1][1]=max(o[-1][1],b)
        else: o.append([a,b])
    while len(o)>6:
        k=min(range(len(o)-1),key=lambda i:o[i+1][0]-o[i][1]); o[k][1]=o[k+1][1]; del o[k+1]
    return tuple(map(tuple,o))
def iand(s,t):
    o=[]
    for a,b in s:
        for c,d in t:
            if max(a,c)<=min(b,d): o.append((max(a,c),min(b,d)))
    return inorm(o)
def ior(s,t): return inorm(list(s)+list(t))
def ishift(s,k):
    o=[]; k&=M32
    for a,b in s:
        a+=k; b+=k
        if a>M32: o.append((a-M32-1,b-M32-1))
        elif b>M32: o+=[(a,M32),(0,b-M32-1)]
        else: o.append((a,b))
    return inorm(o)
def inot(s):
    o=[]; p=0
    for a,b in s:
        if a>p: o.append((p,a-1))
        p=b+1
    if p<=M32: o.append((p,M32))
    return tuple(o)
def cset(op,sg,c):
    """the values v (as unsigned words) with v op c"""
    c&=M32
    if op=='eq': return ((c,c),)
    if sg:
        z=ishift(cset(op,0,(c+0x80000000)&M32),0x80000000); return z
    if op=='lt': return ((0,c-1),) if c else ()
    if op=='gt': return ((c+1,M32),) if c<M32 else ()
def lin(c=0,t=()): return (c&M32,t)
def ladd(x,y,k=1):
    d=dict(x[1])
    for a,c in y[1]: d[a]=(d.get(a,0)+c*k)&M32
    return ((x[0]+y[0]*k)&M32,tuple(sorted(((a,c) for a,c in d.items() if c),key=repr)))
def lmul(x,k): return ((x[0]*k)&M32,tuple((a,(c*k)&M32) for a,c in x[1] if (c*k)&M32))
class St:
    __slots__=('env','S','R')
    def __init__(s,env=None,S=None,R=frozenset()): s.env=env or {}; s.S=S or {}; s.R=R
    def copy(s): return St(dict(s.env),dict(s.S),s.R)
NOWAY=St()
class An:
    def __init__(s): s.AR={}; s.n=0
    def atom(s,key,rng=FULL): s.AR.setdefault(key,rng); return lin(0,((key,1),))
    def made(s,st,key,how):
        """a value made of others: how(what a value can be) -> what it can be. AR holds for the value wherever it is made again, so only what its parts can be anywhere goes in there; what the way here
        knows of them goes with the way (st.S). (Was: the first place's knowledge for every place: `if (r3 < 32) goto L; r5 = r3 >> 5; .. L: r6 = r3 >> 5; if (r6 == 0) goto M;` lost its second jump.)"""
        s.atom(key,how(lambda x: s.rng(NOWAY,x))); k=((key,1),); g=iand(st.S.get(k,FULL),how(lambda x: s.rng(st,x)))
        if g!=FULL: st.S[k]=g
        return lin(0,k)
    def rng(s,st,x):
        if not x[1]: return ((x[0],x[0]),)
        r=st.S.get(x[1],FULL)
        if len(x[1])==1 and x[1][0][1]==1: r=iand(r,s.AR[x[1][0][0]])
        else:
            lo=hi=0; ok=True
            for a,c in x[1]:
                q=st.S.get(((a,1),),FULL); q=iand(q,s.AR[a])
                if not q: ok=False; break
                if c>=1<<31: ok=False; break
                lo+=q[0][0]*c; hi+=q[-1][1]*c
            if ok and hi<=M32: r=iand(r,((lo,hi),))
        return ishift(r,x[0])
    def learn(s,st,x,vals):
        """x (a linear value) lies in vals"""
        if not x[1]: return
        k=x[1]; neg=lmul((0,k),M32)[1]
        old=st.S.get(k,FULL); st.S[k]=iand(old,ishift(vals,-x[0]))
        # the same about its negative
        v=ishift(vals,-x[0]); w=inorm([((-b)&M32,(-a)&M32) if a>0 else (0,0) for a,b in v if a>0 or b==0]+[(0,0) for a,b in v if a==0]+[((-b)&M32,M32) for a,b in v if a==0 and b>0])
        st.S[neg]=iand(st.S.get(neg,FULL),w)
    def assume(s,st,c,truth):
        """c = (op, sg, A, B)"""
        op,sg,A,B=c
        if not B[1]:
            v=cset(op,sg,B[0]); s.learn(st,A,v if truth else inot(v))
        elif not A[1]:
            v=cset({'lt':'gt','gt':'lt','eq':'eq'}[op],sg,A[0]); s.learn(st,B,v if truth else inot(v))
        else:
            D=ladd(A,B,M32)
            if op=='eq': s.learn(st,D,((0,0),) if truth else ((1,M32),))
            else:
                if op=='gt': A,B=B,A; D=lmul(D,M32)
                if truth: s.learn(st,D,((1,M32),)); st.R=st.R|{('lt',sg,A,B)}
                else: st.R=st.R|{('le',sg,B,A)}
    def test(s,st,c):
        op,sg,A,B=c; ra=s.rng(st,A); rb=s.rng(st,B)
        if not ra or not rb: return None
        D=ladd(A,B,M32); d=s.rng(st,D)
        if op=='eq':
            if d==((0,0),): return True
            if not iand(d,((0,0),)): return False
            if not iand(ra,rb): return False
            return None
        if op=='gt': A,B,ra,rb=B,A,rb,ra
        if d==((0,0),): return False
        if sg: ra=ishift(ra,0x80000000); rb=ishift(rb,0x80000000)
        if ra[-1][1]<rb[0][0]: return True
        if ra[0][0]>=rb[-1][1]: return False
        if ('lt',sg,A,B) in st.R: return True
        if ('le',sg,B,A) in st.R or ('lt',sg,B,A) in st.R: return False
        if ('le',sg,A,B) in st.R and not iand(d,((0,0),)): return True
        return None
RV=re.compile(r'(?<![\w.])((?:l+_)?r\d+|(?:l_)?ctr|temp)\.([us])(8|16|32|64)\b')
class Ev(ast.NodeVisitor):
    def __init__(s,A,st,line): s.A=A; s.st=st; s.line=line; s.k=0
    def opq(s,rng=FULL): s.k+=1; return s.A.atom(('o',s.line,s.k),rng)
    def ev(s,e):
        t=RV.sub(lambda m:'V("%s","%s",%s)'%m.groups(),e)
        for _ in range(4): t=re.sub(r'\((u?int(?:8|16|32|64)_t)\)\(',r'C_\1(',t)
        t=re.sub(r'\((u?int(?:8|16|32|64)_t)\)(\w)',r'C_\1*\2',t); t=re.sub(r'(?<=[\dA-Fa-f])(?:ull|u|ll|ULL|U)\b','',t).replace('~','~')
        if '?' in t: return s.opq()
        try: n=ast.parse(t.strip(),mode='eval').body
        except SyntaxError: return s.opq()
        return s.go(n)
    def go(s,n):
        """the low 32 bits of the number (a value whose upper half matters only through .u64 is never range-checked by it)"""
        if isinstance(n,ast.Constant) and isinstance(n.value,int): return lin(n.value)
        if isinstance(n,ast.UnaryOp):
            x=s.go(n.operand)
            if isinstance(n.op,ast.USub): return lmul(x,M32)
            if isinstance(n.op,ast.UAdd): return x
            if isinstance(n.op,ast.Invert): return ladd(lmul(x,M32),lin(M32))
            return s.opq()
        if isinstance(n,ast.Call) and isinstance(n.func,ast.Name):
            f=n.func.id
            if f=='V':
                r,sg,w=[a.value for a in n.args]; v=s.st.env.get(r)
                if v is None or v[0]=='cmp': v=s.A.atom(('in',r)); s.st.env[r]=v
                if w>=32: return v
                return s.ext(v,sg=='s',w)
            m=re.match(r'(?:C_)?(u?)int(8|16|32|64)_t$',f)
            if m and len(n.args)==1:
                v=s.go(n.args[0]); w=int(m.group(2)); return v if w>=32 else s.ext(v,not m.group(1),w)
            if f.startswith('REX_LOAD'):
                w=f.rsplit('_',1)[-1]
                return s.opq({'U8':((0,255),),'U16':((0,65535),)}.get(w,FULL))
            if f=='__builtin_rotateleft32' and len(n.args)==2:
                x=s.go(n.args[0]); k=s.go(n.args[1])
                if k[1]: return s.opq()
                return s.rot(x,k[0]&31)
            return s.opq()
        if isinstance(n,ast.BinOp):
            o=n.op
            if isinstance(o,(ast.RShift,ast.LShift)):
                k=s.go(n.right)
                if k[1] or k[0]>63: return s.opq()
                k=k[0]
                if isinstance(o,ast.LShift): x=s.go(n.left); return lmul(x,1<<k) if k<32 else lin(0)
                w=s.width(n.left); x=s.go(n.left)
                if w not in('u32','s32') or k>31: return s.opq()
                return s.shr(x,k,w=='s32')
            x=s.go(n.left); y=s.go(n.right)
            if isinstance(o,ast.Add): return ladd(x,y)
            if isinstance(o,ast.Sub): return ladd(x,y,M32)
            if isinstance(o,ast.Mult):
                if not y[1]: return lmul(x,y[0])
                if not x[1]: return lmul(y,x[0])
                return s.A.atom(('mul',)+tuple(sorted((x,y),key=repr)))
            if isinstance(o,ast.BitAnd):
                if x[1] and not y[1]: return s.mask(x,y[0])
                if y[1] and not x[1]: return s.mask(y,x[0])
                if not x[1] and not y[1]: return lin(x[0]&y[0])
                top=lambda q: q[-1][1] if q else M32
                return s.A.made(s.st,('and2',)+tuple(sorted((x,y),key=repr)),lambda rng:((0,min(top(rng(x)),top(rng(y)))),))
            if isinstance(o,ast.BitOr):
                if not x[1] and not y[1]: return lin(x[0]|y[0])
                if x==lin(0): return y
                if y==lin(0): return x
                def how(rng):
                    q=[rng(z) or FULL for z in(x,y)]
                    return ((max(z[0][0] for z in q),(1<<max(z[-1][1] for z in q).bit_length())-1),)
                return s.A.made(s.st,('or',)+tuple(sorted((x,y),key=repr)),how)
            if isinstance(o,ast.BitXor): return s.A.atom(('xor',)+tuple(sorted((x,y),key=repr))) if x[1] or y[1] else lin(x[0]^y[0])
        return s.opq()
    def width(s,n):
        if isinstance(n,ast.Call) and isinstance(n.func,ast.Name):
            if n.func.id=='V': return n.args[1].value+str(n.args[2].value)
            m=re.match(r'(?:C_)?(u?)int(\d+)_t$',n.func.id)
            if m: return ('u' if m.group(1) else 's')+m.group(2)
            if n.func.id=='__builtin_rotateleft32': return 'u32'
        return '?'
    def mask(s,x,k):
        r=s.A.rng(s.st,x)
        if r and k&(k+1)==0 and r[-1][1]<=k: return x
        if not k: return lin(0)
        # below the lowest set bit of k a constant does not matter if the rest is a multiple
        lo=k&-k
        return s.A.atom(('and',x,k),((0,0),(lo,k)))
    def ext(s,x,sg,w):
        r=s.A.rng(s.st,x); top=1<<(w-1) if sg else 1<<w
        if r and r[-1][1]<top: return x
        return s.A.atom(('ext',x,sg,w),((0,top-1),(M32+1-top,M32)) if sg else ((0,top-1),))
    def shr(s,x,k,sg):
        if not k: return x
        r=s.A.rng(s.st,x)
        if not x[1]: return lin(((x[0]-(1<<32 if sg and x[0]>>31 else 0))>>k))
        if not r: return s.opq()
        if sg and r[-1][1]>=1<<31:
            def how(rng):
                o=[]
                for a,b in ishift(rng(x) or FULL,0x80000000):
                    a,b=((a-(1<<31))>>k)&M32,((b-(1<<31))>>k)&M32; o+=[(a,b)] if a<=b else [(a,M32),(0,b)]
                return inorm(o)
            return s.A.made(s.st,('sar',x,k),how)
        return s.A.made(s.st,('shr',x,k),lambda rng:inorm([(a>>k,b>>k) for a,b in rng(x) or FULL]))
    def rot(s,x,k):
        r=s.A.rng(s.st,x)
        if not k: return x
        if r and r[-1][1]<1<<(32-k): return lmul(x,1<<k)
        if all((z[0]&((1<<(32-k))-1))==0 and z[0]==z[1] for z in r) and r: pass
        return s.A.atom(('rot',x,k))
K_SET=re.compile(r'^\t((?:l+_)?r\d+|(?:l_)?ctr|temp)\.([us](?:64|32)) = ([^;]*);$')
K_CMP=re.compile(r'^\t(cr\d)\.compare<(u?)int32_t>\((.*), xer\);$')
K_DEC=re.compile(r'^\t--((?:l_)?ctr)\.u64;$')
K_IF=re.compile(r'^\tif \((?:__builtin_expect_with_probability\((.*), 1, [\d.]+\)|(!?(?:cr\d\.(?:lt|gt|eq)|ctr\.u32 [!=]= 0)))\) (goto (\w+);|return;|\{.*\})$')
K_LEAVES=re.compile(r'(?:\bgoto \w+;|(?<!if \(s\.Stopped\(\)\) )(?<!if \(s\.Open\(\)\) )\breturn\b[^;{}]*;)\s*\}$')      # (an arm that ends in `f_sub_X(...); if (s.Stopped()) return; }` goes on behind the call)
K_C1=re.compile(r'^(!?)(cr\d)\.(lt|gt|eq)$'); K_C2=re.compile(r'^ctr\.u32 ([!=])= 0$')
def split2(s):
    d=0
    for i,c in enumerate(s):
        if c=='(': d+=1
        elif c==')': d-=1
        elif c==',' and d==0: return s[:i],s[i+1:].strip()
    return None
def decided(L,a,b,par,R,edges=None,wide=False):
    """[(line, condition is always true?)] of the tests of a body that every way to them has decided. R: the helpers (blocks, rw, strip_cmt, NOISE)"""
    B,lab,ok=R['blocks'](L,a,b,par)
    if not ok: return None
    n=len(B); seen=[False]*n; po=[]; stk=[(0,iter(B[0].succ))]; seen[0]=True
    while stk:
        k,it=stk[-1]
        for q in it:
            if not seen[q]: seen[q]=True; stk.append((q,iter(B[q].succ))); break
        else: po.append(k); stk.pop()
    rpo=po[::-1]; pos={k:i for i,k in enumerate(rpo)}
    wr={}
    lines={}
    def spoils(l):
        '''what a line that may not run, or that these forms do not know, may write'''
        z=set(R['rw'](l)[2])
        if 'temp' in l: z.add('temp')
        if 'ctr' in l or '(ctx' in l: z|={'ctr','l_ctr'}
        if '(ctx' in l: z|={'cr%d'%q for q in range(8)}
        return z
    for k in rpo:
        w=set(); X=[]
        for i in range(B[k].a,B[k].b):
            l=R['strip_cmt'](L[i].rstrip('\r'))
            if R['NOISE'].match(l) or l.startswith('//') or R['LABEL'].match(l) or not l.strip(): continue
            if i in R['INSIDE']:   # may not run: it only spoils what it writes
                z=spoils(l); X.append((i,'w',z,l)); w|=z; continue
            m=K_SET.match(l)
            if m: X.append((i,'set',m.group(1),m.group(3))); w.add(m.group(1)); continue
            m=K_DEC.match(l)
            if m: X.append((i,'dec',m.group(1))); w.add(m.group(1)); continue
            m=K_CMP.match(l)
            if m:
                q=split2(m.group(3)); X.append((i,'cmp',m.group(1),0 if m.group(2) else 1,q[0],q[1])); w.add(m.group(1)); continue
            m=K_IF.match(l)
            z=spoils(l)
            if m and (m.group(3)[0]!='{' or K_LEAVES.search(m.group(3))): X.append((i,'if',(m.group(1) or m.group(2)).strip(),m.group(4) or None,l,z if m.group(3)[0]=='{' else ())); w|=set(X[-1][5]); continue
            X.append((i,'w',z,l)); w|=z   # (an arm in braces that goes on behind itself too: it has written what it writes, and its test has not decided the way behind it)
        lines[k]=X; wr[k]=w
    # blocks in one cycle
    comp={}
    def scc():
        idx={}; low={}; st=[]; on=set(); c=[0]; out={}
        for r in rpo:
            if r in idx: continue
            work=[(r,0)]
            while work:
                v,pi=work.pop()
                if pi==0: idx[v]=low[v]=c[0]; c[0]+=1; st.append(v); on.add(v)
                rec=False
                for j in range(pi,len(B[v].succ)):
                    u=B[v].succ[j]
                    if u not in idx: work.append((v,j+1)); work.append((u,0)); rec=True; break
                    if u in on: low[v]=min(low[v],idx[u])
                if rec: continue
                if low[v]==idx[v]:
                    S=set()
                    while True:
                        u=st.pop(); on.discard(u); S.add(u)
                        if u==v: break
                    for u in S: out[u]=S
                if work: u=work[-1][0]; low[u]=min(low[u],low[v])
        return out
    comp=scc()
    dom={rpo[0]:rpo[0]}; ch=True   # the block in front of each that every way to it passes
    while ch:
        ch=False
        for k in rpo[1:]:
            d=None
            for q in B[k].pred:
                if q not in dom: continue
                if d is None: d=q; continue
                x=q
                while x!=d:
                    if pos[x]>pos[d]: x=dom[x]
                    else: d=dom[d]
            if dom.get(k)!=d: dom[k]=d; ch=True
    def passes(k,q):
        while pos[q]>pos[k]: q=dom[q]
        return q==k
    every=set().union(*wr.values())
    A=An(); IN={k:[] for k in rpo}; IN[0].append((St(),None)); done=set(); res=[]
    for k in rpo:
        done.add(k); ins=[x[0] for x in IN[k]]
        pend=[q for q in B[k].pred if q in pos and q not in done or q==k]
        aside=any(not passes(k,q) for q in pend)   # a loop with a second way in: what the ways so far know says nothing of that one
        if not ins and not aside: continue
        if len(ins)==1 and not pend: st=ins[0].copy()
        else:
            st=St(); regs=set()
            for x in ins: regs|=set(x.env)
            mod=set()
            if aside: mod=regs|every; regs=mod; ins=[St()]
            elif pend:
                for u in comp[k]: mod|=wr[u]
                regs|=mod
            for r in regs:
                v=[x.env.get(r) or (('cmp',None) if r.startswith('cr') else A.atom(('in',r))) for x in ins]
                if r in mod: st.env[r]=('cmp',None) if r.startswith('cr') else A.atom(('phi',k,r))
                elif all(y==v[0] for y in v): st.env[r]=v[0]
                elif r.startswith('cr'): st.env[r]=('cmp',None)
                else:
                    g=()
                    for x,y in zip(ins,v): g=ior(g,A.rng(x,y))
                    A.AR[('phi',k,r)]=g or FULL; st.env[r]=A.atom(('phi',k,r))
            for key in ins[0].S:
                if all(key in x.S for x in ins):
                    g=()
                    for x in ins: g=ior(g,x.S[key])
                    if g!=FULL: st.S[key]=g
            st.R=frozenset.intersection(*[x.R for x in ins])
        live=True
        for x in lines[k]:
            i=x[0]
            if x[1]=='set':
                v=Ev(A,st,i).ev(x[3]); st.env[x[2]]=v
            elif x[1]=='dec':
                v=st.env.get(x[2]) or A.atom(('in',x[2])); st.env[x[2]]=ladd(v,lin(M32))
            elif x[1]=='cmp':
                E=Ev(A,st,i); st.env[x[2]]=('cmp',(x[3],E.ev(x[4]),E.ev(x[5])))
            elif x[1]=='w':
                for r in x[2]: st.env[r]=('cmp',None) if r.startswith('cr') else A.atom(('w',i,r))
                for g in re.findall(r'goto (\w+);',x[3]):
                    if g in lab: IN[lab[g]].append((st.copy(),i))
            else:
                c=None; neg=False; m=K_C1.match(x[2]); m2=K_C2.match(x[2])
                if m:
                    y=st.env.get(m.group(2)); neg=bool(m.group(1))
                    if y and y[0]=='cmp' and y[1]: c=(m.group(3),y[1][0],y[1][1],y[1][2])
                elif m2: c=('eq',0,st.env.get('ctr') or A.atom(('in','ctr')),lin(0)); neg=m2.group(1)=='!'
                t=A.test(st,c) if c else None
                if t is not None: t=t!=neg; res.append((i,t))
                for g in ([x[3]] if x[3] else re.findall(r'goto (\w+);',x[4])):
                    if g in lab and t is not False:
                        s2=st.copy()
                        if c: A.assume(s2,c,not neg)
                        for r in x[5]: s2.env[r]=('cmp',None) if r.startswith('cr') else A.atom(('w',i,r))   # what the arm writes on its way there
                        IN[lab[g]].append((s2,i))
                if t is True: live=False; break
                if c: A.assume(st,c,neg)
        if live and B[k].term in('cgoto','fall',None) and k+1<n and k+1 in B[k].succ: IN[k+1].append((st,('fall',k)))
    if edges is not None:
        for k in rpo:
            X=lines[k]; z=None
            for y,x in enumerate(X[:11 if wide else 7]):
                if x[1]=='if': z=y; break
                if x[1]=='w' and (not wide or re.search(r'ctx|f_sub|CALL|BARRIER|INTERLOCKED|SKIP|goto|LOOP_|PPC|ASM|asm',x[3])): break
                if x[1]=='set' and 'LOAD' in x[3] and not wide: break
            if z is None or len(IN[k])<2: continue
            for st,src in IN[k]:
                st=st.copy()
                for x in X[:z]:
                    if x[1]=='set': st.env[x[2]]=Ev(A,st,-x[0]).ev(x[3])
                    elif x[1]=='w':
                        for r in x[2]: st.env[r]=('cmp',None) if r.startswith('cr') else A.atom(('w',-x[0],r))
                    elif x[1]=='dec': st.env[x[2]]=ladd(st.env.get(x[2]) or A.atom(('in',x[2])),lin(M32))
                    elif x[1]=='cmp': E=Ev(A,st,-x[0]); st.env[x[2]]=('cmp',(x[3],E.ev(x[4]),E.ev(x[5])))
                x=X[z]; c=None; neg=False; m=K_C1.match(x[2])
                if m:
                    y=st.env.get(m.group(2)); neg=bool(m.group(1))
                    if y and y[0]=='cmp' and y[1]: c=(m.group(3),y[1][0],y[1][1],y[1][2])
                t=A.test(st,c) if c else None
                if t is not None and not any(i==x[0] for i,_ in res): edges.append((k,src,[q[0] for q in X[:z]],x[0],t!=neg,B[k].labels))
    return res
def drop_decided(L, a, b, nm, par):
    r = decided(L, a, b, par, globals()) or []
    for i, t in r:
        m = K_IF.match(strip_cmt(L[i].rstrip('\r'))); L[i] = '\t%s' % (m.group(3) if t else '') + ('\r' if L[i].endswith('\r') else '')
    return len(r)
@idea
def i1225_test_already_answered(root):
    """A test that every way to it has answered already: `if (i >= n) goto L; .. n - i ..; if (n - i == 0) goto L;` (the count of a bdnz loop): the jump goes. Value numbers of the low 32 bits
    (sums, masks, shifts), an interval set for each and the orders of pairs, carried along the ways (blocks in dominance order, joins keep what all ways agree on, a loop's registers start unknown).
    Exact: the condition is a fact there."""
    each(root, drop_decided, 'i1225_test_already_answered')
@idea
def i1111b_mask_through_index(root):
    """lvx / stvx addresses `ea = (A + B) & ~15` where B holds a known multiple of 16 on every way (the li r10,16 / li r9,32 of unrolled code): `(A & ~15) + B`, the same number for every A; GCC then has
    one mask for all accesses on A, and reads them as [p, #B] from one host pointer (B from 0 to 4080: like REX_ADDR_D, an address that passes 4 GB would differ, and no guest address lies there)."""
    i1111_mask_through_index(root)
@idea
def i1215b_wrapped_mask_in_32_bits(root):
    """rlwinm / rlwimi whose mask wraps round (mb > me) copy the rotated word into the high half as well: a 64-bit rotate of the doubled word and a 64-bit mask (constants of up to three instructions).
    Where nothing reads the high half of the result (on every way out of the block), the 32-bit rotate and mask give the same low half."""
    i1215_wrapped_mask_in_32_bits(root)
# ---- 1250: one table of odds, for the tests inside the shared macros
MACROS = [   # the odds inside the shared macros (renut_pch.h)
    ('1180 the site word holds the target', r'(PPCFunc\* const rex_site_f_ = )\(uint32_t\)rex_site_c_ == rex_site_t_', r'\1__builtin_expect_with_probability((uint32_t)rex_site_c_ == rex_site_t_, 1, 0.97)'),
    ('1182 a fused multiply-add of singles', r'if \(__builtin_expect\((\(double\(fa\) == a\) & \(double\(fb\) == b\) & \(double\(fc\) == c\)), 1\)\)', r'if (__builtin_expect_with_probability(\1, 1, 0.995))'),
    ('1141 a call with one known target', r'(?m)^(#define REX_TRUSTED_CALL\(x, target, function, site, level\) )(REX_PROMOTED_IS\(x, target\))(?=\r?$)', r'\1__builtin_expect_with_probability(\2, 1, 0.98)'),   # (tools/trusted_calls.py writes the name later: only calls with one target in the list and 100 % of the census)
]
@idea
def i1250m_odds_in_shared_macros(root):
    """How often a test inside a shared macro (renut_pch.h) holds, where GCC's own guess for a plain hint (90 %) is known to be wrong: MACROS. Only the order of the blocks and what is kept in registers
    for which way change: a hint is no test and no statement moves. No hot copy is touched: tools/trusted_calls.py and the other steps behind this one find the calls by their text."""
    p = PCH(root); s = rd(p); t = s; seen = collections.Counter()
    for name, x, y in MACROS: t, c = re.subn(x, y, t); seen[name[:4]] += c
    if t != s: wr(p, t)
    print('i1250m_odds_in_shared_macros: ' + ', '.join('%s %d' % x for x in sorted(seen.items())))
CERTAIN = [   # tests of what never happens: the odds say so (GCC takes 90 % for a plain hint, and keeps registers and lays out blocks for the other tenth)
    (True, r'(?m)^(\tmlk_\d+ = )(::banjo::hand::detail::Straight\((?:[^()]|\((?:[^()]|\([^()]*\))*\))*\));', r'\1__builtin_expect_with_probability(\2, 1, 0.9999);'),   # sixteen bytes over the end of the address space
    (True, r'if \((::banjo::hand::detail::Straight\((?:[^()]|\((?:[^()]|\([^()]*\))*\))*\))\) \[\[likely\]\]', r'if (__builtin_expect_with_probability(\1, 1, 0.9999)) [[likely]]'),
    (False, r'(?m)^(#define REX_STRAIGHT_LOAD\(a, n\) )\((REX_PHYS_HOST_OFFSET\(a\) == REX_PHYS_HOST_OFFSET\(\(u32\)\(a\) \+ \(n\) - 1u\))\)', r'\1(__builtin_expect_with_probability(\2, 1, 0.9999))'),   # the same test as idea 645 writes it
    (False, r'if \(\((bits|uint32_t\(v\)) << 1\) == 0\) \[\[likely\]\] return converted;', r'if (__builtin_expect_with_probability((\1 << 1) == 0, 1, 0.9999)) [[likely]] return converted;'),   # a single that is no zero and reads as one: a denormal
    (False, r'if \(\(\(rex_pe_ \^ \(rex_pe_ \+ \(u32\)\(a\)\)\) >> 12\) == 0\) \[\[likely\]\]', r'if (__builtin_expect_with_probability(((rex_pe_ ^ (rex_pe_ + (u32)(a))) >> 12) == 0, 1, 0.98)) [[likely]]'),   # a step of some bytes leaves a page of 4,096
]
@idea
def i1251_what_never_happens(root):
    """The tests of what never happens say so (CERTAIN): sixteen bytes over the end of the address space, a denormal single, one step of an array over a page's end. Hints only: no test goes, no statement moves."""
    n = 0; p = PCH(root)
    for q in [p] + HOT(root):
        s = rd(q); t = s
        for text, x, y in CERTAIN:
            if q == p or text: t, c = re.subn(x, y, t); n += c
        if t != s: wr(q, t)
    print('i1251_what_never_happens: %d places' % n)
_SLOTST = re.compile(r'^\tBANJO_HOT_STORE_D_(U64|F64BE|U32)\(REX_R1P?\(l_r1\.u32\), (-?\d+), ((?:l_|ll_)?[rf]\d+)\.(u64|f64|u32)\);(?:  //.*)?\r?$')
_SLOTLD = re.compile(r'^\t((?:l_|ll_)?(?:[rf]\d+|temp|fb\d+))\.(u64|u32) = REX_LOAD_D_(U64|U32)(?:_R)?\(REX_R1P?\(l_r1\.u32\), (-?\d+)\);(  //.*)?\r?$')
_R1MOVE = re.compile(r'^\tl_r1\.[us]64 = l_r1\.[us]64 ([-+]) (\d+);(?:  //.*)?\r?$')
_PLAINSET = re.compile(r'^\t((?:l_|ll_)?(?:[rf]\d+|temp|ctr|fb\d+))\.\w+ = ((?:[^;=]|[=!<>]=)*);(?:  /[/*].*)?\r?$')
_R1SAFE = re.compile(r'REX_R1[PQ]?K?\(l_r1(?:\.u32)?(?:, \w+)?\)|\? l_r1\.u32 :|, l_r1\.u32\)\);|^\tea = -?\d+ \+ l_r1\.u32;|REX_STACK_RANGE\(l_r1\)|PPCRegister& l_r1\b|PPCRegister l_r1 = ctx\.r1;|^\tl_r1\.[us]64 = l_r1\.[us]64 [-+] \d+;')
@idea
def i1255_own_frame_word_from_its_register(root):
    """A doubleword or word of the function's own frame (or of the scratch area under r1) that is loaded behind labels, where every way there has stored it from the same register and changed neither since: the
    register is taken (the C library's sine: `stfd f12,-8(r1)`, eight blocks later `ld r10,-8(r1)`). 876 and 914 do it within one straight stretch. Exact: a forward analysis over the function; a call ends
    everything, a store that is not through r1 ends everything where the function makes an address in its frame, only places below the r1 of the entry count (above it lies the caller's frame)."""
    def fn(L, a, b, nm, par):
        if not any(_SLOTLD.match(L[i]) for i in range(a, b)) or not any(_SLOTST.match(L[i]) for i in range(a, b)): return 0
        taken = any(re.search(r'\bl_r1\b', _R1SAFE.sub('', L[i])) for i in range(a + 1, b) if not L[i].startswith('//') and 'sub_' not in L[i] and '\tl_r1 = ctx.r1' not in L[i])
        def step(l, S, off):
            if NOOP.match(l) or not S and not _SLOTST.match(l) and not _R1MOVE.match(l): return S, off
            m = _R1MOVE.match(l)
            if m: return S, off + int(m.group(1) + m.group(2))
            if 'sub_' in l or 'CALL' in l or 'ctx.r1 ' in l or re.search(r'\bl_r1(?:\.\w+)? = ', l): return {}, off
            m = _SLOTST.match(l)
            if m:
                n = 4 if m.group(1) == 'U32' else 8; d = off + int(m.group(2)); S = {k: v for k, v in S.items() if k + v[0] <= d or d + n <= k}
                if d + n <= 0: S[d] = (n, m.group(3), m.group(4))
                return S, off
            x = _PLAINSET.match(l)
            if x and not re.search(r'STORE|CAS|asm|s\.', l.split('//')[0]): return {k: v for k, v in S.items() if v[1] != x.group(1)}, off
            q = re.search(r'STORE\w*\(REX_R1P?\(l_r1\.u32\), (-?\d+), ', l)
            if q and l.count('STORE') <= 2 and not re.search(r'128|VEC|STV', l): d = off + int(q.group(1)); S = {k: v for k, v in S.items() if k + v[0] <= d or d + 8 <= k}   # (at most a pair of words)
            elif re.search(r'STORE|s\.Note|store|REX_ST|INTERLOCKED|CAS|NATIVE|memcpy|memset|FILL|COPY|SAVE|dcbz', l, re.I) and taken: return {}, off
            t = re.sub(r'^\tif \([^{]*\) goto|^\t(?:l_)?cr\d\.compare<\w+>\([^;]*\);|^\tBANJO_HOT_STORE\w*\([^;]*\);|^\tREX_CARD\w*\([^;]*\);|^\tREX_PF\w*\([^;]*\);', '', l)
            return {k: v for k, v in S.items() if not re.search(r'\b%s\b' % v[1], t)}, off
        IN = {}; end = re.compile(r'^\t(?:goto \w+;|return;|\{.*(?<!if \(s\.Stopped\(\)\) )(?<!if \(s\.Open\(\)\) )\breturn; \}\r?$|__builtin_trap)')      # (behind `{ f_sub_X(...); if (s.Stopped()) return; }` it goes on)
        def meet(g, S, off):
            x = IN.get(g); y = (dict(S), off) if x is None else ({k: v for k, v in x[0].items() if S.get(k) == v}, off) if x[1] == off else ({}, off)
            if x is None or y != x and x[0]: IN[g] = y; return True
            return False
        for _ in range(40):
            ch = False; S = {}; off = 0; live = True
            for i in range(a + 1, b):
                l = L[i]; m = LABEL.match(l)
                if m:
                    if live: ch |= meet(m.group(1), S, off)
                    live = m.group(1) in IN
                    if live: S, off = dict(IN[m.group(1)][0]), IN[m.group(1)][1]
                    continue
                if not live: continue
                S, off = step(l, S, off)
                for g in set(re.findall(r'\bgoto (\w+)', l)): ch |= meet(g, S, off)
                if end.match(l): live = False
            if not ch: break
        else: return 0
        k = 0; S = {}; off = 0; live = True
        for i in range(a + 1, b):
            l = L[i]; m = LABEL.match(l)
            if m:
                live = m.group(1) in IN
                if live: S, off = dict(IN[m.group(1)][0]), IN[m.group(1)][1]
                continue
            if not live: continue
            m = _SLOTLD.match(l)
            if m:
                v = S.get(off + int(m.group(4))); n = 4 if m.group(3) == 'U32' else 8
                if v and v[0] == n and not (n == 4 and v[2] != 'u32') and m.group(1) != v[1]:
                    L[i] = '\t%s.%s = %s.%s;  // (1255) %s' % (m.group(1), m.group(2), v[1], 'u32' if n == 4 else 'u64', m.group(5) or ''); k += 1
            S, off = step(l, S, off)
            if end.match(l): live = False
        return k
    each(root, fn, 'i1255_own_frame_word_from_its_register')
ONE_TARGET = re.compile(r'^(\t+)if \(((?:\(!\w+\) & )?REX_PROMOTED_IS\(ctr\.u32, 0x[0-9A-F]{8}u\))\)(?= \[\[likely\]\] \{)')   # ((!t) &: 1211's test of the object with it)
@idea
def i1141p_one_named_target(root):
    """A call through a pointer that names one target only: the question whether it is that one says yes 98 times in 100 (GCC takes 90 for a plain hint and lays out the call by the table for the other
    ten). A hint only. tools/trusted_calls.py, which runs behind this step, takes the hint for part of the question; the places it names have the same odds from its macro (1250m)."""
    n = 0
    for p in HOT(root):
        s = rd(p); L = s.split('\n'); k = 0
        for i, l in enumerate(L):
            if l.count('REX_PROMOTED_IS(') != 1: continue
            t = ONE_TARGET.sub(r'\1if (__builtin_expect_with_probability(\2, 1, 0.98))', l)
            if t != l: L[i] = t; k += 1
        if k: wr(p, '\n'.join(L)); n += k
    print('i1141p_one_named_target: %d places' % n)

# ---- 1273: names of the context's own fields
_FN72 = re.compile(r'^(?:BANJO|\[\[|static).*\bvoid (\w+_sub_[0-9A-F]{8}\w*)\((PPCContext& [^{};]*)\) \{\s*$')
_CALL72 = re.compile(r'(?<!\w)(\w+_sub_[0-9A-F]{8}\w*)\(([^()]*)\)')
_REF72 = re.compile(r'\bPPC\w+& (\w+) = ctx\.(\w+);')
_IN72 = re.compile(r'(?<![\w.&*])(\w+) = ctx\.(\w+); ?')
_OUT72 = re.compile(r'(?<![\w.])ctx\.(\w+) = (\w+); ?')
def own_fields(L):
    """member -> (first line, last line, {name: field}): the names that are the context's own field: `T& l_x = ctx.x;`, and a reference parameter for which every call in the file lends that field"""
    F = {}; i = 0
    while i < len(L):
        m = _FN72.match(L[i])
        if m:
            b = i + 1
            while b < len(L) and not L[b].startswith('}'): b += 1
            P = [x.strip() for x in m.group(2).split(',')]; F[m.group(1)] = (i, b, [(re.split(r'[ &]+', x)[-1], bool(re.search(r'PPC\w+& ?\w+$', x))) for x in P], P[0]); i = b
        i += 1
    TOP = object(); S = {f: [] for f in F}; own = {}; bad = set()
    for f, (a, b, P, _) in F.items():
        own[f] = {n: TOP for n, r in P[1:] if r}
        for l in L[a + 1:b]:
            for m in _REF72.finditer(l): own[f][m.group(1)] = m.group(2)
    for f, (a, b, P, _) in F.items():
        for l in L[a + 1:b]:
            for m in re.finditer(r'(?<!\w)\w+_sub_[0-9A-F]{8}\w*', l):   # (a member's name that is not a plain call of it: nothing known about its arguments)
                if m.group(0) not in F: continue
                c = _CALL72.match(l, m.start())
                A = [x.strip() for x in c.group(2).split(',')] if c else []
                if len(A) != len(F[m.group(0)][2]) or A[0] != 'ctx': bad.add(m.group(0))
                else: S[m.group(0)].append((f, A))
        for l in L[a + 1:b]:   # (a second thing of the same name in the body: which one is meant is not looked into)
            for m in re.finditer(r'\bPPC\w+&? (\w+)(?:\{\}|;| = )', l):
                if m.group(1) in own[f] and not _REF72.search(l): own[f][m.group(1)] = None
    def val(f, x):
        m = re.fullmatch(r'ctx\.(\w+)', x); return m.group(1) if m else own[f].get(x)
    fixed = {(f, m.group(1)) for f, (a, b, P, _) in F.items() for l in L[a + 1:b] for m in _REF72.finditer(l)}
    again = True
    while again:
        again = False
        for g, (a, b, P, _) in F.items():
            for k, (n, r) in enumerate(P):
                if not k or not r or (g, n) in fixed or own[g][n] is None: continue
                v = [val(f, A[k]) for f, A in S[g]]; w = [x for x in v if x is not TOP]
                new = None if g in bad or not v else TOP if not w else w[0] if all(x == w[0] for x in w) else None
                if new is not own[g][n] and new != own[g][n]: own[g][n] = new; again = True
    return {f: (a, b, {n: x for n, x in own[f].items() if isinstance(x, str)}) for f, (a, b, P, _) in F.items()}

# ---- 1273: a name of the context's own field is the field
@idea
def i1273_the_field_itself(root):
    """`ctx` is x27 for good here (idea 267); a reference made from it (`PPCRegister& l_f3 = ctx.f3;`, or a member's parameter for which every call in the file lends `ctx.f3`) is a pointer of its own, which GCC
    keeps in a saved register over the calls and cannot see to be x27 + offset again behind them. Written as the field itself the second pointer goes, and what stands in the field is one value under
    one name; `ctx.v0 = ctx.v0;` (1272) goes with it. Exact: the same object."""
    n = d = nf = 0
    for p in HOT(root):
        s = rd(p); L = s.split('\n'); k = 0
        if 'ctx.' not in s: continue
        for f, (a, b, own) in own_fields(L).items():
            own = {x: y for x, y in own.items() if x.startswith('l_')}
            if not own: continue
            rx = re.compile(r'(?<![\w.])(%s)(?!\w)' % '|'.join(sorted(own, key=len, reverse=True)))
            if any(re.search(r'\[[&=][^\]]*\]\s*(?:\(|\{)|#', L[i]) and rx.search(L[i]) for i in range(a + 1, b)): continue   # (a lambda or a directive that names one: left alone)
            for i in range(a + 1, b):
                l = L[i]
                if l.lstrip().startswith('//') or not rx.search(l) and ' = ctx.' not in l: continue
                t = re.sub(r'\bPPC\w+& (\w+) = ctx\.(\w+); ?', lambda m: '' if own.get(m.group(1)) == m.group(2) else m.group(0), l)
                t = rx.sub(lambda m: 'ctx.' + own[m.group(1)], t)
                def same(m):
                    nonlocal d
                    h = t[:m.start()].rstrip()
                    if h and h[-1] not in '{;}' or not h and L[i - 1].rstrip().endswith((')', 'else')) and not L[i - 1].lstrip().startswith('//'): return m.group(0)
                    d += 1; return ''
                t = re.sub(r'(?<![\w.])ctx\.(\w+) = ctx\.\1; ?', same, t)
                if t != l: k += 1; L[i] = t if t.strip() else '\t;' + ('\r' if l.endswith('\r') else '')
            n += len(own)
        if k: wr(p, '\n'.join(L)); nf += 1
    print('i1273_the_field_itself: %d names, %d copies onto itself in %d files' % (n, d, nf))

def _keep_reset_guard(rule):
    """tools/reset_guard.py skips every round but the last of a loop it knows by its text (console, 27 December 2026: the main thread -1.94 %), more than any rule here saves: a copy whose loop a rule makes
    unknown to it is given back as it was."""
    import functools, glob, os, sys

    def loops(s, rg):
        n = 0; L = s.replace('\r', '').split('\n')
        for i, l in enumerate(L):
            if l != rg.HEAD: continue
            j = next((k for k in range(i, len(L)) if L[k] == '\t}' and 'goto loc_' in L[k - 1]), None)
            if j is None: continue
            try: rg.plan(L, i, j + 1); n += 1
            except rg.No: pass
        return n

    @functools.wraps(rule)
    def run(root):
        rg = None
        if os.environ.get('RENUT_RESET_GUARD') != '0':
            sys.path.insert(0, os.environ.get('RENUT_TOOLS') or os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
            try: import reset_guard as rg
            except ImportError: pass
            finally: sys.path.pop(0)
        old = {}
        for p in HOT(root) if rg else ():
            with open(p, encoding='utf-8', newline='') as f: s = f.read()
            if rg.HEAD in s and loops(s, rg): old[p] = s
        rule(root)
        for p, s in old.items():
            with open(p, encoding='utf-8', newline='') as f: t = f.read()
            if t != s and loops(t, rg) < loops(s, rg):
                with open(p, 'w', encoding='utf-8', newline='') as f: f.write(s)
                print('%s: %s left as it was (the reset guard\'s loop)' % (rule.__name__, os.path.basename(p)))
    return run

i1174c_sum_added_once = _keep_reset_guard(i1174c_sum_added_once)
