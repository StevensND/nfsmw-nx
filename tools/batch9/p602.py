# codegen_batch9.py, rule i602g_unseen_by_the_trees_own_table (agent P, 2026-12-27): no game address in it; cut from scratch/b10/ideas_P.py by work_P/extract.py.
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
    for p in HOT(root):
        s = rd(p)
        if 'l_' + X not in s: continue
        for f in functions(s, True):
            for q in f.nodes:
                if q.k not in 'SCWR' or X not in q.t: continue
                r = re.sub(r'\bPPC\w+ [lt]_\w+(?:, [lt]_\w+)*;', '', cp.sub('', q.t)); r = re.sub(r'\bf_\w+\(ctx, base, s[^()]*\)', '', r)
                if X == 'xer': r = cmpx.sub('', r); r = re.sub(r'\bl_xer\.ca = ', '', r)
                if re.search(r'\b(?:l_|t_|ctx\.)%s\b' % X, r): print('  copy reads it: %s %s' % (p[-10:-2], q.t[:100])); return False
    return True
def reg_bit(x):
    if x == 'ctr': return 1 << 200
    if x == 'xer': return 1 << 201
    m = re.fullmatch(r'(cr|r|f|v)(\d+)', x)
    return 1 << ({'r': 0, 'f': 32, 'v': 64, 'cr': 192}[m.group(1)] + int(m.group(2))) if m else 0
