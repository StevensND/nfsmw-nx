"""Port 1291 (tools/codegen_batch9.py): i1832, i1703, i1710, i1712, i1765, i1824, i1713b, i1714b, i1715, i1716, i1717c, i1720b, i1804, i1730c, i1744, i1746, i1750, i1753, i1821, i1822, i1790, i1802, i1805, i1813, i1814, i1810, i1811, i1836."""
import re, glob, sys, os
_ANYCALL = re.compile(r'ctx, base|\bREX_CALL_INDIRECT|\bRexCallTarget|\brex_target_function_|__imp__')  # any call, a site of an indirect one too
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
if (TOOLS_ := os.path.dirname(os.path.dirname(os.path.abspath(__file__)))) not in sys.path: sys.path.append(TOOLS_)
from line_reader import REGT, REG, WFULL, WPART, WVEC, WCMP, WCMP2, INC, strip_cmt, Bodies, CALLS, own, with_own, handed, rw_line as rw_   # what a line reads and writes (one reader for all rules)
FCALL = re.compile(r'\bf_sub_[0-9A-F]{8}\(ctx, base, s(?:, ([^;{}]*?))?\);')
LABEL = re.compile(r'^(loc_[0-9A-Za-z_]+|LOC\w*):')
GOTO = re.compile(r'\bgoto (\w+);')
RWC = {}
def rw(l):
    """rw_ remembered by the line's text (fresh sets each time)"""
    c = RWC.get(l)
    if c is None: c = RWC[l] = rw_(l)
    return with_own(l, set(c[0]), set(c[1]), set(c[2]))
class Blk: __slots__ = ('a', 'b', 'labels', 'succ', 'pred', 'term', 'cond', 'live_in', 'live_out', 'hit', 'use', 'df', 'ins')
def ln(L, i, y):
    """line i of block y as the analyses may read it: a line inside braces that go over several lines may not run, so it is shown under a condition (nothing it writes counts as written for certain)"""
    return '\tif (may) { ' + strip_cmt(L[i]).strip() + ' }' if i in y.ins else L[i]
def uneven(t): return t.count('{') != t.count('}')   # a line that opens or closes braces over several lines: straight walks stop there
def braces(L, a, b):
    """(opening line, first line inside, closing line) of the braces that go over several lines and may be passed by, chosen among or run again; a plain `{ .. }` with nothing but statements in it is straight code"""
    out = []; d = 0; o = None; plain = True
    for i in range(a, b):
        t = strip_cmt(L[i]); was = d; d += t.count('{') - t.count('}')
        if was == 0 and d > 0: o = i; plain = t.lstrip().startswith('{')
        elif was > 0 and o is not None:
            if d > 0 and (uneven(t) or re.match(r'\s*\}|.*\{\s*$', t)) or re.search(r'\b(?:case|default|while|do|for|goto|switch)\b', t): plain = False
            if d <= 0:
                if not plain: out.append((o, o + 1, i))
                o = None
    return out
CGO = re.compile(r'^\tif \((?:__builtin_expect_with_probability\()?(!?(?:cr\d|l_cr\d)\.(?:lt|gt|eq|so)|ctr\.u32 [!=]= 0(?: && !?cr\d\.\w+)?)(?:, 1, [\d.]+\))?\) goto (\w+);\r?$')
def blocks(L, a, b, par):
    """blocks of a body: split at labels and at lines that hold a goto / return at top level; succ holds block indexes. Braces that go over several lines: the opening line ends its block, every line inside is a block of
    its own, and the opening line leads to each of them and to what stands behind, the last one back to the first (else arms, switches, loops: more ways than there are, never fewer)"""
    B = []; cur = None; depth = 0; left = False; ways = []; opens = {o: c for o, _, c in braces(L, a, b)}; end = -1
    def new(i):
        x = Blk(); x.a = i; x.b = i; x.labels = []; x.succ = []; x.pred = []; x.term = None; x.cond = None; x.hit = None; x.ins = set(); B.append(x); return x
    cur = new(a); i = a; first = None
    while i < b:
        l = L[i]; m = LABEL.match(l); inside = i <= end
        if m and not inside:
            if cur.b > cur.a and any(L[k].strip() and not LABEL.match(L[k]) for k in range(cur.a, cur.b)):
                cur.term = 'fall'; cur = new(i)
            cur.labels.append(m.group(1)); cur.b = i + 1; i += 1; continue
        t = strip_cmt(l); depth += t.count('{') - t.count('}')
        cur.b = i + 1; left = left or GOTO.search(t) is not None
        if cur.hit is None:
            h = re.match(r'\ts\.Hit\((\d+)\)', l)
            if h: cur.hit = int(h.group(1))
        if i in opens: end = opens[i]; first = len(B); cur.term = 'fall'; cur = new(i + 1); left = False
        elif inside:
            cur.ins.add(i); cur.term = 'fall'
            if i == end: ways += [(first - 1, k) for k in range(first, len(B) + 1)] + [(len(B) - 1, first)]
            cur = new(i + 1); left = False
        else:
            m = CGO.match(l)
            if m: cur.term = 'cgoto'; cur.cond = (m.group(1), m.group(2), i); cur = new(i + 1)
            elif re.match(r'^\tgoto \w+;', l): cur.term = 'goto'; cur = new(i + 1)
            elif re.match(r'^\t(return;|\{[^}]*\breturn; \})', l) and 'if (' not in l: cur.term = 'ret'; cur = new(i + 1)
            elif re.match(r'^\t__builtin_trap\(\);', l): cur.term = 'ret'; cur = new(i + 1)
            elif left: cur.term = 'fall'; cur = new(i + 1)
            left = False
        i += 1
    if cur.a == cur.b: B.pop()
    lab = {x: k for k, y in enumerate(B) for x in y.labels}; ok = depth == 0
    for k, y in enumerate(B):
        txt = '\n'.join(L[y.a:y.b])
        S = {q for o, q in ways if o == k and q < len(B)} if ways else set()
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
            r, f, w = rw(ln(L, i, y))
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
CHANGED = []   # (file, line numbers changed, before): what my home tool weighs
def each(root, fn, name, cond=None):
    """fn(L, a, b, name, par) -> number of places; L edited in place, one list entry a line (an entry may be made '' or hold several lines)"""
    n = 0; nf = 0
    for p in HOT(root):
        s = rd(p)
        if cond and not re.search(cond, s): continue
        L = s.split('\n'); O = list(L); k = 0
        for a, b, nm, par in bodies(L): k += fn(L, a, b, nm, par)
        if k: wr(p, '\n'.join(L)); n += k; nf += 1; CHANGED.append((p, [i for i in range(len(L)) if L[i] != O[i]], O))
    print('%s: %d places in %d files' % (name, n, nf))
def pch_add(root, tag, lines):
    """a macro block at the end of the pch, once"""
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    if tag not in s: wr(p, s.rstrip() + nl + nl.join(lines) + nl)
# a move or a sum of registers and constants into a whole integer register: no memory, no trap
PUREINT = re.compile(r'^\t((?:l_|ll_)?r\d+)\.([us]64) = ([^;]*);(?:  //.*)?\r?$')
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
            for i in range(y.a, y.b): step(st, ln(L, i, y))
            for s in y.succ:
                o = inn[s]
                n = dict(st) if o is None else {r: v for r, v in o.items() if st.get(r) == v}
                if n != o: inn[s] = n; ch = True
    return inn, step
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
            for i in range(y.a, y.b): step(st, ln(L, i, y))
            for s in y.succ:
                o = inn[s]; n = dict(st) if o is None else {r: v for r, v in o.items() if st.get(r) == v}
                if n != o: inn[s] = n; ch = True
    return inn, step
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
            for i in range(y.a, y.b): st = step(st, ln(L, i, y))
            for q in y.succ:
                n = st if inn[q] is None else inn[q] & st
                if n != inn[q]: inn[q] = n; ch = True
    return inn, step
_V = r'(?:l_)?v\d+'
def brace_edges(L, a, b):
    """ways the lines' order does not show: from an opening line to every line inside and behind, from the last line inside back to the first (a loop)"""
    E = {}
    for o, f, c in braces(L, a, b):
        E.setdefault(o, []).extend([j for j in range(f, c + 2) if j <= b]); E.setdefault(c, []).append(f)
    return E
def lineflow(L, a, b, transfer):
    """forward must-analysis by lines: transfer(line index, state) -> state; states are frozensets, met by intersection. Returns the state before every line (None: not reached)"""
    pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}; more = brace_edges(L, a, b)
    st = [None] * (b - a + 1); st[0] = frozenset(); work = [a]
    while work:
        i = work.pop()
        if i >= b: continue
        l = strip_cmt(L[i]); n = transfer(i, st[i - a]); nx = [pos[g] for g in GOTO.findall(l) if g in pos]
        if not re.match(r'^\t(?:goto \w+;|return;)', l): nx.append(i + 1)
        for j in nx + more.get(i, []):
            o = st[j - a]; m = n if o is None else o & n
            if o is None or m != o: st[j - a] = m; work.append(j)
    return st
# ================================================================ ideas 1700 ..: words packed into vectors
PACK = ['// batch 10, idea 1700: four words into a vector as two pairs (orr, orr, fmov, ins)',
 '#ifndef REX_PACK4_LANES', '#define REX_PACK4_LANES 1',
 '[[gnu::always_inline]] static inline simde__m128i RexPack4Lanes(u32 l0, u32 l1, u32 l2, u32 l3) noexcept {',
 '  const u64 lo = (u64(l1) << 32) | l0, hi = (u64(l3) << 32) | l2;',
 '  return simde__m128i_from_neon_u64(vcombine_u64(vcreate_u64(lo), vcreate_u64(hi)));',
 '}', '#endif']
R1N = r'(?:l_r1|ctx\.r1|r1l)'
FWD4 = re.compile(r'^\tREX_STACK_FWD4\((\S+), ea, \(u32\)\((%s)\.u32\) \+ \((-?\d+)\), (.*)\);(\r?)$' % R1N)
GPRN = r'(?:l_|ll_|ctx\.)?r\d+'
SADD = re.compile(r'^\t(%s)\.[su]64 = (%s)\.[su]64(?: ([+-]) (-?\d+))?;' % (GPRN, GPRN))
EAR = re.compile(r'^\tea = (?:REX_STACK_VEC_EA\([^;]*, )?\((%s)\.u32\) & ~0xF\)?;' % GPRN)
WGPR = re.compile(r'(?<![\w.])(%s)(?:\.\w+)? (?:[-+|&^]|<<|>>)?= ' % GPRN)
def gprs_written(t):
    """the general registers a line without its comment writes, the context's too: by an assignment, or by a macro that is handed them"""
    return {w.group(1) for w in WGPR.finditer(t)} | {r for r in handed(t)[0] if re.fullmatch(GPRN, r)}
def r1_offsets(L, a, b):
    """for every line of a body: the general registers known to be r1 + constant before it (straight-line code only: forgotten at labels and calls); ea too"""
    st = {}; out = []; r1 = None
    for i in range(a, b):
        l = L[i]; out.append(dict(st)); t = strip_cmt(l)
        if LABEL.match(l) or 'f_sub_' in t or _ANYCALL.search(t) or uneven(t): st = {}; continue
        m = SADD.match(l); v = None
        if m:
            r, q, sg, n = m.groups(); n = int(n or 0) * (-1 if sg == '-' else 1)
            if re.fullmatch(R1N, q): v = n + st.get('r1', 0)
            elif q in st: v = st[q] + n
            if re.fullmatch(R1N, r):   # r1 itself moves: offsets are counted from the r1 of the start of the stretch
                st['r1'] = v if v is not None else None
                if v is None: st = {}
                continue
        e = EAR.match(l)
        for w in gprs_written(t): st.pop(w, None)
        if re.search(r'\bea = ', t): st.pop('ea', None)
        if m and v is not None: st[m.group(1)] = v
        if e and e.group(1) in st and st[e.group(1)] % 16 == 0 and st.get('r1', 0) % 16 == 0: st['ea'] = st[e.group(1)]
        if GOTO.search(t) and not t.startswith('\tif') or re.match(r'^\t(?:return;|\{.*return; \})', t): st = {}
    return out
FWST = re.compile(r'^\tBANJO_HOT_STORE_D_U32\((?:REX_R1\()?(%s)\.u32\)?, (-?\d+), \((rex_fw\d+) = \((.*)\)\)\);(\r?)$' % R1N)
R1MEM = re.compile(r'(?:REX_LOAD|BANJO_HOT_STORE)_D_\w+\((?:REX_R1\()?(%s)\.u32\)?, (-?\d+)' % R1N)
STOPL = re.compile(r'^\tif \(s\.Stopped\(\)\) return;\r?$')
def r1_tainted(L, a, b):
    """registers that may hold an address made from r1 anywhere in the body (flow-insensitive)"""
    T = {'l_r1', 'ctx.r1', 'r1l'}; ch = True
    while ch:
        ch = False
        for i in range(a, b):
            t = strip_cmt(L[i]); h = {x for x in handed(t)[0] if re.fullmatch(GPRN, x)} - T
            if h and set(re.findall(r'(?<![\w.])(%s)\b' % GPRN, t)) & T: T |= h; ch = True   # (REX_LOOP_IN(ll_r9, l_r9): a copy)
            for m in re.finditer(r'(?<![\w.])(%s)(?:\.\w+)? = ([^;]*);' % GPRN, t):
                e = m.group(2)
                if m.group(1) in T: continue
                srcs = set(re.findall(r'(?<![\w.])(%s)\b' % GPRN, re.sub(r'REX_LOAD_\w+\(.*\)', '', e)))
                if srcs & T: T.add(m.group(1)); ch = True
    return T
def last_def(L, a, i, r):
    """the text a register was last given in the stretch before line i, or None"""
    for x in range(i - 1, a - 1, -1):
        l = strip_cmt(L[x])
        if LABEL.match(l) or _ANYCALL.search(l) or uneven(l): return None
        if r in gprs_written(l):
            m = re.match(r'^\t%s\.[su]64 = ([^;]*);' % re.escape(r), l); return m.group(1) if m else None
    return None
def leaks(L, a, b, T):
    """does the body store an address made from r1 anywhere but as the frame's back chain, or hand one to a call: then a pointer read from memory may be one"""
    for i in range(a, b):
        t = strip_cmt(L[i])
        if _ANYCALL.search(t): return True
        if 'STORE' in t and 'REX_CHAIN_STORE' not in t:
            for m in re.finditer(r'STORE\w*\(.*, ([^,]*)\)+;', t):
                if set(re.findall(r'(?<![\w.])(%s)\b' % GPRN, m.group(1))) & T: return True
    return False
def apart(L, a, i, r, off, at, T, d=None, leak=False):
    """is the word at r + d (d None: any) before line i surely outside [at, at + 16) of the frame: r was not made from r1, or is r1 + a known constant elsewhere"""
    if r in off and d is not None: return not at - 7 <= off[r] - off.get('r1', 0) + d < at + 16
    if r not in T and not leak: return True
    e = last_def(L, a, i, r)
    return e is not None and (re.fullmatch(r'-?\d+', e) is not None or e.startswith('REX_LOAD') and not leak)
PUT4 = ['// batch 10, idea 1702: four stack words stored one by one and then loaded as a vector: one store of the vector',
 '#define REX_STACK_PUT4(vd, r, d, w0, w1, w2, w3) do { const simde__m128i rex_p4_ = RexPack4Lanes(__builtin_bswap32(w0), __builtin_bswap32(w1), __builtin_bswap32(w2), __builtin_bswap32(w3)); \\',
 '  if (s.Note((u32)(r) + (u32)(d), 16)) simde_mm_storeu_si128((simde__m128i*)REX_ADDR_D(REX_R1(r), d), rex_p4_); \\',
 '  simde_mm_store_si128((simde__m128i*)(vd).u8, REX_BSWAP128(rex_p4_)); } while (0)']
def put4(root, name, forms):
    pch_add(root, 'idea 1700', PACK); pch_add(root, 'idea 1702', forms)
    def fn(L, a, b, nm, par):
        k = 0; off = r1_offsets(L, a, b); T = None; todo = []
        for j in range(a, b):
            m = FWD4.match(L[j])
            if not m or off[j - a].get('ea') != int(m.group(3)) + off[j - a].get('r1', 0): continue
            ws = m.group(4).split(', '); at = int(m.group(3))
            if len(ws) != 4 or not all(re.fullmatch(r'rex_fw\d+', w) for w in ws) or len(set(ws)) != 4: continue
            st = {}; i = j - 1; ok = True
            while i >= a and len(st) < 4:
                l = L[i]
                if LABEL.match(l) or GOTO.search(l) or _ANYCALL.search(l) or uneven(strip_cmt(l)) or re.search(r'\breturn;', l) and not STOPL.match(l): ok = False; break
                q = FWST.match(l)
                if q and q.group(3) in ws:
                    if int(q.group(2)) != at + 4 * ws.index(q.group(3)) or q.group(1) != m.group(2) or not STOPL.match(L[i + 1]): ok = False; break
                    st[q.group(3)] = i
                i -= 1
            if not ok or len(st) < 4: continue
            first = min(st.values())
            if T is None: T = r1_tainted(L, a, b); leak = leaks(L, a, b, T)
            for i in range(first, j):
                l = strip_cmt(L[i])
                if re.search(r'(?<![\w.])%s\.\w+ [-+]?= ' % R1N, l): ok = False; break
                if FWST.match(l) or STOPL.match(l): continue
                hit = [int(x.group(2)) for x in R1MEM.finditer(l)]
                if any(at - 7 <= h < at + 16 for h in hit): ok = False; break
                if FWD4.match(l) and off[i - a].get('ea') == int(FWD4.match(l).group(3)) + off[i - a].get('r1', 0): continue
                for x in re.finditer(r'(?:REX_LOAD\w*|BANJO_HOT_STORE\w*)\((?:REX_R1\()?([^,;()]*)(?:\)?, (-?\d+))?', l):
                    r = re.match(r'(%s)\b' % GPRN, x.group(1))
                    if not r: ok = False
                    elif not re.fullmatch(R1N, r.group(1)) and not apart(L, a, i, r.group(1), off[i - a], at, T, int(x.group(2)) if x.group(2) else None, leak): ok = False
                if 'REX_RAW_ADDR' in l or 'REX_STACK_VEC(' in l:
                    e = off[i - a].get('ea')
                    if e is None or abs(e - off[i - a].get('r1', 0) - at) < 16: ok = False
                if not ok: break
            if ok: todo.append((j, m, ws, st))
        done = set()
        for j, m, ws, st in todo:
            if done & set(ws): continue
            done |= set(ws)
            for w, i in st.items():
                q = FWST.match(L[i]); L[i] = '\t%s = (%s);  // stored below, with its neighbours' % (w, q.group(4)) + q.group(5); L[i + 1] = ''
            L[j] = '\tREX_STACK_PUT4(%s, %s.u32, %s, %s);\n\tif (s.Stopped()) return;' % (m.group(1), m.group(2), m.group(3), ', '.join(ws)) + m.group(5); k += 1
        return k
    each(root, fn, name, 'REX_STACK_FWD4')
def fw_words(L, a, b):
    """where each rex_fwN = (..) word comes from: ('const', bits) | ('load', base register, offset, line of the load) | None"""
    out = {}; tmp = None; fb = {}
    for i in range(a, b):
        l = strip_cmt(L[i])
        if LABEL.match(l) or uneven(l): tmp = None; fb = {}
        m = re.match(r'^\ttemp\.u32 = rex::ppc::QuietSingleBits\((\w+)\.u32\);', l)
        if m: tmp = fb.get(m.group(1)); continue
        m = re.match(r'^\t(fb\d+|temp)\.u32 = (.*);\r?$', l)
        if m:
            e = m.group(2); v = None
            q = re.match(r'REX_RO(?:_CFG)?_U32\(0x[0-9A-Fa-f]+, (0x[0-9A-Fa-f]+)u?[,)]', e); g = re.fullmatch(r'REX_LOAD_D_U32\((?:REX_R1\()?(%s)\.u32\)?, (-?\d+)\)' % GPRN, e)
            if q: v = ('const', int(q.group(1), 16))
            elif g: v = ('load', g.group(1), int(g.group(2)), i)
            if m.group(1) == 'temp': tmp = v
            else: fb[m.group(1)] = v
            continue
        if re.search(r'\btemp\.\w+ = ', l): tmp = None
        m = re.search(r'\((rex_fw\d+) = \((.*?)\)\)\);', l) or re.match(r'^\t(rex_fw\d+) = \((.*?)\);', l)
        if m: out[m.group(1)] = tmp if m.group(2) == 'temp.u32' else None
    return out
def unwritten(L, i, j, reg): return not any(reg in gprs_written(strip_cmt(L[x])) or LABEL.match(L[x]) for x in range(i, j))
PUT4M = ['// batch 10, idea 1703: the same, of four words that were read one after another from sixteen bytes: one load and one store',
 '#define REX_STACK_COPY4(vd, r, d, r2, d2) do { const simde__m128i rex_p4_ = simde_mm_loadu_si128((simde__m128i*)REX_ADDR_D(r2, d2)); \\',
 '  if (s.Note((u32)(r) + (u32)(d), 16)) simde_mm_storeu_si128((simde__m128i*)REX_ADDR_D(REX_R1(r), d), rex_p4_); \\',
 '  simde_mm_store_si128((simde__m128i*)(vd).u8, REX_BSWAP128(rex_p4_)); } while (0)']
PUTX = re.compile(r'^\tREX_STACK_PUT4\((\S+), (%s)\.u32, (-?\d+), (.*)\);' % R1N, re.M)
@idea
def i1703_block_through_stack_copied(root):
    """i1702, and where the four words were read from sixteen bytes in a row by a register that has not changed since (`lwz / stw` or `lfs / stfs` four times, then lvx: the guest's way to load an unaligned
    vector), one unaligned load gives them all. The same bytes read and written; no store of the function stands between the reads and the vector's load but the words' own."""
    put4(root, 'i1702 inside 1703', PUT4 + PUT4M)
    def fn(L, a, b, nm, par):
        if not any('REX_STACK_PUT4(' in l for l in L[a:b]): return 0
        W = fw_words(L, a, b); k = 0; T = None
        for j in range(a, b):
            m = PUTX.match(L[j])
            if not m: continue
            o = [W.get(w) for w in m.group(4).split(', ')]
            if any(x is None or x[0] != 'load' for x in o) or len({x[1] for x in o}) != 1 or [x[2] for x in o] != [o[0][2] + 4 * q for q in range(4)]: continue
            f = min(x[3] for x in o)
            if not unwritten(L, f, j, o[0][1]): continue
            if T is None: T = r1_tainted(L, a, b)
            if o[0][1] in T: continue
            if any(CALLS.search(strip_cmt(L[x])) for x in range(f, j)): continue   # (a call may write the sixteen bytes)
            if any(re.search(r'STORE|simde_mm_storeu|ctx, base', L[x]) and not re.search(r'STORE_D_\w+\(REX_R1\(|STORE_D_\w+\(%s\.u32|REX_STACK_' % R1N, L[x]) and re.search(r'HOT_STORE|REX_RAW_ADDR\(ea\), ', L[x]) for x in range(f, j)): continue
            L[j] = L[j].replace(m.group(0), '\tREX_STACK_COPY4(%s, %s.u32, %s, %s.u32, %d);' % (m.group(1), m.group(2), m.group(3), o[0][1], o[0][2])); k += 1
        return k
    each(root, fn, 'i1703_block_through_stack_copied', 'REX_STACK_PUT4')
# ================================================================ ideas 1710 ..: floats
VSET = re.compile(r'^\t(?:/\*raw\*/ rraw_\w+ = [^;]*; )?simde_mm_store_(?:si128|ps)\(\s*(?:\(simde__m128i\*\))?((?:l_|ll_|ctx\.)?v\d+)\.\w+, (.*)\);(?:  //.*)?\r?$')
VREAD = re.compile(r'simde_mm_load_(?:si128|ps)\((?:\(simde__m128i\*\))?((?:l_|ll_|ctx\.)?v\d+)\.\w+\)')
VANY = re.compile(r'(?<![\w.])((?:l_|ll_|ctx\.)?v\d+)\b')
def top_args(e):
    """name and arguments of a call expression that is the whole of e, or None"""
    m = re.match(r'([\w:]+)\(', e)
    if not m or not e.endswith(')'): return None
    d = 0; out = []; cur = ''
    for k in range(m.end() - 1, len(e)):
        c = e[k]
        if c in '([{':
            d += 1
            if d == 1: continue
        elif c in ')]}':
            d -= 1
            if d == 0:
                if k != len(e) - 1: return None
                out.append(cur.strip()); return m.group(1), out
        if c == ',' and d == 1: out.append(cur.strip()); cur = ''
        else: cur += c
    return None
ARITH = {'simde_mm_add_ps', 'simde_mm_sub_ps', 'simde_mm_mul_ps', 'simde_mm_dp_ps', 'REX_VMADDFP', 'REX_VNMSUBFP', 'REX_VRSQRTEFP', 'REX_VREFP', 'simde_mm_cvtepi32_ps', 'REX_VCFSX_N', 'REX_VCFUX_N'}
MASKS = {'simde_mm_cmpeq_ps', 'simde_mm_cmpgt_ps', 'simde_mm_cmpge_ps', 'simde_mm_cmpeq_epi32', 'simde_mm_cmpgt_epi32'}
def vclass(e, st):
    """'n': no lane of the vector expression is a denormal single; 'm': every lane all ones or all zeros; None"""
    e = e.strip(); m = VREAD.fullmatch(e)
    if m: return 'n' if ('n', m.group(1)) in st else 'm' if ('m', m.group(1)) in st else None
    q = top_args(e)
    if not q: return None
    f, a = q
    if f in ARITH: return 'n'
    if f in MASKS: return 'm'
    if f == 'simde_mm_set1_epi32':
        z = re.fullmatch(r'int\((0x[0-9A-Fa-f]+|\d+)\)', a[0])
        if z:
            v = int(z.group(1), 0) & 0xFFFFFFFF
            return 'n' if v & 0x7FFFFFFF == 0 or v & 0x7F800000 else None
        return None
    if f in ('simde_mm_shuffle_epi32', 'simde_mm_permute_ps') or f.startswith('REX_SHUF_'): return vclass(a[0], st)
    if f in ('simde_mm_unpackhi_epi32', 'simde_mm_unpacklo_epi32', 'simde_mm_blend_ps', 'REX_BLEND2'):
        x, y = vclass(a[0], st), vclass(a[1], st); return x if x == y else None
    if f == 'simde_mm_or_si128':   # vsel: (~m & a) | (m & b)
        x, y = top_args(a[0]), top_args(a[1])
        if x and y and x[0] == 'simde_mm_andnot_si128' and y[0] == 'simde_mm_and_si128' and x[1][0] == y[1][0] and vclass(x[1][0], st) == 'm' and vclass(x[1][1], st) == 'n' and vclass(y[1][1], st) == 'n': return 'n'
        return None
    if f == 'simde_mm_and_si128':
        x, y = vclass(a[0], st), vclass(a[1], st)
        return 'm' if x == y == 'm' else 'n' if {x, y} == {'n', 'm'} else None
    return None
