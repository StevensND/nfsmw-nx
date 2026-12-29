"""tools/codegen_batch9.py: i636, i637b, i570b, i645b, i532b, i638d, i631b, i641, i620c (agent P, 2026-12-27); HOT comes from the runner."""
import collections, glob, os, re, sys
rd = lambda p: open(p, encoding='utf-8', newline='').read()
def wr(p, t): open(p, 'w', encoding='utf-8', newline='').write(t)
_FD = re.compile(r'^(?P<spec>[^\n]*?)static (?:inline )?void f_(?P<name>\w+)\((?P<par>[^\n]*)\) \{[ \t]*(?://[^\n]*)?\r?$', re.M)
_NEXT = re.compile(r'[;(){}\[\]]')
_WS = re.compile(r'(?:\s+|//[^\n]*|/\*.*?\*/)*', re.S)
_ID = re.compile(r'[A-Za-z_]\w*')
_ATTR = re.compile(r'\s*\[\[[^\]]*\]\]')
_SKIP = re.compile(r'if \(s\.(?:Stopped|Open)\(\)\) return;')
class N:
    __slots__ = ('k', 'a', 'b', 't', 'succ', 'pred', 'i', 'hint', 'arm', 'z', 'els', 'cold')
    def __init__(n, k, a, b, t): n.k = k; n.a = a; n.b = b; n.t = t; n.succ = []; n.pred = []; n.hint = 0; n.arm = False; n.z = b; n.els = False; n.cold = 0
class Unsupported(Exception): pass
class Fn:
    """one f_ body: s[a:b] of the file; nodes in text order with successors. kinds: S simple, C condition (succ[0] true, succ[1] false), J goto, R return,
    L label, P preprocessor, W switch, E entry, X exit"""
    def __init__(f, s, m, end):
        f.s = s; f.name = m.group('name'); f.par = m.group('par'); f.spec = m.group('spec'); f.a = m.end(); f.b = end; f.nodes = []; f.lab = {}; f.head = m.start()
        f.fix = []
        e = f.new('E', f.a, f.a, ''); f.X = N('X', f.b, f.b, ''); f.sw = []; f.pp = []
        out = f.seq(f.a, f.b, [(e, 0)])
        f.nodes.append(f.X); f.X.i = len(f.nodes) - 1
        f.link(out, f.X)
        for n, lab in f.fix:
            if lab not in f.lab: raise Unsupported('label ' + lab)
            n.succ.append(f.lab[lab])
        for n in f.nodes:
            for q in n.succ: q.pred.append(n)
    def new(f, k, a, b, t):
        n = N(k, a, b, t); n.i = len(f.nodes); f.nodes.append(n); return n
    def link(f, outs, n):
        for p, _ in outs: p.succ.append(n)
    def match(f, i, o='(', c=')'):
        d = 0; s = f.s
        while True:
            m = _NEXT.search(s, i)
            if not m: raise Unsupported('paren')
            ch = m.group(); i = m.end()
            if ch == o: d += 1
            elif ch == c:
                d -= 1
                if d == 0: return i
    def seq(f, i, end, outs):
        """statements of s[i:end]; outs: the open ends that flow in; returns the open ends"""
        while True:
            i = _WS.match(f.s, i).end()
            if i >= end: return outs
            i, outs = f.stmt(i, end, outs)
    def stmt(f, i, end, outs):
        s = f.s
        i = _WS.match(s, i).end()
        c = s[i]
        if c == '#':
            j = s.find('\n', i); j = end if j < 0 or j > end else j
            t = s[i:j].strip(); n = f.new('P', i, j, t)
            if t.startswith('#if'):
                f.link(outs, n); f.pp.append([n, None]); return j, [(n, 0)]
            if t.startswith(('#else', '#elif')):
                top = f.pp[-1]; f.link(outs, n)  # n ends the first part
                if top[1] is None: top[1] = []
                top[1].append((n, 0)); m2 = f.new('P', j, j, '#alt'); top[0].succ.append(m2); return j, [(m2, 0)]
            if t.startswith('#endif'):
                top = f.pp.pop(); f.link(outs, n)
                if top[1]: f.link(top[1], n)
                else: top[0].succ.append(n)
                return j, [(n, 0)]
            f.link(outs, n); return j, [(n, 0)]
        if c == '{':
            j = f.match(i, '{', '}'); return j, f.seq(i + 1, j - 1, outs)
        if c == ';': return i + 1, outs
        m = _ID.match(s, i)
        w = m.group() if m else ''
        if w == 'if':
            k = _SKIP.match(s, i)
            if k: return k.end(), outs
            j = s.index('(', i); constexpr = 'constexpr' in s[i:j]; e = f.match(j)
            n = f.new('C', i, e, s[j + 1:e - 1]); f.link(outs, n)
            at = _ATTR.match(s, e)
            if at: n.hint = 1 if 'unlikely' not in at.group() else -1; e = at.end()
            # then
            n.succ = []; r, o1 = f.sub(e, end, n)
            q = _WS.match(s, r).end()
            if s.startswith('else', q) and not s[q + 4].isalnum() and s[q + 4] != '_':
                e2 = q + 4; at = _ATTR.match(s, e2)
                if at: e2 = at.end()
                r, o2 = f.sub(e2, end, n); n.z = r; n.els = True
                return r, o1 + o2
            n.z = r
            return r, o1 + [(n, 1)]
        if w == 'switch':
            j = s.index('(', i); e = f.match(j); n = f.new('W', i, e, s[j + 1:e - 1]); f.link(outs, n)
            b = s.index('{', e); z = f.match(b, '{', '}'); f.sw.append((n, []))
            o = f.seq(b + 1, z - 1, []); sw, brk = f.sw.pop()
            if not any(q.t == 'default' for q in n.succ): brk.append((n, 0))
            return z, o + brk
        if w in ('for', 'while', 'do', 'asm', '__asm__') and w not in ('__asm__',): raise Unsupported(w)
        if w == 'goto':
            j = s.index(';', i); n = f.new('J', i, j + 1, s[i + 4:j].strip()); f.link(outs, n); f.fix.append((n, n.t)); return j + 1, []
        if w == 'return' or w == 'REX_MUSTTAIL':
            j = s.index(';', i); n = f.new('R', i, j + 1, s[i:j + 1]); f.link(outs, n); n.succ.append(f.X); return j + 1, []
        if w == 'break':
            j = s.index(';', i); n = f.new('J', i, j + 1, 'break'); f.link(outs, n); f.sw[-1][1].append((n, 0)); return j + 1, []
        if w in ('case', 'default') and f.sw:
            j = s.index(':', i); n = f.new('L', i, j + 1, 'default' if w == 'default' else s[i:j]); f.link(outs, n); f.sw[-1][0].succ.append(n); return j + 1, [(n, 0)]
        if m:
            q = m.end()
            if s[q:q + 1] == ':' and s[q + 1:q + 2] != ':':
                n = f.new('L', i, q + 1, w); f.lab[w] = n; f.link(outs, n); return q + 1, [(n, 0)]
            r = s.find('\n', q)
            if s[q:r if 0 <= r < end else end].split('//')[0].strip() == '':  # a macro alone on its line
                n = f.new('S', i, q, w); f.link(outs, n); return q, [(n, 0)]
        j = i; d = 0
        while True:
            k = _NEXT.search(s, j)
            if not k or k.start() >= end: raise Unsupported('statement ' + s[i:i + 60])
            j = k.end(); ch = k.group()
            if ch in '({[': d += 1
            elif ch in ')}]': d -= 1
            elif d == 0: break
        n = f.new('S', i, j, s[i:j]); f.link(outs, n); return j, [(n, 0)]
    def sub(f, i, end, n):
        """the statement of one arm of condition n: its entry is a successor of n"""
        k = len(n.succ); i = _WS.match(f.s, i).end(); w = len(f.nodes); r, o = f.stmt(i, end, [(n, 0)])
        if f.s[i] != '{' and len(f.nodes) > w: f.nodes[w].arm = True
        if len(n.succ) == k:  # an empty arm
            q = f.new('S', i, i, ''); n.succ.append(q); o = [(q, 0)]
        return r, o
def functions(s, strict=False):
    out = []
    for m in _FD.finditer(s):
        e = s.index('\n}', m.end() - 1) + 1
        try: out.append(Fn(s, m, e))
        except (Unsupported, ValueError) as x:
            if strict: print('unsupported', m.group('name'), type(x).__name__, x)
    return out
def edit(s, eds):
    """eds: (a, b, text) replacements that do not overlap"""
    eds = sorted(eds, key=lambda e: (e[0], e[1])); out = []; p = 0
    for a, b, t in eds:
        if a < p: raise ValueError('overlap at %d: %r' % (a, s[a:a + 60]))
        out.append(s[p:a]); out.append(t); p = b
    out.append(s[p:]); return ''.join(out)
if (TOOLS_ := os.path.dirname(os.path.dirname(os.path.abspath(__file__)))) not in sys.path: sys.path.append(TOOLS_)
from line_reader import _MEN, _XFER, _LHS, _VST, _CMP, _CALL, _ANYCTX, _RO, _OUT, FULL, Eff, effect   # what a statement reads and writes (one reader for all rules)
_NAT = {}
_MACRO = {}
_MSAFE = re.compile(r'(?:REX_(?:LOAD|STORE|RAW|CARD|PF|R1|STACK|LIKELY|UNLIKELY|MEMO)|BANJO_HOT_(?:LOAD|STORE|CARD|LOG)|U?INT(?:8|16|32|64)_(?:C|MAX|MIN)|(?:FLT|DBL)_|NDEBUG|assert|offsetof|sizeof)\w*$')
def macro_table(root):
    """{macro: [its texts]} of the game's own headers and the generated pch"""
    if root in _MACRO: return _MACRO[root]
    T = {}
    for p in sorted(glob.glob(root + '/app/src/cpu/**/*.h', recursive=True)) + [root + '/app/generated/renut_pch.h']:
        if not os.path.isfile(p): continue
        t = re.sub(r'//[^\n]*|/\*.*?\*/', ' ', open(p, encoding='utf-8', errors='replace').read().replace('\r', ''), flags=re.S)
        for m in re.finditer(r'(?m)^[ \t]*#[ \t]*define[ \t]+(\w+)((?:[^\n\\]|\\\n|\\.)*)', t): T.setdefault(m.group(1), []).append(m.group(2))
    _MACRO[root] = T; return T
