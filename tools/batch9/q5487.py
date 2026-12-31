"""tools/codegen_batch9.py: i5487 (batch 10, agent CB, 2026-12-28); HOT and IDEAS come from the runner. The general form of agent Y's 1790."""
import re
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
    return out
LABEL = re.compile(r'^(loc_[0-9A-Za-z_]+|LOC\w*):')
GOTO = re.compile(r'\bgoto (\w+);')
def strip_cmt(l):
    k = l.find('  // ')
    return l if k < 0 else l[:k]
class Blk: __slots__ = ('a', 'b', 'labels', 'succ', 'pred', 'term', 'cond', 'live_in', 'live_out', 'hit', 'use', 'df')
CGO = re.compile(r'^\tif \((?:__builtin_expect_with_probability\()?(!?(?:cr\d|l_cr\d)\.(?:lt|gt|eq|so)|ctr\.u32 [!=]= 0(?: && !?cr\d\.\w+)?)(?:, 1, [\d.]+\))?\) goto (\w+);\r?$')
INSIDE = set()   # lines inside braces that go over several lines (of the body blocks() saw last): they may not run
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
def idea(f): IDEAS[f.__name__] = f; return f
def each(root, fn, name):
    """fn(L, a, b, name, par) -> number of places; L edited in place, one list entry a line (an entry may be made '' or hold several lines)"""
    n = 0; nf = 0
    for p in HOT(root):
        s = rd(p); L = s.split('\n'); k = 0
        for a, b, nm, par in bodies(L): k += fn(L, a, b, nm, par)
        if k: wr(p, '\n'.join(L)); n += k; nf += 1
    print('%s: %d places in %d files' % (name, n, nf))
_R87 = r'(?:l_|ll_|m_|ctx\.)?r1'
_SV87 = re.compile(r'^\tif \(s\.Note\(\(u32\)\(ea\), 16\)\) simde_mm_store_si128\(\(simde__m128i\*\)REX_STACK_VEC\((?:REX_R1Z?\()?(%s)(?:\.u32)?\)?, (-\d+), ea\), (?:REX_BSWAP128(?:_BY|_TWO)?\((simde_mm_load_si128\(\(simde__m128i\*\)(?:l_|ll_)?v\d+\.u8\))(?:, rex_swt)?\)|(rraw_\w+))\);\s*$' % _R87)
_SS87 = re.compile(r'^\t(BANJO_HOT_STORE_D_(F32BE|F32ANY|F32|F64|U32|U64))\((REX_R1Z?\((%s)(?:\.u32)?\)), (-\d+), ((?:l_|ll_)?[rf]\d+\.(?:f64|u32|u64|s64))\);\s*$' % _R87)
_REF87 = re.compile(r'(?:\bREX_R(?:1[ZP]?|QZ?)\((?P<x>%s)(?:\.u32)?\), |(?<![\w.])(?P<y>%s)\.u32, |\(u32\)\((?P<z>%s)\.u32\) \+ \()(?P<k>-?\d+)(?=[,)])' % (_R87, _R87, _R87))
_ref87 = lambda t: [(m['x'] or m['y'] or m['z'], int(m['k'])) for m in _REF87.finditer(t)]
# where else the frame's register may stand: its own copy at the top, the context's word of it, the word stored as the frame's chain, the address of a load that must not run (all of them at or above the register, the slots lie below it)
_FREE87 = re.compile(r'^\t(?:const )?PPCRegister&? \w+(?: = ctx\.r1|\{\});|\bctx\.r1(?:\.u64)? = \w+(?:\.u64)?;|\bREX_STACK_RANGE\(\w+\)|(?<=, )(?:l_|ll_|m_)?r1\.u32(?=\)+;)|(?<= \? )(?:l_|ll_|m_)?r1\.u32(?= : )|\bea = \d+ \+ (?:l_|ll_|m_)?r1\.u32;')
_ANY87 = re.compile(r'(?<![\w.])(?:l_|ll_|m_|ctx\.)?r1\b')
_PT87 = re.compile(r'^\t((?:l_|ll_|t_)?r\d+)\.[su]64 = (?:REX_ONE_SUM\()?(%s)\.[su]64 \+ (-?\d+)\)?;\s*$' % _R87)
_CP87 = re.compile(r'^\t((?:ctx\.|l_|ll_|t_)?(?:r\d+|temp))(?:\.u(?:32|64))? = ((?:ctx\.|l_|ll_|t_)?r\d+)(?:\.u(?:32|64))?;\s*$')
_LN87 = re.compile(r'\bREX_STACK_(?:LANE|LANE_PLAIN|WORD)(_R)?\(\w+, \d, ')
_FB87 = re.compile(r'^\t(fb\d+)\.u32 = REX_LOAD_D_U32\(REX_R1[ZP]?\((%s)(?:\.u32)?\), (-\d+)\);\s*$' % _R87)
_OUT87 = re.compile(r'\bctx, base\b|\(ctx\b|\breturn\b|REX_PROMOTED|REX_CALL|REX_TRUSTED|RexCall|INDIRECT|Native|\bsub_[0-9A-F]{8}\(|__imp__|REX_INTERLOCKED|REX_SYNC|setjmp|longjmp|__builtin_trap|\bREX_INL|REX_LEAF')
TRACE87 = None
def _lanes87(t):
    """the line without the last argument of its lane macros, and those arguments"""
    old = []; o = ''; at = 0
    while True:
        m = _LN87.search(t, at)
        if not m: return o + t[at:], old
        d = 1; j = m.end()
        while d: d += {'(': 1, ')': -1}.get(t[j], 0); j += 1
        old.append(t[m.end():j - 1]); o += t[at:m.end()] + '0)'; at = j
