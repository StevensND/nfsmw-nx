"""Port 1291 (tools/codegen_batch9.py), agent CB: registers and addresses (i5402e, i5432, i5403, i5430c, i5406, i5407b, i5408, i5410b, i5415, i5418, i5422, i5439, i5441, i5440, i5444, i5434b, i5435, i5446, i5447, i5448, i5445b, i5427b, i5449, i5451, i5453, i5457, i5461, i5465, i5468, i5452b, i5426n, i5456c, i5475b). The library in front is agent R's hl.py.
Every rule runs behind the others' (behind i1790r) and works on the copy it is in only; the pch's macros are the same text from every process."""
import re, glob, collections
HOT = lambda root: sorted(glob.glob(root + '/app/generated/hot/n_*.h'))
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
_HANDED = re.compile(r'\bctx\.(\w+) = l_\1;')
def shared_names(L, a, b, par):
    return frozenset(re.findall(r'PPC\w+& (\w+)', par)) | frozenset(re.findall(r'^\tPPC\w+& (\w+) = ', '\n'.join(L[a:b]), re.M))
PTR_IS_CALL = False   # 1207e: a call through a pointer (the macros do not show `ctx, base`) is a call as well
def rw(l):
    r, f, w = rw_here(l)
    if SHARED:
        t = strip_cmt(l)
        if 'ctx, base' in t or PTR_IS_CALL and re.search(r'\b(?:REX_CALL_INDIRECT\w*|RexCallTarget\w*|rex_target_function_)\s*\(', t): return r | SHARED, f, w | SHARED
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
IDEAS = {}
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
    for p in files or [root + '/app/generated/renut_pch.h']:
        s = rd(p); s0 = s
        for a, b in pairs:
            if '\r\n' in s: a, b = a.replace('\n', '\r\n'), b.replace('\n', '\r\n')
            n += s.count(a); s = s.replace(a, b)
        if s != s0: wr(p, s)
    print(name + ': %d places' % n)
# ---- a register named as a whole inside a macro's or helper's brackets may be written there (`{ ..; REX_TEXT_COMPARE(r11, l_r10, l_r9, l_r8); .. }`): rw() of the library sees that only at a line's start
RQS = ('REX_RQ(', 'REX_RQE(')   # a register's 64-bit self handed to an address asm that reads 32 (RQE: 5324's name for it behind a call)
_BARE = re.compile(r'(?<![\w.])((?:l_|ll_|t_)?r\d+)\b(?![.\w(])')
def bare(t):
    """the integer registers that text t names as a whole, but for plain copies (`= r3;`) and the 64-bit self handed to an address asm (REX_RQ)"""
    o = set()
    for m in _BARE.finditer(t):
        if t[max(0, m.start() - 8):m.start()].endswith(RQS) or t[max(0, m.start() - 9):m.start()] == 'REX_STACK_RANGE('[-9:] or re.search(r'= $', t[:m.start()]) and t[m.end():m.end() + 1] == ';': continue
        o.add(m.group(1))
    return o
_rw_lib = rw
def rw(l):
    r, f, w = _rw_lib(l); b = bare(strip_cmt(l))
    return (r | b, f - b, w | b) if b else (r, f, w)
# ---- webs: which assignments reach which reads, and how each read looks at the register
VREG = re.compile(r'(?<![\w.])((?:l_|ll_)?r\d+)\b(?:\.(\w+))?')
VDEF = re.compile(r'^\t((?:l_|ll_)?r\d+)\.([us]64) = ([^;{}]*);')
class Web: __slots__ = ('reg', 'defs', 'uses', 'bad')
def webs(L, a, b, par):
    """the webs of a body's guest registers: .defs [line], .uses [(line, column, view)], .bad when a write that is no plain whole one (a call, a reference, the entry, a condition) belongs to it.
    A use with view None is the register as a whole. Only for deciding what pays: no rule may rest its exactness on .uses"""
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return []
    sh = shared_names(L, a, b, par) | set(REG.findall(par)); inside = set(INSIDE)
    parent = []; W = []
    def new(r, bad=False):
        w = Web(); w.reg = r; w.defs = []; w.uses = []; w.bad = bad; W.append(w); parent.append(len(parent)); return len(parent) - 1
    def find(x):
        while parent[x] != x: parent[x] = parent[parent[x]]; x = parent[x]
        return x
    def union(x, y):
        x, y = find(x), find(y)
        if x == y: return
        if len(W[x].uses) < len(W[y].uses): x, y = y, x
        parent[y] = x; W[x].defs += W[y].defs; W[x].uses += W[y].uses; W[x].bad |= W[y].bad
    info = {}
    for y in B:
        for i in range(y.a, y.b):
            t = strip_cmt(L[i].rstrip('\r')); m = VDEF.match(t) if i not in inside else None
            if t.startswith('\ts.Hit') or not t.strip() or t.startswith('//') or re.match(r'^\tPPC\w+&? \w+(?:\{\}| = ctx\.\w+);', t): info[i] = (None, [], (), t); continue
            us = [(g.group(1), g.group(2), g.start()) for g in VREG.finditer(t, m.start(3) if m else 0)]
            part = [r for r in rw_here(ln(L, i))[2] | bare(t) if not (m and r == m.group(1)) and VREG.fullmatch(r)]
            if 'ctx, base' in t: part += sh
            info[i] = (m.group(1) if m else None, us, tuple(set(part)), t)
    n = len(B); use = []; df = []
    for y in B:
        u = set(); d = set()
        for i in range(y.a, y.b):
            D, us, part, t = info[i]
            u |= {r for r, v, c in us} - d; u |= set(part) - d
            if 'return' in t and not t.startswith('\tif (s.Stopped'): u |= sh - d
            if D: d.add(D)
        use.append(u); df.append(d)
    live = [set(u) for u in use]; ch = True
    while ch:
        ch = False
        for k in range(n - 1, -1, -1):
            o = set()
            for q in B[k].succ: o |= live[q]
            z = use[k] | (o - df[k])
            if len(z) != len(live[k]): live[k] = z; ch = True
    inn = [{r: new(r) for r in live[k]} for k in range(n)]
    for r in (inn[0] if inn else ()): W[inn[0][r]].bad = True
    out = []
    for k, y in enumerate(B):
        cur = dict(inn[k])
        for i in range(y.a, y.b):
            D, us, part, t = info[i]
            for r, v, c in us:
                if r not in cur: cur[r] = new(r, True)
                W[find(cur[r])].uses.append((i, c, v))
            for r in part:
                w = new(r, True)
                if r in cur: union(w, cur[r])
                cur[r] = find(w)
            if 'return' in t and not t.startswith('\tif (s.Stopped'):
                for r in sh:
                    if r in cur: W[find(cur[r])].uses.append((i, -1, None))
            if D: w = new(D); W[w].defs.append(i); cur[D] = w
        out.append(cur)
    for k, y in enumerate(B):
        for q in y.succ:
            for r, w in inn[q].items():
                if r in out[k]: union(out[k][r], w)
                else: W[find(w)].bad = True
    return [W[i] for i in range(len(W)) if parent[i] == i]
def look(t, c, v):
    """how a use at column c of text t looks at the register: 'A' an access's address (its 64 bits handed to an asm that reads 32), 'P' a prefetch's or a trail's number, 'Z' a compare with 0, 'S' a word stored as it is,
    '3' other 32 bits, '6' other 64 bits, 'W' the register as a whole"""
    if c < 0: return 'W'
    if t[max(0, c - 8):c].endswith(RQS): return 'A'
    if v is None: return 'W'
    if v in ('u64', 's64'): return '6'
    bef = t[:c]
    if v in ('u32', 's32') and re.search(r'compare<\w+>\($', bef) and re.match(r'\w+\.\w+, 0, xer', t[c:]): return 'Z'
    if v == 'u32' and re.search(r'\bREX_PF_\w+\($', bef): return 'P'
    if v == 'u32' and re.search(r'STORE_\w*U32\w*\(.*, $', bef) and re.match(r'\w+\.u32\)', t[c:]): return 'S'
    return '3'
# ---- 5402 to 5404: one width for one value
_R = r'((?:l_|ll_)?r\d+)'
WIDE_FORMS = [(r'\bREX_PF_AHEAD_D\(%s\.u32, ' % _R, r'REX_PF_AHEAD_D(REX_RQ(\1), '), (r'\bREX_PF_LINES\(%s\.u32, ' % _R, r'REX_PF_AHEAD_D(REX_RQ(\1), 0, '),
              (r'\bREX_SILENT_(D_U\d+)\(%s\.u32, ' % _R, r'REX_SILENT_\1(REX_RQ(\2), '), (r'\bREX_SD\(%s\.u32\)' % _R, r'REX_RQ(\1)'), (r'\bREX_R1\(%s\.u32\)' % _R, r'REX_R1Q(\1)'),
              (r'\bREX_(STACK_VEC|ADDR_D|LOAD_UNALIGNED_D)\(%s\.u32, ' % _R, r'REX_\1(REX_RQ(\2), ')]
def _5402(root, name, r1):
    n = 0; one = re.compile(r'\bREX_R1\(%s\.u32\)' % _R); Q = re.compile(r'\bREX_RQ\(l_r1\)')
    for p in HOT(root):
        s = rd(p); k = 0
        for a, b in WIDE_FORMS:
            if 'REX_R1Q' in b: continue
            s, c = re.subn(a, b, s); k += c
        if r1:   # the frame's own form only where the function hands r1 to an address as 64 bits as well
            L = s.split('\n')
            for a, b, nm, par in bodies(L):
                if any(Q.search(L[j]) for j in range(a, b)):
                    for j in range(a, b):
                        L[j], c = one.subn(r'REX_R1Q(\1)', L[j]); k += c
            s = '\n'.join(L)
        if k: wr(p, s); n += k
    p = PCH(root); s = rd(p); a = '#define REX_R1(x) (RexR1U32{(u32)(x)})'
    if s.count(a) == 1 and n and r1:
        s = s.replace(a, a + '\nstruct RexR1U64 { u64 v; constexpr explicit operator u32() const noexcept { return (u32)v; } };  // batch 10, idea 5402: the same, handed over as 64 bits\n'
                      'template <> inline constexpr bool rex_is_r1_v<RexR1U64> = true;\ntemplate <> inline constexpr bool rex_is_r1_v<const RexR1U64> = true;\n'
                      '[[gnu::always_inline]] static inline u64 rex_addr_reg_(RexR1U64 x) { return x.v; }\n#define REX_R1Q(r) (RexR1U64{(r).u64})')
        wr(p, s)
    print('%s: %d places' % (name, n))
DERIVED = re.compile(r'^\t((?:l_|ll_)?r\d+)\.[us]64 = ((?:l_|ll_)?r\d+)\.[us]64 \+ (\d+);')
def flows(L, B, lab, i, a_, b_, uses):
    """from line i on (it sets a_): the uses (lines) of a_ reached while b_ still holds what it held at i"""
    at = {}
    for k, y in enumerate(B):
        for j in range(y.a, y.b): at[j] = k
    clean = set(); dirty = set(); seen = set(); st = [(i + 1, at[i], False)]
    while st:
        j, k, d = st.pop()
        if (j, k, d) in seen: continue
        seen.add((j, k, d)); y = B[k]; stop = False
        while j < y.b:
            if j == i: stop = True; break
            if j in uses: (dirty if d else clean).add(j)
            r, f, w = rw(ln(L, j))
            if b_ in w: d = True
            if a_ in f: stop = True; break
            j += 1
        if stop: continue
        for q in y.succ: st.append((B[q].a, q, d))
    return clean, dirty
def derived_sites(L, a, b, par, C1=65536):
    global SHARED
    SHARED = shared_names(L, a, b, par); out = []
    try:
        W = webs(L, a, b, par); B, lab, ok = blocks(L, a, b, par)
        if not ok: return []
        for w in W:
            if w.bad or len(w.defs) != 1 or not w.uses or w.reg in SHARED: continue
            i = w.defs[0]; m = DERIVED.match(strip_cmt(L[i]))
            if not m or m.group(1) == m.group(2): continue
            c = int(m.group(3)); u = {x[0] for x in w.uses}
            if c >= C1: continue
            cl, di = flows(L, B, lab, i, m.group(1), m.group(2), u)
            out.append((w, i, m.group(2), c, u - di))
    finally: SHARED = frozenset()
    return out
def onto(t, A, Bn, c):
    """the address uses of register A in text t written with register Bn, c bytes in front: (new text, uses left)"""
    a = re.escape(A); q = 'REX_RQ(%s)' % Bn
    t = re.sub(r'\b(REX_LOAD_D_U\d+|REX_SILENT_D_U\d+|BANJO_HOT_STORE_D_U\d+(?:_C)?|REX_ADDR_D|REX_LOAD_UNALIGNED_D)\(REX_RQ\(%s\), (\d+)(?=[,)])' % a, lambda m: '%s(%s, %d' % (m.group(1), q, c + int(m.group(2))), t)
    t = re.sub(r'\bREX_LOAD_U(\d+)\(%s\.u32\)' % a, lambda m: 'REX_LOAD_D_U%s(%s, %d)' % (m.group(1), q, c), t)
    t = re.sub(r'\bBANJO_HOT_STORE_U(\d+)(_C)?\(%s\.u32, ' % a, lambda m: 'BANJO_HOT_STORE_D_U%s%s(%s, %d, ' % (m.group(1), m.group(2) or '', q, c), t)
    t = re.sub(r'\bREX_SILENT_U(\d+)\(%s\.u32, ' % a, lambda m: 'REX_SILENT_D_U%s(%s, %d, ' % (m.group(1), q, c), t)
    t = re.sub(r'\bREX_CARD\(\(u32\)\(%s\.u32\)( \+ \(u32\)\(\d+\))?\)' % a, lambda m: 'REX_CARD((u32)(%s.u32 + %d)%s)' % (Bn, c, m.group(1) or ''), t)
    t = re.sub(r'\bREX_PF_(TRAIL|RUN|LINES|AHEAD|ARRAY)\(%s\.u32( \+ \d+)?, ' % a, lambda m: 'REX_PF_%s(%s.u32 + %d%s, ' % (m.group(1), Bn, c, m.group(2) or ''), t)
    t = re.sub(r'\bREX_PF_AHEAD_D\((?:%s\.u32|REX_RQ\(%s\)), (\d+), ' % (a, a), lambda m: 'REX_PF_AHEAD_D(%s, %d, ' % (q, c + int(m.group(1))), t)
    t = re.sub(r'^(\t(?:l_|ll_)?r\d+)\.[us]64 = %s\.[us]64;' % a, lambda m: '%s.s64 = %s.s64 + %d;' % (m.group(1), Bn, c), t)
    t = re.sub(r'^(\t(?:l_|ll_)?r\d+)\.[us]64 = %s\.[us]64 \+ (-?\d+);' % a, lambda m: '%s.s64 = %s.s64 + %d;' % (m.group(1), Bn, c + int(m.group(2))), t)
    return t, len(re.findall(r'(?<![\w.])%s\b' % a, t))
@idea
def i5403_derived_pointer_in_the_displacement(root):
    """rA = rB + C (0 < C) whose accesses stand where rB is alive and still the same: GCC keeps both registers over the loops and calls between (the second one in a saved register or a stack slot). The accesses go through rB with C in their
    displacement; where nothing else reads rA it is gone. The same address (a D-form's positive displacement is added behind the register's low half here as in every other access of the tree)."""
    def fn(L, a, b, nm, par):
        S = derived_sites(L, a, b, par, 4096)
        if not S: return 0
        B, lab, ok = blocks(L, a, b, par); liveness(L, B, par); at = {j: k for k, y in enumerate(B) for j in range(y.a, y.b)}; k = 0
        for w, i, r, c, same in S:
            far = {x[0] for x in w.uses}; new = {}
            for j in far & same:
                t = strip_cmt(L[j]); n, left = onto(t, w.reg, r, c)
                if n != t and r in B[at[j]].live_in | B[at[j]].df | B[at[j]].use and (r in B[at[j]].live_out or any(re.search(r'(?<![\w.])%s\b' % r, L[z]) for z in range(j, B[at[j]].b))): new[j] = n + L[j][len(t):]
            left = [j for j in far if j not in new or onto(strip_cmt(L[j]), w.reg, r, c)[1]]
            if not new or left and not any(at[j] != at[i] for j in new): continue
            if left and max(at[j] for j in new) <= max(at[j] for j in left): continue
            if len([j for j in new if not DERIVED.match(new[j]) or 'LOAD' in L[j]]) == 0: continue
            for j, t in new.items(): L[j] = t; k += 1
        return k
    each(root, fn, 'i5403_derived_pointer_in_the_displacement')
CALC = re.compile(r'^(\t(?:l_|ll_)?r\d+\.u64 = )(\(\(uint32_t\)\((?:l_|ll_)?r\d+\.u32 << \d+\)\)|\(?(?:l_|ll_)?r\d+\.u32 >> \d+\)?|\(?(?:l_|ll_)?r\d+\.u(?:32|16|8) & (?:0x[0-9A-Fa-f]{1,8}u?|\d+)\)?|\(\((?:l_|ll_)?r\d+\.u32 >> \d+\) & 0x[0-9A-Fa-f]{1,8}u?\)|\(?\(?__builtin_rotateleft32\((?:l_|ll_)?r\d+\.u32, \d+\)(?: & 0x[0-9A-Fa-f]{1,8}u?\)?)?\)?);')
def computed_once(L, a, b, par):
    k = 0
    for w in webs(L, a, b, par):
        if w.bad or not w.defs or not all(CALC.match(strip_cmt(L[i])) for i in w.defs): continue
        S = {look(strip_cmt(L[i]), c, v) for i, c, v in w.uses}
        if not S & {'3', 'P', 'Z', 'S'} or not S & {'A', '6', 'W'}: continue
        for i in w.defs: L[i] = CALC.sub(r'\1REX_VALUE_LOAD(\2);', L[i], 1); k += 1
    return k
@idea
def i5406_computed_value_in_one_register(root):
    """A masked, shifted or rotated 32-bit value that is looked at as 32 bits (compare, store, sum) and as 64 (an address behind 809, the whole register: handed over, copied): GCC makes it twice, `and w, .., ubfx w` and `and x, .., ubfx x`.
    The value goes through 1173's empty asm as 64 bits: made once, both looks read its register. Exact: the same number; the upper half of such a value is 0."""
    def fn(L, a, b, nm, par): return computed_once(L, a, b, par)
    each(root, fn, 'i5406_computed_value_in_one_register')
LOWVIEW = {'u32', 's32', 'u16', 's16', 'u8', 's8'}
def low_only_from(L, B, at, i, r, shared):
    """from line i on (it sets r) every read of r looks at its low half only (a 32-bit or narrower view, or the 64-bit self of an address asm that reads 32), up to the next whole write of r on every way"""
    if r in shared: return False
    rx = re.compile(r'(?<![\w.])(?:ctx\.)?%s\b(\.\w+)?' % re.escape(r)); seen = set(); st = [(i + 1, at[i])]
    while st:
        j, k = st.pop()
        if (j, k) in seen: continue
        seen.add((j, k)); y = B[k]; stop = False
        while j < y.b:
            t = strip_cmt(L[j]); w = None
            if r in t:
                m = re.match(r'^\t%s\.[us]64 = ([^;{}]*);' % re.escape(r), t) if j not in INSIDE else None
                for g in rx.finditer(t):
                    if m and g.start() < m.start(1): continue
                    v = g.group(1)
                    if v and v[1:] in LOWVIEW and g.group(0).startswith(r):
                        if re.match(r' (?:[-+|&^]|<<|>>)?= ', t[g.end():]): return False   # a part of it is written
                        continue
                    if v is None and t[max(0, g.start() - 8):g.start()].endswith(RQS) and t[g.end():g.end() + 1] in (')', ','): continue
                    return False
                if m: stop = True; break
            if re.search(r'\breturn\b', t) and not t.startswith('\tif (s.') and r in PARAMS: return False
            j += 1
        if stop: continue
        for q in y.succ: st.append((B[q].a, q))
    return True