def vector_classes(L, a, b):
    def tr(i, st):
        l = strip_cmt(L[i])
        if _ANYCALL.search(l): return frozenset()
        m = VSET.match(L[i])
        if m:
            c = vclass(m.group(2), st); st = frozenset(x for x in st if x[1] != m.group(1))
            return st | {(c, m.group(1))} if c else st
        w = {r for r in VANY.findall(l)}
        if w and (re.search(r'(?<![\w.])(?:l_|ll_|ctx\.)?v\d+(?:\.\w+(?:\[\d+\])?)? [-+|&^]?= ', l) or 'simde_mm_store' in l and 'REX_STACK_VEC(' not in l and 'REX_RAW_ADDR(ea), ' not in l or re.match(r'\s*(?:REX_|\{|if|else)', l) and not re.search(r'^\tif \(s\.Note', l) or w & handed(l)[0]):
            st = frozenset(x for x in st if x[1] not in w)
        return st
    return lineflow(L, a, b, tr)
LANEP = re.compile(r'^(\t(%s|ctx\.f\d+)\.f64 = )REX_STACK_LANE\(((?:l_|ll_|ctx\.)?v\d+), (\d), rex::ppc::SingleToDoublePure\((fb\d+)\.u32\)\);' % FR)
@idea
def i1710_lane_of_computed_vector(root):
    """An lfs of a word of a vector that was just stored takes the vector's lane (REX_STACK_LANE), with the test for a denormal single that every exact lfs has (fcmp, a jump, ten cold instructions).
    Where the vector came out of arithmetic (or a choice, a shuffle, a splat of such), no lane can be denormal: the one flush mode makes every such result zero. Then the plain widening gives
    the same double. A whole-body forward analysis says which vectors these are; a NaN goes through the same widening in both forms."""
    def fn(L, a, b, nm, par):
        if not any('REX_STACK_LANE(' in l for l in L[a:b]): return 0
        st = vector_classes(L, a, b); k = 0
        for i in range(a, b):
            m = LANEP.match(L[i])
            if m and st[i - a] is not None and ('n', m.group(3)) in st[i - a]:
                L[i] = L[i].replace(m.group(0), '%sREX_STACK_LANE_PLAIN(%s, %s, double(std::bit_cast<float>(uint32_t(%s.u32))));' % (m.group(1), m.group(3), m.group(4), m.group(5))); k += 1
        return k
    each(root, fn, 'i1710_lane_of_computed_vector', 'REX_STACK_LANE\\(')
def fctiw_nan_signed(root):
    """does this tree's fctiw / fctiwz give a NaN's answer sign extended (port 1154's kFctiwNan) or as 0x80000000 zero extended (before it)? The new forms give the same as the tree's"""
    p = root + '/sdk/include/rex/ppc/diet_ops.h'
    try: return 'kFctiwNan = INT32_MIN' in rd(p)
    except OSError: return False
FCNAME = {'fctidz': 'RexFctidz', 'fctid': 'RexFctid', 'fctiwz': 'RexFctiwz', 'fctiw': 'RexFctiw'}
FCTIS = ['// batch 10, idea 1712: float to integer of a value known to be a single: converted from the single (no widening first)',
 '#ifndef REX_FCTI_SINGLE', '#define REX_FCTI_SINGLE 1', '@W',
 '[[gnu::always_inline]] static inline int64_t RexFctidzS(double d) noexcept { const float v = float(d); int64_t r; asm("fcvtzs %x0, %s1" : "=r"(r) : "w"(v)); return __builtin_isnan(v) ? INT64_MIN : r; }',
 '[[gnu::always_inline]] static inline int64_t RexFctidS(double d) noexcept { const float v = float(d); if (__builtin_isnan(v)) [[unlikely]] return INT64_MIN; float t; asm("frinti %s0, %s1" : "=w"(t) : "w"(v)); int64_t r; asm("fcvtzs %x0, %s1" : "=r"(r) : "w"(t)); return r; }',
 '[[gnu::always_inline]] static inline int64_t RexFctiwzS(double d) noexcept { const float v = float(d); int32_t r; asm("fcvtzs %w0, %s1" : "=r"(r) : "w"(v)); return __builtin_isnan(v) ? REX_FCTIW_NAN_ : int64_t(r); }',
 '[[gnu::always_inline]] static inline int64_t RexFctiwS(double d) noexcept { const float v = float(d); if (__builtin_isnan(v)) [[unlikely]] return REX_FCTIW_NAN_; float t; asm("frinti %s0, %s1" : "=w"(t) : "w"(v)); int32_t r; asm("fcvtzs %w0, %s1" : "=r"(r) : "w"(t)); return int64_t(r); }',
 '#endif']
FCUSE = re.compile(r'\brex::ppc::(fctidz|fctiwz|fctid|fctiw)\((%s)\.f64\)' % FR)
@idea
def i1712_single_to_integer_directly(root):
    """A float-to-integer conversion of a register that holds a single's value (a single operation's result, a plain lfs, moves and choices of those: a forward analysis over the function) is made from
    the single: `fcvtzs x, s` instead of `fcvt d, s; fcvtzs x, d`. Every single is a double exactly, so the integer, the saturation and the NaN test are the same."""
    w = '#define REX_FCTIW_NAN_ int64_t(INT32_MIN)' if fctiw_nan_signed(root) else '#define REX_FCTIW_NAN_ int64_t(0x80000000U)'
    pch_add(root, 'idea 1712', [w if x == '@W' else x for x in FCTIS])
    def fn(L, a, b, nm, par):
        if not any('rex::ppc::fcti' in l for l in L[a:b]): return 0
        B, lab, ok = blocks(L, a, b, par)
        if not ok: return 0
        inn, step = singles(L, B); k = 0
        for x, y in enumerate(B):
            if inn[x] is None: continue
            st = inn[x]
            for i in range(y.a, y.b):
                old = L[i]; m = FCUSE.search(old)
                if m and m.group(2) in st: L[i] = old.replace(m.group(0), '%sS(%s.f64)' % (FCNAME[m.group(1)], m.group(2))); k += 1
                st = step(st, old)
        return k
    each(root, fn, 'i1712_single_to_integer_directly', 'rex::ppc::fcti')
FRA = r'(?:l_|ll_)?f\d+'
def backflow(L, a, b, transfer, exit_state=frozenset()):
    """backward may-analysis by lines: transfer(line index, state after) -> state before; states are frozensets, met by union. Returns the state after every line"""
    pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}
    succ = []; pred = [[] for _ in range(b - a + 1)]; more = brace_edges(L, a, b)
    for i in range(a, b):
        l = strip_cmt(L[i]); s = [pos[g] for g in GOTO.findall(l) if g in pos]; out = bool(re.search(r'\breturn;', l)) and not STOPL.match(L[i])
        if 'if (' in l or not re.match(r'^\t(?:goto \w+;|return;|\{.*\breturn; \})', l):
            if i + 1 < b: s.append(i + 1)
            else: out = True
        s += [j for j in more.get(i, []) if j < b]; out = out or any(j >= b for j in more.get(i, []))
        succ.append((s, out))
        for j in s: pred[j - a].append(i)
    before = [frozenset()] * (b - a); after = [frozenset()] * (b - a); work = list(range(a, b)); inq = set(work)
    while work:
        i = work.pop(); inq.discard(i); s, out = succ[i - a]
        n = exit_state if out else frozenset()
        for j in s: n = n | before[j - a]
        after[i - a] = n; q = transfer(i, n)
        if q != before[i - a]:
            before[i - a] = q
            for j in pred[i - a]:
                if j not in inq: inq.add(j); work.append(j)
    return after
_FX = r'-?(%s)\.f64' % FRA
INSENS = [re.compile(p) for p in (r'\bREX_F(?:ADDS|SUBS|MULS|DIVS)\(%s, %s\)' % (_FX, _FX), r'\bREX_FSQRTS\(%s\)' % _FX, r'\bREX_FMADDS_KNOWN\(%s, %s, %s\)' % (_FX, _FX, _FX), r'\bdouble\(float\(%s\)\)' % _FX, r'(?<=\btemp\.f32 = )float\(%s\)' % _FX,
  r'\brex::ppc::fcti[wd]z\(%s\)' % _FX, r'(?<=, )%s(?=\)+;)' % _FX)]
STF32 = re.compile(r'^\t(?:REX_\w+\()?BANJO_HOT_STORE_(?:D_)?F32(?:BE|ANY|X2BE)(?:_C)?\(')
FMOVE = re.compile(r'^\t(%s)\.f64 = -?(%s)\.f64;' % (FRA, FRA))
FSEL = re.compile(r'^\t(%s)\.f64 = rex::ppc::GeZeroAnyMode\((%s)\.f64\) \? (%s)\.f64 : (%s)\.f64;' % (FRA, FRA, FRA, FRA))
FKILL = re.compile(r'^\t(%s)\.(?:f64|u64|s64) = ' % FRA)
FNAME = re.compile(r'(?<![\w.])(%s)\b' % FRA)
_E = frozenset()
def unnamed(l, w, pat=FNAME):
    """the registers of the context's own (line_reader.own) that a line reads (w = 0) or may write (w = 2) without naming them: a call, a return, the context's field by its name"""
    return frozenset(x for x in with_own(l, _E, _E, _E)[w] if pat.fullmatch(x))
def own_floats(): return frozenset(x for x in own() if FNAME.fullmatch(x))
def float_live(L, a, b, par):
    """after every line: the float registers some later line reads"""
    def tr(i, st):
        l = strip_cmt(L[i]).rstrip('\r'); m = FKILL.match(l); t = l
        if re.match(r'^\tPPCRegister (?:l_|ll_)?f\d+(?:\{\}| = ctx\.f\d+);', l): return st - set(FNAME.findall(l))
        if m: st = st - {m.group(1)}; t = l[m.end():]
        return st | frozenset(FNAME.findall(t)) | unnamed(l, 0)
    return backflow(L, a, b, tr, frozenset(FNAME.findall(par)) | own_floats())
def sensitive(L, a, b, par, insens=INSENS):
    """after every line: the float registers of which some later reader can tell a denormal single, widened, from a zero"""
    out = frozenset(FNAME.findall(par)) | own_floats()
    def tr(i, st):
        l = strip_cmt(L[i]).rstrip('\r'); m = FMOVE.match(l)
        if m: d, s = m.groups(); return (st - {d}) | ({s} if d in st else frozenset())
        m = FSEL.match(l)
        if m: d, c, x, y = m.groups(); return (st - {d}) | {c} | ({x, y} if d in st else frozenset())
        m = FKILL.match(l); t = l
        if m: st = st - {m.group(1)}; t = l[m.end():]
        for k, p in enumerate(insens):
            if k == len(insens) - 1 and not STF32.match(l): continue
            t = p.sub('', t)
        if STF32.match(l) and 'X2BE' in l: t = re.sub(r', %s, %s\)' % (_FX, _FX), ')', strip_cmt(L[i]))
        if re.match(r'^\tPPCRegister (?:l_|ll_)?f\d+(?:\{\}| = ctx\.f\d+);', l): return st - set(FNAME.findall(l))
        return st | frozenset(FNAME.findall(t)) | unnamed(l, 0)
    return backflow(L, a, b, tr, out)
LFSP = re.compile(r'^(\t(%s)\.f64 = )(REX_STACK_LANE\(((?:l_|ll_|ctx\.)?v\d+), (\d), )?rex::ppc::SingleToDoublePure\((fb\d+|temp)\.u32\)\)?;' % FRA)
@idea
def i1713_lfs_read_by_singles_only(root, live=False, name='i1713_lfs_read_by_singles_only'):
    """An exact lfs keeps a denormal single (a test and a jump at each). Where every reader of the register rounds it to a single first (REX_FADDS / FSUBS / FMULS / FDIVS / FSQRTS / FMADDS_KNOWN, frsp, stfs,
    the truncating conversions to integer; through moves, sign changes and choices), nothing can tell: in the one flush mode `float()` of the widened denormal is the zero of its sign, and that is
    what the plain widening gives at once. A backward analysis over the whole function; registers that go to ctx, a call, a compare, a double operation or a 64-bit store keep the exact form."""
    def fn(L, a, b, nm, par):
        if not any(LFSP.match(l) for l in L[a:b]): return 0
        S = sensitive(L, a, b, par); k = 0; V = float_live(L, a, b, par) if live else None
        for i in range(a, b):
            m = LFSP.match(L[i])
            if not m or m.group(2) in S[i - a] or live and m.group(2) not in V[i - a]: continue
            v = 'double(std::bit_cast<float>(uint32_t(%s.u32)))' % m.group(6)
            L[i] = L[i].replace(m.group(0), '%s%s;' % (m.group(1), 'REX_STACK_LANE_PLAIN(%s, %s, %s)' % (m.group(4), m.group(5), v) if m.group(3) else v)); k += 1
        return k
    each(root, fn, name, 'SingleToDoublePure\\(')
@idea
def i1713b_lfs_read_by_singles_only(root):
    """1713 where the register is read at all afterwards (a dead conversion is dropped by the compiler anyway: 7,700 of 7,900 places)"""
    i1713_lfs_read_by_singles_only(root, True, 'i1713b_lfs_read_by_singles_only')
# ================================================================ ideas 1714 ..: floats, second part
NOTDEN = re.compile(r'(?:REX_F(?:ADDS|SUBS|MULS|DIVS|SQRTS|MADDS|MSUBS|NMADDS|NMSUBS|NEG_FUSED)\w*\(|double\(|std::fma\(|sqrt\(|rex::ppc::(?:SingleToDouble\w+|RoundToSingle\w*|\w+SingleKnown)\(|REX_LOAD_(?:D_)?F64ANY\(|REX_STACK_LANE(?:_PLAIN)?\()')
FBIN = re.compile(r'-?%s\.f64 [-+*/] -?%s\.f64$' % (FRA, FRA))
FCOPY = re.compile(r'^\tREX_LOOP_(?:IN\(%s, (%s)|LOCAL\(PPCRegister, (?:%s), (%s)|OUT\((%s), (?:%s))\);$|^\t(?:PPCRegister )?%s = (%s);$' % (FRA, FRA, FRA, FRA, FRA, FRA, FRA, FRA))
def not_denormal(L, a, b):
    """before every line: the float registers whose double is surely no denormal double (results of arithmetic under the one flush mode, widened singles, converted integers, moves of these)"""
    def tr(i, st):
        l = strip_cmt(L[i]).rstrip('\r')
        if _ANYCALL.search(l):
            w = set(FNAME.findall(l)) | unnamed(l, 2); return frozenset(x for x in st if x not in w)
        m = re.match(r'^\t(%s)\.f64 = (.*);$' % FRA, l); ok = False
        if m:
            e = m.group(2); q = re.fullmatch(r'-?(%s)\.f64' % FRA, e); c = FSEL.match(l)
            if c: ok = c.group(3) in st and c.group(4) in st
            elif q: ok = q.group(1) in st
            elif '?' not in e: ok = bool(NOTDEN.match(e) or FBIN.match(e))
        w = {x for x in re.findall(r'(?<![\w.])(%s)(?:\.\w+)? [-+|&^]?= ' % FRA, l)} | {x for x in handed(l)[0] if re.fullmatch(FRA, x)}
        c = None if m else FCOPY.match(l)   # (a whole register from another: as good as that one; two or three exact lfs are widened singles)
        if c and next(g for g in c.groups() if g) in st: return st | w
        if w: st = frozenset(x for x in st if x not in w)
        if 'REX_LFS_EXACT' in l and not re.search(r'\bif\b', l): st = st | {x for g in re.findall(r'\bREX_LFS_EXACT[23]\(([^()]*)\)', l) for x in re.findall(r'(%s)\.f64' % FRA, g)}
        return st | {m.group(1)} if ok else st
    return lineflow(L, a, b, tr)
@idea
def i1714_select_by_float_compare(root):
    """fsel: `GeZeroAnyMode(a) ? b : c` compares a's bits in the general registers (fmov, two compares, a select back through fmov or a jump) because a negative denormal must not count as zero. Where a
    is the result of arithmetic, a widened single or a converted integer it is no denormal double (the one flush mode), and `a >= 0.0` is the same truth: fcmp, fcsel. NaN: false in both."""
    pch_add(root, 'idea 1714', ['// batch 10, idea 1714', '#define REX_FSEL(a, b, c) (__builtin_isgreaterequal((a), 0.0) ? (b) : (c))'])
    def fn(L, a, b, nm, par):
        if not any(FSEL.match(l) for l in L[a:b]): return 0
        st = not_denormal(L, a, b); k = 0
        for i in range(a, b):
            m = FSEL.match(L[i])
            if m and st[i - a] is not None and m.group(2) in st[i - a]: L[i] = L[i].replace(m.group(0), '\t%s.f64 = REX_FSEL(%s.f64, %s.f64, %s.f64);' % m.groups()); k += 1
        return k
    each(root, fn, 'i1714_select_by_float_compare', 'GeZeroAnyMode\\(')
LOPS = re.compile(r'\bREX_F(ADDS|SUBS|MULS|DIVS)_L\((-?(%s)\.f64), (-?(%s)\.f64)\)' % (FRA, FRA))
@idea
def i1715_loose_singles_proved(root):
    """REX_FADDS_L and its kin (a single operation done in double and rounded, because the generator could not prove both operands singles) -> the single form where a whole-function forward analysis
    proves it: both hold a single's value that is no denormal, or a constant. The rounded double result of two singles' sum, product or quotient is the single operation's result (double has more
    than 2 * 24 + 2 bits), and a tiny result flushes to the same zero either way: FZ looks before rounding on both paths."""
    def fn(L, a, b, nm, par):
        if not any('S_L(' in l for l in L[a:b]): return 0
        B, lab, ok = blocks(L, a, b, par)
        if not ok: return 0
        inn, step = singles(L, B); cst, cstep = fconstants(L, B); k = 0
        good = lambda r, st, c: r in st or r in c and ((c[r] & 0x7FFFFFFF) == 0 or 0x00800000 <= (c[r] & 0x7FFFFFFF) <= 0x7F800000)
        for x, y in enumerate(B):
            if inn[x] is None: continue
            st = inn[x]; c = dict(cst[x] or {})
            for i in range(y.a, y.b):
                old = L[i]; m = LOPS.search(old)
                if m and good(m.group(3), st, c) and good(m.group(5), st, c): L[i] = old.replace(m.group(0), 'REX_F%s(%s, %s)' % (m.group(1), m.group(2), m.group(4))); k += 1
                st = step(st, old); cstep(c, old)
        return k
    each(root, fn, 'i1715_loose_singles_proved', 'S_L\\(')
LFS1 = re.compile(r'^\t(%s)\.f64 = rex::ppc::SingleToDoublePure\((fb\d+)\.u32\);(\r?)$' % FRA)
LFS2 = ['// batch 10, idea 1716: two or three exact lfs, one test for a zero (or a denormal, which reads as one) among them',
 '#define REX_LFS_EXACT2(x, a, y, b) do { const float rex_a_ = std::bit_cast<float>(uint32_t(a)), rex_b_ = std::bit_cast<float>(uint32_t(b)); (x) = double(rex_a_); (y) = double(rex_b_); \\',
 '  if (__builtin_expect_with_probability(!(__builtin_fabsf(rex_a_ * rex_b_) > 0.0f), 0, 1.0)) { (x) = rex::ppc::SingleToDoublePure(a); (y) = rex::ppc::SingleToDoublePure(b); } } while (0)',
 '#define REX_LFS_EXACT3(x, a, y, b, z, c) do { const float rex_a_ = std::bit_cast<float>(uint32_t(a)), rex_b_ = std::bit_cast<float>(uint32_t(b)), rex_c_ = std::bit_cast<float>(uint32_t(c)); (x) = double(rex_a_); (y) = double(rex_b_); (z) = double(rex_c_); \\',
 '  if (__builtin_expect_with_probability(!(__builtin_fabsf(rex_a_ * rex_b_ * rex_c_) > 0.0f), 0, 1.0)) { (x) = rex::ppc::SingleToDoublePure(a); (y) = rex::ppc::SingleToDoublePure(b); (z) = rex::ppc::SingleToDoublePure(c); } } while (0)']
@idea
def i1716_neighbour_lfs_one_test(root):
    """Exact lfs near each other (a vector's x, y, z) whose values are read later: the conversions wait for the last of the row and share one test: is the product's size above zero (one
    jump; no for a zero, a denormal, a NaN, an underflow: these go to the exact side) instead of a test and a jump each. The conversion is a pure function of the bits, the register is not read or written in between; the cold side makes each exact form as before."""
    pch_add(root, 'idea 1716', LFS2)
    def fn(L, a, b, nm, par):
        if sum(1 for l in L[a:b] if LFS1.match(l)) < 2: return 0
        S = sensitive(L, a, b, par); k = 0; row = []
        def flush():
            nonlocal row, k
            if len(row) >= 2:
                e = row[-1][3]; args = ', '.join('%s.f64, %s' % (r[1], r[4]) for r in row)
                for r in row[:-1]: L[r[0]] = '\tconst uint32_t %s = %s.u32;' % (r[4], r[2]) + r[3] if False else '\t%s = %s.u32;' % (r[4], r[2]) + r[3]
                L[row[-1][0]] = '\t%s = %s.u32; REX_LFS_EXACT%d(%s);' % (row[-1][4], row[-1][2], len(row), args) + e; k += len(row) - 1
            row = []
        n = 0; names = []
        for i in range(a, b):
            l = L[i]; t = strip_cmt(l)
            if LABEL.match(l) or GOTO.search(t) or _ANYCALL.search(t) or re.search(r'\breturn;', t) and not STOPL.match(l) or re.match(r'^(?:\t(?:if|for|while|do|\{|\}|switch)|#|\})', l) and not STOPL.match(l) and not l.startswith('\tif (s.Note'): flush(); continue
            u = set(FNAME.findall(t)); m = LFS1.match(l)
            if u & {r[1] for r in row} or row and i - row[-1][0] > 12: flush()
            if m and m.group(1) in S[i - a]:
                nn = 'lfsw_%d' % n; n += 1; names.append(nn); row.append((i, m.group(1), m.group(2), m.group(3), nn))
                if len(row) == 3: flush()
        flush()
        if k: L[a] = '\tuint32_t ' + ', '.join('%s{}' % x for x in names) + ';  // 1716\n' + L[a]
        return k
    each(root, fn, 'i1716_neighbour_lfs_one_test', 'SingleToDoublePure\\(')
# ================================================================ ideas 1720 ..: vectors
def tool(name):
    sys.dont_write_bytecode = True; sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    try: return __import__(name)
    finally: sys.path.pop(0)
@idea
def i1720_dot_merge_reaches_roots(root):
    """tools/dot_merge.py (game-code ideas 146 and 149: dot products merged as one pairwise-add tree, matrix products without the transposition) never saw a copy's own root function: its FUNC pattern does not
    know `BANJO_HOT_ROOT_SPEC static void f_sub_...` (localize_native.py's idea 20 writes that head since 2026-12-09). The same rewrite with the head known, on those bodies only."""
    d = tool('dot_merge'); st = {'dots': 0, 'pairs': 0, 'quads': 0, 'rows': 0, 'functions': 0}; f = 0
    for p in HOT(root):
        s = rd(p)
        if 'simde_mm_dp_ps(' not in s: continue
        L = s.split('\n'); out = []; i = 0; hit = 0
        while i < len(L):
            if not re.match(r'^BANJO_HOT_ROOT_SPEC static (?:inline )?void f_sub_[0-9A-F]+\(.*\{\s*$', L[i]): out.append(L[i]); i += 1; continue
            j = i + 1
            while j < len(L) and not L[j].startswith('}'): j += 1
            if any('simde_mm_dp_ps(' in x for x in L[i:j]) and not any('rex_dp0' in x or 'rex_mv0' in x for x in L[i:j]):
                new, h = d.rewrite(L, i, j, st); out += new; hit += h
            else: out += L[i:j]
            i = j
        if hit: wr(p, '\n'.join(out)); f += 1
    print('i1720_dot_merge_reaches_roots: %d places in %d files (%s)' % (st['quads'] + st['rows'] + st['pairs'], f, ', '.join('%d %s' % (v, k) for k, v in st.items())))
@idea
def i1720b_dot_merge_roots_adds_only(root):
    """1720 without the matrix rows (pairs and quads only)"""
    d = tool('dot_merge'); old = d.ROWS; d.ROWS = False
    try: i1720_dot_merge_reaches_roots(root)
    finally: d.ROWS = old
VRG = r'(?:l_|ll_|ctx\.)?v\d+'
VRD = r'simde_mm_load_(?:si128|ps)\((?:\(simde__m128i\*\))?(%s)\.\w+\)' % VRG
VLOADE = re.compile(r'REX_BSWAP128(?:_TWO)?\((simde_mm_load_si128\(\(simde__m128i\*\)(?:REX_RAW_ADDR|REX_STACK_VEC)\(.*\)\)|rraw_\w+)\)$')
VSTORE = re.compile(r'^\t(?:if \(s\.Note\(\(u32\)\(ea\), 16\)\) )?(?:REX_(?:STACK_VEC_)?CARD\(\w+\)[,;] )?simde_mm_store_si128\(\(simde__m128i\*\)(?:REX_RAW_ADDR|REX_STACK_VEC)\([^;]*\), REX_BSWAP128\(%s\)\);(?:  //.*)?\r?$' % VRD)
VRAWST = re.compile(r'^\t(?:if \(s\.Note\(\(u32\)\(ea\), 16\)\) )?(?:REX_(?:STACK_VEC_)?CARD\(\w+\)[,;] )?simde_mm_store_si128\(\(simde__m128i\*\)(?:REX_RAW_ADDR|REX_STACK_VEC)\([^;]*\), rraw_\w+\);')
VLANE = re.compile(r'\bREX_STACK_(?:LANE|LANE_PLAIN|WORD)\((%s), (\d), ' % VRG)
VMASKT = re.compile(r'^\t(?:cr\d|l_cr\d)\.setFromMask\(%s, 0xF\);' % VRD)
LANEW = {'simde_mm_add_ps': 2, 'simde_mm_sub_ps': 2, 'simde_mm_mul_ps': 2, 'REX_VMADDFP': 3, 'REX_VNMSUBFP': 3, 'REX_VRSQRTEFP': 1, 'REX_VREFP': 1, 'simde_mm_and_si128': 2, 'simde_mm_or_si128': 2, 'simde_mm_xor_si128': 2,
  'simde_mm_andnot_si128': 2, 'simde_mm_cmpeq_ps': 2, 'simde_mm_cmpgt_ps': 2, 'simde_mm_cmpge_ps': 2, 'simde_mm_cmpeq_epi32': 2, 'simde_mm_cmpgt_epi32': 2, 'simde_mm_add_epi32': 2, 'simde_mm_sub_epi32': 2, 'rex::ppc::VMaxFp': 2,
  'rex::ppc::VMinFp': 2, 'simde_mm_and_ps': 2, 'simde_mm_or_ps': 2, 'simde_mm_xor_ps': 2, 'simde_mm_andnot_ps': 2, 'simde_mm_cvtepi32_ps': 1, 'simde_mm_castps_si128': 1, 'simde_mm_castsi128_ps': 1}
