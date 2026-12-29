# codegen_batch9.py, rule i600b_tail_jump_as_pointer_call (agent P, 2026-12-27): no game address in it; cut from scratch/b10/ideas_P.py by work_P/extract.py.
import collections
import contextlib, io
import glob, re, os, collections, bisect
import hashlib, io, json
import re
import re, os, glob
import re, os, glob, collections
import re, os, sys, glob, collections
import zlib, base64
HOT = lambda root: sorted(glob.glob(root + '/app/generated/hot/n_*.h'))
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
# ---- dead.py
_SITE = re.compile(r'REX_CALL_INDIRECT_FUNC_AT\w*\(0x[0-9A-F]+, (\d+), ')
def i600b_tail_jump_as_pointer_call(root):
    """a jump through a pointer (`bctr`, the sites numbered from 1000) hands over ctr, xer, r0, r11, r12 and the CR fields as if its target might read them; a call through a
    pointer does not, because no function whose address is taken reads one before it writes it (ideas 91, 124 and 126: checked by the generator, a register one
    of them reads is handed over again). A jump's target is one of the same functions: rex_targets knows no other. So `ctx.X = l_X;` of such a register goes at
    the jumps as well, where l_X is not live behind it (there a function that leaves ctx.X alone has to find it). Exact by that same check. r12 stays (2026-12-27): the C++ exception
    funclets (`addi r31,r12,-N` first) take their frame in r12, and the helper that starts them is just such a jump: mtctr r4; mr r12,r5; bctr."""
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
                    if re.fullmatch(r'ctr|xer|cr[01567]|r0|r11', x) and not f.LO[z.i] & h.b(x) and not nd.arm: ed.append((nd.a, nd.b, '')); n += 1; C[x] += 1
        if ed: wr(p, edit(s, ed))
    print('i600b_tail_jump_as_pointer_call: %d places' % n, dict(C))
