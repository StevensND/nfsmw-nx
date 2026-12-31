"""Port 1291 (tools/codegen_batch9.py): i541c (i541e in its place), i534, i601, i600, i500d, i506d, i530b, i560, i531."""
import re, os, sys, glob, collections
import glob, re, os, collections, bisect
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
import re
if (TOOLS_ := os.path.dirname(os.path.dirname(os.path.abspath(__file__)))) not in sys.path: sys.path.append(TOOLS_)
from line_reader import _MEN, _XFER, _LHS, _VST, _CMP, _CALL, _ANYCTX, _RO, _OUT, FULL, Eff, effect   # what a statement reads and writes (one reader for all rules)
import re, os, glob, collections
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
    """True where a macro in this text may use the context without the text saying so: it (or a macro in it) names ctx or calls guest code, or nobody knows its text. 27 December: sub_823D0130's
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
import collections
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
        k = h.s.rfind('\n', 0, q.a) + 1; w = h.s[k:q.a]
        h.ins[q.a].append(t + ('\n' + w if w and not w.strip() else ' '))      # (a line of its own where q has one: later rules read statements by line)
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
        k = h.s.find('\n', p.b); w = h.s[h.s.rfind('\n', 0, p.a) + 1:p.a]
        if k >= 0 and w and not w.strip() and h.s[p.a:p.b].count('\n') == 0 and re.match(r'[ \t\r]*(?://.*)?$', h.s[p.b:k]): h.ins[k - (h.s[k - 1] == '\r')].append('\n' + w + t); return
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
def lcm(f, antloc, transp, avgen, avkill, avin0, stop, xant=0):
    """lazy code motion over statements, bit-parallel (Knoop, Ruething, Steffen; edges as Drechsler and Stadel). antloc / transp / avgen / avkill: per node;
    avin0: available at entry; stop: per node, what must not be asked for at its entry; xant: asked for at the exit. Returns (insert {(p, q): bits}, delete [bits])."""
    n = len(f.nodes); full = (1 << 260) - 1; N_ = f.nodes; X = f.X.i
    AI, AO = solve_fwd(f, lambda i, x: (x & ~avkill[i]) | avgen[i], avin0, full)
    # anticipated: greatest fixpoint backward
    DI = [full] * n; DO = [full] * n; DI[X] = xant; work = collections.deque(range(n - 1, -1, -1)); inq = [True] * n
    reach = [False] * n; st = [0]; reach[0] = True
    while st:
        for q in N_[st.pop()].succ:
            if not reach[q.i]: reach[q.i] = True; st.append(q.i)
    while work:
        i = work.popleft(); inq[i] = False
        if i == X: x = 0; y = xant
        else:
            x = full if N_[i].succ else 0
            for q in N_[i].succ: x &= DI[q.i]
            y = (antloc[i] | (x & transp[i])) & ~stop[i]
        DO[i] = x
        if y != DI[i]:
            DI[i] = y
            for p in N_[i].pred:
                if not inq[p.i]: inq[p.i] = True; work.append(p.i)
    E = {}
    for p in N_:
        if not reach[p.i]: continue
        for q in p.succ:
            e = DI[q.i] & ~(AO[p.i] or 0)
            if p.i: e &= ~transp[p.i] | ~DO[p.i] | stop[p.i]   # (asked for behind p, not at p: p stops it)
            E[p.i, q.i] = e & full
    LI = [full] * n; LI[0] = 0; LT = {k: full for k in E}; ch = True
    work = collections.deque(range(n)); inq = [True] * n
    while work:
        i = work.popleft(); inq[i] = False
        if not reach[i]: continue
        if i:
            x = full
            for p in N_[i].pred:
                if (p.i, i) in LT: x &= LT[p.i, i]
            LI[i] = x
        for q in N_[i].succ:
            y = E[i, q.i] | (LI[i] & ~antloc[i])
            if y != LT[i, q.i]:
                LT[i, q.i] = y
                if not inq[q.i]: inq[q.i] = True; work.append(q.i)
    INS = {k: v & ~LI[k[1]] for k, v in LT.items() if v & ~LI[k[1]]}
    DEL = [antloc[i] & ~LI[i] if reach[i] else 0 for i in range(n)]
    return INS, DEL
def has_room(f, ed, INS):
    """has each of place()'s insertions a place? (a way out of a switch may have none)"""
    N_ = f.nodes; by = collections.defaultdict(dict)
    for (p, q), v in INS.items(): by[q][p] = v
    for q, d in by.items():
        nq = N_[q]; allv = -1 if set(d) == {p.i for p in nq.pred} and nq.k != 'X' else 0
        for v in d.values(): allv &= v
        if any(v & ~allv and not ed.room(N_[p], nq) for p, v in d.items()): return False
    return True