RIMM = lambda m: sum((3 - (m >> 2 * (3 - i) & 3)) << 2 * i for i in range(4))
WANY = re.compile(r'(?<![\w.])((?:l_|ll_|ctx\.)?v\d+|rex_(?:mv|uv|uw)\d+)\b')
WLEAF = {'REX_RO_V128': 'REX_RO_V128W', 'REX_LOAD_UNALIGNED': 'REX_LOAD_UNALIGNEDW', 'REX_LOAD_SPLAT': 'REX_LOAD_SPLAT'}
def vtree(e, regs):
    """the expression with its lanes in the opposite order, or None; regs: the registers it reads. 'load' leaves are turned into word reversals"""
    e = e.strip(); m = re.fullmatch(VRD, e)
    if m: regs.append(m.group(1)); return e
    m = VLOADE.match(e)
    if m: return 'REX_BSWAP32X4(%s)' % m.group(1)
    if re.fullmatch(r'rex_(?:mv|uv|uw)\d+', e): regs.append(e); return e
    m = re.match(r'(REX_RO_V128|REX_LOAD_UNALIGNED|REX_LOAD_SPLAT)(\(.*\))$', e)
    if m and top_args(e): return WLEAF[m.group(1)] + m.group(2)
    if e.startswith('REX_VEC3_LOAD_ANY(') and e.endswith(')'): return 'REX_VEC3_LOAD_ANYW(' + e[18:]
    q = top_args(e)
    if not q: return None
    f, a = q
    if f in LANEW and len(a) == LANEW[f]:
        t = [vtree(x, regs) for x in a]; return None if None in t else '%s(%s)' % (f, ', '.join(t))
    if f in ('simde_mm_set1_epi32', 'simde_mm_set1_ps', 'simde_mm_setzero_si128', 'simde_mm_setzero_ps'): return e
    if f in ('REX_MAT_ROW1', 'REX_MAT_ROW2') and len(a) == 5:
        t = [vtree(x, regs) for x in a]; return None if None in t else '%sW(%s)' % (f, ', '.join(t))
    if f == 'simde_mm_alignr_epi8' and re.fullmatch(r'4|8|12', a[2].strip()):
        t = [vtree(x, regs) for x in a[:2]]; return None if None in t else 'simde_mm_alignr_epi8(%s, %s, %d)' % (t[1], t[0], 16 - int(a[2]))
    if f in ('simde_mm_shuffle_epi32', 'simde_mm_permute_ps'):
        t = vtree(a[0], regs); return None if t is None else '%s(%s, 0x%02X)' % (f, t, RIMM(int(a[1], 0)))
    if f in ('simde_mm_unpackhi_epi32', 'simde_mm_unpacklo_epi32'):
        t = [vtree(x, regs) for x in a]; return None if None in t else 'simde_mm_unpack%s_epi32(%s, %s)' % ('lo' if 'hi' in f else 'hi', t[1], t[0])
    if f == 'simde_mm_blend_ps':
        t = [vtree(x, regs) for x in a[:2]]; k = int(a[2], 0); return None if None in t else '%s(%s, %s, 0x%X)' % (f, t[0], t[1], sum((k >> i & 1) << 3 - i for i in range(4)))
    return None
VCOPY = re.compile(r'(?<![\w.])((?:l_|ll_|ctx\.)?v\d+) = ((?:l_|ll_|ctx\.)?v\d+);')
def vset_parts(l):
    """(text before the value, register, value, text after) of a line that stores a whole vector register"""
    m = re.match(r'^(\t(?:/\*raw\*/ rraw_\w+ = [^;]*; )?simde_mm_store_(?:si128|ps)\(\s*(?:\(simde__m128i\*\))?(%s)\.\w+, )(.*)(\);(?:  //.*)?\r?)$' % VRG, l)
    if not m: m = re.match(r'^(\t(rex_(?:mv|uv|uw)\d+) = )([^;]*)(;(?:  //.*)?\r?)$', l)
    return (m.group(1), m.group(2), m.group(3), m.group(4)) if m else None
WFWD = re.compile(r'^\tREX_STACK_FWD4\((%s), ea, .*\);(?:  //.*)?\r?$' % VRG)
PARN = re.compile(r'&\s*((?:l_|ll_)?\w+)\s*$')
def vec_exit_live(L):
    """for every body of a file: the vector registers of its parameter list that some caller may read after the call (all of them, if a call site is not understood). A fixpoint over the file's own calls: what is
    read behind a call site, what the callee reads before it writes, and what the caller itself hands back"""
    F = {}; order = []; Y = bodies(L)
    for a, b, nm, par in Y:
        ps = [PARN.search(x) for x in par.split(',')]; ps = [m.group(1) if m else None for m in ps]
        F.setdefault(nm, []).append((a, b, par, ps)); order.append(nm)
    CALLF = re.compile(r'\b(f_sub_[0-9A-F]{8}\w*)\(ctx, base, s([^;]*?)\);')
    # calls of each body
    body = []; odd = set(); kept = set()   # kept: handed in through a temporary (`t_v126 = ctx.v126; f_sub_X(.., t_v126, ..); ctx.v126 = t_v126;`)
    for nm, X in F.items():
        for a, b, par, ps in Y.hold(X):
            B, lab, ok = blocks(L, a, b, par); use = {}
            for y in B:
                for i in range(y.a, y.b):
                    t = strip_cmt(L[i])
                    if not VANY.search(t) and 'f_sub_' not in t and not unnamed(t, 0, VANY): continue
                    c = CALLF.search(t)
                    if c:
                        g = c.group(1); ar = [x.strip() for x in c.group(2).split(',')][1:]
                        if g in F and len(F[g]) == 1 and t.count('f_sub_') == 1 and len(ar) == len([p for p in F[g][0][3]][3:]):
                            use[i] = ('call', g, ar); kept |= {(g, p) for p, x in zip(F[g][0][3][3:], ar) if p and VANY.fullmatch(p) and (not VANY.fullmatch(x) or t.count(x) > 1)}; continue
                        for q in re.findall(r'\bf_sub_[0-9A-F]{8}\w*', t): odd.add(q)
                    elif 'f_sub_' in t:
                        for q in re.findall(r'\bf_sub_[0-9A-F]{8}\w*', t): odd.add(q)
                    r, f, w = rw(ln(L, i, y)); V = lambda z: {x for x in z if VANY.fullmatch(x)}
                    use[i] = ('st', V(r) | (V(w) - V(f)), V(f))
            body.append((nm, a, b, par, ps, B, ok, use))
    entry = {nm: set() for nm in F}; ext = {nm: set() for nm in F}
    allv = {nm: {p for a, b, par, ps in X for p in ps if p and VANY.fullmatch(p)} for nm, X in F.items()}
    for nm in F:
        if nm in odd or len(F[nm]) > 1: ext[nm] = set(allv[nm]); entry[nm] = set(allv[nm])
    for g, p in kept: ext[g].add(p)
    for nm, a, b, par, ps, B, ok, use in body:
        if not ok: 
            entry[nm] = set(allv[nm])
            for k, u in use.items():
                if u[0] == 'call': ext[u[1]] = set(allv[u[1]]); 
    ch = True
    while ch:
        ch = False
        for nm, a, b, par, ps, B, ok, use in body:
            if not ok: continue
            def back(y, live, rec):
                for i in range(y.b - 1, y.a - 1, -1):
                    if re.search(r'\breturn;', L[i]) and not STOPL.match(L[i]) : live = live | ext[nm]
                    u = use.get(i)
                    if not u: continue
                    if u[0] == 'call':
                        g = u[1]; ps2 = F[g][0][3][3:]
                        if rec:
                            for p, x in zip(ps2, u[2]):
                                if p and VANY.fullmatch(p) and x in live and p not in ext[g]: ext[g].add(p); rec[0] = True
                        live = live | {x for p, x in zip(ps2, u[2]) if p in entry[g]}
                    else: live = (live - u[2]) | u[1]
                return live
            LI = {id(y): set() for y in B}; c2 = True
            while c2:
                c2 = False
                for y in reversed(B):
                    o = set()
                    for q in y.succ: o |= LI[id(B[q])]
                    if y.term == 'ret' or not y.succ: o |= ext[nm]
                    n = back(y, o, None)
                    if n != LI[id(y)]: LI[id(y)] = n; c2 = True
            rec = [False]
            for y in B:
                o = set()
                for q in y.succ: o |= LI[id(B[q])]
                if y.term == 'ret' or not y.succ: o |= ext[nm]
                back(y, o, rec)
            n = LI[id(B[0])] & allv[nm] if B else set()
            if not n <= entry[nm]: entry[nm] |= n; ch = True
            if rec[0]: ch = True
    return ext
def vector_webs(L, a, b, par, turn=None, out=None):
    """groups of vector definitions that must change their lane order together: for every line its new text, and per group what blocks it. Returns (line -> group, group -> ok, new texts, group -> lines)"""
    D = {}; new = {}; up = {}
    def find(x):
        while up[x] != x: up[x] = up[up[x]]; x = up[x]
        return x
    def join(x, y): up[find(x)] = find(y)
    ev = {}   # line: ([(reg, 'ok'/'bad')], def reg, ok)
    for i in range(a, b):
        l = L[i]; t = strip_cmt(l)
        if not WANY.search(t): continue
        if 'raw decl' in l or re.match(r'^\tsimde__m128i? rex_', l): continue
        m = re.match(r'^\tPPCVRegister (%s)(\{\})?(?: = (ctx\.v\d+))?;' % VRG, t)
        if m: ev[i] = ([], [m.group(1)], bool(m.group(2)), None); continue
        if VRAWST.match(l) : continue
        v = vset_parts(l)
        if v:
            regs = []; n = vtree(v[2], regs)
            if n is None or v[1].startswith('ctx.') or any(r.startswith('ctx.') for r in regs): ev[i] = (WANY.findall(v[2]), [v[1]], False, None)
            else: ev[i] = (regs, [v[1]], True, v[0] + n + v[3])
            continue
        m = WFWD.match(l) if turn is None else None
        if m and not m.group(1).startswith('ctx.'): ev[i] = ([], [m.group(1)], True, l.replace('REX_STACK_FWD4(', 'REX_STACK_FWD4W(')); continue
        m = VSTORE.match(l)
        if m: ev[i] = ([m.group(1)], [], True, l.replace('REX_BSWAP128(simde_mm_load_si128((simde__m128i*)%s.' % m.group(1), 'REX_BSWAP32X4(simde_mm_load_si128((simde__m128i*)%s.' % m.group(1))); continue
        m = VLANE.search(l)
        if m and len(WANY.findall(t)) == 1: ev[i] = ([m.group(1)], [], True, l.replace(m.group(0), m.group(0).replace(', %s, ' % m.group(2), ', %d, ' % (3 - int(m.group(2)))))); continue
        if VMASKT.match(l): ev[i] = ([VMASKT.match(l).group(1)], [], True, l); continue
        if turn is not None:
            c = VCOPY.findall(t)
            if c and not WANY.search(VCOPY.sub('', t)):
                o = [y for x, y in c if x.startswith('ctx.') and not y.startswith('ctx.')]; n = [x for x, y in c if y.startswith('ctx.') and not x.startswith('ctx.')]
                if len(o) + len(n) == len(c): ev[i] = (o, n, 'copy', None); continue
        r = list(dict.fromkeys(WANY.findall(t))); ev[i] = (r, r, False, None)
    if not ev: return None
    # a register that is the context's own (`PPCVRegister& l_v127 = ctx.v127;`): every call reads and writes it and every return hands it back, in the old order, without a word in the text
    mine = {r for r in own() if WANY.fullmatch(r)}
    for i in range(a, b) if mine else ():
        t = strip_cmt(L[i])
        if CALLS.search(t) or re.search(r'\breturn;', t) and not STOPL.match(L[i]):
            e = ev.get(i, ((), (), False, None)); ev[i] = (list(dict.fromkeys([*e[0], *mine])), list(dict.fromkeys([*e[1], *mine])), False, None)
    if out is not None: out = set(out) | mine
    pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}
    more = brace_edges(L, a, b)
    stin = [None] * (b - a + 1); ent = {}; stin[0] = {r: frozenset([('in', r)]) for r in WANY.findall(par)}; work = [a]
    while work:
        i = work.pop()
        if i >= b: continue
        s = stin[i - a]; e = ev.get(i); l = strip_cmt(L[i])
        if e and e[1]:
            s = dict(s)
            for r in e[1]: s[r] = frozenset([(i, r)]) | (s.get(r, frozenset()) if e[2] == 'copy' and l.lstrip().startswith('if') else frozenset())
        nx = [pos[g] for g in GOTO.findall(l) if g in pos]
        if 'if (' in l or not re.match(r'^\t(?:goto \w+;|return;|\{.*\breturn; \})', l): nx.append(i + 1)
        for j in nx + more.get(i, []):
            o = stin[j - a]
            if o is None: stin[j - a] = dict(s); work.append(j)
            else:
                ch = False
                for r, x in s.items():
                    y = o.get(r)
                    if y is None or not x <= y: o[r] = x if y is None else x | y; ch = True
                if ch: work.append(j)
    def node(x):
        if x not in up: up[x] = x
        return x
    if turn is None:
        bad = set()
        for i, (us, ds, ok, txt) in ev.items():
            s = stin[i - a]
            if s is None: continue
            g = node((i, ds[0] if ds else ''))
            for r in ds: join(node((i, r)), g)
            for r in us:
                for d in s.get(r, ()):
                    join(node(d), g)
                    if d[0] == 'in': bad.add(d)
            if not ok: bad.add(g)
        # what a member hands back to its caller (registers of its parameter list) is read there in the old order
        if out is not None:
            for i in range(a, b + 1):
                s = stin[i - a] if i - a < len(stin) else None
                if s is None or i < b and (not re.search(r'\breturn;', L[i]) or STOPL.match(L[i])): continue
                for r in out:
                    for d in s.get(r, ()): bad.add(node(d))
        badg = {find(x) for x in bad}; G = {}
        for i, (us, ds, ok, txt) in ev.items():
            if stin[i - a] is None: continue
            g = find((i, ds[0] if ds else ''))
            if g not in badg and txt is not None: G.setdefault(g, []).append((i, txt))
        return G
    # with turns: a statement that cannot change its lane order gets the lanes turned before and after it; a group pays when the reversals it saves outweigh them (8 to a loop level)
    dep = [0] * (b - a)
    for i in range(a, b):
        for g in GOTO.findall(strip_cmt(L[i])):
            if g in pos and pos[g] <= i:
                for j in range(pos[g], i + 1): dep[j - a] += 1
    w = lambda i: 0.5 if 'return;' in L[i] and not STOPL.match(L[i]) and 'f_sub_' not in L[i] else 8 ** min(dep[i - a], 3)
    gain = {}; block = set(); pend = []; heads = {}
    def add(x, v): gain[x] = gain.get(x, 0) + v
    for i, (us, ds, ok, txt) in ev.items():
        s = stin[i - a]
        if s is None: continue
        if ok is True:
            g = node((i, ds[0] if ds else ''))
            for r in ds: join(node((i, r)), g)
            for r in us:
                for d in s.get(r, ()): join(node(d), g)
            if txt is not None:
                v = 1.0 * (L[i].count('REX_BSWAP128_TWO(') - 0) + 0.4 * L[i].count('REX_BSWAP128(')
                m = VLANE.search(L[i])
                if m and 'WORD' not in m.group(0): v += {'3': 1, '0': -1}.get(m.group(2), 0)
                pend.append((g, v * w(i)))
        else:
            jump = bool(GOTO.search(strip_cmt(L[i]))) and ok != 'copy'
            for r in us:
                n = None
                for d in s.get(r, ()):
                    x = node(d)
                    if n is None: n = x
                    join(x, n)
                if n: pend.append((n, -2.0 * w(i))); (block.add(n) if jump else None)
            for r in ds: pend.append((node((i, r)), -2.0 * w(i))); (block.add((i, r)) if jump else None)
    for x in list(up):
        if x[0] == 'in': pend.append((x, -2.0))
    for g, v in pend: add(find(g), v)
    blk = {find(x) for x in block}
    if 'DBG' in globals():
        M = {}
        for g, v in pend:
            if v < 0: M.setdefault(find(g), []).append((g[0] if g[0] == 'in' else g[0] + 1, v))
        vector_webs.G = (gain, blk, M)
    good = {g for g, v in gain.items() if v > 0 and g not in blk}; pre = {}; post = {}; G = {}
    for i, (us, ds, ok, txt) in ev.items():
        s = stin[i - a]
        if s is None: continue
        if ok is True:
            if txt is not None and find((i, ds[0] if ds else '')) in good: G.setdefault(1, []).append((i, txt))
        elif ok == 'copy':
            t = L[i]
            for r in us:
                D0 = s.get(r, ())
                if D0 and find(next(iter(D0))) in good: t = re.sub(r'(?<![\w.])(ctx\.v\d+) = %s;' % re.escape(r), lambda m: m.group(0) + ' REX_LANES_TURN(%s);' % m.group(1), t)
            for r in ds:
                if (i, r) in up and find((i, r)) in good: t = re.sub(r'(?<![\w.])%s = ctx\.v\d+;' % re.escape(r), lambda m: m.group(0) + ' REX_LANES_TURN(%s);' % r, t)
            if t != L[i]: G.setdefault(1, []).append((i, t))
        else:
            for r in us:
                D0 = s.get(r, ())
                if D0 and find(next(iter(D0))) in good: pre.setdefault(i, []).append(r)
            for r in ds:
                if (i, r) in up and find((i, r)) in good: post.setdefault(i, []).append(r)
            # a register only read there goes on in its old order afterwards
            for r in us:
                if r not in ds and r in pre.get(i, ()): post.setdefault(i, []).append(r)
    for x in up:
        if x[0] == 'in' and find(x) in good: heads.setdefault(a, []).append(x[1])
    return G.get(1, []), pre, post, heads
W32 = ['// batch 10, idea 1730: the bytes of each word reversed, the words left where they are', '#define REX_BSWAP32X4(v) simde__m128i_from_neon_u8(vrev32q_u8(simde__m128i_to_neon_u8(v)))']
def flat_vec3(L):
    """a copy of the lines for the analyses: the braces round a one-statement three-float load (idea 1804's form) taken away"""
    A = list(L)
    for i, l in enumerate(L):
        m = re.match(r'^\{ const u32 (rex_a\d+_) = ', l)
        if not m: continue
        for j in range(i + 1, min(len(L), i + 200)):
            if m.group(1) + ')); }' in L[j] and 'REX_VEC3_LOAD_ANY(' in L[j]:
                A[i] = '\t' + l[2:]; A[j] = L[j][:L[j].index('); }') + 2]; break
            if LABEL.match(L[j]) or GOTO.search(L[j]) or 'REX_VEC3' in L[j]: break
    return A
WWIDE = ['// batch 10, idea 1730: the other sources of vectors, and the matrix rows, in the memory\'s word order',
 '#define REX_LOAD_UNALIGNEDW(ea) REX_BSWAP32X4(rex::ppc::LoadBlockUnaligned(base, (u32)(ea)))',
 '#if defined(__SWITCH__) && !defined(REX_RO_CONSTANTS_OFF)',
 '#define REX_RO_V128W(a, hi, lo) simde_mm_set_epi64x((int64_t)(((uint64_t)(lo) << 32) | ((uint64_t)(lo) >> 32)), (int64_t)(((uint64_t)(hi) << 32) | ((uint64_t)(hi) >> 32)))',
 '#else', '#define REX_RO_V128W(a, hi, lo) simde_mm_shuffle_epi32(REX_RO_V128(a, hi, lo), 0x1B)', '#endif',
 '#define REX_STACK_FWD4W(vd, ea, at, w0, w1, w2, w3) \\',
 '  ((ea) == (u32)(at) ? simde_mm_store_si128((simde__m128i*)(vd).u8, simde_mm_set_epi32((int)(u32)(w3), (int)(u32)(w2), (int)(u32)(w1), (int)(u32)(w0))) \\',
 '                     : simde_mm_store_si128((simde__m128i*)(vd).u8, REX_BSWAP32X4(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(ea)))))',
 '[[gnu::always_inline]] static inline simde__m128 RexMatRowW(simde__m128 b, simde__m128 r0, simde__m128 r1, simde__m128 r2, simde__m128 r3) {',
 '  const simde__m128 t0 = simde_mm_add_ps(simde_mm_mul_ps(rex::ppc::VecSplatLane<3>(b), r0), simde_mm_mul_ps(rex::ppc::VecSplatLane<2>(b), r1));',
 '  const simde__m128 t1 = simde_mm_add_ps(simde_mm_mul_ps(rex::ppc::VecSplatLane<1>(b), r2), simde_mm_mul_ps(rex::ppc::VecSplatLane<0>(b), r3)); return simde_mm_add_ps(t0, t1); }',
 '[[gnu::always_inline]] static inline simde__m128 RexMatRowSwappedW(simde__m128 b, simde__m128 r0, simde__m128 r1, simde__m128 r2, simde__m128 r3) {',
 '  const simde__m128 t0 = simde_mm_add_ps(simde_mm_mul_ps(r0, rex::ppc::VecSplatLane<3>(b)), simde_mm_mul_ps(r1, rex::ppc::VecSplatLane<2>(b)));',
 '  const simde__m128 t1 = simde_mm_add_ps(simde_mm_mul_ps(r2, rex::ppc::VecSplatLane<1>(b)), simde_mm_mul_ps(r3, rex::ppc::VecSplatLane<0>(b))); return simde_mm_add_ps(t0, t1); }',
 '#define REX_MAT_ROW1W(b, r0, r1, r2, r3) RexMatRowW((b), (r0), (r1), (r2), (r3))', '#define REX_MAT_ROW2W(b, r0, r1, r2, r3) RexMatRowSwappedW((b), (r0), (r1), (r2), (r3))']
W3W = ['// batch 10, idea 1730: the three-float load of idea 1804 in the memory\'s word order', '#ifndef REX_V3_WORD_', '#if defined(__aarch64__)', '#define REX_V3_WORD_(v, w, k) simde__m128i_from_neon_u32(vsetq_lane_u32((w), simde__m128i_to_neon_u32(v), k))', '#else', '#define REX_V3_WORD_(v, w, k) simde_mm_insert_epi32((v), (int)(w), k)', '#endif', '#endif', '#define REX_VEC3_LOAD_ANYW(a) ({ const u32 rex_v3a_ = (a); simde__m128i rex_v3_ = REX_BSWAP32X4(rex::ppc::LoadBlockUnaligned(base, rex_v3a_)); \\',
 '  if (rex_v3a_ & 0xFu) { u32 rex_v3w_ = 0; if (__builtin_expect((rex_v3a_ & 0xCu) == 0, 0)) \\',
 '      rex_v3w_ = u32(((u64(REX_LOAD_U32((rex_v3a_ & ~0xFu) + 12u)) << 32) | REX_LOAD_U32(rex_v3a_ & ~0xFu)) >> (32u - 8u * (rex_v3a_ & 3u))); \\',
 '    rex_v3_ = REX_V3_WORD_(rex_v3_, rex_v3w_, 3); } rex_v3_; })']
@idea
def i1730c_vectors_in_word_order(root):
    """A guest vector is kept byte-reversed as a whole (rev64 + ext at a load, a table lookup with a mask from memory at a store). Where everything a value goes through, from the loads to the stores, works lane by
    lane (float and integer arithmetic, compares, bit operations, choices, splats, merges, single lanes read), the order of the lanes does not matter: such groups of definitions and uses (closed over the whole
    function) keep the memory's word order, one rev32 at each load and store and no mask; lane numbers, shuffle constants and merges are turned round. No dot products (their sums' order picks a NaN).
    A value that a member may hand back to a caller that reads it (vec_exit_live: a fixpoint over the file's calls) keeps the old order: the first form, i1730, forgot that and was INEXACT (found by difftest.py)."""
    pch_add(root, 'idea 1730', W32); pch_add(root, 'the other sources of vectors', WWIDE); C = {}; three = [0]
    def start(L):
        if C.get('L') is not L: C['L'] = L; C['A'] = flat_vec3(L); C['x'] = vec_exit_live(C['A'])
    def fn(L, a, b, nm, par):
        if not any('REX_BSWAP128' in l for l in L[a:b]): return 0
        start(L); A = C['A']; G = vector_webs(A, a, b, par, None, C['x'].get(nm, set(VANY.findall(par)))); k = 0
        for g, x in (G or {}).items():
            if not any('REX_BSWAP32X4' in t or 'LOAD_ANYW' in t or 'UNALIGNEDW' in t for i, t in x): continue
            for i, t in x:
                if 'REX_VEC3_LOAD_ANYW(' in t: L[i] = L[i].replace('REX_VEC3_LOAD_ANY(', 'REX_VEC3_LOAD_ANYW('); three[0] += 1
                else: L[i] = t
            k += sum(t.count('REX_BSWAP32X4') + t.count('LOAD_ANYW') + t.count('UNALIGNEDW') for i, t in x)
        return k
    each(root, fn, 'i1730c_vectors_in_word_order', 'REX_BSWAP128')
    pch_add(root, 'idea 1730: the three-float load', [W3W[0].replace('idea 1730:', 'idea 1730: the three-float load,')] + W3W[1:])
# ================================================================ ideas 1743 ..
LFSP4 = re.compile(r'^\t(%s)\.f64 = double\(REX_LOAD_D_F32\((REX_R1\()?(%s|ctx\.r\d+)\.u32\)?, (-?\d+)\)\);(?:  //.*)?\r?$' % (FR, r'(?:l_|ll_|t_)?r\d+'))
LFSX4 = re.compile(r'^\t(fb\d+)\.u32 = REX_LOAD_D_U32\((REX_R1\()?(%s|ctx\.r\d+)\.u32\)?, (-?\d+)\);(?:  //.*)?\r?$' % r'(?:l_|ll_|t_)?r\d+')
LFSC4 = re.compile(r'^(\t%s\.f64 = )rex::ppc::SingleToDoublePure\((fb\d+)\.u32\);' % FR)
STOPX = re.compile(r'STORE|CALL|BARRIER|f_sub_|o_sub_|\bs\.Note|\breturn\b|\bgoto\b|\bif \(|simde_mm_store|REX_ST|REX_CARD|DCBZ|INTERLOCK|\bfor \(|\bwhile|switch|\{|\}|asm|Native|SFWD|memcpy|DEAD_SAVE|REX_SD')
def row_groups(L, a, b, width=4):
    """rows of `width` neighbouring lfs (plain, or the exact form's word) off one register, with only register work and other loads between: lists of (line, match, kind) by address"""
    out = []; used = set(); i = a
    while i < b:
        if i in used: i += 1; continue
        m = LFSP4.match(L[i]) or LFSX4.match(L[i])
        if not m: i += 1; continue
        base = (m.group(2), m.group(3)); cand = {int(m.group(4)): (i, m)}; j = i + 1
        while j < b and j < i + 90:
            l = L[j]
            if LABEL.match(l): break
            q = LFSP4.match(l) or LFSX4.match(l)
            if q:
                if (q.group(2), q.group(3)) == base and j not in used: cand.setdefault(int(q.group(4)), (j, q))
            elif VSET.match(l) and 'REX_RAW_ADDR' not in l: pass
            elif STOPX.search(l): break
            r = rw(l)[2]
            if base[1] in r or base[1].startswith('ctx.') and base[1] + '.' in l and re.search(re.escape(base[1]) + r'\.\w+ = ', l): break
            j += 1
        off = int(m.group(4)); best = None
        for lo in range(off - 4 * (width - 1), off + 1, 4):
            if all(lo + 4 * k in cand and cand[lo + 4 * k][0] not in used for k in range(width)):
                if best is None or max(cand[lo + 4 * k][0] for k in range(width)) < max(cand[best + 4 * k][0] for k in range(width)): best = lo
        if best is not None:
            g = [cand[best + 4 * k] for k in range(width)]; out.append((best, g)); used.update(x[0] for x in g)
        i += 1
    return out