def _depth87(B):
    """how many loops each block stands in: strongly connected parts, each again without the blocks it is entered at"""
    D = [0] * len(B)
    def go(N):
        idx = {}; low = {}; st = []; on = set(); out = []
        for r in N:
            if r in idx: continue
            W = [(r, iter([q for q in B[r].succ if q in N]))]; idx[r] = low[r] = len(idx); st.append(r); on.add(r)
            while W:
                v, it = W[-1]; q = next(it, None)
                if q is None:
                    W.pop()
                    if W: low[W[-1][0]] = min(low[W[-1][0]], low[v])
                    if low[v] == idx[v]:
                        c = set()
                        while True:
                            x = st.pop(); on.discard(x); c.add(x)
                            if x == v: break
                        if len(c) > 1 or v in B[v].succ: out.append(c)
                elif q not in idx: idx[q] = low[q] = len(idx); st.append(q); on.add(q); W.append((q, iter([z for z in B[q].succ if z in N])))
                elif q in on: low[v] = min(low[v], idx[q])
        for c in out:
            for x in c: D[x] += 1
            e = {x for x in c if x == 0 or any(p not in c for p in B[x].pred)} or {min(c)}
            go(c - e)
    go(set(range(len(B)))); return D
def _often87(B, D):
    """how often a block runs, roughly: eight turns a loop, half and half at a branch inside, a way out of a loop not counted against the turn"""
    n = len(B); st = [0] * n; order = []; back = set(); W = [(0, iter(B[0].succ))]; st[0] = 1
    while W:
        v, it = W[-1]; q = next(it, None)
        if q is None: W.pop(); st[v] = 2; order.append(v)
        elif not st[q]: st[q] = 1; W.append((q, iter(B[q].succ)))
        elif st[q] == 1: back.add((v, q))
    P = [0.0] * n; head = {q for v, q in back}; E = {}
    for v in reversed(order):
        if v == 0 or v in head: P[v] = 1.0
        S = B[v].succ; stay = [q for q in S if D[q] >= D[v]]
        for q in S:
            w = P[v] / len(stay) if q in stay else P[v] if not stay else min(P[v], 1.0)
            E[v, q] = 8 ** min(D[v], D[q]) * w
            if (v, q) not in back and D[q] <= D[v]: P[q] = min(1.0, P[q] + w)
            elif (v, q) not in back: P[q] = 1.0
    return [8 ** D[v] * P[v] for v in range(n)], E