def place(h, f, ed, INS, text):
    """the insertions of lcm as text: at a node all of whose ways in take the same, in front of it"""
    N_ = f.nodes; by = collections.defaultdict(dict); c = 0
    for (p, q), v in INS.items(): by[q][p] = v
    for q, d in sorted(by.items()):
        nq = N_[q]; ps = {p.i for p in nq.pred}
        allv = -1 if set(d) == ps else 0
        for v in d.values(): allv &= v
        if nq.k == 'X': allv = 0
        if allv: ed.before(nq, text(allv)); c += bin(allv).count('1')
        for p, v in sorted(d.items()):
            v &= ~allv
            if v: ed.edge(N_[p], nq, text(v)); c += bin(v).count('1')
    return c
def transparent(h, f, reads_block=False):
    """per node the registers X for which it neither changes l_X nor reads or writes ctx.X"""
    out = []
    for n, e in zip(f.nodes, f.eff):
        bad = 0
        if e:
            if e.st: bad = 0
            elif e.ld: bad = h.b(e.ld)
            else:
                bad = h.bs(e.wr) | h.bs(e.wp) | h.bs(e.cw) | h.bs(e.cr)
                if e.call:
                    if e.call[0] == 'm' and e.call[1] in h.by:
                        g, z = refs_of(h, e, f); bad |= g.tc
                        if z is None: bad = ALL
                        else:
                            for a, x in z:
                                if a.startswith('l_') and g.wl & h.b(x): bad |= h.b(a[2:])
                    elif e.call[:2] in SUM: bad |= h.bs(SUM[e.call[:2]])
                    else: bad = ALL
        out.append(ALL & ~bad)
    return out
def stops(f):
    """no motion past preprocessor lines and case labels"""
    return [ALL if n.k == 'P' or (n.k == 'L' and not n.t.startswith('loc_')) else 0 for n in f.nodes]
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
GST = re.compile(r'STORE|STV|REX_CARD|DCBZ|MEM(?:SET|CPY|MOVE)|INTERLOCKED|CAS')
def pass_through(root, name, vectors, share):
    """A guest register that a copy mostly hands on (loaded from the context after one call, stored before the next, hardly worked on)
    gets no local: `PPCRegister l_ctr = ctx.ctr;` -> `PPCRegister& l_ctr = ctx.ctr;` in the copy and so in the members that take it by
    reference, and its hand-overs go. Chosen by estimated runs (loops, the tree's own branch hints): hand-overs against reads and writes.
    Exact: one place for the register is the guest's own semantics (the o_ form); every callee already finds and leaves it there."""
    n = c = 0; summaries(root)
    for p in HOT(root):
        s = rd(p); h = Hdr(s); touch(h); live(h); freqs(h)
        comp = {}                                   # (function, X) -> set of functions that share the register by reference
        par = {}
        def find(a):
            while par.setdefault(a, a) != a: par[a] = par[par[a]]; a = par[a]
            return a
        bad = set(); decl = collections.defaultdict(list)
        for f in h.F:
            f.own = {}
            for i, (nd, e) in enumerate(zip(f.nodes, f.eff)):
                if not e: continue
                d = DECL.match(nd.t)
                if d: f.own[d.group(2)] = i
            for x in f.refs: find((f.name, x))
            for x in f.own: find((f.name, x))
        for f in h.F:
            have = set(f.own) | set(f.refs)
            for i, e in enumerate(f.eff):
                if not e or not e.call: continue
                if e.call[0] == 'm' and e.call[1] in h.by:
                    g, z = refs_of(h, e, f)
                    if z is None: bad |= {(f.name, x) for x in have} | {(g.name, x) for x in g.refs}; continue
                    for a, x in z:
                        if a == 'l_' + x and x in have: par[find((f.name, x))] = find((g.name, x))
                        else: bad.add((g.name, x))
                elif e.call[0] in 'nt?':  # a native may use the context as it likes where its guest original leaves X alone
                    for x in have:
                        if f.LO[i] & h.b(x) and x in SUM.get(e.call[:2], (x,)): bad.add((f.name, x))
        C = collections.defaultdict(list)
        for k in par: C[find(k)].append(k)
        nobad = {find(k) for k in par} - {find(k) for k in bad if k in par}
        edits = []; dem = collections.defaultdict(set)
        for r, ks in C.items():
            if r not in nobad: continue
            x = ks[0][1]
            if x in ('r1', 'r3') or (x[0] == 'v' and not vectors) or any(k[1] != x for k in ks): continue
            if not any(x in h.by[k[0]].own for k in ks): continue
            b = h.b(x); w0 = w1 = 0.0
            for fn, _ in ks:
                f = h.by[fn]; have = False; prev = None
                for i, (nd, e) in enumerate(zip(f.nodes, f.eff)):
                    if nd.k in 'LJRX' or len(nd.pred) != 1: have = False
                    v = f.en * f.fr[i]
                    if not e:
                        if nd.t and GST.search(nd.t): have = False
                        continue
                    if e.st == x: w0 += v; continue
                    if e.ld == x:
                        if f.LO[i] & b: w0 += v
                        have = False; continue
                    if e.call: have = False; continue
                    rd_ = x in e.rd or x in e.wp; wr_ = x in e.wr or x in e.wp
                    if rd_ and not have: w1 += v; have = True
                    if nd.t and GST.search(nd.t): have = False
                    if wr_: w1 += v; have = True
            if w1 < w0 * share and w0 > 0:
                c += 1
                for fn, _ in ks: dem[fn].add(x)
        if not dem: continue
        ed = Ed(s)
        for fn, xs in dem.items():
            f = h.by[fn]
            for i, (nd, e) in enumerate(zip(f.nodes, f.eff)):
                if not e: continue
                x = e.st or e.ld
                if x in xs:
                    d = DECL.match(nd.t)
                    if d: ed.rep[i, nd.a] = (nd.a, nd.b, '%s& l_%s = ctx.%s;' % (d.group(1), x, x)); ed.n += 1
                    else: ed.kill(nd)
                    n += 1
        wr(p, ed.text())
    print(name + ': %d hand-overs out, %d registers' % (n, c))