def hides_context(text, T, seen=None, own=''):
    """True where a macro in this text may use the context without the text saying so: it (or a macro in it) names ctx or calls guest code, or nobody knows its text. 27 December: one native's
    native deletes an object through G1_VCALL(fn), which runs any guest function; it counted as `touches r3 and r4`, and i500d left out stores that destructor had made necessary."""
    seen = seen if seen is not None else set()
    for w in set(re.findall(r'\b([A-Z][A-Z0-9_]{2,})\b', text)):
        if w in seen or _MSAFE.match(w): continue
        seen.add(w)
        if w not in T:
            if 'CALL' in w or re.search(r'\b%s\s*\(' % w, text) and not (own and re.search(r'(?:\binline\b|\bauto\b|_t\b|\bvoid\b|\bbool\b)[^;{}()\n]*\b%s\s*(?:\(|= \[)' % w, own)): return True  # (a function sees no context that is not handed to it)
            continue
        for b in T[w]:
            if re.search(r'\bctx\b|REX_CTX_NAME|\bC::|\b(?:__imp__)?sub_[0-9A-F]{8}\b|CALL', b) or hides_context(b, T, seen, own): return True
    return False
def native_touch(root):
    """{address: set of context fields the hand native of it (and the helpers it hands the context to) names, or None: unknown}"""
    if root in _NAT: return _NAT[root]
    txt = ''
    for p in sorted(glob.glob(root + '/app/src/cpu/hot/**/*.h', recursive=True)):
        txt += re.sub(r'//[^\n]*|/\*.*?\*/', ' ', open(p, encoding='utf-8', errors='replace').read(), flags=re.S) + '\n'
    def body(at):
        i = txt.index('{', at); d = 0; j = i
        for m in re.compile(r'[{}]').finditer(txt, i):
            d += 1 if m.group() == '{' else -1
            if d == 0: return txt[i:m.end()]
        return txt[i:]
    defs = collections.defaultdict(list)  # name -> [(namespace, body)]
    ns = [(m.start(), m.start() + 0, m.group(1)) for m in re.finditer(r'\bnamespace (\w+) \{', txt)]
    spans = [(a, a + len(body(a)) + txt[a:].index('{'), n) for a, _, n in ns]
    def space(at):
        best = None
        for a, b, n in spans:
            if a <= at < b and (best is None or a > best[0]): best = (a, n)
        return best[1] if best else ''
    for m in re.finditer(r'\b(\w+)\s*\(\s*(?:\w+::)*PPCContext\s*&\s*(?:__restrict\s+)?(\w+)', txt):
        e = txt.find('{', m.end()); sc = txt.find(';', m.end())
        if e < 0 or (0 <= sc < e): continue
        defs[m.group(1)].append((space(m.start()), body(m.end()), m.group(2)))
    def eff(sp, name, seen):
        key = (sp, name)
        if key in seen: return set()
        seen.add(key)
        l = [d for d in defs.get(name, []) if d[0] == sp] or [d for d in defs.get(name, []) if name != 'Native']
        if not l: return None
        out = set()
        for s2, b, pn in l:
            c = pn if pn not in ('REX_CTX_NAME',) else 'ctx'
            if hides_context(b, macro_table(root), None, txt): return None
            for m in re.finditer(r'\b%s\b(\s*\.\s*(\w+))?' % re.escape(c), b):
                if m.group(2):
                    if m.group(2) not in ('fpscr', 'trail'): out.add(m.group(2))
                    continue
                k = re.search(r'(?:\b(\w+)\s*::\s*)?\b(\w+)\s*(?:<[^<>;()]*>)?\s*\(\s*$', b[:m.start()])
                if not k: return None
                r = eff(k.group(1) or s2, k.group(2), seen)
                if r is None: return None
                out |= r
        return out
    R = {}
    for a, b, n in spans:
        if re.fullmatch(r'n_[0-9A-F]{8}', n): R[n[2:]] = eff(n, 'Native', set())
    _NAT[root] = R
    return R
SUM = {}
_TINY_SEEN = frozenset(('REX_FUNC_PROLOGUE',))
def summaries(root):
    """SUM[kind, name] = context fields that call may read or write; missing: everything"""
    SUM.clear()
    for a, v in native_touch(root).items():
        if v is not None: SUM['n', a] = frozenset(v)
    p = root + '/app/generated/hot/rex_tiny.h'
    if os.path.isfile(p):
        t = rd(p)
        for m in re.finditer(r'void tiny_(sub_[0-9A-F]{8})\([^;{]*\) \{(.*?)\n\}', t, re.S):
            b = m.group(2); r = set(re.findall(r'\bctx\.(\w+)', b)) - {'fpscr', 'trail'}
            if re.search(r'\bctx\b(?!\.)', b) or 'REX_CALL' in b or 'REX_LR' in b: continue
            if hides_context(b, macro_table(root), set(_TINY_SEEN)): continue
            SUM['t', m.group(1)] = SUM['t', '__imp__' + m.group(1)] = frozenset(r)
class Hdr:
    """one header: its f_ functions, the formal references of each, guest registers as bits"""
    def __init__(h, s):
        h.s = s; h.F = functions(s); h.by = {f.name: f for f in h.F}; h.bit = {}; h.names = []
        for f in h.F:
            f.refs = [m[2:] for m in re.findall(r'PPC\w+& (l_\w+)', f.par)]
            f.eff = [effect(n.t) if n.k in 'SCWR' and n.t else None for n in f.nodes]
        h.order = h.topo()
    def b(h, x):
        k = h.bit.get(x)
        if k is None: k = h.bit[x] = len(h.names); h.names.append(x)
        return 1 << k
    def bs(h, xs):
        r = 0
        for x in xs: r |= h.b(x)
        return r
    def ns(h, v): return [h.names[i] for i in range(len(h.names)) if v >> i & 1]
    def topo(h):
        """callees first"""
        seen = {}; out = []
        def go(f):
            if f.name in seen: return
            seen[f.name] = 1
            for e in f.eff:
                if e and e.call and e.call[0] == 'm' and e.call[1] in h.by: go(h.by[e.call[1]])
            out.append(f)
        import sys; sys.setrecursionlimit(10000)
        for f in h.F: go(f)
        return out
def solve_fwd(f, tr, init, top, meet_and=True):
    """forward: IN of every node; tr(i, x) -> out"""
    n = len(f.nodes); IN = [top if meet_and else 0] * n; OUT = [None] * n; IN[0] = init
    work = collections.deque(range(n)); inq = [True] * n
    while work:
        i = work.popleft(); inq[i] = False; nd = f.nodes[i]
        if i:
            x = None
            for p in nd.pred:
                o = OUT[p.i]
                if o is None: continue
                x = o if x is None else (x & o if meet_and else x | o)
            if x is None: continue
            IN[i] = x
        o = tr(i, IN[i])
        if o != OUT[i]:
            OUT[i] = o
            for q in nd.succ:
                if not inq[q.i]: inq[q.i] = True; work.append(q.i)
    return IN, OUT
def solve_bwd(f, tr, exit_, meet_or=True, top=0):
    n = len(f.nodes); OUT = [0] * n; IN = [None] * n
    work = collections.deque(range(n - 1, -1, -1)); inq = [True] * n
    while work:
        i = work.popleft(); inq[i] = False; nd = f.nodes[i]
        if nd.k == 'X': x = exit_
        else:
            x = 0
            for q in nd.succ:
                if IN[q.i] is not None: x |= IN[q.i]
        OUT[i] = x; o = tr(i, x)
        if o != IN[i]:
            IN[i] = o
            for p in nd.pred:
                if not inq[p.i]: inq[p.i] = True; work.append(p.i)
    return IN, OUT
def refs_of(h, e, f):
    """formal names of a member call's references that are the caller's own locals (l_X); t_X temporaries are left out"""
    g = h.by.get(e.call[1])
    act = [x for x in e.call[2] if x != 'rex_card_run' and x != 's']
    if g is None or len(act) != len(g.refs): return g, None
    return g, list(zip(act, g.refs))
ALL = (1 << 260) - 1
def touch(h):
    """per function (callees first): f.tc = guest registers whose context field its tree may read or write (ALL: an outside call), f.kc = may write, f.wl = formals it may write"""
    for f in h.F: f.tc = f.kc = f.wl = ALL
    for f in h.order:
        tc = kc = wl = 0
        for e in f.eff:
            if not e: continue
            if e.st: tc |= h.b(e.st); kc |= h.b(e.st)
            elif e.ld: tc |= h.b(e.ld); wl |= h.b(e.ld)
            else:
                tc |= h.bs(e.cw) | h.bs(e.cr); kc |= h.bs(e.cw); wl |= h.bs(e.wr) | h.bs(e.wp)
                if e.call:
                    if e.call[0] == 'm' and e.call[1] in h.by:
                        g, z = refs_of(h, e, f); tc |= g.tc; kc |= g.kc
                        if z is None: wl = tc = kc = ALL
                        else:
                            for a, x in z:
                                if a.startswith('l_') and g.wl & h.b(x): wl |= h.b(a[2:])
                    elif e.call[:2] in SUM: tc |= h.bs(SUM[e.call[:2]]); kc |= h.bs(SUM[e.call[:2]])
                    else: tc = kc = ALL
        f.tc = tc; f.kc = kc; f.wl = wl
