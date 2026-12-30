"""Port 1291 (tools/codegen_batch9.py): i1403, i1410c, i1426, i5312 (takes i1410c's place; needs `all`), i5313 (off)."""
import glob, re, os, collections, bisect, heapq, sys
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
# ==== eff.py
if (TOOLS_ := os.path.dirname(os.path.dirname(os.path.abspath(__file__)))) not in sys.path: sys.path.append(TOOLS_)
from line_reader import _MEN, _XFER, _LHS, _VST, _CMP, _CALL, _ANYCTX, _RO, _OUT, FULL, Eff, effect   # what a statement reads and writes (one reader for all rules)
_R1ST = re.compile(r'^l_r1\.(?:u64|s64) = l_r1\.(?:u64|s64) ([-+]) (-?\d+);$')
class NoGo(Exception): pass
def r1_track(f, d0=0, ctx0=True):
    """l_r1 minus the entry's before each node (None not reached, 'x' unknown)"""
    N_ = f.nodes; D = [None] * len(N_); D[0] = d0; w = [0]
    while w:
        i = w.pop(); n = N_[i]; d = D[i]
        if n.k == 'S' and d != 'x':
            m = _R1ST.match(n.t)
            if m: d += int(m.group(2)) * (1 if m.group(1) == '+' else -1)
            elif re.match(r'l_r1\.\w+ [-+]?= ', n.t): d = 'x'
        for q in n.succ:
            j = q.i
            if D[j] is None: D[j] = d; w.append(j)
            elif D[j] != d and D[j] != 'x': D[j] = 'x'; w.append(j)
    return D
def home_edges(f, kind, IN0=1, strict=True):
    """kind[i]: 'T' behind this node the place may hold something else, 'C' a reader of the place that leaves it, 'W' writes the entry's value back.
    -> (W nodes, edges): the write-backs can go when the same write stands on these edges instead; NoGo when that is no gain or not clear"""
    N_ = f.nodes; IN = [0] * len(N_); OUT = [0] * len(N_); IN[0] = IN0; w = [0]
    while w:
        i = w.pop(); o = {'T': 2, 'W': 1}.get(kind[i], IN[i]); OUT[i] = o
        for q in N_[i].succ:
            if o & ~IN[q.i]: IN[q.i] |= o; w.append(q.i)
    W = [i for i in range(len(N_)) if kind[i] == 'W' and IN[i]]
    if not any(IN[i] & 1 for i in W): raise NoGo
    NC = [True] * len(N_); w = [i for i in range(len(N_)) if kind[i] in ('T', 'C')]
    for i in w: NC[i] = False
    while w:
        i = w.pop()
        for p in N_[i].pred:
            if NC[p.i]: NC[p.i] = False; w.append(p.i)
    MEET = [False] * len(N_); w = list(W)
    for i in w: MEET[i] = True
    while w:
        i = w.pop()
        for p in N_[i].pred:
            if not MEET[p.i] and kind[p.i] not in ('T', 'C', 'W'): MEET[p.i] = True; w.append(p.i)
    edges = []
    for n in N_:
        if not OUT[n.i] & 2: continue
        for q in n.succ:
            if not MEET[q.i]: continue
            if NC[q.i] and not (NC[n.i] and IN[n.i] & 2 and kind[n.i] is None): edges.append((n, q))
            elif not NC[q.i] and strict: raise NoGo
    if not edges and any(IN[i] & 2 for i in W): raise NoGo
    return W, edges
def on_edges(edges, text):
    """edits that put text(q) on the edges"""
    eds = []; done = set()
    for n, q in edges:
        t = text(q)
        if len(n.succ) == 1 and n.k == 'S' and not n.arm: key = ('a', n.i); e = (n.b, n.b, ' ' + t)
        elif len(q.pred) == 1 and q.k in 'SJR' and q.t: key = ('b', q.i); e = (q.a, q.a, '{ ' + t + ' ') if q.arm else (q.a, q.a, t + ' ')
        else: raise NoGo
        if key in done: continue
        done.add(key); eds.append(e)
        if key[0] == 'b' and q.arm: eds.append((q.b, q.b, ' }'))
    return eds
def mark_cold(f):
    """nodes inside an arm the code marks unlikely"""
    c = [False] * len(f.nodes)
    for n in f.nodes:
        if n.k != 'C' or not n.hint: continue
        # the arms: succ[0] starts the first, succ[1] the else arm (when there is one)
        if n.hint == 1 and n.els: a, b = n.succ[1].a, n.z
        elif n.hint == -1: a, b = n.succ[0].a, (n.succ[1].a if n.els else n.z)
        else: continue
        for q in f.nodes[n.i + 1:]:
            if q.a >= b: break
            if q.a >= a: c[q.i] = True
    return c
def r1_home(root, cold):
    n = k = 0
    for p in HOT(root):
        s = rd(p); r = p[-10:-2]
        if 'ctx.r1 = l_r1;' not in s: continue
        F = functions(s); by = {f.name: f for f in F}; f = by.get('sub_' + r)
        if f is None or 'l_r1' in f.par or 'PPCRegister l_r1 = ctx.r1;' not in s[f.a:f.b]: continue
        memo = {}
        def writes(g):
            """an inlined member may leave another ctx.r1 (a hand-over of its own frame)"""
            if g in memo: return memo[g]
            memo[g] = True
            h = by.get(g)
            if h is None: return True
            if '&' not in h.par.split(' s', 1)[-1].split('rex_card_run')[0].replace('S& s', ''): memo[g] = False; return False
            t = s[h.a:h.b]; memo[g] = 'ctx.r1 = ' in t or 'ctx.r1.' in t or any(writes(x) for x in set(re.findall(r'\bf_(sub_[0-9A-F]{8})\(', t)))
            return memo[g]
        D = r1_track(f); kind = [None] * len(f.nodes); bad = False; seen = False
        for x in f.nodes:
            if D[x.i] is None or x.k not in 'SCWR' or not x.t: continue
            if x.t == 'PPCRegister l_r1 = ctx.r1;': seen = True; continue
            e = effect(x.t)
            if x.t == 'l_r1 = ctx.r1;': kind[x.i] = 'C'
            elif x.t == 'ctx.r1 = l_r1;': kind[x.i] = 'W' if D[x.i] == 0 else 'T'
            elif re.search(r'ctx\.r1\b', x.t): bad = True
            elif e.call:
                c = e.call
                if c[0] == 'm': kind[x.i] = 'T' if writes(c[1]) else 'C'
                elif c[0] == '?': bad = True
                else: kind[x.i] = 'C'
        if bad or not seen: continue
        # a store in front of a call at the entry's own r1 is the call's (a tail call): it is a reader's business and stays right either way
        try:
            W, E = home_edges(f, kind)
            if any(D[q.i] in (None, 'x') for _, q in E): raise NoGo
            if cold:
                c = mark_cold(f)
                if not all(c[a.i] for a, _ in E): raise NoGo
            eds = on_edges(E, lambda q: 'ctx.r1.u64 = l_r1.u64 + %d;' % -D[q.i])
        except NoGo: continue
        eds += [(f.nodes[i].a, f.nodes[i].b, '') for i in W]; wr(p, edit(s, eds)); n += len(W); k += len(E)
    return n, k
def i1403_r1_stays_home(root):
    """A root's exit stores l_r1 into ctx.r1. The frame's -N at the entry and +N at the exit cancel, so on every way that handed no lowered r1
    to a call ctx.r1 still holds that value: the store goes, and stands right behind the last call instead."""
    print('i1403_r1_stays_home: %d exits, %d stores behind calls' % r1_home(root, False))