SPAN4 = 24; PRESS4 = 14
def live_dest(L, V, a, b, i, m):
    if m.re is LFSP4: return m.group(1) in V[i - a]
    for j in range(i + 1, min(i + 3, b)):
        q = LFSC4.match(L[j])
        if q and q.group(2) == m.group(1): return re.match(r'\t([\w.]+)\.f64', q.group(1)).group(1) in V[j - a]
    return False
def fb_read_later(L, i, b, r):
    """is the raw word fbN read by anything but the conversion that follows its load?"""
    n = 0; w = re.compile(r'\b%s\b' % r)
    for j in range(i + 1, b):
        if re.match(r'^\t%s\.u32 = ' % r, L[j]): return n > 1
        if w.search(L[j]):
            n += 1
            if n > 1 or not LFSC4.match(L[j]): return True
    return n > 1
F4L = ['// batch 10, idea 1746: four lfs of 16 bytes in a row as one load, one byte swap, and the lanes', '#ifndef REX_F32X4_LANE',
 '#define REX_LOAD_D_F32X4(r, d) vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8((const uint8_t*)REX_ADDR_D(r, d))))', '#define REX_F32X4_LANE(q, k) vgetq_lane_f32((q), (k))', '#endif']
@idea
def i1746_four_floats_one_load(root):
    """Four lfs of neighbouring words off one register, with nothing but register work and loads between: one 16-byte load, one byte swap, and the three upper lanes taken out (5 instructions, 1 load) for four
    loads and four byte swaps (8). The same bytes are read, all of them were read before on every way that comes here; each lane goes through the widening (exact or plain) its lfs had."""
    pch_add(root, 'idea 1746', F4L)
    def fn(L, a, b, nm, par):
        if sum('REX_LOAD_D_' in l for l in L[a:b]) < 4: return 0
        G = row_groups(L, a, b); n = 0; V = float_live(L, a, b, par) if G else None
        for lo, g in G:
            if max(x[0] for x in g) - min(x[0] for x in g) > SPAN4: continue
            if not all(live_dest(L, V, a, b, i, m) for i, m in g): continue
            if max(len(V[j - a]) for j in range(min(x[0] for x in g), min(b, max(x[0] for x in g) + 12))) > PRESS4: continue
            if any(m.re is LFSX4 and fb_read_later(L, i, b, m.group(1)) for i, m in g): continue
            first = min(x[0] for x in g); v = 'rexq_%d_%d' % (a, first)
            for k, (i, m) in enumerate(g):
                e = 'REX_F32X4_LANE(%s, %d)' % (v, k)
                if m.re is LFSP4: L[i] = L[i].replace(m.group(0), '\t%s.f64 = double(%s);' % (m.group(1), e))
                else:
                    L[i] = L[i].replace(m.group(0), '\t%s.u32 = std::bit_cast<uint32_t>(%s);' % (m.group(1), e))
                    for j in range(i + 1, min(i + 3, b)):
                        q = LFSC4.match(L[j])
                        if q and q.group(2) == m.group(1): L[j] = L[j].replace(q.group(0), '%srex::ppc::SingleToDoublePureF(%s);' % (q.group(1), e)); break
            m = g[0][1]; L[first] = '\tfloat32x4_t %s; %s = REX_LOAD_D_F32X4(%s%s.u32%s, %d);\n' % (v, v, m.group(2) or '', m.group(3), ')' if m.group(2) else '', lo) + L[first]; n += 1
        return n
    each(root, fn, 'i1746_four_floats_one_load', 'REX_LOAD_D_')
# ================================================================ vectors whose four lanes are equal: 1743, 1744, 1745
EQSHUF = {0x00, 0x55, 0xAA, 0xFF}
LANEWISE = {'simde_mm_add_ps', 'simde_mm_sub_ps', 'simde_mm_mul_ps', 'REX_VMADDFP', 'REX_VNMSUBFP', 'REX_VRSQRTEFP', 'REX_VREFP', 'simde_mm_cvtepi32_ps', 'REX_VCFSX_N', 'REX_VCFUX_N', 'simde_mm_cmpeq_ps', 'simde_mm_cmpgt_ps', 'simde_mm_cmpge_ps',
 'simde_mm_cmpeq_epi32', 'simde_mm_cmpgt_epi32', 'simde_mm_and_si128', 'simde_mm_or_si128', 'simde_mm_andnot_si128', 'simde_mm_xor_si128', 'simde_mm_and_ps', 'simde_mm_or_ps', 'simde_mm_xor_ps', 'rex::ppc::VMaxFp', 'rex::ppc::VMinFp',
 'simde_mm_add_epi32', 'simde_mm_castsi128_ps', 'simde_mm_castps_si128', 'simde_mm_blend_ps', 'simde_mm_unpackhi_epi32', 'simde_mm_unpacklo_epi32'}
def veq(e, st):
    """are the four words of the vector expression equal?"""
    e = e.strip(); m = VREAD.fullmatch(e)
    if m: return m.group(1) in st
    q = top_args(e)
    if not q: return False
    f, a = q
    if f in ('simde_mm_set1_epi32', 'simde_mm_set1_ps', 'simde_mm_set1_epi16', 'simde_mm_set1_epi8', 'simde_mm_setzero_si128', 'simde_mm_setzero_ps', 'REX_LOAD_SPLAT'): return True
    if f == 'simde_mm_dp_ps': return a[2].upper().endswith('F')
    if f in ('REX_DP_SUM', 'REX_DP_PAIR2'): return False
    if f in ('simde_mm_shuffle_epi32', 'simde_mm_permute_ps'):
        try: v = int(a[1], 0)
        except ValueError: return False
        return v in EQSHUF or veq(a[0], st)
    if f in ('simde_mm_blend_ps', 'simde_mm_unpackhi_epi32', 'simde_mm_unpacklo_epi32'): return a[0] == a[1] and veq(a[0], st)
    if f in LANEWISE: return all(veq(x, st) for x in a if not re.fullmatch(r'[-\d.xXa-fA-Fu]+', x))
    return False
def equal_lanes(L, a, b):
    def tr(i, st):
        l = strip_cmt(L[i])
        if _ANYCALL.search(l): return frozenset()
        m = VSET.match(L[i])
        if m:
            c = veq(m.group(2), st); st = st - {m.group(1)}
            return st | {m.group(1)} if c else st
        w = {r for r in VANY.findall(l)}
        if w and (re.search(r'(?<![\w.])(?:l_|ll_|ctx\.)?v\d+(?:\.\w+(?:\[\d+\])?)? [-+|&^]?= ', l) or 'simde_mm_store' in l and 'REX_STACK_VEC(' not in l and 'REX_RAW_ADDR(ea), ' not in l or re.match(r'\s*(?:REX_|\{|if|else)', l) and not re.search(r'^\tif \(s\.Note', l) or w & handed(l)[0]): st = st - w
        return st
    return lineflow(L, a, b, tr)
ELANE = re.compile(r'\bREX_STACK_(LANE|LANE_PLAIN|WORD)\(((?:l_|ll_|ctx\.)?v\d+), ([123]), |\bREX_LANE_U32\(((?:l_|ll_|ctx\.)?v\d+), ([123])\)')
@idea
def i1744_equal_lanes_read_the_first(root):
    """A word read out of a vector whose four words are equal is read from lane 0: no lane move (`fmov` / none instead of `dup s, v.s[3]`)."""
    def fn(L, a, b, nm, par):
        if not any(ELANE.search(l) for l in L[a:b]): return 0
        st = equal_lanes(L, a, b); k = 0
        for i in range(a, b):
            if st[i - a] is None: continue
            def f(m):
                nonlocal k
                v = m.group(2) or m.group(4)
                if v not in st[i - a]: return m.group(0)
                k += 1
                return 'REX_STACK_%s(%s, 0, ' % (m.group(1), v) if m.group(2) else 'REX_LANE_U32(%s, 0)' % v
            L[i] = ELANE.sub(f, L[i])
        return k
    each(root, fn, 'i1744_equal_lanes_read_the_first', 'REX_STACK_|REX_LANE_U32')
# ================================================================ idea 1718
_R = r'(?:l_|ll_|t_|ctx\.)?r\d+'; _F = r'(?:l_|ll_|ctx\.)?f\d+'
# ================================================================ idea 1750 .. : partial vector stores
STVV = ['// batch 10, idea 1750: stvlx / stvrx out of the vector register (no copy on the host stack)', '#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(REX_VEC_UNALIGNED_LOOPS)',
 '[[gnu::always_inline]] static inline uint8x16_t RexReverseIndex() noexcept { return uint8x16_t{15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0}; }',
 '// the first n (1 .. 15) bytes of r at d, upward, at most four stores',
 '[[gnu::always_inline]] static inline void RexStoreBytesV(uint8_t* d, uint8x16_t r, uint32_t n) noexcept {',
 '  uint8x8_t x = vget_low_u8(r);',
 '  if (n & 8) { __builtin_memcpy(d, &x, 8); d += 8; x = vget_high_u8(r); }',
 '  if (n & 4) { const float32_t f = vget_lane_f32(vreinterpret_f32_u8(x), 0); __builtin_memcpy(d, &f, 4); d += 4; x = vreinterpret_u8_u64(vshr_n_u64(vreinterpret_u64_u8(x), 32)); }',
 '  if (n & 2) { vst1_lane_u16((uint16_t*)d, vreinterpret_u16_u8(x), 0); d += 2; x = vreinterpret_u8_u64(vshr_n_u64(vreinterpret_u64_u8(x), 16)); }',
 '  if (n & 1) vst1_lane_u8(d, x, 0);',
 '}',
 '[[gnu::always_inline]] static inline void RexStoreLeftV(uint8_t* host, uint32_t ea, const uint8_t* u8) noexcept {',
 '  const uint8x16_t r = vqtbl1q_u8(vld1q_u8(u8), RexReverseIndex());',
 '  if (!(ea & 15)) { vst1q_u8(host, r); return; }',
 '  RexStoreBytesV(host, r, 0u - ea);  // 16 - (ea & 15) in the low four bits',
 '}',
 '// guest byte 16 - k + m at place m: u8[k - 1 - m], the reversing index less 16 - k; past the k-th byte the index is out of the table (never stored)',
 '[[gnu::always_inline]] static inline void RexStoreRightV(uint8_t* block, uint32_t ea, const uint8_t* u8) noexcept {',
 '  if (!(ea & 15)) return;',
 '  RexStoreBytesV(block, vqtbl1q_u8(vld1q_u8(u8), vaddq_u8(RexReverseIndex(), vdupq_n_u8(uint8_t(ea | 0xF0u)))), ea);',
 '}',
 '#undef REX_STVLX', '#undef REX_STVRX', '#define REX_STVLX(ea, v) RexStoreLeftV(REX_RAW_ADDR(ea), (ea), (v).u8)', '#define REX_STVRX(ea, v) RexStoreRightV(REX_RAW_ADDR((ea) & ~0xFu), (ea), (v).u8)', '#endif']
@idea
def i1750_partial_store_from_register(root):
    """stvlx / stvrx: the vector is reversed, written to the host's stack, and its first or last bytes are copied from there in up to four pieces (a load and a store each, two pointers stepped). Now the
    pieces are stored out of the vector register, which is shifted down as they go; stvrx's start is folded into the reversing index. Same bytes at the same places, same pieces, same order, no
    other byte written: checked against the byte loops for all 16 offsets (work_Y/t_c/stv.py, a model of both forms)."""
    pch_add(root, 'idea 1750', STVV)
    n = sum(len(re.findall(r'\bREX_STV[LR]X(?:_C)?\(', rd(p))) for p in HOT(root)); print('i1750_partial_store_from_register: %d places' % n)
LVSL = re.compile(r'^(\t(?:[^;]*; )?simde_mm_store_si128\(\(simde__m128i\*\)((?:l_|ll_|ctx\.)?v\d+)\.u8, )simde_mm_load_si128\(\(simde__m128i\*\)&VectorShiftTableL\[(\(temp\.u32 & 0xF\) \* 16)\]\)\);')
PIDX = ['// batch 10, idea 1753: the rows of VectorShiftTableL as table lookup indexes (each byte XORed with 15)', '#if defined(REX_VMX_HELPERS_NEON)',
 'struct RexPermRows { alignas(16) uint8_t b[256]; };', 'inline constexpr RexPermRows kRexPermRows = [] { RexPermRows t{}; for (int k = 0; k < 16; ++k) for (int j = 0; j < 16; ++j) t.b[16 * k + j] = uint8_t((k + 15 - j) ^ 15); return t; }();',
 '#define REX_LVSL_INDEX(o) simde__m128i_from_neon_u8(vld1q_u8(&kRexPermRows.b[(o)]))',
 '[[gnu::always_inline]] static inline simde__m128i RexPermIndexed(simde__m128i a, simde__m128i b, simde__m128i i) noexcept { const uint8x16x2_t t = {{simde__m128i_to_neon_u8(a), simde__m128i_to_neon_u8(b)}}; return simde__m128i_from_neon_u8(vqtbl2q_u8(t, simde__m128i_to_neon_u8(i))); }',
 '#else', '#define REX_LVSL_INDEX(o) simde_mm_load_si128((simde__m128i*)&VectorShiftTableL[(o)])', '#define RexPermIndexed(a, b, i) rex::ppc::simde_mm_perm_epi8_((a), (b), (i))', '#endif']
@idea
def i1753_lvsl_row_is_the_index(root):
    """lvsl, then vperm by it: the control row is loaded and turned into a table lookup index by an XOR with a vector of 15s (REX_VPERM_LT32). Where every reader of that lvsl's value (up to the register's next
    write, in straight code) is a vperm's control, the row comes from a table of the indexes themselves: no XOR, no constant. The same 16 bytes chosen."""
    pch_add(root, 'idea 1753', PIDX)
    def fn(L, a, b, nm, par):
        k = 0
        for i in range(a, b):
            m = LVSL.match(L[i])
            if not m: continue
            v = m.group(2); w = re.compile(r'(?<![\w.])%s\b' % re.escape(v)); U = []; ok = False
            for j in range(i + 1, min(b, i + 120)):
                l = strip_cmt(L[j])
                if LABEL.match(l) or GOTO.search(l) or uneven(l) or re.search(r'\breturn;', l) and not STOPL.match(L[j]): break
                if _ANYCALL.search(l) and (w.search(l) or v.startswith('ctx.') or v in with_own(l, _E, _E, _E)[0]): break
                if not w.search(l): continue
                s = vset_parts(L[j]); q = top_args(s[2].strip()) if s else None
                if not q or q[0] not in ('REX_VPERM_LT32', 'rex::ppc::simde_mm_perm_epi8_') or w.search(q[1][0]) or w.search(q[1][1]) or not w.search(q[1][2]):
                    if s and s[1] == v and not w.search(s[2]): ok = True
                    break
                U.append((j, s, q))
                if s[1] == v: ok = True; break
            if not ok or not U: continue
            L[i] = L[i].replace(m.group(0), '%sREX_LVSL_INDEX(%s));' % (m.group(1), m.group(3)))
            for j, s, q in U: L[j] = s[0] + 'RexPermIndexed(%s)' % ', '.join(q[1]) + s[3]
            k += 1
        return k
    each(root, fn, 'i1753_lvsl_row_is_the_index', 'VectorShiftTableL')
LOOPB = re.compile(r'^\tif \((?:__builtin_expect_with_probability\()?!?(?:l_)?cr\d\.\w+(?:, 1, [\d.]+\))?\) goto (\w+);\r?$')
FCDEF = re.compile(r'^\t(%s)\.s64 = (?:rex::ppc::|Rex)([Ff]cti[dw]z?)\w*\(' % FRA); FROMI = re.compile(r'^\t(%s)\.f64 = double\((%s)\.s64\);' % (FRA, FRA))
@idea
def i1765_integer_back_from_its_double(root):
    """fctid; fcfid; then fctidz of the result (the C runtime's sine, tangent and power reductions): an integer that came out of a double-to-integer conversion is a double exactly, so converting it back
    gives that integer (the saturated ends too: 2^63-1 -> 2^63 -> 2^63-1, a NaN's -2^63 -> itself). The second conversion with its NaN test becomes a copy of the first one's result."""
    signed = fctiw_nan_signed(root)
    def fn(L, a, b, nm, par):
        if not any(FROMI.match(l) for l in L[a:b]) or sum('fcti' in l or 'RexFcti' in l for l in L[a:b]) < 2: return 0
        def tr(i, st):    # ('i', f, w): f.s64 is a conversion's result; ('d', f, line, w): f.f64 = double(such, made at line)
            l = strip_cmt(L[i])
            m = FCDEF.match(l)
            if m: st = frozenset(x for x in st if x[1] != m.group(1)); return st | {('i', m.group(1), 'w' if 'w' in m.group(2)[4:5] else 'd')}
            m = FROMI.match(l)
            if m:
                d, s = m.groups(); g = [x[2] for x in st if x[0] == 'i' and x[1] == s]; st = frozenset(x for x in st if x[1] != d)
                return st | {('d', d, i, g[0])} if g else st
            m = FMOVE.match(l)
            if m and '-' not in l.split('=')[1]:
                d, s = m.groups(); add = {(x[0], d) + x[2:] for x in st if x[1] == s}; return frozenset(x for x in st if x[1] != d) | add
            if _ANYCALL.search(l): w = unnamed(l, 2); st = frozenset(x for x in st if not x[1].startswith('f') and x[1] not in w)
            for x in set(re.findall(r'(?<![\w.])(%s)(?:\.\w+ =(?!=)|(?=, ))' % FRA, l)):
                if re.match(r'^\t(?:%s\.\w+ =(?!=)|REX_F(?:NEG|ABS|NABS)\(%s,|\{|if|REX_LOOP|PPCRegister)' % (re.escape(x), re.escape(x)), l): st = frozenset(y for y in st if y[1] != x)
            return st
        st = lineflow(L, a, b, tr); k = 0; mark = set()
        for i in range(a, b):
            m = re.match(r'^(\t(%s)\.s64 = )(?:rex::ppc::|Rex)([Ff]cti[dw]z?)\w*\((%s)\.f64\);' % (FRA, FRA), L[i])
            if not m or st[i - a] is None: continue
            g = [x for x in st[i - a] if x[0] == 'd' and x[1] == m.group(4)]
            if not g or 'w' in m.group(3)[4:5] and not (g[0][3] == 'w' and signed): continue
            L[i] = L[i].replace(m.group(0), '%srex_ci_%d;  /* (idea 1765) */' % (m.group(1), g[0][2])); mark.add(g[0][2]); k += 1
        for j in mark:
            m = FROMI.match(L[j]); L[j] = L[j].replace(m.group(0), '\t%s.f64 = double(rex_ci_%d = %s.s64);' % (m.group(1), j, m.group(2)))
        if mark: L[a] = '\tint64_t ' + ', '.join('rex_ci_%d = 0' % j for j in sorted(mark)) + ';\n' + L[a]
        return k
    each(root, fn, 'i1765_integer_back_from_its_double', r'double\(\w+\.s64\)')
# ================================================================ ideas 1790 ..: stack slots under r1 in loops
SVST = re.compile(r'^\tif \(s\.Note\(\(u32\)\(ea\), 16\)\) simde_mm_store_si128\(\(simde__m128i\*\)REX_STACK_VEC\((?:REX_R1\()?((?:l_)?r1)\.u32\)?, (-\d+), ea\), (rraw_\w+|REX_BSWAP128\(simde_mm_load_si128\(\(simde__m128i\*\)((?:l_|ll_)?v\d+)\.u8\)\))\);\r?$')
SLOTACC = re.compile(r'\((?:REX_R1\()?(?:l_)?r1\.u32\)?, (-?\d+)')
def simple_loops(L, a, b):
    """(label line, line of the jump back) of contiguous loops with one jump back, one way out (behind it), jumps inside only forward and inside, nobody jumping in"""
    out = []; pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}; J = [(i, x) for i in range(a, b) for x in GOTO.findall(L[i])]
    for e in range(a, b):
        m = LOOPB.match(L[e])
        if not m or m.group(1) not in pos or pos[m.group(1)] >= e: continue
        h = pos[m.group(1)]
        if any(h < i < e and not (x in pos and i < pos[x] < e) for i, x in J) or any((i < h or i > e) and x in pos and h < pos[x] <= e for i, x in J): continue
        if any(i != e and x == m.group(1) and i > h for i, x in J): continue
        if any(uneven(strip_cmt(L[i])) or re.search(r'\breturn\b', strip_cmt(L[i])) and not STOPL.match(L[i]) or 'switch' in L[i] or FCALL.search(L[i]) or re.search(r'(?<!_)\bctx, base|REX_PROMOTED|INDIRECT|::Native|REX_INTERLOCKED|REX_SYNC|_FENCE', L[i]) for i in range(h + 1, e)): continue
        out.append((h, e, [(i, pos[x]) for i, x in J if h < i < e]))
    return out
@idea
def i1790_scratch_vector_stored_behind_the_loop(root):
    """A loop that puts a vector into a slot under the guest stack pointer on every turn (stvx to r1 - 256, whose words the code then takes from the register's lanes): every turn overwrites the last one's
    vector and no load of the loop reads the slot, so the store is made once, behind the loop, with the last turn's value. The memory under r1 belongs to this function alone (it calls nothing in the loop);
    behind the loop it holds the same bytes."""
    def fn(L, a, b, nm, par):
        k = 0
        for h, e, jumps in simple_loops(L, a, b):
            S = []
            for i in range(h + 1, e):
                m = SVST.match(L[i])
                if m: S.append((i, int(m.group(2)), m.group(1), m.group(3), m.group(4)))
            if not S: continue
            r1 = S[0][2]
            if any(r1 in rw(L[i])[2] or 'r1' in rw(L[i])[2] for i in range(h + 1, e)): continue
            tail = []; decl = []
            for off in sorted({x[1] for x in S}):
                T = [x for x in S if x[1] == off]; last = T[-1][0]; ok = True
                for i in range(h, e + 1):
                    if SVST.match(L[i]) and int(SVST.match(L[i]).group(2)) == off: continue
                    t = re.sub(r'REX_STACK_(?:WORD|LANE|LANE_PLAIN)\((\w+), (\d), .*\);', r'LANE(\1, \2);', strip_cmt(L[i])); t = re.sub(r'REX_STACK_VEC_EA\([^;]*;', '', t)
                    for x in SLOTACC.findall(t):
                        if off - 16 < int(x) < off + 16: ok = False
                if any(j < last < p for j, p in jumps): ok = False
                if not ok: continue
                val, vr = T[-1][3], T[-1][4]; src = vr or val
                changed = any(src in rw(L[i])[2] for i in range(last + 1, e))
                if changed:
                    nmv = 'rex_scr%d_%d' % (h, -off); decl.append('\tsimde__m128i %s{};  // batch 10, idea 1790' % nmv)
                    L[last] = '\t%s = %s;  // batch 10, idea 1790: stored behind the loop' % (nmv, 'simde_mm_load_si128((simde__m128i*)%s.u8)' % vr if vr else val); val = 'REX_BSWAP128(%s)' % nmv if vr else nmv
                else: L[last] = '\t// batch 10, idea 1790: this store stands behind the loop'
                for x in T[:-1]: L[x[0]] = '\t// batch 10, idea 1790: overwritten in the same turn'
                tail.append('\tif (s.Note((u32)(%s.u32) + (%d), 16)) simde_mm_store_si128((simde__m128i*)REX_STACK_VEC(REX_R1(%s.u32), %d, (u32)(%s.u32) + (%d)), %s);  // batch 10, idea 1790' % (r1, off, r1, off, r1, off, val)); k += len(T)
            if tail:
                L[e] = L[e] + '\n' + '\n'.join(tail)
                if decl: L[a] = '\n'.join(decl) + '\n' + L[a]
        return k
    each(root, fn, 'i1790_scratch_vector_stored_behind_the_loop', r'REX_STACK_VEC\(REX_R1')
LANER = ['// batch 10, idea 1790: a word of a stored vector out of its register, on every target: the slot in memory is written behind the loop', '#if defined(REX_STACK_LANES_IN_REGISTER)', '#define REX_STACK_LANE_R(v, n, old) REX_STACK_LANE(v, n, old)', '#define REX_STACK_LANE_PLAIN_R(v, n, old) REX_STACK_LANE_PLAIN(v, n, old)', '#define REX_STACK_WORD_R(v, n, old) REX_STACK_WORD(v, n, old)', '#else',
  '#define REX_STACK_LANE_R(v, n, old) (rex::ppc::SingleToDoublePureF((v).f32[n]))', '#define REX_STACK_LANE_PLAIN_R(v, n, old) (double((v).f32[n]))', '#define REX_STACK_WORD_R(v, n, old) ((v).u32[n])', '#endif']
MOVED = re.compile(r'^\tif \(s\.Note\(\(u32\)\((?:l_)?r1\.u32\) \+ \((-\d+)\), 16\)\) .*// batch 10, idea 1790')
@idea
def i1790r_words_of_a_moved_vector_from_its_register(root):
    """Last of all: in a loop whose store 1790 moved behind it, a word of that vector comes from the register on every target. The Switch's REX_STACK_LANE does that anyway; the PC's (and a build with
    REX_STACK_VECTORS_OFF) loads the word from the slot, which is written only behind the loop now. An access of the slot that is no such word would be wrong everywhere: the pass stops there."""
    def fn(L, a, b, nm, par):
        k = 0
        for i in range(a, b):
            m = MOVED.match(L[i])
            if not m: continue
            off = int(m.group(1)); j = i - 1
            while MOVED.match(L[j]): j -= 1
            g = LOOPB.match(L[j]); h = j
            if not g: raise RuntimeError('idea 1790: no jump back in front of the store at %s' % nm)
            while h > a and not (LABEL.match(L[h]) and LABEL.match(L[h]).group(1) == g.group(1)): h -= 1
            for q in range(h + 1, j + 1):
                t = re.sub(r'REX_STACK_VEC_EA\([^;]*;', '', strip_cmt(L[q]))
                if not any(off - 16 < int(x) < off + 16 for x in SLOTACC.findall(t)): continue
                n = re.sub(r'\bREX_STACK_(LANE|LANE_PLAIN|WORD)\((?=(?:l_|ll_|ctx\.)?v\d+, \d, )', r'REX_STACK_\1_R(', L[q])
                if n == L[q]: raise RuntimeError('idea 1790: %s reads the slot %d inside the loop: %s' % (nm, off, L[q][:160]))
                L[q] = n; k += 1
        return k
    each(root, fn, 'i1790r_words_of_a_moved_vector_from_its_register', r'idea 1790')
    # REX_ADDR_D cannot be asked at the header's end: a rule before this one defines it there for every target. So the block that picks the forms says which it picked.
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'; e = '#define REX_STACK_VEC_EA(r, d, old) ((u32)((r) + (d)))' + nl; mark = '#define REX_STACK_LANES_IN_REGISTER 1  // batch 10, idea 1790'
    if s.count(e) != 1: raise RuntimeError('idea 1790: the forms of REX_STACK_LANE are not found in renut_pch.h')
    if mark not in s: wr(p, s.replace(e, e + mark + nl))
    pch_add(root, 'idea 1790: a word of a stored vector out of its register', LANER)