def sync_tr(h, f):
    """per node (gen, kill) for: l_X holds what ctx.X holds"""
    T = []
    for n, e in zip(f.nodes, f.eff):
        g = k = 0
        if e:
            if e.st: g = h.b(e.st)
            elif e.ld: g = h.b(e.ld)
            else:
                k = h.bs(e.wr) | h.bs(e.wp) | h.bs(e.cw)
                if e.call:
                    if e.call[0] == 'm' and e.call[1] in h.by:
                        c, z = refs_of(h, e, f)
                        if z is None or not hasattr(c, 'sync'): k = ALL
                        else:
                            k |= c.kc
                            for a, x in z:
                                b = h.b(x); s0, s1 = c.sync
                                if a == 'l_' + x:
                                    if s0 & b: g |= b
                                    elif s1 & b: k &= ~b
                                    else: k |= b
                                elif a.startswith('l_'): k |= b | h.b(a[2:])
                    elif e.call[:2] in SUM: k |= h.bs(SUM[e.call[:2]])
                    else: k = ALL & ~getattr(f, 'keep', {}).get(len(T), 0)
        T.append((g, k))
    return T
def sync(h):
    touch(h)
    for f in h.order:
        T = f.T = sync_tr(h, f)
        tr = lambda i, x: (x & ~T[i][1]) | T[i][0]
        full = (1 << 260) - 1
        I0, O0 = solve_fwd(f, tr, 0, full); I1, O1 = solve_fwd(f, tr, full, full)
        x = f.X.i
        s0 = I0[x] if f.X.pred else full; s1 = I1[x] if f.X.pred else full
        f.sync = (s0, s1)
    # callers first: the state at entry = what every call site has
    full = (1 << 260) - 1
    ent = {f.name: None for f in h.F}
    for f in reversed(h.order):
        i0 = ent[f.name] if f.refs and ent[f.name] is not None else 0
        T = f.T; tr = lambda i, x: (x & ~T[i][1]) | T[i][0]
        f.sIN, f.sOUT = solve_fwd(f, tr, i0, full); f.ent = i0
        f.mIN, f.mOUT = solve_fwd(f, tr, full if f.refs else 0, 0, False)
        for i, e in enumerate(f.eff):
            if e and e.call and e.call[0] == 'm' and e.call[1] in h.by:
                g, z = refs_of(h, e, f); st = f.sIN[i]; v = 0
                if z: 
                    for a, x in z:
                        if a == 'l_' + x and st & h.b(x): v |= h.b(x)
                        if a.startswith('t_'): v |= h.b(x)  # a temporary just loaded from the context
                ent[g.name] = v if ent[g.name] is None else ent[g.name] & v
class Ed:
    """edits of one header: insertions on edges, removals of statements"""
    def __init__(h, s): h.s = s; h.ins = collections.defaultdict(list); h.rep = {}; h.wrapa = collections.defaultdict(list); h.wrapb = collections.defaultdict(list); h.n = 0
    def kill(h, n):
        b = n.b
        while h.s[b:b + 1] == ' ': b += 1
        h.rep[n.i, n.a] = (n.a, b, ''); h.n += 1
        if n.arm: h.rep[n.i, n.a] = (n.a, n.b, ';')
    def before(h, q, t):
        """t runs before node q, whichever way it is entered (labels: after the label)"""
        if q.k == 'L': h.ins[q.b].append(' ' + t); return
        if q.arm: h.wrapa[q.a].append('{ ' + t + ' '); h.wrapb[q.z].append((q.a, ' }')); return
        h.ins[q.a].append(t + ' ')
    def room(h, p, q):
        """can text stand on the way p -> q alone? (a switch: only behind the label of a case that is entered no other way)"""
        if p.k == 'W': return not p.arm and len({x.i for x in q.pred}) == 1
        return p.k != 'C' or not p.els or len(q.pred) == 1
    def edge(h, p, q, t):
        if p.k == 'W': assert h.room(p, q); h.before(q, t); return
        if p.k in 'JR':
            h.wrapa[p.a].append('{ ' + t + ' '); h.wrapb[p.b].append((p.a, ' }')); return
        if p.k == 'C':
            if q is p.succ[0] and (len(p.succ) < 2 or q is not p.succ[1]) and len(q.pred) == 1: h.before(q, t); return
            if p.els: h.before(q, t); assert len(q.pred) == 1; return
            h.wrapb[p.z].append((p.a, ' else { ' + t + ' }')); return
        if p.k == 'P': h.ins[p.b].append('\n\t' + t); return
        if p.arm: h.wrapa[p.a].append('{ '); h.wrapb[p.b].append((p.a, ' ' + t + ' }')); return
        h.ins[p.b].append(' ' + t)
    def text(h):
        ev = []
        for a, b, t in h.rep.values(): ev.append((a, 2, b, t))
        for p, l in h.ins.items(): ev.append((p, 1, p, ''.join(l)))
        for p, l in h.wrapa.items(): ev.append((p, 1.5, p, ''.join(l)))
        for p, l in h.wrapb.items(): ev.append((p, 0, p, ''.join(t for _, t in sorted(l, key=lambda e: -e[0]))))
        ev.sort(key=lambda e: (e[0], e[1])); out = []; at = 0
        for a, _, b, t in ev:
            if a < at:
                if a == b: a = b = at  # an insertion inside the blanks a removal took
                else: raise ValueError('overlap: ' + h.s[a - 40:a + 60])
            if t and h.s[b:b + 1] == '#': t = t.rstrip(' ') + '\n'  # a preprocessor line begins its own line
            out.append(h.s[at:a]); out.append(t); at = b
        out.append(h.s[at:]); return ''.join(out)
DECL = re.compile(r'^(PPC\w+) l_(\w+) = ctx\.\2;$')
def live(h):
    """whole header: f.LI / f.LO = live registers (l_X) at every statement, across member calls: a reference is live at a member's
    return where one of its call sites reads it on, and needed at a call where the member's entry needs it"""
    for f in h.F:
        f.ex = 0; f.li = 0; U = f.U = []; D = f.D = []; C = f.C = []; f.sites = []; f.tch = []
        for i, e in enumerate(f.eff):
            u = d = c = 0
            if e:
                if e.st: u = h.b(e.st); c = u
                elif e.ld: d = h.b(e.ld)
                else:
                    u = h.bs(e.rd) | h.bs(e.wp); d = h.bs(e.wr) & ~u; c = h.bs(e.cw)
                    if e.call:
                        if e.call[0] == 'm' and e.call[1] in h.by:
                            g, z = refs_of(h, e, f); c |= g.kc
                            if z is None: u = ALL; g.ex = ALL
                            else: f.sites.append((i, g, [(h.b(a[2:]) if a.startswith('l_') else 0, h.b(x)) for a, x in z]))
                        elif e.call[:2] in SUM: c |= h.bs(SUM[e.call[:2]])
                        else: c = ALL
            U.append(u); D.append(d); C.append(c)
    ch = True
    while ch:
        ch = False
        for f in h.order:
            u = list(f.U); d = list(f.D)
            for i, g, z in f.sites:
                for a, x in z:
                    if g.li & x or not a: u[i] |= a
                    else: d[i] |= a & g.wl
            f.u = u; f.d = d
            f.LI, f.LO = solve_bwd(f, lambda i, x: (x & ~d[i]) | u[i], f.ex)
            li = f.LI[0] or 0
            if li & ~f.li: f.li |= li; ch = True
            for i, g, z in f.sites:
                o = f.LO[i] | (0 if g.X.pred else 0)
                for a, x in z:
                    if (o & a or not a) and not g.ex & x: g.ex |= x; ch = True
    # what a member's tree touches of its references
    for f in h.F: f.ul = ALL
    for f in h.order:
        r = 0
        for x in f.U: r |= x
        for i, g, z in f.sites:
            for a, x in z:
                if (g.ul | g.wl) & x: r |= a
        f.ul = r
_PROB = re.compile(r'__builtin_expect_with_probability\((.*), 1, ([\d.]+)\)$')
def prob(f, n, dfs):
    """probability of the condition being true: the tree's own hints, else 88 % for the way back into a loop, else half"""
    a, b = n.succ[0], n.succ[1]
    m = _PROB.search(n.t)
    if n.hint: return 0.95 if n.hint > 0 else 0.05
    if m and m.group(2) not in ('0.500', '0.5'): return float(m.group(2))
    ba, bb = back(a, n), back(b, n)
    if ba != bb: return 0.88 if ba else 0.12
    return 0.5
def back(q, n):
    """the way over q goes back in the text (through a goto)"""
    while q.k == 'J' and q.succ: 
        if q.succ[0].i <= n.i: return True
        q = q.succ[0]
        if q.k != 'J': break
    return q.i <= n.i
def freq(f):
    n = len(f.nodes); fr = [0.0] * n; P = []
    for nd in f.nodes:
        if nd.k == 'C' and len(nd.succ) == 2 and nd.succ[0] is not nd.succ[1]:
            p = prob(f, nd, None); P.append([(nd.succ[0].i, p), (nd.succ[1].i, 1 - p)])
        elif nd.succ: P.append([(q.i, 1.0 / len(nd.succ)) for q in nd.succ])
        else: P.append([])
    inn = [[] for _ in range(n)]
    for i, l in enumerate(P):
        for q, p in l: inn[q].append((i, p))
    fr[0] = 1.0
    for _ in range(60):
        ch = 0.0
        for i in range(1, n):
            x = 0.0
            for q, p in inn[i]: x += fr[q] * p
            if x > 1e6: x = 1e6
            ch = max(ch, abs(x - fr[i]) / (x + 1e-9)); fr[i] = x
        if ch < 0.01: break
    return fr
def freqs(h):
    """f.fr = estimated runs of every statement, f.en = of the function, over the header (root = 1, a context-form member as often as its sites)"""
    for f in h.F: f.fr = freq(f); f.en = 0.0
    called = set()
    for f in h.F:
        for e in f.eff:
            if e and e.call and e.call[0] == 'm': called.add(e.call[1])
    for f in reversed(h.order):
        if f.name not in called: f.en = 1.0
        for i, e in enumerate(f.eff):
            if e and e.call and e.call[0] == 'm' and e.call[1] in h.by and h.by[e.call[1]] is not f: h.by[e.call[1]].en += f.en * f.fr[i]