_LRW = re.compile(r'REX_LR_WRITE(?:_SAME)?\(([\w.]+)\);|ctx\.lr = [^;\n]+;')
_LRFN = re.compile(r'^(?:DEFINE_REX_FUNC|REX_\w*FUNC\w*|[\w ]*\bvoid)\(?.*?sub_([0-9A-F]{8})[^\n]*\{\s*$', re.M)
def lr_writers(root):
    """(functions whose every write of ctx.lr is the word their entry saved at -8(r1), the others that write it, writes no function's text holds)"""
    good = set(); odd = set(); out = 0
    for p in sorted(glob.glob(root + '/app/generated/renut_recomp.*.cpp')):
        s = rd(p); H = [(m.group(1), m.end()) for m in _LRFN.finditer(s)]; B = [b for _, b in H]; k = 0; seen = {}
        for m in _LRW.finditer(s):
            a = s.rfind('\n', 0, m.start()) + 1
            if s[a:m.start()].lstrip()[:2] == '//': continue
            while k < len(B) and B[k] <= m.start(): k += 1
            if not k: out += 1; continue
            f, b = H[k - 1]; r = m.group(1); ok = False
            if r in ('r12', 'ctx.r12'):
                q = s.rfind('r12.u64 = ', b, m.start())
                ok = q > 0 and re.match(r'r12\.u64 = REX_LOAD_D_U32(?:_R)?\((?:r1l|l_r1|ctx\.r1)\.u32, -8\);', s[q:q + 70]) is not None
                if ok and f not in seen: seen[f] = re.search(r'REX_LR_READ\((?:ctx\.)?r12\);\s*(?://[^\n]*\s*)*REX_DEAD_LR_SAVE\(REX_STORE_D_U32\((?:r1l|l_r1|ctx\.r1)\.u32, -8, (?:ctx\.)?r12\.u32\)\)', s[b:b + 6000]) is not None
                ok = ok and seen[f]
            (good if ok else odd).add(f)
    return good - odd, odd, out
def lr_set_by_hand(root):
    """Hand-written code of the game (natives, hooks) that leaves another word in ctx.lr than it found there: a line `ctx.lr = x` where x is neither ctx.lr itself nor a name that got it from there."""
    for d, _, fs in os.walk(root + '/app/src'):
        for f in fs:
            if not f.endswith(('.h', '.cpp', '.inc')): continue
            s = open(os.path.join(d, f), encoding='utf-8', errors='replace').read()
            if not re.search(r'\bctx(?:\.|->)lr\s*=[^=]', s): continue
            s = re.sub(r'//[^\n]*', '', s)
            for m in re.finditer(r'\bctx(?:\.|->)lr\s*=(?!=)\s*([^;]*);', s):
                x = re.sub(r'\b(?:u?int(?:32|64)_t|u32|u64|static_cast|bswap32)\b|[()<>\s]', '', m.group(1))
                if x in ('ctx.lr', 'ctx->lr'): continue
                if re.fullmatch(r'\w+', x) and re.search(r'\b%s\s*(?:=|\{)[^;]*\bctx(?:\.|->)lr\b' % x, s): continue
                print('  %s: ctx.lr = %s: the link register may change, every exit keeps its write-back' % (f, m.group(1).strip()[:60])); return True
    return False
def lr_never(root):
    good, odd, out = lr_writers(root); n = 0
    if lr_set_by_hand(root): return 0, len(good), len(odd)
    # the others must be rare corners (shared ends of functions, unwinding, long jumps): they store a word that was read from ctx.lr as well, to another place
    if out or len(odd) * 20 > len(good): return 0, len(good), len(odd)
    for p in HOT(root):
        s = rd(p)
        if 'REX_LR_WRITE(r12);' not in s: continue
        E = []
        for f in functions(s):
            if f.name[-8:] not in good: continue
            for x in f.nodes:
                if x.t == 'REX_LR_WRITE(r12);': E.append((x.a, x.b, 'REX_LR_WRITE_SAME(r12);'))
        if E: wr(p, edit(s, E)); n += len(E)
    return n, len(good), len(odd)
def i1426_lr_never_changes(root):
    """No call of the tree sets ctx.lr (the 360's bl does; nothing reads it here). Whole program: every function that writes it writes the word it read from it at its own entry
    and kept at -8(r1), so by induction over the calls, those through pointers too, it never changes, and an exit's write-back (ldur, rev, str) stores what is there. The few writers of
    another form (shared ends of functions, unwinding, long jumps) keep theirs. The frame's own copy of it stays. The tree's REX_LR_WRITE_SAME_CHECK build tests each such write as it runs."""
    print('i1426_lr_never_changes: %d exits; %d functions put their own word back, %d write it otherwise' % lr_never(root))
_NAT = {}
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
_RN = ['r0'] + ['r%d' % i for i in range(3, 13)] + ['f%d' % i for i in range(14)] + ['v%d' % i for i in range(14)] + ['ctr', 'xer', 'cr0', 'cr1', 'cr5', 'cr6', 'cr7']
_RB = {x: 1 << i for i, x in enumerate(_RN)}
def _rm(*a): return sum(_RB[x] for x in a)
R_ALL = (1 << len(_RN)) - 1
R_RES = _rm('r3', 'r4', 'f1', 'f2', 'f3', 'f4', 'v1', 'v2', 'v3', 'v4')      # what a caller through a pointer, or a host caller, may read as a result
_LTOK = re.compile(r'\b(?:ctx\.|ll?_)(\w+)((?:\.\w+)?(?:\[[^\]]*\])?)( = (?!=)|(?<=\.compare)[<(])?|\b(?:__imp__|inl_)?sub_([0-9A-F]{8})\)?\(ctx|(REX_CALL_INDIRECT)|\b(\w+)\(ctx(?=[,)])|\bgoto (loc_\w+)|\b(return)\b')
_VDEF = re.compile(r'simde_mm_store\w*\((?:\(simde__m128i\*\)|\(float\*\))?$')
R_IND = R_ALL & ~_rm('r0', 'ctr', 'xer', 'cr0', 'cr1', 'cr5', 'cr6', 'cr7')      # what a target reached through a pointer may read (the convention; checked by base/tools/reg_liveness.py, ideas 91 and 126)
R_LEFT = _rm(*(['r%d' % i for i in range(4, 11)] + ['f%d' % i for i in range(2, 14)] + ['v%d' % i for i in range(2, 14)]))      # what a call may leave garbage in (not its results)
R_HOST = _rm(*(['r%d' % i for i in range(3, 11)] + ['f%d' % i for i in range(1, 9)] + ['v%d' % i for i in range(1, 5)]))   # arguments a host function may take
_HOME = re.compile(r'^\tREX_STORE_D_U64\((?:r1l|ctx\.r1)\.u32, \d+, ctx\.r(\d+)\.u64\);$')
class _LF: __slots__ = ('w', 'w0', 't0', 't', 'uh', 'uc', 'lh', 'lc', 'name', 'n', 'succ', 'pred', 'calls', 'ue', 'lo', 'A', 'T')
_SAVE = re.compile(r'^\s*const auto s_(\w+) = ctx\.\1; ctx\.\1 = \1;$'); _REST = re.compile(r'^\s*ctx\.(\w+) = s_\1;$')
_BACK = re.compile(r'^\s*(\w+) = ctx\.\1;$'); _LL = re.compile(r'(?<![\w.>])(r(?:0|[3-9]|1[012])|f(?:\d|1[0-3])|v(?:\d|1[0-3])|ctr|xer|cr[01567])\b((?:\.\w+)?(?:\[[^\]]*\])?)( = (?!=)|(?<=\.compare)[<(])?')
def _llocal(l):
    """the same for the locals of the function (bits 48 and up)"""
    if 'REX_INTERLOCKED_' in l and _ILK.match(l):
        t, d = _ilock(l); u = 0
        for q in _LL.finditer(t): u |= _RB[q.group(1)] << 48
        return u, (0 if re.search(r'\((?:ctx\.|ll?_)', l) else d << 48)
    u = d = 0; q_ = '?' in l or l.lstrip()[:2] == 'if' or 'else' in l or l[:2] == '\t\t'
    for m in _LL.finditer(l):
        b = _RB[m.group(1)] << 48
        if (m.group(3) and m.group(2) in ('.u64', '.s64', '.f64', '.compare', '')) or (m.group(1)[0] == 'v' and _VDEF.search(l, 0, m.start())) or l[m.start() - 9:m.start()] in ('REX_FABS(', 'REX_FNEG(', 'ACK_FWD4('):
            if not q_:
                for q in _LL.finditer(l, m.end()): u |= (_RB[q.group(1)] << 48) & ~d
                d |= b
            continue
        if not d & b: u |= b
    return u, d