LVL = re.compile(r'^\tsimde_mm_store_si128\(\(simde__m128i\*\)((?:l_|ll_|ctx\.)?v\d+)\.u8, REX_SHUFFLE_TABLE\(simde_mm_load_si128\(\(simde__m128i\*\)REX_RAW_ADDR\(temp\.u32 & ~0xF\)\), &VectorMaskL\[\(temp\.u32 & 0xF\) \* 16\]\)\);\r?$')
LVR = re.compile(r'^\tsimde_mm_store_si128\(\(simde__m128i\*\)((?:l_|ll_|ctx\.)?v\d+)\.u8, temp\.u32 & 0xF \? REX_SHUFFLE_TABLE\(simde_mm_load_si128\(\(simde__m128i\*\)REX_RAW_ADDR\(temp\.u32 & ~0xF\)\), &VectorMaskR\[\(temp\.u32 & 0xF\) \* 16\]\) : simde_mm_setzero_si128\(\)\);\r?$')
VOR = re.compile(r'^\tsimde_mm_store_si128\(\(simde__m128i\*\)((?:l_|ll_|ctx\.)?v\d+)\.u8, simde_mm_or_si128\(simde_mm_load_si128\(\(simde__m128i\*\)((?:l_|ll_|ctx\.)?v\d+)\.u8\), simde_mm_load_si128\(\(simde__m128i\*\)((?:l_|ll_|ctx\.)?v\d+)\.u8\)\)\);[ \t]*(?://.*)?\r?$')
TMPA = re.compile(r'^\ttemp\.u32 = ((?:l_|ll_|ctx\.)?r\d+)\.u32(?: \+ ((?:l_|ll_|ctx\.)?r\d+)\.u32)?;')
INTD = re.compile(r'^\t((?:l_|ll_|ctx\.)?r\d+)\.[us]64 = ([^;]*);')
MEMW = re.compile(r'STORE|_SAVE|REX_STV|DCBZ|simde_mm_storeu|simde_mm_store_\w+\(\(simde__m128i\*\)REX_|INTERLOCKED|REX_MM_|_FENCE|SYNC|\bctx, base|INDIRECT|PROMOTED|Native|SILENT|MEMSET|MEMCPY')
class Vals:
    """values of integer registers in a straight stretch: (sorted symbols, constant)"""
    def __init__(s, const): s.v = {r: ((), c & 0xFFFFFFFF) for r, c in const.items()}; s.n = 0
    def get(s, r):
        if r not in s.v: s.n += 1; s.v[r] = (('%s#%d' % (r, s.n),), 0)
        return s.v[r]
    def add(s, a, b): return (tuple(sorted(a[0] + b[0])), (a[1] + b[1]) & 0xFFFFFFFF)
    def step(s, l):
        m = INTD.match(l); val = None
        if m:
            e = m.group(2)
            if re.fullmatch(r'-?\d+', e): val = ((), int(e) & 0xFFFFFFFF)
            else:
                q = re.fullmatch(r'((?:l_|ll_|ctx\.)?r\d+)\.[us]64(?: \+ (?:(-?\d+)|((?:l_|ll_|ctx\.)?r\d+)\.[us]64))?', e)
                if q: val = s.get(q.group(1)); val = s.add(val, ((), int(q.group(2)) & 0xFFFFFFFF)) if q.group(2) else s.add(val, s.get(q.group(3))) if q.group(3) else val
        t = strip_cmt(l)
        if re.search(r'\bctx\b(?!\.)', t) or 'REX_CALL' in t:
            for r in [r for r in s.v if r.startswith('ctx.')]: s.v.pop(r)
        if 'ctx.' in t:
            for r in re.findall(r'ctx\.r\d+', t): 
                if re.search(re.escape(r) + r'(?:\.\w+)? = ', t): s.v.pop(r, None)
        for x in rw(l)[2]: s.v.pop(x, None)
        if m: 
            if val is None: s.v.pop(m.group(1), None)
            else: s.v[m.group(1)] = val
@idea
def i1802_unaligned_load_pairs_left_over(root):
    """lvlx vA at e, lvrx vB at e + 16, vor: tools/vec_unaligned_loads.py makes one unaligned load of the triple but leaves some (one register serving two triples that overlap, n_8221F640.h:117). Here the two
    addresses are followed as register values plus constants through the straight stretch; no statement between the two loads writes memory. The same sixteen bytes, from the same two blocks (for a multiple of
    16 the right half is empty and the left one is the whole block)."""
    def fn(L, a, b, nm, par):
        if not any('VectorMaskR[' in L[i] for i in range(a, b)): return 0
        B = blocks(L, a, b, par)[0]; inn, stp = constants(L, B); k = 0; N = []
        for bi, y in enumerate(B):
            if inn[bi] is None: continue
            V = Vals(inn[bi]); tmp = None; have = {}
            for i in range(y.a, y.b):
                l = L[i]; m = TMPA.match(l)
                if MEMW.search(l) and not re.match(r'^\tREX_PF|^\tREX_PREFETCH', l): have = {}
                p, q, o = LVL.match(l), LVR.match(l), VOR.match(l)
                if p and tmp: have[p.group(1)] = ('L', tmp, i); continue
                if q and tmp: have[q.group(1)] = ('R', tmp, i); continue
                if o and o.group(2) in have and o.group(3) in have:
                    x, z = have[o.group(2)], have[o.group(3)]
                    if x[0] == 'R': x, z = z, x
                    if x[0] == 'L' and z[0] == 'R' and z[1][0] == x[1][0] and (z[1][1] - x[1][1]) & 0xFFFFFFFF == 16:
                        w = max(x[2], z[2]); n = 'rex_uw%d' % (len(N)); N.append(n); k += 1
                        L[w] += '\n\t%s = REX_LOAD_UNALIGNED(temp.u32%s);  // batch 10, idea 1802' % (n, ' - 16u' if z[2] > x[2] else '')
                        L[i] = '\tsimde_mm_store_si128((simde__m128i*)%s.u8, %s);  // batch 10, idea 1802: was the or of lvlx and lvrx' % (o.group(1), n)
                for r in VSETR.findall(l): have.pop(r, None)
                for r in re.findall(r'^\t((?:l_|ll_|ctx\.)?v\d+) = ', l): have.pop(r, None)
                if m:
                    tmp = V.get(m.group(1)); tmp = V.add(tmp, V.get(m.group(2))) if m.group(2) else tmp
                    if not l.startswith('\ttemp'): tmp = None if tmp is None else tmp
                elif re.search(r'\btemp\b', l) and re.search(r'\btemp\.\w+ = |\btemp\b(?!\.)', l): tmp = None
                V.step(l)
        if N: L[a] = '\tsimde__m128i ' + ', '.join(N) + ';  // batch 10, idea 1802\n' + L[a]
        return k
    each(root, fn, 'i1802_unaligned_load_pairs_left_over', r'VectorMaskR\[')
VSETR = re.compile(r'simde_mm_store_(?:si128|ps)\(\s*(?:\(simde__m128i\*\))?((?:l_|ll_|ctx\.)?v\d+)\.\w+, ')
ALR12 = re.compile(r'^\tsimde_mm_store_si128\(\(simde__m128i\*\)((?:l_|ll_|ctx\.)?v\d+)\.u8, simde_mm_alignr_epi8\(simde_mm_load_si128\(\(simde__m128i\*\)((?:l_|ll_|ctx\.)?v\d+)\.u8\), simde_mm_load_si128\(\(simde__m128i\*\)((?:l_|ll_|ctx\.)?v\d+)\.u8\), 12\)\);[ \t]*(?://.*)?\r?$')
@idea
def i1803_three_word_loads_left_over(root):
    """lvlx vA at e, lvrx vB at e + 12, vsldoi 12, vor (a three-float vector): batch 8's idea 359 reads it with one unaligned load and a zero in the fourth lane where e & 15 is 0 or 4 and more (every word
    aligned one), the four statements otherwise. It leaves out those whose parts overlap with another such load. The same rewrite by the addresses' values, each with its own flag."""
    def fn(L, a, b, nm, par):
        if not any('VectorMaskR[' in L[i] for i in range(a, b)): return 0
        B = blocks(L, a, b, par)[0]; inn, stp = constants(L, B); liveness(L, B, par); k = 0
        for bi, y in enumerate(B):
            if inn[bi] is None: continue
            V = Vals(inn[bi]); tmp = None; have = {}
            for i in range(y.a, y.b):
                l = L[i].split('\n')[0]; m = TMPA.match(l)
                if MEMW.search(l) and not re.match(r'^\tREX_PF|^\tREX_PREFETCH', l): have = {}
                p, q, o, z = LVL.match(l), LVR.match(l), VOR.match(l), ALR12.match(l)
                if p and tmp: have[p.group(1)] = ('L', tmp, [i]); continue
                if q and tmp: have[q.group(1)] = ('R', tmp, [i]); continue
                if z and z.group(2) == z.group(3) == z.group(1) and have.get(z.group(1), ('',))[0] == 'R': h = have[z.group(1)]; have[z.group(1)] = ('S', h[1], h[2] + [i]); continue
                if o and o.group(2) in have and o.group(3) in have and not o.group(1).startswith('ctx'):
                    ra, rb = o.group(2), o.group(3); x, w = have[ra], have[rb]
                    if x[0] == 'S': ra, rb, x, w = rb, ra, w, x
                    if x[0] == 'L' and w[0] == 'S' and w[1][0] == x[1][0] and (w[1][1] - x[1][1]) & 0xFFFFFFFF == 12:
                        # the two halves must be dead behind the or, and not read in between
                        ok = True; mine = x[2] + w[2] + [i]
                        for r in {ra, rb} - {o.group(1)}:
                            dead = False
                            for j in range(i + 1, y.b):
                                R, F, W = rw(L[j].split('\n')[0]) if '\n' not in L[j] else rw(L[j])
                                if r in R: break
                                if r in F: dead = True; break
                            else: dead = r not in y.live_out
                            ok = ok and dead
                        first = min(x[2] + w[2])
                        for j in range(first, i):
                            if j not in mine and ({ra, rb} & rw(L[j])[0]): ok = False
                        if any(not re.match(r'^\tsimde_mm_store_si128', L[j]) for j in mine): ok = False
                        if ok:
                            f = 'rex_f3v_%d_' % i; at = 'temp.u32' if first == x[2][0] else 'temp.u32 - 12u'
                            for j in x[2] + w[2]: L[j] = '\tif (!%s) %s' % (f, L[j].lstrip('\t'))
                            L[first] = '\trex_a3v_%d_ = %s; %s = ((rex_a3v_%d_ & 0xFu) == 0) | ((rex_a3v_%d_ & 0xFu) >= 4);  // batch 10, idea 1803\n' % (i, at, f, i, i) + L[first]
                            L[i] = '\tif (%s) simde_mm_store_si128((simde__m128i*)%s.u8, REX_VEC3_LOAD(rex_a3v_%d_)); else %s' % (f, o.group(1), i, L[i].lstrip('\t'))
                            L[a] = '\tu32 rex_a3v_%d_{}; bool %s{};  // batch 10, idea 1803\n' % (i, f) + L[a]; k += 1
                for r in VSETR.findall(l): have.pop(r, None)
                for r in re.findall(r'^\t((?:l_|ll_|ctx\.)?v\d+) = ', l): have.pop(r, None)
                if m: tmp = V.get(m.group(1)); tmp = V.add(tmp, V.get(m.group(2))) if m.group(2) else tmp
                elif re.search(r'\btemp\.\w+ = |\btemp\b(?!\.)', l): tmp = None
                V.step(l)
        return k
    each(root, fn, 'i1803_three_word_loads_left_over', r'VectorMaskR\[')
V3PCH = '''
// batch 10, idea 1804: the three-float load for every address. The first three words are the memory's for any A; the fourth is the word at A + 12 for A & 15 == 0, zero for A & 15 >= 4 (lvrx at A + 12 has
// then nothing of it) and for A & 15 of 1 to 3 (never seen: a float at an odd address) what lvlx and lvrx leave of their one block: its last word and its first, shifted by A & 15 bytes.
#ifndef REX_V3_WORD_
#if defined(__aarch64__)
#define REX_V3_WORD_(v, w, k) simde__m128i_from_neon_u32(vsetq_lane_u32((w), simde__m128i_to_neon_u32(v), k))
#else
#define REX_V3_WORD_(v, w, k) simde_mm_insert_epi32((v), (int)(w), k)
#endif
#endif
#define REX_VEC3_LOAD_ANY(a) ({ const u32 rex_v3a_ = (a); simde__m128i rex_v3_ = REX_LOAD_UNALIGNED(rex_v3a_); \\
  if (rex_v3a_ & 0xFu) { u32 rex_v3w_ = 0; if (__builtin_expect((rex_v3a_ & 0xCu) == 0, 0)) \\
      rex_v3w_ = u32(((u64(REX_LOAD_U32((rex_v3a_ & ~0xFu) + 12u)) << 32) | REX_LOAD_U32(rex_v3a_ & ~0xFu)) >> (32u - 8u * (rex_v3a_ & 3u))); \\
    rex_v3_ = REX_V3_WORD_(rex_v3_, rex_v3w_, 0); } rex_v3_; })
'''
V3OPEN = re.compile(r'^\{ const u32 (rex_a\d+_) = ([^;]*); const bool (rex_f\d+_) = [^;]*;(.*)$')
V3USE = re.compile(r'^if \((rex_f\d+_)\) (simde_mm_store_si128\(\(simde__m128i\*\)[\w.]+, )REX_VEC3_LOAD\((rex_a\d+_)\)\); else .*?\} (.*)$')
@idea
def i1804_three_word_load_rare_word_cold(root):
    """The three-float loads (lvlx vA at e, lvrx vB at e + 12, vsldoi, vor: batch 8's idea 359) keep the four original statements for e & 15 of 1 to 3 (table loads, shuffles, two tests). In that case
    only the fourth word differs (the first three are the memory's bytes for every address), and it is two words of one block shifted: one load, one test, and a cold line that makes the word.
    Worked out byte by byte and checked over all sixteen alignments (v3test in work_Y). Also the loads that 359 left over (1803's)."""
    n = 0
    i1803_three_word_loads_left_over(root)
    for p in HOT(root):
        s = rd(p)
        if 'REX_VEC3_LOAD(' not in s: continue
        L = s.split('\n'); k = 0
        for i, l in enumerate(L):
            m = V3OPEN.match(l.rstrip('\r'))
            if m and 'REX_VEC3' not in l:
                f, a = m.group(3), m.group(1)
                for j in range(i + 1, min(len(L), i + 200)):
                    if L[j].startswith('if (!%s) ' % f): continue
                    u = V3USE.match(L[j].rstrip('\r'))
                    if u and u.group(1) == f: break
                else: continue
                for q in range(i + 1, j):
                    if L[q].startswith('if (!%s) ' % f): L[q] = '\t;  // batch 10, idea 1804'
                L[i] = '{ const u32 %s = %s;%s' % (a, m.group(2), m.group(4)); L[j] = '\t%sREX_VEC3_LOAD_ANY(%s)); } %s' % (u.group(2), a, u.group(4)); k += 1
            m = re.match(r'^\trex_a3v_(\d+)_ = ([^;]*); rex_f3v_\d+_ = ', l)
            if m:
                f = 'rex_f3v_%s_' % m.group(1); L[i] = '\trex_a3v_%s_ = %s;  // batch 10, idea 1804' % m.groups()
                for j in range(i + 1, len(L)):
                    if L[j].startswith('\tif (!%s) ' % f): L[j] = '\t;  // batch 10, idea 1804'
                    u = re.match(r'^\tif \(%s\) (simde_mm_store_si128\(\(simde__m128i\*\)[\w.]+, )REX_VEC3_LOAD\((rex_a3v_\d+_)\)\); else ' % f, L[j])
                    if u: L[j] = '\t%sREX_VEC3_LOAD_ANY(%s));  // batch 10, idea 1804' % u.groups(); k += 1; break
        if k: wr(p, '\n'.join(L)); n += k
    pch_add(root, 'idea 1804', V3PCH.strip().split('\n')); print('i1804_three_word_load_rare_word_cold: %d places' % n)
VMXPCH = '''
// batch 10, idea 1805: vmaxfp / vminfp of a and a vector the compiler knows to be +0.0 in every lane: `a > 0 ? a : 0` is a and the compare's mask (a NaN, a denormal and -0 give +0 as before);
// RexVMaxFpA: a is the result of an arithmetic instruction, no signalling NaN: fmaxnm(a, +0) is the same in one instruction (a quiet NaN gives the other operand, max(-0, +0) is +0).
#if defined(__aarch64__) && !defined(REX_NX_CENSUS_ON) && !defined(REX_NX_VMINMAX_FAST)
#define REX_IS_ZERO_VEC_(b) ({ const uint64x2_t rex_zv_ = vreinterpretq_u64_f32(simde__m128_to_neon_f32(b)); const uint64_t rex_zl_ = vgetq_lane_u64(rex_zv_, 0) | vgetq_lane_u64(rex_zv_, 1); __builtin_constant_p(rex_zl_) && rex_zl_ == 0; })
[[gnu::always_inline]] static inline simde__m128 RexVMaxFpZ(simde__m128 a, simde__m128 b) {
  if (REX_IS_ZERO_VEC_(b)) { const float32x4_t n = simde__m128_to_neon_f32(a); return simde__m128_from_neon_u32(vandq_u32(vcgtq_f32(n, vdupq_n_f32(0.0f)), vreinterpretq_u32_f32(n))); }
  return rex::ppc::VMaxFp(a, b);
}
[[gnu::always_inline]] static inline simde__m128 RexVMaxFpA(simde__m128 a, simde__m128 b) {
  if (REX_IS_ZERO_VEC_(b)) return simde__m128_from_neon_f32(vmaxnmq_f32(simde__m128_to_neon_f32(a), vdupq_n_f32(0.0f)));
  return rex::ppc::VMaxFp(a, b);
}
[[gnu::always_inline]] static inline simde__m128 RexVMinFpZ(simde__m128 a, simde__m128 b) {
  if (REX_IS_ZERO_VEC_(b)) { const float32x4_t n = simde__m128_to_neon_f32(a); return simde__m128_from_neon_u32(vandq_u32(vcltq_f32(n, vdupq_n_f32(0.0f)), vreinterpretq_u32_f32(n))); }
  return rex::ppc::VMinFp(a, b);
}
#else
#define RexVMaxFpZ rex::ppc::VMaxFp
#define RexVMaxFpA rex::ppc::VMaxFp
#define RexVMinFpZ rex::ppc::VMinFp
#endif
'''
VMXU = re.compile(r'rex::ppc::V(Max|Min)Fp\(simde_mm_load_ps\(((?:l_|ll_|ctx\.)?v\d+)\.f32\)')
VARITH = re.compile(r'^\tsimde_mm_store_ps\(((?:l_|ll_|ctx\.)?v\d+)\.f32, (?:REX_VMADDFP|REX_VNMSUBFP|REX_VMSUBFP|simde_mm_(?:add|sub|mul|dp)_ps)\(')
@idea
def i1805_vmax_with_zero(root):
    """vmaxfp / vminfp are `a > b ? a : b` and `a < b ? a : b` (compare, select, and a register copy because bsl writes over the mask). Against a vector the compiler knows to be zero the select is an `and`
    (every a: NaN, denormal, -0 give +0 either way); where a is an arithmetic result in the same block (never a signalling NaN) fmaxnm gives the same in one instruction."""
    n = 0
    for p in HOT(root):
        s = rd(p)
        if 'rex::ppc::VMaxFp(' not in s and 'rex::ppc::VMinFp(' not in s: continue
        L = s.split('\n'); ar = set()
        for i, l in enumerate(L):
            if LABEL.match(l) or 'f_sub_' in l or 'Native(' in l or uneven(strip_cmt(l)): ar = set()
            m = VMXU.search(l)
            if m:
                L[i] = l.replace('rex::ppc::VMinFp(', 'RexVMinFpZ(') if m.group(1) == 'Min' else l.replace('rex::ppc::VMaxFp(', 'RexVMaxFpA(' if m.group(2) in ar else 'RexVMaxFpZ('); n += 1
            a = VARITH.match(l)
            for r in VSETR.findall(l) + re.findall(r'\b((?:l_|ll_|ctx\.)?v\d+) = ', l) + re.findall(r'REX_STACK_FWD4\(((?:l_|ll_|ctx\.)?v\d+)', l): ar.discard(r)
            if a: ar.add(a.group(1))
        wr(p, '\n'.join(L))
    pch_add(root, 'idea 1805', VMXPCH.strip().split('\n')); print('i1805_vmax_with_zero: %d places' % n)
SR = r'((?:l_|ll_)?r\d+)'; SF = r'((?:l_|ll_)?f\d+)'; NUM = r'(-?(?:0x)?[0-9A-Fa-f]+)'
class Lin:
    """integer registers as sums: ({symbol: factor}, constant), modulo 2^32"""
    def __init__(s, st=None): s.v = dict(st or {}); s.n = 0
    def get(s, r):
        if r not in s.v: s.n += 1; s.v[r] = ({'%s@%d' % (r, id(s) % 100000 * 1000 + s.n): 1}, 0)
        return s.v[r]
    @staticmethod
    def add(a, b, k=1):
        d = dict(a[0])
        for x, c in b[0].items():
            c = (d.get(x, 0) + k * c) & 0xFFFFFFFF
            if c: d[x] = c
            else: d.pop(x, None)
        return d, (a[1] + k * b[1]) & 0xFFFFFFFF
    def expr(s, e):
        e = e.strip()
        if re.fullmatch(r'-?\d+', e): return {}, int(e) & 0xFFFFFFFF
        m = re.fullmatch(SR + r'\.[us](?:64|32)(?: ([+-]) (?:(-?\d+)|' + SR + r'\.[us](?:64|32)))?', e)
        if m:
            a = s.get(m.group(1))
            if not m.group(2): return a
            k = 1 if m.group(2) == '+' else -1
            return s.add(a, ({}, int(m.group(3)) & 0xFFFFFFFF), k) if m.group(3) else s.add(a, s.get(m.group(4)), k)
        m = re.fullmatch(r'\(?\(?(?:\(uint32_t\))?\(?' + SR + r'\.u32 << (\d+)\)*', e)
        if m:
            a = s.get(m.group(1)); k = 1 << int(m.group(2)); return {x: c * k & 0xFFFFFFFF for x, c in a[0].items() if c * k & 0xFFFFFFFF}, a[1] * k & 0xFFFFFFFF
        return None
    def step(s, l):
        m = re.match(r'^\t' + SR + r'\.[us]64 = ([^;]*);', l); v = s.expr(m.group(2)) if m else None
        for x in rw(l)[2]:
            if x in s.v: del s.v[x]
        if m and v is not None: s.v[m.group(1)] = v
        elif m or any(re.fullmatch(r'(?:l_|ll_)?r\d+', x) for x in rw(l)[2]):
            for x in rw(l)[2]:
                if re.fullmatch(r'(?:l_|ll_)?r\d+', x): s.get(x)
def dist(a, b):
    """b - a when that is known, else None"""
    d, c = Lin.add(b, a, -1)
    return None if d else c - (1 << 32) if c >> 31 else c
ADR = r'\(' + SR + r'\.u32(?:, ' + NUM + r'| \+ ' + SR + r'\.u32)?\)'
S_LD = re.compile(r'^\t' + SF + r'\.f64 = double\(REX_LOAD_(?:D_)?F32' + ADR + r'\);')
S_LB = re.compile(r'^\t(fb\d+)\.u32 = REX_LOAD_(?:D_)?U32' + ADR + r';')
S_XL = re.compile(r'^\t' + SF + r'\.f64 = rex::ppc::SingleToDoublePure\((fb\d+)\.u32\);')
S_QB = re.compile(r'^\ttemp\.u32 = rex::ppc::QuietSingleBits\((fb\d+)\.u32\);')
S_BIN = re.compile(r'^\t' + SF + r'\.f64 = REX_F(MUL|ADD|SUB|DIV)S(?:_KNOWN)?\(' + SF + r'\.f64, ' + SF + r'\.f64\);')
S_FMA = re.compile(r'^\t' + SF + r'\.f64 = (REX_FNEG_FUSED\()?REX_FMADDS_KNOWN\(' + SF + r'\.f64, ' + SF + r'\.f64, (-?)' + SF + r'\.f64\)\)?;')
S_MOV = re.compile(r'^\t' + SF + r'\.f64 = ' + SF + r'\.f64;')
S_NEG = re.compile(r'^\tREX_FNEG\(' + SF + r', ' + SF + r'\);')
S_ST = re.compile(r'^\tBANJO_HOT_STORE_(?:D_)?F32BE(_C)?\(' + SR + r'\.u32(?:, ' + NUM + r'| \+ ' + SR + r'\.u32)?, ' + SF + r'\.f64\);')
S_ST2 = re.compile(r'^\tBANJO_HOT_STORE_D_F32X2BE\(' + SR + r'\.u32, ' + NUM + r', ' + SF + r'\.f64, ' + SF + r'\.f64\);')
S_SB = re.compile(r'^\tBANJO_HOT_STORE_(?:D_)?U32(_C)?\(' + SR + r'\.u32(?:, ' + NUM + r'| \+ ' + SR + r'\.u32)?, temp\.u32\);')
S_LI = re.compile(r'^\t' + SR + r'\.u64 = REX_LOAD_(?:D_)?U(32|64)' + ADR + r';')
S_SI = re.compile(r'^\tBANJO_HOT_STORE_(?:D_)?U(32|64)(_C)?\(' + SR + r'\.u32(?:, ' + NUM + r'| \+ ' + SR + r'\.u32)?, ' + SR + r'\.u(32|64)\);')
S_CARD = re.compile(r'^\tREX_CARD\(\(u32\)\(' + SR + r'\.u32\) \+ \(u32\)\(' + NUM + r'\)\);')
ANYLD = re.compile(r'REX_LOAD_(D_)?(U8|U16|U32|U64|F32|F64)\w*\(')
NEUTRAL = re.compile(r'^\t(?:if \(s\.Stopped\(\)\) return;|s\.Hit\(\d+\);|REX_FLUSH_KNOWN_OFF\(\);|ctx\.fpscr\.\w+\(\);|REX_PF_\w+\([^;]*\);|REX_PREFETCH\w*\([^;]*\);|//.*|;)?\s*(?://.*)?$')
class Node: __slots__ = ('k', 'a', 'i', 'r', 'adr', 'uses', 'out', 'at')
class Hist(dict):
    """register -> value, with every change noted (line, register, value)"""
    def __init__(s): s.h = []; s.at = -1
    def __setitem__(s, r, v): s.h.append((s.at, r, v)); dict.__setitem__(s, r, v)
def one(rx, t):
    """rx over the whole line: a line with a further statement on it (a hand-over that idea 500 put behind a store) is none of these forms, or the statement would go with it"""
    m = rx.match(t); return m if m and not t[m.end():].strip() else None