def in_loops(h):
    """function name -> set of its nodes that run inside a loop of the copy (its own, or one round a member's site)"""
    L = {}
    for g in h.F:
        N_ = g.nodes; low = {}; num = {}; st = []; on = set(); out = set(); c = 0
        for r0 in range(len(N_)):
            if r0 in num: continue
            num[r0] = low[r0] = c; c += 1; st.append(r0); on.add(r0); w = [(r0, iter([q.i for q in N_[r0].succ]))]
            while w:
                v, it = w[-1]; nx = next(it, None)
                if nx is None:
                    w.pop()
                    if w: low[w[-1][0]] = min(low[w[-1][0]], low[v])
                    if low[v] == num[v]:
                        comp = []
                        while True:
                            x = st.pop(); on.discard(x); comp.append(x)
                            if x == v: break
                        if len(comp) > 1 or v in [q.i for q in N_[v].succ]: out.update(comp)
                elif nx not in num:
                    num[nx] = low[nx] = c; c += 1; st.append(nx); on.add(nx); w.append((nx, iter([q.i for q in N_[nx].succ])))
                elif nx in on: low[v] = min(low[v], num[nx])
        L[g.name] = out
    ch = True
    while ch:
        ch = False
        for g in h.F:
            for i, e in enumerate(g.eff):
                if e and e.call and e.call[0] == 'm' and e.call[1] in L and i in L[g.name]:
                    t = h.by[e.call[1]]
                    if len(L[t.name]) < len(t.nodes): L[t.name] = set(range(len(t.nodes))); ch = True
    return L
def edge_p(f, p, q):
    if p.k == 'C' and len(p.succ) == 2:
        x = prob(f, p, None); return x if q is p.succ[0] else 1 - x
    return 1.0 / max(1, len(p.succ))
TSITE = re.compile(r'\{ (?P<d>(?:PPC\w+ t_\w+(?: = ctx\.\w+)?; )+)(?P<c>(?:if \(s\.Open\(\)\) return; )?(?:ctx\.\w+ = l_\w+; )*(?:REX_CARD_FLUSH\(\); )?)f_(?P<g>sub_[0-9A-F]{8})\(ctx, base, s(?P<a>(?:, \w+)*)\);(?P<r>[^{}]*)\}')
def use_cost(h):
    """f.uc[X]: how often a run of f is expected to touch the register it has as reference X (its own statements and its members')"""
    for f in h.order:
        uc = collections.Counter()
        for i, e in enumerate(f.eff):
            if not e: continue
            w = f.fr[i]
            for x in e.rd: uc[x] += w
            for x in list(e.wr) + list(e.wp): uc[x] += w
            if e.call and e.call[0] == 'm':
                g, z = refs_of(h, e, f)
                for a, x in z or ():
                    if a.startswith('l_'): uc[a[2:]] += w * (g.uc[x] if hasattr(g, 'uc') else 9)
                if z is None:
                    for a in e.call[2]:
                        if a.startswith('l_'): uc[a[2:]] += 9 * w
        f.uc = uc
def i570b_temporary_is_the_context(root):
    """a register the caller has no local for goes to a member as `t_X = ctx.X; f(.., t_X, ..); ctx.X = t_X;`. Where a run of the member is expected to
    touch it less often than those two (most ways through it do not), the member gets the context's field itself: `f(.., ctx.X, ..)`.
    Exact: one place for the register is the guest's own form (the o_ text); the member's stores and loads of ctx.X fall on that same place."""
    n = 0
    for p in HOT(root):
        s = rd(p)
        if ' t_' not in s: continue
        h = Hdr(s); touch(h); freqs(h); use_cost(h); ed = []
        for f in h.F:
            for m in TSITE.finditer(s, f.a, f.b):
                g = h.by.get(m.group('g')); act = [x for x in m.group('a').split(', ')[1:] if x != 'rex_card_run']
                if g is None or len(act) != len(g.refs): continue
                form = dict(zip(act, g.refs)); d, a, r = m.group('d'), m.group('a'), m.group('r'); k = 0
                for ty, x in re.findall(r'(PPC\w+) t_(\w+) = ctx\.\2;', d):
                    t = 't_' + x
                    if act.count(t) != 1: continue
                    back = ' ctx.%s = %s;' % (x, t); now = 1 + (back in r)
                    if g.uc[form[t]] >= now * 0.9 or re.search(r'\b%s\b' % t, r.replace(back, '')) or re.search(r'\bctx\.%s\b' % x, r.replace(back, '') + m.group('c')): continue
                    d = d.replace('%s %s = ctx.%s; ' % (ty, t, x), ''); a = re.sub(r', %s\b' % t, ', ctx.' + x, a); r = r.replace(back, ''); k += 1
                if k:
                    ed.append((m.start(), m.end(), '{ %s%sf_%s(ctx, base, s%s);%s}' % (d, m.group('c'), m.group('g'), a, r))); n += k
        if ed: wr(p, edit(s, ed))
    print('i570b_temporary_is_the_context: %d places' % n)
def nv_keep(h):
    NV = h.bs(['r%d' % i for i in range(13, 32)] + ['f%d' % i for i in range(14, 32)] + ['v%d' % i for i in range(64, 128)] + ['cr2', 'cr3', 'cr4', 'lr'])
    for f in h.F:
        f.keep = {}; own = h.bs(f.refs)
        for e in f.eff:
            if e and e.ld: own |= h.b(e.ld)
        for i, e in enumerate(f.eff):
            if e and e.call and e.call[0] in 'rt' and re.match(r'(?:__imp__)?sub_[0-9A-F]{8}$', e.call[1]): f.keep[i] = f.LO[i] & own & ~NV
_ST = re.compile(r'\s*ctx\.(\w+) = l_\1;'); _LD = re.compile(r'\s*l_(\w+) = ctx\.\1;')
def match_brace(t, i):
    """t[i] is '{': the index behind its '}'"""
    d = 0
    for m in re.compile(r'[{}]').finditer(t, i):
        d += 1 if m.group() == '{' else -1
        if d == 0: return m.end()
    return -1
def arms_of(l):
    """the arms of a promoted chain on one line: [(start, end)] of the bodies (behind '{', before '}'), its start and its end; None: not of the common form"""
    m = re.match(r'\s*(?=if \(REX_PROMOTED_IS\()', l)
    if not m: return None
    i = a0 = m.end(); out = []; last = False
    while True:
        j = l.find('{', i)
        if j < 0: return None
        e = match_brace(l, j)
        if e < 0: return None
        out.append((j + 1, e - 1)); k = re.match(r'\s*else ', l[e:])
        if not k: return (out, a0, e) if last else None
        if last: return None
        i = e + k.end(); g = l[i:l.find('{', i)]
        if 'REX_PROMOTED_IS(' not in g: last = True
def i532b_hand_over_once_for_all_arms(root):
    """a promoted chain whose arms are all real calls: the hand-over stores every arm makes stand once in front of the first guard, the reloads every arm makes once
    behind the chain. Exact: exactly one arm runs, the guards read a local, and no arm changes a register before it stores it; the same loads and stores run in every case.
    Gain: code size only (the cold arms were counted by the predictor as if they ran), plus one copy of the hand-over for the register allocator."""
    n = c = 0
    for p in HOT(root):
        s = rd(p); ed = []
        if 'REX_PROMOTED_IS(' not in s: continue
        spans = [(f.a, f.b) for f in functions(s)]
        for fa, fb in spans:
            for m in re.finditer(r'(?m)^[^\n]*\bif \(REX_PROMOTED_IS\([^\n]*$', s[fa:fb]):
                l = m.group(); r = arms_of(l)
                if not r: continue
                A, a0, z = r; H = []
                for a, b in A:
                    b0 = l[a:b]; k = re.match(r'\s*(?:REX_PROMOTED_CALL\([^()]*\);)?\s*(?:\{\s*)?', b0); i = k.end(); o = re.match(r'if \(s\.Open\(\)\) return;', b0[i:])
                    if not o: H = None; break
                    i += o.end(); st = {}; oa = a + i - o.end()
                    while True:
                        q = _ST.match(b0, i)
                        if not q: break
                        st[q.group(1)] = (a + q.start(), a + q.end()); i = q.end()
                    j = len(b0.rstrip()); 
                    while j and b0[j - 1] in '} ': j -= 1
                    ld = {}; t = b0[:j]
                    while True:
                        q = re.search(r'\s*(?:l_(\w+) = ctx\.\1|REX_STACK_RANGE\(l_r1\));$', t)
                        if not q: break
                        if q.group(1): ld[q.group(1)] = (a + q.start(), a + q.end())
                        else: ld['#'] = (a + q.start(), a + q.end())
                        t = t[:q.start()]
                    if not re.search(r'\(ctx, base(?:, [^()]*)?\);$|, \w+(?:\.\w+)?\);$', t.rstrip()) and 'Stopped' not in t[-40:]: H = None; break
                    H.append((st, ld, oa, oa + o.end()))
                if not H or len(H) < 2: continue
                S = [x for x in H[0][0] if all(x in h[0] for h in H)]
                L = [x for x in H[0][1] if all(x in h[1] for h in H)]
                if '#' in L and 'r1' not in L: L.remove('#')
                if '#' not in L and any('#' in h[1] for h in H) and 'r1' in L: L.remove('r1')
                if len(S) + len(L) < 2: continue
                b = fa + m.start()
                for st, ld, oa, oe in H:
                    ed.append((b + oa, b + oe, ''))
                    ed += [(b + st[x][0], b + st[x][1], '') for x in S] + [(b + ld[x][0], b + ld[x][1], '') for x in L]
                L = [x for x in L if x != '#'][::-1]
                ed.append((b + a0, b + a0, '{ if (s.Open()) return; ' + ''.join('ctx.%s = l_%s; ' % (x, x) for x in S)))
                ed.append((b + z, b + z, ''.join(' l_%s = ctx.%s;' % (x, x) + (' REX_STACK_RANGE(l_r1);' if x == 'r1' and '#' in H[0][1] else '') for x in L) + ' }'))
                n += 1; c += (len(S) + len(L)) * (len(H) - 1)
        if ed: wr(p, edit(s, sorted(ed)))
    print('i532b_hand_over_once_for_all_arms: %d chains, %d statements fewer' % (n, c))