_WR = re.compile(r'\b(?:ctx\.|ll?_)(\w+)(?:\.\w+)?(?:\[[^\]]*\])? (?:[-+*/&|^]|<<|>>)?= (?!=)|\bctx\.(\w+)\.compare|REX_LEAF_STORE\(\w+, (\w+)\)|simde_mm_store\w*\((?:\(\w+\*\))?(?:ctx\.|ll?_)(\w+)|REX_[A-Z0-9_]+\((?:ctx\.|ll?_)(\w+),')
def _lwrites(l):
    w = 0
    if 'REX_INTERLOCKED_ADD(' in l and _ILK.match(l): w = _ilock(l)[1]
    for m in _WR.finditer(l): w |= _RB.get(m.group(m.lastindex), 0)
    return w
_SCOPE = {'}', '\t{', '\t}'}
_ILK = re.compile(r'^\s*REX_INTERLOCKED_(ADD|SET)\((?:ctx\.|ll?_)?(\w+), (?:(?:ctx\.|ll?_)?(\w+), )?(.*)$')
def _ilock(l):
    """REX_INTERLOCKED_ADD(T, S, RES, EA, K, CARD) and _SET(T, RES, EA, V, CARD): what they read, what they write whole"""
    m = _ILK.match(l); w = {m.group(2)} | ({m.group(3)} if m.group(1) == 'ADD' else set())
    return m.group(4), sum(_RB.get(x, 0) for x in w)
_SELF = re.compile(r'^\s*((?:ctx\.|ll?_)?\w+\.u64) = \1;$')
_WRAP = re.compile(r'\bREX_(?!INL|TINY|MUSTTAIL|CARD_FLUSH|R1_|PROMOTED)\w+\((?:[^()]|\([^()]*\))*$')
_LOOPM = re.compile(r'\bREX_(?:LOOP_(?:LOCAL|IN|OUT)|LEAF_(?:LOCAL|STORE|DEAD_[A-Z]))\([^;]*?\);')
def _rside(l, i):
    r = 0
    for q in _LTOK.finditer(l, i):
        if q.group(1): r |= _RB.get(q.group(1), 0)
    return r
def _lline(l):
    """one line: [reads, sure writes, calls ((callee, read after it in the line), ...), targets, returns, falls through]"""
    st = l.lstrip(); cond = st[:2] == 'if' or 'else' in l or l[:2] == '\t\t'; q_ = '?' in l or cond
    if 'REX_INTERLOCKED_' in l and _ILK.match(l):
        t, d = _ilock(l); b = l[:l.index('(')+1]; u = _rside(t, 0)
        if not re.search(r'\((?:ctx\.|ll?_)', l): d = 0
        return u, d, (), (), False, True, True
    u = d = 0; calls = []; go = []; ret = False; prom = 'REX_PROMOTED_IS' in l
    if 'REX_L' in l: l = _LOOPM.sub('', l)
    for m in _LTOK.finditer(l):
        if m.group(1):
            b = _RB.get(m.group(1), 0)
            if not b: continue
            if (m.group(3) and m.group(2) in ('.u64', '.s64', '.f64', '.compare', '')) or (m.group(1)[0] == 'v' and _VDEF.search(l, 0, m.start())) or l[m.start() - 9:m.start()] in ('REX_FABS(', 'REX_FNEG(', 'ACK_FWD4('):
                if not q_ or (not cond and not l[:m.start()].strip(' \t{()*_abcdefghijklmnopqrstuvwxyz0123456789') ):
                    u |= _rside(l, m.end()) & ~d; d |= b
                continue
            if not d & b: u |= b
        elif m.group(6) and m.group(6)[:6] in ('__save', '__rest'): u |= _rm('r11', 'r12') & ~d
        elif m.group(4) or m.group(5) or (m.group(6) and m.group(6) not in ('ppc_trap',)):
            if _WRAP.search(l, 0, m.start()): cond = True      # a macro that may leave the call out
            calls.append(('*' if m.group(5) else m.group(4) or '?', 0 if prom else _rside(l, m.end()), l[m.start():m.start() + 4] == 'sub_', 0))
        elif m.group(6): u |= _RB['r3'] | _RB['r4']
        elif m.group(7): go.append(m.group(7))
        elif m.group(8): ret = True
    return u, d, tuple(calls), tuple(go), ret, cond or not (go or ret), not cond