PARAMS = frozenset()
# ---- 5407 to 5410
PAIRF = re.compile(r'^\t\{ const u64 rex_w2_ = REX_LOAD_D_U64\((.*), (-?\d+)\); ((?:l_|ll_)?r\d+)\.u64 = rex_w2_ >> 32; ((?:l_|ll_)?r\d+)\.u64 = \(u32\)rex_w2_; \}')
@idea
def i5407_two_words_two_loads(root):
    """863 loads two words as one doubleword: ldr, rev, lsr, and a fourth instruction (`and x, x, #0xffffffff`) where the second word is wanted as a whole register. There the two loads go back side by side: one ldp, two rev.
    Both words are read before either register is written, as 863 does. The same bytes."""
    def fn(L, a, b, nm, par):
        S = [i for i in range(a, b) if 'rex_w2_' in L[i] and PAIRF.match(strip_cmt(L[i]))]
        if not S: return 0
        B, lab, ok = blocks(L, a, b, par)
        if not ok: return 0
        sh = shared_names(L, a, b, par); P = frozenset(REG.findall(par)); at = {j: k for k, y in enumerate(B) for j in range(y.a, y.b)}; k = 0
        for i in S:
            p, d, x, y = PAIRF.match(strip_cmt(L[i])).groups()
            if low_only_from(L, B, at, i, y, sh | P): continue
            L[i] = '\t{ const u32 rex_wa_ = REX_LOAD_D_U32(%s, %s), rex_wb_ = REX_LOAD_D_U32(%s, %d); %s.u64 = rex_wa_; %s.u64 = rex_wb_; }' % (p, d, p, int(d) + 4, x, y); k += 1
        return k
    each(root, fn, 'i5407_two_words_two_loads')
PLAIN = re.compile(r'\b(REX_LOAD_|BANJO_HOT_STORE_)(U(?:8|16|32|64))(_C)?\(((?:l_|ll_)?r\d+)\.u32(?=[,)])')
@idea
def i5408_zero_displacement_shares_the_pointer(root):
    """`REX_LOAD_U32(r31.u32)` forms its address by itself: `mov w1, w11` (the register's low half as a number of its own), `ldr [base, w11, uxtw]`, and the store that follows through the same register makes `add x2, base, w11, uxtw`
    again. Where a value of a register is an address at least twice, its accesses without a displacement take the form with one (0): all of them share base + register. The same address."""
    def fn(L, a, b, nm, par):
        k = 0; do = set()
        for w in webs(L, a, b, par):
            P = [i for i, c, v in w.uses if c >= 0 and any(m.start(4) == c for m in PLAIN.finditer(strip_cmt(L[i])))]
            if not P: continue
            if len(P) + sum(1 for i, c, v in w.uses if look(strip_cmt(L[i]), c, v) == 'A') >= 2: do |= {(i, w.reg) for i in P}
        for i, r in do:
            t = strip_cmt(L[i]); n = PLAIN.sub(lambda m: '%sD_%s%s(REX_RQ(%s), 0' % (m.group(1), m.group(2), m.group(3) or '', r) if m.group(4) == r else m.group(0), t)
            if n != t: L[i] = n + L[i][len(t):]; k += 1
        return k
    each(root, fn, 'i5408_zero_displacement_shares_the_pointer')
SUMADB = re.compile(r'\b(REX_LOAD_U(?:8|16|32|64)\(|REX_PF_ARRAY\(|BANJO_HOT_STORE_U(?:8|16|32|64)(?:_C)?\(|REX_PREFETCH\()((?:l_|ll_)?r\d+)\.u32 \+ ((?:l_|ll_)?r\d+)\.u32(?=[,)])')
@idea
def i5410b_address_and_look_ahead_in_64_bits(root):
    """5410, and the look-ahead that starts from the same sum (REX_PF_ARRAY) is written with it, so that one sum serves both.
    `REX_LOAD_U32(a.u32 + b.u32)`, a and b wanted as 64 bits elsewhere (an address asm, a copy, a step behind an empty asm): the 32-bit sum needs each of them a second time (a second byte swap, a `mov w, w` a round for a loop's pointer).
    The sum is made of the whole registers and cut to 32 bits behind it: the same low half. Not where one of them is a shifted value (the shift folds into the 32-bit sum)."""
    def fn(L, a, b, nm, par):
        T = [i for i in range(a, b) if SUMADB.search(strip_cmt(L[i]))]
        if not T: return 0
        wide = {}; calc = set(); k = 0
        for w in webs(L, a, b, par):
            S = {look(strip_cmt(L[i]), c, v) for i, c, v in w.uses}
            for i, c, v in w.uses: wide[i, c] = bool(S & {'A', '6', 'W'}); 
            if any(CALC.match(strip_cmt(L[i])) for i in w.defs) and not S & {'A', '6', 'W'}: calc |= {(i, c) for i, c, v in w.uses}
        for i in T:
            t = strip_cmt(L[i])
            def f(m):
                x, y = (i, m.start(2)), (i, m.start(3))
                if x in calc or y in calc or not (wide.get(x) or wide.get(y)): return m.group(0)
                return '%s(u32)(%s.u64 + %s.u64)' % (m.group(1), m.group(2), m.group(3))
            n = SUMADB.sub(f, t)
            if n != t: L[i] = n + L[i][len(t):]; k += 1
        return k
    each(root, fn, 'i5410b_address_and_look_ahead_in_64_bits')
# ---- 5415: the odd word of a lane test
RANY = re.compile(r'\(\(const u64\*\)((?:l_|ctx\.)?v\d+)\.u8\)\[([01])\] \| \1\.u32\[([0-3])\]')
@idea
def i5415_odd_lane_as_half_a_doubleword(root):
    """`any of x, y, z set` = doubleword 1 | word 1 of the vector: GCC takes the word out by a lane move into a float register and an fmov (two instructions, two trips through the vector unit). Now the doubleword it is half of comes by
    one fmov, and the orr shifts the other half away: the same bits are asked."""
    n = 0
    def f(m):
        nonlocal n
        v, a, b = m.group(1), int(m.group(2)), int(m.group(3))
        if b // 2 == a: return m.group(0)
        n += 1; return '((const u64*)%s.u8)[%d] | ((const u64*)%s.u8)[%d] %s 32' % (v, a, v, 1 - a, '>>' if b & 1 else '<<')
    for p in HOT(root):
        t = rd(p); u = RANY.sub(f, t)
        if u != t: wr(p, u)
    print('i5415_odd_lane_as_half_a_doubleword: %d places' % n)
# ---- 5418: what only a site's rare miss needs is made there
@idea
def i5418_site_miss_makes_its_own_arguments(root):
    """A call through a pointer compares the site's word with the target; in front of that compare GCC's scheduler makes the arguments of the rare miss as well (`add x0, x11, :lo12:word; mov x2, x27`). Made by volatile asm in the
    miss's own arm they cannot move up: the same slot address, the same context."""
    p = root + '/app/generated/renut_pch.h'; t = rd(p); nl = '\r\n' if '\r\n' in t else '\n'; k = 0
    old = 'RexSiteFind(&rex_site_cache_, rex_site_t_, ctx, base)'
    i = t.find('#define REX_CALL_INDIRECT_FUNC_AT(function, site, x)'); j = t.find(old, i)
    if i >= 0 and 0 < j - i < 1200 and 'REX_SITE_MISS_' not in t:
        t = t[:j] + 'REX_SITE_MISS_(rex_site_cache_, rex_site_t_, ctx, base)' + t[j + len(old):]
        d = ['#if defined(__SWITCH__) && defined(__aarch64__)  // 5418: the miss\'s arguments are made in its own arm',
             '[[gnu::always_inline]] static inline PPCContext& rex_miss_ctx_(PPCContext& c) { PPCContext* p; __asm__ volatile("mov %0, %1" : "=r"(p) : "r"(&c)); return *p; }',
             '#define REX_SITE_MISS_(slot, t, c, b) RexSiteFind(({ uint64_t* rex_ms_; __asm__ volatile("adrp %0, %1\\n\\tadd %0, %0, :lo12:%1" : "=r"(rex_ms_) : "S"(&slot)); rex_ms_; }), t, rex_miss_ctx_(c), b)',
             '#else', '#define REX_SITE_MISS_(slot, t, c, b) RexSiteFind(&slot, t, c, b)', '#endif', '']
        t = t[:i] + nl.join(d) + t[i:]; k = 1; wr(p, t)
    print('i5418_site_miss_makes_its_own_arguments: %d places' % k)
# ---- 5422
R1DOWN = re.compile(r'^\tl_r1\.u64 = l_r1\.u64 - (\d+);'); R1UP = re.compile(r'^\tl_r1\.s64 = l_r1\.s64 \+ (\d+);\s*$')
R1RET = re.compile(r'\breturn\b'); R1TEST = re.compile(r'if \(s\.(?:Stopped|Open)\(\)\) return;')
def own_frame(L, a, b, par):
    if not re.search(r'\bPPCRegister& l_r1\b', par): return 0
    D = [i for i in range(a, b) if R1DOWN.match(strip_cmt(L[i]))]
    if len(D) != 1: return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok or not B[0].a <= D[0] < B[0].b or D[0] in INSIDE: return 0
    n = int(R1DOWN.match(strip_cmt(L[D[0]])).group(1)); st = [None] * len(B); st[0] = 'c'; W = [0]; E = {}
    while W:
        k = W.pop(); z = st[k]; y = B[k]
        for i in range(y.a, y.b):
            t = strip_cmt(L[i].rstrip('\r')); u = R1UP.match(t)
            if i == D[0]: z = 'o'; continue
            if u and int(u.group(1)) == n and i not in INSIDE:
                if z != 'o': return 0
                z = 'c'; E[i] = 'u'; continue
            if E.get(i, z) != z: return 0
            E[i] = z
            if z == 'c' and i > D[0] and re.search(r'(?<![\w.])l_r1(?: = |\.\w+ (?:[-+]?= ))|ctx, base', t): return 0
            if z == 'o' and R1RET.search(R1TEST.sub('', t)): return 0
        for q in y.succ:
            if st[q] is None: st[q] = z; W.append(q)
            elif st[q] != z: return 0
    new = {}; back = ' l_r1.u64 = m_r1.u64 + %d;' % n
    for i, z in E.items():
        if z == 'u': new[i] = '\t// 5422: r1 is what it was'; continue
        if z != 'o': continue
        l = L[i]; t = strip_cmt(l)
        if not re.search(r'(?<![\w.])l_r1\b', t): continue
        c = l[len(t):]; k = 0
        t, x = re.subn(r'(?<![\w.])l_r1 = ctx\.r1;(?: REX_STACK_RANGE\(l_r1\);)?', lambda m: m.group(0).replace('l_r1', 'm_r1') + back, t)
        def call(m):
            g = m.group(1)
            return m.group(0) if not g or not re.search(r'(?<![\w.])l_r1\b', g) else re.sub(r'(?<![\w.])l_r1\b', 'm_r1', m.group(0)) + back
        t = FCALL.sub(call, t)
        z = re.sub(r'(?<!\w)l_r1\.u64 = m_r1\.u64 \+ \d+;', '', t)
        if re.search(r'(?<![\w.])l_r1(?:\.\w+)? (?:[-+|&^]|<<|>>)?= ', z) or re.search(r'(?<![\w.])l_r1\b(?!\.[us]\d)', re.sub(r'REX_(?:RQ|R1Q|SD|STACK_RANGE)\(l_r1\)|ctx\.r1 = l_r1;|= l_r1;', '', z)): return 0
        new[i] = t.replace(back, '\0'); new[i] = re.sub(r'(?<![\w.])l_r1\b', 'm_r1', new[i]).replace('\0', back) + c
    if not any(z == 'u' for z in E.values()): return 0
    for i, t in new.items(): L[i] = t
    L[D[0]] = '\tm_r1.u64 = l_r1.u64 - %d;  // 5422' % n
    j = next(i for i in range(a, b) if L[i].startswith('\tPPC') and '{}' in L[i])
    L[j] = '\tPPCRegister m_r1{};  // 5422\n' + L[j]
    return 1
@idea
def i5422_a_members_frame_in_its_own_variable(root):
    """`l_r1 -= 96; .. l_r1 += 96;` in a member built in: the caller's r1 is a value that the member lowers, raises again and hands back; where one of its calls may change r1 the raised value is a new one on every way (`mov x7, x3` at the
    entry, `mov x3, x7` or `add x3, x3, #96` at each exit). The lowered r1 becomes a variable of the member; the caller's is left alone and only set again (lowered + 96) right behind what may have changed it. r1 holds the same number at every
    place that reads it."""
    each(root, lambda L, a, b, nm, par: own_frame(L, a, b, par), 'i5422_a_members_frame_in_its_own_variable')
# ---- 5424
ZDEF = re.compile(r'^\t((?:l_|ll_)?r\d+)\.u64 = (.*);(?: __asm__\("" : "\+r"\(\1\.u64\)\);)?\s*$')
ZSIMPLE = re.compile(r'(?:l_|ll_)?r\d+\.u32 (?:>> \d+|& (?:0x[0-9A-Fa-f]+u?|\d+))|\((?:l_|ll_)?r\d+\.u32 >> \d+\) & (?:0x[0-9A-Fa-f]+u?|\d+)|(?:l_|ll_)?r\d+\.u(?:8|16)(?: & (?:0x[0-9A-Fa-f]+u?|\d+))?|0x[0-9A-Fa-f]{1,8}u?|\d{1,9}u?|[1-3]\d{9}u')
def whole(v, i):
    """the bracket that opens at i closes at the end of v"""
    d = 0
    for j in range(i, len(v)):
        d += (v[j] == '(') - (v[j] == ')')
        if d == 0: return j == len(v) - 1
    return False
def zval(v):
    """the text of a value whose bits 32 to 63 are 0 whatever the registers hold"""
    while v[:1] == '(' and whole(v, 0): v = v[1:-1].strip()
    m = re.match(r'(?:REX_LOAD_(?:D_)?U(?:8|16|32)(?:_R)?|__builtin_rotateleft32|\((?:uint32_t|u32)\))\(', v)
    if m: return whole(v, m.end() - 1)
    m = re.match(r'REX_VALUE_LOAD\(', v)
    if m: return whole(v, m.end() - 1) and zval(v[m.end():-1])
    return bool(ZSIMPLE.fullmatch(v))
ZCOPY = re.compile(r'(?:l_|ll_)?r\d+\.[us]64'); ZPAIR = re.compile(r'^\t\{ const u(?:64 rex_w2_|32 rex_wa_) = [^;]*; ((?:l_|ll_)?r\d+)\.u64 = (?:rex_w2_ >> 32|rex_wa_); ((?:l_|ll_)?r\d+)\.u64 = (\(u32\)rex_w2_|rex_wb_|rex_w2_); \}')
PARNAME = re.compile(r'\bPPCRegister(&?) (?:__restrict )?((?:l_|ll_|t_)?r\d+)\b')
ADCALL = re.compile(r'\bf_sub_[0-9A-F]{8}\(ctx, base, s(?:, ([^;{}]*?))?\);')
def args_of(s):
    o = []; d = 0; c = ''
    for x in s or '':
        if x == ',' and d == 0: o.append(c.strip()); c = ''; continue
        d += (x in '(<{') - (x in ')>}'); c += x
    if c.strip(): o.append(c.strip())
    return o
class ZFile:
    """registers with bits 32 to 63 zero at each line of a copy's functions: forward over the blocks, through the members' parameters and back (the greatest solution: everything holds until a way says no)"""
    def __init__(z, L):
        z.L = L; z.F = {}; z.out = {}; z.inp = {}; z.pre = {}; z.Y = bodies(L)
        for a, b, nm, par in z.Y: z.F[nm] = None if nm in z.F else (a, b, par)
        for nm, f in z.F.items():
            P = [p.strip() for p in args_of(f[2])][3:] if f else []
            z.inp[nm] = [PARNAME.search(p).group(2) if PARNAME.search(p) and '=' not in p else None for p in P]; z.out[nm] = {r for r, p in zip(z.inp[nm], P) if r and '&' in p}
        z.zin = {nm: set(x for x in v if x) for nm, v in z.inp.items()}; z.B = {}
        for nm, f in z.F.items():
            for _ in z.Y.hold([f] if f else ()):
                B, lab, ok = blocks(L, f[0], f[1], f[2]); z.B[nm] = (B, ok, frozenset(INSIDE), shared_names(L, f[0], f[1], f[2]) | set(REG.findall(f[2])))
        ch = True
        while ch:
            ch = False; z.at = {}
            for nm, f in z.F.items():
                for _ in z.Y.hold([f] if f else ()): ch |= z.run(nm)
    def lines(z):
        """(line, what holds in front of it) for every line the walk reached, its body in hand"""
        for a, b, _ in z.Y.hold(f for f in z.F.values() if f): yield from ((i, z.at[i]) for i in range(a, b) if i in z.at)
    def run(z, nm):
        global INSIDE
        L = z.L; a, b, par = z.F[nm]; B, ok, ins, sh = z.B[nm]; ch = False
        if not ok:   # a graph we do not know: nothing is known in it, about what it hands on or gives back
            ch = bool(z.out[nm]); z.out[nm] = set()
            for i in range(a, b): ch |= z.calls(strip_cmt(L[i]), frozenset(), False)[1]
            return ch
        n = len(B); IN = [None] * n; IN[0] = frozenset(z.zin[nm]); W = [0]
        def step(i, Z, last=False):
            c = False; h = z.pre.get(i)
            if h is None:
                l = ln(L, i); t = strip_cmt(l.rstrip('\r')); h = z.pre[i] = (t, None, None) if not t.strip() or t.startswith('\ts.Hit') or t.startswith('//') else (t, ZDEF.match(t) if i not in ins else None, frozenset(rw(l)[2]) | frozenset(rw_here(l)[2]) | bare(t) | (sh if 'ctx, base' in t or 'CALL' in t else frozenset()))
            t, m, w = h
            if w is None: return Z, c
            w = set(w); add = set()
            if last and re.search(r'\breturn\b', re.sub(r'if \(s\.(?:Stopped|Open)\(\)\) return;', '', t)):
                gone = {r for r in z.out[nm] if r not in Z or r in w}
                if gone: z.out[nm] -= gone; c = True
            if m:
                v = m.group(2).strip(); w.add(m.group(1))
                if zval(v) or ZCOPY.fullmatch(v) and v.split('.')[0] in Z: add.add(m.group(1))
            elif i not in ins:
                p = ZPAIR.match(t)
                if p:
                    w |= {p.group(1), p.group(2)}; add.add(p.group(1))
                    if p.group(3) != 'rex_w2_': add.add(p.group(2))
                elif 'f_sub_' in t:
                    k, d = z.calls(t, Z, last); c |= d; add |= k
            elif 'f_sub_' in t and last: c |= z.calls(t, frozenset(), True)[1]
            return frozenset((Z - w) | add), c
        while W:
            k = W.pop(); Z = IN[k]
            for i in range(B[k].a, B[k].b): Z = step(i, Z)[0]
            for q in B[k].succ:
                y = Z if IN[q] is None else IN[q] & Z
                if y != IN[q]: IN[q] = y; W.append(q)
        for k in range(n):
            Z = IN[k]
            for i in range(B[k].a, B[k].b):
                if Z is None:
                    if 'f_sub_' in L[i]: ch |= z.calls(strip_cmt(L[i]), frozenset(), True)[1]
                    continue
                z.at[i] = Z; Z, c = step(i, Z, True); ch |= c
        if n and IN[n - 1] is not None and ('if (' in L[b - 1] or not re.match(r'^\t(?:goto \w+;|return;|\{.*\breturn; \})', strip_cmt(L[b - 1]))):   # the closing brace is a way out too (behind `{ f_sub_X(...); if (s.Stopped()) return; }` and behind a jump with a test as well)
            gone = {r for r in z.out[nm] if r not in Z}
            if gone: z.out[nm] -= gone; ch = True
        return ch
    def calls(z, t, Z, note):
        """the members called in line t: (registers whose upper half is zero behind it, something changed)"""
        add = None; ch = False
        for m in ADCALL.finditer(t):
            nm = m.group(0)[:14]; A = args_of(m.group(1)); P = z.inp.get(nm); pre = t[:m.start()]
            if P is None or z.F.get(nm) is None: add = set(); continue
            if A and len(A) < len(P): A += [''] * (len(P) - len(A))
            for x, r in zip(A if A else [''] * len(P), P):
                if r and r in z.zin[nm] and (x not in Z or re.search(r'(?<![\w.])%s(?:\.\w+)? [-+|&^<>]*= ' % re.escape(x), pre)): z.zin[nm].discard(r); ch = True
            back = {x for x, r in zip(A, P) if r and r in z.out[nm] and re.fullmatch(r'(?:l_|ll_)?r\d+', x) and A.count(x) == 1}
            rest = pre + t[m.end():]; back = {x for x in back if not re.search(r'(?<![\w.])%s(?:\.\w+)? [-+|&^<>]*= ' % re.escape(x), rest)}
            add = back if add is None else add & back
        if add and re.search(r'\belse\b', t) and t.count('f_sub_') != len(re.split(r'\belse\b', t)): add = set()
        return add or set(), ch