# one machine form of a guest register over calls
OF_DEF = re.compile(r'^((?:l_)?r\d+)\.u64 = (REX_LOAD_(?:D_)?U(?:32|16)(?:_\w+)?\([^;]*\));$')
OF_CALL = re.compile(r'\b(?:__imp__)?sub_[0-9A-F]{8}\(ctx, base\)|REX_CALL_INDIRECT|REX_TINY')
def name_uses(f, X):
    """nodes that read X, and nodes that give it a new value whole"""
    w = re.compile(r'(?<![\w.])%s\b' % X); d = re.compile(r'^%s(?:\.[us]64)? = ([^;]*);$' % X); rd = set(); df = set()
    for i, q in enumerate(f.nodes):
        t = q.t
        if X not in t: continue
        m = d.match(t)
        if m:
            df.add(i)
            if w.search(m.group(1)): rd.add(i)
        elif w.search(t): rd.add(i)
    return rd, df
def real_calls(h):
    R = {}
    def r(g, st=()):
        if g.name in R: return R[g.name]
        if g.name in st: return True
        v = False
        for q, e in zip(g.nodes, g.eff):
            if OF_CALL.search(q.t): v = True
            elif e and e.call and e.call[0] == 'm' and e.call[1] in h.by: v = v or r(h.by[e.call[1]], st + (g.name,))
        R[g.name] = v; return v
    for g in h.F: r(g)
    return R
PCH_FORM = '''
#if defined(__GNUC__) && defined(__aarch64__)  // (batch 9, idea 620) the register as it is from here on: one value for the compiler, not its byte-swapped, 32-bit and 64-bit forms side by side
#define REX_ONE_FORM(r) __asm__("" : "+r"((r).u64))
#else
#define REX_ONE_FORM(r) ((void)0)
#endif
'''
rd_ = rd
def before_call(root, name, defs=OF_DEF, both=False, plain=False):
    n = 0
    for p in HOT(root):
        s = rd_(p); h = Hdr(s); touch(h); live(h); RC = real_calls(h); ed = {}
        for f in h.F:
            if not RC[f.name]: continue
            N_ = f.nodes; k = len(N_)
            isc = {i for i, (q, e) in enumerate(zip(N_, f.eff)) if OF_CALL.search(q.t) or e and e.call and e.call[0] == 'm' and RC.get(e.call[1])}
            if not isc: continue
            G = {}; names = set()
            for i, q in enumerate(N_):
                m = defs.match(q.t) if q.k == 'S' and not q.arm else None
                if m: G[i] = m.group(1); names.add(m.group(1))
            if not names: continue
            U = {X: name_uses(f, X) for X in names}; D = collections.defaultdict(set)
            for X in names:
                for i in U[X][1]: D[i].add(X)
            # registers loaded since the last call, on every way
            full = frozenset(names); IN = [None] * k; IN[0] = frozenset(); work = collections.deque([0])
            while work:
                i = work.popleft(); o = IN[i]
                if i in isc: o = frozenset()
                if i in D: o = o - D[i]
                if i in G: o = o | {G[i]}
                for q in N_[i].succ:
                    v = o if IN[q.i] is None else IN[q.i] & o
                    if v != IN[q.i]: IN[q.i] = v; work.append(q.i)
            for i in sorted(isc):
                if not IN[i]: continue
                e = f.eff[i]
                for X in sorted(IN[i]):
                    rdx, dfx = U[X]
                    # read behind this call, with no new value on the way
                    seen = set(); st = [q.i for q in N_[i].succ]; hit = False
                    while st and not hit:
                        j = st.pop()
                        if j in seen: continue
                        seen.add(j)
                        if j in rdx: hit = True
                        elif j not in dfx: st += [q.i for q in N_[j].succ]
                    if not hit: continue
                    if plain:
                        seen = set(); st = [q.i for q in N_[i].succ]; ok = re.compile(r'^(?:PPC\w+ )?(?:l_)?r\d+\.\w+ = %s\.\w+(?: [-+] -?\w+)?;$|^cr\d\.compare<\w+>\(%s\.\w+, -?\w+, \w+\);$|^ctx\.r\d+ = %s;$' % (X, X, X)); bad = False
                        while st and not bad:
                            j = st.pop()
                            if j in seen: continue
                            seen.add(j)
                            if j in rdx and not ok.match(N_[j].t): bad = True
                            elif j not in dfx: st += [q.i for q in N_[j].succ]
                        if bad: continue
                    a = s.rfind('\n', 0, N_[i].a) + 1
                    if s[a:a + 1] != '\t': continue
                    ed.setdefault(a, set()).add(X)
        if ed:
            E_ = [(a, a, '\t' + ' '.join('REX_ONE_FORM(%s);' % X for X in sorted(v)) + ' ' + s[a:a + 0]) for a, v in ed.items()]
            wr(p, edit(s, E_)); n += sum(len(v) for v in ed.values())
    p = root + '/app/generated/renut_pch.h'; t = rd_(p)
    if 'REX_ONE_FORM' not in t: wr(p, t.rstrip('\n') + '\n' + PCH_FORM)
    print('%s: %d places' % (name, n))
def i620c_one_form_over_a_call(root):
    """In front of a call, a guest register that was loaded with a byte swap since the call before, and is only copied, stored or tested behind this one (no address any more), becomes one
    opaque value. GCC else keeps up to three machine copies of it over the call (the word as loaded, for a compare with a constant; the swapped 32-bit word; the swapped 64-bit one), each in a
    saved register or a stack slot of its own (one loop: r30 three times). Exact: the asm holds no instruction and changes no value."""
    before_call(root, 'i620c_one_form_over_a_call', plain=True)
FP_BODY = re.compile(r'(?ms)^[^\n]*\bf_sub_[0-9A-F]{8}\([^;\n]*\{\n.*?^\}\n')
FP_CALL = re.compile(r'\b(?:__imp__)?sub_[0-9A-F]{8}\(ctx, base\)|REX_CALL_INDIRECT|Native\(ctx|\bnative_off_|__imp__\w+\(ctx')
FP_ANY = re.compile(r'(\b(?:REX_LOAD_D_\w+|REX_STORE_D_\w+|BANJO_HOT_STORE_D_\w+|REX_RO_D_\w+)\()(?:REX_R1\()?((?:l_|ctx\.)r1\.u32)\)?(, -?\d+)')
def i631b_frame_by_plain_arithmetic_without_calls(root):
    """i631 only in the copies that call nothing (no guest function, no pointer, no native, no kernel function in any of their bodies): there one frame pointer for the whole body is free; where a
    call has to be crossed it is one more value to save, and the copies with many of those lost. Exact as i631: r1's range is stated (REX_STACK_RANGE), base + r1 + d cannot wrap."""
    p = root + '/app/generated/renut_pch.h'; s = rd_(p); n = c = 0
    a = '#define REX_ADDR_D(r, d) (((int64_t)(d) < 0 && !rex_is_r1_v<decltype(r)>) ?'
    if s.count(a) != 1: print('i631b_frame_by_plain_arithmetic_without_calls: 0 places (no REX_ADDR_D)'); return
    q = "#define REX_R1(x) ((u32)(x))  // batch 8, idea 310: the PC's form (no shared base here)"
    if s.count(q) != 1: print('i631b_frame_by_plain_arithmetic_without_calls: 0 places (no PC form of REX_R1)'); return
    s = s.replace(q, q + "\n#define REX_R1P(x) ((u32)(x))  // (batch 9, idea 631b) the PC's form")
    s = s.replace(a, '''struct RexR1Plain { u32 v; constexpr operator u32() const { return v; } };  // (batch 9, idea 631b) the frame's register in a body that calls nothing
#define REX_R1P(x) (RexR1Plain{(u32)(x)})
#define REX_ADDR_D(r, d) (std::is_same_v<std::remove_cvref_t<decltype(r)>, RexR1Plain> ? base + (uint64_t)(u32)(r) + (int64_t)(d) : ((int64_t)(d) < 0 && !rex_is_r1_v<decltype(r)>) ?'''); wr(p, s)
    for p in HOT(root):
        s = rd_(p); B = [m.group(0) for m in FP_BODY.finditer(s)]
        if not B or any(FP_CALL.search(b) for b in B): continue
        t = s
        for b in B:
            x, k = FP_ANY.subn(lambda m: m.group(1) + 'REX_R1P(' + m.group(2) + ')' + m.group(3), b)
            if k: t = t.replace(b, x, 1); n += k
        if t != s: wr(p, t); c += 1
    print('i631b_frame_by_plain_arithmetic_without_calls: %d places in %d copies' % (n, c))
LENT_CALL = re.compile(r'(?<![\w:])f_sub_([0-9A-F]{8})\(ctx, base, s((?:, \w+(?:\.\w+)?)*)\);')
LENT_HEAD = re.compile(r'(?m)^[^\n]*\bf_sub_([0-9A-F]{8})\(PPCContext& __restrict REX_CTX_NAME, uint8_t\* base, \[\[maybe_unused\]\] S& s([^\n;{]*)\)(;| \{)')
def lent_parts(s):
    """(heads: name -> [(start, end, params text)], bodies: name -> (start, end))"""
    H = {}; B = {}
    for m in LENT_HEAD.finditer(s):
        H.setdefault(m.group(1), []).append((m.start(2), m.end(2), m.group(2)))
        if m.group(3) != ';': B[m.group(1)] = (m.end(), s.index('\n}\n', m.end()))
    return H, B