def i506d_pass_through_with_vectors(root):
    """see pass_through: vector registers too, wherever the context is not dearer"""
    pass_through(root, 'i506d_pass_through_with_vectors', True, 1.0)
def i500d_ctx_store_motion(root):
    """i500 that also knows what a direct call leaves alone: a volatile register or r1 that is live after the call and not loaded back
    was proved unwritten by the callee's tree when the copy was made (localize_native's change set, r1_preserving), so ctx.X still
    holds what it held. Not at pointer calls or for the non-volatile registers (there only the ABI says so); a hand native and a tiny
    function touch the context fields their own text names."""
    n = m = 0; summaries(root)
    for p in HOT(root):
        s = rd(p); h = Hdr(s); touch(h); live(h)
        NV = h.bs(['r%d' % i for i in range(13, 32)] + ['f%d' % i for i in range(14, 32)] + ['v%d' % i for i in range(64, 128)] + ['cr2', 'cr3', 'cr4', 'lr'])
        for f in h.F:
            f.keep = {}
            own = h.bs(f.refs)
            for e in f.eff:
                if e and e.ld: own |= h.b(e.ld)
            for i, e in enumerate(f.eff):
                if e and e.call and e.call[0] in 'rt' and re.match(r'(?:__imp__)?sub_[0-9A-F]{8}$', e.call[1]): f.keep[i] = f.LO[i] & own & ~NV
                elif e and e.call and e.call[0] == 'i': f.keep[i] = f.LO[i] & own & h.b('r1')  # (only after i520: else it is loaded back)
        sync(h); ed = Ed(s)
        for f in h.F:
            loc = [h.b(e.st) if e and e.st else 0 for e in f.eff]
            if not any(loc): continue
            INS, DEL = lcm(f, loc, transparent(h, f), [t[0] for t in f.T], [t[1] for t in f.T], f.ent, stops(f))
            if not any(DEL) or not has_room(f, ed, INS): continue
            for i, d in enumerate(DEL):
                if d: ed.kill(f.nodes[i])
            m += place(h, f, ed, INS, lambda v: ' '.join('ctx.%s = l_%s;' % (x, x) for x in h.ns(v)))
        if ed.n: n += ed.n; wr(p, ed.text())
    print('i500d_ctx_store_motion: %d stores out, %d in' % (n, m))
def i560_site_word_plain_load(root):
    """an indirect site's word is read by a plain volatile load instead of __atomic_load_n: `adrp; add; ldr [x]` -> `adrp; ldr [x, :lo12:]`
    (GCC gives an atomic load a bare register for its address). Exact: a volatile, aligned 64-bit load is one ldr, never torn: the same access."""
    p = root + '/app/generated/renut_pch.h'; s = rd(p); a = 'const uint64_t rex_site_c_ = __atomic_load_n(&rex_site_cache_, __ATOMIC_RELAXED);'
    i = s.find('#define REX_CALL_INDIRECT_FUNC_AT('); n = 0
    if i >= 0 and a in s[i:]:
        j = s.index(a, i); s = s[:j] + 'const uint64_t rex_site_c_ = *(const volatile uint64_t*)&rex_site_cache_;' + s[j + len(a):]; n = 1; wr(p, s)
    print('i560_site_word_plain_load: %d places' % n)
RCALL = re.compile(r'\{ if \(s\.Open\(\)\) return; (?P<st>(?:ctx\.\w+ = l_\w+; )*)(?P<fl>REX_CARD_FLUSH\(\); )?(?P<im>__imp__)?sub_(?P<x>[0-9A-F]{8})\(ctx, base\);(?P<ld>(?: l_\w+ = ctx\.\w+;)*(?: REX_STACK_RANGE\(l_r1\);)?(?: l_\w+ = ctx\.\w+;)*) \}')
CDECL = re.compile(r'(?m)^\t(PPC\w+) l_(\w+) = ctx\.\2;( REX_STACK_RANGE\(l_r1\);)?[ \t]*\r?\n')
def plain_entry(s, x):
    """the symbol runs the copy itself, not a hand native in front of it"""
    return re.search(r'inline void Entry\(PPCContext& REX_CTX_NAME, uint8_t\* base\) \{\r?\n  ::banjo::hot::Fast s;\r?\n  f_sub_%s\(ctx, base, s\);\r?\n\}' % x, s) is not None