class Live:
    """ue[f]: registers f may read before it writes them; lo[f]: registers somebody may read after f returns"""
    def __init__(h, root, homes=False, left=False, nats=False):
        h.left = left; h.nats = nats
        cache = {}; wc = {}; F = h.F = {}
        for p in sorted(glob.glob(root + '/app/generated/renut_recomp.*.cpp')):
            L_ = open(p, encoding='utf-8').read().split('\n'); cur = None; k_ = -1; again = False
            while k_ + 1 < len(L_):
                k_ += 1; l = L_[k_]
                if not (again or 'ctx' in l or 'l_' in l or 'loc_' in l or 'return' in l or 'REX_CALL_I' in l or l in _SCOPE or l[:3] == 'DEF') or l[1:3] == '//': continue
                if l[:16] == 'DEFINE_REX_FUNC(':
                    nm = l[20:28]; cur = None
                    if l[16:20] == 'sub_' and nm not in F: cur = F[nm] = _LF(); cur.name = nm; cur.w0 = 0; cur.n = N_ = []; lab = {}; hid = 0; plain = False; k0 = k_
                    continue
                if cur is None: continue
                if '  // ' in l: l = l[:l.index('  // ')]
                if l == '}': h.close(cur, lab); cur = None; again = False; continue
                if l == '\t{': plain = True; continue
                if l == '\t}': plain = False; continue
                if plain and l[:2] == '\t\t': l = l[1:]
                if 's_' in l:
                    q = _SAVE.match(l)
                    if q:
                        if not again:
                            for y in L_[k0:k0 + 4000]:
                                if y == '}': break
                                cur.w0 |= _lwrites(y)
                            again = True; k_ = k0; N_.clear(); lab = {}; hid = 0; plain = False; continue      # its locals matter: once more with them
                        hid |= _RB.get(q.group(1), 0); continue
                    q = _REST.match(l)
                    if q: hid &= ~_RB.get(q.group(1), 0); continue
                if h.left and not again: cur.w0 |= wc.get(l) if l in wc else wc.setdefault(l, _lwrites(l))
                if hid and _BACK.match(l): continue
                if '.u64 = ' in l and _SELF.match(l): continue      # mr rN,rN
                if l[:4] == 'loc_': lab[l[:12]] = len(N_); continue
                e = cache.get(l)
                if e is None: e = cache[l] = _lline(l)
                if homes and e[0] and _HOME.match(l): e = (e[0], 0, 'home', (), False, True, True)
                if hid: e = (e[0] & ~hid, e[1] & ~hid, tuple((c, a, y, hid) for c, a, y, _ in e[2])) + e[3:]
                if again and l[:4] != '\tPPC':
                    u, d = _llocal(l)
                    if u or d: e = (e[0] | u, e[1] | d) + e[2:]
                if e[0] or e[1] or e[2] or e[3] or e[4]: N_.append(e)
        h.copies = set(re.findall(r'n_([0-9A-F]{8})\.h', ' '.join(glob.glob(root + '/app/generated/hot/n_*.h'))))
        for q in ('localized.txt', 'localized_bulk.txt'):
            q = root + '/app/src/cpu/hot/' + q
            if os.path.exists(q): h.copies |= set(re.findall(r'\b(8[0-9A-F]{7})\b', rd(q)))
        h.nt = {}; everything = 0
        T_ = native_touch(root)
        for v in T_.values(): everything |= sum(_RB.get(x, 0) for x in v or ())
        for a, v in T_.items(): h.nt[a] = R_HOST | everything if v is None else sum(_RB.get(x, 0) for x in v)
        h.solve_w()
        h.solve_ue(); h.solve_lo()
    def close(h, f, lab):
        N_ = f.n; k = len(N_); f.succ = S = []; f.calls = []
        homes = sum(e[2] == 'home' for e in N_)
        for i, e in enumerate(N_):
            if e[2] == 'home': N_[i] = e = (0 if homes >= 3 else e[0], 0, (), (), False, True, True)
            t = [lab.get(x, k) for x in e[3]]
            if e[5]: t.append(i + 1)
            S.append(tuple(t) if t != [i + 1] else None)
            for c in e[2]: f.calls.append((i,) + c)
    def solve_w(h):
        """f.w: what f may write (own statements and callees; anything behind a pointer or a hook)"""
        F = h.F; up = collections.defaultdict(set)
        for f in F.values():
            f.w = f.w0 if h.left else 0
            if not h.left: continue
            for i, c, a, hk, hd in f.calls:
                if c in F and not (hk and c not in h.copies): up[c].add(f.name)
                else: f.w |= R_LEFT
        work = collections.deque(sorted(F)) if h.left else (); inq = set(work)
        while work:
            x = work.popleft(); inq.discard(x); w = F[x].w
            for y in up.get(x, ()):
                if w & ~F[y].w:
                    F[y].w |= w
                    if y not in inq: inq.add(y); work.append(y)
    def callee(h, c, hook):
        """(registers the callee's own instructions read, registers it takes or hands on as arguments, what it may leave garbage in, what it surely writes)"""
        lf = R_LEFT if h.left else 0
        if c == '*': return 0, h.uind, lf, 0
        if c == '?': return 0, R_HOST, lf, 0
        g = h.F.get(c)
        if g is None: return R_ALL, 0, 0, 0
        if hook and c not in h.copies: return g.uh, g.uc | R_HOST, lf, 0
        return g.uh | (h.nt.get(c, 0) & ~g.t0 if h.nats else 0), g.uc, g.w & lf, R_ALL & ~g.t
    def back(h, f, ex):
        """live-in, in five fields: read by an instruction (0) with the locals (48), not surely written up to an exit (128), an argument of a later
        call (192: ends at a call that leaves garbage there), the same up to an exit (256)"""
        N_ = f.n; k = len(N_); S = f.succ; L = [0] * (k + 1); L[k] = ex; D = [~(e[1] | e[1] << 128 | (e[1] & R_ALL) << 192 | (e[1] & R_ALL) << 256) for e in N_]; U = [e[0] for e in N_]
        at = {}
        for x in f.calls: at.setdefault(x[0], []).append(x)
        for i, X in at.items():
            e = N_[i]; one = len(X) == 1 and e[6]; md = lf = R_ALL; u = c_ = 0
            for _, c, a, hk, hd in X:
                p, q, l, m = h.callee(c, hk); u |= (p & ~hd) | a & ~hd; c_ |= q & ~hd; md &= m & ~hd; lf &= l & ~hd
            if not one: md = 0
            if not e[6]: lf = 0
            U[i] = e[0] | u | c_ << 192; d = (e[1] & R_ALL) | md; g = d | lf
            D[i] = ~((e[1] | md) | d << 128 | g << 192 | g << 256)
        ch = True; loops = False
        while ch:
            ch = False
            for i in range(k - 1, -1, -1):
                s = S[i]
                if s is None: o = L[i + 1]
                else:
                    o = ex if N_[i][4] else 0
                    for t in s:
                        o |= L[t]
                        if t <= i: loops = True
                x = U[i] | (o & D[i])
                if x != L[i]: L[i] = x; ch = True
            if not loops: break
        return L
    def solve_ue(h):
        F = h.F; up = collections.defaultdict(set); h.uind = 0; EX = R_ALL << 128
        for f in F.values():
            f.uh = f.uc = f.ue = f.t = f.t0 = 0
            for i, c, a, hk, hd in f.calls: up[c].add(f.name)
        work = collections.deque(sorted(F)); inq = set(work)
        while work:
            x = work.popleft(); inq.discard(x); f = F[x]; v = h.back(f, EX)[0]; u = v & R_ALL; t = v >> 128 & R_ALL; c = v >> 192 & R_ALL
            if u != f.uh or t != f.t or c != f.uc:
                f.uh = u; f.t = t; f.uc = c; f.ue = u | c
                for y in up.get(x, ()):
                    if y not in inq: inq.add(y); work.append(y)
                if f.ue & R_IND & ~h.uind:
                    h.uind |= f.ue & R_IND
                    for y in up.get('*', ()):
                        if y not in inq: inq.add(y); work.append(y)
    def solve_lo(h):
        F = h.F; h.sites = collections.defaultdict(list); EX = R_ALL << 128 | R_ALL << 256
        for f in F.values():
            f.lo = f.lh = R_RES; f.lc = 0
            if not f.calls: continue
            L = h.back(f, EX)
            for i, c, a, hk, hd in f.calls:
                if c not in F: continue
                e = f.n[i]; s = f.succ[i]; o = EX if e[4] else 0
                for q in ((i + 1,) if s is None else s): o |= L[q]
                g = h.callee(c, hk)[2]
                h.sites[c].append((f.name, (o & R_ALL & ~hd) | a | (o >> 48 & hd), (o >> 128) & R_ALL & ~hd, (o >> 192) & R_ALL & ~hd & ~g, (o >> 256) & R_ALL & ~hd & ~g))
        down = collections.defaultdict(set)
        for c, L in h.sites.items():
            for x in L: down[x[0]].add(c)
        work = collections.deque(sorted(F)); inq = set(work)
        while work:
            x = work.popleft(); inq.discard(x); f = F[x]; lh = f.lh; lc = f.lc
            for g, o, t, c, u in h.sites.get(x, ()): lh |= o | (F[g].lh & t); lc |= c | (F[g].lc & u)
            if lh != f.lh or lc != f.lc:
                f.lh = lh; f.lc = lc; f.lo = lh | lc
                for y in down.get(x, ()):
                    if y not in inq: inq.add(y); work.append(y)