def lent_down(s):
    """one level: (new text, registers moved)"""
    H, B = lent_parts(s); C = []; owner = sorted((a, b, k) for k, (a, b) in B.items())
    def own(i): return next((k for a, b, k in owner if a <= i < b), None)
    sites = collections.defaultdict(list)
    for m in LENT_CALL.finditer(s):
        o = own(m.start())
        if o: sites[m.group(1)].append((m, o))
    inside = {k: {m.group(1): m for m in LENT_CALL.finditer(s, a, b)} for k, (a, b) in B.items()}
    def tree(k, seen):
        if k in seen or k not in B: return ''
        seen.add(k); return s[slice(*B[k])] + ''.join(tree(y, seen) for y in inside[k])
    ed = []; n = 0; busy = set(); runs = None
    for g in B:
        if not sites[g] or g in busy: continue
        F = re.findall(r', (\w+)& (\w+)', H[g][0][2]); body = s[slice(*B[g])]; go = []
        for k, (ty, l) in enumerate(F):
            if not l.startswith('l_'): continue
            x = l[2:]; ok = True
            for m, o in sites[g]:
                a = m.group(2)[2:].split(', '); i = s.rfind('\n', 0, m.start()); j = s.find('\n', m.end())
                if len(a) != len(F) or a[k] != 't_' + x or a.count('t_' + x) != 1 or s.count('%s t_%s = ctx.%s;' % (ty, x, x), i, m.start()) != 1 or s.count('ctx.%s = t_%s;' % (x, x), m.end(), j) != 1: ok = False; break
            if not ok or re.search(r'\bctx\.%s\b' % x, body): continue
            rest = LENT_CALL.sub('', body)
            if re.search(r'\bl_%s\b' % x, rest): continue
            used = 0
            for m in LENT_CALL.finditer(body):
                a = m.group(2)[2:].split(', ')
                if l in a:
                    used += 1
                    if a.count(l) != 1: ok = False
                elif re.search(r'\bctx\.%s\b' % x, tree(m.group(1), set())): ok = False
            if ok and used: go.append((ty, x))
        if not go: continue
        # only where the member gets to those sites at most once in a run of its own (no loop round them)
        if runs is None:
            h = Hdr(s); runs = {}
            for f in h.F:
                fr = freq(f)
                for i, e in enumerate(f.eff):
                    if e and e.call and e.call[0] == 'm': runs[f.name[-8:], f.nodes[i].a] = fr[i]
            starts = sorted((k[0], k[1]) for k in runs)
        keep = []
        for ty, x in go:
            r = 0.0
            for m in LENT_CALL.finditer(s, *B[g]):
                if 'l_' + x in m.group(2)[2:].split(', '):
                    v = [runs[g, a] for gg, a in starts if gg == g and m.start() - 2 <= a <= m.start() + 2]
                    r += v[0] if v else 99.0
            if r < 1.001: keep.append((ty, x))
        go = keep
        if not go: continue
        # the functions this edit touches are left alone for the rest of the level
        near = {g} | {o for _, o in sites[g]}
        if near & busy: continue
        busy |= near
        for a, b, t in H[g]:
            for ty, x in go: t = t.replace(', %s& l_%s' % (ty, x), '', 1) if re.search(r', %s& l_%s\b' % (ty, x), t) else t
            ed.append((a, b, t))
        for m, o in sites[g]:
            i = s.rfind('\n', 0, m.start()); j = s.find('\n', m.end()); L = s[i:m.start()]; R = s[m.end():j]; A = m.group(2)
            for ty, x in go:
                L = L.replace('%s t_%s = ctx.%s; ' % (ty, x, x), '', 1).replace('%s t_%s = ctx.%s;' % (ty, x, x), '', 1); R = R.replace(' ctx.%s = t_%s;' % (x, x), '', 1).replace('ctx.%s = t_%s;' % (x, x), '', 1)
                A = re.sub(r', t_%s(?=,|$)' % x, '', A, count=1)
            ed.append((i, j, L + 'f_sub_%s(ctx, base, s%s);' % (g, A) + R)); n += len(go)
        for m in LENT_CALL.finditer(s, *B[g]):
            a = m.group(2)[2:].split(', ') if m.group(2) else []; mine = [(ty, x) for ty, x in go if 'l_' + x in a]
            if not mine: continue
            A = m.group(2)
            for ty, x in mine: A = re.sub(r', l_%s(?=,|$)' % x, ', t_' + x, A, count=1)
            ed.append((m.start(), m.end(), '{ ' + ''.join('%s t_%s = ctx.%s; ' % (ty, x, x) for ty, x in mine) + 'f_sub_%s(ctx, base, s%s);' % (m.group(1), A) + ''.join(' ctx.%s = t_%s;' % (x, x) for ty, x in mine) + ' }'))
    if not ed: return s, 0
    ed.sort(); out = []; at = 0
    for a, b, t in ed:
        if a < at: return s, 0
        out.append(s[at:a]); out.append(t); at = b
    out.append(s[at:]); return ''.join(out), n
def i636_lent_registers_at_the_inner_site(root):
    """a register the caller has no local for is lent to an inlined member through a temporary: `{ T t_X = ctx.X; f_sub_Y(.., t_X, ..); ctx.X = t_X; }`: a load and a store on every way through Y. Where Y
    itself never names l_X and only hands it on to members of its own, the temporary moves to those inner sites and Y loses the parameter; repeated down the members. One member was
    lent 19 float and vector registers for another, which its usual way returns before. Exact: Y's text and that of its members that do not get X never name ctx.X, so the field holds at the inner
    site what it held at the outer one; behind the inner site it is written at once instead of at Y's end, and nothing in between looks at it (a call that read it would have a store in front)."""
    n = c = 0
    for p in HOT(root):
        s = t = rd(p)
        if ' t_' not in s: continue
        for _ in range(12):
            t, k = lent_down(t)
            if not k: break
            n += k
        if t != s: wr(p, t); c += 1
    print('i636_lent_registers_at_the_inner_site: %d registers moved in %d copies' % (n, c))
def lent_dominators(f):
    n = len(f.nodes); D = [None] * n; D[0] = 1; ch = True; reach = {0}; st = [0]
    while st:
        for q in f.nodes[st.pop()].succ:
            if q.i not in reach: reach.add(q.i); st.append(q.i)
    order = sorted(reach)
    while ch:
        ch = False
        for i in order[1:]:
            x = None
            for p in f.nodes[i].pred:
                if p.i in reach and D[p.i] is not None: x = D[p.i] if x is None else x & D[p.i]
            if x is None: continue
            x |= 1 << i
            if x != D[i]: D[i] = x; ch = True
    return D
def lent_own(s, least):
    """one member's lent registers become its own locals: (new text, registers)"""
    H, B = lent_parts(s); owner = sorted((a, b, k) for k, (a, b) in B.items()); sites = collections.defaultdict(list)
    for m in LENT_CALL.finditer(s):
        o = next((k for a, b, k in owner if a <= m.start() < b), None)
        if o: sites[m.group(1)].append((m, o))
    inside = {k: {m.group(1) for m in LENT_CALL.finditer(s, a, b)} for k, (a, b) in B.items()}
    def tree(k, seen):
        if k in seen or k not in B: return ''
        seen.add(k); return s[slice(*B[k])] + ''.join(tree(y, seen) for y in inside[k])
    h = None
    for g in B:
        if not sites[g]: continue
        F = re.findall(r', (\w+)& (\w+)', H[g][0][2]); body = s[slice(*B[g])]; go = []
        for k, (ty, l) in enumerate(F):
            if not l.startswith('l_'): continue
            x = l[2:]; ok = True
            for m, o in sites[g]:
                a = m.group(2)[2:].split(', '); i = s.rfind('\n', 0, m.start()); j = s.find('\n', m.end())
                if len(a) != len(F) or a[k] != 't_' + x or a.count('t_' + x) != 1 or s.count('%s t_%s = ctx.%s;' % (ty, x, x), i, m.start()) != 1 or s.count('ctx.%s = t_%s;' % (x, x), m.end(), j) != 1: ok = False; break
            if not ok or re.search(r'\bctx\.%s\b' % x, body) or not re.search(r'\bl_%s\b' % x, body): continue
            if any(re.search(r'\bctx\.%s\b' % x, tree(y, set())) for y in inside[g] if not re.search(r'f_sub_%s\(ctx, base, s[^;]*\bl_%s\b' % (y, x), body)): continue
            go.append((ty, x))
        if not go: continue
        if h is None: h = Hdr(s)
        f = h.by['sub_' + g]; D = lent_dominators(f); fr = freq(f); loops = in_loops(h)[f.name]; plan = []
        for ty, x in go:
            U = [i for i, q in enumerate(f.nodes) if q.t and D[i] is not None and re.search(r'\bl_%s\b' % x, q.t)]
            if not U: continue
            c = D[U[0]]
            for i in U: c &= D[i]
            c = [i for i in range(len(f.nodes)) if c >> i & 1 and i not in loops and not f.nodes[i].arm and f.nodes[i].k in 'SCWL']
            if not c: continue
            # nearest: the one that has all the others above it
            d = max(c, key=lambda i: bin(D[i]).count('1'))
            if fr[d] > least: continue
            plan.append((ty, x, d))
        if not plan: continue
        e = Ed(s); by = collections.defaultdict(list)
        for ty, x, d in plan: by[d].append((ty, x))
        out_ = {}
        try:
            for d, l in by.items():
                e.before(f.nodes[d], ' '.join('l_%s = ctx.%s;' % (x, x) for _, x in l)); back = ' '.join('ctx.%s = l_%s;' % (x, x) for _, x in l)
                for q in f.nodes:
                    if D[q.i] is None or not D[q.i] >> d & 1: continue
                    for z in q.succ:
                        if z.i == f.X.i or D[z.i] is None or not D[z.i] >> d & 1: out_.setdefault((q.i, z.i), (q, z, []))[2].append(back)
            for q, z, l in out_.values(): e.edge(q, z, ' '.join(l))
            t = e.text()
            if len(functions(t)) != len(h.F): continue
        except (AssertionError, ValueError): continue
        # the parameters go, the locals come
        H2, B2 = lent_parts(t); ed = []
        for a, b, u in H2[g]:
            for ty, x, _ in plan: u = re.sub(r', %s& l_%s\b' % (ty, x), '', u, count=1)
            ed.append((a, b, u))
        ed.append((B2[g][0], B2[g][0], '\n\t' + ' '.join('%s l_%s;' % (ty, x) for ty, x, _ in plan)))
        for m in LENT_CALL.finditer(t):
            if m.group(1) != g or not any(a <= m.start() < b for a, b in B2.values()): continue
            i = t.rfind('\n', 0, m.start()); j = t.find('\n', m.end()); L = t[i:m.start()]; R = t[m.end():j]; A = m.group(2)
            for ty, x, _ in plan:
                L = re.sub(r'%s t_%s = ctx\.%s; ?' % (ty, x, x), '', L, count=1); R = re.sub(r' ?ctx\.%s = t_%s;' % (x, x), '', R, count=1); A = re.sub(r', t_%s(?=,|$)' % x, '', A, count=1)
            ed.append((i, j, L + 'f_sub_%s(ctx, base, s%s);' % (g, A) + R))
        ed.sort(); out = []; at = 0
        for a, b, u in ed:
            if a < at: return s, 0
            out.append(t[at:a]); out.append(u); at = b
        out.append(t[at:]); return ''.join(out), len(plan)
    return s, 0