def def_span(s, f):
    """from the function's `template <class S>` line to behind its closing brace"""
    i = s.rfind('\n', 0, f.a) + 1
    j = s.rfind('\n', 0, i - 1) + 1
    return (j if s[j:i].startswith('template') else i), s.index('}', f.b) + 1
def cycle(g):
    """does the function loop? (a jump back to a shared `return 0;` is none)"""
    col = {}
    for r in g.nodes:
        if r.i in col: continue
        st = [(r, iter(r.succ))]; col[r.i] = 1
        while st:
            v, it = st[-1]; nx = next(it, None)
            if nx is None: col[v.i] = 2; st.pop()
            elif nx.i not in col: col[nx.i] = 1; st.append((nx, iter(nx.succ)))
            elif col[nx.i] == 1: return True
    return False
def small_callees(root, limit, members=False, loops=False, whole=False, real=False):
    """{address: (body text, declared registers, statements, extern lines, {member: (declaration, definition)})} of the copies that are small and
    do not loop; with members: together with the members they call"""
    out = {}
    for p in EVERY(root):
        x = p[-10:-2]; s = rd(p)
        if s.count('\n') > (60 if members else 40) * limit or not plain_entry(s, x): continue
        F = {f.name: f for f in functions(s)}; f = F.get('sub_' + x)
        if f is None: continue
        need = ['sub_' + x]
        for y in need:
            if y not in F: need = None; break
            for z in re.findall(r'\bf_(sub_[0-9A-F]{8})\(ctx', s[F[y].a:F[y].b]):
                if z not in need: need.append(z)
        if need is None or (len(need) > 1 and not members): continue
        n = 0; ok = True
        for y in need:
            g = F[y]; n += sum(1 for q in g.nodes if q.k in 'SCWJR'); t = s[g.a:g.b]
            if not whole and (any(q.k == 'P' for q in g.nodes) or '::Native(' in t) or re.search(r'\bkCode|\bg_hits|setjmp', t): ok = False
            if not loops and (cycle(g) if real else any(b.k == 'L' and b.i <= a.i for a in g.nodes for b in a.succ)): ok = False
        if not ok or n > limit: continue
        t = s[f.a:f.b]; i = t.index('\n') + 1 if not t.startswith('\n') else 1; mem = {}
        for y in need[1:]:
            u, v = def_span(s, F[y]); d = s[u:v]; mem[y] = (re.split(r'\) \{', d, maxsplit=1)[0] + ');', re.sub(r'(?m)^\s*s\.Hit\(\d+\);[ \t]*\r?\n', '', d))
        ex = re.findall(r'(?m)^(?:REX_EXTERN\(\w+\);|#include "[^"\n]+")', s[:f.a])
        out[x] = (t[i:], {m.group(2): m.group(1) for m in CDECL.finditer(t)}, n, ex, mem)
    return out
_BCD = re.compile(r'(?m)^([^\n;]*)\bf_sub_([0-9A-F]{8})\([^\n]*\) \{\r?$')
def _inline_calls(t):
    """{member: the members it calls} of the members that are always inlined; the others (a function on its own) may call each other in a ring"""
    G = {}
    for m in _BCD.finditer(t):
        if 'always_inline' in m[1]: G[m[2]] = set(re.findall(r'\bf_sub_([0-9A-F]{8})\(ctx', t[m.end():t.index('\n}', m.end())]))
    return G
def _in_a_ring(G, a):
    """does the always inlined member a come back to itself"""
    seen = set(); w = [a]
    while w:
        for z in G.get(w.pop(), ()):
            if z == a: return True
            if z in G and z not in seen: seen.add(z); w.append(z)
    return False