_RQ = re.compile(r'\bREX_RQ\(((?:l_|ll_)?r\d+)\)'); _R1 = re.compile(r'\bREX_(?:R1\((l_r1)\.u32\)|RQ\((l_r1)\))')
# ---- 5425
CUT_ILC = False   # 5426: an interlocked add's `ea = r.u32;` is an address as well
CUTDEF = re.compile(r'^\t((?:l_|ll_)?r\d+)\.([us])64 = (-\d+|(?:l_|ll_)?r\d+\.[us]64(?: [-+] (?:-?\d+|(?:l_|ll_)?r\d+\.[us]64))?);((?: __asm__\("" : "\+r"\(\1\.u64\)\);)?)(?=\s*(?://.*)?$)')
def cut_low(L, a, b, nm, par):
    global PARAMS
    T = [i for i in range(a, b) if CUTDEF.match(strip_cmt(L[i]).rstrip())]
    if not T: return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return 0
    sh = shared_names(L, a, b, par); PARAMS = frozenset(REG.findall(par)); at = {j: k for k, y in enumerate(B) for j in range(y.a, y.b)}; k = 0; pay = set()
    for w in webs(L, a, b, par):
        if any(look(strip_cmt(L[i]), c, v) == 'A' or CUT_ILC and i + 1 < b and _ZI.match(strip_cmt(L[i])) and 'REX_INTERLOCKED_ADD(' in L[i + 1] for i, c, v in w.uses): pay |= set(w.defs)
    ins = frozenset(INSIDE); new = {}
    for i in T:
        m = CUTDEF.match(strip_cmt(L[i]).rstrip()); r, x = m.group(1), m.group(3)
        if i not in pay or i in ins or i not in at or r in ('l_r1', 'r1') or re.search(r'\bl?_?r1\b', x) or not low_only_from(L, B, at, i, r, sh | PARAMS): continue
        c = L[i][len(strip_cmt(L[i]).rstrip()):]
        new[i] = '\t%s.u64 = %s;%s%s' % (r, '%du' % (int(x) % 2**32) if x[0] == '-' else '(u32)(%s)' % x, m.group(4), c)
    for i, t in new.items(): L[i] = t; k += 1
    return k
_ZF = re.compile(r'\bREX_(LOAD_UNALIGNED_D|STACK_VEC|ADDR_D|PF_AHEAD_D)\(((?:l_|ll_)?r\d+)\.u32, '); _ZI = re.compile(r'^\tea = ((?:l_|ll_)?r\d+)\.u32;\s*$'); _ZJ = re.compile(r'^(\tREX_INTERLOCKED_ADD\((?:l_|ll_)?r\d+, (?:l_|ll_)?r\d+, reserved, )ea, ')
# ---- 5427
SWT_USE = re.compile(r'\bREX_(BSWAP128|LOAD_UNALIGNED|LOAD_UNALIGNED_D)\(')
SWT_CALL = re.compile(r'\bctx, base\b|\bREX_CALL_INDIRECT|\bREX_PROMOTED_CALL|\bREX_BULK_|\bPPC_CALL|\bREX_DCBZ_RUN')
def _close(t, i):
    '''the index behind the bracket that closes the one at t[i]'''
    n = 0
    while i < len(t):
        n += (t[i] == '(') - (t[i] == ')'); i += 1
        if n == 0: return i
    return -1
def swt_line(l):
    '''the line with its reversals by the table in rex_swt'''
    out = ''; p = 0; k = 0
    while True:
        m = SWT_USE.search(l, p)
        if not m: return out + l[p:], k
        e = _close(l, m.end() - 1)
        if e < 0: return out + l[p:], k
        out += l[p:m.start()] + 'REX_%s_BY(' % m.group(1); q, z = swt_line(l[m.end():e - 1]); out += q + ', rex_swt)'; p = e; k += 1 + z
def swt_loops(B):
    '''the natural loops (header -> blocks), by dominators'''
    n = len(B); order = []; seen = set(); st = [(0, iter(B[0].succ))]; seen.add(0)
    while st:
        x, it = st[-1]
        for y in it:
            if y not in seen: seen.add(y); st.append((y, iter(B[y].succ))); break
        else: order.append(x); st.pop()
    order.reverse(); num = {x: i for i, x in enumerate(order)}; dom = {0: 0}; ch = True
    def meet(x, y):
        while x != y:
            while num[x] > num[y]: x = dom[x]
            while num[y] > num[x]: y = dom[y]
        return x
    while ch:
        ch = False
        for x in order[1:]:
            P = [p for p in B[x].pred if p in dom]; d = P[0]
            for p in P[1:]: d = meet(d, p)
            if dom.get(x) != d: dom[x] = d; ch = True
    def under(x, h):
        while x != h:
            if x == 0: return False
            x = dom[x]
        return True
    R = {}
    for x in order:
        for h in B[x].succ:
            if h in num and under(x, h):
                S = R.setdefault(h, {h}); w = [x]
                while w:
                    q = w.pop()
                    if q not in S and q in num: S.add(q); w += B[q].pred
    return R, set(order)
SWT_BACK = [False]
VSET = re.compile(r'^\tsimde_mm_store_si128\(\(simde__m128i\*\)((?:l_|ll_|ctx\.)?v\d+)\.u8, (.*)\);\s*$'); UVSET = re.compile(r'^\t(rex_\w+) = (REX_(?:LOAD_UNALIGNED(?:_D)?|BSWAP128)\(.*\));\s*$')
VTAKE = re.compile(r'\bREX_BSWAP128\(simde_mm_load_si128\(\(simde__m128i\*\)((?:l_|ll_|ctx\.)?v\d+)\.u8\)\)')
def swt_back(L, B, U):
    '''the reversals that GCC makes away with by itself: a value that was turned round as it came in and is turned round again as it goes out (tbl of tbl by the same known table is the value)'''
    G = set()
    for y in B:
        src = {}
        for i in range(y.a, y.b):
            t = strip_cmt(L[i]).rstrip()
            for x in VTAKE.findall(t):
                if x in src and i in U: G.add(i); G.add(src[x])
            if '\n' in L[i] or SWT_CALL.search(t): src = {}; continue
            m = VSET.match(t) or UVSET.match(t)
            if m:
                e = m.group(2)
                if i in U and re.match(r'REX_(?:LOAD_UNALIGNED(?:_D)?|BSWAP128)\(', e) and _close(e, e.index('(')) == len(e): src[m.group(1)] = i
                elif e in src: src[m.group(1)] = src[e]
                else: src.pop(m.group(1), None)
            else:
                for x in list(src):
                    if re.search(r'(?<![\w.])%s\b' % re.escape(x), t) and not VTAKE.search(t): src.pop(x)
    return G
def swt_body(L, a, b, nm, par):
    U = {i for i in range(a, b) if SWT_USE.search(strip_cmt(L[i])) and not L[i].lstrip().startswith(('//', '#'))}
    if len(U) < 2: return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return 0
    if SWT_BACK[0]: U -= swt_back(L, B, U)
    ins = set(INSIDE); call = {i for i in range(a, b) if SWT_CALL.search(strip_cmt(L[i]))}; pp = {i for i in range(a, b) if L[i].startswith('#')}
    if pp and any(i in U for y in B for i in range(y.a, y.b) if any(p in range(y.a, i) for p in pp) and _in_pp(L, a, i)): U = {i for i in U if not _in_pp(L, a, i)}
    U = {i for i in U if i not in call}; cb = [any(i in call for i in range(y.a, y.b)) for y in B]; ub = [[i for i in range(y.a, y.b) if i in U] for y in B]
    R, live = swt_loops(B); front = {}   # block -> its end loads the table (in front of a loop without calls)
    good = [(h, S) for h, S in R.items() if h != 0 and not any(cb[x] for x in S) and any(ub[x] for x in S)]
    top = [(h, S) for h, S in good if not any(S < S2 for h2, S2 in good)]
    for h, S in top:
        for p in B[h].pred:
            if p not in S and p in live: front[p] = 1
    n = len(B); need = set()
    def walk(av, y, put):
        '''through block y with the table there (av) or not; put: the uses that load it themselves'''
        for i in range(B[y].a, B[y].b):
            if i in call: av = False
            elif i in put: av = True
        return av or y in front
    def flow(put):
        out = [True] * n; ch = True
        while ch:
            ch = False
            for y in range(n):
                if y not in live: continue
                i = y != 0 and all(out[p] for p in B[y].pred if p in live); o = walk(i, y, put)
                if o != out[y]: out[y] = o; ch = True
        return [y != 0 and y in live and all(out[p] for p in B[y].pred if p in live) for y in range(n)]
    def served(y, i):
        '''how many uses a table loaded in front of line i of block y serves until the next call, on some way'''
        k = 0; seen = set(); w = [(y, i)]
        while w:
            z, j = w.pop(); stop = False
            for x in range(j, B[z].b):
                if x in call: stop = True; break
                if x in U: k += 1
            if not stop:
                for q in B[z].succ:
                    if q not in seen: seen.add(q); w.append((q, B[q].a))
        return k
    put = set(); lone = set()
    while True:
        In = flow(put); new = None
        for y in range(n):
            if y not in live: continue
            av = In[y]
            for i in range(B[y].a, B[y].b):
                if i in call: av = False
                elif i in put: av = True
                elif i in U and not av and i not in lone:
                    if i not in ins and served(y, i) >= 2: new = i
                    else: lone.add(i)
                    if new is not None: break
            if new is not None: break
        if new is None: break
        put.add(new)
    In = flow(put); k = 0; used = False; E = {}
    for y in range(n):
        if y not in live: continue
        av = In[y]
        for i in range(B[y].a, B[y].b):
            if i in call: av = False
            elif i in put: av = True
            if i in U and av:
                t, c = swt_line(strip_cmt(L[i])); E[i] = ('\trex_swt = REX_SWAP_TABLE(%d);\n' % i if i in put else '') + t + L[i][len(strip_cmt(L[i])):]; k += c
    if not k: return 0
    for y in front:
        x = B[y].b - 1
        while x > B[y].a and not L[x].strip(): x -= 1
        g = '\trex_swt = REX_SWAP_TABLE(%d);' % (x + 100000)
        if B[y].term in ('cgoto', 'goto'): E[x] = g + '\n' + E.get(x, L[x])
        elif B[y].term == 'fall' or B[y].term is None:
            if GOTO.search(strip_cmt(L[x])): return 0
            E[x] = E.get(x, L[x]) + '\n' + g
    for i, t in E.items(): L[i] = t
    L[a] = '\tsimde__m128i rex_swt{};  // 5427\n' + L[a]
    return k
def _in_pp(L, a, i):
    d = 0
    for j in range(a, i):
        if L[j].startswith('#if'): d += 1
        elif L[j].startswith('#endif'): d -= 1
    return d > 0
def swt_macros(root):
    p = PCH(root); s = rd(p); at = '// end of batch 8 idea 356/357: REX_BSWAP128 as REV64 + EXT'; assert s.count(at) == 1
    s = s.replace(at, at + '''
// 5427: the reversal's table as a value of its own (N: another one at each place, so that two of them are never made one again)
#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(REX_BSWAP128_TABLE)
template <int N> [[gnu::always_inline]] static inline simde__m128i RexSwapTable() noexcept {
  uint8x16_t t = {15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0};
  __asm__("" : "+w"(t) : "i"(N));
  return simde__m128i_from_neon_u8(t);
}
#define REX_SWAP_TABLE(n) RexSwapTable<n>()
#define REX_BSWAP128_BY(v, t) simde__m128i_from_neon_u8(vqtbl1q_u8(simde__m128i_to_neon_u8(v), simde__m128i_to_neon_u8(t)))
#else
#define REX_SWAP_TABLE(n) simde_mm_setzero_si128()
#define REX_BSWAP128_BY(v, t) REX_BSWAP128(v)
#endif
#define REX_LOAD_UNALIGNED_BY(ea, t) REX_BSWAP128_BY(rex::ppc::LoadBlockUnaligned(base, (u32)(ea)), t)
#define REX_LOAD_UNALIGNED_D_BY(r, d, t) REX_BSWAP128_BY(simde_mm_loadu_si128((const simde__m128i*)REX_ADDR_D(r, d)), t)
'''); wr(p, s)
@idea
def i5427_swap_table_loaded_once_a_stretch(root):
    """A 16-byte reversal is one table look-up (rev64 + ext made one by GCC) whose table comes from the constants. GCC keeps one value of it for the whole function; as that lives over calls it gets no
    register and is loaded again for every store. Here every stretch without calls that turns two vectors or more round loads it once, in front of a loop without calls where the loop turns some, into a value of its own."""
    swt_macros(root); each(root, swt_body, 'i5427_swap_table_loaded_once_a_stretch')
@idea
def i5427b_not_where_a_reversal_meets_its_own(root):
    """5427, but a value that comes in reversed and goes out reversed in the same block keeps the known table: GCC folds the two into nothing there, which it cannot with a table it does not know."""
    SWT_BACK[0] = True
    try: IDEAS['i5427_swap_table_loaded_once_a_stretch'](root)
    finally: SWT_BACK[0] = False
REC = []   # (body, line, register): for the home tools
# ---- 5430: 5404 by definition instead of web
LOADDEF2 = re.compile(r'^(\t((?:l_|ll_)?r\d+)\.u64 = )(REX_LOAD_(?:D_)?U(?:8|16|32)(?:_R)?\([^;]*\));')
PAIRDEF2 = re.compile(r'^(\t\{ const u32 rex_wa_ = REX_LOAD_D_U32\([^;]*\), rex_wb_ = REX_LOAD_D_U32\([^;]*\);) ((?:l_|ll_)?r\d+)\.u64 = rex_wa_; ((?:l_|ll_)?r\d+)\.u64 = rex_wb_; \}')
def looks_from(L, B, at, i, r, ins, cap=700):
    """the ways the value line i gives register r is looked at up to its next whole write on every way: letters of look(), with '3' as well for the address of a store that asks its card, and for a signed order against 0"""
    rx = re.compile(r'(?<![\w.])(?:ctx\.)?%s\b(?:\.(\w+))?' % re.escape(r)); seen = set(); st = [(i + 1, at[i])]; S = set(); n = 0
    while st:
        j, k = st.pop()
        if (j, k) in seen: continue
        seen.add((j, k)); y = B[k]; stop = False
        while j < y.b:
            t = strip_cmt(L[j]); n += 1
            if n > cap: return S
            if r in t and not t.startswith('\tREX_STACK_RANGE('):
                m = re.match(r'^\t%s\.[us]64 = ([^;{}]*);' % re.escape(r), t) if j not in ins else None
                for g in rx.finditer(t):
                    if m and g.start() < m.start(1): continue
                    c = g.start(); v = g.group(1); w = look(t, c, v); S.add(w)
                    if w == 'A' and re.search(r'BANJO_HOT_STORE_\w*_C\(REX_RQ\($', t[:c]): S.add('3')
                    if w == 'Z' and v == 's32' and re.search(r'compare<int32_t>', t):
                        cr = re.search(r'(cr\d)\.compare', t)
                        if cr:
                            for q in range(j, min(j + 12, y.b)):
                                u = strip_cmt(L[q])
                                if q > j and cr.group(1) + '.compare' in u: break
                                if re.search(r'\b%s\.(?:lt|gt|ge|le)\b' % cr.group(1), u): S.add('3'); break
                if m: stop = True; break
            j += 1
        if stop: continue
        for q in y.succ: st.append((B[q].a, q))
    return S
def one_width2(L, a, b, nm, par):
    C = [i for i in range(a, b) if LOADDEF2.match(L[i]) or 'rex_wa_' in L[i] and PAIRDEF2.match(L[i])]
    if not C: return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return 0
    ins = set(INSIDE); at = {j: k for k, y in enumerate(B) for j in range(y.a, y.b)}; n = 0; E = {}
    both = lambda S: S & {'3', 'P'} and S & {'A', '6', 'W'}
    for i in C:
        if i in ins or i not in at: continue
        m = LOADDEF2.match(L[i])
        if m:
            if both(looks_from(L, B, at, i, m.group(2), ins)): E[i] = LOADDEF2.sub(r'\1REX_VALUE_LOAD(\3);', L[i], 1); n += 1; REC.append((nm, i, m.group(2), 1))
            continue
        m = PAIRDEF2.match(L[i]); x, y = m.group(2), m.group(3)
        if x == y: continue
        p, q = both(looks_from(L, B, at, i, x, ins)), both(looks_from(L, B, at, i, y, ins))
        if not (p or q): continue
        E[i] = PAIRDEF2.sub(lambda z: '%s %s.u64 = %s; %s.u64 = %s; }' % (z.group(1), x, 'REX_VALUE_LOAD(rex_wa_)' if p else 'rex_wa_', y, 'REX_VALUE_LOAD(rex_wb_)' if q else 'rex_wb_'), L[i], 1); n += 1; REC.append((nm, i, x, 1))
    for i, t in E.items(): L[i] = t
    return n