_CPL = re.compile(r'^(?:PPC\w+ )?([lt]_\w+) = ctx\.(\w+);$'); _CPS = re.compile(r'^ctx\.(\w+) = ([lt]_\w+);$')
_ASG = re.compile(r'^(?:PPC\w+ )?([lt]_\w+)(?:\.(?:u64|s64|f64))? = (?!=)'); _VARS = re.compile(r'\b([lt]_\w+)')
_PAR = re.compile(r'(?:const )?(\w+)& (\w+)')
class Dead:
    def __init__(h, root, L):
        h.L = L; h.names = {}; h.root = root
        t = ''.join(rd(p) for p in sorted(glob.glob(root + '/app/src/cpu/hot/*.h') + glob.glob(root + '/app/src/cpu/hot/sdk/*.h')))
        h.nat = 0
        for x in set(re.findall(r'\bctx\.(\w+)', t)): h.nat |= _RB.get(x, 0)
    def b(h, x):
        k = h.names.get(x)
        if k is None: k = h.names[x] = 1 << (64 + len(h.names))
        return k
    def fields(h, xs): return sum(_RB.get(x, 0) for x in set(xs))
    def node(h, x):
        """(kind, use, def): kind 'c' = needed only where def is live after it"""
        t = x.t
        if x.k in 'EXLPJ' or not t: return ('p', 0, 0)
        m = _CPL.match(t)
        if m: return ('c', _RB.get(m.group(2), 0), h.b(m.group(1)))
        m = _CPS.match(t)
        if m: return ('c', h.b(m.group(2)), _RB.get(m.group(1), 0)) if m.group(1) in _RB else ('p', h.b(m.group(2)), 0)
        e = effect(t); u = 0
        for y in _VARS.findall(t): u |= h.b(y)
        c = e.call
        if c:
            L = h.L; d = 0
            u |= h.fields(e.cr) | h.fields(e.cw)
            if c[0] == 'r':
                g = L.F.get(c[1][-8:])
                if g is None: u |= R_ALL
                else:
                    cp = c[1][-8:] in L.copies; u |= g.ue | (0 if cp else R_HOST); d = R_ALL & ~g.t if cp else 0
            elif c[0] == 't':
                g = L.F.get(c[1][-8:]); u |= g.ue if g else R_ALL; d = R_ALL & ~g.t if g else 0
            elif c[0] == 'i': u |= L.uind
            elif c[0] == 'n': u |= h.nat | R_HOST | (L.F[c[1][-8:]].ue if c[1][-8:] in L.F else R_ALL)
            else: u |= R_ALL
            return ('p', u, d & ~u)
        u |= h.fields(e.cr) | h.fields(e.cw)
        m = _ASG.match(t)
        if m and not (e.cw or e.wp) and x.k == 'S':
            v = h.b(m.group(1)); r = 0
            for y in _VARS.findall(t, m.end()): r |= h.b(y)
            return ('c', r | h.fields(e.cr), v)
        return ('p', u, 0)
    def run(h, F, root):
        """F: the f_ functions of a header; sets n.z2 = live after, for the statements"""
        by = {f.name: f for f in F}; h.by = by
        for f in F:
            f.ex = 0; f.lin = 0; f.N = []; f.ms = {}; f.LI = f.LO = None; f.bad = False
            f.par_ = [m.group(2) for m in _PAR.finditer(f.par) if m.group(1) not in ('PPCContext', 'Site', 'State') and m.group(2) not in ('ctx', 's')]
            for x in f.nodes:
                k = h.node(x) if not ('f_' in x.t and effect(x.t).call and effect(x.t).call[0] == 'm') else None
                if k is None:
                    c = effect(x.t).call; g = by.get(c[1])
                    if g is None: k = ('p', -1, 0)
                    else: f.ms[x.i] = (g, c[2]); k = ('m', 0, 0)
                f.N.append(k)
        if root not in by: return False
        r = by[root]; r.ex = h.L.F[root[-8:]].lo if root[-8:] in h.L.F else R_ALL
        work = [r]
        while work:
            f = work.pop(); ch = True; N_ = f.nodes; k = len(N_)
            if f.LI is None: f.LI = [0] * k; f.LO = [0] * k
            loops = False
            while ch:
                ch = False
                for i in range(k - 1, -1, -1):
                    x = N_[i]
                    if x.k == 'X': li = lo = f.ex
                    else:
                        lo = 0
                        for q in x.succ:
                            lo |= f.LI[q.i]
                            if q.i <= i: loops = True
                        kd, u, d = f.N[i]
                        if kd == 'c': li = (lo & ~d) | (u if lo & d else 0)
                        elif kd == 'p': li = (lo & ~d) | (u if u >= 0 else R_ALL)
                        else:
                            g, args = f.ms[i]; P = g.par_; ref = 0; e2 = lo & R_ALL
                            for a, p in zip(args, P):
                                a = a.split('.')[0]
                                if a[:2] not in ('l_', 't_'): continue
                                ref |= h.b(a)
                                if lo & h.b(a): e2 |= h.b(p)
                            if e2 & ~g.ex:
                                g.ex |= e2
                                if g not in work: work.append(g)
                                if f not in work: work.insert(0, f)
                            li = (lo & ~ref & ~R_ALL) | (g.lin & R_ALL)
                            for a, p in zip(args, P):
                                a = a.split('.')[0]
                                if a[:2] in ('l_', 't_') and g.lin & h.b(p): li |= h.b(a)
                            if len(args) != len(P): li |= R_ALL | ref; f.bad = True
                    f.LO[i] |= lo
                    if li & ~f.LI[i]: f.LI[i] |= li; ch = True
                if not loops: break
            v = f.LI[0]
            if v & ~f.lin:
                f.lin |= v
                for g in F:
                    if any(m[0] is f for m in g.ms.values()) and g not in work: work.append(g)
        return True
def drop_stores(E):
    n = 0
    for p, d in E.items():
        s = rd(p); wr(p, edit(s, [(a, b + (s[b:b + 1] == ' '), '') for a, b in d.items()])); n += len(d)
    return n
_PL = 1024; _LOW = (1 << _PL) - 1
class Dead2(Dead):
    exact = False
    def b(h, x):
        k = h.names.get(x)
        if k is None: k = h.names[x] = 1 << (64 + len(h.names)); assert len(h.names) < _PL - 70
        return k
    def node(h, x):
        """(kind, use, conventional use, def, left): left = the context's fields a call may leave garbage in"""
        t = x.t
        if x.k in 'EXLPJ' or not t: return ('p', 0, 0, 0, 0)
        m = _CPL.match(t)
        if m: return ('c', _RB.get(m.group(2), 0), 0, h.b(m.group(1)), 0)
        m = _CPS.match(t)
        if m: return ('c', h.b(m.group(2)), 0, _RB.get(m.group(1), 0), 0) if m.group(1) in _RB else ('p', h.b(m.group(2)), 0, 0, 0)
        e = effect(t); u = 0
        for y in _VARS.findall(t): u |= h.b(y)
        c = e.call
        if c:
            L = h.L; u |= h.fields(e.cr) | h.fields(e.cw); v = d = l = 0
            if c[0] in 'rt':
                a = c[1][-8:]
                p, v, l, d = L.callee(a, c[0] == 'r'); u |= p
            elif c[0] == 'i': p, v, l, d = L.callee('*', False)
            elif c[0] == 'n':
                a = c[1][-8:]; g = L.F.get(a); t_ = native_touch(h.root).get(a) if h.exact else None
                if g is None: u |= R_ALL
                elif t_ is None: u |= h.nat | R_HOST | g.ue
                else: u |= g.uh; v = g.uc      # a native reads what its original reads (checked: what else it names are results it writes)
            else: u |= R_ALL
            return ('p', u, v, d & ~u, l)
        u |= h.fields(e.cr) | h.fields(e.cw)
        m = _ASG.match(t)
        if m and not (e.cw or e.wp) and x.k == 'S':
            r = 0
            for y in _VARS.findall(t, m.end()): r |= h.b(y)
            return ('c', r | h.fields(e.cr), 0, h.b(m.group(1)), 0)
        return ('p', u, 0, 0, 0)
    def run(h, F, root):
        by = {f.name: f for f in F}
        for f in F:
            f.ex = 0; f.lin = 0; f.N = []; f.ms = {}; f.LI = f.LO = None; f.bad = False
            f.par_ = [m.group(2) for m in _PAR.finditer(f.par) if m.group(1) not in ('PPCContext', 'Site', 'State') and m.group(2) not in ('ctx', 's')]
        for f in F:
            for x in f.nodes:
                k = None; c = effect(x.t).call if 'f_' in x.t else None
                if c and c[0] == 'm':
                    g = by.get(c[1])
                    if g is None: k = ('p', _LOW, 0, 0, 0)
                    else: f.ms[x.i] = (g, c[2]); k = ('m', 0, 0, 0, 0)
                    if g is not None and len(c[2]) != len(g.par_): f.bad = True
                f.N.append(k or h.node(x))
        if root not in by: return False
        r = by[root]; a = root[-8:]; g = h.L.F.get(a); r.ex = (g.lh | g.lc << _PL) if g else R_ALL; work = [r]; H = h.b
        while work:
            f = work.pop(); ch = True; N_ = f.nodes; k = len(N_); loops = False
            if f.LI is None: f.LI = [0] * k; f.LO = [0] * k
            while ch:
                ch = False
                for i in range(k - 1, -1, -1):
                    x = N_[i]
                    if x.k == 'X': li = lo = f.ex
                    else:
                        lo = 0
                        for q in x.succ:
                            lo |= f.LI[q.i]
                            if q.i <= i: loops = True
                        kd, u, v, d, l = f.N[i]
                        if kd == 'c': li = (lo & ~(d | d << _PL)) | (u if lo & d else 0) | (u << _PL if lo >> _PL & d else 0)
                        elif kd == 'p': li = (lo & ~(d | (d | l) << _PL)) | u | v << _PL
                        else:
                            g, args = f.ms[i]; ref = 0; e2 = lo & (R_ALL | R_ALL << _PL); A = [(y.split('.')[0], p) for y, p in zip(args, g.par_)]; A = [(H(y), H(p)) for y, p in A if y[:2] in ('l_', 't_')]
                            for y, p in A:
                                ref |= y
                                if lo & y: e2 |= p
                                if lo >> _PL & y: e2 |= p << _PL
                            if e2 & ~g.ex:
                                g.ex |= e2
                                if g not in work: work.append(g)
                                if f not in work: work.insert(0, f)
                            ref |= R_ALL; li = (lo & ~(ref | ref << _PL)) | (g.lin & (R_ALL | R_ALL << _PL))
                            for y, p in A:
                                if g.lin & p: li |= y
                                if g.lin >> _PL & p: li |= y << _PL
                    f.LO[i] |= lo
                    if li & ~f.LI[i]: f.LI[i] |= li; ch = True
                if not loops: break
            if f.LI[0] & ~f.lin:
                f.lin |= f.LI[0]
                for g in F:
                    if any(m[0] is f for m in g.ms.values()) and g not in work: work.append(g)
        return True