def i637b_lent_registers_where_touched(root, name='i637b_lent_registers_where_touched', least=0.8):
    """a register lent to an inlined member (`T t_X = ctx.X; f_sub_Y(.., t_X, ..); ctx.X = t_X;`) that Y touches on some of its ways only becomes a local of Y: loaded in front of the innermost place
    outside of loops that every use lies behind, stored on every way out of the part of Y behind that place. The other ways through Y load and store nothing. Exact: neither Y nor a member of its that
    does not get X names ctx.X, so the field holds there what it held at the site; the same value is written back, earlier, and nothing before the old place looks at it."""
    n = c = 0
    for p in HOT(root):
        s = t = rd(p)
        if ' t_' not in s: continue
        for _ in range(60):
            t, k = lent_own(t, least)
            if not k: break
            n += k
        if t != s: wr(p, t); c += 1
    print('%s: %d registers in %d copies' % (name, n, c))
def reg_type(x):
    return 'PPCVRegister' if x[0] == 'v' else 'PPCCRRegister' if x.startswith('cr') else 'PPCXERRegister' if x == 'xer' else 'PPCRegister'
def in_reloads(h, f):
    """[(member's name, call node, register, reload node)]: `f_sub_Y(..); .. l_X = ctx.X;` in f"""
    out = []
    for i, e in enumerate(f.eff):
        if not e or not e.call or e.call[0] != 'm' or e.call[1] not in h.by: continue
        z = f.nodes[i]
        for _ in range(60):
            if len(z.succ) != 1 or z.succ[0].k != 'S' or len(z.succ[0].pred) != 1: break
            z = z.succ[0]; g = f.eff[z.i]
            if g and g.ld: out.append((e.call[1], i, g.ld, z)); continue
            if z.t and z.t.startswith('REX_STACK_RANGE('): continue
            break
    return out
def in_plan(s, limit, skip):
    """one header: the new text, reloads out, reloads in, parameters"""
    h = Hdr(s); sync(h); txt = {f.name: s[f.a:f.b] for f in h.F}; fr = {f.name: freq(f) for f in h.F}; R = {f.name: in_reloads(h, f) for f in h.F}
    names = {}
    def clean(g, x):
        k = (g, x)
        if k not in names: names[k] = not re.search(r'\b(?:l_|ctx\.|t_|u_)%s\b' % x, txt[g]) and x not in h.by[g].refs
        return names[k]
    # nodes of g that may change ctx.X: (node, member or None)
    hit = {}
    def hits(g, x):
        k = (g, x)
        if k in hit: return hit[k]
        f = h.by[g]; b = h.b(x); o = []
        for i, e in enumerate(f.eff):
            if not e: continue
            if e.call:
                if e.call[0] == 'm' and e.call[1] in h.by:
                    if h.by[e.call[1]].kc & b: o.append((i, e.call[1]))
                elif e.call[:2] in SUM:
                    if x in SUM[e.call[:2]]: o.append((i, None))
                else: o.append((i, None))
            elif x in e.cw: o.append((i, None))
        hit[k] = o; return o
    memo = {}
    def cost(g, x, deep=0):
        k = (g, x)
        if k in memo: return memo[k]
        memo[k] = 9.0
        if deep > 30 or not clean(g, x): return 9.0
        c = 0.0
        for i, z in hits(g, x):
            c += fr[g][i] * (min(1.0, cost(z, x, deep + 1)) if z else 1.0)
        memo[k] = c; return c
    want = {}; todo = []
    for f in h.F:
        for g, i, x, z in R[f.name]:
            if x in skip or not clean(g, x) or cost(g, x) >= limit: continue
            want[g, x] = 1; todo.append((g, x))
    if not want: return s, 0, 0, 0
    while todo:
        g, x = todo.pop()
        for i, z in hits(g, x):
            if z and clean(z, x) and cost(z, x) < limit and (z, x) not in want: want[z, x] = 1; todo.append((z, x))
    e = Ed(s); by = collections.defaultdict(list); gone = came = 0
    for g, x in sorted(want): by[g].append(x)
    args = {}   # call node -> its arguments, by register
    for f in h.F:
        mine = {(i, x): (g, z) for g, i, x, z in R[f.name]}
        for i, ef in enumerate(f.eff):
            if not ef or not ef.call or ef.call[0] != 'm' or ef.call[1] not in by: continue
            g = ef.call[1]; b = h.b
            for x in by[g]:
                if (f.name, x) in want: a = 'l_' + x
                elif (i, x) in mine:
                    a = 'l_' + x; z = mine[i, x][1]; e.kill(z); gone += 1
                    if not (f.sIN[i] & h.b(x)): e.before(f.nodes[i], 'l_%s = ctx.%s;' % (x, x)); came += 1
                else: a = 'u_' + x
                args.setdefault((f.name, i), []).append((x, a))
        for x in [x for gg, x in want if gg == f.name]:
            for i, z in hits(f.name, x):
                if z and (z, x) in want: continue
                q = f.nodes[i]; args.setdefault(('back', f.name, i), []).append(x); came += 1
    ed = []
    for (k) in [k for k in args if k[0] == 'back']:
        f = h.by[k[1]]; q = f.nodes[k[2]]; t = ' '.join('l_%s = ctx.%s;' % (x, x) + (' REX_STACK_RANGE(l_r1);' if x == 'r1' else '') for x in args[k])
        for w in {w.i: w for w in q.succ}.values():
            if w.i == f.X.i and q.k != 'S': continue
            if not e.room(q, w): raise ValueError('no room')
            e.edge(q, w, t)
    for k, l in args.items():
        if k[0] == 'back': continue
        q = h.by[k[0]].nodes[k[1]]; m = LENT_CALL.search(s, q.a, q.b)
        if not m: raise ValueError('call not found')
        A = m.group(2); tail = ', rex_card_run' if A.endswith(', rex_card_run') else ''
        A = A[:len(A) - len(tail)] + ''.join(', ' + a for _, a in l) + tail; dum = [x for x, a in l if a[0] == 'u']
        ed.append((m.start(), m.end(), 'f_%s(ctx, base, s%s);' % (h.by[k[0]].eff[k[1]].call[1], A), dum))
    # calls are rewritten first by position, inside the statement's own span
    H, _ = lent_parts(s)
    for g, xs in by.items():
        for a, b, t in H[g[-8:]]:
            tail = ', u32& rex_card_run' if t.endswith(', u32& rex_card_run') else ''
            ed.append((a, b, t[:len(t) - len(tail)] + ''.join(', %s& l_%s' % (reg_type(x), x) for x in xs) + tail, []))
    for a, b, t, dum in ed:
        if dum: t = '{ ' + ' '.join('%s u_%s;' % (reg_type(x), x) for x in dum) + ' ' + t + ' }'
        e.rep['call', a] = (a, b, t)
    return e.text(), gone, came, len(want)
def in_run(root, name, limit, skip=()):
    summaries(root); n = m = k = c = bad = 0
    for p in HOT(root):
        s = rd(p)
        if ' = ctx.' not in s: continue
        try: t, a, b, w = in_plan(s, limit, skip)
        except ValueError as x: bad += 1; continue
        if not a: continue
        if len(functions(t)) != len(functions(s)): bad += 1; continue
        wr(p, t); n += a; m += b; k += w; c += 1
    print('%s: %d reloads out, %d in behind inner calls, %d parameters, %d copies, %d left alone' % (name, n, m, k, c, bad))
def i638d_reload_behind_the_rare_call(root):
    """i638 with the limit at one of four runs"""
    in_run(root, 'i638d_reload_behind_the_rare_call', 0.25)
def inner_loops(f):
    """node -> the smallest natural loop (a set of nodes) it lies in"""
    D = lent_dominators(f); L = collections.defaultdict(set)
    for q in f.nodes:
        if D[q.i] is None: continue
        for h in q.succ:
            if D[q.i] >> h.i & 1:
                b = L[h.i]; b.add(h.i); st = [q.i]
                while st:
                    x = st.pop()
                    if x in b: continue
                    b.add(x); st += [y.i for y in f.nodes[x].pred if D[y.i] is not None]
    of = {}
    for b in sorted(L.values(), key=len):
        for x in b: of.setdefault(x, b)
    return of