def slots_on_the_way_out(L, a, b, nm, par):
    T = {i: strip_cmt(L[i]).rstrip('\r') for i in range(a, b)}
    if not any(_SV87.match(t) or _SS87.match(t) for t in T.values()): return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok or not B: return 0
    ins = set(INSIDE); dep = _depth87(B)
    if not any(dep): return 0
    fq, fe = _often87(B, dep)
    R = {r for t in T.values() for r, k in _ref87(t)} | {m.group(2) for t in T.values() for m in [_PT87.match(t)] if m}
    if len(R) != 1: return 0
    for t in T.values():       # the register in a form not known here: it could be the address of a slot
        if _PT87.match(t) or re.match(r'\s*//', t): continue
        t = _FREE87.sub('', _REF87.sub('', re.sub(r'\bea = REX_STACK_VEC_EA\((?:%s)\.u32,[^;]*;' % _R87, '', t)))
        if _ANY87.search(t) and not re.match(r'^\t(?:const )?PPCRegister&? ', t): return 0
    R = R.pop(); num = re.compile(r'(?<![\w.])%s(?:\.\w+)? (?:[-+]?)= |(?:\+\+|--)%s\b' % (re.escape(R), re.escape(R)))
    if any(num.search(t) and not re.match(r'^\t(?:const )?PPCRegister&? %s = ' % re.escape(R), t) for t in T.values()): return 0
    site = {}; eff = {}; fbk = {}      # line -> key; line -> ('w', off, n, sure) stores, ('r', [(off, n)]) loads, ('all',)
    # singles read from a slot only for the lane macros' last argument
    expo = set()
    for y in B:
        seen = set()
        for i in range(y.a, y.b):
            m = _FB87.match(T[i]); t = _lanes87(T[i])[0]
            if re.match(r'^\t(?:\[\[maybe_unused\]\] )?PPC\w+ ', t): continue      # a declaration
            for f in re.findall(r'\b(fb\d+)\b', t if not m else ''):
                if f not in seen: expo.add(f)
            if m: seen.add(m.group(1))
            else:
                for f in re.findall(r'\b(fb\d+)\.u32 = ', t): seen.add(f)
    for y in B:
        for i in range(y.a, y.b):
            m = _FB87.match(T[i])
            if not m or m.group(1) in expo or i in ins: continue
            good = True
            for j in range(i + 1, y.b):
                t = _lanes87(T[j])[0]
                if re.search(r'\b%s\.u32 = ' % m.group(1), t): break
                if re.search(r'\b%s\b' % m.group(1), t): good = False; break
            if good: fbk[i] = int(m.group(3))
    # registers that hold r1 + k
    IN = [None] * len(B); IN[0] = {}; work = [0]; leak = [False]
    def step(i, st, note):
        t0 = T[i]; m = _PT87.match(t0)
        if m and i not in ins: st[m.group(1)] = frozenset([int(m.group(3))]); return
        t = _lanes87(t0)[0]
        if re.search(r'\bea = ', t) and i not in ins: st.pop('ea', None)
        t = re.sub(r'\bea = REX_STACK_VEC_EA\([^;]*;', '', t); c = _CP87.match(t)
        if c and i not in ins and c.group(2) in st: st[c.group(1)] = st[c.group(2)]; return
        c = re.match(r'^\tea = \(((?:l_|ll_|t_)?r\d+)\.u32(?: \+ (\d+)u)?\) & ~0xF;\s*$', t)
        if c and i not in ins:
            if c.group(1) in st: st['ea'] = frozenset((q + int(c.group(2) or 0)) & ~15 for q in st[c.group(1)])
            return
        rd = []
        for r in list(st):
            g = re.escape(r); n0 = len(re.findall(r'(?<![\w.])%s\b' % g, t)); w = 0 if re.search(r'\bif \(', t) else len(re.findall(r'(?<![\w.])%s(?:\.(?:u64|s64|f64))? = ' % g, t)) if r != 'temp' else len(re.findall(r'(?<![\w.])temp\.(?:u32|s32|f32) = ', t))
            k = n0 - w
            u = len(re.findall(r'(?<![\w.])%s\.u32 & (?:~0xF|0xF)\b' % g, t)) + len(re.findall(r'\bREX_LOAD_SPLAT\(%s\.u32\)' % g, t))
            if r == 'ea' and re.search(r'store_si128\(\(simde__m128i\*\)REX_RAW_ADDR\(ea\)', t):
                if note is not None: note[i] = 'all'
                continue
            if r == 'ea': u = len(re.findall(r'\bREX_RAW_ADDR\(ea\)', t))
            if k:
                if u == k and 'STORE' not in t and 'store_si128((simde__m128i*)REX_RAW' not in t: rd += [(q & ~15, 16) for q in st[r]]
                elif _OUT87.search(t) or re.match(r'^\t\{ ctx\.', t): pass
                else: leak[0] = True
            if w and i not in ins: del st[r]
        if rd and note is not None and note.get(i) != 'all': note.setdefault(i, []).extend(rd)
    while work:
        x = work.pop(); st = dict(IN[x])
        for i in range(B[x].a, B[x].b): step(i, st, None)
        for q in B[x].succ:
            if IN[q] is None: IN[q] = dict(st); work.append(q); continue
            ch = False
            for r, v in st.items():
                if not v <= IN[q].get(r, frozenset()): IN[q][r] = IN[q].get(r, frozenset()) | v; ch = True
            if ch: work.append(q)
    if leak[0]: return 0
    ptr = {}
    for x in range(len(B)):
        if IN[x] is not None:
            st = dict(IN[x])
            for i in range(B[x].a, B[x].b): step(i, st, ptr)
    for i in range(a, b):
        t0 = T[i]; m = _SV87.match(t0)
        if m: site[i] = ('V', int(m.group(2)), 16); eff[i] = ('w', int(m.group(2)), 16, i not in ins); continue
        m = _SS87.match(t0)
        if m: n = 8 if '64' in m.group(2) else 4; site[i] = (m.group(1), int(m.group(5)), n); eff[i] = ('w', int(m.group(5)), n, i not in ins); continue
        if re.match(r'\s*if \(s\.Stopped\(\)\) return;\s*$', t0): continue
        t = _lanes87(t0)[0]
        if _OUT87.search(t) or ptr.get(i) == 'all': eff[i] = ('all',); continue
        t = re.sub(r'\bea = REX_STACK_VEC_EA\([^;]*;', '', t); q = [] if i in fbk else [(k, 16) for r, k in _ref87(t)]
        q += ptr.get(i, [])
        if q: eff[i] = ('r', q)
    words = lambda o, n: set(range(o & ~3, o + n, 4)); U = set()
    for k in site.values(): U |= words(k[1], k[2])
    def back(x, live, out=None):
        for i in range(B[x].b - 1, B[x].a - 1, -1):
            if out is not None: out[i] = live
            e = eff.get(i)
            if not e: continue
            if e[0] == 'all': live = set(U)
            elif e[0] == 'r': live = live | (set().union(*[words(*q) for q in e[1]]) & U)
            elif e[3]: live = live - {w for w in words(e[1], e[2]) if w >= e[1]}
        return live
    LI = [set() for _ in B]; ch = True
    ends = [y.term == 'ret' or not y.succ or y.b == b and y.term != 'goto' for y in B]
    lo = lambda x: set(U) if ends[x] else set().union(*[LI[q] for q in B[x].succ])
    while ch:
        ch = False
        for x in range(len(B) - 1, -1, -1):
            v = back(x, lo(x))
            if v != LI[x]: LI[x] = v; ch = True
    after = {}
    for x in range(len(B)): back(x, lo(x), after)
    n = 0; decl = []; gone = set(); before = {}; edges = {}
    keys = [k for k in dict.fromkeys(site.values()) if k[1] < 0 and k[1] % 4 == 0]
    for kn, k in enumerate(keys):
        W = words(k[1], k[2]); S = [i for i in site if site[i] == k]
        if any(i in ins for i in S): continue
        def run(x, p, fl=None):
            for i in range(B[x].a, B[x].b):
                if site.get(i) == k: p = 1
                elif i in eff:
                    e = eff[i]; hit = e[0] == 'all' or e[0] == 'r' and any(words(*q) & W for q in e[1]) or e[0] == 'w' and words(e[1], e[2]) & W
                    if hit and p:
                        lv = W if e[0] == 'all' else W & (after[i] - {w for w in words(e[1], e[2]) if e[3]} if e[0] == 'w' else after[i] | set().union(*[words(*q) for q in e[1]]))
                        if lv and fl is not None: fl.append(i)
                        p = 0
                if p and not (after[i] & W): p = 0
            return p
        def flow(again):
            O = [1] * len(B); I = [0] * len(B); ch = True
            while ch:
                ch = False
                for x, y in enumerate(B):
                    p = int(x != 0 and bool(y.pred) and (x in again or all(O[q] for q in y.pred)) and bool(LI[x] & W)); o = run(x, p)
                    if p != I[x] or o != O[x]: I[x] = p; O[x] = o; ch = True
            return O, I
        again = set()      # where ways with and without a waiting value meet and the ones without are the rarer: those read the slot back
        for _ in range(9):
            O, I = flow(again)
            q = {x for x in range(1, len(B)) if x not in again and not I[x] and LI[x] & W and any(O[z] for z in B[x].pred) and
                 (sum(fe[z, x] for z in B[x].pred if not O[z]), 0) <= (sum(fe[z, x] for z in B[x].pred if O[z]), 0)}
            if not q: break
            again.add(min(q))
        else: continue
        if any(not any(O[z] for z in B[x].pred) for x in again): continue
        back2 = [(z, x) for x in again for z in B[x].pred if not O[z]]
        fl = []; E = []
        for x, y in enumerate(B):
            if y.pred or x == 0: run(x, I[x], fl)
            for q in y.succ:
                if O[x] and not I[q] and LI[q] & W: E.append((x, q))
            if ends[x] and O[x] and y.term != 'ret': fl.append(None)
        if None in fl: continue
        at = {i: x for x, y in enumerate(B) for i in range(y.a, y.b)}
        if not max(dep[at[i]] for i in S): continue
        cost = sum(fq[at[i]] for i in fl) + sum(fe[e] for e in E + back2); gain = sum(fq[at[i]] for i in S)
        if TRACE87 is not None: TRACE87.append((nm, k, [i - a for i in S], [round(fq[at[i]]) for i in S], [(i - a, T[i].strip()[:70]) for i in fl], [(B[x].a - a, B[q].a - a, round(fe[x, q])) for x, q in E], [(B[x].a - a, B[q].a - a, round(fe[x, q])) for x, q in back2], round(cost), round(gain)))
        if cost > .6 * gain: continue
        v = 'rex_slot%d_%d' % (kn, -k[1]); n += len(S)
        if k[0] == 'V':
            decl.append('\tsimde__m128i %s{};  // 5487' % v); raw = {bool(_SV87.match(T[i]).group(4)) for i in S}
            if len(raw) != 1: decl.pop(); n -= len(S); continue
            for i in S: m = _SV87.match(T[i]); L[i] = '\t%s = %s;  // 5487: stored on the way out' % (v, m.group(3) or m.group(4))
            put = 'if (s.Note((u32)(%s.u32) + (%d), 16)) simde_mm_store_si128((simde__m128i*)REX_STACK_VEC(REX_R1(%s.u32), %d, (u32)(%s.u32) + (%d)), %s);' % (R, k[1], R, k[1], R, k[1], v if raw == {True} else 'REX_BSWAP128(%s)' % v)
            get = '%s = %s;' % (v, ('%s' if raw == {True} else 'REX_BSWAP128(%s)') % ('simde_mm_load_si128((simde__m128i*)REX_STACK_VEC(REX_R1(%s.u32), %d, (u32)(%s.u32) + (%d)))' % (R, k[1], R, k[1])))
        else:
            r1x = _SS87.match(T[S[0]]).group(3); fs = k[0].endswith(('F32BE', 'F32ANY', 'F32')); ty = 'float' if fs else 'double' if k[0].endswith('F64') else 'uint64_t' if k[0].endswith('U64') else 'uint32_t'
            if k[0].endswith(('F64', '_F32')): n -= len(S); continue
            decl.append('\t%s %s{};  // 5487' % (ty, v))
            for i in S: m = _SS87.match(T[i]); L[i] = '\t%s = %s;  // 5487: stored on the way out' % (v, ('float(%s)' if k[0].endswith('BE') else 'REX_SINGLE_AS_STORED(%s)' if fs else '%s') % m.group(6))
            put = 'BANJO_HOT_STORE_D_%s(%s, %d, %s);' % ('U64' if k[2] == 8 else 'U32', r1x, k[1], 'std::bit_cast<u32>(%s)' % v if fs else v)
            get = '%s = %s;' % (v, ('std::bit_cast<float>(uint32_t(%s))' if fs else '%s') % ('REX_LOAD_D_U%d(%s, %d)' % (8 * k[2], r1x, k[1])))
        gone |= W
        for i in fl: before.setdefault(i, []).append(put)
        for e in E: edges.setdefault(e, []).append(put)
        for e in back2: edges.setdefault(e, []).append(get)
    if not n: return 0
    for i in range(a, b):      # the words of those slots come out of the register on every target
        if i in fbk and words(fbk[i], 4) & gone: L[i] = '\t;  // 5487: read out of the register below'
        elif _LN87.search(T[i]): L[i] = re.sub(r'\bREX_STACK_(LANE|LANE_PLAIN|WORD)\((?=\w+, \d, )', r'REX_STACK_\1_R(', L[i])
    for (x, q), P in edges.items():
        y = B[x]; tx = B[q].labels; done = False
        for i in range(y.a, y.b):
            for g in tx:
                if re.match(r'^\tgoto %s;' % g, L[i]): before.setdefault(i, []).extend(P); done = True
                elif re.search(r'\bgoto %s;' % g, strip_cmt(L[i])): L[i] = re.sub(r'\bgoto %s;' % g, lambda m: '{ %s %s }' % (' '.join(P), m.group(0)), L[i]); done = True
        if q == x + 1 and y.term in ('cgoto', 'fall', None): before.setdefault(B[q].a, []).extend(P)
        elif not done: raise AssertionError('5487: a way without a jump in %s' % nm)
    for i, P in before.items(): L[i] = ''.join('\t%s  // 5487\n' % p for p in P) + L[i]
    L[a] = '\n'.join(decl) + '\n' + L[a]
    return n
@idea
def i5487_scratch_slots_stored_on_the_way_out(root):
    """A member keeps scratch vectors and words below the stack pointer (stvx to r1 - 160; the words it wants are read back, which the tools take out of the register). In a loop every turn stores them again (a turned vector and a store each), and
    nothing reads the slot before the next turn overwrites it: the value waits in its register and is stored where a way out of the loop, a call or a load wants the slot (partly dead stores, moved down the flow graph; loops with any number of
    exits, where 1790 takes those with one). Exact: at each load, call, return and end the slot holds the same bytes; the words below r1 belong to this function alone, as in 1790."""
    each(root, slots_on_the_way_out, 'i5487_scratch_slots_stored_on_the_way_out')