@idea
def i5407b_two_words_two_loads_one_width(root):
    """5407, and 5430's rule for its two loads (GCC swapped each of the two words once for each width) and only for them"""
    def pairs_only(L, a, b, nm, par):
        k = [i for i in range(a, b) if 'rex_wa_' in L[i]]
        if not k: return 0
        X = {i: L[i] for i in range(a, b)}; one_width2(L, a, b, nm, par)
        for i in X:
            if i not in k: L[i] = X[i]
        return sum(L[i] != X[i] for i in k)
    IDEAS['i5407_two_words_two_loads'](root); each(root, pairs_only, 'i5407b_two_words_two_loads_one_width')
# ---- 5432
PFARR = re.compile(r'^\tREX_PF_ARRAY(?:_VIA|_REL)?\(([^,;]*), 0x[0-9A-F]+u?,[^;]*\);\s*(?://.*)?$')
PLAINLD = re.compile(r'^\t((?:l_|ll_)?r\d+)\.u64 = (?:REX_VALUE_LOAD\()?REX_LOAD_(?:D_)?U32\(([^;]*)\)\)?;')
def pf_behind(L, a, b, nm, par):
    n = 0; i = a
    while i < b:
        m = PFARR.match(L[i].rstrip('\r'))
        if not m: i += 1; continue
        ea = m.group(1).strip(); R = set(REG.findall(L[i])); j = i + 1; hit = None
        while j < min(b, i + 6):
            t = strip_cmt(L[j]).rstrip()
            if not t.strip(): j += 1; continue
            if LABEL.match(L[j]) or 'goto ' in t or 'return' in t or 'ctx, base' in t or '{' in t or t.startswith('#') or 'STORE' in t or 's.Hit' in t: break
            q = PLAINLD.match(t); W = rw(L[j])[2]
            if q and q.group(2).strip() == ea and '.u32 + ' in ea and not re.search(r'\+ 0$', ea) and not (W & R): hit = j; break
            if W & R: break
            j += 1
        if hit is None: i += 1; continue
        l = L.pop(i); L.insert(hit, l); n += 1; REC.append((nm, i, ea, 1)); i = hit + 1
    return n
@idea
def i5432_look_ahead_behind_the_load_it_starts_from(root):
    """REX_PF_ARRAY(ea, .., step, ..) keeps the page of ea and takes the low bits of ea + step (mov w1, w0; bfxil w1, w2, #0, #12) and stands in front of the game's load from ea, which still needs ea: hence the copy. Behind that load the
    register may be changed in place. Exact: a prefetch and its guarded look (a fault there is caught) change nothing the game sees; between the two places nothing is written; the registers it names are not changed by what it moves over."""
    each(root, pf_behind, 'i5432_look_ahead_behind_the_load_it_starts_from')
@idea
def i5434b_two_looks_one_select(root):
    """5434, and the select is an instruction of its own (an asm): GCC made a jump of it again."""
    N = 'i5434b_two_looks_one_select'; p = root + '/app/generated/renut_pch.h'; s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    m = re.search(r'#define REX_PF_ARRAY_VIA\(ea, site, a, ao, b, field, vo\) REX_PF_IF_[^\r\n]*', s)
    if not m: print(N + ': 0 places (no macro)'); return
    new = nl.join(['#if defined(__SWITCH__) && defined(__aarch64__) && !defined(RENUT_MISS_CENSUS)', '// batch 10, 5434b: a word looked at through its host address (rex_pf_peek_)',
        '[[gnu::always_inline]] static inline u32 rex_pf_peek_h_(const uint8_t* h) {', '  u32 v;',
        '  __asm__("1:\\tldr %w0, %1\\n\\t.pushsection rex_spec_load, \\"a\\", %%progbits\\n\\t.balign 4\\n\\t.word 1b - .\\n\\t.popsection" : "=r"(v) : "m"(*(const u32*)h));', '  return __builtin_bswap32(v);', '}',
        '#define REX_PF_ARRAY_VIA(ea, site, a, ao, b, field, vo) REX_PF_IF_(site, { static_assert((a) >= (b) && (b) > 0 && (a) <= 256); const uint8_t* rex_pg_ = (const uint8_t*)REX_ADDR_D(ea, 0); '
        '__asm__("cmp %w1, %2\\n\\tcsel %0, %0, %3, ls" : "+r"(rex_pg_) : "r"((u32)(ea) & 0xFFFu), "I"(0xFFF - (a)), "r"((const uint8_t*)&ctx) : "cc"); '
        'rex_pf_lines_(base, rex_pf_peek_h_(rex_pg_ + (a)), REX_PF_UNP_ ao); rex_pf_list_(base, rex_pf_peek_h_(rex_pg_ + (b)), (field), REX_PF_UNP_ vo); })', '#else', m.group(0), '#endif'])
    wr(p, s[:m.start()] + new + s[m.end():]); n = 0
    for f in HOT(root):
        t = rd(f); u, k = re.subn(r'\bREX_PF_ARRAY_VIA\((\w+)\.u32 \+ 0, ', r'REX_PF_ARRAY_VIA(REX_RQ(\1), ', t); c = u.count('REX_PF_ARRAY_VIA(')
        if k: wr(f, u)
        n += c
    print(N + ': %d places' % n)
@idea
def i5435_guess_masked_by_its_sign(root):
    """The look at a guessed pointer's link asked whether p lies in the physical views and on a multiple of 4 (three constants, a branch and a select). All that has to be kept from the look are null pointers and small numbers: p + link, masked by its own sign (add; and with
    asr #31): 0, small negative numbers and everything below 0x80000000 look at the word at 0 as before. Exact: a guarded look for a prefetch; a fault there is caught as before."""
    pch_sub(root, 'i5435_guess_masked_by_its_sign', [('{ u32 at_ = rex_pf_object_(p) ? p + link : 0u; __asm__("" : "+r"(at_));', '{ u32 at_ = p + link; at_ &= (u32)((int32_t)at_ >> 31); __asm__("" : "+r"(at_));')])
@idea
def i5402e_every_pointer_and_the_lists_next(root):
    """An access hands its register to the address asm as 64 bits (809), but silent tests, frame vectors, prefetches ahead and REX_PREFETCH_GUEST (the next object of a list) still hand over 32: GCC takes the two for different values and makes the same
    address (and, for a loaded pointer, the byte swap) twice. They hand over the 64-bit register too; the asm reads the low half only, so it is the same address. The frame (REX_R1) stays as it is: its wide form made GCC lay a loop out twice.
    The idea is agent Q's (809c); this is its form for the pch and the hot copies alone."""
    N = 'i5402e_every_pointer_and_the_lists_next'; p = PCH(root); s = rd(p); d = re.findall(r'^#define REX_RQ\(r\) [^\r\n]*\r?\n', s, re.M)
    _5402(root, N, False)
    if not any('RexR64{' in x for x in d): print(N + ': 0 places more'); return
    for x in d:
        e = x[len(x.rstrip('\r\n')):]; w = 'RexR64{' in x
        new = ['// batch 9, 5402e: a list\'s next object, prefetched from its register'] + (['#if defined(SASRT_HOT_PREFETCH_OFF)', '#define REX_PREFETCH_GUEST_Q(r) ((void)0)', '#define REX_PREFETCH_GUEST_QD(r, d) ((void)0)', '#else', '#define REX_PREFETCH_GUEST_Q(r) __builtin_prefetch(REX_ADDR_D(REX_RQ(r), 0))',
             '#define REX_PREFETCH_GUEST_QD(r, d) __builtin_prefetch((const uint8_t*)REX_ADDR_D(REX_RQ(r), 0) + (d))  // port 1858: another line of it', '#endif'] if w
            else ['#define REX_PREFETCH_GUEST_Q(r) REX_PREFETCH_GUEST((r).u32)', '#define REX_PREFETCH_GUEST_QD(r, d) REX_PREFETCH_GUEST((r).u32 + (d))'])
        s = s.replace(x, x + e.join(new) + e, 1)
    wr(p, s); n = 0
    for f in HOT(root):
        t, k = re.subn(r'\bREX_PREFETCH_GUEST\(((?:l_|ll_)?r\d+)\.u32\)', r'REX_PREFETCH_GUEST_Q(\1)', rd(f))
        t, j = re.subn(r'\bREX_PREFETCH_GUEST\(((?:l_|ll_)?r\d+)\.u32 ([+-]) (\d+)\)', lambda m: 'REX_PREFETCH_GUEST_QD(%s, %s%s)' % (m.group(1), m.group(2).strip('+'), m.group(3)), t); k += j
        if k: wr(f, t); n += k
    print(N + ': %d places more' % n)
# ---- 5439
SWS = re.compile(r'^\t+const auto s_(\w+) = (l_\w+|ctx\.\w+); (l_\w+|ctx\.\w+) = (\w+);\r?$')
QUIET_MACROS = frozenset('''REX_FUNC_PROLOGUE REX_RQ REX_KA REX_R1 REX_LOAD_U8 REX_LOAD_U16 REX_LOAD_U32 REX_LOAD_U64 REX_LOAD_D_U8 REX_LOAD_D_U16 REX_LOAD_D_U32 REX_LOAD_D_U64 REX_VALUE_LOAD
REX_CARD REX_CARD_FLUSH REX_CARD_RUN_DECL REX_PF_TRAIL REX_PF_TRAIL2 REX_PF_AHEAD_D REX_PF_AHEAD REX_PREFETCH REX_PREFETCH_GUEST REX_LOOP_BARRIER REX_LOOP_BARRIER_W REX_LOOP_IN REX_LOOP_OUT REX_PROMOTED_CALL REX_PROMOTED_IS
BANJO_HOT_STORE_U8 BANJO_HOT_STORE_U16 BANJO_HOT_STORE_U32 BANJO_HOT_STORE_U64 BANJO_HOT_STORE_D_U8 BANJO_HOT_STORE_D_U16 BANJO_HOT_STORE_D_U32 BANJO_HOT_STORE_D_U64 BANJO_HOT_STORE_U8_C BANJO_HOT_STORE_U16_C
BANJO_HOT_STORE_U32_C BANJO_HOT_STORE_U64_C BANJO_HOT_STORE_D_U8_C BANJO_HOT_STORE_D_U16_C BANJO_HOT_STORE_D_U32_C BANJO_HOT_STORE_D_U64_C REX_SILENT_D_U32 REX_SILENT_U32 REX_STACK_RANGE REX_DEAD_SAVE REX_DEAD_LR_SAVE REX_CHAIN_STORE
REX_LR_READ REX_LR_WRITE_SAME REX_LOAD_D_U32_R REX_LOAD_D_U64_R REX_LOAD_U32_R REX_LOAD_U64_R REX_FMULS REX_FADDS REX_FSUBS REX_FMADDS REX_FMSUBS REX_FNMSUBS REX_FNMADDS REX_LOAD_D_F32 REX_LOAD_F32 REX_LOAD_D_F64ANY BANJO_HOT_STORE_D_F32BE_C
BANJO_HOT_STORE_D_F32BE BANJO_HOT_STORE_F32BE_C BANJO_HOT_STORE_F32BE REX_RO_CFG_U32'''.split())
MCALL = re.compile(r'\b(f_\w+)\(ctx, base, s(?:, ([^;{}]*?))?\);')
def quiet_member(B, f, seen, own=()):
    """the member and all it inlines: no word of the context's fields named in own, no macro that is not known, no call but of such members"""
    if f in seen: return True
    if f not in B: return False
    seen.add(f); t = '\n'.join(strip_cmt(l) for l in B[f])
    for m in MCALL.finditer(t):
        if not quiet_member(B, m.group(1), seen, own): return False
    t = MCALL.sub(';', t)
    t = re.sub(r'\bctx\.(?!(?:%s)\b)(?:[rfv]\d+|cr\d|ctr|xer|lr|fpscr)\b' % '|'.join([x.split('_')[-1] for x in own] or ['-']), 'field', t)
    if re.search(r'\bctx\b|\bNative\b|\bbanjo::hand\b|\bsub_[0-9A-F]{8}\s*\(|\basm\b', t): return False
    return all(x in QUIET_MACROS for x in re.findall(r'\b([A-Z][A-Z0-9_]{3,})\(', t))
def arms_of(t):
    """`if (c) [[..]] { A } else if (c) [[..]] { B } else [[..]] { C }` -> [(start, end of the text inside the braces)] or None"""
    out = []; i = 0
    while True:
        m = re.compile(r'\s*(?:if \((?:[^()]|\((?:[^()]|\([^()]*\))*\))*\) ?|)(?:\[\[(?:un)?likely\]\] ?)?\{').match(t, i)
        if not m: return None
        d = 1; k = m.end()
        while d and k < len(t): d += (t[k] == '{') - (t[k] == '}'); k += 1
        if d: return None
        out.append((m.end(), k - 1)); r = t[k:]
        if not r.strip(): return out
        e = re.match(r' else ?', r)
        if not e or not t[i:m.end()].lstrip().startswith('if'): return None
        i = k + e.end()
@idea
def i5439_tail_jump_swaps_where_it_leaves(root):
    """`{ s_r11 = l_r11; l_r11 = r11; (cr6, ctr, xer too) if (target is A) { f_sub_A(..) } else { the call through the pointer } l_r11 = s_r11; .. }`: a tail jump hands the target the registers it might read and puts back what the context held. An
    inlined target that makes no call and never names the context cannot see them: the swap stands in the other arms only (five loads, five stores to set, five to put back). Exact: in that arm nothing reads or writes these fields between
    the swap and its undoing; the other arms do what they did. Kin of P's 600b (which looks for `ctx.X = l_X;` and not for a register that is a reference to the context's own)."""
    n = 0
    for p in HOT(root):
        s = rd(p)
        if 'const auto s_' not in s: continue
        L = s.split('\n'); B = {}; bs = bodies(L); k0 = n
        for a, b, nm, par in bs: B[nm] = L[a:b]
        for a, b, nm, par in bs:
            i = a
            while i < b:
                m = SWS.match(L[i])
                if not m: i += 1; continue
                j = i; R = []
                while SWS.match(L[j]): R.append(SWS.match(L[j]).groups()); j += 1
                x = j; t = L[x].rstrip('\r'); e = x + 1 + len(R); i0 = i; i = j + 1
                if L[i0 - 1].strip() != '{' or L[e].strip() != '}' or any(r[1] != r[2] or r[0] != r[3] for r in R): continue
                if sorted(l.strip() for l in L[x + 1:e]) != sorted('%s = s_%s;' % (r[1], r[0]) for r in R): continue
                A = arms_of(t.strip())
                if not A: continue
                T = t.strip(); head = T[:A[0][0]]; own = {r[1] for r in R}
                if any(re.search(r'\b%s\b' % re.escape(o), T[(A[k - 1][1] if k else 0):A[k][0]]) for o in own for k in range(len(A))): continue   # a guard reads the swapped one
                ok = []
                for u, v in A:
                    z = T[u:v]; M = MCALL.findall(z); r = MCALL.sub(';', z)
                    ok.append(bool(M) and all(quiet_member(B, f, set(), own) for f, g in M) and not any(re.search(r'\b%s\b' % re.escape(o), z) for o in own)
                              and re.sub(r'REX_PROMOTED_CALL\(0x[0-9A-F]+, sub_[0-9A-F]+\);|if \(s\.(?:Stopped|Open)\(\)\) return;|[\s{};]', '', r) == '')
                if not any(ok): continue
                sv = ' '.join(l.strip() for l in L[i0:x]); rs = ' '.join(l.strip() for l in L[x + 1:e]); out = ''; q = 0
                for (u, v), o in zip(A, ok): out += T[q:u] + (T[u:v] if o else ' ' + sv + T[u:v] + rs + ' '); q = v
                out += T[q:]; cr = '\r' if L[x].endswith('\r') else ''
                L[x] = '\t\t' + out + cr
                for z in list(range(i0, x)) + list(range(x + 1, e)): L[z] = cr
                n += 1; REC.append((nm, i0, R[0][1], len(R)))
        if n != k0: wr(p, '\n'.join(L))
    print('i5439_tail_jump_swaps_where_it_leaves: %d places' % n)
# ---- 5440
CHS = re.compile(r'^\tREX_CHAIN_STORE\(BANJO_HOT_STORE_D_U32\(REX_R1\((l_r1)\.u32\), -(\d+), \1\.u32\)\);')
@idea
def i5440_back_chain_through_the_lowered_r1(root):
    """`stwu r1, -N(r1)` with N above 256 is out of stur's reach: the pointer of the old r1 less 4096 or so, and a store at what is left, while the lowered r1 and its pointer are made right behind for the frame's own words. The store takes that pointer at 0.
    Exact: r1 is a clean 32-bit number well above N (REX_STACK_RANGE), so it is the same address; the same word at the same place in the order."""
    n = 0
    for p in HOT(root):
        s = rd(p)
        if 'REX_CHAIN_STORE' not in s: continue
        L = s.split('\n'); k = 0
        for i, l in enumerate(L):
            m = CHS.match(l)
            if not m or int(m.group(2)) <= 256: continue
            L[i] = '\tREX_CHAIN_STORE(BANJO_HOT_STORE_D_U32(REX_RQ_LESS(l_r1, %s), 0, l_r1.u32));' % m.group(2) + l[m.end():]; k += 1
        if k: wr(p, '\n'.join(L)); n += k
    p = PCH(root); s = rd(p); d = re.findall(r'^#define REX_RQ\(r\) [^\r\n]*\r?\n', s, re.M)
    for x in d:
        e = x[len(x.rstrip('\r\n')):]
        s = s.replace(x, x + ('#define REX_RQ_LESS(r, n) (RexR64{(r).u64 - (u64)(n)})  // batch 10, 5440' if 'RexR64{' in x else '#define REX_RQ_LESS(r, n) ((r).u32 - (u32)(n))') + e, 1)
    wr(p, s); print('i5440_back_chain_through_the_lowered_r1: %d places' % n)
# ---- 5441
SRA = re.compile(r'^\ttemp\.u(64|32) = ((?:l_|ll_|t_|ctx\.)?r\d+)\.u\1 & 0x(7F|3F);\n\tif \(temp\.u\1 > 0x(3F|1F)\) temp\.u\1 = 0x\4;\n(\txer\.ca = \((\S+)\.s\1 < 0\) & )\((\(\(\6\.s\1 >> temp\.u\1\) << temp\.u\1\) != \6\.s\1)\);\n\tif \(\2\.u\1 & 0x(40|20)\) xer\.ca = \6\.s\1 < 0;$', re.M)
@idea
def i5441_shift_count_clamped_without_a_jump(root):
    """srad / sraw by a register: `n &= 127; if (n > 63) n = 63; ca = (x < 0) & (((x >> n) << n) != x); if (count & 64) ca = x < 0;`: GCC threads the two questions (they are one: bit 6) into a jump and two shifts.
    n = (count | -(bit 6)) & 63 and ca = (x < 0) & (.. != x | bit 6). Exact: the same number for each of the 128 (64) counts, the same carry."""
    n = 0
    for p in HOT(root):
        s = rd(p)
        if '\tif (temp.u' not in s: continue
        def f(m):
            w, c, big, lim, a, x, t, bit = m.groups()
            if (w, big, lim, bit) not in (('64', '7F', '3F', '40'), ('32', '3F', '1F', '20')): return m.group(0)
            k = '6' if w == '64' else '5'
            f.n += 1
            return '\ttemp.u%s = (%s.u%s | (0 - ((%s.u%s >> %s) & 1))) & 0x%s;  // batch 10, 5441\n%s((%s) | (u32)((%s.u%s >> %s) & 1));' % (w, c, w, c, w, k, lim, a, t, c, w, k)
        f.n = 0; t = SRA.sub(f, s)
        if f.n: wr(p, t); n += f.n
    print('i5441_shift_count_clamped_without_a_jump: %d places' % n)