def inline_small(root, name, limit, least, share, members=False, loops=False, real=False, inloop=False, few=0, whole=False, dense=False):
    """shared by the forms of the idea"""
    small = small_callees(root, limit, members, loops, whole, real); n = 0; made = 0
    sites = collections.Counter(m.group('x') for p in EVERY(root) for m in RCALL.finditer(rd(p))) if few else {}
    for p in HOT(root):
        s = rd(p); me = p[-10:-2]
        if not any('sub_%s(ctx, base)' % x in s for x in set(re.findall(r'(?<![\w])(?:__imp__)?sub_([0-9A-F]{8})\(ctx, base\)', s)) & set(small)): continue
        h = Hdr(s); touch(h); freqs(h); size = sum(1 for f in h.F for q in f.nodes if q.k in 'SCWJR'); room = max(limit, size * share)
        cand = []; IL = in_loops(h) if inloop else {}
        for f in h.F:
            have = set(f.refs) | {e.ld for e in f.eff if e and e.ld}
            for m in RCALL.finditer(s, f.a, f.b):
                x = m.group('x')
                if x not in small or x == me or 'sub_' + x in h.by or 'sub_' + me in small[x][4]: continue
                if any(y in h.by and re.sub(r'(?m)^\s*s\.Hit\(\d+\);[ \t]*\r?\n', '', s[slice(*def_span(s, h.by[y]))]) != d[1] for y, d in small[x][4].items()): continue
                at = m.start('ld') - 5; nd = next((q for q in f.nodes if q.a <= at < q.b), None)
                if nd is None: continue
                w = f.en * f.fr[nd.i]
                if inloop and nd.i in IL.get(f.name, ()): w += 1.0
                if w >= least or few and sites[x] <= few: cand.append((w if dense or not few else w + 0.5 * (sites[x] <= few), x, m, have, f.name[-8:]))
        cand.sort(key=lambda c: -c[0]); take = []
        for c in cand:
            if small[c[1]][2] <= room: room -= small[c[1]][2]; take.append(c)
        if not take: continue
        ed = []; defs = []; ext = []; memb = {}; G = _inline_calls(s)
        for x in sorted({c[1] for c in take}):
            body, decl, k, ex, mem = small[x]; mine = [c for c in take if c[1] == x]
            regs = [r for r in decl if all(r in c[3] for c in mine)]
            regs.sort(key=lambda r: ('fprvcx'.find(r[0]), int(re.sub(r'\D', '', r) or 0)))
            b = CDECL.sub(lambda m: ('\t' + m.group(3).strip() + '\n' if m.group(3) else '') if m.group(2) in regs else m.group(), body)
            b = re.sub(r'(?m)^\s*s\.Hit\(\d+\);[ \t]*\r?\n', '', b)
            if any(y in memb and memb[y] != d for y, d in mem.items()) or any('sub_' + c[1] in mem for c in take): continue
            new = _inline_calls('\n'.join('%s\n%s' % d for d in mem.values())); new[x] = set(re.findall(r'\bf_sub_([0-9A-F]{8})\(ctx', body)); G2 = {y: set(v) for y, v in G.items()}
            for y, v in new.items(): G2.setdefault(y, set()).update(v)
            for c in mine:
                if c[4] in G2: G2[c[4]].add(x)
            if any(_in_a_ring(G2, y) for y in new): continue      # (the call stands in a member the callee has, too: built in, the two would call each other, which GCC refuses for functions that are always inlined)
            G = G2
            memb.update({y: d for y, d in mem.items() if y not in h.by})
            head = 'template <class S>\n[[gnu::always_inline]] static inline void f_sub_%s(PPCContext& __restrict REX_CTX_NAME, uint8_t* base, [[maybe_unused]] S& s%s)' % (x, ''.join(', %s& l_%s' % (decl[r], r) for r in regs))
            defs.append(head + ' {\n' + b.rstrip() + '\n}\n\n'); ext += ex; made += 1
            for w, _, m, _, _ in mine:
                ld = ''.join(t for t in re.findall(r' l_\w+ = ctx\.\w+;| REX_STACK_RANGE\(l_r1\);', m.group('ld')) if not (t.startswith(' l_') and re.match(r' l_(\w+)', t).group(1) in regs) and not (t.startswith(' REX') and 'r1' in regs))
                ed.append((m.start(), m.end(), '{ if (s.Open()) return; %s%sf_sub_%s(ctx, base, s%s);%s if (s.Stopped()) return; }' % (m.group('st'), m.group('fl') or '', x, ''.join(', l_' + r for r in regs), ld))); n += 1
        if not ed: continue
        at = s.index('\nnamespace banjo::hot::n_'); at2 = min(def_span(s, f)[0] for f in h.F)
        new = [t for t in dict.fromkeys(ext) if t not in s]
        if new: ed.append((at + 1, at + 1, '\n'.join(new) + '\n'))
        ed.append((at2, at2, '\n' + ''.join(d[0] + '\n' for d in memb.values()) + ''.join(d[1] + '\n\n' for d in memb.values()) + ''.join(defs)))
        wr(p, edit(s, sorted(ed)))
    print('%s: %d places, %d bodies' % (name, n, made))
def i541c_group_inline_160(root):
    """i541b with 160 statements instead of 100."""
    inline_small(root, 'i541c_group_inline_160', 160, 0.03, 0.25, True)
def i541e_group_inline_true_loops(root):
    """i541c, and a callee counts as looping only where it has a cycle: a jump back to a shared `return 0;` is none (such a callee of 42 instructions was called on every turn of a list walk of the main thread).
    Exact as i541c: the callee's own copy, statement for statement, with its write-backs; the stores in front of the call stay."""
    inline_small(root, 'i541e_group_inline_true_loops', 160, 0.03, 0.25, True, real=True)