def slp_scan(L, y, st0, live_out):
    """the float values, stores and memory events of a straight stretch"""
    N = []; cur = Hist(); bits = {}; ci = {}; tb = None; ST = []; EV = []; lin = Lin(st0)
    def node(k, a, i, r, adr=None, at=None):
        n = Node(); n.k = k; n.a = a; n.i = i; n.r = r; n.adr = adr; n.uses = []; n.out = False; n.at = at; N.append(n)
        for x in a: x[1].uses.append(n)
        return n
    def val(r, i):
        if r not in cur: cur[r] = node('in', [], y.a - 1, r)
        return cur[r]
    def adr(m, k):
        a = lin.get(m.group(k))
        if m.group(k + 1) is not None: return lin.add(a, ({}, int(m.group(k + 1), 0) & 0xFFFFFFFF)), (m.group(k), int(m.group(k + 1), 0))
        if m.group(k + 2) is not None: return lin.add(a, lin.get(m.group(k + 2))), (m.group(k), m.group(k + 2))
        return a, (m.group(k), 0)
    for i in range(y.a, y.b):
        l = L[i]; t = strip_cmt(l).rstrip('\r'); cur.at = i
        if LABEL.match(l): continue
        r, f, w = rw(l); si = one(S_SI, t); vi = si.group(6) if si and t.count(si.group(6) + '.') == 1 else None
        for x in r:
            if x in ci and x != vi: ci[x].uses.append(('line', i))
        if NEUTRAL.match(l): continue
        m = one(S_LI, t)
        if m:
            sz = int(m.group(2)) // 8; a, at = adr(m, 3); EV.append((i, 'R', a, sz)); lin.step(l); ci[m.group(1)] = node('w%d' % sz, [], i, m.group(1), a, at); continue
        if si and vi in ci and si.group(1) == si.group(7) and ci[vi].k == 'w%d' % (int(si.group(1)) // 8):
            sz = int(si.group(1)) // 8; a, at = adr(si, 3); v = ci[vi]; q = (i, a, at, v, 'w%d' % sz, bool(si.group(2)), 0); ST.append(q); v.uses.append(q); EV.append((i, 'W', a, sz))
            if si.group(2): EV.append((i, 'C', a, 4))
            continue
        if vi in ci: ci[vi].uses.append(('line', i))
        for x in w: ci.pop(x, None)
        m = one(S_LD, t)
        if m: a, at = adr(m, 2); EV.append((i, 'R', a, 4)); cur[m.group(1)] = node('ld', [], i, m.group(1), a, at); continue
        m = one(S_LB, t)
        if m: a, at = adr(m, 2); EV.append((i, 'R', a, 4)); bits[m.group(1)] = node('bits', [], i, m.group(1), a, at); continue
        m = one(S_XL, t)
        if m and m.group(2) in bits: b = bits[m.group(2)]; cur[m.group(1)] = node('xl', [('', b)], i, m.group(1), b.adr, b.at); continue
        m = one(S_QB, t)
        if m and m.group(1) in bits: tb = bits[m.group(1)]; continue
        m = one(S_BIN, t)
        if m: A = [('', val(m.group(3), i)), ('', val(m.group(4), i))]; cur[m.group(1)] = node(m.group(2), A, i, m.group(1)); continue
        m = one(S_FMA, t)
        if m: A = [('', val(m.group(3), i)), ('', val(m.group(4), i)), ('', val(m.group(6), i))]; cur[m.group(1)] = node(('N' if m.group(2) else '') + 'FMA' + ('-' if m.group(5) else '+'), A, i, m.group(1)); continue
        m = one(S_MOV, t)
        if m: v = val(m.group(2), i); cur[m.group(1)] = v; continue
        m = one(S_NEG, t)
        if m: cur[m.group(1)] = node('NEG', [('', val(m.group(2), i))], i, m.group(1)); continue
        m = one(S_ST, t)
        if m:
            a, at = adr(m, 2); v = val(m.group(5), i); s = (i, a, at, v, 'f', bool(m.group(1)), 0); ST.append(s); v.uses.append(s); EV.append((i, 'W', a, 4))
            if m.group(1): EV.append((i, 'C', a, 4))
            continue
        m = one(S_ST2, t)
        if m:
            a = lin.add(lin.get(m.group(1)), ({}, int(m.group(2), 0) & 0xFFFFFFFF))
            for q in (0, 1): v = val(m.group(3 + q), i); s = (i, lin.add(a, ({}, 4 * q)), (m.group(1), int(m.group(2), 0) + 4 * q), v, 'f', False, 1 + q); ST.append(s); v.uses.append(s)
            EV.append((i, 'W', a, 8)); continue
        m = one(S_SB, t)
        if m and tb is not None:
            a, at = adr(m, 2); s = (i, a, at, tb, 'b', bool(m.group(1)), 0); ST.append(s); tb.uses.append(s); EV.append((i, 'W', a, 4))
            if m.group(1): EV.append((i, 'C', a, 4))
            continue
        m = one(S_CARD, t)
        if m: EV.append((i, 'C', None, 0)); continue
        # anything else
        for x in r:
            if x in cur: cur[x].uses.append(('line', i))
            elif re.fullmatch(SF, x): val(x, i).uses.append(('line', i))
            if x in bits: bits[x].uses.append(('line', i))
            if x == 'temp' and tb is not None: tb.uses.append(('line', i))
        if 'temp' in w: tb = None
        for x in w:
            if re.fullmatch(SF, x): cur[x] = node('other', [], i, x)
            bits.pop(x, None)
        if MEMW.search(t): EV.append((i, 'X', None, 0))
        else:
            for m in ANYLD.finditer(t):
                q = re.match(r'REX_LOAD_D_[UF](\d+)\(' + SR + r'\.u32, ' + NUM + r'\)', t[m.start():])
                EV.append((i, 'R', lin.add(lin.get(q.group(2)), ({}, int(q.group(3), 0) & 0xFFFFFFFF)), int(q.group(1)) // 8) if q else (i, 'R', None, 0))
            if 'REX_RAW_ADDR' in t or 'REX_LOOP_BARRIER' in t: EV.append((i, 'X' if 'BARRIER' in t else 'R', None, 0))
        lin.step(l)
    for r, v in cur.items():
        if r in live_out: v.out = True
    for r, v in ci.items():
        if r in live_out: v.out = True
    for r, v in bits.items():
        if r in live_out: v.out = True
    lin.cur = cur
    return N, ST, EV, lin
def slp_groups(ST, w):
    """stores of w neighbouring words, in address order"""
    out = []; used = set()
    for s in ST:
        if id(s) in used: continue
        g = [s]
        for q in range(1, w):
            c = [x for x in ST if id(x) not in used and x[4] == s[4] and dist(s[1], x[1]) == (8 if s[4] == 'w8' else 4) * q]
            if not c: break
            g.append(c[0])
        if len(g) == w: out.append(g); used |= {id(x) for x in g}
    return out
def slp_loads(g):
    return all(x.k == g[0].k for x in g) and g[0].k in ('ld', 'xl', 'bits', 'w4', 'w8') and all(dist(g[0].adr, x.adr) == (8 if g[0].k == 'w8' else 4) * q for q, x in enumerate(g))
def slp_tree(g, depth=0):
    """(form, children) of a group of equal values: 'V' loads, 'S' one value for all lanes, op, 'G' gathered"""
    if slp_loads(g): return ('V', g, [])
    if all(x is g[0] for x in g): return ('S', g, [])
    k = g[0].k
    if depth < 12 and k in ('MUL', 'ADD', 'SUB', 'DIV', 'FMA+', 'FMA-', 'NFMA+', 'NFMA-', 'NEG') and all(x.k == k for x in g) and len({id(x) for x in g}) == len(g):
        return (k, g, [slp_tree([x.a[j][1] for x in g], depth + 1) for j in range(len(g[0].a))])
    return ('G', g, [])
def slp_states(L, B):
    """what the integer registers are at each block's start: sums of symbols; one-block loops with their steps as multiples of the turn count"""
    out = [None] * len(B); inn = [None] * len(B); tc = [0]
    def run(y, st):
        q = Lin(st); q.n = 0
        for i in range(y.a, y.b): q.step(L[i])
        return q.v
    for k, y in enumerate(B):
        P = [p for p in y.pred if p != k]
        if k == 0: st = {}
        elif not P or any(out[p] is None for p in P): st = {}
        else:
            st = dict(out[P[0]])
            for p in P[1:]: st = {r: v for r, v in st.items() if out[p].get(r) == v}
        if k in y.succ and st:
            for r in [x for x in {x for i in range(y.a, y.b) for x in rw(L[i])[2]} if re.fullmatch(r'(?:l_|ll_)?r\d+', x)]:
                if r not in st: tc[0] += 1; st[r] = ({'%s!%d' % (r, tc[0]): 1}, 0)
            e = run(y, st); tc[0] += 1; K = 'turn!%d' % tc[0]; s2 = {}; stepc = {}
            for r, v in st.items():
                d = dist(v, e[r]) if r in e else None
                if d is None: tc[0] += 1; s2[r] = ({'%s!%d' % (r, tc[0]): 1}, 0)
                else: s2[r] = v if d == 0 else Lin.add(v, ({K: d & 0xFFFFFFFF}, 0)); stepc[r] = d
            e2 = run(y, s2)
            if any(r not in e2 or dist(s2[r], e2[r]) != d for r, d in stepc.items()): s2 = {}
            st = s2
        inn[k] = st; out[k] = run(y, st)
    return inn
def far(a, n, b, m):
    """[a, a + n) and [b, b + m) are known to be apart"""
    d = dist(a, b) if a is not None and b is not None else None
    return d is not None and (d >= n or -d >= m)
SLPH = '''
// batch 10, idea 1810: neighbouring equal float operations as lanes (tools-made: ideas_Y.py)
#if defined(__aarch64__)
#define REX_SL4_LOAD(p) vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8((const uint8_t*)(p))))
#define REX_SL4_STORE(p, v) vst1q_u8((uint8_t*)(p), vrev32q_u8(vreinterpretq_u8_f32(v)))
#define REX_SL2_LOAD(p) vreinterpret_f32_u8(vrev32_u8(vld1_u8((const uint8_t*)(p))))
#define REX_SL2_STORE(p, v) vst1_u8((uint8_t*)(p), vrev32_u8(vreinterpret_u8_f32(v)))
#endif
'''
OPS = {'MUL': 'vmul%s_f32(%s, %s)', 'ADD': 'vadd%s_f32(%s, %s)', 'SUB': 'vsub%s_f32(%s, %s)', 'DIV': 'vdiv%s_f32(%s, %s)', 'NEG': 'vneg%s_f32(%s)'}
def slp_fn(widths, forms):
    def fn(L, a, b, nm, par):
        if not any('STORE_' in L[i] for i in range(a, b)): return 0
        B = blocks(L, a, b, par)[0]; k = 0
        def busy(y): return sum(1 for i in range(y.a, y.b) if 'F32' in L[i] and 'STORE' in L[i] or 'STORE_' in L[i] and re.search(r'\.u(32|64)\);', L[i])) >= 2 or any('F32X2BE' in L[i] for i in range(y.a, y.b))
        if not any(busy(y) for y in B): return 0
        inn = slp_states(L, B); liveness(L, B, par); decl = []; have = {}; after = {}; repl = {}; before = {}
        first = max((int(x) for x in re.findall(r'\brex_sl(\d+)_', '\n'.join(L[a:b]))), default=-1) + 1      # (1811 finds the names of 1810 in the same function: it goes on behind them)
        for bi, y in enumerate(B):
            if not busy(y): continue
            N, ST, EV, lin = slp_scan(L, y, inn[bi], y.live_out); left = ST
            for w in widths:
                used = set()
                for g in slp_groups([x for x in left if x[4] != 'w8'], w) + (slp_groups([x for x in left if x[4] == 'w8'], 2) if w == 4 else []):
                    es = 8 if g[0][4] == 'w8' else 4; nl = len(g); Q = 'q' if es * nl == 16 else ''; VT = 'float32x%d_t' % (es * nl // 4)
                    t = slp_tree([x[3] for x in g])
                    if not forms(w, t): continue
                    nodes = []; leaves = []; bad = [False]
                    def walk(t):
                        if t[0] == 'V' or t[0] == 'S': leaves.append(t); return
                        if t[0] == 'G': bad[0] = True; return
                        nodes.extend(t[1])
                        for c in t[2]: walk(c)
                    walk(t)
                    if bad[0] or t[0] == 'S': continue
                    raw = t[0] == 'V'; G4 = {id(x) for x in g}; NI = {id(x) for x in nodes}
                    if raw and t[1][0].k == 'xl': continue
                    if raw and es * nl == 8 and any(x.out or any(id(u) not in G4 for u in x.uses) for x in t[1]): continue  # the scalar loads stay: nothing won by the pair
                    if raw and t[1][0].k == 'ld' and g[0][4] != 'f': continue
                    if any(l[0] == 'V' and l[1][0].k != 'ld' for l in leaves) and not raw: continue
                    if len({x[0] for x in g}) != len(g) and any(x[6] for x in g):
                        ln = {}
                        for x in g: ln.setdefault(x[0], []).append(x)
                        if any(len(v) != 2 for i, v in ln.items() if v[0][6]): continue
                    elif any(x[6] for x in g): continue
                    if any(not (id(u) in G4 or isinstance(u, Node) and id(u) in NI) for x in nodes for u in x.uses): continue
                    fst, lst = min(x[0] for x in g), max(x[0] for x in g); own = {x[0] for x in g}; ok = True
                    for (i, kind, ad, n) in EV:
                        if not fst < i < lst or i in own: continue
                        if kind in 'XC': ok = False
                        elif any(x[0] < i and not far(x[1], es, ad, n) for x in g): ok = False
                    for l in leaves:
                        if l[0] != 'V': continue
                        p0, p1 = min(x.i for x in l[1]), max(x.i for x in l[1])
                        for (i, kind, ad, n) in EV:
                            if p0 < i < p1 and (kind == 'X' or kind == 'W' and any(x.i < i and not far(x.adr, es, ad, n) for x in l[1])): ok = False
                        if p1 >= lst: ok = False
                    if not ok: continue
                    def host(at, q):
                        return 'REX_ADDR_D(%s.u32, %d)' % (at[0], at[1] - es * q) if isinstance(at[1], int) else 'REX_RAW_ADDR(%s.u32 + %s.u32 - %du)' % (at[0], at[1], es * q)
                    def leaf(l):
                        key = (bi, raw, l[0], tuple(id(x) for x in l[1]))
                        if key in have: return have[key]
                        v = 'rex_sl%d_' % (first + len(decl))
                        if l[0] == 'V':
                            q = max(range(nl), key=lambda j: l[1][j].i); x = l[1][q]
                            decl.append('%s %s;' % (VT, v)); before.setdefault(x.i, []).append('\t%s = %s;  // batch 10, idea 1810' % (v, ('vreinterpret%s_f32_u8(vld1%s_u8((const uint8_t*)%s))' % (Q, Q, host(x.at, q))) if raw else 'REX_SL%d_LOAD(%s)' % (w, host(x.at, q))))
                            have[key] = v; return v
                        x = l[1][0]; decl.append('float %s;' % v); (after if x.i >= y.a else before).setdefault(x.i if x.i >= y.a else y.a, []).append('\t%s = float(%s.f64);  // batch 10, idea 1810' % (v, x.r)); have[key] = 'vdup%s_n_f32(%s)' % (Q, v); return have[key]
                    body = []
                    def emit(t):
                        if t[0] in 'VS': return leaf(t)
                        A = [emit(c) for c in t[2]]
                        if t[0] in OPS: e = OPS[t[0]] % tuple([Q] + A)
                        else:
                            f = t[0]; neg = f.startswith('N'); e = 'vfma%s_f32(%s, %s, %s)' % (Q, 'vneg%s_f32(%s)' % (Q, A[2]) if f.endswith('-') else A[2], A[0], A[1])
                            if neg: e = 'vneg%s_f32(%s)' % (Q, e)
                        v = 'rex_sm%d_' % len(body); body.append('const %s %s = %s; ' % (VT, v, e))
                        for q, x in enumerate(t[1]):
                            if x.out: body.append('%s.f64 = double(vget%s_lane_f32(%s, %d)); ' % (x.r, Q, v, q)) if lin.cur.get(x.r) is x else None
                        return v
                    v = emit(t); last = [x for x in g if x[0] == lst]; x = min(last, key=lambda x: x[2][1] if isinstance(x[2][1], int) else 0); q = [id(z) for z in g].index(id(x)); at = x[2]
                    ea = '(u32)(%s.u32) + (u32)(%d)' % (at[0], at[1] - es * q) if isinstance(at[1], int) else '(u32)(%s.u32 + %s.u32 - %du)' % (at[0], at[1], es * q)
                    st = ('vst1%s_u8((uint8_t*)%s, vreinterpret%s_u8_f32(%s))' % (Q, host(at, q), Q, v)) if raw else 'REX_SL%d_STORE(%s, %s)' % (w, host(at, q), v)
                    card = ' REX_CARD(%s);' % ea if any(x[5] for x in g) else ''
                    for x in g: repl[x[0]] = '\t;  // batch 10, idea 1810: in the vector store below'
                    repl[lst] = '\t{ %sif (s.Note(%s, %d)) %s;%s }  // batch 10, idea 1810: %d stores' % (''.join(body), ea, es * nl, st, card, nl)
                    used |= G4; k += 1
                left = [x for x in left if id(x) not in used]
        if k:
            for i, v in before.items(): L[i] = '\n'.join(([L[i]] if LABEL.match(L[i]) else []) + v + ([] if LABEL.match(L[i]) else [L[i]]))
            for i, t in repl.items(): L[i] = t
            for i, v in after.items(): L[i] += '\n' + '\n'.join(v)
            L[a] = '\t' + ' '.join(decl) + '  // batch 10, idea 1810\n' + L[a]
        return k
    return fn
@idea
def i1810_four_floats_at_once(root):
    """Four stfs to neighbouring words whose values are made by the same single-precision operations (fmuls, fadds, fsubs, fdivs, fmadds and kin) of four neighbouring lfs or of one value for all: one load, one
    reversal, one operation a step, one reversal, one store. The lanes compute as the scalar instructions do (same FPCR: flush, rounding, NaN handling lane by lane). Addresses are followed as sums
    through the function, the steps of a one-block loop as multiples of its turns; nothing between the loads (stores) may write (read or write) those words or be unknown; the group's card stands behind it."""
    each(root, slp_fn((4,), lambda w, t: t[0] != 'V'), 'i1810_four_floats_at_once', r'F32BE'); pch_add(root, 'idea 1810', SLPH.strip().split('\n'))
@idea
def i1811_neighbouring_words_copied_at_once(root):
    """Four or two neighbouring singles or words (two doublewords) copied by lfs / stfs, lwz / stw, ld / std in a straight stretch: one 16 or 8 byte load and one store of the bytes as they lie in memory, no swaps. The addresses as in 1810; the register's
    own value (the last lfs into it) stays where it is read later. Words, doublewords and singles moved as bits only (05:15: rows that go through a double are left out, there the plain text keeps a signalling NaN
    and a denormal only by the compiler's folding). NEEDS REX_NX_SNAN_PASS: without it QuietSingleBits quiets a signalling NaN at the old stores and the rule must stay off."""
    each(root, slp_fn((4, 2), lambda w, t: t[0] == 'V' and t[1][0].k != 'ld'), 'i1811_neighbouring_words_copied_at_once', r'STORE_'); pch_add(root, 'idea 1810', SLPH.strip().split('\n'))
SLP2H = '''
// batch 10, idea 1813: four equal single operations as one, the lanes shuffled (tools-made: ideas_Y.py)
#if defined(__aarch64__)
#define REX_SP_LOAD(p) vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8((const uint8_t*)(p))))
#define REX_SP_STORE(p, v) vst1q_u8((uint8_t*)(p), vrev32q_u8(vreinterpretq_u8_f32(v)))
template <int A, int B, int C, int D> [[gnu::always_inline]] static inline uint32x4_t RexSpSigns() noexcept { return uint32x4_t{A ? 0x80000000u : 0u, B ? 0x80000000u : 0u, C ? 0x80000000u : 0u, D ? 0x80000000u : 0u}; }
[[gnu::always_inline]] static inline float32x4_t RexSpXor(float32x4_t v, uint32x4_t m) noexcept { return vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(v), m)); }
#if defined(REX_FNMADD_SIGN_EXACT)
[[gnu::always_inline]] static inline float32x4_t RexSpNegate(float32x4_t v, uint32x4_t m) noexcept { asm("" : "+w"(v)); return RexSpXor(v, vandq_u32(m, vceqq_f32(v, v))); }
#else
[[gnu::always_inline]] static inline float32x4_t RexSpNegate(float32x4_t v, uint32x4_t m) noexcept { return RexSpXor(v, m); }
#endif
#endif
'''
class Pack:
    """packs of four nodes: how each is made, once"""
    def __init__(s, nodes):
        s.memo = {}; s.code = []; s.where = {}; s.win = {}; s.ops = 0; s.loads = {}; s.inn = {}
        by = {}
        for x in nodes:
            if x.k in ('ld', 'xl') and x.adr is not None: by.setdefault(frozenset(x.adr[0].items()), []).append(x)
        for sym, X in by.items():
            O = {}
            for x in X: O.setdefault(x.adr[1], x)
            left = sorted(O)
            sg = lambda v: v - (1 << 32) if v >> 31 else v
            left.sort(key=sg); used = set()
            for o in left:
                if o in used: continue
                R = [(o + 4 * q) & 0xFFFFFFFF for q in range(4)]
                if all(r in O and r not in used for r in R):
                    w = (sym, o); used |= set(R)
                    for q, r in enumerate(R): s.win[(sym, r)] = (w, q)
                    s.loads[w] = [O[r] for r in R]
    def new(s, e, n=1):
        v = 'rex_sp%d_' % len(s.code); s.code.append((v, e)); s.ops += n; return v
    def leaf(s, t):
        W = []
        for x in t:
            if x.k not in ('ld', 'xl') or x.adr is None: return None
            w = s.win.get((frozenset(x.adr[0].items()), x.adr[1]))
            if w is None: return None
            W.append(w)
        U = []
        for w, q in W:
            if w not in U: U.append(w)
        if len(U) > 2: return None
        V = [s.row(w) for w in U]; ix = [U.index(w) * 4 + q for w, q in W]
        if ix == [0, 1, 2, 3]: return V[0]
        return s.new('__builtin_shufflevector(%s, %s, %s)' % (V[0], V[-1], ', '.join(map(str, ix))), 1 if len(U) == 1 else 2)
    def row(s, w):
        if w not in s.inn: s.inn[w] = 'rex_sr%d_' % len(s.inn); s.ops += 2
        return s.inn[w]
    def mask(s, m):
        return 'RexSpSigns<%d, %d, %d, %d>()' % tuple(m)
    def pack(s, t, depth=0):
        key = tuple(id(x) for x in t)
        if key in s.memo: return s.memo[key]
        s.memo[key] = None  # (cycles can not be)
        r = s.make(t, depth); s.memo[key] = r
        if r and t[0].k not in ('ld', 'xl'):
            for q, x in enumerate(t): s.where.setdefault(id(x), (x, r, q))
        return r
    def make(s, t, depth):
        if depth > 14: return None
        if all(x.k in ('ld', 'xl') for x in t): return s.leaf(t)
        K = [x.k for x in t]
        if all(k in ('FMA+', 'FMA-', 'NFMA+', 'NFMA-') for k in K):
            A = [s.pack([x.a[j][1] for x in t], depth + 1) for j in range(3)]
            if None in A: return None
            m = [k.endswith('-') for k in K]; c = A[2]
            if all(m): c = 'vnegq_f32(%s)' % c; s.ops += 1
            elif any(m): c = 'RexSpXor(%s, %s)' % (c, s.mask(m)); s.ops += 1
            v = s.new('vfmaq_f32(%s, %s, %s)' % (c, A[0], A[1])); n = [k.startswith('N') for k in K]
            return s.new('RexSpNegate(%s, %s)' % (v, s.mask(n))) if any(n) else v
        if len(set(K)) == 1 and K[0] in ('MUL', 'ADD', 'SUB', 'DIV', 'NEG'):
            A = [s.pack([x.a[j][1] for x in t], depth + 1) for j in range(len(t[0].a))]
            if None in A: return None
            return s.new(OPS[K[0]] % tuple(['q'] + A))
        return None
def slp_shuffled(L, a, b, nm, par, stat=None):
    if sum(1 for i in range(a, b) if 'F32' in L[i] and 'STORE' in L[i]) < 6: return 0
    B = blocks(L, a, b, par)[0]
    if not any(sum(2 if 'X2BE' in L[i] else 1 for i in range(y.a, y.b) if 'STORE' in L[i] and 'F32' in L[i]) >= 8 for y in B): return 0
    inn = slp_states(L, B); liveness(L, B, par); k = 0; decl = []; before = {}; repl = {}
    for bi, y in enumerate(B):
        if sum(2 if 'X2BE' in L[i] else 1 for i in range(y.a, y.b) if 'STORE' in L[i] and 'F32' in L[i]) < 8: continue
        N, ST, EV, lin = slp_scan(L, y, inn[bi], y.live_out); ST = [x for x in ST if x[4] == 'f']
        G = slp_groups(ST, 4); obj = {}
        for g in G: obj.setdefault(frozenset(g[0][1][0].items()), []).append(g)
        for sym, R in obj.items():
            R.sort(key=lambda g: g[0][1][1] - (1 << 32) if g[0][1][1] >> 31 else g[0][1][1])
            for z in range(0, len(R), 4):
                Q = R[z:z + 4]
                if len(Q) < 2: continue
                S = [x for g in Q for x in g]; ids = {id(x) for x in S}; best = None
                for form in ('rows', 'columns'):
                    if form == 'columns' and len(Q) != 4: continue
                    P = Pack(N); seeds = Q if form == 'rows' else [[g[j] for g in Q] for j in range(4)]
                    r = [P.pack([x[3] for x in g]) for g in seeds]
                    if None in r: continue
                    if any(all(x[3].k in ('ld', 'xl') for x in g) for g in seeds): continue
                    ops = P.ops + (8 if form == 'columns' else 0) + 2 * len(Q)
                    if best is None or ops < best[0]: best = (ops, form, P, r)
                if best is None: continue
                ops, form, P, r = best
                # what the scalar code spends on it: values no one else reads
                NI = {i for i in P.where}; dead = 0; fst, lst = min(x[0] for x in S), max(x[0] for x in S)
                def late(u): return (u.i if isinstance(u, Node) else u[1] if u[0] == 'line' else u[0]) > lst
                val = {}
                for i, r_, x in lin.cur.h:
                    if i <= lst: val[r_] = x
                need = {}; gone = set()
                for i in range(lst + 1, y.b):
                    rd_, fw_, aw_ = rw(L[i])
                    for r_ in rd_:
                        if r_ not in gone and r_ in val: need[r_] = val[r_]
                    gone |= fw_
                for r_, x in val.items():
                    if r_ not in gone and r_ in y.live_out: need[r_] = x
                keep = {id(x) for x in P.where and [w[0] for w in P.where.values()] if any(not (id(u) in ids or isinstance(u, Node) and id(u) in NI or late(u)) for u in x.uses)}
                dead = len(P.where) - len(keep) - sum(1 for x in need.values() if id(x) in P.where)
                used_ld = {id(x) for w in P.inn for x in P.loads[w]}
                deadl = sum(1 for w in P.inn for x in P.loads[w] if not x.out and all(isinstance(u, Node) and id(u) in NI for u in x.uses) and not any(x is z for z in need.values()))
                gain = dead + 2 * deadl + 2 * len(S)
                if ops * 1.25 > gain: continue
                # pairs of the generator whole, one stretch of memory events
                ln = {}
                for x in S: ln.setdefault(x[0], []).append(x)
                if any(len(v) != 2 for v in ln.values() if v[0][6]): continue
                ok = True
                for (i, kind, ad, n) in EV:
                    if fst < i < lst and i not in ln and (kind in 'XC' or any(x[0] < i and not far(x[1], 4, ad, n) for x in S)): ok = False
                for w in P.inn:
                    X = P.loads[w]; p0, p1 = min(x.i for x in X), max(x.i for x in X)
                    if p1 >= lst: ok = False
                    for (i, kind, ad, n) in EV:
                        if p0 < i < p1 and (kind == 'X' or kind == 'W' and any(x.i < i and not far(x.adr, 4, ad, n) for x in X)): ok = False
                if not ok: continue
                T = 'k%d_' % k
                def host(at, q): return 'REX_ADDR_D(%s.u32, %d)' % (at[0], at[1] - 4 * q) if isinstance(at[1], int) else 'REX_RAW_ADDR(%s.u32 + %s.u32 - %du)' % (at[0], at[1], 4 * q)
                sub = lambda e: re.sub(r'\brex_s([pr])(\d+)_', lambda m: 'rex_s%s%s%s' % (m.group(1), T, m.group(2)), e)
                for w, v in P.inn.items():
                    X = P.loads[w]; q = max(range(4), key=lambda j: X[j].i); decl.append('float32x4_t %s;' % sub(v))
                    before.setdefault(X[q].i, []).append('\t%s = REX_SP_LOAD(%s);  // batch 10, idea 1813' % (sub(v), host(X[q].at, q)))
                out = ['\t{  // batch 10, idea 1813: %d stfs, %s, %d operations for %d' % (len(S), form, ops, gain)]
                for v, e in P.code: out.append('\tconst float32x4_t %s = %s;' % (sub(v), sub(e)))
                for r_, x in sorted(need.items()):
                    if id(x) in P.where: out.append('\t%s.f64 = double(vgetq_lane_f32(%s, %d));' % (r_, sub(P.where[id(x)][1]), P.where[id(x)][2]))
                rows = [sub(v) for v in r]
                if form == 'columns':
                    out.append('\tconst float32x4_t rex_sz0_ = vzip1q_f32(%s, %s), rex_sz1_ = vzip2q_f32(%s, %s), rex_sz2_ = vzip1q_f32(%s, %s), rex_sz3_ = vzip2q_f32(%s, %s);' % (rows[0], rows[1], rows[0], rows[1], rows[2], rows[3], rows[2], rows[3]))
                    Z = lambda n, a, b: 'vreinterpretq_f32_f64(vzip%dq_f64(vreinterpretq_f64_f32(%s), vreinterpretq_f64_f32(%s)))' % (n, a, b)
                    rows = [Z(1, 'rex_sz0_', 'rex_sz2_'), Z(2, 'rex_sz0_', 'rex_sz2_'), Z(1, 'rex_sz1_', 'rex_sz3_'), Z(2, 'rex_sz1_', 'rex_sz3_')]
                for g, v in zip(Q, rows):
                    x = max(g, key=lambda x: x[0]); q = [id(z) for z in g].index(id(x)); at = x[2]
                    # the address is said at the last store's line: its register must be the same there
                    if isinstance(at[1], int): ea = '(u32)(%s.u32) + (u32)(%d)' % (at[0], at[1] - 4 * q)
                    else: ea = '(u32)(%s.u32 + %s.u32 - %du)' % (at[0], at[1], 4 * q)
                    out.append('\tif (s.Note(%s, 16)) REX_SP_STORE(%s, %s);%s' % (ea, host(at, q), v, ' REX_CARD(%s);' % ea if any(z[5] for z in g) else ''))
                    if any(at[0] in rw(L[i])[2] or not isinstance(at[1], int) and at[1] in rw(L[i])[2] for i in range(x[0], lst + 1)): ok = False
                if not ok: continue
                out.append('\t}')
                for i in ln: repl[i] = '\t;  // batch 10, idea 1813: in the vector stores below'
                repl[lst] = '\n'.join(out); k += 1
                if stat is not None: stat.append((nm, lst + 1, form, len(S), ops, gain))
    if k:
        for i, t in repl.items(): L[i] = t
        for i, v in before.items(): L[i] = '\n'.join(v) + '\n' + L[i]
        L[a] = '\t' + ' '.join(decl) + '  // batch 10, idea 1813\n' + L[a]
    return k
@idea
def i1813_equal_operations_packed_with_shuffles(root):
    """Scalar float code of matrices (4 x 4 inverse by cofactors, products): eight or more stfs into rows of four words, whose values are trees of the same single operations over lfs of whole rows, but
    not in lane order. Four values at a time are computed as one vector: the leaves are shuffles of the loaded rows, a value that stands in several lanes is computed in each, differing signs are bit masks,
    columns are turned into rows before the store. Taken where the vector form is a fifth shorter. Every lane runs the scalar instruction with its operands in their order under the same FPCR; nothing
    between the loads (stores) may write (read or write) those words; the last value of a register read later is taken out of its lane."""
    each(root, slp_shuffled, 'i1813_equal_operations_packed_with_shuffles', r'F32BE'); pch_add(root, 'idea 1813', SLP2H.strip().split('\n'))
def shape_of(x, memo, d=0):
    """the form of a value's tree, signs left out; None: something in it can not be packed"""
    if id(x) in memo: return memo[id(x)]
    r = None
    if x.k in ('ld', 'xl'): r = 'L'
    elif d < 14 and x.k in ('FMA+', 'FMA-', 'NFMA+', 'NFMA-', 'MUL', 'ADD', 'SUB', 'DIV', 'NEG'):
        c = [shape_of(a[1], memo, d + 1) for a in x.a]
        if None not in c: r = '%s(%s)' % ('FMA' if 'FMA' in x.k else x.k, ','.join(c))
    memo[id(x)] = r; return r
def slp_values(L, a, b, nm, par, stat=None):
    import itertools
    if sum(1 for i in range(a, b) if 'REX_FM' in L[i]) < 8: return 0
    B = blocks(L, a, b, par)[0]
    def busy(y): return sum(1 for i in range(y.a, y.b) if 'REX_FM' in L[i]) >= 8
    if not any(busy(y) for y in B): return 0
    inn = slp_states(L, B); liveness(L, B, par); k = 0; decl = []; before = {}; repl = {}
    for bi, y in enumerate(B):
        if not busy(y): continue
        N, ST, EV, lin = slp_scan(L, y, inn[bi], y.live_out); memo = {}; by = {}; done = set()
        for x in N:
            s = shape_of(x, memo)
            if s and s != 'L' and s.count('(') >= 2: by.setdefault(s, []).append(x)
        for s in sorted(by, key=len, reverse=True):
            X = [x for x in by[s] if id(x) not in done]
            if len(X) != 4: continue
            # none of them an operand of another; the last loads stand before the first of them
            best = None
            for t in itertools.permutations(X):
                P = Pack(N); r = P.pack(list(t))
                if r is None: break
                if best is None or P.ops < best[0]: best = (P.ops, list(t), P, r)
            if best is None: continue
            ops, t, P, r = best; NI = set(P.where); top = {id(x) for x in X}
            if any(id(x) in done for x, v, q in P.where.values()): continue
            at = min(x.i for x in X)
            val = {}
            for i, r_, x in lin.cur.h:
                if i < at: val[r_] = x
            pos = lambda u: u.i if isinstance(u, Node) else u[1] if u[0] == 'line' else u[0]
            inner = lambda x: all(isinstance(u, Node) and id(u) in NI for u in x.uses) and not x.out
            free = lambda x: inner(x) or id(x) in NI and val.get(x.r) is x and all(isinstance(u, Node) and id(u) in NI or pos(u) >= at for u in x.uses)
            give = [(x, v, q) for i, (x, v, q) in P.where.items() if i not in top and not inner(x) and free(x)]
            dead = sum(1 for i, (x, v, q) in P.where.items() if i in top or free(x)); deadl = sum(1 for w in P.inn for x in P.loads[w] if free(x)); gain = dead + 2 * deadl - len(give)
            if (ops + 3) * 1.1 > gain: continue
            ok = True
            for w in P.inn:
                Y = P.loads[w]; p0, p1 = min(x.i for x in Y), max(x.i for x in Y)
                if p1 >= at: ok = False
                for (i, kind, ad, n) in EV:
                    if p0 < i < p1 and (kind == 'X' or kind == 'W' and any(x.i < i and not far(x.adr, 4, ad, n) for x in Y)): ok = False
            if not ok or any(x.i in repl for x in X): continue
            T = 'v%d_' % k; sub = lambda e: re.sub(r'\brex_s([pr])(\d+)_', lambda m: 'rex_s%s%s%s' % (m.group(1), T, m.group(2)), e)
            def host(at, q): return 'REX_ADDR_D(%s.u32, %d)' % (at[0], at[1] - 4 * q) if isinstance(at[1], int) else 'REX_RAW_ADDR(%s.u32 + %s.u32 - %du)' % (at[0], at[1], 4 * q)
            for w, v in P.inn.items():
                Y = P.loads[w]; q = max(range(4), key=lambda j: Y[j].i); decl.append('float32x4_t %s;' % sub(v))
                before.setdefault(Y[q].i, []).append('\t%s = REX_SP_LOAD(%s);  // batch 10, idea 1813' % (sub(v), host(Y[q].at, q)))
            decl.append('float32x4_t %s;' % sub('rex_sp9999_')); out = ['\t{  // batch 10, idea 1814: four values, %d operations for %d' % (ops + 3, gain)]
            for v, e in P.code: out.append('\tconst float32x4_t %s = %s;' % (sub(v), sub(e)))
            out += ['\t%s.f64 = double(vgetq_lane_f32(%s, %d));' % (x.r, sub(v), q) for x, v, q in give]; out.append('\t%s = %s;' % (sub('rex_sp9999_'), sub(r))); out.append('\t}')
            before.setdefault(at, []).append('\n'.join(out))
            for q, x in enumerate(t): repl[x.i] = '\t%s.f64 = double(vgetq_lane_f32(%s, %d));  // batch 10, idea 1814' % (x.r, sub('rex_sp9999_'), q)
            done |= NI; k += 1
            if stat is not None: stat.append((nm, at + 1, s, ops, gain))
    if k:
        for i, t in repl.items(): L[i] = t
        for i, v in before.items(): L[i] = '\n'.join(v) + '\n' + L[i]
        L[a] = '\t' + ' '.join(decl) + '  // batch 10, idea 1814\n' + L[a]
    return k
@idea
def i1814_four_equal_values_packed(root):
    """1813's packs for values that are read by other code instead of being stored (the four cofactors of a determinant): four trees of one form over lfs of whole rows are computed as one vector, and
    each value is taken out of its lane where it was computed before."""
    each(root, slp_values, 'i1814_four_equal_values_packed', r'REX_FMADDS_KNOWN'); pch_add(root, 'idea 1813', SLP2H.strip().split('\n'))
_V = r'(?:l_|ll_)?v\d+'; _R = r'(?:l_|ll_)?r\d+'
LVSL29 = re.compile(r'^\tsimde_mm_store_si128\(\(simde__m128i\*\)(%s)\.u8, simde_mm_load_si128\(\(simde__m128i\*\)&VectorShiftTableL\[\(temp\.u32 & 0xF\) \* 16\]\)\);\s*$' % _V)
VPRM = re.compile(r'^\tsimde_mm_store_si128\(\(simde__m128i\*\)(%s)\.u8, (?:rex::ppc::simde_mm_perm_epi8_|REX_VPERM_LT32)\(simde_mm_load_si128\(\(simde__m128i\*\)(%s)\.u8\), simde_mm_load_si128\(\(simde__m128i\*\)(%s)\.u8\), simde_mm_load_si128\(\(simde__m128i\*\)(%s)\.u8\)\)\);\s*$' % (_V, _V, _V, _V))
LVXA = re.compile(r'^\tea = \(([^()]+)\) & ~0xF;\s*$')
LVXL = re.compile(r'^\tsimde_mm_store_si128\(\(simde__m128i\*\)(%s)\.u8, REX_BSWAP128(?:_TWO)?\(simde_mm_load_si128\(\(simde__m128i\*\)REX_RAW_ADDR\(ea\)\)\)\);\s*$' % _V)
ISET = re.compile(r'^\t(%s|temp)\.([us](?:64|32)) = ([^;]*);\s*$' % _R)
CALM = re.compile(r'^\t(?:;|s\.Hit\(\d+\);|if \(s\.Stopped\(\)\) return;|REX_PF_\w+\([^;]*\);|REX_PREFETCH\([^;]*\);|(?:(?:l_|ll_)?(?:r|f|fb)\d+|temp|ea)(?:\.\w+)? = (?!.*(?:STORE|INTERLOCK|sub_|ctx\.|Native))[^;]*;|cr\d\.compare[^;]*;|rex::ppc::CompareAnyMode\([^;]*;|REX_COMPARE_SINGLES\([^;]*;|simde_mm_store_(?:si128|ps)\((?:\(simde__m128i\*\))?(?:l_|ll_)?v\d+\.\w+, (?!.*(?:STORE|sub_))[^;]*;)*\s*$')
UNAD = ['#ifndef REX_LOAD_UNALIGNED_D', '#if defined(__aarch64__) && !defined(_WIN32)  // register + distance, as REX_LOAD_D_U32: one pointer for a row of them',
  '#define REX_LOAD_UNALIGNED_D(r, d) REX_BSWAP128(simde_mm_loadu_si128((const simde__m128i*)REX_ADDR_D(r, d)))', '#else',
  '#define REX_LOAD_UNALIGNED_D(r, d) REX_LOAD_UNALIGNED((u32)(r) + (u32)(d))', '#endif', '#endif']
def isum(e):
    """[(register, +1)], constant of a sum of registers and numbers, or None"""
    R = []; k = 0
    for i, x in enumerate(re.split(r' (?=[+-] )', ' + ' + e.strip() if not e.strip().startswith('-') else ' + ' + e.strip())):
        x = x.strip()
        if not x: continue
        m = re.fullmatch(r'\+ (%s|temp)\.[us](?:64|32)' % _R, x)
        if m: R.append(m.group(1)); continue
        m = re.fullmatch(r'([+-]) (-?\d+)u?', x)
        if not m: return None
        k += int(m.group(2)) * (1 if m.group(1) == '+' else -1)
    return R, k
def mult16(e):
    """is the value a multiple of sixteen by its last operation"""
    e = e.strip(); m = re.fullmatch(r'\(?\(?(?:\(uint32_t\))?\(%s\.u32 << (\d+)\)+' % _R, e)
    if m: return int(m.group(1)) >= 4
    m = re.fullmatch(r'\(?%s\.u(?:32|64) & (0x[0-9A-Fa-f]+)u?(?:ull|ULL)?\)?' % _R, e)
    return bool(m) and int(m.group(1), 16) & 15 == 0
def lvsl_facts(L, a, b, par):
    """before every line: ('L', v, r, c): vector v is lvsl of r + c (mod 16); ('=', x, y, c): x is y + c (mod 16); ('k', r, c): r is c (mod 16)"""
    def tr(i, st):
        l = strip_cmt(L[i]).rstrip()
        if l.startswith('\ts.Hit') or l == '\t;' or LABEL.match(l): return st
        m = LVSL29.match(l)
        if m:
            v = m.group(1); st = frozenset(x for x in st if not (x[0] == 'L' and x[1] == v))
            return st | {('L', v, x[2], x[3]) for x in st if x[0] == '=' and x[1] == 'temp'}
        m = ISET.match(l); W = rw(l)[2]
        if 'temp.' in l and re.search(r'\btemp\.\w+ = ', l): W = W | {'temp'}
        if '_sub_' in l or _ANYCALL.search(l): W = W | set(REG.findall(l))
        if not W: return st
        new = set()
        if m:
            x = m.group(1); q = isum(m.group(3)); K = {t[1]: t[2] for t in st if t[0] == 'k'}
            if q:
                R, k = q; F = [r for r in R if r not in K]; k = (k + sum(K[r] for r in R if r in K)) & 15
                if not F: new.add(('k', x, k))
                elif len(F) == 1:
                    y = F[0]
                    if y != x:
                        new.add(('=', x, y, k)); new |= {('L', t[1], x, (t[3] - k) & 15) for t in st if t[0] == 'L' and t[2] == y}
                        new |= {('=', x, t[2], (t[3] + k) & 15) for t in st if t[0] == '=' and t[1] == y and t[2] != x}
                    else:
                        for t in st:
                            if t[0] == 'L' and t[2] == x: new.add(('L', t[1], x, (t[3] - k) & 15))
                            elif t[0] == '=' and t[1] == x: new.add(('=', x, t[2], (t[3] + k) & 15))
                            elif t[0] == '=' and t[2] == x: new.add(('=', t[1], x, (t[3] - k) & 15))
            elif mult16(m.group(3)): new.add(('k', x, 0))
        return frozenset(t for t in st if not (t[1] in W or t[0] in 'L=' and t[2] in W)) | new
    return lineflow(L, a, b, tr)
def perm_sites(L, y, st, a, consts):
    """in one block: (line of the vperm, line of the first load's ea, line of the later load, address text, the control register, registers of the address at the start of the block, constant, proven)"""
    env = {}; n = [0]; out = []; ld = {}; ep = 0; ea = None
    def val(r):
        if r not in env: env[r] = ((), consts[r]) if r in consts else (((r, 0),), 0)
        return env[r]
    def ev(e):
        q = isum(e)
        if not q: return None
        B = []; k = q[1]
        for r in q[0]: s, c = val(r); B += s; k += c
        return tuple(sorted(B)), k & 0xFFFFFFFF
    for i in range(y.a, y.b):
        l = strip_cmt(L[i]).rstrip()
        if LABEL.match(l): continue
        m = LVXA.match(l)
        if m: v = ev(m.group(1)); ea = (i, v, m.group(1), ep) if v else None; continue
        m = LVXL.match(l)
        if m:
            if ea: ld[('env', i)] = {r: v for r, v in env.items() if v[1] == 0 and r[-1].isdigit() and 'r' in r}
            ld[m.group(1)] = (i,) + ea + (ep,) if ea else None; continue
        m = VPRM.match(l)
        if m:
            d, va, vb, vc = m.groups(); A, B = ld.get(va), ld.get(vb); s = st[i - a]
            if A and B and s is not None and A[2] and B[2] and A[2][0] == B[2][0] and (B[2][1] - A[2][1]) & 0xFFFFFFFF in (15, 16) and A[5] == B[5] and vc not in (va, vb):
                pr = False
                for t in s:
                    if t[0] == 'L' and t[1] == vc:
                        x = ev('%s.u32 + %d' % (t[2], t[3]))
                        if x and x[0] == A[2][0] and (x[1] - A[2][1]) & 15 == 0: pr = True
                j = max(A[0], B[0]); one = ld.get(('env', j))   # the registers whose value plus a constant is the address, at the later load
                out.append((i, A[1], j, A[3], vc, A[2][0], A[2][1], pr, next((r for r, v in one.items() if v[0] == A[2][0] and v[0] and v[1] == 0), None)))
            ld[d] = None; continue
        if not CALM.match(l): ep += 1
        W = rw(l)[2]
        if re.search(r'\btemp\.\w+ = ', l): W = W | {'temp'}
        if '_sub_' in l or _ANYCALL.search(l): W = W | set(REG.findall(l))
        m = ISET.match(l); nv = None
        if m: nv = ev(m.group(3))
        for r in W:
            if r in ld: ld[r] = None
            if r == 'ea': ea = None
            n[0] += 1; env[r] = (((r, n[0]),), 0)
        if m and nv: env[m.group(1)] = nv
    return out
def put_unaligned(L, a, b, S, tag):
    """the names go on behind those the body has: 1822 finds the ones of 1821 in the same function, even in the same loop"""
    D = []; base = max((int(k) for k in re.findall(r'\brex_uav(\d+)', '\n'.join(L[a:b]))), default=-1) + 1
    for k, (i, ja, jb, txt, vc, R, c, pr, one) in enumerate(S, base):
        if one and c < 4096: L[jb] += '\n\trex_uav%d = REX_LOAD_UNALIGNED_D(%s.u32, %d);' % (k, one, c)
        else:
            L[ja] = '\trex_uad%d = %s;  // batch 10, idea %s\n' % (k, txt, tag) + L[ja]
            L[jb] += '\n\trex_uav%d = REX_LOAD_UNALIGNED(rex_uad%d);' % (k, k)
        d, *was = VPRM.match(strip_cmt(L[i]).rstrip()).groups(); was = ' '.join(was)
        L[i] = '\tsimde_mm_store_si128((simde__m128i*)%s.u8, rex_uav%d);  // was a vperm by the lvsl of its address: %s' % (d, k, was); D.append(k)
    if D: L[a] = '\t[[maybe_unused]] u32 %s; simde__m128i %s;  // batch 10, idea %s\n' % (', '.join('rex_uad%d' % k for k in D), ', '.join('rex_uav%d' % k for k in D), tag) + L[a]
def perm_fn(L, a, b, nm, par):
    if not any(VPRM.match(l) for l in L[a:b]): return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return 0
    st = lvsl_facts(L, a, b, par); C, _ = constants(L, B); S = []
    for q, y in enumerate(B): S += [x for x in perm_sites(L, y, st, a, C[q] or {}) if x[7]]
    if S: put_unaligned(L, a, b, S, '1821')
    return len(S)
@idea
def i1821_vperm_by_its_own_lvsl(root):
    """vperm(lvx a, lvx a + 15 or 16, lvsl a) is the sixteen bytes at a: one unaligned load instead of two loads, their byte reversals and a table lookup. The tree knows it where the three stand together or in one form of loop
    (batch 8's 355, 358). Here a whole-function pass follows `this vector is the lvsl of that register + c` and the registers' values mod sixteen through copies, sums, joins and loops; the pair of lvx may stand anywhere in the same block
    with no store between them. Exact: the same bytes, read where the later of the two loads was read; the loaded blocks themselves stay in their registers where somebody reads them."""
    each(root, perm_fn, 'i1821_vperm_by_its_own_lvsl', 'VectorShiftTableL'); pch_add(root, 'idea 1821', UNAD)
def loop_fn(L, a, b, nm, par, cnt):
    """1822 on one body: self-loops of one block with vperms by one control that the loop never writes and that no pass can prove"""
    if not any(VPRM.match(l) for l in L[a:b]): return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return 0
    st = lvsl_facts(L, a, b, par); C, _ = constants(L, B); n = 0; tail = []; D = []
    for q, y in enumerate(B):
        if q not in y.succ or not y.labels or q == 0 or q - 1 not in y.pred or len(y.pred) != 2 or y.term != 'cgoto': continue
        head = y.labels[-1]; hl = next(i for i in range(y.a, y.b) if LABEL.match(L[i]) and LABEL.match(L[i]).group(1) == head)
        if sum(1 for l in L[a:b] for g in GOTO.findall(l) if g in y.labels) != 1 or len(y.labels) != 1: continue
        T = [strip_cmt(L[i]).rstrip() for i in range(hl + 1, y.b)]
        if any(_ANYCALL.search(t) or 'f_sub_' in t or t.startswith('#') for t in T): continue
        S = [x for x in perm_sites(L, y, st, a, C[q] or {}) if not x[7]]; W = set()
        for t in T: W |= rw(t)[2]
        if not S or len({x[4] for x in S}) != 1 or S[0][4] in W: continue
        # the address in the values the registers have at the loop's head, all of them a register of the loop's entry; each turn moves it by a multiple of sixteen
        R = S[0][5]
        if any(x[5] != R or (x[6] - S[0][6]) & 15 for x in S) or not R or any(k for _, k in R): continue
        good = True
        for r, _ in R:
            if r not in W: continue
            w = [t for t in T if r in rw(t)[2]]; m = ISET.match(w[0]) if len(w) == 1 else None; z = isum(m.group(3)) if m else None
            if not z or z[0] != [r] or z[1] & 15: good = False
        if not good: continue
        tag = '%s_%d' % (head, cnt[0]); cnt[0] += 1
        nxt = LABEL.match(L[y.b]) if y.b < b else None
        out = nxt.group(1) if nxt else 'LOCO_' + tag
        slow = ['LOCP_%s:  // 1822: the loop as it was' % tag] + [L[i] for i in range(hl + 1, y.b)] + ['\tgoto %s;' % out]
        slow[-2] = re.sub(r'\bgoto %s;' % head, 'goto LOCP_%s;' % tag, slow[-2]); tail += slow
        if not nxt: L[y.b - 1] += '\nLOCO_%s:' % tag
        addr = ' + '.join('%s.u32' % r for r, _ in R) + ' + %du' % (S[0][6] & 15)
        L[hl] = '\tif (!RexIsLvslOf(simde_mm_load_si128((simde__m128i*)%s.u8), %s)) [[unlikely]] goto LOCP_%s;  // batch 10, idea 1822\n' % (S[0][4], addr, tag) + L[hl]
        D += S; n += len(S)
    if n:
        z = L[b - 1].rstrip('\r').split('\n')[-1]
        if 'if (' in z or not re.match(r'^\t(?:goto \w+;|return;|\{.*\breturn; \})', z): tail.insert(0, '\treturn;')      # (a body that ends at its closing brace, or in a loop: nobody falls into the loops as they were)
        put_unaligned(L, a, b, D, '1822'); L[b - 1] += '\n' + '\n'.join(tail)
    return n
@idea
def i1822_lvsl_asked_at_the_loop(root):
    """1821 where nobody can prove that the control is the lvsl of the loop's address (memcpy saves it in its frame, calls the block copier and loads it again): asked once in front of the loop, sixteen bytes compared with
    the table's row of the address. Yes: the loop with one unaligned load a turn; no: the loop as it was, at the end of the function. The address moves by multiples of sixteen, so one answer holds for all turns."""
    cnt = [0]
    each(root, lambda L, a, b, nm, par: loop_fn(L, a, b, nm, par, cnt), 'i1822_lvsl_asked_at_the_loop', 'VPERM_LT32|perm_epi8_'); pch_add(root, 'idea 1821', UNAD)
    pch_add(root, 'idea 1822', ['#if defined(__aarch64__)', '[[gnu::always_inline]] static inline bool RexIsLvslOf(simde__m128i c, uint32_t a) noexcept {',
      '  const uint8x16_t d = veorq_u8(simde__m128i_to_neon_u8(c), vld1q_u8(&VectorShiftTableL[(a & 0xF) * 16]));',
      '  const uint32x2_t n = vqmovn_u64(vreinterpretq_u64_u8(d)); return vget_lane_u64(vreinterpret_u64_u32(n), 0) == 0; }', '#else',
      '[[gnu::always_inline]] static inline bool RexIsLvslOf(simde__m128i c, uint32_t a) noexcept { return __builtin_memcmp(&c, &VectorShiftTableL[(a & 0xF) * 16], 16) == 0; }', '#endif'])
FQDEF = re.compile(r'^\t(%s)\.f64 = ([^;]*);' % FRA)
FARITH = re.compile(r'^(?:REX_F(?:ADDS|SUBS|MULS|DIVS|SQRTS|RES|MADDS|MSUBS|RSP)\w*\(|REX_FNEG_FUSED\(|std::fma\(|__builtin_fma\(|sqrt\(|double\((?:float\(|REX_LOAD|(?:l_|ll_)?f\d+\.s64\))|rex::ppc::(?:SingleToDouble\w*|RoundToSingle\w*|AddSingle\w*|MulSingle\w*|SubSingle\w*)\(|-?%s\.f64 [-+*/] )' % FRA)
def not_signalling(L, a, b, loads=True):
    """before every line the float registers that hold no signalling NaN: results of arithmetic and of conversions between the formats, moves, sign changes and choices of such"""
    def tr(i, st):
        l = strip_cmt(L[i]).rstrip()
        if _ANYCALL.search(l) or '_sub_' in l: return st - set(FNAME.findall(l)) - unnamed(l, 2)
        m = FQDEF.match(l); W = {r for r in rw(l)[2] if re.match(r'(?:l_|ll_|t_)?f\d', r)}
        if m:
            d, e = m.groups(); q = re.fullmatch(r'-?(?:fabs\(|std::fabs\(|std::abs\()?(%s)\.f64\)?' % FRA, e); s = re.fullmatch(r'.*\? (%s)\.f64 : (%s)\.f64' % (FRA, FRA), e)
            ok = q.group(1) in st if q else {s.group(1), s.group(2)} <= st if s else bool(FARITH.match(e)) and (loads or 'LOAD' not in e and 'SingleToDouble' not in e and 'double(float(' not in e)
            return (st - W) | ({d} if ok else frozenset())
        return st - W
    return lineflow(L, a, b, tr)
FCN = re.compile(r'\brex::ppc::(fctidz|fctiwz|fctid|fctiw)\((%s)\.f64\)' % FRA)
FCS = re.compile(r'\bRexF(ctidz|ctiwz|ctid|ctiw)S\((%s)\.f64\)' % FRA)
FCTN = ['// batch 10, idea 1824: fmaxnm(a quiet NaN, -2^63) is -2^63, which converts to the lowest integer; every other value is itself or saturates there anyway', '#if defined(__aarch64__)',
 '#define REX_FCTI_LOW_(v) ({ double rex_lo_; asm("fmaxnm %d0, %d1, %d2" : "=w"(rex_lo_) : "w"((double)(v)), "w"(-9223372036854775808.0)); rex_lo_; })',
 '#define REX_FRINTI_(v) ({ double rex_in_; asm("frinti %d0, %d1" : "=w"(rex_in_) : "w"((double)(v))); rex_in_; })',
 '#define REX_FCVTZS64_(v) ({ int64_t rex_iv_; asm("fcvtzs %x0, %d1" : "=r"(rex_iv_) : "w"((double)(v))); rex_iv_; })',
 '#define REX_FCVTZS32_(v) ({ int32_t rex_iv_; asm("fcvtzs %w0, %d1" : "=r"(rex_iv_) : "w"((double)(v))); (int64_t)rex_iv_; })',
 '#define REX_FCTI_LOWS_(v) ({ float rex_lo_; asm("fmaxnm %s0, %s1, %s2" : "=w"(rex_lo_) : "w"((float)(v)), "w"(-9223372036854775808.0f)); rex_lo_; })',
 '#define REX_FRINTIS_(v) ({ float rex_in_; asm("frinti %s0, %s1" : "=w"(rex_in_) : "w"((float)(v))); rex_in_; })',
 '#define REX_FCVTZS64S_(v) ({ int64_t rex_iv_; asm("fcvtzs %x0, %s1" : "=r"(rex_iv_) : "w"((float)(v))); rex_iv_; })',
 '#define REX_FCVTZS32S_(v) ({ int32_t rex_iv_; asm("fcvtzs %w0, %s1" : "=r"(rex_iv_) : "w"((float)(v))); (int64_t)rex_iv_; })',
 '#define REX_FCTIDZ_N(v) REX_FCVTZS64_(REX_FCTI_LOW_(v))', '#define REX_FCTID_N(v) REX_FCVTZS64_(REX_FCTI_LOW_(REX_FRINTI_(v)))',
 '#define REX_FCTIWZ_N(v) (rex::ppc::fctiwz(__builtin_nan("")) == int64_t(INT32_MIN) ? REX_FCVTZS32_(REX_FCTI_LOW_(v)) : rex::ppc::fctiwz(v))',
 '#define REX_FCTIW_N(v) (rex::ppc::fctiwz(__builtin_nan("")) == int64_t(INT32_MIN) ? REX_FCVTZS32_(REX_FCTI_LOW_(REX_FRINTI_(v))) : rex::ppc::fctiw(v))', '#define REX_FCTIDZ_NS(v) REX_FCVTZS64S_(REX_FCTI_LOWS_(v))', '#define REX_FCTID_NS(v) REX_FCVTZS64S_(REX_FCTI_LOWS_(REX_FRINTIS_(v)))',
 '#define REX_FCTIWZ_NS(v) (rex::ppc::fctiwz(__builtin_nan("")) == int64_t(INT32_MIN) ? REX_FCVTZS32S_(REX_FCTI_LOWS_(v)) : RexFctiwzS(v))',
 '#define REX_FCTIW_NS(v) (rex::ppc::fctiwz(__builtin_nan("")) == int64_t(INT32_MIN) ? REX_FCVTZS32S_(REX_FCTI_LOWS_(REX_FRINTIS_(v))) : RexFctiwS(v))', '#else',
 '#define REX_FCTIDZ_NS(v) RexFctidzS(v)', '#define REX_FCTID_NS(v) RexFctidS(v)', '#define REX_FCTIWZ_NS(v) RexFctiwzS(v)', '#define REX_FCTIW_NS(v) RexFctiwS(v)',
 '#define REX_FCTIDZ_N(v) rex::ppc::fctidz(v)', '#define REX_FCTID_N(v) rex::ppc::fctid(v)', '#define REX_FCTIWZ_N(v) rex::ppc::fctiwz(v)', '#define REX_FCTIW_N(v) rex::ppc::fctiw(v)', '#endif']
@idea
def i1824_nan_to_lowest_by_fmaxnm(root):
    """fctid / fctidz / fctiw / fctiwz: the A57 converts a NaN to 0 where the 360 gives the lowest integer; the tree compares the operand with itself and jumps or selects. fmaxnm gives the number when the other operand is a quiet NaN:
    with -2^63 a NaN becomes -2^63, which converts to the lowest integer of either size; anything below -2^63 saturates there as before, anything else is unchanged. One instruction, no compare, no jump.
    A signalling NaN would come out as a NaN: frinti quiets it first (fctid, fctiw); for the truncating two only operands that a whole-function pass shows to be results of arithmetic or of a format conversion."""
    def fn(L, a, b, nm, par):
        if not any('ppc::fcti' in l or 'RexFcti' in l for l in L[a:b]): return 0
        S = not_signalling(L, a, b); A = not_signalling(L, a, b, False); k = 0
        for i in range(a, b):
            m = FCS.search(L[i])
            if m:  # after 1712: from the single; a plain lfs may reach the conversion unquieted there
                if m.group(1).endswith('z') and not (A[i - a] and m.group(2) in A[i - a]): continue
                L[i] = L[i].replace(m.group(0), 'REX_F%s_NS(%s.f64)' % (m.group(1).upper(), m.group(2))); k += 1; continue
            m = FCN.search(L[i])
            if not m or m.group(1).endswith('z') and not (S[i - a] and m.group(2) in S[i - a]): continue
            L[i] = L[i].replace(m.group(0), 'REX_%s_N(%s.f64)' % (m.group(1).upper(), m.group(2))); k += 1
        return k
    each(root, fn, 'i1824_nan_to_lowest_by_fmaxnm', r'ppc::fcti|RexFcti'); pch_add(root, 'idea 1824', FCTN)
FSELS = re.compile(r'(\.f64 = )(?:rex::ppc::GeZeroAnyMode|RexGeZeroBits)\((-?%s)\.f64\) \? (-?%s\.f64) : (-?%s\.f64);' % (FRA, FRA, FRA))
@idea
def i1717c_fsel_never_jumps(root):
    """fsel in one asm: the test of 1717 (`bits <= those of -0` and `a == a`) as fmov, fcmp, ccmp, and the choice as fcsel. Written in C++ GCC turns the choice into a jump, repeats what follows on both ways and moves the
    makers of the two values into them. The same value for every input: the table of 1717."""
    pch_add(root, 'idea 1717', ['// batch 10, idea 1717', '[[gnu::always_inline]] static inline bool RexGeZeroBits(double a) noexcept { return std::bit_cast<uint64_t>(a) <= 0x8000000000000000ull && a == a; }'])
    pch_add(root, 'idea 1717c', ['// batch 10, idea 1717c', '#if defined(__aarch64__)',
        '[[gnu::always_inline]] static inline double RexFsel(double a, double b, double c) noexcept { u64 t; double r;',
        '  __asm__("fmov %0, %d2\\n\\tfcmp %d2, %d2\\n\\tccmp %0, %3, #2, vc\\n\\tfcsel %d1, %d4, %d5, ls" : "=&r"(t), "=w"(r) : "w"(a), "r"(0x8000000000000000ull), "w"(b), "w"(c) : "cc"); return r; }',
        '#else', '[[gnu::always_inline]] static inline double RexFsel(double a, double b, double c) noexcept { return std::bit_cast<uint64_t>(a) <= 0x8000000000000000ull && a == a ? b : c; }', '#endif'])
    n = 0
    for p in HOT(root):
        s = rd(p); t, k = FSELS.subn(lambda m: '%sRexFsel(%s.f64, %s, %s);' % m.groups(), s)
        u = t.replace('rex::ppc::GeZeroAnyMode(', 'RexGeZeroBits(')
        if u != s: n += k; wr(p, u)
    print('i1717c_fsel_never_jumps: %d places' % n)
@idea
def i1714b_fsel_of_arithmetic_never_jumps(root):
    """1714 (fsel of an arithmetic result: `a >= 0.0`, no bits), the test and the choice in one asm: fcmp d, #0.0; fcsel ge. GCC made a jump of the choice and repeated the return behind it on both ways (the sine's and
    cosine's last statement). A NaN: unordered, `ge` is false, the second value, as fsel has it."""
    IDEAS['i1714_select_by_float_compare'](root)
    p = PCH(root); s = rd(p); old = '#define REX_FSEL(a, b, c) (__builtin_isgreaterequal((a), 0.0) ? (b) : (c))'; assert old in s
    nl = '\r\n' if '\r\n' in s else '\n'
    wr(p, s.replace(old, nl.join(['#if defined(__aarch64__)',
        '#define REX_FSEL(a, b, c) ({ double rex_fs_; asm("fcmp %d1, #0.0\\n\\tfcsel %d0, %d2, %d3, ge" : "=w"(rex_fs_) : "w"((double)(a)), "w"((double)(b)), "w"((double)(c)) : "cc"); rex_fs_; })',
        '#else', old, '#endif'])))
    print('i1714b_fsel_of_arithmetic_never_jumps: the same places')
KLD = re.compile(r'^\t((?:l_|ll_)?[rf]\d+)\.(f64|u64) = (double\(REX_LOAD_D_F32\(((?:l_|ll_)?r\d+)\.u32, (-?\d+)\)\)|REX_LOAD_D_(?:F64|U32|U64)\(((?:l_|ll_)?r\d+)\.u32, (-?\d+)\));$')
KSTK = re.compile(r'BANJO_HOT_STORE_D_\w+\(REX_R1\(l_r1\.u32\), -?\d{1,4}, (?:[^;()]|\([^;()]*\))*\);')
KBAD = re.compile(r'sub_|STORE|STV|store\w*\(|INTERLOCK|Native|DCBZ|CAS|REX_CARD\(|mem(?:cpy|set|move)|PROMOTED|SYNC|REX_MM_|REX_CALL|BANJO_HOT_|asm|REX_STACK_(?!RANGE)|\bctx\.r1\b|\bbase\b')
KOK = re.compile(r'^(?:\t(?:rex_o\.[uv]\[\d+\] = [^;]*;|PPC\w+Register \w+\{\};|PPCRegister \w+\{\};|(?:(?:l_|ll_)?(?:r|f|v|cr|fb)\d+|temp|ea|ctr|xer)(?:\.\w+)? = [^;]*;|(?:l_)?cr\d\.compare(?:<\w+>)?\([^;]*\);|REX_F(?:ABS|NEG|NABS)\([^;]*\);|REX_FLUSH_KNOWN_O(?:FF|N)\(\);'
                 r'|ctx\.fpscr\.\w+\(\);|s\.Hit\(\d+\);|if \(s\.Stopped\(\)\) return;|REX_FUNC_PROLOGUE\(\);|REX_CARD_RUN_DECL|if \([^;{}]*\) (?:goto \w+|return);|goto \w+;|return;)|loc_\w+:|LOC\w*:|)$')
KCALL = re.compile(r'^\t\{ (f_sub_[0-9A-F]{8})\(ctx, base, s((?:, [\w.]+)*)\); if \(s\.Stopped\(\)\) return; \}$')
def kline(l):
    t = KSTK.sub('', re.sub(r'/\*.*?\*/', '', strip_cmt(l))).rstrip()
    return bool(KOK.match(t)) and not KBAD.search(t)
def kinfo(L, a, b):
    """(only register work and stores to the stack, loads at fixed addresses: line -> (address, form), those of the straight start)"""
    K = {}; loads = {}; first = set(); entry = True; pure = True
    for i in range(a, b):
        t = strip_cmt(L[i]).rstrip()
        if LABEL.match(t): entry = False; K = {}
        if not kline(L[i]): return False, {}, set()
        m = KLD.match(t)
        if m:
            r, d = (m.group(4), m.group(5)) if m.group(4) else (m.group(6), m.group(7))
            if r in K:
                A = (K[r] + int(d)) & 0xFFFFFFFF
                if 0x82000000 <= A < 0x90000000: loads[i] = (A, re.sub(r'\(+(?:l_|ll_)?r\d+.*', '', m.group(3)), m.group(2))
                if i in loads and entry: first.add(i)
        c = re.match(r'^\t((?:l_|ll_)?r\d+)\.s64 = (?:((?:l_|ll_)?r\d+)\.s64 \+ )?(-?\d+);$', t)
        if c and (c.group(2) is None or c.group(2) in K): K[c.group(1)] = (K[c.group(2)] if c.group(2) else 0) + int(c.group(3))
        else:
            for x in rw(t)[2]: K.pop(x, None)
        if re.search(r'\bgoto |\breturn;', t) and 'Stopped' not in t: entry = False
    return pure, loads, first
@idea
def i1832_fixed_loads_of_the_member_before(root):
    """Two inlined members in a row that read the same words of a fixed table of the image (the C library's sine, then its cosine: eleven coefficients, each a load and a byte swap): the first hands over what it loaded and
    the second takes it. The compiler cannot see it: the scratch stores to the guest's stack between them may alias everything for it. Exact: both members and the lines between the calls do register work only, apart from
    stores at r1 plus a small distance; r1 lies below 0x7F000000 (REX_STACK_RANGE, which the tree already gives the compiler as a fact), the table at 0x82000000 or above; the first member's loads are taken from its straight
    start, which every way through it runs. Leaving out a repeated load of plain memory with no barrier between is within the guest's own memory order. The members get second bodies (overloads, always inline)."""
    tot = 0; nf = 0
    for p in HOT(root):
        L = rd(p).split('\n'); bs = bodies(L); inf = {}; site = []; have = {}
        hd = {nm: a - 1 for a, b, nm, par in bs}; bd = {nm: (a, b) for a, b, nm, par in bs}
        if not any('always_inline' in L[h] for h in hd.values()): continue
        def protos(nm): return sum(1 for l in L if nm in l and re.match(r'^(?!//).*\bvoid %s\(.*\);\r?$' % nm, l)) if sum(1 for x in bs if x[2] == nm) == 1 else 0
        def I(nm):
            if nm not in inf: inf[nm] = next(kinfo(L, *x) for x in bs.hold([bd[nm]])) if nm in bd and 'always_inline' in L[hd[nm]] else (False, {}, set())
            return inf[nm]
        for a, b, nm, par in bs:
            last = None
            for i in range(a, b):
                t = strip_cmt(L[i]).rstrip()
                if LABEL.match(t): last = None
                m = KCALL.match(t)
                if m:
                    y = m.group(1)
                    if last and I(last[1])[0] and I(y)[0] and protos(last[1]) == 1 == protos(y):
                        X, Y = I(last[1]), I(y)
                        G = {X[1][j]: j for j in sorted(X[2], reverse=True)}; S = sorted({v for v in Y[1].values()} & set(G))
                        if S:
                            n = len(S); u, v = ('o', last[1], n), ('i', y, n)
                            if have.get(u, S) == S and have.get(v, S) == S:
                                have[u] = have[v] = S; site.append((last[0], i, last[1], y, n)); last = None; continue
                    last = (i, y); continue
                if last and not kline(L[i]) or re.search(r'\breturn;|\bgoto ', t) and 'Stopped' not in t and not re.match(r'^\tif \(', t): last = None
        if not site: continue
        add = {}
        for (k, nm, n), S in sorted(have.items()):
            a, b = bd[nm]; h = L[hd[nm]].rstrip('\r'); body = L[a:b + 1]; pos = {s: j for j, s in enumerate(S)}; pure, loads, first = inf[nm]
            G = {loads[j]: j for j in sorted(first, reverse=True)}
            for j, v in loads.items():
                if v not in pos: continue
                l = body[j - a]; m = KLD.match(strip_cmt(l).rstrip()); f = 'v' if m.group(2) == 'f64' else 'u'
                if k == 'i': body[j - a] = '\t%s.%s = rex_i.k.%s[%d];  // batch 10, idea 1832' % (m.group(1), m.group(2), f, pos[v])
                elif G[v] == j: body[j - a] = strip_cmt(l).rstrip() + '\n\trex_o.%s[%d] = %s.%s;  // batch 10, idea 1832' % (f, pos[v], m.group(1), m.group(2))
            h2 = h[:h.rindex(') {')] + (', RexKeep<%d>& rex_o) {' if k == 'o' else ', RexKept<%d> rex_i) {') % n
            tp = [L[hd[nm] - 1]] if L[hd[nm] - 1].startswith('template') else []
            add.setdefault(b, []).extend(tp + [h2] + body)
            pr = [q for q in range(len(L)) if re.match(r'^(?!//).*\bvoid %s\(.*\);\r?$' % nm, L[q])]
            assert len(pr) == 1, (p, nm, pr)
            add.setdefault(pr[0], []).extend(tp + [h2[:-2] + ';'])
        for q, (i, j, x, y, n) in enumerate(site):
            L[i] = L[i].replace('); if (s.Stopped())', ', rex_kp%d); if (s.Stopped())' % q, 1); L[i] = '\tRexKeep<%d> rex_kp%d;\n%s' % (n, q, L[i])
            L[j] = L[j].replace('); if (s.Stopped())', ', RexKept<%d>{rex_kp%d}); if (s.Stopped())' % (n, q), 1)
        for at in sorted(add, reverse=True): L[at + 1:at + 1] = add[at]
        wr(p, '\n'.join(L)); tot += len(site); nf += 1
    if tot: pch_add(root, 'idea 1832: what one inlined member loaded from the image\'s tables, for the next', [
        'template <int N> struct RexKeep { double v[N]; uint64_t u[N]; };', 'template <int N> struct RexKept { const RexKeep<N>& k; };'])
    print('i1832_fixed_loads_of_the_member_before: %d places in %d files' % (tot, nf))
S4LD = re.compile(r'^(\t((?:l_)?f\d+)\.f64 = double\()REX_LOAD_D_F32\(((?:l_|ll_)?r\d+)\.u32, (-?\d+)\)\);(.*)$')
S4LN = re.compile(r'^\t((?:l_)?f\d+)\.f64 = double\(REX_F32X4_LANE\((\w+), (\d)\)\);')
S4MU = re.compile(r'^(\t((?:l_)?f\d+)\.f64 = )REX_FMULS\(((?:l_)?f\d+)\.f64, ((?:l_)?f\d+)\.f64\);(.*)$')
S4MA = re.compile(r'^(\t((?:l_)?f\d+)\.f64 = )REX_FMADDS_KNOWN\(((?:l_)?f\d+)\.f64, ((?:l_)?f\d+)\.f64, ((?:l_)?f\d+)\.f64\);(.*)$')
def lane_uses(L, y, i, r):
    """the lines behind i that read r, when each is a product (or a sum with a product) that can take r out of a lane; None: something else reads it too"""
    U = []; end = False
    for h in range(i + 1, y.b):
        t = ln(L, h, y); rd_, fw, w = rw(t)
        if r in rd_ or r in w - fw:
            if h in y.ins: return None
            t = L[h].rstrip('\r'); m = S4MU.match(t); q = S4MA.match(t)
            if m and m.group(4) == r != m.group(3): U.append((h, m, None))       # (the second factor only: which of two NaNs comes out is the text's order)
            elif q and q.group(4) == r and r not in (q.group(3), q.group(5)):
                c = q.group(5)                                 # the sum lands in the addend's register: it must not be wanted afterwards
                if c != q.group(2):
                    for g in range(h + 1, y.b):
                        a_, b_, c_ = rw(ln(L, g, y))
                        if c in a_ or c in c_ - b_: return None
                        if c in b_: break
                    else:
                        if c in y.live_out: return None
                U.append((h, q, c))
            else: return None
        if r in fw: end = True; break
    return U if U and (end or r not in y.live_out) else None
def lane_turn(L, U, r, v, k, no):
    for h, m, c in U:
        o = m.group(4) if m.group(3) == r else m.group(3)
        if c is None: L[h] = '%sdouble(REX_FMULS_LANE(%s.f64, %s, %d));%s  // batch 10, idea %s' % (m.group(1), o, v, k, m.group(5), no)
        else: L[h] = '%sdouble(REX_FMADDS_LANE(%s.f64, %s, %d, %s.f64));%s  // batch 10, idea %s' % (m.group(1), o, v, k, c, m.group(6), no)
def singles_by_lane(pairs, lanes, no='1836'):
    def fn(L, a, b, nm, par):
        if not any('REX_FMULS(' in l or 'REX_FMADDS_KNOWN(' in l for l in L[a:b]): return 0
        B, lab, ok = blocks(L, a, b, par)
        if not ok: return 0
        liveness(L, B, par); k = 0; decl = []
        for y in B:
            if lanes:
                for i in range(y.a, y.b):
                    m = S4LN.match(L[i]) if i not in y.ins and 'REX_F32X4_LANE' in L[i] else None
                    if not m or m.group(3) == '0' : continue
                    U = lane_uses(L, y, i, m.group(1))
                    if U: lane_turn(L, U, m.group(1), m.group(2), int(m.group(3)), no); k += 1
            if pairs:
                P = {}
                for i in range(y.a, y.b):
                    m = S4LD.match(L[i].rstrip('\r')) if i not in y.ins and 'REX_LOAD_D_F32(' in L[i] else None
                    if m: P[i] = (m.group(2), m.group(3), int(m.group(4)))
                used = set()
                for i in sorted(P):
                    r, bs, d = P[i]
                    if i in used: continue
                    for j in sorted(P):
                        if j in used or j == i or P[j][1] != bs or P[j][2] != d + 4: continue
                        u, v = min(i, j), max(i, j)
                        if v - u > 40 or any(not kline(L[h]) or KSTK.search(L[h]) or bs in rw(L[h])[2] for h in range(u, v)): continue
                        U = lane_uses(L, y, j, P[j][0])
                        if not U: continue
                        n = 'rex_pf%d_' % len(decl); decl.append(n)
                        for h, q in ((i, 0), (j, 1)):
                            m = S4LD.match(L[h].rstrip('\r'))
                            L[h] = ('\t%s = REX_LOAD_F32X2(REX_ADDR_D(%s.u32, %d));\n' % (n, bs, d) if h == u else '') + '%svget_lane_f32(%s, %d));%s  // batch 10, idea %s' % (m.group(1), n, q, m.group(5), no)
                        lane_turn(L, U, P[j][0], n, 1, no); used |= {i, j}; k += 1; break
        if decl: L[a] = '\tfloat32x2_t %s;  // batch 10, idea %s\n' % (', '.join(decl), no) + L[a]
        return k
    return fn
S4PCH = ['// batch 10, idea 1836: a product (and a sum with one) whose second factor is a lane, read by the instruction itself', '#ifndef REX_LOAD_F32X2',
    '#define REX_LOAD_F32X2(p) vreinterpret_f32_u8(vrev32_u8(vld1_u8((const uint8_t*)(p))))',
    '#if defined(__aarch64__)',
    '#define REX_FMULS_LANE(b, v, k) ({ float rex_fl_; asm("fmul %s0, %s1, %2.s[%3]" : "=w"(rex_fl_) : "w"(float(b)), "w"(v), "i"(k)); rex_fl_; })',
    '#define REX_FMADDS_LANE(b, v, k, c) ({ float rex_fl_ = float(c); asm("fmla %s0, %s1, %2.s[%3]" : "+w"(rex_fl_) : "w"(float(b)), "w"(v), "i"(k)); rex_fl_; })',
    '#else',
    '[[gnu::always_inline]] static inline float RexLaneOf(float32x2_t v, int k) noexcept { return k ? vget_lane_f32(v, 1) : vget_lane_f32(v, 0); }',
    '[[gnu::always_inline]] static inline float RexLaneOf(float32x4_t v, int k) noexcept { return k == 0 ? vgetq_lane_f32(v, 0) : k == 1 ? vgetq_lane_f32(v, 1) : k == 2 ? vgetq_lane_f32(v, 2) : vgetq_lane_f32(v, 3); }',
    '#define REX_FMULS_LANE(b, v, k) REX_FMULS(double(b), double(RexLaneOf((v), (k))))',
    '#define REX_FMADDS_LANE(b, v, k, c) REX_FMADDS_KNOWN(double(b), double(RexLaneOf((v), (k))), double(c))',
    '#endif',
    '#endif']
@idea
def i1836_single_factor_out_of_its_lane(root):
    """1833 for singles. Two neighbouring lfs of one object, the second read by products only (fmuls, or fmadds whose addend is not wanted afterwards): one 8-byte load, one byte swap of both, and the multiply reads
    the second out of lane 1 (`fmul s, s, v.s[1]`, `fmla s, s, v.s[1]`), which GCC forms for doubles only; the same for the lanes that 1746 takes out of four floats. Exact: the same bytes with register work only
    between the two loads, the base unchanged; the same single (fused) operation of the same operands in the text's order under the same FPCR (only where the lane is the second factor: the first of two NaNs wins)."""
    each(root, singles_by_lane(True, True), 'i1836_single_factor_out_of_its_lane', r'REX_FMULS\(|REX_FMADDS_KNOWN\('); pch_add(root, 'idea 1836', S4PCH)
IDEAS['i1714_select_by_float_compare'] = i1714_select_by_float_compare