# ---- 5444
PFV = re.compile(r'^\tREX_PF_ARRAY_VIA\((?:REX_RQ\()?((?:l_|ll_)?r\d+)(?:\.u32 \+ (\d+)|\)), (0x[0-9A-Fa-f]+u), (\d+), (\([^()]*\)), (\d+), (\d+), (\([^()]*\))\);')
def kept_look(L, a, b, nm, par):
    n = 0; decl = []
    for i in range(a, b):
        m = PFV.match(L[i])
        if not m: continue
        x, c, site, far, ao, near, field, vo = m.groups(); far, near = int(far), int(near); K = far - near; c = c or '0'
        j = i - 1
        while j >= a and re.match(r'^\ts\.Hit\(\d+\);|^\s*$', L[j]): j -= 1
        lb = LABEL.match(L[j])
        if not lb or j == a: continue
        J = [k for k in range(a, b) if re.search(r'\bgoto %s;' % lb.group(1), L[k])]
        if not J or min(J) < i: continue
        W = [k for k in range(j, max(J) + 1) if x in rw(L[k])[2]]
        if len(W) != 1 or W[0] < i or not re.match(r'^\t%s\.s64 = %s\.s64 \+ %d;' % (re.escape(x), re.escape(x), K), L[W[0]]) or W[0] > min(J): continue
        if x in shared_names(L, a, b, par) or re.match(r'^\t(?:goto|return)\b', L[j - 1]): continue
        k = 'rex_pk%d' % n; e = '%s.u32 + %s' % (x, c); n += 1; decl.append(k)
        L[i] = '\tREX_PF_ARRAY_VIA_KEPT(%s, %s, %s, %d, %s, %s, %s);' % (k, e, site, far, ao, field, vo) + L[i][m.end():]
        L[j] = '\tREX_PF_VIA_FIRST(%s, %s, %d);\n' % (k, e, near) + L[j]
        REC.append(('5444', nm, i, site, K))
    if decl: L[a] = '\t[[maybe_unused]] uint32_t %s;\n' % ', '.join(k + '{}' for k in decl) + L[a]
    return n
@idea
def i5444_look_ahead_kept_for_the_next_round(root):
    """`REX_PF_ARRAY_VIA(r31, .., 8, (lines), 4, link, (lines)); .. call ..; r31 += 4;`: every round looks at the entries i + 1 and i + 2 of an array of pointers; the word of i + 2 is that of i + 1 in the next round. It is kept (one word for ldr, rev and half of the page test, which takes the short form of the single looks).
    Exact: looks and prefetches have no result; a word somebody changed in between is an old guess, as every guess may be."""
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    m = re.search(r'^#define REX_PF_ARRAY_VIA\(ea, site[^\r\n]*\r?\n', s, re.M); q = re.search(r'^#define REX_PF_ARRAY_VIA\(\.\.\.\) \(\(void\)0\)\r?\n', s, re.M)
    if not m or not q: print('i5444_look_ahead_kept_for_the_next_round: 0 places'); return
    W = '(((uint32_t)(ea) & ~0xFFFu) | (((uint32_t)(ea) + (uint32_t)(d)) & 0xFFFu))'
    on = ['// batch 10, 5444: the farther look of one round is the nearer one of the next.', '#define REX_PF_VIA_WRAP_(ea, d) ' + W, '#define REX_PF_VIA_FIRST(k, ea, b) (k = rex_pf_peek_(base, REX_PF_VIA_WRAP_(ea, b)))',
          '#define REX_PF_ARRAY_VIA_KEPT(k, ea, site, a, ao, field, vo) REX_PF_IF_(site, { const uint32_t rex_pn_ = rex_pf_peek_(base, REX_PF_VIA_WRAP_(ea, a)); rex_pf_lines_(base, rex_pn_, REX_PF_UNP_ ao); rex_pf_list_(base, k, (field), REX_PF_UNP_ vo); k = rex_pn_; })']
    off = ['#define REX_PF_VIA_FIRST(k, ea, b) ((void)0)', '#define REX_PF_ARRAY_VIA_KEPT(...) ((void)0)']
    s = s[:q.end()] + nl.join(off) + nl + s[q.end():]
    s = s[:m.end()] + nl.join(on) + nl + s[m.end():] if m.end() <= q.start() else s
    wr(p, s); each(root, kept_look, 'i5444_look_ahead_kept_for_the_next_round')
# ---- 5445
SWASM = re.compile(r'\{ u32 (sw\d+_\d+) = ([^;{}]*); (__asm__\("" : "\+r"\(\1\)\);)')
def handed_a_number(L, BB, nm, P, at, depth=0):
    """does some call of the member nm in this file hand its parameter number `at` a number (over copies, and over the members in between)?"""
    if depth > 4: return False
    rx = re.compile(r'(?<!\w)%s\(([^()]*)\)' % re.escape(nm))
    for a2, b2, n2, q2 in BB:
        if n2 == nm: continue
        P2 = None
        for j in range(a2, b2):
            for c in rx.finditer(L[j]):
                A = [x.strip() for x in c.group(1).split(',')]
                if len(A) != len(P) or not re.match(r'^\w+$', A[at]): continue
                r = A[at]; z = j - 1
                while z >= a2:
                    t = strip_cmt(L[z])
                    if re.search(r'(?<![\w.])%s\b' % r, t):
                        if re.match(r'^\t%s\.[su]64 = -?\d+;' % r, t): return True
                        m = re.match(r'^\t%s\.[su]64 = ((?:l_|ll_|m_)?r\d+)\.[su]64;' % r, t)
                        if m: r = m.group(1)
                        elif r in rw(L[z])[2]: break
                    z -= 1
                else:
                    if P2 is None: P2 = [re.sub(r'.*[&\s*]', '', q.strip()) for q in q2.split(',')]
                    if r in P2 and handed_a_number(L, BB, n2, P2, P2.index(r), depth + 1): return True
    return False
@idea
def i5445b_switch_on_a_number_a_caller_hands_over(root):
    """5445, only in a member that some caller in the same file hands a number for the switch's register (`l_r5.s64 = 1; ... f_sub_X(.., l_r5, ..)` in one straight stretch): asked elsewhere, __builtin_constant_p only holds GCC's passes up."""
    n = 0
    for p in HOT(root):
        s = rd(p)
        if not SWASM.search(s): continue
        L = s.split('\n'); BB = bodies(L); k = 0
        for a, b, nm, par in BB:
            S = [(i, SWASM.search(L[i])) for i in range(a, b) if SWASM.search(L[i])]
            if not S: continue
            P = [re.sub(r'.*[&\s*]', '', q.strip()) for q in par.split(',')]
            for i, m in S:
                v = re.match(r'^((?:l_|ll_|m_)?r\d+)\.u32$', m.group(2).strip())
                if not v or v.group(1) not in P: continue
                if any(v.group(1) in rw(L[j])[2] for j in range(a, i)): continue
                hit = handed_a_number(L, BB, nm, P, P.index(v.group(1)))
                if hit: L[i] = SWASM.sub(r'{ u32 \1 = \2; if (!__builtin_constant_p(\1)) \3', L[i]); k += 1
        if k: wr(p, '\n'.join(L)); n += k
    print('i5445b_switch_on_a_number_a_caller_hands_over: %d places' % n)
# ---- 5446
DIFFD = re.compile(r'^\t((?:l_|ll_)?r\d+)\.[us]64 = ((?:l_|ll_)?r\d+)\.[us]64 - ((?:l_|ll_)?r\d+)\.[us]64;')
LOOPIN = re.compile(r'^\tREX_LOOP_IN\((ll_r\d+), (l_r\d+)\);')
def cycles(B, d):
    """the blocks that lie on a way round which does not lead through block d"""
    out = set()
    for k in range(len(B)):
        if k == d: continue
        seen = set(); st = list(B[k].succ)
        while st:
            q = st.pop()
            if q == d or q in seen: continue
            if q == k: out.add(k); break
            seen.add(q); st += B[q].succ
    return out
def kept_difference(L, a, b, nm, par):
    D = [i for i in range(a, b) if DIFFD.match(strip_cmt(L[i]))]
    if not D: return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return 0
    at = {j: k for k, y in enumerate(B) for j in range(y.a, y.b)}; sh = shared_names(L, a, b, par); W = webs(L, a, b, par); n = 0
    for i in D:
        X, A, C = DIFFD.match(strip_cmt(L[i])).groups()
        if i in INSIDE or X in (A, C) or A == C: continue
        q = next((j for j in range(i + 1, B[at[i]].b) if LOOPIN.match(L[j]) and LOOPIN.match(L[j]).group(2) == X), None)
        if q is not None and not any(re.search(r'(?<![\w.])%s\b' % X, strip_cmt(L[j])) for j in range(i + 1, q)):   # its copy for a loop
            y = LOOPIN.match(L[q]).group(1); rx = re.compile(r'(?<![\w.])%s\b' % y); u = []
            e = next((j for j in range(q + 1, b) if re.match(r'^\tREX_LOOP_OUT\(', L[j]) and rx.search(L[j]) or LOOPIN.match(L[j]) and rx.search(L[j])), b)
            T = [j for j in range(q + 1, e) if rx.search(strip_cmt(L[j]))]
            if any(y in rw(L[j])[2] for j in T): continue
            u = [(j, 0, 'u64') for j in T]
        elif X in sh: continue
        else:
            w = [w for w in W if w.reg == X and w.defs == [i]]
            if len(w) != 1 or w[0].bad or not w[0].uses: continue
            u = w[0].uses
        cyc = cycles(B, at[i])
        if not u or not all(at.get(j) in cyc for j, c, v in u): continue
        if not any(re.search(r'(?:ll?_)?r\d+\.[us](?:32|64) \+ |\+ (?:ll?_)?r\d+\.[us]', strip_cmt(L[j])) for j, c, v in u): continue
        L[i] = L[i].rstrip('\r') + '  __asm__("" : "+r"(%s.u64));  // 5446' % X + ('\r' if L[i].endswith('\r') else ''); n += 1; REC.append((nm, i, X, 1))
    return n
@idea
def i5446_distance_of_two_arrays_is_one_value(root):
    """`r5 = r9 - r11; loop: store(r5 + r8, ..); r8 += 4;`: two arrays walked by one pointer, the distance worked out in front of the loop. GCC puts the three together again and takes r9 + r8 - r11 in every round, two sums for one and two registers over the
    loop for one. The distance goes through an empty asm where it is made. Exact: the asm changes nothing."""
    each(root, kept_difference, 'i5446_distance_of_two_arrays_is_one_value')
# ---- 5447
_V = r'(?:ctx\.|l_|ll_|m_)?v\d+'
DQ_SUM = re.compile(r'^(\s*)simde_mm_store_ps\((%s)\.f32, REX_DP_SUM\((rex_dp\d+) = REX_DP_PRODUCTS\(simde_mm_load_ps\((%s)\.f32\), simde_mm_load_ps\((%s)\.f32\), (0x[0-9A-Fa-f]F)\)\)\);\s*$' % (_V, _V, _V))
DQ_PAIR = re.compile(r'^(\s*)simde_mm_store_ps\((%s)\.f32, REX_DP_PAIR2\((rex_dp\d+), (rex_dp\d+)\)\);' % _V)
DQ_MERGE = re.compile(r'^(\s*)simde_mm_store_si128\(\(simde__m128i\*\)(%s)\.u32, simde_mm_unpack(hi|lo)_epi32\(simde_mm_load_si128\(\(simde__m128i\*\)(%s)\.u32\), simde_mm_load_si128\(\(simde__m128i\*\)(%s)\.u32\)\)\);\s*$' % (_V, _V, _V))
DQ_REG = re.compile(r'(?<![\w.])%s\b' % _V)
DQ_LOADED = re.compile(r'simde_mm_load_(?:ps|si128)\((?:\(simde__m128i\*\))?%s\.\w+\)' % _V)
DQ_HARD = re.compile(r'^\s*(?:[A-Za-z_]\w*\s*:(?!:)|case\b|default\b|switch\b|while\b|for\b|do\b)|\bsub_[0-9A-Fa-f]{8}\b|__imp__|REX_CALL|REX_INL|REX_LEAF|REX_PROMOTED|RexCall|ctx, base|\(ctx\b|Native\(|setjmp|longjmp|asm\b|\bf_|\bo_|fpscr\.(?!enableFlushMode\(\);)|csr|REX_FLUSH(?!_KNOWN_ON\(\);|_HOIST_KNOWN_ON\(\);)')
def dq_blocks(T, a, b):
    """{line that opens an if .. else chain: (its last line, may be stepped over)}; T: the lines without comments and strings"""
    out = {}; st = []
    for x in range(a + 1, b):
        t = T[x].strip()
        if not t or t[0] == '#': continue
        if DQ_HARD.search(T[x]):
            for s in st: s[1] = False
        c = 0
        while t.startswith('}'):
            if not st: return {}
            y = st.pop(); t = t[1:].lstrip()
            if t.startswith('else'):
                y[2] = True; r = t[4:].lstrip()
                if r.endswith('{') and r.count('{') == r.count('}') + 1: st.append(y); t = ''; c = 1
                else: y[1] = False; out[y[0]] = (x, False); t = ''
                break
            out[y[0]] = (x, y[1])
            if t: 
                for s in st: s[1] = False
        if c or not t: continue
        d = t.count('{') - t.count('}')
        if d == 1 and t.endswith('{'): st.append([x, t.startswith('if') and not DQ_HARD.search(T[x]), False])
        elif d: return {}
    return out if not st else {}
def merge_behind_blocks(L, a, b, nm, par):
    if not any('REX_DP_PRODUCTS' in L[i] for i in range(a, b)) or not any(DQ_MERGE.match(L[i]) for i in range(a, b)): return 0
    decl = next((i for i in range(a, b) if re.match(r'^\s*simde__m128 rex_dp0\b', L[i])), None)
    if decl is None: return 0
    T = {i: strip_cmt(L[i]).rstrip('\r\n') for i in range(a - 1, b)}; B = dq_blocks(T, a - 1, b)
    seen = {}
    for i in range(a, b):
        for m in re.finditer(r'\b(rex_dp\d+) = (?!=)', T[i]): seen[m.group(1)] = seen.get(m.group(1), 0) + 1
    state = {}; dots = {}; lanes = {}; start = [decl]; new = {}; caps = {}; after = {}; n = 0
    def lane(r):
        if r not in lanes: lanes[r] = tuple(((start[0], r), k) for k in range(4))
        return lanes[r]
    def forget(x):
        state.clear(); dots.clear(); lanes.clear(); start[0] = x
        if T[x].strip()[-1:] not in ('{', '}', ';', ':'): bad_place.add(x)
    def drop(rs, x):
        num = {re.search(r'\d+$', r).group(0) for r in rs if r.startswith('ctx.')}
        rs = set(rs) | {r for r in list(state) + list(lanes) if re.search(r'\d+$', r).group(0) in num or 'ctx.v' + re.search(r'\d+$', r).group(0) == r and any(re.search(r'v' + r[5:] + '$', q) for q in rs)}
        for r in rs: state.pop(r, None); lanes[r] = tuple(((x, r), k) for k in range(4))
    def row_of(q):
        d = [dots.get(t) for t in q]
        if any(x is None for x in d): return None
        for side in (0, 1):
            c = d[0][side]
            if any(x[side] != c for x in d) or len({v for v, k in c}) != 1 or [k for v, k in c] != [0, 1, 2, 3]: continue
            R = []
            for j in range(4):
                col = [d[i][1 - side][j] for i in range(4)]
                if len({v for v, k in col}) != 1 or [k for v, k in col] != [0, 1, 2, 3]: break
                R.append(col[0][0])
            if len(R) == 4: return side, c[0][0], R
        return None
    def cap(v):
        if v not in caps: caps[v] = 'rex_mq%d' % len(caps); after.setdefault(v[0], []).append((caps[v], v[1]))
        return caps[v]
    x = decl; bad_place = set(); els = False; last = set(); prev = -1
    while x + 1 < b:
        x += 1; t = T[x]; s = t.strip()
        if x in B and B[x][1]:
            e = B[x][0]; W = {r for y in range(x, e + 1) for r in DQ_REG.findall(DQ_LOADED.sub('', T[y]))}
            for y in range(x, e + 1): bad_place.add(y)
            drop(W, e); bad_place.discard(e); x = e; continue
        if not s or s.startswith('#'):
            if s.startswith('#'): bad_place.add(x)
            continue
        if 'enableFlushMode' in s or 'REX_FLUSH' in s: state.clear(); dots.clear()     # the products of one mode, the sums of the same
        if DQ_HARD.search(t) or s[0] in '{}' or re.match(r'(?:if|else)\b.*\{$', s): forget(x); continue
        if re.match(r'else\b', s) or els:      # `if (c) one; else two;`: what either writes is there behind the second
            if s == 'else' and not els: els = True; continue
            els = False
            if not (s.endswith(';') or s.endswith('}') and s.count('{') == s.count('}')): forget(x); continue
            for v in [v for v in after if v[0] == prev]: bad_place.add(prev)
            drop(last | set(DQ_REG.findall(DQ_LOADED.sub('', t))), x); last = set(); continue
        if re.match(r'if\b', s):
            if not (s.endswith(';') or s.endswith('}') and s.count('{') == s.count('}')): forget(x); continue
            last = set(DQ_REG.findall(DQ_LOADED.sub('', t))); drop(last, x); prev = x; continue
        m = DQ_SUM.match(t)
        if m:
            d, q, p1, p2, imm = m.group(2), m.group(3), m.group(4), m.group(5), m.group(6)
            if imm == '0xFF': dots[q] = (lane(p1), lane(p2))
            else: dots.pop(q, None)
            drop([d], x)
            if seen.get(q) == 1: state[d] = (q, q)
            continue
        m = DQ_PAIR.match(t)
        if m:
            drop([m.group(2)], x)
            if seen.get(m.group(3)) == 1 == seen.get(m.group(4)): state[m.group(2)] = (m.group(3), m.group(4))
            continue
        m = DQ_MERGE.match(t)
        if m:
            d, A, C = m.group(2), m.group(4), m.group(5); p, q = state.get(A), state.get(C); la, lc = lane(A), lane(C); k = 2 if m.group(3) == 'hi' else 0
            state.pop(d, None)
            if p and q:
                a0, a1, b0, b1 = p[0], p[1], q[0], q[1]
                if a0 == a1 and b0 == b1: txt = 'REX_DP_PAIR2(%s, %s)' % (a0, b0); state[d] = (a0, b0)
                else:
                    r = row_of((a0, b0, a1, b1))
                    if r: txt = 'REX_MAT_ROW%d(%s, %s)' % (2 if r[0] else 1, cap(r[1]), ', '.join(cap(v) for v in r[2]))
                    else: txt = 'REX_DP_QUAD2(%s, %s, %s, %s)' % (a0, b0, a1, b1)
                new[x] = '%ssimde_mm_store_ps(%s.f32, %s);  // 5447' % (m.group(1), d, txt); n += 1; REC.append((nm, x, d, txt.split('(')[0]))
                lanes[d] = tuple(((x, d), j) for j in range(4))
            else: lanes[d] = (la[k], lc[k], la[k + 1], lc[k + 1])
            continue
        drop(set(DQ_REG.findall(DQ_LOADED.sub('', t))), x)
    if not n: return 0
    if any(v in bad_place for v in after): return 0
    cr = '\r' if L[a].endswith('\r') else ''
    for i, t in new.items(): L[i] = t + cr
    for i, c in after.items():
        L[i] = L[i] + ''.join('\n\t%s = simde_mm_load_ps(%s.f32);%s' % (u, r, cr) for u, r in c)
    if caps: L[decl] = '\tsimde__m128 %s;%s\n%s' % (', '.join(sorted(caps.values(), key=lambda z: int(z[6:]))), cr, L[decl])
    return n