def _stub(fp):
    ints = [(i, i + 1) for i in range(0, 18, 2)] + [(18, 30)]
    qs = [(i, i + 1) for i in (range(0, 32, 2) if fp else range(8, 16, 2))]
    size = len(ints) * 16 + len(qs) * 32
    def mem(op): return ''.join('    "\\t%s x%d, x%d, [sp, #%d]\\n"\n' % (op, a, b, 16 * k) for k, (a, b) in enumerate(ints)) + ''.join('    "\\t%s q%d, q%d, [sp, #%d]\\n"\n' % (op, a, b, 16 * len(ints) + 32 * k) for k, (a, b) in enumerate(qs))
    clob = '' if fp else ', ' + ', '.join('"v%d"' % i for i in list(range(8)) + list(range(16, 32)))
    return '''#if defined(__SWITCH__) && defined(__aarch64__)  // batch 9, idea 530: the call behind a promoted site's guards keeps every register
extern "C" [[gnu::used, gnu::noinline]] inline void rex_call_target_kept_c(PPCContext& ctx, uint8_t* base, uint32_t t) { RexCallTarget(ctx, base, t); }
__asm__(
    "\\t.pushsection .text.unlikely.rex_call_target_kept,\\"axG\\",%progbits,rex_call_target_kept,comdat\\n"
    "\\t.balign 16\\n\\t.weak rex_call_target_kept\\n\\t.hidden rex_call_target_kept\\n\\t.type rex_call_target_kept, %function\\n"
    "rex_call_target_kept:\\n\\t.cfi_startproc\\n\\tsub sp, sp, #SIZE\\n\\t.cfi_def_cfa_offset SIZE\\n"
SAVE    "\\t.cfi_offset 30, -OFF\\n\\tmov x0, x27\\n\\tbl rex_call_target_kept_c\\n"
LOAD    "\\tadd sp, sp, #SIZE\\n\\t.cfi_def_cfa_offset 0\\n\\tret\\n\\t.cfi_endproc\\n"
    "\\t.size rex_call_target_kept, .-rex_call_target_kept\\n\\t.popsection\\n");
[[gnu::always_inline]] inline void RexCallTargetKept(uint8_t* base, uint32_t t) {
  register uint8_t* a1 __asm__("x1") = base;
  register uint32_t a2 __asm__("w2") = t;
  __asm__ volatile("bl rex_call_target_kept" : : "r"(a1), "r"(a2) : "x16", "x30", "cc", "memory"CLOB);  // x16: a far branch\'s veneer (port 1541)
}
#undef REX_CALL_INDIRECT_FUNC_AT_COLD
#define REX_CALL_INDIRECT_FUNC_AT_COLD(function, site, x) RexCallTargetKept(base, (uint32_t)(x))
#endif
'''.replace('SAVE', mem('stp')).replace('LOAD', mem('ldp')).replace('SIZE', str(size)).replace('OFF', str(size - (16 * (len(ints) - 1) + 8))).replace('CLOB', clob)
def _i530(root, name, fp):
    p = root + '/app/generated/renut_pch.h'; s = rd(p)
    k = '#define REX_CALL_INDIRECT_FUNC_AT_COLD(function, site, x) RexCallTarget(ctx, base, (uint32_t)(x))\n'
    n = s.count(k); assert n == 1
    wr(p, s.replace(k, k + _stub(fp)))
    print('%s: %d places' % (name, n))
def i530b_cold_call_keeps_integers(root):
    """i530, the float and vector registers as at any call (the stub saves x0 to x18 and the whole of v8 to v15)"""
    _i530(root, 'i530b_cold_call_keeps_integers', False)
_SITE = re.compile(r'REX_CALL_INDIRECT_FUNC_AT\w*\(0x[0-9A-F]+, (\d+), ')
def i600_tail_jump_as_pointer_call(root):
    """a jump through a pointer (`bctr`, the sites numbered from 1000) hands over ctr, xer, r0, r11, r12 and the CR fields as if its target might read them; a call through a
    pointer does not, because no function whose address is taken reads one before it writes it (ideas 91, 124 and 126: checked by the generator, a register one
    of them reads is handed over again). A jump's target is one of the same functions: rex_targets knows no other. So `ctx.X = l_X;` of such a register goes at
    the jumps as well, where l_X is not live behind it (there a function that leaves ctx.X alone has to find it). Exact by that same check."""
    n = 0; C = collections.Counter(); summaries(root)
    for p in HOT(root):
        s = rd(p)
        if not any(int(k) >= 1000 for k in _SITE.findall(s)): continue
        h = Hdr(s); touch(h); live(h); ed = []
        for f in h.F:
            for i, q in enumerate(f.nodes):
                m = _SITE.match(q.t) if q.k == 'S' else None
                if not m or int(m.group(1)) < 1000: continue
                j = q; st = []
                while len(j.pred) == 1 and j.pred[0].k == 'S':
                    j = j.pred[0]; e = f.eff[j.i]
                    if e and e.st: st.append((e.st, j))
                    elif j.t != 'REX_CARD_FLUSH();': break
                j = q; z = q
                while len(j.succ) == 1 and j.succ[0].k == 'S' and (f.eff[j.succ[0].i] and f.eff[j.succ[0].i].ld or 'REX_STACK_RANGE' in j.succ[0].t): j = j.succ[0]; z = j
                for x, nd in st:
                    if re.fullmatch(r'ctr|xer|cr[01567]|r0|r1[12]', x) and not f.LO[z.i] & h.b(x) and not nd.arm: ed.append((nd.a, nd.b, '')); n += 1; C[x] += 1
        if ed: wr(p, edit(s, ed))
    print('i600_tail_jump_as_pointer_call: %d places' % n, dict(C))