# host functions that read their arguments and nothing else (the tool's own list, game-code idea 132); the other imports count as a call through a pointer
PURE_IMPORTS = set("""KeAcquireSpinLockAtRaisedIrql KeReleaseSpinLockFromRaisedIrql KfAcquireSpinLock KfReleaseSpinLock KeRaiseIrqlToDpcLevel KfLowerIrql KfRaiseIrql RtlEnterCriticalSection RtlTryEnterCriticalSection RtlLeaveCriticalSection KeTlsGetValue KeTlsSetValue KeGetCurrentProcessType RtlCompareMemoryUlong RtlInitAnsiString RtlNtStatusToDosError KeSetEvent NtSetEvent NtClearEvent NtReleaseSemaphore NtAllocateVirtualMemory NtFreeVirtualMemory""".split())
def unseen_stores(s, r, lo, C, reads=None, only=None, unread=()):
    """stores `ctx.X = l_X;` of one header that nobody sees: backwards over the root's body and its members, registers and context fields solved together from nothing (a store counts as a
    read of l_X only where ctx.X is wanted, a load as one of ctx.X only where l_X is, plain arithmetic only where its result is), with `lo` wanted after the root returns"""
    h = Hdr(s); touch(h); full = ALL; ed = []; SH = 260
    root = next((g for g in h.F if g.name.endswith(r)), None)
    if not root or any(e and e.call and e.call[0] == 'm' and e.call[1] == root.name for g in h.F for e in g.eff): return ed
    for g in h.F:
        for e in g.eff:
            if e: h.bs(e.cw); h.bs(e.cr); h.bs(e.rd); h.bs(e.wr); h.bs(e.wp); h.b(e.st or 'ctr'); h.b(e.ld or 'ctr')
        h.bs(g.refs)
    for x in unread: h.b(x)
    def mask(m):
        o = full
        for i, x in enumerate(h.names):
            b = reg_bit(x)
            if b and not m & b: o &= ~(1 << i)
        return o
    ptr = full & ~h.bs(unread); args = h.bs('r1 r2 r3 r4 r5 r6 r7 r8 r9 r10 r13'.split()) | mask(0); reach = []; st = [root]
    while st:
        g = st.pop()
        if g in reach: continue
        reach.append(g)
        for e in g.eff:
            if e and e.call and e.call[0] == 'm' and e.call[1] in h.by: st.append(h.by[e.call[1]])
    order = [g for g in h.order if g in reach]
    for g in order:
        g.T = []; g.ms = {}; g.out = 0; g.in_ = 0
        for i, (q, e) in enumerate(zip(g.nodes, g.eff)):
            if not e: g.T.append(None); continue
            if e.st or e.ld:
                x = h.b(e.st or e.ld)
                g.T.append(('s' if e.st else 'l', x, x << SH, q.arm)); continue
            gn = h.bs(e.cw) | h.bs(e.cr); u = h.bs(e.rd) | h.bs(e.wp); d = h.bs(e.wr) & ~u if not q.arm else 0
            if e.call:
                c = e.call; a = c[1][-8:]; k = mask(int(reads[a], 16)) if c[0] in 'mnt' and a in reads else full
                m = re.match(r'(?:__imp__)?sub_([0-9A-F]{8})\(ctx, base\)', q.t)
                if c[0] == 'm' and c[1] in h.by:
                    c1, z = refs_of(h, e, g)
                    if z is None: return ed                    # (a call this cannot read: the header stays as it is)
                    g.ms[i] = (c1, [((h.b(a[2:]) << SH) if a.startswith('l_') else 0, h.b(x) << SH) for a, x in z], gn | u << SH); g.T.append(None); continue
                elif c[:2] in SUM: gn |= h.bs(SUM[c[:2]]) & k
                elif c[0] == 'n': gn |= k
                elif m and m.group(1) in reads: gn |= mask(int(reads[m.group(1)], 16))
                elif c[0] == 'i' or c[0] == 'r' and re.match(r'__imp__(?!sub_)[A-Z]\w+\(ctx, base\)', q.t): gn |= args if q.t[7:q.t.index('(')] in PURE_IMPORTS else ptr
                else: gn = full
            pure = q.k == 'S' and not q.arm and e.wr and not (e.wp or e.cw or e.cr or e.call) and PURE.match(q.t) and not IMPURE.search(q.t)
            g.T.append(('p' if pure else 'x', gn | u << SH, d << SH, h.bs(e.wr) << SH))
    root.out = mask(lo); ch = True; low = full
    while ch:
        ch = False
        for g in order:
            def tr(i, x):
                m = g.ms.get(i)
                if m:
                    c1, z, gn = m; o = (x & ~low) | gn
                    for a, f in z: o &= ~a
                    for a, f in z:
                        if c1.in_ & f: o |= a
                    return o | (c1.in_ & low)
                t = g.T[i]
                if t is None: return x
                k = t[0]
                if k == 's': return x if not x & t[1] else (x & ~(0 if t[3] else t[1])) | t[2]
                if k == 'l': return x if not x & t[2] else (x & ~(0 if t[3] else t[2])) | t[1]
                if k == 'p' and not x & t[3]: return x
                return (x & ~t[2]) | t[1]
            IN, g.O = solve_bwd(g, tr, g.out)
            if (IN[0] or 0) & ~g.in_: g.in_ |= IN[0]; ch = True
            for i, (c1, z, gn) in g.ms.items():
                x = g.O[i]; o = x & low
                for a, f in z:
                    if not a or x & a: o |= f
                if o & ~c1.out: c1.out |= o; ch = True
    for g in order:
        for i, t in enumerate(g.T):
            if t and t[0] == 's' and not t[3] and not g.O[i] & t[1]:
                x = g.eff[i].st
                if reg_bit(x) and (not only or x in only): q = g.nodes[i]; ed.append((q.a, q.b, '')); C[x] += 1
    return ed
PURE = re.compile(r'^(?:PPC\w+ )?l_\w+(?:\.\w+)? = [^=][^;]*;$|^l_cr\d\.compare(?:<\w+>)?\([^;]*\);$')
IMPURE = re.compile(r'LOAD|STORE|CARD|ctx|base|volatile|asm|CALL|SYNC|\+\+|--|REX_PF|\w+\s*\{')
def lent_as_locals(s):
    """the text with `t_X` read as `l_X` in every function that has no l_X of its own (same length: positions stay)"""
    h = Hdr(s); out = []; at = 0
    for g in sorted(h.F, key=lambda g: g.a):
        b = s[g.a:g.b]
        if ' t_' not in b: continue
        have = set(re.findall(r'\bl_(\w+)', b)) | set(re.findall(r'& l_(\w+)', g.par)); lent = set(re.findall(r'\bPPC\w+ t_(\w+) = ctx', b)) - have
        if lent: out.append(s[at:g.a]); out.append(re.sub(r'\bt_(%s)\b' % '|'.join(sorted(lent)), r'l_\1', b)); at = g.b
    out.append(s[at:]); return ''.join(out)