@idea
def i5447_dots_merged_behind_blocks(root):
    """A 4x4 matrix product by dot products: the base's dot_merge.py turns the four dots of a row and the three merges behind them into one matrix row, but forgets what every register holds at an `else`; the store of the first row stands in such a block,
    so rows three and four kept their eight dots, sixteen pairwise adds and the transposition. Followed over if / else blocks without a call, a label or a change of the floating-point mode (what they write is unknown behind them). The same products and sums
    in the same order as in dot_merge.py (vec_matrix.h, vec_batch2.h); the products' names are written once in the body."""
    each(root, merge_behind_blocks, 'i5447_dots_merged_behind_blocks')
# ---- 5448
PAIR16 = re.compile(r'^(\s*)if \(uint32_t\(((?:l_|ll_|m_)?r\d+)\.u32\) == uint32_t\(((?:l_|ll_|m_)?r\d+)\.u32\) \+ 16u && (::banjo::hand::detail::Straight\(uint32_t\(\3\.u32\), 16u\))\) (.*)$')
def distance_known(L, a, b, nm, par):
    n = 0
    for i in range(a, b):
        m = PAIR16.match(L[i])
        if not m: continue
        X, Y = m.group(2), m.group(3); ok = False; dep = 0
        if X == Y: continue
        for j in range(i - 1, a - 1, -1):
            t = strip_cmt(L[j]); s = t.strip()
            if not s: continue
            if s.startswith('#'):
                if s.startswith('#endif'): dep += 1
                elif s.startswith('#if'): dep = max(0, dep - 1)
                else: break
                continue
            d = re.match(r'^\t%s\.[su]64 = (?:%s\.[su]64 \+ 16|\(?%s\.u32 \+ 16u?\)?);\s*$' % (X, Y, Y), t)
            if d: ok = dep == 0; break
            if s[0] in '{}' or re.match(r'^\w+:|(?:else|do|while|for|switch|case|default|goto|return|if)\b', s) and not re.match(r'^if \(s\.Stopped\(\)\) return;$|^if \((?:mlk_\d+|s\.Note)\b.*;$', s) and s != 'else': break
            if 'ctx, base' in t or 'asm' in t or re.search(r'\bsub_|\bf_|Native|REX_CALL|REX_INL', t): break
            if {X, Y} & set(rw(L[j])[2]): break
        if not ok: continue
        L[i] = '%sif (%s) %s  // 5448' % (m.group(1), m.group(4), m.group(5).rstrip('\r')) + ('\r' if L[i].endswith('\r') else ''); n += 1; REC.append((nm, i, X, Y))
    return n
@idea
def i5448_merged_store_knows_its_distance(root):
    """`if (uint32_t(r11.u32) == uint32_t(l_r3.u32) + 16u && Straight(l_r3, 16)) { one store } else { left half, right half }` (the base's joined stvlx / stvrx) where `r11.s64 = l_r3.s64 + 16;` stands in front in the same straight stretch: the first
    question is always answered yes. GCC does not see it (a 64-bit sum cut to 32 bits against a 32-bit sum), asks, and takes the two halves for the usual way. Exact: r11 is that sum modulo 2^64, its low half the low sum."""
    each(root, distance_known, 'i5448_merged_store_knows_its_distance')
# ---- 5449
BR_CA = re.compile(r'^\txer\.ca = ((?:l_|ll_)?r\d+)\.u32 >= ((?:l_|ll_)?r\d+)\.u32;\s*$')
BR_T = re.compile(r'^\t((?:l_|ll_)?r\d+)\.[us]64 = ((?:l_|ll_)?r\d+)\.[us]64 - ((?:l_|ll_)?r\d+)\.[us]64;\s*$')
def borrow_bits(L, a, b, nm, par):
    if not any('+ xer.ca;' in l for l in L[a:b]): return 0
    global SHARED
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return 0
    ins = set(INSIDE); sh = shared_names(L, a, b, par); old = SHARED; SHARED = sh; n = 0; out = {}
    try:
        liveness(L, B, par)
        men = lambda j, x: re.search(r'(?<![\w.])%s\b' % x, strip_cmt(L[j])) is not None
        for y in B:
            R = [j for j in range(y.a, y.b)]; bits = {}   # register -> (compare, its two registers, the line that finishes it)
            for i in R:
                m = BR_CA.match(strip_cmt(L[i]))
                if not m or i in ins or i in out: continue
                P, Q = m.groups(); st = {}; T = None; k = i + 1; bad = False
                while k < y.b:
                    s = strip_cmt(L[k]).strip()
                    if k in ins or 'ctx, base' in s or 'asm' in s: bad = True; break
                    if T is None:
                        m = BR_T.match(strip_cmt(L[k]))
                        if m and m.groups()[1:] == (P, Q): T = m.group(1); st['sub'] = k; k += 1; continue
                        if {P, Q} & rw(L[k])[2]: bad = True; break
                        if re.search(r'\bxer\.ca\b', s): bad = True; break
                    elif 'tmp' not in st and s == 'temp.u8 = (~%s.u32 + %s.u32 < ~%s.u32) | (~%s.u32 + %s.u32 + xer.ca < xer.ca);' % (T, T, T, T, T): st['tmp'] = k
                    elif 'tmp' in st and 'sbe' not in st and s == '%s.u64 = ~%s.u64 + %s.u64 + xer.ca;' % (T, T, T): st['sbe'] = k
                    elif 'sbe' in st and 'cab' not in st and s == 'xer.ca = temp.u8;': st['cab'] = k
                    elif 'cab' in st and re.fullmatch(r'%s\.u64 = %s\.u32 & 0x1u?;' % (T, T), s): st['one'] = k; break
                    elif men(k, T) or 'cab' not in st and re.search(r'\bxer\.ca\b|\btemp\b', s): bad = True; break
                    k += 1
                if bad or 'one' not in st or T in sh: continue
                late = T not in (P, Q) and not any({P, Q} & rw(L[j])[2] for j in range(st['sub'], st['one'] + 1) if j not in (st['sub'], st['sbe'], st['one']))
                out[st['tmp']] = '\ttemp.u8 = xer.ca;  // 5449'; out[st['cab']] = ''; out[st['sbe']] = ''
                v = '\t%s.u64 = u64(%s.u32 < %s.u32);  // 5449' % (T, P, Q); n += 1; REC.append((nm, i, T, late))
                out[st['one']], out[st['sub']] = (v, '') if late else ('', v)
                if late: bits[T] = (P, Q, st['one'])
            # two of them anded and tested at the block's end
            if len(bits) < 2 or y.term != 'cgoto': continue
            c, tgt, e = y.cond; q = lab[tgt]; f = B.index(y) + 1; hit = None
            if f >= len(B): continue
            for j in range(y.a, e):
                m = re.match(r'^\t((?:l_|ll_)?r\d+)\.u64 = ((?:l_|ll_)?r\d+)\.u64 & ((?:l_|ll_)?r\d+)\.u64;\s*$', strip_cmt(L[j]))
                if m and m.group(2) in bits and m.group(3) in bits and m.group(2) != m.group(3) and j > max(bits[m.group(2)][2], bits[m.group(3)][2]): hit = (j,) + m.groups()
            if hit is None: continue
            j, Z, X, Y = hit; cr = c.lstrip('!').split('.')[0]
            if c.lstrip('!') != cr + '.eq' or Z in sh or Z not in (X, Y): continue
            g = next((k for k in range(j + 1, e) if re.match(r'^\t%s\.compare<u?int32_t>\(%s\.[su]32, 0, xer\);\s*$' % (cr, Z), strip_cmt(L[k]))), None)
            if g is None: continue
            regs = set(bits[X][:2]) | set(bits[Y][:2]); lo = min(bits[X][2], bits[Y][2]); own = {bits[X][2], bits[Y][2], j, g, e}
            if any(({X, Y, Z, cr} & (rw(L[k])[0] | rw(L[k])[2])) or (regs & rw(L[k])[2]) or 'ctx, base' in L[k] for k in range(lo, e) if k not in own and k not in out and L[k].strip()): continue
            if {X, Y, Z, cr} & B[q].live_in or {X, Y, Z} & regs: continue
            t = '(%s.u32 < %s.u32) & (%s.u32 < %s.u32)' % (bits[X][:2] + bits[Y][:2]); t = t if c[0] == '!' else '!(%s)' % t
            W = X if Z == Y else Y   # the bit that stays in its register; Z gets the both of them
            new = ['\tif (%s) goto %s;  // 5449' % (t, tgt)]; lv = B[f].live_in
            if {W, Z, cr} & lv: new += ['\t%s.u64 = u64(%s.u32 < %s.u32);' % ((W,) + bits[W][:2]), '\t%s.u64 = %s;' % (Z, '0' if c[0] == '!' else '1'), '\t%s.compare<int32_t>(%s.s32, 0, xer);' % (cr, Z)]
            for k in own: out[k] = ''
            out[e] = '\n'.join(new)
    finally: SHARED = old
    for k, v in out.items(): L[k] = v + ('\r' if L[k].endswith('\r') else '')
    return n
@idea
def i5449_carry_masks_are_compares(root):
    """The 360's compiler makes the number of `a < b` (unsigned) as subfc, subfe rX,rX,rX, clrlwi rX,rX,31, and `a < b && c < d` as the `and` of two such numbers with a compare against 0 behind it. The number is written as the compare it is; two of them that
    meet at the block's jump become its condition (cmp, ccmp, one jump), and the registers get their numbers on the way out where somebody still reads them. Exact: the carry of `~x + x + ca` is ca, the sum is ca - 1, its lowest bit 1 exactly when a < b."""
    each(root, borrow_bits, 'i5449_carry_masks_are_compares')
def loops_of(B):
    """natural loops: (header, set of blocks)"""
    H = {}
    for k, y in enumerate(B):
        for h in y.succ:
            if h > k: continue
            S = {h, k}; st = [k]
            while st:
                q = st.pop()
                if q == h: continue
                for p in B[q].pred:
                    if p not in S: S.add(p); st.append(p)
            H.setdefault(h, set()).update(S)
    return sorted(H.items(), key=lambda x: len(x[1]))
# ---- 5451
PFQ = re.compile(r'\bREX_PF_(ARRAY|VIA)\(((?:l_|ll_|m_)?r\d+|ctx\.r\d+)\.u32 \+ (\d+), (0x[0-9A-Fa-f]+u), (-?\d+), ')
@idea
def i5451_next_entry_without_a_page_question(root):
    """The looks along an array of pointers (REX_PF_ARRAY, _VIA, _REL, _PATH: the word `step` bytes behind the one the game loads) kept to the array's 4 KB page: add, mov, bfxil (R's 1106b), or cmp and csel (1172, 5434b), and an address of their own. The question is older than the table of the guessed loads
    (rex_spec_load: a guessed load that faults gives 0 and the program goes on, exception_handler_switch.cpp); since the table is there every one of these looks is such a load, so the page needs no asking: the word is read through the array's own pointer, the step in the displacement.
    Exact: looks and prefetches have no result. A fault can only come where an array ends within `step` bytes of a page behind which nothing is mapped. On the PC and in the census builds the old question stays (their looks are plain loads)."""
    N = 'i5451_next_entry_without_a_page_question'; p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    SW = '#if defined(__SWITCH__) && defined(__aarch64__) && !defined(RENUT_MISS_CENSUS)'
    old = '  { const u32 ea2_ = (ea & ~0xFFFu) | ((ea + step) & 0xFFFu);'; k = s.count(old + nl)
    va = [m for m in re.finditer(r'^#define REX_PF_ARRAY_VIA\(ea, site, a, ao, b, field, vo\) [^\r\n]*', s, re.M)]
    pr = re.search(r'^#define REX_PF_ARRAY\(ea, site, step, \.\.\.\) REX_PF_IF_[^\r\n]*', s, re.M); of = re.search(r'^#define REX_PF_ARRAY\(ea, site, step, \.\.\.\) \(\(void\)0\)[^\r\n]*', s, re.M); un = re.search(r'^#define REX_PF_UNP_[^\r\n]*', s, re.M)
    if not k or not pr or not of or '5451' in s: print(N + ': 0 places'); return
    peek = ['[[gnu::always_inline]] static inline u32 rex_pf_peek_q_(const uint8_t* h) {', '  u32 v;',
            '  __asm__("1:\\tldr %w0, %1\\n\\t.pushsection rex_spec_load, \\"a\\", %%progbits\\n\\t.balign 4\\n\\t.word 1b - .\\n\\t.popsection" : "=r"(v) : "m"(*(const u32*)h));', '  return __builtin_bswap32(v);', '}']
    q = [SW, '// batch 10, 5451: the entry `step` further on, read through the array\'s own pointer: no question about its page (a fault gives 0)'] + peek + [
         '#define REX_PF_ARRAY_Q(r, k, site, step, ...) REX_PF_IF_(site, rex_pf_lines_(base, rex_pf_peek_q_((const uint8_t*)REX_ADDR_D(r, (k) + (step))), __VA_ARGS__))',
         '#define REX_PF_VIA_Q(r, k, site, step, field, ...) REX_PF_IF_(site, rex_pf_list_(base, rex_pf_peek_q_((const uint8_t*)REX_ADDR_D(r, (k) + (step))), (field), __VA_ARGS__))', '#else',
         '#define REX_PF_ARRAY_Q(r, k, site, step, ...) REX_PF_ARRAY((u32)(r) + (u32)(k), site, step, __VA_ARGS__)', '#define REX_PF_VIA_Q(r, k, site, step, field, ...) REX_PF_VIA((u32)(r) + (u32)(k), site, step, field, __VA_ARGS__)', '#endif']
    E = [(of.start(), of.start(), '#define REX_PF_ARRAY_Q(...) ((void)0)' + nl + '#define REX_PF_VIA_Q(...) ((void)0)' + nl), (pr.end(), pr.end(), nl + nl.join(q))]
    if va and un:
        new = ('#define REX_PF_ARRAY_VIA(ea, site, a, ao, b, field, vo) REX_PF_IF_(site, { static_assert((a) >= (b) && (b) > 0 && (a) <= 256); const uint8_t* const rex_pg_ = (const uint8_t*)REX_ADDR_D(ea, 0); '
               'rex_pf_lines_(base, rex_pf_peek_q_(rex_pg_ + (a)), REX_PF_UNP_ ao); rex_pf_list_(base, rex_pf_peek_q_(rex_pg_ + (b)), (field), REX_PF_UNP_ vo); })')
        m = va[0]; mine = 'csel %0, %0, %3, ls' in m.group(0)
        E.append((m.start(), m.end(), new if mine else nl.join([SW, new, '#else', m.group(0), '#endif'])))
    w = re.search(r'^#define REX_PF_VIA_WRAP_\(ea, d\) [^\r\n]*\r?\n#define REX_PF_VIA_FIRST\(k, ea, b\) [^\r\n]*\r?\n#define REX_PF_ARRAY_VIA_KEPT\(k, ea[^\r\n]*', s, re.M)
    if w:
        kept = ['#define REX_PF_VIA_FIRST(k, ea, b) (k = rex_pf_peek_q_((const uint8_t*)REX_ADDR_D(ea, 0) + (b)))',
                '#define REX_PF_ARRAY_VIA_KEPT(k, ea, site, a, ao, field, vo) REX_PF_IF_(site, { const uint32_t rex_pn_ = rex_pf_peek_q_((const uint8_t*)REX_ADDR_D(ea, 0) + (a)); rex_pf_lines_(base, rex_pn_, REX_PF_UNP_ ao); rex_pf_list_(base, k, (field), REX_PF_UNP_ vo); k = rex_pn_; })']
        E.append((w.start(), w.end(), nl.join([SW] + kept + ['#else', w.group(0), '#endif'])))
    for a, b, t in sorted(E, reverse=True): s = s[:a] + t + s[b:]
    s = s.replace(old + nl, nl.join([SW, '  { const u32 ea2_ = ea + step;', '#else', old, '#endif', ''])); wr(p, s); n = 0
    def q1(m):
        kd, r, c, site, st = m.group(1), m.group(2), int(m.group(3)), m.group(4), int(m.group(5))
        return 'REX_PF_%s_Q(REX_RQ(%s), %d, %s, %d, ' % (kd, r, c, site, st) if 0 <= c + st < 4096 else m.group(0)
    for f in HOT(root):
        t = rd(f)
        if 'REX_PF_' not in t: continue
        u = PFQ.sub(q1, t); u = re.sub(r'\bREX_PF_ARRAY_VIA\(((?:l_|ll_|m_)?r\d+)\.u32 \+ 0, ', r'REX_PF_ARRAY_VIA(REX_RQ(\1), ', u)
        if w: u = re.sub(r'\bREX_PF_(VIA_FIRST|ARRAY_VIA_KEPT)\((rex_pk\d+), ((?:l_|ll_|m_)?r\d+)\.u32 \+ 0, ', r'REX_PF_\1(\2, REX_RQ(\3), ', u)
        n += len(re.findall(r'\bREX_PF_(?:ARRAY|VIA|PATH|REL)\w*\(', u))
        if u != t: wr(f, u)
    print(N + ': %d places' % n)
@idea
def i5453_run_post_by_a_pair(root):
    """A run-ahead post (rex/runahead.h: the load's address, the rule's number + 1 above it) built a 64-bit word (mov, orr, for some a zero extension) and stored it: the two halves are stored by one stp. The same eight bytes. The helper reads them from another core without a barrier in either form;
    a word it caught in the middle would hold two valid halves (every half of the ring is an address or a rule's number, or 0 = no post), a guess as any."""
    N = 'i5453_run_post_by_a_pair'; p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    a = re.search(r'^\[\[gnu::always_inline\]\] static inline void rex_pf_run_post_\(PPCContext& c, unsigned long long word\) \{\r?\n(?:.*\r?\n)*?\}\r?\n', s, re.M)
    if not a or 'str %2, [%0], #8' not in a.group(0): print(N + ': 0 places'); return
    new = nl.join(['// batch 10, 5453: the two halves by one stp', '[[gnu::always_inline]] static inline void rex_pf_run_post_(PPCContext& c, u32 at, u32 rule) {', '  unsigned long long p;',
                   '  __asm__("ldr %0, %1\\n\\tstp %w2, %w3, [%0], #8\\n\\tand %0, %0, #0xfffffffffffff7ff\\n\\tstr %0, %1"', '                       : "=&r"(p), "+m"(c.run_box)', '                       : "r"(at), "r"(rule));', '}', ''])
    s = s[:a.start()] + new + s[a.end():]
    s, n = re.subn(r'rex_pf_run_post_\(ctx, \(unsigned long long\)\(u32\)\(ea\) \| \(unsigned long long\)\(rex_pf_run_\(site\) \+ 1\) << 32\)', r'rex_pf_run_post_(ctx, (u32)(ea), (u32)(rex_pf_run_(site) + 1))', s)
    if not n: print(N + ': 0 places'); return
    wr(p, s); print(N + ': %d places' % sum(len(re.findall(r'\bREX_PF_RUN\(', rd(f))) for f in HOT(root)))