def unread(root, X, field):
    """True when no text of the program (plain code, copies, natives, app code) reads the value register X has across a call or on entry: every read has its
    write in front of it in the same straight run; copies to and from a local do not count"""
    cp = re.compile(r'(?:const auto |PPC\w+ )?(?:[slt]_%s|ctx\.%s|%s) = (?:[slt]_%s|ctx\.%s|%s);' % ((X,) * 6))
    rdx = re.compile(r'\bctx\.%s\b' % X); wrx = re.compile(r'\bctx\.%s(?:\.(?:u64|s64|%s))? = ' % (X, field)); cmpx = re.compile(r'compare(?:<\w+>)?\([^;]*, (?:ctx\.|l_|)xer\)')
    plain = glob.glob(root + '/app/generated/renut_recomp.*.cpp')
    if not plain: return False
    cp2 = re.compile(r'REX_LOOP_(?:LOCAL\(\w+, |IN\(|OUT\()ll_%s, ctx\.%s\);' % (X, X))
    for p in plain:
        L = None; t = rd(p)
        for m in rdx.finditer(t):
            a = t.rfind('\n', 0, m.start()) + 1; b = t.find('\n', m.end()); l = t[a:b]
            r = cp2.sub('', cp.sub('', l))
            if X == 'xer': r = cmpx.sub('', r)   # a compare copies the overflow bit, which nothing sets (below)
            if not rdx.search(r) or (wrx.search(r) and len(rdx.findall(r)) == 1): continue
            q = a; ok = False
            for _ in range(60):
                e = q - 1; q = t.rfind('\n', 0, e) + 1; k = t[q:e]
                if wrx.search(k) and not cp.search(k): ok = True; break
                if k.startswith(('loc_', '}', 'DEFINE', 'REX_')) or '(ctx, base)' in k or 'REX_CALL_INDIRECT' in k or 'goto' in k: break
            if not ok: print('  read across a call: %s: %s' % (os.path.basename(p), l.strip()[:120])); return False
        if 'll_' + X in t:
            for l in t.split('\n'):  # a loop's own copy of the register
                if 'll_' + X not in l: continue
                r = cp2.sub('', cmpx.sub('', l.replace('ll_xer)', 'xer)')))
                if re.search(r'\bll_%s\b' % X, re.sub(r'\bll_xer\.ca = ', '', r)): print('  a loop reads it: ' + l.strip()[:120]); return False
        if X == 'xer':
            for m in re.finditer(r'\bxer\.(?:so|ov) = ', t):
                a = t.rfind('\n}', 0, m.start()); b = t.find('\n}', m.start())
                if 'ctx.xer' in t[a:b] or 'compare' in t[m.start():b]: print('  overflow bit used'); return False
    for p in glob.glob(root + '/app/src/**/*', recursive=True):
        if p.endswith(('.h', '.cpp')) and any(X in l and 'skip.' + X not in l and re.search(r'(?:=|\(|return) *(?:\w+(?:\.|->))+%s\b' % X, l) for l in rd(p).split('\n')): print('  app code reads it: ' + p); return False
    for p in EVERY(root):
        s = rd(p)
        if 'l_' + X not in s: continue
        for f in functions(s, True):
            for q in f.nodes:
                if q.k not in 'SCWR' or X not in q.t: continue
                r = re.sub(r'\bPPC\w+ [lt]_\w+(?:, [lt]_\w+)*;', '', cp.sub('', q.t)); r = re.sub(r'\bf_\w+\(ctx, base, s[^()]*\)', '', r)
                if X == 'xer': r = cmpx.sub('', r); r = re.sub(r'\bl_xer\.ca = ', '', r)
                if re.search(r'\b(?:l_|t_|ctx\.)%s\b' % X, r): print('  copy reads it: %s %s' % (p[-10:-2], q.t[:100])); return False
    return True
