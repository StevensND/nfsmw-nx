"""tools/codegen_batch9.py: i5489 (batch 10, agent CB, 2026-12-28); HOT and IDEAS come from the runner. The first thought was agent Q's 907."""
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
_SI89 = re.compile(r'^\tif \(REX_SILENT_D_U\d+\((?:REX_\w+\()?((?:l_|ll_|m_|t_|ctx\.)?r\d+)(?:\.u(?:32|64))?\)?, (-?\d+), [^;{}]*\)\) (?=BANJO_HOT_STORE_D_U\d+(?:_C)?\((?:REX_\w+\()?\1\b[^,]*, \2, [^;{}]*\);)')
_US89 = re.compile(r'^\tBANJO_HOT_STORE_D_(\w+?)(?:_C|_R)?\((?:REX_\w+\()?((?:l_|ll_|m_|t_|ctx\.)?r\d+)(?:\.u(?:32|64))?\)?, (-?\d+), ')
_DF89 = re.compile(r'(?<![\w.])((?:l_|ll_|m_|t_|ctx\.)?r\d+)(?:\.[su](?:64|32|16|8))? = ')
def silent_looks(L, a, b, nm, par):
    if not any(_SI89.match(L[i]) for i in range(a, b)): return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return 0
    ins = set(INSIDE); X = {i: (m.group(1), int(m.group(2))) for i in range(a, b) if i not in ins and (m := _SI89.match(L[i]))}
    def ev(i):
        "the store that asks nothing in this line, and the registers it writes"
        l = strip_cmt(L[i]); m = _US89.match(l) if i not in ins else None
        return (m.group(2), int(m.group(3))) if m else None, set(_DF89.findall(l))
    E = {i: ev(i) for i in range(a, b)}; TOP = None
    def flow(back):
        "what was stored on every way to a line (back: what will be on every way from it) through a register that still holds the same"
        S = [TOP] * len(B); at = {}
        def step(k, s, note):
            s = set(s); r = range(B[k].b - 1, B[k].a - 1, -1) if back else range(B[k].a, B[k].b)
            for i in r:
                u, w = E[i]
                if note and i in X: at[i] = {x for x in s if x[0] == X[i][0]}
                if back:
                    if w: s = {x for x in s if x[0] not in w}
                    if u: s.add(u)
                else:
                    if u: s.add(u)
                    if w: s = {x for x in s if x[0] not in w}
            return s
        def meet(k):
            N = B[k].succ if back else B[k].pred
            if not N or (back and B[k].term == 'ret') or (not back and k == 0): return set()
            V = [S[n] for n in N if S[n] is not TOP]; return set.intersection(*V) if V else TOP
        ch = True
        while ch:
            ch = False
            for k in (range(len(B) - 1, -1, -1) if back else range(len(B))):
                m = meet(k)
                if m is TOP: continue
                s = step(k, m, False)
                if s != S[k]: S[k] = s; ch = True
        for k in range(len(B)): step(k, meet(k) or set(), True)
        return at
    F = flow(False); G = flow(True); n = 0
    for i, (r, d) in X.items():
        O = sorted({x[1] - d for x in F.get(i, set()) | G.get(i, set())}); lo = max((x for x in O if x <= 0), default=None); hi = min((x for x in O if x >= 0), default=None)
        near = any(abs(x) <= 32 for x in O) or (lo is not None and hi is not None and hi - lo < 64)
        if near: L[i] = _SI89.sub('\t', L[i], count=1); n += 1
    return n
@idea
def i5489_no_look_where_the_line_is_written(root):
    """A store that is only made when it changes something (tools/silent_stores.py: REX_SILENT_*) keeps its line of memory clean and pays for it with a load of the old value; when the line is not in the cache the core waits for it
    (the console's samples: 114 cycles each, 1.4 % of the main thread's recompiled code), where a store would have gone into the store buffer. Where another store of the same object less than half a line away asks nothing, on
    every way to the place or on every way from it, the line is written in any case: the look, the compare and the branch go and the store is made. Exact: the guest makes it always."""
    each(root, silent_looks, 'i5489_no_look_where_the_line_is_written')