OUTL = re.compile(r'ctx, base|REX_CALL|RexCallTarget|rex_target_function_|\(ctx\b|REX_PF_SITE_|\bNative\(|::hand::|REX_DECLINED')
MEMB = re.compile(r'\b(f_sub_[0-9A-F]{8})\(ctx, base, s')
def quiet_members(L):
    """inlined members without a note and without a call that could make one"""
    T = {nm: [strip_cmt(l) for l in L[a:b]] for a, b, nm, par in bodies(L) if re.search(r'always_inline', L[a - 1])}; Q = set(); ch = True
    while ch:
        ch = False
        for nm, t in T.items():
            if nm in Q or any('REX_PF_TRAIL' in l or OUTL.search(re.sub(MEMB, lambda m: 'quiet(' if m.group(1) in Q else m.group(0), l)) for l in t): continue
            Q.add(nm); ch = True
    return Q
# ---- 5456
LONEL0 = LONEL = re.compile(r'\b(REX_LOADV?|BANJO_HOT_STORE)_D_(U8|U16|U32|U64|F32)\((?:REX_RQ\(((?:l_|ll_)?r\d+)\)|((?:l_|ll_)?r\d+)\.u32), (\d+)(?=[,)])')
def dominated_by(B, h, S):
    """blocks of the loop that every way round passes"""
    lat = [q for q in S if h in B[q].succ]; D = {h: {h}}; ch = True; allb = set(S)
    dom = {k: ({h} if k == h else set(allb)) for k in S}
    while ch:
        ch = False
        for k in sorted(S):
            if k == h: continue
            P = [dom[p] for p in B[k].pred if p in S]; d = (set.intersection(*P) if P else set()) | {k}
            if d != dom[k]: dom[k] = d; ch = True
    return set.intersection(*[dom[q] for q in lat]) if lat else set()
NESTED = [False]; THRU = [False]; CALLW = [1]
def base_at(L, a, b, nm, par, Q):
    if not any(LONEL.search(L[i]) for i in range(a, b)): return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return 0
    ins = set(INSIDE); sh = shared_names(L, a, b, par); liveness(L, B, par); LL = loops_of(B); pre = {}; n = 0; dec = {}
    for h, S in LL:
        nest = any(h2 != h and h2 in S for h2, _ in LL)
        if any(k < h for k in S) or h == 0 or nest and not NESTED[0]: continue
        out = [p for p in B[h].pred if p not in S]
        if out != [h - 1] or B[h - 1].term not in ('fall', None) or any(re.search(r'\bgoto (?:%s);' % '|'.join(B[h].labels), L[j]) for j in range(B[h - 1].a, B[h - 1].b)): continue
        gp = lambda q: {x for x in q if re.match(r'(?:l_|ll_)?r\d+$', x) and x not in sh}
        used = set(); call = False; over = 0; alive = {}
        for k in S:
            for j in range(B[k].a, B[k].b): used |= gp(set(REG.findall(strip_cmt(L[j]))))
        extra = {m for k in S for j in range(B[k].a, B[k].b) for m in re.findall(r'\brex_(?:pk|n)\d+_?\b', L[j])}
        for k in S:
            lv = gp(B[k].live_out) if THRU[0] else gp(B[k].live_out) & used
            for j in range(B[k].b - 1, B[k].a - 1, -1):
                r, f, w = rw(ln(L, j)); t = MEMB.sub(lambda q: 'quiet(' if q.group(1) in Q else q.group(0), strip_cmt(L[j]))
                if OUTL.search(t):
                    if not call: call = True; over = 0
                    over = max(over, len((lv - f) - w))
                lv = (lv - gp(f)) | gp(r)
                if not call: over = max(over, len(lv))
        room = (7 if call else 15) - over - len(extra)
        if room < 1: continue
        must = dominated_by(B, h, S); W = {}; first = {}
        for k in sorted(S):   # the registers a block reads through before it changes them
            fk = first[k] = {}; done = set()
            for j in range(B[k].a, B[k].b):
                t = strip_cmt(L[j]); r, f, w = rw(ln(L, j))
                for x in gp(r):
                    if x not in done and re.search(r'\b(?:REX_LOAD|BANJO_HOT_STORE_|REX_PF_|REX_PREFETCH|REX_RAW_ADDR)\w*\([^;]*(?<![\w.])%s\b' % re.escape(x), t): fk[x] = 1
                done |= set(w)
        def later(k, x, seen):
            for q in B[k].succ:
                if q in S and q != h and len(B[q].pred) == 1 and q not in seen:
                    if x in first[q]: return True
                    if x in B[q].live_out and later(q, x, seen | {q}): return True
            return False
        for k in sorted(must):
            y = B[k]; last = {}   # register -> the accesses of its present value in this block
            if len(y.pred) > 1 or k == h: last = {x: [] for x in gp(y.live_in)}
            def close(x, outlives):
                u = last.pop(x, None)
                if u and len(u) == 1 and u[0] and not (outlives and later(k, x, {k})):
                    j, m = u[0]; W.setdefault(int(m.group(5)), []).append((j, m.group(0), x))
            for j in range(y.a, y.b):
                t = strip_cmt(L[j]); r, f, w = rw(ln(L, j)); M = [m for m in LONEL.finditer(t)] if j not in ins else []
                for x in gp(r):
                    if x not in last or not re.search(r'\b(?:REX_LOAD|BANJO_HOT_STORE_|REX_PF_|REX_PREFETCH|REX_RAW_ADDR|REX_ADDR)\w*\([^;]*(?<![\w.])%s\b' % re.escape(x), t): continue
                    if re.match(r'^\tREX_PF_TRAIL|^\tREX_PF_NOTE', t): continue
                    mine = [m for m in M if x in (m.group(3), m.group(4))]
                    if len(mine) == 1 and int(mine[0].group(5)): last[x].append((j, mine[0]))
                    elif mine or not re.search(r'\bBANJO_HOT_STORE_\w+\([^,]*, \d+, %s\b' % re.escape(x), t): last[x].append(None)
                for x in w:
                    close(x, False)
                    if x in f and x not in sh and re.match(r'(?:l_|ll_)?r\d+$', x) and j not in ins: last[x] = []
            for x in list(last): close(x, x in y.live_out)
        for d, v in sorted(W.items(), key=lambda q: (-len(q[1]), q[0])):
            if room < 1 or call and len(v) < CALLW[0]: break
            room -= 1; v0 = 'rex_bd%d_' % len(dec); dec[v0] = d
            for j, old, x in v: L[j] = L[j].replace(old, re.sub(r'_D_(\w+)\(.*', r'_B_\1(%s, REX_RQ(%s), %d' % (v0, x, d), old)); n += 1
            pre.setdefault(B[h].a, []).append('\t%s = REX_BASE_B(%d);  // 5456' % (v0, d)); REC.append(('5456', nm, h, d, len(v), call, over))
    for j, t in pre.items(): L[j] = '\n'.join(t) + '\n' + L[j]
    if dec: L[a] = '\t[[maybe_unused]] decltype(base + 0) %s;\n' % ', '.join(dec) + L[a]
    return n
@idea
def i5456_displacement_in_the_loops_base(root):
    """A pointer that a loop loads anew every turn and reads through once, at a displacement: `add x, base, w; ldr [x, #d]`. With base + d made once in front of the loop the pointer is the index: `ldr [b, w, uxtw]`. (Q 905 had it for loops without calls; 928 for every lone access, which spilled.) Here: innermost loops entered
    from the line above alone, loads that every turn makes, as many bases as registers are left by a count of the values that live over the loop (7 with calls, 15 without). The same address: base + the register's 32 bits + d, as REX_ADDR_D's shared form makes it."""
    N = 'i5456_displacement_in_the_loops_base'; p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    a = re.search(r'^#define REX_LOAD_D_F32\(r, d\) RexFloatFromBigEndian\(REX_ADDR_D\(r, d\)\)', s, re.M); i = s.rfind('#endif'); 
    if not a or 'REX_BASE_B' in s or 'REX_RQ(r) (RexR64' not in s: print(N + ': 0 places'); return
    SZ = {'U8': 1, 'U16': 2, 'U32': 4, 'U64': 8}; bs = lambda k, e: e if k == 'U8' else '__builtin_bswap%s(%s)' % (k[1:], e)
    T = ['// batch 10, 5456: base + d in one register, a guest register as the index', '#if defined(__SWITCH__) && defined(__aarch64__) && !defined(RENUT_MISS_CENSUS) && defined(REX_RQ)', '#define REX_BASE_B(d) ({ decltype(base + 0) rex_b_ = base + (d); __asm__("" : "+r"(rex_b_)); rex_b_; })', '#define REX_AT_B(b, r) ((b) + (uint64_t)(u32)(r))']
    T += ['#define REX_LOAD_B_%s(b, r, d) %s' % (k, bs(k, '(*(REX_GUEST_VOLATILE u%s*)REX_AT_B(b, r))' % k[1:])) for k in SZ] + ['#define REX_LOADV_B_%s(b, r, d) %s' % (k, bs(k, '(*(const volatile u%s*)REX_AT_B(b, r))' % k[1:])) for k in SZ if k != 'U64']
    T += ['#define REX_LOAD_B_F32(b, r, d) RexFloatFromBigEndian(REX_AT_B(b, r))'] + ['#define BANJO_HOT_STORE_B_%s(b, r, d, y) (s.Note((u32)(r) + (u32)(d), %d) ? (void)(*(REX_GUEST_VOLATILE u%s*)REX_AT_B(b, r) = %s) : (void)0)' % (k, z, k[1:], bs(k, '(u%s)(y)' % k[1:])) for k, z in SZ.items()]
    T += ['#else', '#define REX_BASE_B(d) base'] + ['#define REX_LOAD_B_%s(b, r, d) REX_LOAD_D_%s(r, d)' % (k, k) for k in ('U8', 'U16', 'U32', 'U64', 'F32')] + ['#define REX_LOADV_B_%s(b, r, d) REX_LOADV_D_%s(r, d)' % (k, k) for k in ('U8', 'U16', 'U32')] + ['#define BANJO_HOT_STORE_B_%s(b, r, d, y) BANJO_HOT_STORE_D_%s(r, d, y)' % (k, k) for k in SZ] + ['#endif', '']
    m = re.search(r'^#define REX_KA\(k\)', s, re.M)
    if not m: print(N + ': 0 places'); return
    s = s[:m.start()] + nl.join(T) + s[m.start():]; wr(p, s); n = nf = 0
    for f in HOT(root):
        t = rd(f); L = t.split('\n'); Q = quiet_members(L); k = sum(base_at(L, a, b, nm, par, Q) for a, b, nm, par in bodies(L))
        if k: wr(f, '\n'.join(L)); n += k; nf += 1
    print('%s: %d places in %d files' % (N, n, nf))
@idea
def i5456c_registers_that_pass_the_loop_count_too(root):
    """5456, but the count of values that live over the loop takes those too that it does not read (GCC has to put them somewhere: a store and a load around the loop, which cost more than they bring where it runs once or twice)."""
    THRU[0] = True
    try: i5456_displacement_in_the_loops_base(root)
    finally: THRU[0] = False
# ---- 5457
PFL = re.compile(r'\bREX_PF_LIST\(((?:l_|ll_|m_)?r\d+|ctx\.r\d+)\.u32, (0x[0-9A-Fa-f]+u), (\d+), ')
@idea
def i5457_next_nodes_link_by_its_own_pointer(root):
    """REX_PF_LIST(p, site, link, ..): the node the loop has just stepped to is looked at for ITS next one: `add w, p, #link; and w, w, w, asr #31; ldr [base, w, uxtw]`. The mask (5435) and the range test before it are for guesses; here p is the guest's own pointer: a node, where the loop reads anyway, or null, and null + link
    is the card table (always mapped, base + 0 to 1 MB), which the mask led to as well. So the link is read through the pointer the loop's body uses next: `ldr w, [x, #link]`. Exact: looks and prefetches have no result, a look that faults gives 0 (rex_spec_load). The PC and the census builds keep the old form."""
    N = 'i5457_next_nodes_link_by_its_own_pointer'; p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    on = re.search(r'^#define REX_PF_LIST\(p, site, link, \.\.\.\) REX_PF_IF_[^\r\n]*', s, re.M); of = re.search(r'^#define REX_PF_LIST\(p, site, link, \.\.\.\) \(\(void\)0\)[^\r\n]*', s, re.M)
    if not on or not of or 'rex_spec_load' not in s or 'REX_PF_LIST_Q' in s: print(N + ': 0 places'); return
    q = ['', '#if defined(__SWITCH__) && defined(__aarch64__) && !defined(RENUT_MISS_CENSUS)', "// batch 10, 5457: the next node's link, read through the node's own pointer (null: the card table)", '[[gnu::always_inline]] static inline u32 rex_pf_peek_l_(const uint8_t* h) {', '  u32 v;',
         '  __asm__("1:\\tldr %w0, %1\\n\\t.pushsection rex_spec_load, \\"a\\", %%progbits\\n\\t.balign 4\\n\\t.word 1b - .\\n\\t.popsection" : "=r"(v) : "m"(*(const u32*)h));', '  return __builtin_bswap32(v);', '}',
         '#define REX_PF_LIST_Q(r, site, link, ...) REX_PF_IF_(site, rex_pf_lines_(base, rex_pf_peek_l_((const uint8_t*)REX_ADDR_D(r, link)), __VA_ARGS__))', '#else', '#define REX_PF_LIST_Q(r, site, link, ...) REX_PF_LIST((u32)(r), site, link, __VA_ARGS__)', '#endif']
    for a, t in sorted([(on.end(), nl.join(q)), (of.end(), nl + '#define REX_PF_LIST_Q(...) ((void)0)')], reverse=True): s = s[:a] + t + s[a:]
    wr(p, s); n = 0
    for f in HOT(root):
        t = rd(f); u, k = PFL.subn(lambda m: 'REX_PF_LIST_Q(REX_RQ(%s), %s, %s, ' % m.groups() if int(m.group(3)) < 4096 else m.group(0), t)
        if u != t: wr(f, u); n += u.count('REX_PF_LIST_Q(')
    print(N + ': %d places' % n)
# ---- 5461
@idea
def i5461_card_address_in_its_own_width(root):
    """The card's look is an asm that reads the low half of its operand (`lsr w16, %w1, #12`, `RexQuietCardMark_%w1`: `mov w0, wN`), but it was handed `(uint64_t)(ea)`: an address held in 32 bits (a kept sum, rex_card_run, rex_cj) was extended for it
    (mov w20, w20; and x3, x3, #0xffffffff). It goes in as it is: 64 bits where it is a register, 32 where it is a sum. The same low half."""
    p = PCH(root); s = rd(p); n = 0
    for x in ('ea', 'a', 'b'):
        s, k = re.subn(r'"r"\(\(uint64_t\)\(%s\)\)' % x, '"r"((%s))' % x, s); n += k
    if n: wr(p, s)
    print('i5461_card_address_in_its_own_width: %d places' % n)
NEGD = re.compile(r'REX_RQ\(((?:l_|ll_)?r\d+)\), -\d')
CARDL = re.compile(r'\bREX_CARD(?:S\d|_RUN\w*)?\([^;]*\);'); BACKL = re.compile(r'\breturn\b')
def looks_more(L, B, at, i, r, ins, refs, cap=6000):
    """looks_from, and: a card's address and an access with a displacement below 0 cut the register to 32 bits ('3'); a register that is a reference to the caller's (or the context's) is wanted whole where the body is left ('W')"""
    S = looks_from(L, B, at, i, r, ins, cap); seen = set(); st = [(i + 1, at[i])]; n = 0; rx = re.compile(r'(?<![\w.])%s\b' % re.escape(r))
    while st:
        j, k = st.pop()
        if (j, k) in seen: continue
        seen.add((j, k)); y = B[k]; stop = False
        while j < y.b:
            t = strip_cmt(L[j]); n += 1
            if n > cap: return S
            if r in refs and BACKL.search(t) and not t.startswith('\tif (s.'): S.add('W')
            if r in t and rx.search(t):
                if any(x == r for x in NEGD.findall(t)): S.add('3')
                if any(rx.search(c) for c in CARDL.findall(t)): S.add('3')
                if j not in ins and re.match(r'^\t%s\.[us]64 = [^;{}]*;' % re.escape(r), t): stop = True; break
            j += 1
        if stop: continue
        if not y.succ and r in refs: S.add('W')
        for q in y.succ: st.append((B[q].a, q))
    return S
def refs_of(L, a, b, par): return set(re.findall(r'PPC\w+& (\w+)', par)) | set(re.findall(r'\tPPC\w+& (\w+) = ', '\n'.join(L[a:b])))
@idea
def i5430c_loaded_word_in_one_register_more_looks(root):
    """5430, which did not see that a card and an access with a displacement below 0 cut the register's value to 32 bits, nor that a register handed over by reference is wanted whole where the member is left (GCC inlines it and keeps the caller's
    64 bits). Exact as 5430."""
    def fn(L, a, b, nm, par):
        k = one_width2(L, a, b, nm, par); C = [i for i in range(a, b) if LOADDEF2.match(L[i])]
        if not C: return k
        B, lab, ok = blocks(L, a, b, par)
        if not ok: return k
        ins = set(INSIDE); at = {j: q for q, y in enumerate(B) for j in range(y.a, y.b)}; refs = refs_of(L, a, b, par); E = {}
        for i in C:
            if i in ins or i not in at: continue
            r = LOADDEF2.match(L[i]).group(2); S = looks_more(L, B, at, i, r, ins, refs)
            if S & {'3', 'P'} and S & {'A', '6', 'W'}: E[i] = LOADDEF2.sub(r'\1REX_VALUE_LOAD(\3);', L[i], 1); REC.append((nm, i, r, 2))
        for i, t in E.items(): L[i] = t
        return k + len(E)
    each(root, fn, 'i5430c_loaded_word_in_one_register_more_looks')
# ---- 5465
CNEG = re.compile(r'^\t((?:l_|ll_)?r\d+)\.s64 = (-\d+);((?: __asm__\("" : "\+r"\(\1\.u64\)\);)?)(?=\s*(?://.*)?$)')
def const_low(L, a, b, nm, par):
    global PARAMS
    T = [i for i in range(a, b) if CNEG.match(strip_cmt(L[i]).rstrip())]
    if not T: return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return 0
    sh = shared_names(L, a, b, par); PARAMS = frozenset(REG.findall(par)); at = {j: k for k, y in enumerate(B) for j in range(y.a, y.b)}; ins = frozenset(INSIDE); new = {}
    for i in T:
        m = CNEG.match(strip_cmt(L[i]).rstrip()); r, x = m.group(1), int(m.group(2))
        if x < -2**31 or i in ins or i not in at or r in ('l_r1', 'r1') or not low_only_from(L, B, at, i, r, sh | PARAMS): continue
        new[i] = '\t%s.u64 = %du;%s%s' % (r, x % 2**32, m.group(3), L[i][len(strip_cmt(L[i]).rstrip()):])
    for i, t in new.items(): L[i] = t
    return len(new)
@idea
def i5465_high_constant_in_32_bits(root):
    """`r11.s64 = -2095644672;` (lis of an address with the top bit set) is a 64-bit number with ones above: mov x + movk. Where every read up to the next whole write looks at the low half only (addresses, words, 32-bit compares) it is written as the
    32-bit number, one mov w. The walk is 5405's / 5425's over the blocks; registers the context or a caller shares keep their upper half."""
    each(root, const_low, 'i5465_high_constant_in_32_bits')