def exit_odds(root, name, out):
    n = m = 0
    for p in HOT(root):
        s = rd(p)
        if ', 1, 0.500)' not in s: continue
        ed = []
        for f in functions(s):
            t = s[f.a:f.b]
            if ', 1, 0.500)' not in t: continue
            of = None
            for q in f.nodes:
                if len(q.succ) != 2 or not q.t or '1, 0.500)' not in s[q.a:q.b]: continue
                if of is None: of = inner_loops(f)
                b = of.get(q.i)
                if not b: continue
                x = s[q.a:q.b]
                if x.count(', 1, 0.500)') != 1 or not re.match(r'if \(__builtin_expect_with_probability\(.*, 1, 0\.500\)\)$', x): continue
                k = x.index(', 1, 0.500)'); a, c = q.succ[0].i in b, q.succ[1].i in b
                if a == c: continue
                ed.append((q.a + k + 5, q.a + k + 10, '%.3f' % (1 - out if a else out))); n += not a; m += a
        if ed: wr(p, edit(s, ed))
    print('%s: %d places, %d where the jump leaves, %d where falling through does' % (name, n + m, n, m))
def i641_loop_exit_is_seldom(root):
    """`if (even odds) goto L;` inside a loop, where one of the two ways leaves the innermost loop: one in ten for that way. The tree writes every such jump as even, so GCC gives the loop two passes and
    puts its spills into the loop. A hint only: no value changes."""
    exit_odds(root, 'i641_loop_exit_is_seldom', 0.1)
PASSES = 8.0
def loops_of(f, D):
    L = collections.defaultdict(set)
    for q in f.nodes:
        if D[q.i] is None: continue
        for h in q.succ:
            if D[q.i] >> h.i & 1:
                b = L[h.i]; b.add(h.i); st = [q.i]
                while st:
                    x = st.pop()
                    if x in b: continue
                    b.add(x); st += [y.i for y in f.nodes[x].pred if D[y.i] is not None]
    return sorted(L.items(), key=lambda e: len(e[1]))
def live_in(h, f, x):
    """nodes where l_x is wanted on entry"""
    b = h.b(x); a = 'l_' + x
    def tr(i, o):
        e = f.eff[i]; q = f.nodes[i]
        if not e: return o
        if e.st == x: return 1
        if e.ld == x: return o if q.arm else 0
        if e.call and e.call[0] == 'm' and a in e.call[2]: return 1
        if x in e.rd or x in e.wp: return 1
        if x in e.wr and not q.arm: return 0
        return o
    return solve_bwd(f, tr, 1 if x in f.refs else 0)[0]
def per_pass(f, b, hd):
    """estimated runs of the loop's nodes in one pass (the loop's own back edges cut)"""
    fr = {hd: 1.0}; order = []; seen = set()
    def go(i):
        st = [(i, iter(f.nodes[i].succ))]; seen.add(i)
        while st:
            v, it = st[-1]; nx = next((q for q in it if q.i in b and q.i != hd and q.i not in seen), None)
            if nx is None: order.append(v); st.pop()
            else: seen.add(nx.i); st.append((nx.i, iter(nx.succ)))
    go(hd)
    for i in reversed(order):
        q = f.nodes[i]; x = fr.get(i, 0.0)
        for z in q.succ:
            if z.i in b and z.i != hd: fr[z.i] = fr.get(z.i, 0.0) + x * edge_p(f, q, z)
    return fr
def carried(s, C, least=0.0):
    h = Hdr(s); touch(h); live(h); nv_keep(h); sync(h)
    for f in h.F:
        if not any(e and (e.ld or e.st) for e in f.eff): continue
        D = lent_dominators(f); LP = loops_of(f, D)
        if not LP: continue
        T_ = f.T; TR = lambda i, x: (x & ~T_[i][1]) | T_[i][0]; e_ = Ed(s); n = 0; used = []; EG = {}
        for hd, b in LP:
            if any(b & u for u in used): continue                      # one loop of a nest at a time
            pre = [p for p in f.nodes[hd].pred if p.i not in b and D[p.i] is not None]
            out = [(q, z) for q in (f.nodes[i] for i in b) for z in {z.i: z for z in q.succ}.values() if z.i not in b]
            if not pre: continue
            pp = None; did = 0
            for x in sorted({f.eff[i].ld for i in b if f.eff[i] and f.eff[i].ld}):
                bit = h.b(x); a = 'l_' + x
                N_ = {i for i in b if f.eff[i] and f.eff[i].ld == x}; S_ = {i for i in b if f.eff[i] and f.eff[i].st == x}
                if x == 'r1': continue
                if any(f.nodes[i].arm or DECL.match(f.nodes[i].t) for i in N_ | S_): continue
                # equal: l_x == ctx.x on entry of each node, given that it is where the loop is entered; stale: l_x no longer written by a load that goes
                IN = {hd: 1}; st = {hd: 0}; w = collections.deque([hd]); ok = True
                def step(i, eq, sl):
                    o = 1 if TR(i, (ALL if eq else ALL & ~bit)) & bit else 0; e = f.eff[i]
                    if i in N_: return 1, 1
                    if e and (x in e.wr and not f.nodes[i].arm): return o, 0
                    return o, sl
                while w:
                    i = w.popleft(); eq, sl = step(i, IN[i], st[i])
                    for z in f.nodes[i].succ:
                        if z.i not in b: continue
                        p, q = IN.get(z.i), st.get(z.i); p2 = eq if p is None else p & eq; q2 = sl if q is None else q | sl
                        if p2 != p or q2 != q: IN[z.i] = p2; st[z.i] = q2; w.append(z.i)
                if not IN[hd]: C['not equal at the head'] += 1; continue
                gone = {i for i in S_ if IN.get(i)}
                for i in b:
                    e = f.eff[i]
                    if i in N_ or i in gone or not e or not st.get(i): continue
                    if e.st == x or x in e.rd or x in e.wp or e.call and e.call[0] == 'm' and a in e.call[2]: ok = False; break
                if not ok: C['read in the loop'] += 1; continue
                LV = live_in(h, f, x); back = []; ok = True
                for q, z in out:
                    if q.i not in IN: continue
                    eq, sl = step(q.i, IN[q.i], st[q.i])
                    if not LV[z.i] or not sl: continue
                    if not eq: ok = False; break
                    back.append((q, z))
                if not ok: C['not equal where the loop ends'] += 1; continue
                front = [p for p in pre if not f.sOUT[p.i] & bit] if hasattr(f, 'sOUT') else [p for p in pre if not TR(p.i, f.sIN[p.i]) & bit]
                if not f.LI[hd] & bit: C['local not wanted at the entry'] += 1; front = []
                if not all(e_.room(q, z) for q, z in back + [(p, f.nodes[hd]) for p in front]): C['no room for it'] += 1; continue
                if pp is None: pp = per_pass(f, b, hd)
                gain = PASSES * sum(pp.get(i, 0) for i in N_ | gone); pay = len(front) and 1 or 0; pay += min(1.0, PASSES * sum(pp.get(q.i, 0) * edge_p(f, q, z) for q, z in back))
                if gain <= pay * (1 + least): C['no gain'] += 1; continue
                for p in front: EG.setdefault((p.i, hd), (p, f.nodes[hd], []))[2].append('ctx.%s = l_%s;' % (x, x))
                for q, z in back: EG.setdefault((q.i, z.i), (q, z, []))[2].append('l_%s = ctx.%s;' % (x, x))
                for i in N_ | gone: e_.kill(f.nodes[i])
                n += 1; did = 1; C['loads out'] += len(N_); C['stores out'] += len(gone); C['stores in'] += len(front); C['loads in'] += len(back)
            if did: used.append(b)
        if n:
            try:
                for p, z, l in EG.values(): e_.edge(p, z, ' '.join(l))
            except AssertionError: raise ValueError('edge')
            t = e_.text()
            if len(functions(t)) != len(h.F): raise ValueError('text')
            yield t, n
def i645b_carried_round_the_calls(root):
    """in a loop with a call: `ctx.r9 = l_r9; sub_X(ctx, base); l_r9 = ctx.r9;` on every pass, and the loop itself never looks at r9 (one hot loop: r4, r9, r10). The
    register stays in the context while the loop runs: stored where the loop is entered (if the two are not equal there), loaded where it is left and somebody reads it. Exact: with the two equal at
    the entry they are equal at every store that goes and at every way out (data flow over the loop, calls and members), and nothing in the loop reads the local after a load that went."""
    n = c = bad = 0; C = collections.Counter(); summaries(root)
    for p in HOT(root):
        s = t = rd(p); tot = 0; k0 = 0
        if ' = ctx.' not in s: continue
        for _ in range(12):
            k = 0
            try:
                for u, k in carried(t, C): break
            except ValueError as x_: bad += 1; C[str(x_)] += 1; break
            if not k: break
            t = u; tot += k
        if tot: wr(p, t); n += tot; c += 1
    print('i645b_carried_round_the_calls: %d places, %d copies, %d left alone' % (n, c, bad), dict(C))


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


i636_lent_registers_at_the_inner_site = _keep_reset_guard(i636_lent_registers_at_the_inner_site)
i637b_lent_registers_where_touched = _keep_reset_guard(i637b_lent_registers_where_touched)
i570b_temporary_is_the_context = _keep_reset_guard(i570b_temporary_is_the_context)
i645b_carried_round_the_calls = _keep_reset_guard(i645b_carried_round_the_calls)
i532b_hand_over_once_for_all_arms = _keep_reset_guard(i532b_hand_over_once_for_all_arms)
i638d_reload_behind_the_rare_call = _keep_reset_guard(i638d_reload_behind_the_rare_call)
i631b_frame_by_plain_arithmetic_without_calls = _keep_reset_guard(i631b_frame_by_plain_arithmetic_without_calls)
i641_loop_exit_is_seldom = _keep_reset_guard(i641_loop_exit_is_seldom)
i620c_one_form_over_a_call = _keep_reset_guard(i620c_one_form_over_a_call)