def dead2(root, L, exact=False):
    """{file: {offset: end}}: the hand-over stores whose field nobody reads and no call takes"""
    D = Dead2(root, L); D.exact = exact; out = {}
    for p in HOT(root):
        s = rd(p); F = functions(s)
        if not D.run(F, 'sub_' + os.path.basename(p)[2:10]) or any(f.bad for f in F if f.LI is not None): continue
        for f in F:
            if f.LI is None: continue
            for x in f.nodes:
                m = _CPS.match(x.t)
                if m and m.group(1) in _RB:
                    b = _RB[m.group(1)]
                    if not f.LO[x.i] & (b | b << _PL): out.setdefault(p, {})[x.a] = x.b
    return out
_LV = r'(?<![\w.])ll?_((?:r|f|v|cr)\d+|ctr|xer)'
_STP = re.compile(r'(?:REX_LOOP_(?:OUT|IN)|REX_LEAF_STORE)\(ll?_(\w+), |(?<![\w.])ctx\.((?:r|f|v|cr)\d+|ctr|xer)\b(?:\.(?:u64|s64|f64))? = (?!=)')
_STL = re.compile(r'REX_LEAF_DEAD_\w\(l_(\w+), |' + _LV + r'(?:(?:\.\w+)?(?:\[\d\])? (?:[-+*|&^]|<<|>>)?= (?!=)|\.compare)|(?:--|\+\+)' + _LV + r'|\((?:\([^()]*\))?\s*' + _LV
                  + r'\.\w+, |REX_(?:FABS|FNEG|FNABS|STACK_FWD4|INTERLOCKED_\w+)\(' + _LV + r'[,)]')
_SCA = re.compile(r'\bsub_[0-9A-F]{8}\)?\(ctx|REX_CALL_INDIRECT|RexCallTarget|__imp__\w+\(ctx|REX_PROMOTED_CALL'); _SGO = re.compile(r'\bgoto (\w+);'); _SLB = re.compile(r'(\w+):\s*$')
_SEND = re.compile(r'(?:goto \w+;|return;|\{.*\breturn\b.*\}$|__builtin_trap|REX_MUSTTAIL return|\{.*goto \w+; \}$)')
def stale_locals(root):
    """{plain function: (registers whose newest value is in a local only where it returns, the same where it calls)}"""
    O = {}
    for p in sorted(glob.glob(root + '/app/generated/renut_recomp.*.cpp')):
        for f in open(p, encoding='utf-8').read().split('DEFINE_REX_FUNC(sub_')[1:]:
            if 'REX_LOOP_LOCAL' not in f and 'REX_LEAF_LOCAL' not in f: continue
            lab = {}; N_ = []
            for l in f[:f.find('\n}\n')].split('\n')[1:]:
                if '//' in l: l = l[:l.index('//')]
                m = _SLB.match(l)
                if m: lab[m.group(1)] = len(N_); continue
                if l.strip() and l[0] != '#' and '_LOCAL(' not in l: N_.append(l.rstrip())
            n = len(N_); IN = [None] * (n + 1); IN[0] = 0; w = [0]; ret = cal = 0; G = [None] * n
            while w:
                i = w.pop(); s = IN[i]
                if i >= n: ret |= s; continue
                g = G[i]
                if g is None:
                    l = N_[i]; st = l.strip(); cond = st[:2] == 'if' or l[:2] == '\t\t'; E = []
                    for m in _STL.finditer(l): E.append((m.start(), 1, _RB.get(next(x for x in m.groups() if x), 0)))
                    for m in _STP.finditer(l):
                        if not cond or m.group(1): E.append((m.start(), 0, _RB.get(m.group(1) or m.group(2), 0)))
                    nx = [lab[x] for x in _SGO.findall(l) if x in lab]
                    if not _SEND.match(st) or cond and l[:2] != '\t{': nx.append(i + 1)
                    g = G[i] = (sorted(E), bool(_SCA.search(l)), 'return' in st, nx)
                if g[1]: cal |= s
                for _, k, b in g[0]: s = s | b if k else s & ~b
                if g[2]: ret |= s
                for q in g[3]:
                    if IN[q] is None: IN[q] = s; w.append(q)
                    elif s & ~IN[q]: IN[q] |= s; w.append(q)
            if ret or cal: O[f[:8]] = (ret, cal)
    return O
_CWR = re.compile(r'^(?:\{ )?ctx\.(\w+)(?:\.(?:u64|s64|f64))? = (?!=)')
def must_write(F, sure):
    """{f_ function of a copy: the context's registers written on every way through it}; sure(address, hooked): the same for a call"""
    M = {f.name: R_ALL for f in F}; ch = True; Z = {}
    for f in F:
        z = Z[f.name] = []
        for x in f.nodes:
            v = 0; g = None
            if x.k == 'S' and x.t:
                q = _CWR.match(x.t)
                if q: v = _RB.get(q.group(1), 0)
                c = effect(x.t).call
                if c and c[0] in 'rt': v |= sure(c[1][-8:], c[0] == 'r')
                elif c and c[0] == 'm': g = c[1]
            z.append((v, g))
    while ch:
        ch = False
        for f in F:
            N_ = f.nodes; z = Z[f.name]; IN = [None] * len(N_); IN[0] = 0; w = collections.deque([0]); e = R_ALL
            while w:
                i = w.popleft(); v, g = z[i]; o = IN[i] | v | (M.get(g, 0) if g else 0)
                for q in N_[i].succ:
                    j = q.i; n = o if IN[j] is None else IN[j] & o
                    if n != IN[j]: IN[j] = n; w.append(j)
            for i, x in enumerate(N_):
                if IN[i] is not None and x.k in 'RX': e &= IN[i] | z[i][0]
            if e != M[f.name]: M[f.name] = e; ch = True
    return M
class Live2(Live):
    """Live, and a call counts as writing a register only where the text that runs surely stores it into the context"""
    def __init__(h, root, **k): h.rt = root; h.cap = {}; Live.__init__(h, root, **k)
    def callee(h, c, hook):
        r = Live.callee(h, c, hook); return r[:3] + (r[3] & h.cap.get(c, R_ALL),)
    def solve_ue(h):
        raw = h.rt
        for a, (ret, cal) in stale_locals(raw).items():
            f = h.F.get(a)
            if f is None: continue
            if ret: h.cap[a] = R_ALL & ~ret
            if cal: f.n[:] = [(e[0], e[1] & ~cal) + tuple(e[2:]) for e in f.n]
        FS = {}
        for p in HOT(h.rt):
            try: FS[p[-10:-2]] = functions(rd(p))
            except Unsupported: h.cap[p[-10:-2]] = 0
        while True:
            Live.solve_ue(h); ch = False
            for a, F in FS.items():
                was = h.cap.get(a, R_ALL); v = was & must_write(F, lambda c, k: h.callee(c, k)[3]).get('sub_' + a, 0)
                if v != was: h.cap[a] = v; ch = True
            if not ch: break