# ---- 5452b
@idea
def i5452b_trail_note_is_the_address_itself(root):
    """A trail note shifts its address to a line number (lsr #6) before it goes into the ring; only the helper thread reads the ring. It writes the address as it stands in the register, and the helper makes the line of it (rex/trail.h, Follower::addresses): what it matches, hashes and
    asks for is the same, entry for entry (trail_test.cpp, part 17). The pch says to the app which form it writes (REX_PF_TRAIL_ADDRESSES), so the two cannot disagree. Key: CMake RENUT_TRAIL_ADDRESSES; without it, or in a base without the change, the text means what it means today.
    Not where a game has `fan` rules: an address has no room for their class."""
    N = 'i5452b_trail_note_is_the_address_itself'; p = PCH(root); s = rd(p); n = 0; nl = '\r\n' if '\r\n' in s else '\n'
    if re.search(r'^#define REX_PF_FANS\b', s, re.M): print(N + ': 0 places (fan rules)'); return
    def q(m):
        nonlocal n
        n += 1; return m.group(1) + re.sub(r'\(u32\)\((ea\d?)\) >> 6\b', r'REX_PF_TRAIL_E_(\1)', m.group(2))
    t = re.sub(r'^(#define REX_PF_TRAIL\d?U?\([^)]*\) )(rex_pf_trail\d?u?_\([^\r\n]*)', q, s, flags=re.M)
    m = re.search(r'^#define REX_PF_TRAIL\(ea', t, re.M)
    # every writer has to change, or none: a line left among addresses would be one nobody asks for
    left = [l for l in t.split('\n') if re.match(r'#define REX_PF_TRAIL', l) and '>> 6' in l]
    if not n or not m or left: print(N + ': 0 places%s' % (' (a writer of another form)' if left else '')); return
    for f in HOT(root): assert not re.search(r'\brex_pf_trail\d?u?_\(|\bREX_PF_FAN\(', rd(f)), 'a trail entry written past the macros: ' + f
    s = t[:m.start()] + nl.join(['#if defined(RENUT_TRAIL_ADDRESSES)  // batch 10, 5452: the ring holds addresses, the helper makes the lines of them (rex/trail.h)', '#define REX_PF_TRAIL_ADDRESSES 1',
                                 '#define REX_PF_TRAIL_E_(ea) ((u32)(ea))', '#else', '#define REX_PF_TRAIL_E_(ea) ((u32)(ea) >> 6)', '#endif', '']) + t[m.start():]
    wr(p, s); print(N + ': %d places' % sum(len(re.findall(r'\bREX_PF_TRAIL\d?U?\(', rd(f))) for f in HOT(root)))
# ---- 5426k
PLAIN_ON = r'''#if defined(RENUT_PLAIN_ADD)  // batch 10, 5424 to 5426 (CMake, OFF: for one comparison on the console): a register whose upper half is zero: base + register without the extension
struct RexR64Z { u64 v; [[gnu::always_inline]] constexpr operator u32() const { return (u32)v; } };
struct RexR1Z { u64 v; constexpr explicit operator u32() const noexcept { return (u32)v; } };
template <> inline constexpr bool rex_is_r1_v<RexR1Z> = true;
template <> inline constexpr bool rex_is_r1_v<const RexR1Z> = true;
template <class T> inline constexpr bool rex_zero_above_v = std::is_same_v<std::remove_cvref_t<T>, RexR64Z> || std::is_same_v<std::remove_cvref_t<T>, RexR1Z>;
[[gnu::always_inline]] static inline u64 rex_addr_reg_(RexR64Z x) { return x.v; }
[[gnu::always_inline]] static inline u64 rex_addr_reg_(RexR1Z x) { return x.v; }
#define REX_RQZ(r) (RexR64Z{(r).u64})
#define REX_R1Z(r) (RexR1Z{(r).u64})
#define REX_U32Z(r) REX_RQZ(r)
#define REX_LOW_(x) ((u32)(x))
#define REX_PLAIN_ADD_(r) if constexpr (rex_zero_above_v<decltype(r)>) __asm__("add %x0, %x1, %x2" : "=r"(rex_p_) : "r"(base), "r"(rex_addr_reg_(r))); else
#else
#define REX_PLAIN_ADD_(r)
#endif
'''
PLAIN_OFF = '''#if !defined(REX_RQZ)  // batch 10, 5424 to 5426 without their key (RENUT_PLAIN_ADD): what the text was before
#define REX_RQZ(r) REX_RQ(r)
#define REX_R1Z(r) REX_R1((r).u32)
#define REX_U32Z(r) ((r).u32)
#define REX_LOW_(x) (x)
#endif
'''
# ---- 5468
@idea
def i5468_one_look_where_both_are_the_same_entry(root):
    """REX_PF_ARRAY_VIA looks at two entries of an array of pointers: the one `a` bytes on for its own lines, the one `b` bytes on for the lines behind its link. Tuned offsets can make both the same entry (a == b): then the word is looked at once.
    Exact: looks and prefetches have no result; the same lines are asked for, in the same order."""
    N = 'i5468_one_look_where_both_are_the_same_entry'; p = PCH(root); s = rd(p)
    m = [x for x in re.finditer(r'^#define REX_PF_ARRAY_VIA\(ea, site, a, ao, b, field, vo\) REX_PF_IF_\(site, \{ (static_assert\([^;]*\);) const uint8_t\* const rex_pg_ = \(const uint8_t\*\)REX_ADDR_D\(ea, 0\); '
                                  r'(rex_pf_lines_\(base, rex_pf_peek_q_\(rex_pg_ \+ \(a\)\), REX_PF_UNP_ ao\);) (rex_pf_list_\(base, rex_pf_peek_q_\(rex_pg_ \+ \(b\)\), \(field\), REX_PF_UNP_ vo\);) \}\)', s, re.M)]
    if len(m) != 1: print(N + ': 0 places'); return
    m = m[0]; s = s[:m.start()] + ('#define REX_PF_ARRAY_VIA(ea, site, a, ao, b, field, vo) REX_PF_IF_(site, { %s const uint8_t* const rex_pg_ = (const uint8_t*)REX_ADDR_D(ea, 0); const u32 rex_pn_ = rex_pf_peek_q_(rex_pg_ + (a)); '
        'rex_pf_lines_(base, rex_pn_, REX_PF_UNP_ ao); if constexpr ((a) == (b)) rex_pf_list_(base, rex_pn_, (field), REX_PF_UNP_ vo); else %s })' % (m.group(1), m.group(3))) + s[m.end():]
    wr(p, s); n = 0
    for f in HOT(root):
        for x in re.finditer(r'\bREX_PF_ARRAY_VIA\((?:REX_RQ\(\w+\)|[^,]*), 0x[0-9A-Fa-f]+u, (\d+), \([^()]*\), (\d+),', rd(f)): n += x.group(1) == x.group(2)
    print(N + ': %d places' % n)
# ---- 5469
ZEROA = re.compile(r'\b(REX_LOADV?_|BANJO_HOT_STORE_)D_(U8|U16|U32|U64|F32|F64|F32BE)(_C)?\(REX_RQE?\(((?:l_|ll_)?r\d+)(, \d+)?\), 0(?=[,)])')
LOOKA = re.compile(r'\bREX_RQE?\(((?:l_|ll_)?r\d+)(, \d+)?\)')
def zero_plain(L, a, b, nm, par):
    if not any(ZEROA.search(L[i]) for i in range(a, b)): return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return 0
    sh = shared_names(L, a, b, par); G = []; seen = set()
    def walk(k, st):
        todo = [(k, st)]
        while todo:
            k, st = todo.pop()
            if k in seen: continue
            seen.add(k); st = dict(st)
            for j in range(B[k].a, B[k].b):
                t = strip_cmt(L[j])
                if not t.strip() or LABEL.match(t): continue
                w = rw(ln(L, j))[2]; Z = {(m.group(4), m.group(5)) for m in ZEROA.finditer(t)}; free = LOOKA.sub('', ZEROA.sub('', t)); O = {(m.group(1), m.group(2)) for m in LOOKA.finditer(ZEROA.sub('', t))}
                odd = '\n' in L[j] or t.count('REX_LOAD') + t.count('_STORE_') + t.count(';') > 3 and '{' in t and any(x[0] in w for x in Z)
                for x in Z | O:
                    g = st.get(x)
                    if g is None: g = st[x] = dict(c=[], other=False); G.append(g)
                    if x in O or odd or x[0] in sh: g['other'] = True
                    if x in Z: g['c'].append((j, x))
                for x in [x for x in st if x[0] in w]: del st[x]
            for q in B[k].succ:
                if len(B[q].pred) == 1 and q != k: todo.append((q, st))
    for k in range(len(B)):
        if k == 0 or len(B[k].pred) != 1: walk(k, {})
    c = 0
    for g in G:
        if g['other']: continue
        for j, x in g['c']:
            t = strip_cmt(L[j]); n = ZEROA.sub(lambda m: '%s%s%s(%s.u32' % (m.group(1), m.group(2), m.group(3) or '', m.group(4)) if (m.group(4), m.group(5)) == x else m.group(0), t)
            if n != t: L[j] = n + L[j][len(t):]; c += 1
    return c
# ---- 5426n
PLAIN_ON_E = r'''#if defined(RENUT_PLAIN_ADD)  // batch 10, 5426n: the same for 5324's names behind a call
template <int K> struct RexR64EZ { u64 v; [[gnu::always_inline]] constexpr operator u32() const { return (u32)v; } };
template <int K> struct RexR1EZ { u64 v; constexpr explicit operator u32() const noexcept { return (u32)v; } };
template <int K> inline constexpr bool rex_zero_above_v<RexR64EZ<K>> = true;
template <int K> inline constexpr bool rex_zero_above_v<RexR1EZ<K>> = true;
template <int K> inline constexpr int rex_ep_v<RexR64EZ<K>> = K;
template <int K> inline constexpr int rex_ep_v<RexR1EZ<K>> = K;
template <int K> inline constexpr bool rex_is_r1e_v<RexR1EZ<K>> = true;
template <int K> [[gnu::always_inline]] static inline u64 rex_addr_reg_(RexR64EZ<K> x) { return x.v; }
template <int K> [[gnu::always_inline]] static inline u64 rex_addr_reg_(RexR1EZ<K> x) { return x.v; }
#define REX_RQEZ(r, k) (RexR64EZ<(k)>{(r).u64})
#define REX_R1EZ(r, k) (RexR1EZ<(k)>{(r).u64})
#define REX_PLAIN_ADD_E_(r) if constexpr (rex_zero_above_v<std::remove_cvref_t<decltype(r)>>) __asm__("add %x0, %x1, %x2" : "=r"(rex_p_) : "r"(base), "r"(rex_addr_reg_(r)), "i"(rex_ep_v<std::remove_cvref_t<decltype(r)>>)); else
#else
#define REX_PLAIN_ADD_E_(r)
#endif
'''
PLAIN_OFF_E = '''#if !defined(REX_RQEZ)
#define REX_RQEZ(r, k) REX_RQE(r, k)
#define REX_R1EZ(r, k) REX_R1E((r).u32, k)
#endif
'''
_RQE = re.compile(r'\bREX_RQE\(((?:l_|ll_)?r\d+), (\d+)\)'); _R1EF = re.compile(r'\bREX_(?:R1E\(l_r1\.u32, (\d+)\)|RQE\(l_r1, (\d+)\))')
def plain_add_all(root, N):
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    a = '#define REX_R1(x) (RexR1U32{(u32)(x)})' + nl; b = '__asm__("add %x0, %x1, %w2, uxtw" : "=r"(rex_p_) : "r"(base), "r"(rex_addr_reg_(r)));'
    if s.count(a) != 1 or s.count(b) != 1 or s.index(a) > s.index(b): print(N + ': 0 places (another pch)'); return
    s = s.replace(b, 'REX_PLAIN_ADD_(r) ' + b).replace(a, a + PLAIN_ON.replace('\n', nl))
    a = re.search(r'^#define REX_R1E\(x, k\) \(RexR1E<\(k\)>[^\n]*\n', s, re.M); b = '__asm__("add %x0, %x1, %w2, uxtw" : "=r"(rex_p_) : "r"(base), "r"(rex_addr_reg_(r)), "i"(rex_ep_v'; E = bool(a) and s.count(b) == 1 and a.end() < s.index(b)
    if E: s = s.replace(b, 'REX_PLAIN_ADD_E_(r) ' + b); s = s[:a.end()] + PLAIN_ON_E.replace('\n', nl) + s[a.end():]
    wr(p, s.rstrip('\r\n') + nl + (PLAIN_OFF + (PLAIN_OFF_E if E else '')).replace('\n', nl)); n = f = e = q = tot = te = 0
    def u32z(m, Z, w, still):
        r = m.group(2); return 'REX_%s(REX_U32Z(%s), ' % (m.group(1), r) if (still if r == 'l_r1' else r in Z and r not in w) else m.group(0)
    for p in HOT(root):
        s = rd(p); L = s.split('\n'); cand = {i: strip_cmt(x).rstrip() for i, x in enumerate(L) if x[:1] == '\t' and CUTDEF.match(strip_cmt(x).rstrip())}; k = 0
        for a, b, nm, par in reversed(bodies(L)): k += cut_low(L, a, b, nm, par)
        if not k and not re.search(r'\bREX_(?:RQE?|R1E?)\(', s) and not _ZF.search(s): continue
        z0 = ZFile(L)
        for i, Z in z0.lines():
            t = u = strip_cmt(L[i])
            if 'REX_' not in t: continue
            w = set(rw_here(t)[2]) if t.count(';') > 1 else (); still = 'l_r1 = ' not in t and not re.search(r'\bl_r1(?:\.\w+)? [-+]?= ', t); ok = lambda r: r in Z and r not in w and r != 'l_r1'
            if Z or 'l_r1' in t: u = _ZF.sub(lambda m: u32z(m, Z, w, still), u); f += u != t
            tot += len(_RQ.findall(u)); te += len(_RQE.findall(u)); v = u
            u = _RQ.sub(lambda m: 'REX_RQZ(%s)' % m.group(1) if ok(m.group(1)) else m.group(0), u)
            if still: u = _R1.sub(lambda m: 'REX_R1Z(l_r1)' if m.group(1) else 'REX_RQZ(l_r1)', u)
            n += u != v; v = u
            if E:
                u = _RQE.sub(lambda m: 'REX_RQEZ(%s, %s)' % m.groups() if ok(m.group(1)) else m.group(0), u)
                if still: u = _R1EF.sub(lambda m: 'REX_R1EZ(l_r1, %s)' % m.group(1) if m.group(1) else 'REX_RQEZ(l_r1, %s)' % m.group(2), u)
                e += u != v
            if u != t: L[i] = u + L[i][len(t):]; k += 1
        for i, o in cand.items():   # the cuts under the key as well: without it the text means the old statement
            t = strip_cmt(L[i]).rstrip()
            if t == o: continue
            m = CUTDEF.match(o); r, x = m.group(1), m.group(3); new = '%du' % (int(x) % 2**32) if x[0] == '-' else '(u32)(%s)' % x
            assert t == '\t%s.u64 = %s;%s' % (r, new, m.group(4)), (o, t)
            L[i] = '\t%s.u64 = REX_LOW_(%s);%s' % (r, x, m.group(4)) + L[i][len(t):]; q += 1
        if k: wr(p, '\n'.join(L))
    print('%s: %d places (%d and %d behind calls, %d in other forms, %d cuts; of %d and %d registers)' % (N, n + e + f + q, n, e, f, q, tot, te))
@idea
def i5426n_plain_add_under_a_key(root):
    """5426k (key RENUT_PLAIN_ADD, OFF), also for the pointers that CA's 5324 names anew behind calls (REX_RQE, REX_R1E: a fifth of all addresses), and with a walk that knows such a name as an address."""
    plain_add_all(root, 'i5426n_plain_add_under_a_key')
# ---- 5475
ZEROL = re.compile(r'\bREX_LOAD_D_(U8|U32|U64)\((REX_RQE?\(((?:l_|ll_)?r\d+)(, \d+)?\)), 0\)')
LOADI = r'''// batch 10, 5475: a load that shares its host pointer with nothing: the whole load is the asm, no sum in front of it (it reads guest memory, as any load does: stores in front of it stay there)
#if defined(__SWITCH__) && defined(__aarch64__) && !defined(RENUT_MISS_CENSUS) && !defined(REX_LOAD_I_U32)
#define REX_I_VOL_
#define REX_AT_I_(T, INS, q) ({ T rex_v_; __asm__(INS ", [%1, %w2, uxtw]" : "=r"(rex_v_) : "r"(base), "r"(rex_addr_reg_(q)), "m"(*(const REX_I_VOL_ uint8_t(*)[0x100000000ull])base)); rex_v_; })
#define REX_LOAD_I_U8(q) REX_AT_I_(uint64_t, "ldrb %w0", q)
#define REX_LOAD_I_U32(q) __builtin_bswap32(REX_AT_I_(uint32_t, "ldr %w0", q))
#define REX_LOAD_I_U64(q) __builtin_bswap64(REX_AT_I_(uint64_t, "ldr %x0", q))
#elif !defined(REX_LOAD_I_U32)
#define REX_LOAD_I_U8(q) REX_LOAD_D_U8(q, 0)
#define REX_LOAD_I_U32(q) REX_LOAD_D_U32(q, 0)
#define REX_LOAD_I_U64(q) REX_LOAD_D_U64(q, 0)
#endif
'''
def loadi_pch(root, N, vol=False):
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'; m = re.search(r'^#define REX_KA\(k\)', s, re.M)
    if 'REX_LOAD_I_U32' in s: return True
    if not m or 'rex_addr_reg_(RexR64 x)' not in s: print(N + ': 0 places (another pch)'); return False
    wr(p, s[:m.start()] + (LOADI.replace('#define REX_I_VOL_\n', '// (volatile: without it GCC takes the asm for an instruction that cannot fault, and its if-conversion may run the load on the way where a test has just said no)\n#define REX_I_VOL_ volatile\n') if vol else LOADI).replace('\n', nl) + s[m.start():]); return True
def lone_zero(L, a, b, nm, par):
    """5469's places that are loads in a statement `r.u64 = REX_LOAD..`"""
    was = L[a:b]; n = zero_plain(L, a, b, nm, par); k = 0
    if not n: return 0
    for i in range(a, b):
        o = was[i - a]
        if L[i] == o: continue
        t = strip_cmt(o); L[i] = o; m = re.match(r'^\t(?:l_|ll_)?r\d+\.u64 = (?:REX_VALUE_LOAD\()?(?=REX_LOAD_D_(U8|U32|U64)\()', t)
        if m and t.count(';') == 1 and len(ZEROL.findall(t)) == 1: L[i] = ZEROL.sub(r'REX_LOAD_I_\1(\2)', t) + o[len(t):]; k += 1
    return k
@idea
def i5475b_and_never_in_front_of_its_test(root):
    """5475, whose asm GCC may run early: an asm without `volatile` counts as an instruction that cannot fault (rtlanal.cc, may_trap_p_1), so `if (p) x = load(p)` could become a load and a csel (ifcvt.cc, noce_try_cmove_arith), and the load of address 0 would fault.
    Its memory operand is volatile here: side_effects_p sees it and the if-conversion leaves the block alone; the asm itself is no barrier to the scheduler."""
    N = 'i5475b_and_never_in_front_of_its_test'
    if loadi_pch(root, N, True): each(root, lone_zero, N)