def i601_unread_register_not_stored(root):
    """ctr and xer: where no text of the whole program reads the value such a register has on entry to a function or after a call (every read has its write
    before it in the same straight run, the rest are copies that hand it on), its hand-over stores and write-backs only feed each other, and go. Exact by the check, which
    runs over the plain code, the copies, the natives and the app's sources each time; a register with one real reader is left alone."""
    X = [x for x, fl in (('ctr', 'u32'), ('xer', 'ca')) if unread(root, x, fl)]; n = 0
    for p in HOT(root):
        s = rd(p); ed = []
        if not any('ctx.%s = ' % x in s for x in X): continue
        for f in functions(s):
            for q in f.nodes:
                m = re.match(r'ctx\.(\w+) = [lt]_\1;$', q.t) if q.k == 'S' else None
                if m and m.group(1) in X: ed.append((q.a, q.b, ';' if q.arm else '')); n += 1
        if ed: wr(p, edit(s, ed))
    print('i601_unread_register_not_stored: %d places' % n, X)
def _pch(root): return root + '/app/generated/renut_pch.h'
def i531_cold_ways_marked(root):
    """the dispatch's miss functions and the call of a promoted chain's last arm (under a tenth of its calls) are marked cold, as the tree's own slow paths are: GCC then
    gives the ways to them no register and no place in the hot run of code. Exact: a mark on a function changes no value."""
    p = _pch(root); s = rd(p); n = 0
    for x in ('PPCFunc* RexTargetFind(', 'PPCFunc* RexSiteFind(', 'void RexCallTargetMiss('):
        a = '[[gnu::noinline]] inline ' + x
        n += s.count(a); s = s.replace(a, '[[gnu::noinline, gnu::cold]] inline ' + x)
    a = '#define REX_CALL_INDIRECT_FUNC_AT_COLD(function, site, x) RexCallTarget(ctx, base, (uint32_t)(x))\n'
    if a in s:
        s = s.replace(a, '[[gnu::noinline, gnu::cold]] inline void RexCallTargetCold(PPCContext& ctx, uint8_t* base, uint32_t t) {\n  rex_target_function_(t, ctx, base)(ctx, base);\n}\n'
                      '#define REX_CALL_INDIRECT_FUNC_AT_COLD(function, site, x) RexCallTargetCold(ctx, base, (uint32_t)(x))\n'); n += 1
    wr(p, s); print('i531_cold_ways_marked: %d places' % n)
def native_switch(root):
    """{address: the name of the state each hand native asks first (On / KOn)}; natives that ask none, or more than one before their first return, are left out"""
    t = rd(root + '/app/src/cpu/hot/banjo_hand_natives.h'); t = re.sub(r'//[^\n]*', '', t); B = {}
    for m in re.finditer(r'\nnamespace n_([0-9A-F]{8}) \{(.*?)\n\}\s*(?=\n)', t, re.S):
        i = m.group(2).find(' Native(')
        if i >= 0: B[m.group(1)] = m.group(2)[i:]
    R = {}
    for x, b in B.items():
        y = x; seen = set()
        while y in B and y not in seen:
            seen.add(y); k = re.match(r' Native\([^{]*\{\s*(?:return n_([0-9A-F]{8})::Native\(ctx, base, s\);|if \(!(?:katamari::)?K?On\((k\w+)\)\))', B[y])
            if not k: break
            if k.group(2): R[x] = k.group(2); break
            y = k.group(1)
    return R
def i534_native_asked_first(root):
    """a hand native asks its state byte and may call Init (once in a run) before it reads its arguments. That call could write the context, so GCC reads every argument again and
    forgets the constants among them: a copy of 64 bytes is built for every size, with a library call and a dozen registers saved around it. Now the site asks the state: on
    (2) goes to the inlined native, which then has no call between the hand-over and its reads; anything else to the same native in a function of its own.
    Exact: one and the same function runs in both cases, with the same arguments."""
    K = native_switch(root); n = 0
    for p in HOT(root):
        s = rd(p)
        if '::banjo::hand::n_' not in s: continue
        ed = []; X = set(); F = functions(s)
        for f in F:
            for m in re.finditer(r'::banjo::hand::n_([0-9A-F]{8})::Native\(ctx, base, s\)', s[f.a:f.b]):
                x = m.group(1)
                if x not in K: continue
                X.add(x); n += 1
                ed.append((f.a + m.start(), f.a + m.end(), '(::banjo::hand::g_state[::banjo::hand::%s] == 2 ? %s : native_off_%s(ctx, base, s))' % (K[x], m.group(), x)))
        if not ed: continue
        a0 = min(def_span(s, f)[0] for f in F)
        ed.append((a0, a0, ''.join('template <class S>\n[[gnu::noinline, gnu::cold]] static bool native_off_%s(PPCContext& __restrict REX_CTX_NAME, uint8_t* base, S& s) { return ::banjo::hand::n_%s::Native(ctx, base, s); }\n\n' % (x, x) for x in sorted(X))))
        wr(p, edit(s, sorted(ed)))
    print('i534_native_asked_first: %d places, %d natives' % (n, len(K)))
rd_ = rd
import re, os, glob