_KSK = re.compile(r'(RegSkip kSkip = \{)0x(\w+?)u, 0x(\w+?)u, \{0x(\w+?)ull, 0x(\w+?)ull\}, 0x(\w+?)u, (true|false), (true|false)(\})')
def skip_more(s, regs):
    """the copy's text with the names in regs added to its kSkip: the registers the PC's check of a copy against the original does not compare (dead after the return), and banjo_hot_poison_dead fills with
    garbage, so that a wrong proof shows. Never a register the game's compiler keeps over a call (r1, r2, r13-r31, f14-f31, v14-v31, v64 on, cr2-cr4)"""
    m = _KSK.search(s)
    if not m: return s
    g, f, v0, v1, cr = (int(m.group(k), 16) for k in range(2, 7)); ct, xe = m.group(7), m.group(8)
    for x in regs:
        k = re.fullmatch(r'(cr|r|f|v)(\d+)', x); n = int(k.group(2)) if k else 0; k = k.group(1) if k else x
        if k == 'r' and (n == 0 or 3 <= n <= 12): g |= 1 << n
        elif k == 'f' and n <= 13: f |= 1 << n
        elif k == 'v' and (n <= 13 or 32 <= n <= 63): v0 |= 1 << n
        elif k == 'cr' and n in (0, 1, 5, 6, 7): cr |= 1 << n
        elif k == 'ctr': ct = 'true'
        elif k == 'xer': xe = 'true'
    return s[:m.start()] + '%s0x%08Xu, 0x%08Xu, {0x%016Xull, 0x%016Xull}, 0x%02Xu, %s, %s%s' % (m.group(1), g, f, v0, v1, cr, ct, xe, m.group(9)) + s[m.end():]
def i1410c_dead_handover_own_text(root):
    """i1410b with what a call surely writes taken from the text that runs: a register the base left in a leaf's or loop's local, or that a copy does not store back, is not written."""
    L = Live2(root); n = drop_stores(dead2(root, L, True)); k = 0
    for p in HOT(root):      # what the proof calls dead after the copy's return is nothing the PC's check may compare (a callee's own stores are gone too)
        f = L.F.get(p[-10:-2])
        if f is None: continue
        s = rd(p); t = skip_more(s, [x for x in _RN if not (f.lh | f.lc) & _RB[x]])
        if t != s: wr(p, t); k += 1
    print('i1410c_dead_handover_own_text: %d stores; %d skip sets wider' % (n, k))