_LIVE = {}
KEPT = sum(1 << i for i in [1, 2] + list(range(13, 32)) + list(range(46, 64)) + list(range(78, 96)) + list(range(128, 192)) + [194, 195, 196])   # what a callee saves (and r1, r2, r13): never left out, whatever the table says
def liveness(root):
    """(what is read after each function returns, what each reads on entry, the registers no pointer's target reads, '') of this very tree, from tools/reg_liveness.py's
    out/reg_liveness.json; (None, None, None, why) where the file is missing, older than its keys, or made from another run of the code generator"""
    if root in _LIVE: return _LIVE[root]
    p = root + '/out/reg_liveness.json'; q = root + '/app/generated/codegen.stamp'; why = ''; J = {}
    try:
        with io.open(p, encoding='utf-8') as f: J = json.load(f)
    except (OSError, ValueError): why = 'no out/reg_liveness.json that can be read'
    if not why:
        try:
            with io.open(q, 'rb') as f: tree = '%s:%d' % (hashlib.sha256(f.read()).hexdigest()[:20], int(os.fstat(f.fileno()).st_mtime))   # as reg_liveness.py's tree_id
        except OSError: tree = ''
        if not all(k in J for k in ('live_out', 'entry', 'pointer_unread', 'tree', 'cr_ctr', 'xer')): why = 'out/reg_liveness.json has no reads on entry (an older tools/reg_liveness.py)'
        elif not tree or J['tree'] != tree: why = 'out/reg_liveness.json belongs to another tree'
        elif not J['cr_ctr'] or not J['xer']: why = 'out/reg_liveness.json was made without the condition registers, ctr or xer'
    if why: _LIVE[root] = (None, None, None, why); return _LIVE[root]
    un = int(J['pointer_unread'], 16) & ~KEPT
    names = [x for x in ['r%d' % i for i in range(32)] + ['f%d' % i for i in range(32)] + ['v%d' % i for i in range(128)] + ['cr%d' % i for i in range(8)] + ['ctr', 'xer'] if un & reg_bit(x)]
    _LIVE[root] = ({k: int(v, 16) | KEPT for k, v in J['live_out'].items()}, {k: '%x' % (int(v, 16) | KEPT) for k, v in J['entry'].items()}, names, ''); return _LIVE[root]
def i602g_unseen_by_the_trees_own_table(root):
    """i602f by the table of the tree it runs on, no address of any game in it: `ctx.X = l_X;` goes where nothing can see it. Backwards over a copy's body and all its members at once,
    registers and context fields solved together: seen by a call whose callee reads X on entry, a call through a pointer unless no such target reads X, a native that names X (a native that
    runs code nobody sees: all its function reads on entry), a load that is itself read, and what is read after the copy returns; registers lent to a member through a temporary count as
    the caller's. What is read on entry and after a return is tools/reg_liveness.py's, the analysis every hand-over in the copies rests on already. No table, or one of another tree:
    nothing is changed, and the reason is said."""
    n = k = 0; C = collections.Counter(); summaries(root); LA, EN, UN, why = liveness(root)
    if why: print('i602g_unseen_by_the_trees_own_table: 0 places (%s)' % why); return
    for p in HOT(root):
        r = p[-10:-2]
        if r not in LA: continue
        s = rd(p); t = lent_as_locals(s); ed = unseen_stores(t, r, LA[r], C, EN, None, UN)
        if ed: n += len(ed); k += sum(1 for a, b, _ in ed if s[a:b] != t[a:b]); wr(p, edit(s, ed))
    print('i602g_unseen_by_the_trees_own_table: %d places, %d of them lent registers' % (n, k), dict(C.most_common(12)))