# ---- who reads and who surely writes the context's volatile registers: W's Live, with a loop's and a leaf's locals told apart from the context ----
_S1, _S2, _S3 = 128, 256, 384      # planes: read by an instruction | not surely written up to an exit | an argument of a later call | the same up to an exit
_LMC = re.compile(r'REX_(LOOP_IN|LOOP_OUT|LEAF_STORE|LEAF_DEAD_[RF]|LEAF_LOCAL|LOOP_LOCAL)\((?:PPC\w+, )?(ll?_)(\w+)(?:, (?:ctx\.)?(\w+))?\);? ?')
_LIF = re.compile(r'^\t(if \(.*\) )?\{ (?=REX_LEAF_)')
_LNA = re.compile(r'(?<![\w.])ll?_(?=(?:r|f|cr)\d+\b|ctr\b|xer\b)'); _LNC = re.compile(r'(?<![\w.])ctx\.(?=(?:r|f|cr)\d+\b|ctr\b|xer\b)')
class Live3(Live):
    """uh / uc: what a function reads before it writes it / hands on as an argument; t: what it may leave as it was; lh / lc: what is read behind its return"""
    def __init__(h, root, taken=None, left=False):
        h.left = left; h.nats = False; h.rt = root; h.taken = taken; F = h.F = {}; h.cap = {}; cache = {}; c2 = {}
        for p in sorted(glob.glob(root + '/app/generated/renut_recomp.*.cpp')):
            for q in open(p, encoding='utf-8').read().split('\nDEFINE_REX_FUNC(sub_')[1:]:
                nm = q[:8]
                if nm in F: continue
                e = q.find('\n}\n'); T = (q if e < 0 else q[:e]).split('\n')[1:]
                f = F[nm] = _LF(); f.name = nm; f.w0 = 0; f.n = []; h.read(f, T, cache, c2, any('REX_LOOP_LOCAL(' in l or 'REX_LEAF_LOCAL(' in l for l in T[:80]))
        h.copies = set(re.findall(r'n_([0-9A-F]{8})\.h', ' '.join(glob.glob(root + '/app/generated/hot/n_*.h'))))
        for q in ('localized.txt', 'localized_bulk.txt'):
            q = root + '/app/src/cpu/hot/' + q
            if os.path.exists(q): h.copies |= set(re.findall(r'\b(8[0-9A-F]{7})\b', rd(q)))
        h.nt = {}; h.solve_w(); h.solve_ue(); h.solve_lo()
    def read(h, f, T, cache, c2, locs):
        again = any('s_' in l and _SAVE.match(l) for l in T); N_ = f.n; lab = {}; hid = 0; plain = False; k = 0
        for l in T:
            if not ('ctx' in l or 'l_' in l or 'loc_' in l or 'return' in l or 'REX_CALL_I' in l or l in _SCOPE or again) or l[1:3] == '//': continue
            if '  // ' in l: l = l[:l.index('  // ')]
            if l == '\t{': plain = True; continue
            if l == '\t}': plain = False; continue
            if plain and l[:2] == '\t\t': l = l[1:]
            if 's_' in l:
                q = _SAVE.match(l)
                if q: hid |= _RB.get(q.group(1), 0); continue
                q = _REST.match(l)
                if q: hid &= ~_RB.get(q.group(1), 0); continue
            if hid and _BACK.match(l): continue
            if '.u64 = ' in l and _SELF.match(l): continue
            if l[:4] == 'loc_': lab[l[:12]] = len(N_); continue
            if h.left: f.w0 |= _lwrites(l)
            E = c2.get(l) if locs else None
            if locs and E is None: E = c2[l] = h.line2(l)
            if not locs:
                e = cache.get(l)
                if e is None: e = cache[l] = _lline(l) + (False,)
                E = (e,)
            for e in E:
                if type(e) is str: lab['%s%d' % (e, k)] = len(N_); k += 1; continue
                if e[3] == ('+',): e = e[:3] + (('+%d' % k,),) + e[4:]
                if hid and not e[7]: e = (e[0] & ~hid, e[1] & ~hid, tuple((c, a, y, hid) for c, a, y, _ in e[2])) + e[3:]
                if again and not e[7] and l[:4] != '\tPPC' and len(E) == 1:
                    u, d = _llocal(l)
                    if u or d: e = (e[0] | u, e[1] | d) + e[2:]
                if e[0] or e[1] or e[2] or e[3] or e[4]: N_.append(e)
        f.succ = S = []; f.calls = []; k = len(N_)
        for i, e in enumerate(N_):
            t = [lab.get(x, k) for x in e[3]]
            if e[5]: t.append(i + 1)
            S.append(tuple(t) if t != [i + 1] else None)
            for c in e[2]: f.calls.append((i,) + c)
    def line2(h, l):
        """a line of a function with l_X / ll_X locals: the locals are bits 48 and up; copies between the two are nodes of their own"""
        out = []; m = _LIF.match(l); p = 0
        if m:
            if m.group(1): a = h.two('\t' + m.group(1) + 'goto loc_00000000;'); out.append((a[0], a[1], a[2], ('+',), False, True, True, False))
            body = l[m.end():]
        elif _LMC.match(l, 1): body = l[1:]
        else: return (h.two(l),)
        while True:
            q = _LMC.match(body, p)
            if not q: break
            p = q.end(); a, _, x, y = q.groups(); b = _RB.get(x, 0)
            if not b or x[0] == 'v' or a in ('LEAF_DEAD_R', 'LEAF_DEAD_F'): continue
            if a in ('LOOP_IN', 'LEAF_LOCAL'): out.append((b, b << 48, (), (), False, True, True, True))
            elif a in ('LOOP_OUT', 'LEAF_STORE'): out.append((b << 48, b, (), (), False, True, True, True))
            else: out.append((0, b << 48, (), (), False, True, True, False))
        rest = body[p:]
        if 'return' in rest: out.append((0, 0, (), (), True, False, True, False))
        elif re.search(r'ctx|l_|loc_', rest): out.append(h.two('\t' + rest))
        if m and m.group(1): out.append('+')      # the way round the arm goes on here
        return tuple(out)
    def two(h, l):
        v = re.sub(r'(?<![\w.])ll?_v(?=\d)', 'ctx.v', l)
        a = _lline(_LNA.sub('zz_', v)); b = _lline(re.sub(r'(?<![\w.])ctx\.(?=v\d)', 'zz_', _LNC.sub('zz_', v)))
        C = tuple((c, x, y, z) for c, x, y, z in a[2])
        return (a[0] | b[0] << 48, a[1] | b[1] << 48, C) + a[3:] + (False,)
    def callee(h, c, hook):
        lf = R_LEFT if h.left else 0      # what a call may leave garbage in: the guest's own code writes it somewhere
        if c == '*': return 0, h.uind, lf, 0
        if c == '?': return 0, R_HOST, lf, 0
        g = h.F.get(c)
        if g is None: return R_ALL, 0, 0, 0
        if hook and c not in h.copies: return g.uh, g.uc | R_HOST, lf, 0
        return g.uh, g.uc, g.w & lf, R_ALL & ~g.t & h.cap.get(c, R_ALL)
    def back(h, f, ex):
        N_ = f.n; k = len(N_); S = f.succ; L = [0] * (k + 1); L[k] = ex; D = []; U = [e[0] for e in N_]; at = {}
        for x in f.calls: at.setdefault(x[0], []).append(x)
        for i, e in enumerate(N_):
            d = e[1]; g = 0
            if i in at:
                X = at[i]; one = len(X) == 1 and e[6]; md = R_ALL; g = R_LEFT if e[6] else 0; u = c_ = 0
                for _, c, a, hk, hd in X:
                    p, q, l, m = h.callee(c, hk); u |= (p & ~hd) | a & ~hd; c_ |= q & ~hd; md &= m & ~hd; g &= l & ~hd
                if one: d |= md
                U[i] = e[0] | u | c_ << _S2
            D.append(~(d | d << _S1 | (d | g) << _S2 | (d | g) << _S3))
        ch = True; loops = False
        while ch:
            ch = False
            for i in range(k - 1, -1, -1):
                s = S[i]
                if s is None: o = L[i + 1]
                else:
                    o = ex if N_[i][4] else 0
                    for t in s:
                        o |= L[t]
                        if t <= i: loops = True
                if N_[i][7]:
                    u, d = N_[i][:2]; x = o & D[i]
                    for z in (0, _S1, _S2, _S3):
                        if o >> z & d: x |= u << z
                else: x = U[i] | (o & D[i])
                if x != L[i]: L[i] = x; ch = True
            if not loops: break
        return L
    def solve_ue(h):
        """what a call surely writes shrinks from round to round, what a function may read grows: each round starts from the last one's answer and looks only at what hangs on a change"""
        must = must_write; FS = {}; calls = {}; last = {}; new = None
        for p in EVERY(h.rt):      # every copy, not this process's share: what a call surely writes hangs on the callee's text
            a = p[-10:-2]
            try: FS[a] = functions(rd(p))
            except Unsupported: h.cap[a] = 0; continue
            C = [effect(x.t).call for f in FS[a] for x in f.nodes if x.k == 'S' and x.t and 'base)' in x.t]      # (a port's named functions too)
            calls[a] = sorted({(c[1][-8:], c[0] == 'r') for c in C if c and c[0] in 'rt'})
        while True:
            h.solve_u1(new); new = set()
            for a, G in FS.items():
                now = {k: h.callee(*k)[3] for k in calls[a]}
                if last.get(a) == now: continue
                last[a] = now; was = h.cap.get(a, R_ALL); v = was & must(G, lambda c, k: now[c, k]).get('sub_' + a, 0)
                if v != was: h.cap[a] = v; new.add(a)
            if not new: break
    def solve_u1(h, new):
        F = h.F; EX = R_ALL << _S1; T = h.taken
        if new is None:
            h.up = up = collections.defaultdict(set); h.uind = 0; work = sorted(F)
            for f in F.values():
                f.uh = f.uc = f.ue = f.t = f.t0 = 0
                for i, c, a, hk, hd in f.calls: up[c].add(f.name)
        else: up = h.up; work = sorted(set().union(*(up.get(a, ()) for a in new)))
        work = collections.deque(work); inq = set(work)
        while work:
            x = work.popleft(); inq.discard(x); f = F[x]; v = h.back(f, EX)[0]; u = v & R_ALL; t = v >> _S1 & R_ALL; c = v >> _S2 & R_ALL
            if u != f.uh or t != f.t or c != f.uc:
                f.uh = u; f.t = t; f.uc = c; f.ue = u | c
                for y in up.get(x, ()):
                    if y not in inq: inq.add(y); work.append(y)
                if f.ue & R_IND & ~h.uind and (T is None or x in T):
                    h.uind |= f.ue & R_IND
                    for y in up.get('*', ()):
                        if y not in inq: inq.add(y); work.append(y)
    def solve_lo(h):
        F = h.F; h.aft = []; h.sites = collections.defaultdict(list); EX = R_ALL << _S1 | R_ALL << _S3
        for f in F.values():
            f.lo = f.lh = R_RES; f.lc = 0
            if not f.calls: continue
            L = h.back(f, EX)
            for i, c, a, hk, hd in f.calls:
                if c not in F and c != '*': continue
                e = f.n[i]; s = f.succ[i]; o = EX if e[4] else 0; g = h.callee(c, hk)[2]
                for q in ((i + 1,) if s is None else s): o |= L[q]
                if c == '*': h.aft.append((f.name, o)); continue
                h.sites[c].append((f.name, (o & R_ALL & ~hd) | a | (o >> 48 & hd), (o >> _S1) & R_ALL & ~hd, (o >> _S2) & R_ALL & ~hd & ~g | (o >> _S2 + 48 & hd), (o >> _S3) & R_ALL & ~hd & ~g))
        down = collections.defaultdict(set)
        for c, L in h.sites.items():
            for x in L: down[x[0]].add(c)
        work = collections.deque(sorted(F)); inq = set(work)
        while work:
            x = work.popleft(); inq.discard(x); f = F[x]; lh = f.lh; lc = f.lc
            for g, o, t, c, u in h.sites.get(x, ()): lh |= o | (F[g].lh & t); lc |= c | (F[g].lc & u)
            if lh != f.lh or lc != f.lc:
                f.lh = lh; f.lc = lc; f.lo = lh | lc
                for y in down.get(x, ()):
                    if y not in inq: inq.add(y); work.append(y)
def _leftover_stores(root, left):
    """i1410c's work with Live3: (stores dropped, copies whose kSkip grew)"""
    L = Live3(root, left=left); n = drop_stores(dead2(root, L, True)); k = 0
    for p in HOT(root):      # as i1410c: what the proof calls dead after the copy's return is nothing the PC's check may compare
        f = L.F.get(p[-10:-2])
        if f is None: continue
        s = rd(p); t = skip_more(s, [x for x in _RN if not (f.lh | f.lc) & _RB[x]])
        if t != s: wr(p, t); k += 1
    return n, k
def i5312_dead_handover_locals_apart(root):
    """i1410c with a function's loop and leaf locals told apart from the context: `REX_LOOP_IN(ll_f13, ctx.f13)` is a copy, no read, and a register that lives in a local while a call runs does not make every
    write of the function void. Two faults of Live are gone with it: the locals' bits ran into the plane of the arguments (a function then lost `v3 handed on`), and a leaf's early return counted as a write
    of the register it hands through. Runs with `all`: it reads every copy. Exact: whole-program liveness, every read counts."""
    print('i5312_dead_handover_locals_apart: %d places; %d skip sets wider' % _leftover_stores(root, False))
def i5313_leftovers_own_text(root):
    """NOT IN THE ORDER (off; the user decides). i5312, and what a call destroyed is no argument of a later call through a pointer or of a host function (tools' idea 271, carried through the copies)."""
    print('i5313_leftovers_own_text: %d places; %d skip sets wider' % _leftover_stores(root, True))
