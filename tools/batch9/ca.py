"""tools/codegen_batch9.py: rules of agent CA (calls), 27 December 2026: i5311v, i5315, i5322, i5323, i5325, i5326, i5336, i5342, i5346, i5356b, i5357, i5358, i5359, i5369, i5371, i5375, i5376, i5378, i5397, i5399, i5800, i5805, i5809, i5808, i5812_code_of_the_calls_made_once, i5815, i5816. Which of them run: order.txt. HOT, EVERY and IMAGE_PATH come from the runner."""
import collections, glob, os, re, sys
rd = lambda p: open(p, encoding='utf-8', newline='').read()
def wr(p, t): open(p, 'w', encoding='utf-8', newline='').write(t)
_NS = {}
def _ns(a):
    """the rule file of agent P or W next to this one: functions(), edit(), effect(), freq(), dead2(), Live3 .. (loaded once more under another name, so that nothing here touches theirs)"""
    if a not in _NS:
        import importlib.util
        q = os.path.join(os.path.dirname(os.path.abspath(__file__)), a.lower() + '.py')
        spec = importlib.util.spec_from_file_location('batch9_%s_for_ca' % a.lower(), q); m = importlib.util.module_from_spec(spec)
        g = globals(); m.HOT = HOT; m.EVERY = g.get('EVERY') or HOT; m.IDEAS = {}; m.IMAGE_PATH = g.get('IMAGE_PATH')
        spec.loader.exec_module(m); m.HOT = HOT
        for x in ('open', 'glob'):
            if x in g: setattr(m, x, g[x])
        _NS[a] = vars(m)
    return _NS[a]
def _edge_ok(p, q):
    """Ed.edge can write on the way p -> q of one function"""
    if p.k in 'WPX' or q.k in 'P' or q.k == 'L' and not q.t.startswith('loc_'): return False
    if p.k == 'C':
        if len(p.succ) != 2 or p.succ[0] is p.succ[1]: return False
        if q is p.succ[0]: return len(q.pred) == 1
        return len(q.pred) == 1 if p.els else True
    return True
_SW = re.compile(r'^\t\{ u32 (sw\w+) = ([\w.]+); __asm__\("" : "\+r"\(\1\)\); if \(\1 > (\d+)u\) __builtin_unreachable\(\); switch \(\1\) \{  // 1171\r?\n((?:\tcase [^\n]*\n)+)\tdefault: __builtin_unreachable\(\); \} \}\r?\n', re.M)
def i5315_table_jump_in_one_asm(root):
    """A switch that 1171b made dense (R): GCC makes `sub; cmp; b.hi` of the last filler case, then `adrp; add; ldrh; adr; add; br`. Here the jump is one asm goto with the table of distances (32-bit words)
    right behind it: `adr t, table; ldrsw d, [t, index, uxtw 2]; add t, t, d; br t`. The table holds the switch's real cases; the index lies in it by 1171b's own proof (the guest's range test in front), and
    what 1171b calls unreachable (the fillers) goes to the first case. Only for the Switch's GCC; every other build keeps 1171b's switch. Exact: the same label for every index the switch names."""
    n = 0; e = 0
    for p in HOT(root):
        s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
        def f(m):
            nonlocal n, e
            C = {}
            for a, g, z in re.findall(r'case (\d+): (?:goto (loc_\w+);|(__asm__ volatile\("nop // \d+"\); __builtin_unreachable\(\);))', m.group(4)):
                C[int(a)] = g or None
            if m.group(4).count('case ') != len(C) or not C: return m.group()
            real = [k for k, g in C.items() if g]; hi = max(real)
            if set(range(hi + 1)) - set(C): return m.group()
            T = [C[k] or C[min(real)] for k in range(hi + 1)]; U = list(dict.fromkeys(T))
            if len(U) + 3 > 30 or len(U) < 3: return m.group()
            a = 'jt_%s_' % m.group(1); n += 1; e += len(T)
            asm = '\t{ u64 %st, %sd; __asm__ goto("adr\\t%%0, 9f\\n\\tldrsw\\t%%1, [%%0, %%w2, uxtw 2]\\n\\tadd\\t%%0, %%0, %%1\\n\\tbr\\t%%0\\n9:\\n%s" : "=&r"(%st), "=&r"(%sd) : "r"(%s) : : %s); __builtin_unreachable(); }  // 5315' % (
                a, a, ''.join('\\t.word\\t%%l[%s] - 9b\\n' % x for x in T), a, a, m.group(2), ', '.join(U))
            return '#if defined(__aarch64__) && defined(__GNUC__) && !defined(__clang__)' + nl + asm + nl + '#else' + nl + m.group() + '#endif' + nl
        u = _SW.sub(f, s)
        if u != s: wr(p, u)
    print("i5315_table_jump_in_one_asm: %d places, %d entries" % (n, e))
_CAW = re.compile(r'^(?:if \(([^;{}]*)\) )?((?:[lt]_)?xer)\.ca = ([^;{}]*);$')
_CAC = re.compile(r'\.compare(?:<\w+>)?\(')
def _ca_reads(t, x):
    """does the statement t look at x.ca (x: a local xer)? The compares take the whole struct and read its .so only"""
    t = re.sub(r'(?<![\w.])%s\.so\b' % x, '', t)
    out = ''; i = 0
    for m in _CAC.finditer(t):
        if m.start() < i: continue
        d = 1; k = m.end()
        while k < len(t) and d: d += (t[k] == '(') - (t[k] == ')'); k += 1
        out += t[i:m.end()] + re.sub(r', %s$' % x, '', t[m.end():k - 1]); i = k - 1
    return re.search(r'(?<![\w.])%s\b' % x, out + t[i:]) is not None
def i5322_carry_nobody_reads(root):
    """`xer.ca = ..;` goes where no way from it reads the carry before the next write: srawi, sradi and subfc set it as a side effect. GCC keeps such a write when the struct has its place in the host frame
    (seven instructions and a strb each). Per function, for its own local xer and for a member's reference (live at its return); every use of the struct counts as a read but the compares, which take
    .so. Exact: the right side has no effect but the value."""
    W = _ns('W'); n = 0; left = 0
    for p in HOT(root):
        s = rd(p)
        if '.ca = ' not in s: continue
        E = []
        for f in W['functions'](s):
            N_ = f.nodes; T = [x.t.strip() if x.t and x.k != 'P' else '' for x in N_]; V = {m.group(2) for t in T for m in [_CAW.match(t)] if m}
            for v in V:
                rx = re.compile(r'(?<![\w.])%s\b' % v); k = len(N_); K = [None] * k      # per node: (reads, kills, own write)
                body = s[f.a:f.b]; par = re.search(r'& %s\b' % v, f.par) is not None; own = re.search(r'^\tPPCXERRegister %s\{\};' % v, body, re.M) is not None
                if not par and not own: left += 1; continue
                ok = True
                for i, x in enumerate(N_):
                    t = T[i]; m = _CAW.match(t) if x.k == 'S' else None
                    if m and m.group(2) == v:
                        pure = not re.search(r'[A-Za-z_]\w*\(', re.sub(r'\b(?:u?int\d+_t|[us]\d+)\(', '(', m.group(3) + (m.group(1) or '')))
                        K[i] = (_ca_reads(m.group(3) + ' ' + (m.group(1) or ''), v), m.group(1) is None, pure); continue
                    if x.k == 'C' and '.ca = ' in t: ok = False
                    K[i] = (bool(t) and rx.search(t) is not None and not t.startswith('PPCXERRegister %s{}' % v) and _ca_reads(t, v), False, False)
                if not ok or 'asm goto' in body: left += 1; continue
                LI = [False] * k; ch = True
                while ch:
                    ch = False
                    for i in range(k - 1, -1, -1):
                        x = N_[i]; o = (par if x.k in 'XR' else False) or any(LI[q.i] for q in x.succ); r, kill, _ = K[i]; li = r or o and not kill
                        if li != LI[i]: LI[i] = li; ch = True
                for i, x in enumerate(N_):
                    if K[i][2] and not any(LI[q.i] for q in x.succ): E.append((x.a, x.b, ';'))
        if E: wr(p, W['edit'](s, E)); n += len(E)
    print('i5322_carry_nobody_reads: %d places; %d registers of a form not read' % (n, left))
_CAD = re.compile(r'^\tPPCXERRegister (xer)\{\};', re.M)
def i5323_carry_struct_is_a_constant(root):
    """Behind 5322: a function whose own xer is only handed to compares (they read .so, which nobody sets) has it as `static constexpr`: GCC wrote its zeros into the host frame at every entry. Exact: the
    struct is all zero from its declaration to the end."""
    W = _ns('W'); n = 0
    for p in HOT(root):
        s = rd(p); E = []
        for f in W['functions'](s):
            b = s[f.a:f.b]; D = list(_CAD.finditer(b))
            if len(D) != 1: continue
            t = b[:D[0].start()] + b[D[0].end():]; i = 0; o = ''
            for m in _CAC.finditer(t):      # without the compares' last argument
                if m.start() < i: continue
                d = 1; k = m.end()
                while k < len(t) and d: d += (t[k] == '(') - (t[k] == ')'); k += 1
                o += t[i:m.end()] + re.sub(r', xer$', '', t[m.end():k - 1]); i = k - 1
            if re.search(r'(?<![\w.])xer\b', re.sub(r'//[^\n]*', '', o + t[i:])): continue
            E.append((f.a + D[0].start(1) - len('PPCXERRegister '), f.a + D[0].start(1), 'static constexpr PPCXERRegister '))
        if E: wr(p, W['edit'](s, E)); n += len(E)
    print('i5323_carry_struct_is_a_constant: %d places' % n)
_Q16M = '''// batch 9, agent CA (5325): a loaded halfword swapped by a 64-bit rev16: its upper 48 bits are zero for GCC too (no and #0xffff). The two bswap16 fold away.
#if defined(__SWITCH__) && defined(__aarch64__) && defined(__GNUC__) && !defined(__clang__)
#define REX_Q16(v) ((u64)__builtin_aarch64_rev16ll((u64)__builtin_bswap16(v)))
#else
#define REX_Q16(v) ((u64)(v))
#endif
'''
_Q16L = re.compile(r'^(\s*(?:PPCRegister )?((?:ctx\.)?\w+)\.u64 = )(REX_LOAD(?:_D)?_U16\([^;]*\));', re.M)
def i5325_halfword_swapped_in_64_bits(root):
    """lhz: `ldrh; rev16 w; and x, x, 0xffff`: GCC takes __builtin_bswap16's result for a halfword whose upper bits it does not know. rev16 of the zero-extended halfword as a 64-bit number has them zero by its
    own arithmetic, and shifts and compares behind it fold. Not where a way from it stores the register's low half back (there the two swaps cancel). Exact: the same number."""
    W = _ns('W'); p = root + '/app/generated/renut_pch.h'; s = rd(p); n = k = 0
    if 'REX_Q16(' not in s:
        i = s.index('#define REX_LOAD_D_U8(r, d) (*(REX_GUEST_VOLATILE'); i = s.index('#endif', i); i = s.index('\n', i) + 1
        wr(p, s[:i] + _Q16M.replace('\n', '\r\n' if '\r\n' in s[:4000] else '\n') + s[i:])
    for p in HOT(root):
        s = rd(p); E = []
        if '_U16(' not in s: continue
        for f in W['functions'](s):
            for x in f.nodes:
                if x.k != 'S' or '_U16(' not in x.t: continue
                q = _Q16L.match(x.t.strip())
                if not q: continue
                v = q.group(2); r = re.escape(v); st = re.compile(r'STORE(?:_D)?_U16\w*\([^;]*, (?:%s)\.u16\)' % r); kl = re.compile(r'^(?:PPCRegister )?%s\.(?:u64|s64|f64) = ' % r); see = set(); W_ = list(x.succ); bad = False
                while W_ and not bad:
                    y = W_.pop()
                    if y.i in see: continue
                    see.add(y.i); t = (y.t or '').strip()
                    if st.search(t): bad = True
                    if not kl.match(t): W_ += y.succ
                if bad: k += 1; continue
                o = s.index(x.t.strip(), x.a); E.append((o + q.start(3), o + q.end(3), 'REX_Q16(' + q.group(3) + ')'))
        if E: wr(p, W['edit'](s, E)); n += len(E)
    print('i5325_halfword_swapped_in_64_bits: %d places, %d left (stored back as a halfword)' % (n, k))
_PDW = re.compile(r'(?<![\w.])([A-Za-z_]\w*)')
_PDF = {'u32', 's32', 'u64', 's64', 'uint32_t', 'int32_t', 'uint64_t', 'int64_t', 's16', 'u16', 's8', 'u8', 'int16_t', 'int8_t', 'uint8_t', 'uint16_t', '__builtin_rotateleft32', '__builtin_rotateleft64', '__builtin_bswap32'}
def _pd_writes(t, o):
    """may the text change register o? (anything but a plain read of one of its numbers)"""
    if o not in t: return False
    return re.search(r'(?<![\w.])%s(?!\w)(?!\.(?:[usf](?:8|16|32|64)|lt|gt|eq|so|un|ca|ov)\b)|(?<![\w.])%s\.\w+ ?(?:[-+*/|&^]|<<|>>)?=(?!=)|__asm__[^;]*(?<![\w.])%s(?!\w)' % (o, o, o), t) is not None
class _Sink:
    def __init__(h, W, P, s, f):
        h.f = f; h.W = W; h.P = P; h.s = s; N_ = h.N = f.nodes; h.fr = P['freq'](f); h.n = len(N_); h.T = [(x.t or '').strip() for x in N_]
        h.ref = set(re.findall(r'&\s*(\w+)', f.par)); h.pred = [[] for _ in N_]; h.id = [set(_PDW.findall(t)) if t else set() for t in h.T]
        for x in N_:
            for q in x.succ: h.pred[q.i].append(x.i)
        h.reach = [False] * h.n; st = [0]; h.reach[0] = True
        while st:
            for q in N_[st.pop()].succ:
                if not h.reach[q.i]: h.reach[q.i] = True; st.append(q.i)
    def ef(h, p, q):
        x = h.N[p]
        if x.k == 'C' and len(x.succ) == 2 and x.succ[0] is not x.succ[1]:
            a = h.P['prob'](h.f, x, None); return h.fr[p] * (a if x.succ[0].i == q else 1 - a)
        return h.fr[p] / max(1, len({y.i for y in x.succ}))
    def live(h, X, soft=()):
        """is X read later: per node, at its entry (a node in soft reads the raw word in its place)"""
        n = h.n; L = [False] * n; kill = [False] * n; use = [False] * n; ex = X in h.ref
        for i in range(n):
            t = h.T[i]; x = h.N[i]
            if i in soft: continue
            if x.k == 'X': use[i] = ex; continue
            if X not in h.id[i]: continue
            m = re.match(r'%s\.(?:u64|s64) = |%s = ' % (X, X), t)
            if m and x.k == 'S' and not re.search(r'(?<![\w.])%s\b' % X, t[m.end():]) and t.count(';') == 1 and t[m.end() - 2:m.end()] == '= ': kill[i] = True
            else: use[i] = True
        w = [i for i in range(n) if use[i]]
        for i in w: L[i] = True
        while w:
            i = w.pop()
            for p in h.pred[i]:
                if not L[p] and not kill[p]: L[p] = True; w.append(p)
        return L, kill, use
    def tries(h, i, m, busy):
        """(gain, [before nodes], [edges]) for statement i, or None"""
        X, E = m.groups(); ops = {o for o in _PDW.findall(E) if o not in _PDF}
        if X in ops or not all(re.match(r'(?:(?:l+_)?r\d+(?:__?\d+)?|rex_rw\d+_)$', o) for o in ops) or re.match(r'l*_?r1$', X) or (ops | {X}) & busy: return None
        if re.search(r'\w\(', re.sub(r'\b(?:%s)\(' % '|'.join(_PDF), '(', E)): return None
        soft = set()
        if E.startswith('__builtin_bswap32(rex_rw'):      # 5328: `compare<uint32_t>(X, 0)` says the same of the word as it lies in memory
            z = re.compile(r'cr\d\.compare<uint32_t>\(%s\.u32, 0, xer\);$' % X); soft = {j for j in range(h.n) if h.N[j].k == 'S' and X in h.id[j] and z.match(h.T[j])}
        while True:
            r = h._tries(i, X, ops, soft); bad = {j for j in soft if r is None or not r[3][j]}
            if not bad or r is None and not soft: break
            soft -= bad
        return r and (r[0], r[1], r[2], sorted(soft))
    def _tries(h, i, X, ops, soft):
        L, kill, use = h.live(X, soft) if soft else h.lv.get(X) or h.lv.setdefault(X, h.live(X)); n = h.n; blk = [False] * n
        for j in range(n):
            x = h.N[j]
            if x.k in 'PXW' or use[j] or any(o in h.id[j] and _pd_writes(h.T[j], o) for o in ops): blk[j] = True
        # greatest solution: pending at entry
        P_ = [False] * n; out = lambda p: p == i or P_[p] and not blk[p] and not kill[p]; reg = {i}; st = [q.i for q in h.N[i].succ]; seen = set()
        while st:
            j = st.pop()
            if j in seen or j == i: continue
            seen.add(j); P_[j] = True
            if not blk[j] and not kill[j]: st += [q.i for q in h.N[j].succ]
        ch = True
        while ch:
            ch = False
            for j in seen:
                if P_[j] and any(h.reach[p] and not out(p) for p in h.pred[j]): P_[j] = False; ch = True
        bef = [j for j in seen if P_[j] and blk[j] and (L[j] or use[j])]; edg = []
        for p in list(seen) + [i]:
            if not out(p): continue
            for q in {y.i for y in h.N[p].succ}:
                if not P_[q] and L[q]: edg.append((p, q))
        cost = sum(h.fr[j] for j in bef) + sum(h.ef(p, q) for p, q in edg)
        if len(bef) + len(edg) > 6: return None
        for j in bef:
            if h.N[j].k in 'PXWE': return None
        for p, q in edg:
            if p == i and len(bef) + len(edg) == 1: return None
            if not _edge_ok(h.N[p], h.N[q]): return None
        return h.fr[i] - cost, bef, edg, [P_[j] or not h.reach[j] for j in range(n)]
_RLD = re.compile(r'^(?:PPCV?(?:CR|XER)?Register )?(l+_(\w+)) = ctx\.(\w+);$')
def _visit_weights(h, vis):
    """per node: runs measured on the console (visits of its guest block), split inside the block as the tree's odds have it; without a table the tree's odds alone"""
    if not vis: return h.fr
    n = h.n; lab = [None] * n; cur = (h.f.name[-8:], 0); st = {}
    for i, x in enumerate(h.N):
        if x.k == 'L' and h.T[i].startswith('loc_'): cur = (h.T[i][4:12], i)
        lab[i] = cur
    known = [(vis[a], h.fr[k]) for a, k in set(lab) if a in vis and h.fr[k] > 0]; sc = sum(v for v, _ in known) / max(1e-9, sum(f for _, f in known)) if known else 0.0
    w = [0.0] * n
    for i in range(n):
        a, k = lab[i]; b = h.fr[k]; w[i] = vis[a] * min(1.0, h.fr[i] / b) if a in vis and b > 0 else h.fr[i] * sc
    return w
class _Reload(_Sink):
    R1 = False      # 5347: the stack pointer's reload, with the promise about its range behind it, too
    def __init__(h, W, P, s, f, vis=None):
        _Sink.__init__(h, W, P, s, f); h.w = _visit_weights(h, vis); h.call = [bool(t) and re.search(r'\(\*?ctx[,)]|REX_CALL_INDIRECT|RexCallTarget|REX_CTX_NAME', t) is not None for t in h.T]
    def ew(h, p, q):
        x = h.N[p]
        if x.k == 'C' and len(x.succ) == 2 and x.succ[0] is not x.succ[1]:
            o = x.succ[1] if x.succ[0].i == q else x.succ[0]
            if len(h.pred[q]) == 1: return h.w[q]
            if len(h.pred[o.i]) == 1: return max(0.0, h.w[p] - h.w[o.i])
            a = h.P['prob'](h.f, x, None); return h.w[p] * (a if x.succ[0].i == q else 1 - a)
        return h.w[p]
    def regs(h):
        R = collections.defaultdict(list)
        for i, x in enumerate(h.N):
            if x.k != 'S' or not h.reach[i]: continue
            m = _RLD.match(h.T[i])
            if m and m.group(2).lstrip('_') == m.group(3) and (m.group(3) != 'r1' or h.R1 and not m.group(0).startswith('PPC')): R[m.group(1)].append(i)
        return R
    def plan(h, X, src):
        """the reloads `src` of X go down: (weight won, nodes that go, before nodes, edges) or None"""
        n = h.n; c = 'ctx.' + X.lstrip('l').lstrip('_'); S = set(src); blk = [False] * n; use = [False] * n; kill = [False] * n; cp = [False] * n; ref = X in h.ref; put = c + ' = ' + X + ';'; cr = re.compile(re.escape(c) + r'(?!\w)'); rg = 'REX_STACK_RANGE(%s);' % X
        for j in range(n):
            t = h.T[j]; x = h.N[j]
            if x.k == 'X': use[j] = ref; blk[j] = True; continue
            if j in S: continue
            if x.k in 'PW' and X in h.id[j] or x.k == 'P': use[j] = X in h.id[j]; blk[j] = True; continue
            if not t: continue
            if t == put and x.k == 'S': cp[j] = True; continue
            if t == rg and x.k == 'S' and h.pred[j] and set(h.pred[j]) <= S: continue      # it goes with its reload
            if X in h.id[j]:
                m = re.match(r'(?:PPC\w+ )?%s(?:\.(?:u64|s64|f64))? = ' % X, t)
                if m and x.k == 'S' and not re.search(r'(?<![\w.])%s\b' % X, t[m.end():]) and t.count(';') == 1 and not h.call[j]: kill[j] = True
                else: use[j] = blk[j] = True
            if h.call[j] or cr.search(t): blk[j] = True
        out = lambda p: p in S or P_[p] and not blk[p] and not kill[p]; P_ = [False] * n; seen = set(); st = [q.i for i in S for q in h.N[i].succ]
        while st:
            j = st.pop()
            if j in seen: continue
            seen.add(j); P_[j] = True
            if j not in S and not blk[j] and not kill[j]: st += [q.i for q in h.N[j].succ]
        ch = True
        while ch:
            ch = False
            for j in seen:
                if P_[j] and any(h.reach[p] and not out(p) for p in h.pred[j]): P_[j] = False; ch = True
        # live: a copy back that is reached pending goes, elsewhere it reads X
        L = [False] * n; w = [j for j in range(n) if use[j] or cp[j] and not P_[j]]
        for j in w: L[j] = True
        while w:
            j = w.pop()
            for p in h.pred[j]:
                if not L[p] and not kill[p] and p not in S: L[p] = True; w.append(p)
        bef = [j for j in seen if P_[j] and blk[j] and j not in S and L[j]]; edg = []; gone = [j for j in seen if cp[j] and P_[j]]
        for p in list(seen) + list(S):
            if not out(p): continue
            for q in {y.i for y in h.N[p].succ}:
                if not P_[q] and (L[q] or q in S and False): edg.append((p, q))
        # a source reached pending is a reload again: it stays a source, nothing to do; a source whose value is wanted at once
        for j in bef:
            if h.N[j].k in 'PXWE': return None
        for p, q in edg:
            if not _edge_ok(h.N[p], h.N[q]): return None
        if len(bef) + len(edg) > 8: return None
        g = sum(h.w[i] for i in S) + sum(h.w[j] for j in gone) - sum(h.w[j] for j in bef) - sum(h.ew(p, q) for p, q in edg)
        return g, gone, bef, edg
def _rl_apply(h, ed, X, src, r, BE, EG, decl):
    g, gone, bef, edg = r; t = '%s = ctx.%s;' % (X, X.lstrip('l').lstrip('_'))
    if h.R1 and X.lstrip('l').lstrip('_') == 'r1':
        t += ' REX_STACK_RANGE(%s);' % X
        for i in src:
            for y in h.N[i].succ:
                if h.T[y.i] == 'REX_STACK_RANGE(%s);' % X: ed.kill(y)
    for i in src:
        x = h.N[i]; m = re.match(r'(PPC\w+) l', h.T[i])
        if m: ed.rep[x.i, x.a] = (x.a, x.b, '%s %s;' % (m.group(1), X)); ed.n += 1
        else: ed.kill(x)
    for j in gone: ed.kill(h.N[j])
    for j in bef: BE.setdefault(j, []).append(t)
    for e in edg: EG.setdefault(e, []).append(t)
def _rl_keys(W, P, s, vis, least):
    """[(gain, function, register, occurrence numbers)] worth a try"""
    out = []
    for f in W['functions'](s):
        h = _Reload(W, P, s, f, vis)
        for X, O in h.regs().items():
            best = None
            for S in [O] + ([[i] for i in O] if len(O) > 1 else []):
                r = h.plan(X, S)
                if r and r[0] > least * max(1e-9, sum(h.w[i] for i in S)) and r[0] > 0 and (r[2] or r[3] or r[1]): out.append((r[0], f.name, X, tuple(O.index(i) for i in S)))
    return out
def _rl_text(W, P, s, keys):
    """the copy's text with these reloads sunk: keys (function, register, occurrences)"""
    by = collections.defaultdict(dict)
    for f, X, occ in keys: by[f].setdefault(X, set()).update(occ)
    ed = P['Ed'](s); n = 0
    for f in W['functions'](s):
        if f.name not in by: continue
        h = _Reload(W, P, s, f); R = h.regs(); BE = collections.OrderedDict(); EG = collections.OrderedDict()
        for X, occ in by[f.name].items():
            src = [R[X][k] for k in sorted(occ) if k < len(R.get(X, ()))]
            if not src: continue
            r = h.plan(X, src)
            if r is None: continue
            _rl_apply(h, ed, X, src, r, BE, EG, None); n += 1
        for j, T in BE.items(): ed.before(h.N[j], ' '.join(T))
        for (p, q), T in EG.items(): ed.edge(h.N[p], h.N[q], ' '.join(T))
    return ed.text(), n
def _rl_apply_all(root, name, least=0.3, only=None, vis=None, r1=False):
    W = _ns('W'); P = _ns('P'); n = c = 0; _Reload.R1 = r1
    for p in HOT(root):
        if only and p[-10:-2] not in only: continue
        s = rd(p); K = _rl_keys(W, P, s, vis, least); D = {}
        for g, f, X, occ in sorted(K, key=lambda k: -k[0]):
            if (f, X) not in D: D[f, X] = occ
        if not D: continue
        try: t, k = _rl_text(W, P, s, [(f, X, o) for (f, X), o in D.items()])
        except (ValueError, AssertionError) as e: print('5311', p[-13:], str(e)[:90]); continue
        if k: wr(p, t); n += k; c += 1
    print('%s: %d registers in %d copies' % (name, n, c))
def i5311v_reloads_sink_where_nine_in_ten_do_without(root):
    """5311u with nine runs in ten"""
    _rl_apply_all(root, 'i5311v_reloads_sink_where_nine_in_ten_do_without', 0.9)
_TX = r'PPCV?(?:CR|XER)?Register t_(\w+) = ctx\.(\w+); ?'
_FSC = re.compile(r'\bf_(sub_[0-9A-F]{8})\(ctx, base, s((?:, [^(),;]+)*)\)')
def _params(f): return [m.group(1) for m in re.finditer(r'[&*]?\s*(\w+)\s*(?:,|\)?$)', re.sub(r'^.*?\bS& s\b', '', f.par)) if m.group(1)]
class _Touch:
    """how often (per entry) a function of the file names a by-reference parameter, members it is handed on to included"""
    def __init__(h, W, P, s):
        h.F = {f.name: f for f in W['functions'](s)}; h.P = P; h.M = {}; h.W = {}; h.FR = {}; h.par = {n: _params(f) for n, f in h.F.items()}; h.wrap = set()
    def fr(h, n):
        if n not in h.FR: h.FR[n] = h.P['freq'](h.F[n])
        return h.FR[n]
    def fn(h, n): return h.F.get(n) or h.F.get('f_' + n)
    def of(h, n, q, d=0):
        """(expected touches, is it ever written) of parameter number q of function n"""
        k = (n, q)
        if k in h.M: return h.M[k]
        h.M[k] = (99.0, True)                                             # a recursion
        f = h.fn(n)
        if f is None or d > 40 or q >= len(h.par[f.name]): return h.M[k]
        x = h.par[f.name][q]; fld = re.sub(r'^[lt]+_', '', x); rx = re.compile(r'(?<![\w.])%s\b' % x); fr = h.fr(f.name); c = 0.0; w = False
        for i, nd in enumerate(f.nodes):
            t = nd.t
            if not t or x not in t or nd.k not in 'SCWR': continue
            m = _FSC.search(t); u = t; e = 0.0
            if m:
                A = [y.strip() for y in m.group(2).split(',')[1:]]
                for j, y in enumerate(A):
                    if y == x:
                        g, w2 = h.of(m.group(1), j, d + 1); lim = 2.0 if w2 else 1.0; w |= w2; e += min(g, lim)
                u = t[:m.start()] + t[m.end():]
            u = re.sub(r'(?<![\w.])ctx\.%s = %s;?|(?<![\w.])%s = ctx\.%s;?' % (fld, x, x, fld), '', u); r = len(rx.findall(u))
            if r:
                e += r; v = re.sub(r'(?<![\w.])simde_mm_load\w*\((?:\([^()]*\))?%s\.\w+\)' % x, '', u)      # what is left may write it unless it is a plain read of a number
                if re.search(r'(?<![\w.])%s(?!\.(?:[usf](?:8|16|32|64)|lt|gt|eq|so|un|ca|ov)\b)|(?<![\w.])%s(?:\.\w+(?:\[\d+\])?)? ?(?:[-+*/|&^]|<<|>>)?=(?!=)|(?<![\w.])%s\.\w+(?:\+\+|--)|__asm__[^;]*\b%s\b|&%s\b' % ((x,) * 5), v) or re.match(r'l*_?v\d', x) and rx.search(v): w = True
            c += e * fr[i]
        h.M[k] = (c, w); return h.M[k]
_SITE = re.compile(r'\{ (?:ctx\.\w+ = l_\w+; ?)*(?:PPCV?(?:CR|XER)?Register t_\w+(?: = ctx\.\w+)?; ?)+f_(sub_[0-9A-F]{8})\(ctx, base, s([^()]*)\);[^{}\n]*\}')
def _sd_keys(W, P, s, vis, least):
    """[(weight won, site number in the file, register)]"""
    if ' t_' not in s: return []
    T = _Touch(W, P, s); out = []; F = W['functions'](s); H = {}
    for z, m in enumerate(_SITE.finditer(s)):
        b = m.group(0); A = [y.strip() for y in m.group(2).split(',')[1:]]; f = next((f for f in F if f.a <= m.start() < f.b), None); w0 = 1.0
        for q in re.finditer(_TX, b):
            x, y = q.groups()
            if x != y or A.count('t_' + x) != 1: continue
            g, w = T.of(m.group(1), A.index('t_' + x)); now = 1.0 + ('ctx.%s = t_%s;' % (x, x) in b)
            if now - g > least: out.append((w0 * (now - g), z, x))
    return out
def _sd_text(W, P, s, keys, least=0.15):
    by = collections.defaultdict(list); E = []; todo = []; n = k = 0; T = _Touch(W, P, s)
    for z, x in keys: by[z].append(x)
    for z, m in enumerate(_SITE.finditer(s)):
        if z not in by: continue
        A = [y.strip() for y in m.group(2).split(',')[1:]]; u = m.group(0)
        for x in by[z]:
            if A.count('t_' + x) != 1: continue
            v = re.sub(r'PPCV?(?:CR|XER)?Register t_%s = ctx\.%s; ?' % (x, x), '', u, count=1); v = re.sub(r'ctx\.%s = t_%s; ?' % (x, x), '', v); v = re.sub(r'\bt_%s(?=[,)])' % x, 'ctx.' + x, v)
            if re.search(r'\bt_%s\b' % x, v): continue
            u = v; n += 1; todo.append((m.group(1), A.index('t_' + x)))
        if u != m.group(0): E.append((m.start(), m.end(), u))
    # the sites inside those members that use the register much: a local copy there
    done = set(); B = {}
    while todo:
        z = todo.pop(); f = T.fn(z[0])
        if z in done or f is None: continue
        done.add(z); x = T.par[f.name][z[1]]
        for nd in f.nodes:
            if not nd.t or nd.k != 'S' or x not in nd.t: continue
            m = _FSC.search(nd.t)
            if not m: continue
            A = [y.strip() for y in m.group(2).split(',')[1:]]
            if x not in A: continue
            j = A.index(x); g, w = T.of(m.group(1), j)
            if g <= 2.0 + least or A.count(x) > 1: todo.append((m.group(1), j)); continue
            a = s.index(nd.t.strip(), nd.a); B.setdefault((a, a + len(nd.t.strip())), []).append((x, w, 'PPCVRegister' if re.match(r'[lt]*_?v\d', x) else 'PPCCRRegister' if '_cr' in x else 'PPCXERRegister' if x.endswith('_xer') else 'PPCRegister'))
    for (a, b), X in B.items():
        t = s[a:b]
        if not re.match(r'f_sub_[0-9A-F]{8}\([^;]*\);$', t): continue
        X = sorted(set(X)); u = re.sub(r'(?<=, )(%s)(?=[,)])' % '|'.join(re.escape(x[0]) for x in X), r'u_\1', t)
        E.append((a, b, ''.join('%s u_%s = %s; ' % (y, x, x) for x, w, y in X) + u + ''.join(' %s = u_%s;' % (x, x) for x, w, y in X if w))); k += len(X)
    return (W['edit'](s, E) if E else s), n
def i5326_seldom_registers_stay_in_context(root, least=0.15, only=None, vis=None):
    """A member built into a copy got every register it may touch as a local of the site: `t_v1 = ctx.v1; f_sub_X(.., t_v1, ..); ctx.v1 = t_v1;`. Where the member touches it only on seldom ways (its early way out does not),
    the load and the store ran for nothing: the member now gets `ctx.v1` itself, and a site inside it that uses the register much makes the local copy there. Exact: the local held what the context held; a
    hand-over `ctx.X = l_X` of a register that is the context's own does nothing, and nothing else in the member may name ctx.X. Runs behind every rule that reasons about locals."""
    W = _ns('W'); P = _ns('P'); n = c = 0
    for p in HOT(root):
        if only and p[-10:-2] not in only: continue
        s = rd(p); K = _sd_keys(W, P, s, vis, least)
        if not K: continue
        try: t, k = _sd_text(W, P, s, [x[1:] for x in K])
        except ValueError: print('5326: overlap in', p[-13:]); continue
        if k: wr(p, t); n += k; c += 1
    print('i5326_seldom_registers_stay_in_context: %d places (registers of %d copies)' % (n, c))
_NCALL = re.compile(r'(?<!\w)((?:__imp__)?sub_([0-9A-F]{8}))\(ctx, base\)')
_SH_SITE = re.compile(r'REX_CALL_INDIRECT_FUNC_AT\(0x([0-9A-F]{8}), (\d+), ')
_SH_CMP = re.compile(r'(cr\d)\.compare<(\w+)>\((.*?), (.*?)(?:, \w*xer\w*)?\)')
_SH_CC = re.compile(r'^(!?)(cr\d)\.(eq|lt|gt)$')
_SH_EX = re.compile(r'^__builtin_expect_with_probability\((!!)?(\(?)(.*?)(\)?), 1, ([\d.]+)\)$')
_SH_NOT = {'eq': 'ne', 'lt': 'ge', 'gt': 'le', 'ne': 'eq', 'ge': 'lt', 'le': 'gt'}
def _sh_dom(f):
    """immediate dominators of a function's nodes (Cooper, Harvey, Kennedy)"""
    N = f.nodes; order = []; seen = [False] * len(N); st = [(0, iter(N[0].succ))]; seen[0] = True
    while st:
        i, it = st[-1]; q = next(it, None)
        if q is None: order.append(i); st.pop()
        elif not seen[q.i]: seen[q.i] = True; st.append((q.i, iter(q.succ)))
    order.reverse(); num = {x: k for k, x in enumerate(order)}; D = {0: 0}; ch = True
    while ch:
        ch = False
        for x in order[1:]:
            n = None
            for p in N[x].pred:
                if p.i not in D: continue
                if n is None: n = p.i; continue
                a, b = n, p.i
                while a != b:
                    while num[a] > num[b]: a = D[a]
                    while num[b] > num[a]: b = D[b]
                n = a
            if D.get(x) != n: D[x] = n; ch = True
    return D
def _sh_cond(f, n):
    """(relation, left, right, type) of `if (crN.xx)`, its compare being the last writer of crN on the one way that leads there; None where that is not plain"""
    t = n.t; m = _SH_EX.match(t)
    if m: t = m.group(3)
    m = _SH_CC.match(t)
    if not m: return None
    r = _SH_NOT[m.group(3)] if m.group(1) else m.group(3); c = m.group(2); x = n
    for _ in range(60):
        if len(x.pred) != 1: return None
        x = x.pred[0]
        if x.k == 'S' and c + '.' in x.t:
            m = _SH_CMP.search(x.t)
            return (r, m.group(3), m.group(4), m.group(2)) if m and m.group(1) == c else None
    return None
def _sh_failed(c, out):
    """is this relation the failing side of a check: an index at or past its bound, a pointer that is null, a value that is one certain number, or not the one it should be; out: the place lies behind the
    function's return (the game's compiler put it there)"""
    r, a, b, t = c; u = t[0] == 'u'
    if re.match(r'^-?\d+$', b):
        v = int(b)
        if r == 'eq': return v != 0 or u
        if r == 'ne': return v != 0
        return r in ('ge', 'gt') and v >= 8
    return bool(re.match(r'^\w+\.\w+$', b)) and u and (r != 'lt' or out)
def _sh_behind(f, D, i):
    """does node i lie behind the function's return: under a label that only jumps from further up reach, the statement in front of it a jump or a return, and a return further up"""
    N = f.nodes
    while i:
        n = N[i]
        if n.k == 'L' and n.pred and N[i - 1].k in 'JR' and all(p.i < i for p in n.pred) and any(x.k == 'R' for x in N[:i]): return True
        i = D[i]
    return False
_SH_BIT = re.compile(r'^(\w+)\.u64 = \w+\.u64 \| (\d+);$')
def _sh_once(x):
    """does this arm start by setting one bit of a word in memory (the guard of a static object: made on the first pass and never again)"""
    b = None
    for _ in range(12):
        if x.k == 'S' and x.t:
            m = _SH_BIT.match(x.t)
            if m and int(m.group(2)).bit_count() == 1: b = m.group(1)
            elif b and re.search(r'STORE_D_U32\((?:REX_RQ\()?\w+\)?(?:\.u32)?, -?\d+, %s\.u32\)' % b, x.t): return True
            elif _NCALL.search(x.t) or 'INDIRECT' in x.t: return False
        elif x.k not in 'SLJ': return False
        if len(x.succ) != 1: return False
        x = x.succ[0]
    return False
def _sh_sites(f, site, failed):
    """[(site's node, the nearest check that failed on the way to it, which arm)] of a function"""
    out = []; D = None
    for n in f.nodes:
        if n.k != 'S' or not n.t: continue
        m = site.search(n.t)
        if not m or m.re is _SH_SITE and int(m.group(2)) >= 1000: continue
        if D is None: D = _sh_dom(f)
        i = n.i
        if i not in D: continue
        far = _sh_behind(f, D, i)
        while i:
            d = D[i]; c = f.nodes[d]
            if c.k == 'C' and len(c.succ) == 2 and c.succ[0] is not c.succ[1]:
                arm = next((k for k in (0, 1) if c.succ[k].i == i and len(c.succ[k].pred) == 1), None)
                if arm is not None and m.re is not _SH_SITE and _sh_once(c.succ[arm]): out.append((n, c, arm)); break
                w = _sh_cond(f, c) if arm is not None else None
                if w and failed(((w[0] if arm == 0 else _SH_NOT[w[0]]),) + w[1:], far): out.append((n, c, arm)); break
            i = d
    return out
def _sh_text(W, s, odds):
    eds = {}; n = 0
    for f in W['functions'](s):
        if 'REX_CALL_INDIRECT_FUNC_AT(' not in s[f.a:f.b]: continue
        for x, c, arm in _sh_sites(f, _SH_SITE, _sh_failed):
            t = _SH_SITE.sub(lambda m: m.group(0).replace('FUNC_AT(', 'FUNC_AT_COLD('), x.t)
            if t == x.t: continue
            eds[x.a] = (x.a, x.b, t); n += 1
            if odds:
                m = _SH_EX.match(c.t); e = m.group(3) if m else c.t; j = s.index('(', c.a); assert s[j + 1:c.b - 1] == c.t
                eds[j] = (j + 1, c.b - 1, '__builtin_expect_with_probability(%s, 1, %s)' % (e, '0.020' if arm == 0 else '0.980'))
    for a, b, t in sorted(eds.values(), reverse=True): s = s[:a] + t + s[b:]
    return s, n
def _sh_cold_form(root):
    """does this tree's shared header know the cold form of a pointer call"""
    P = _ns('P'); p = P['_pch'](root); return bool(p) and os.path.exists(p) and '#define REX_CALL_INDIRECT_FUNC_AT_COLD(' in rd(p)
def i5336_calls_behind_a_failed_check_are_cold(root, odds=False):
    """A call through a pointer that has no promoted target and stands behind a check that failed (an index at or past its bound, a pointer that is null, a value equal to one certain number or not the one it
    should be) is the rare case by the code's own words: it goes through 530's stub, which keeps every register, so the usual way beside it need not. Universal: the shape of the code, nothing recorded. Exact: the
    same function is called with the same context."""
    W = _ns('W'); n = c = 0
    if not _sh_cold_form(root): print('i5336_calls_behind_a_failed_check_are_cold: 0 places (this tree has no cold form of a pointer call)'); return
    busy = _busy_sites(root) or ()
    for p in HOT(root):
        s = rd(p)
        if 'REX_CALL_INDIRECT_FUNC_AT(' not in s: continue
        try: t, k = _sh_text(W, s, odds)
        except W['Unsupported']: continue
        for a, b in busy:      # a call the census found busy is not rare, whatever the check says
            x = 'REX_CALL_INDIRECT_FUNC_AT%s(0x' + a + ', %s, ' % b
            if x % '_COLD' in t and x % '_COLD' not in s: k -= t.count(x % '_COLD'); t = t.replace(x % '_COLD', x % '')
        if k: wr(p, t); n += k; c += 1
    print('i5336_calls_behind_a_failed_check_are_cold: %d places in %d copies' % (n, c))
_SH_ODDS = re.compile(r'__builtin_expect_with_probability\((.*), 1, ([\d.]+)\)$', re.S)
def _marked_rare(f):
    """for every statement the largest product over the ways that lead to it, where only a test counts that the text itself marks ([[likely]], [[unlikely]], 0.98, 0.050: a promoted call's guard, a measured
    test): an undecided test, a loop's way back or a switch is taken as always. Below 0.13 a statement is rare on every way."""
    import heapq
    n = len(f.nodes); E = []
    for x in f.nodes:
        if x.k == 'C' and len(x.succ) == 2 and x.succ[0] is not x.succ[1]:
            m = _SH_ODDS.search(x.t or ''); p = .95 if x.hint > 0 else .05 if x.hint < 0 else float(m[2]) if m and m[2] in ('0.98', '0.980', '0.050', '0.05') else None
            a, b = (p, 1 - p) if p is not None else (1, 1); E.append([(x.succ[0].i, 1 if a > .5 else a), (x.succ[1].i, 1 if b > .5 else b)])
        else: E.append([(q.i, 1) for q in x.succ])
    d = [0] * n; d[0] = 1; H = [(-1, 0)]
    while H:
        v, i = heapq.heappop(H)
        if -v < d[i]: continue
        for j, p in E[i]:
            if -v * p > d[j]: d[j] = -v * p; heapq.heappush(H, (v * p, j))
    return d
def _busy_sites(root):
    """app/indirect_busy.txt (tools/indirect_busy.py, from the census of indirect calls the port makes for its promotions): the busy call sites that are neither promoted nor in the list without a cache;
    None: no such list"""
    p = root + '/app/indirect_busy.txt'
    if not os.path.isfile(p): return None
    return {(l.split()[0].upper(), int(l.split()[1])) for l in rd(p).split('\n') if re.match(r'[0-9A-Fa-f]{8} \d+', l)}
def i5342_calls_without_a_promotion_are_cold(root, least=0.6):
    """The base promotes the pointer calls that are busy and lists the busy ones with many targets (no cache); a call left in the plain form is none of them. Where it stands on a rare way of its function it goes
    through 530's stub, which keeps every register. Rare: on every way a test the text marks as seldom; or, when the tree has app/indirect_busy.txt (the census's busy sites that no list names: the call is not
    among them), expected in fewer than six of ten runs by the tree's own odds. (The first form went by the odds alone and took one call that runs 334 times a frame.) A tree without any promoted call is left alone.
    Exact: the same function with the same context."""
    W = _ns('W'); P = _ns('P'); n = c = u = 0; H = [(p, rd(p)) for p in HOT(root)]; busy = _busy_sites(root)
    if not any('REX_PROMOTED_IS(' in rd(p) for p in (globals().get('EVERY') or HOT)(root)): print('i5342_calls_without_a_promotion_are_cold: 0 places (no promoted calls in this tree)'); return
    if not _sh_cold_form(root): print('i5342_calls_without_a_promotion_are_cold: 0 places (this tree has no cold form of a pointer call)'); return
    for p, s in H:
        if 'REX_CALL_INDIRECT_FUNC_AT(' not in s: continue
        try: F = W['functions'](s)
        except W['Unsupported']: continue
        eds = []
        for f in F:
            if 'REX_CALL_INDIRECT_FUNC_AT(' not in s[f.a:f.b]: continue
            fr = P['freq'](f); d = _marked_rare(f)
            for x in f.nodes:
                m = _SH_SITE.search(x.t) if x.k == 'S' and x.t else None
                if not m or int(m.group(2)) >= 1000 or fr[x.i] >= least: continue
                if d[x.i] >= .13:
                    if busy is None or (m.group(1).upper(), int(m.group(2))) in busy: continue
                    u += 1
                eds.append((x.a, x.b, x.t.replace('FUNC_AT(', 'FUNC_AT_COLD(')))
        if not eds: continue
        for a, b, t in sorted(eds, reverse=True): s = s[:a] + t + s[b:]
        wr(p, s); n += len(eds); c += 1
    print('i5342_calls_without_a_promotion_are_cold: %d places in %d copies (%d by the census%s)' % (n, c, u, '' if busy is not None else ', which this tree has no list of'))
def _listed_rare(root, name, least, tail):
    W = _ns('W'); P = _ns('P'); n = c = 0
    if not _sh_cold_form(root): print('%s: 0 places (this tree has no cold form of a pointer call)' % name); return
    for p in HOT(root):
        s = rd(p)
        if 'REX_CALL_INDIRECT_FUNC_AT_NC(' not in s: continue
        try: F = W['functions'](s)
        except W['Unsupported']: continue
        eds = []
        for f in F:
            if 'REX_CALL_INDIRECT_FUNC_AT_NC(' not in s[f.a:f.b]: continue
            fr = P['freq'](f); d = _marked_rare(f)
            for x in f.nodes:
                m = re.search(r'REX_CALL_INDIRECT_FUNC_AT_NC\(0x[0-9A-F]{8}, (\d+), ', x.t) if x.k == 'S' and x.t else None
                if m and (int(m.group(1)) >= 1000) == tail and fr[x.i] < least and d[x.i] < .13: eds.append((x.a, x.b, x.t.replace('FUNC_AT_NC(', 'FUNC_AT_COLD(')))
        if not eds: continue
        for a, b, t in sorted(eds, reverse=True): s = s[:a] + t + s[b:]
        wr(p, s); n += len(eds); c += 1
    print('%s: %d places in %d copies' % (name, n, c))
def i5346_listed_calls_on_rare_ways(root, least=0.13):
    """5342 for the calls of the list of busy ones with many targets (the NC form): where one stands on a way that the tree's own odds call rare (expected in fewer than 0.13 runs of its function), it goes
    through 530's stub, which keeps every register. Exact: the same function with the same context; the stub looks its target up as the NC form does (rex_call_target_kept_c: RexCallTarget)."""
    _listed_rare(root, 'i5346_listed_calls_on_rare_ways', least, False)
_ARL = re.compile(r'\} else if \(REX_PROMOTED_IS\(ctr\.u32, 0x([0-9A-F]{8})u\)\) \[\[unlikely\]\] \{')
def _later(root, name, rare=None):
    """`if (target == A) {A} else if (target == B) {B(ctx, base)} else {call the target}`: the arm for B is there to save the table look-up. The hand-over in front of an unknown target covers every function, B too, so without B's
    test the last arm calls the very same function with the same context."""
    n = 0; C = set()
    for p in HOT(root):
        s = rd(p)
        if not _ARL.search(s): continue
        L = s.split('\n'); ch = False
        for i, l in enumerate(L):
            if not _ARL.search(l) or not re.match(r'\s*if \(', l): continue
            c = l.rstrip('\r'); e = l[len(c):]; q = c.rfind('} else [[unlikely]] {')
            if q < 0 or 'REX_CALL_INDIRECT_FUNC_AT_COLD(' not in c[q:]: continue
            for m in reversed(list(_ARL.finditer(c))):
                a = m.group(1); d = 1; j = m.end()
                while d and j < len(c): d += (c[j] == '{') - (c[j] == '}'); j += 1
                t = c[m.end():j - 1]
                if d or not re.match(r' else\b', c[j:]) or not re.search(r'(?<!\w)sub_%s\(ctx, base\);' % a, t) or 'f_sub_' in t or 'goto' in t or 'return' in t.replace('if (s.Open()) return;', '').replace('if (s.Stopped()) return;', ''): continue
                if rare and not rare(a): continue
                c = c[:m.start()] + c[j - 1:]; n += 1; ch = True; C.add(p)
            L[i] = c + e
        if ch: wr(p, '\n'.join(L))
    print('%s: %d places in %d copies' % (name, n, len(C)))
def _sampled(root):
    """{function: the samples the tree's own lists give it} ('N console samples', '(N samples'); None where the tree brings no such list"""
    S = {}; seen = False; raw = root if os.path.exists(root + '/app/src/cpu/hot/localized_bulk.txt') else os.environ.get('W_RAW', root)
    for x in ('localized_bulk', 'localized', 'hand'):
        p = raw + '/app/src/cpu/hot/%s.txt' % x
        if not os.path.exists(p): continue
        for l in rd(p).split('\n'):
            m = re.match(r'(?:sub_)?([0-9A-F]{8})\b(.*)', l)
            if not m: continue
            k = re.search(r'(\d+) console samples', m.group(2)); seen |= k is not None
            S[m.group(1)] = max(S.get(m.group(1), 0), int(k.group(1)) if k else 1 << 30)
    return S if seen else None
def i5356b_rare_later_targets_without_a_guard(root):
    """5356 only for a target that the tree's own list of busy functions does not hold, or holds with one console sample at most: a later target that is called often keeps its short way"""
    S = _sampled(root)
    if S is None: print('i5356b_rare_later_targets_without_a_guard: 0 places (the tree brings no list with samples)'); return
    _later(root, 'i5356b_rare_later_targets_without_a_guard', lambda a: S.get(a, 0) <= 1)
_CA_RO = None
def _ro_range(root):
    """(first, end) of the image's .rdata, from the image itself; None without one"""
    path = globals().get('IMAGE_PATH')
    if not path: return _CA_RO
    import io
    tools = os.path.dirname(os.path.dirname(os.path.abspath(globals().get('__file__') or 'x')))   # (batch9/ lies in tools/)
    if tools not in sys.path: sys.path.insert(0, tools)
    import guest_image, ro_constants
    with io.open(path, 'rb') as f: data = f.read()
    try: R, _ = ro_constants.read_only_ranges(data, guest_image.gen_image_base(root + '/app/generated'))
    except SystemExit as e: raise RuntimeError(str(e))
    return max(R, key=lambda r: r[1] - r[0]) if R else None
_TSL = re.compile(r'^\t(l_r\d+|r\d+)\.u64 = (?:REX_VALUE_LOAD\()?REX_LOAD_(?:D_U32\(REX_RQ[EZ]?\((l_r\d+|r\d+)(?:, \d+)?\), (\d+)\)|U32\((l_r\d+|r\d+)\.u32(?: \+ (\d+))?\))\)?;[ \t\r]*$')
_TCT = re.compile(r'^\tctr\.u64 = (l_r\d+|r\d+)\.u64;[ \t\r]*$')
_TCL = re.compile(r'REX_CALL_INDIRECT_FUNC_AT(_NC)?\((0x[0-9A-F]{8}), (\d+), ctr\.u32\);')
_TNO = re.compile(r'STORE|SAVE|\bsub_|_sub_|BARRIER|barrier|INTERLOCKED|goto|return|INDIRECT|Native|__imp__|memcpy|memset|Bulk|BULK|\{|\}')
_TST = {
 '': ('''// batch 9, idea 5357: a site's word may stand for the object's class table instead of the function's address: the slot is read when the word does not know the table
[[gnu::noinline, gnu::cold]] inline PPCFunc* RexSiteFindTable(uint64_t* slot, uint32_t table, uint32_t d, PPCContext& ctx, uint8_t* base) {
  const uint32_t t = REX_LOAD_U32(table + d);
  PPCFunc* const f = RexSiteFind(slot, t, ctx, base);
  const uint64_t word = __atomic_load_n(slot, __ATOMIC_RELAXED);
  if ((uint32_t)word == t && t != 0 && table - 0x%08Xu < 0x%Xu) __atomic_store_n(slot, (word & 0xFFFFFFFF00000000ull) | table, __ATOMIC_RELAXED);
  return f;
}
'''),
 '_NC': ('''// batch 9, idea 5358: the shared words know a slot of a read-only class table too, by its address + 1 (no address of a function, which is a multiple of 4: one word cannot mean both)
[[gnu::noinline, gnu::cold]] inline void RexCallSlotMiss(PPCContext& ctx, uint8_t* base, uint32_t k) {
  const uint32_t t = REX_LOAD_U32(k - 1);
  PPCFunc* const f = rex_target_function_(t, ctx, base);
  const uint64_t word = __atomic_load_n(&rex_targets[rex_target_place_(t)], __ATOMIC_RELAXED);
  if ((uint32_t)word == t && t != 0 && (k & 3) == 1 && k - 0x%08Xu < 0x%Xu) __atomic_store_n(&rex_targets[rex_target_place_(k)], (word & 0xFFFFFFFF00000000ull) | k, __ATOMIC_RELAXED);
  f(ctx, base);
}
[[gnu::noinline]] inline void RexCallSlot(PPCContext& ctx, uint8_t* base, uint32_t k) {
  const uint64_t word = __atomic_load_n(&rex_targets[rex_target_place_(k)], __ATOMIC_RELAXED);
  if ((uint32_t)word == k) [[likely]] return rex_word_function_(word)(ctx, base);
  return RexCallSlotMiss(ctx, base, k);
}
#define REX_CALL_INDIRECT_SLOT_AT(function, site, x, d) RexCallSlot(ctx, base, (uint32_t)(x) + ((d) + 1u))
''')}
def _table_macros(root, kinds, ro):
    """puts the helpers and REX_CALL_INDIRECT_TABLE_AT behind the pch's own macro; False where the pch has another form of it"""
    p = root + '/app/generated/renut_pch.h'; s = rd(p); a = '#define REX_CALL_INDIRECT_FUNC_AT(function, site, x)'; i = s.find(a, s.find('rex_target_function_(')); e = '  } while (0)\n'
    if i < 0 or 'PPCFunc* RexSiteFind(' not in s[:i] or 'rex_target_place_' not in s[:i]: return False
    j = s.index(e, i) + len(e); M = s[i:j]; out = ''
    if '' in kinds and 'RexSiteFindTable' not in s:
        old = [c for c in ('RexSiteFind(&rex_site_cache_, rex_site_t_, ctx, base)', 'REX_SITE_MISS_(rex_site_cache_, rex_site_t_, ctx, base)') if M.count(c) == 1]   # (5418 has a name of its own for it)
        if len(old) != 1: return False
        out += _TST[''] % ro + M.replace(a, '#define REX_CALL_INDIRECT_TABLE_AT(function, site, x, d)').replace(old[0], 'RexSiteFindTable(&rex_site_cache_, rex_site_t_, (d), ctx, base)')
    if '_NC' in kinds and 'RexCallSlot(' not in s: out += _TST['_NC'] % ro
    s = s[:j] + out + s[j:]
    for k, w in (('', 'TABLE'), ('_NC', 'SLOT')):
        if k in kinds: s = s.rstrip('\n') + '\n#ifndef REX_CALL_INDIRECT_%s_AT  // (batch 9, ideas 5357 and 5358: no words to ask: the slot is read and its function called, as ever)\n#define REX_CALL_INDIRECT_%s_AT(function, site, x, d) do { const uint32_t rex_slot_t_ = REX_LOAD_U32((uint32_t)(x) + (d)); REX_CALL_INDIRECT_FUNC_AT%s(function, site, rex_slot_t_); } while (0)\n#endif\n' % (w, w, k)
    wr(p, s); return True
def _by_table(root, name, kinds):
    ro = _ro_range(root)
    if not ro: print('%s: 0 places (no image given)' % name); return
    ro = (ro[0], ro[1] - ro[0]); W = _ns('W'); n = 0; C = 0; out = []; why = collections.Counter()
    for p in HOT(root):
        s = rd(p)
        if not any('REX_CALL_INDIRECT_FUNC_AT%s(' % k in s for k in kinds): continue
        try: F = W['functions'](s)
        except W['Unsupported']: continue
        ed = []; num = max([int(k) for k in re.findall(r'\brex_tb_(\d+);', s)], default=0)      # (5357 and 5358 may meet in one function)
        for f in F:
            for x in f.nodes:
                m = _TCL.search(x.t) if x.k == 'S' and x.t else None
                if not m or (m.group(1) or '') not in kinds or int(m.group(3)) >= 1000 or x.t.count('ctr') != 1: continue
                # back over the straight statements: ctr = R; R = load(T + d)
                r = q = None; y = x; c = None; mid = []
                for _ in range(16):
                    if len(y.pred) != 1 or len(y.pred[0].succ) != 1: break
                    y = y.pred[0]; t = y.t or ''
                    if y.k != 'S' or not t: continue
                    z = _TCT.match('\t' + t.strip())
                    if r is None and z: r = z.group(1); c = y; continue
                    if r is not None:
                        q = _TSL.match('\t' + t.strip())
                        if q and q.group(1) == r: break
                        q = None
                        if re.search(r'(?<![\w.])%s\b' % r, t): break
                    if _TNO.search(t) or 'ctr' in t: break
                    if r is None: mid.append(t)
                if not q: why['no slot'] += 1; continue
                T = q.group(2) or q.group(4); d = int(q.group(3) or q.group(5) or 0)
                if any(re.search(r'(?<![\w.])%s\b' % r, t) for t in mid): why['handed over'] += 1; continue
                # nobody reads R or ctr behind the call
                bad = False
                for g in (r, 'ctr'):
                    seen = set(); w = [z for z in x.succ]; rx = re.compile(r'(?<![\w.])%s\b' % g); own = re.search(r'PPCRegister(?:& )?%s\b|PPCRegister& %s\b' % (g, g), s[f.a:s.index('{', f.a)]) is not None if hasattr(f, 'a') else True
                    if g == r and re.search(r'(?<![\w.])%s = ctx\.' % r, x.t[m.end():]): continue
                    while w and not bad:
                        z = w.pop()
                        if z.i in seen: continue
                        seen.add(z.i); t = z.t or ''
                        if not z.succ and g[:2] == 'l_': bad = True; break
                        if rx.search(t):
                            k = re.match(r'(?:\{ *)?%s(?:\.[us]64)? = (.*)$' % g, t.strip())
                            if not k or rx.search(k.group(1)): bad = True; break
                            continue
                        w += z.succ
                if bad: why['read behind'] += 1; continue
                num += 1; v = 'rex_tb_%d' % num
                ed.append((y.a, y.b, 'uint32_t %s; %s = %s.u32;' % (v, v, T))); ed.append((c.a, c.b, '// (ctr: the class table is asked)'))
                k = x.a + m.start(); e = x.a + m.end(); assert s[k:e] == m.group(0)
                ed.append((k, e, 'REX_CALL_INDIRECT_%s_AT(%s, %s, %s, %du);' % ('SLOT' if m.group(1) else 'TABLE', m.group(2), m.group(3), v, d))); n += 1
        if ed: out.append((p, s, ed))
    if not out: print('%s: 0 places' % name); return
    if not _table_macros(root, kinds, ro): print('%s: 0 places (this tree has another form of the call)' % name); return
    for p, s, ed in out:
        for a, b, t in sorted(ed, reverse=True): s = s[:a] + t + s[b:]
        wr(p, s); C += 1
    print('%s: %d places in %d copies %s' % (name, n, C, dict(why)))
def i5357_site_word_by_class_table(root):
    """A virtual call that is not promoted reads the object's class table, loads the slot, compares the function's address with the site's word. The word may as well hold the table: the table is asked and the slot is
    read only when the word does not know it. Kept only for tables in the image's read-only data, whose slot cannot change; the words are emptied together when a function is replaced (Memory::SetFunction), as ever.
    Exact: the same function. (In the recordings a site that sees one function sees one table.)"""
    _by_table(root, 'i5357_site_word_by_class_table', ('',))
def i5358_shared_words_by_slot(root):
    """5357 for the calls with many targets, which have no word of their own: the shared words are asked by the slot's address"""
    _by_table(root, 'i5358_shared_words_by_slot', ('_NC',))
def _sh_ops(x, y):
    """every vector ONE instruction makes of x then y (trn, zip, uzp, ext, dup, rev64, ins): the lanes as numbers of the pair, 0 to 3 of x and 4 to 7 of y"""
    o = [(0, 4, 2, 6), (1, 5, 3, 7), (0, 4, 1, 5), (2, 6, 3, 7), (0, 2, 4, 6), (1, 3, 5, 7), (1, 2, 3, 4), (2, 3, 4, 5), (3, 4, 5, 6)]
    if x == y: o = [tuple(k & 3 for k in v) for v in o] + [(k,) * 4 for k in range(4)] + [(1, 0, 3, 2)]
    for i in range(4):
        for j in range(4):
            if x != y or i != j: v = [0, 1, 2, 3]; v[i] = j if x == y else 4 + j; o.append(tuple(v))
    return o
_SHC = {}
def _sh_two(M):
    """((p, q, lanes), (r, lanes)): the first permute is of p and q (0 = a, 1 = b), the second of its result and r (0, 1, or 2 = itself again); None where one instruction makes the lanes M (0 to 3 of a, 4 to 7 of b) or two do not"""
    if M not in _SHC:
        V = {0: (0, 1, 2, 3), 1: (4, 5, 6, 7)}; get = lambda x, y, k: tuple((x + y)[n] for n in k)
        one = [((p, q, k), get(V[p], V[q], k)) for p in V for q in V for k in _sh_ops(p, q)]; r = None
        if M not in V.values() and all(v != M for _, v in one):
            best = None
            for t, v in one:
                for w in (2, 0, 1):
                    Y = v if w == 2 else V[w]
                    for sw in (0, 1):
                        for k in _sh_ops(2, w):
                            if get(*((Y, v) if sw else (v, Y)), k) != M: continue
                            c = (t[0] == t[1] or t[2] not in ((0, 4, 2, 6), (1, 5, 3, 7)), t[2] not in ((0,) * 4, (1,) * 4, (2,) * 4, (3,) * 4), w, sw, t, k)   # a trn serves two results: first
                            if best is None or c < best: best = c
            if best: r = (best[4], (best[2], best[3], best[5]))
        _SHC[M] = r
    return _SHC[M]
_SHR = re.compile(r'^(\s*const float32x4_t (\w+) = )__builtin_shufflevector\((\w+), (\w+), (\d), (\d), (\d), (\d)\);([ \t\r]*)$')
_SHK = '''// batch 10, idea 5359: the first of two permutes, whose result GCC does not see through (it would make one table look-up in a register pair of the two)
#if defined(__aarch64__) && !defined(_WIN32)
#define REX_SHUF_HALF(v) ({ float32x4_t rex_sh_ = (v); __asm__("" : "+w"(rex_sh_)); rex_sh_; })
#else
#define REX_SHUF_HALF(v) (v)
#endif
'''
def _sh_rule(root, name, one):
    n = m = C = 0
    for p in HOT(root):
        s = rd(p)
        if '__builtin_shufflevector(' not in s: continue
        L = s.split('\n'); T = {}; ch = False
        for i, l in enumerate(L):
            if l[:1] == '}' or l.startswith('loc_') or l.strip() == '{' or 'batch 10, idea 1813' in l: T = {}
            q = _SHR.match(l)
            if not q: continue
            V = (q.group(3), q.group(4)); M = tuple(int(q.group(k)) for k in range(5, 9))
            if V[0] == V[1]: M = tuple(x & 3 for x in M)
            if one != (V[0] == V[1] or max(M) < 4 or min(M) > 3): continue
            r = _sh_two(M)
            if not r: continue
            (x, y, k1), (w, sw, k2) = r; k = (V[x], V[y], k1); ind = re.match(r'\s*', l).group(0); L[i] = ''
            if k not in T: T[k] = '%s_t' % q.group(2); L[i] = '%sconst float32x4_t %s = REX_SHUF_HALF(__builtin_shufflevector(%s, %s, %d, %d, %d, %d));%s\n' % ((ind, T[k], V[x], V[y]) + k1 + (q.group(9),)); m += 1
            z = (T[k], T[k] if w == 2 else V[w]); z = z[::-1] if sw else z
            L[i] += '%s__builtin_shufflevector(%s, %s, %d, %d, %d, %d);%s' % ((q.group(1),) + z + k2 + (q.group(9),)); n += 1; ch = True
        if ch: wr(p, '\n'.join(L)); C += 1
    if n:
        p = root + '/app/generated/renut_pch.h'; s = rd(p)
        if 'REX_SHUF_HALF' not in s: wr(p, s.rstrip('\n') + '\n' + _SHK)
    print('%s: %d places in %d copies, %d first halves' % (name, n, C, m))
def i5359_two_permutes_for_a_table(root):
    """A shuffle of two vectors that no single instruction makes becomes a table look-up in a pair of registers (tbl {v14, v15}): two moves to form the pair, the table from memory, 9 cycles on the A57. GCC writes the pair in
    two halves, so to it the pair holds something from the function's first line on: it takes two registers all the way and is saved around every call, needed or not. Two permutes of 3 cycles (dup and ins, trn and zip)
    give the same four lanes, without a pair and without a table. Exact: moves of 32-bit lanes."""
    _sh_rule(root, 'i5359_two_permutes_for_a_table', False)
_NHS = re.compile(r'((?:ctx\.\w+(?:\.\w+)? = \w+(?:\.\w+)?; *)+)((?:REX_CARD_FLUSH\(\); *)?if \(!\(?(?:::banjo::hand::g_state\[[^\]]*\] == 2 \? )?::banjo::hand::n_\w+::Native(?:<[^()]*>)?\(ctx, base, s\))')
_NHR = re.compile(r'ctx\.(r\d+) = ((?:\w_)?r\d+);')
_NHD = r'^\t%s\.[su]64 = (?:((?:\w_)?r1)\.[su]64 \+ )?(-?\d+)u?;(?:[ \t]*//.*)?$'
_NHM = """#if defined(__SWITCH__) && !defined(REX_STACK_RANGE_OFF)  // batch 10, idea 5369: r1 + k for a hand native, r1 a clean number in the guest stack's range (REX_STACK_RANGE): the 32-bit sum is the 64-bit one
#define REX_FRAME_ARG(sp, k) ((sp).u32 + (u32)(k))
#else
#define REX_FRAME_ARG(sp, k) ((sp).u64 + (u64)(int64_t)(k))
#endif
"""
def _nh_from(L, i, x):
    """(r1's local or None, number): how line i's straight stretch made local x, or None"""
    rx = re.compile(r'(?<![\w.])%s\b' % re.escape(x)); d = re.compile(_NHD % re.escape(x)); seen = []
    for k in range(i - 1, max(-1, i - 40), -1):
        l = L[k]; m = d.match(l)
        if m:
            r = m.group(1)
            if r and any(re.search(r'(?<![\w.])%s(?:\.\w+)? (?:[-+*/&|^]|<<|>>)?= ' % r, t) for t in seen): return None
            return r, int(m.group(2))
        if l[:1] != '\t' or re.search(r'\bsub_|_sub_|INDIRECT|Native|goto|__imp__|\{|\}|\bif \(', l.replace('if (s.Stopped()) return;', '')): return None
        if rx.search(l) and re.search(r'(?<![\w.])%s(?:\.\w+)? (?:[-+*/&|^]|<<|>>)?= |[(,] ?%s[,)]' % (re.escape(x), re.escape(x)), l): return None
        seen.append(l)
    return None
def i5369_native_gets_numbers(root, frame=True):
    """`ctx.r3 = l_r3; .. if (!Native(ctx, base, s))` copies a union. To GCC's tree passes a union is memory, and every asm that writes memory (a trail note, a card, a loop's barrier) may have written it: the native's `ctx.r3.u32`
    was loaded back from the field stored a line before. As a number (`ctx.r3.u64 = l_r3.u64`) the value has a name at the store, and the native takes it from the register. An argument the same stretch made as r1 + k or as a
    constant is written as that, from one read of r1: the native's tests (does it overlap, does it wrap) fold where both sides lie in the frame. Exact: the same bits in the same fields (r1's range is REX_STACK_RANGE's)."""
    n = c = fr = 0
    for p in HOT(root):
        s = rd(p)
        if '::Native' not in s: continue
        L = s.split('\n'); ch = False
        for i, l in enumerate(L):
            if l[:1] != '\t' or '::Native' not in l: continue
            m = _NHS.search(l)
            if not m or not _NHR.search(m.group(1)): continue
            sp = None; first = l[:m.start()].strip() in ('', '{')
            def f(q):
                nonlocal sp, fr
                r, x = q.groups()
                if frame and first and x[-3:] != '_r1' and x != 'r1':
                    d = _nh_from(L, i, x)
                    if d and d[0] is None: return 'ctx.%s.s64 = %d;' % (r, d[1])
                    if d and (sp in (None, d[0])): sp = d[0]; fr += 1; return 'ctx.%s.u64 = REX_FRAME_ARG(rex_sp, %d);' % (r, d[1])
                return 'ctx.%s.u64 = %s.u64;' % (r, x)
            t = _NHR.sub(f, m.group(1))
            if sp:
                t = t.replace('ctx.r1.u64 = %s.u64;' % sp, 'ctx.r1.u64 = rex_sp.u64;'); t = 'const PPCRegister rex_sp = %s; REX_STACK_RANGE(rex_sp); ' % sp + t
                if l[:m.start()].strip() == '': t = '{ ' + t; L[i] = l[:m.start(1)] + t + l[m.end(1):] + ' }'
                else: L[i] = l[:m.start(1)] + t + l[m.end(1):]
            else: L[i] = l[:m.start(1)] + t + l[m.end(1):]
            n += 1; ch = True
        if ch: wr(p, '\n'.join(L)); c += 1
    if fr:
        p = _ns('P')['_pch'](root); s = rd(p)
        if 'define REX_FRAME_ARG(' not in s:
            k = s.index('#ifndef REX_CALL_INDIRECT_FUNC_AT_COLD') if '#ifndef REX_CALL_INDIRECT_FUNC_AT_COLD' in s else len(s)
            wr(p, s[:k] + _NHM + s[k:])
    print('i5369_native_gets_numbers: %d sites in %d copies, %d arguments in the frame' % (n, c, fr))
_TNA = re.compile(r'__asm__\("ldr %0, %1((?:\\n\\tstr %w?\d, \[%0\], #\d\\n\\tand %0, %0, #0x[0-9a-f]{16})+)\\n\\tstr %0, %1"\n(\s*): "=&r"\(p\), "\+m"\(c\.(trail|run_box)\)\n\s*: ((?:"r"\(\w+\)(?:, )?)+)\);')
def i5371_note_names_no_memory(root):
    """A trail note (rex/trail.h; the run-ahead's post, rex/runahead.h, has the same form) is one asm that names the context's ring pointer as memory it changes. It is assembly so that GCC `need not think that it writes the game's memory or registers`, but GCC's
    tree passes take every asm with a memory result as a write to everything: a register's value, the frame's words, a loaded field were unknown again behind each note. The pointer is loaded and stored by C++ now, and only the ring's
    word and the wrap are assembly, with no memory named (no code of the game's thread reads the ring). The store is volatile: the helper sees the place behind every note, as before. Exact: the same four instructions."""
    p = _ns('P')['_pch'](root); s = rd(p); n = 0
    def f(m):
        nonlocal n
        k = [int(x) for x in re.findall(r'str %w?(\d), \[%0\]', m.group(1))]
        if k != list(range(2, 2 + len(k))) or m.group(4).count('"r"') != len(k): return m.group(0)
        n += 1; t = re.sub(r'%(w?)(\d), \[', lambda q: '%%%s%d, [' % (q.group(1), int(q.group(2)) - 1), m.group(1)); w, c = m.group(2), 'c.' + m.group(3)
        return ('p = reinterpret_cast<uint64_t>(%s);  // batch 10, idea 5371\n  __asm__("%s"\n%s: "+&r"(p)\n%s: %s);\n  *const_cast<decltype(%s) volatile*>(&%s) = reinterpret_cast<decltype(%s)>(p);'
                % (c, t[4:], w, w, m.group(4), c, c, c))
    t = _TNA.sub(f, s)
    if n: wr(p, t)
    print('i5371_note_names_no_memory: %d forms of the note' % n)
def _fg(root):
    """REX_FORGET(): an empty asm that names the guest's memory as changed. No instruction; elsewhere than under the Switch's GCC nothing at all."""
    p = _ns('P')['_pch'](root); s = rd(p); k = '#ifndef REX_LOOP_BARRIER\n'
    if 'define REX_FORGET()' in s: return True
    if s.count(k) != 1: return False
    wr(p, s.replace(k, '#if defined(__SWITCH__) && defined(__GNUC__) && !defined(__clang__)  // batch 10, ideas 5375 to 5379: GCC\'s tree passes keep nothing worked out of a copy\'s registers over this place\n'
                    '#define REX_FORGET() __asm__("" : "+m"(*(uint8_t (*)[0x100000000ull])base))\n#else\n#define REX_FORGET() ((void)0)\n#endif\n' + k)); return True
def i5375_every_loop_head_forgets(root):
    """The loop barrier (an empty asm) stands where a loop could wait for another thread. It has a second effect: GCC's tree passes forget the copy's register locals there, so they carry nothing worked out in front of the loop
    into it (5372, which took that away, was 0.145 ms dearer at home). The other loops, those whose every turn calls or that load nothing, get it too. Exact: no instruction, no value."""
    n = c = 0
    if not _fg(root): return print('no loop barrier in the header')
    for p in HOT(root):
        s = rd(p); L = s.split('\n'); G = {}; F = []
        for i, l in enumerate(L):
            for x in re.findall(r'\bgoto (loc_\w+)', l): G.setdefault(x, []).append(i)
        end = len(L)
        ends = [i for i, l in enumerate(L) if l == '}'] + [end]
        out = []; k = 0
        for i, l in enumerate(L):
            out.append(l)
            while ends[k] < i: k += 1
            m = re.match(r'(loc_\w+):[ \t]*(?://.*)?$', l)
            if m and any(i < g < ends[k] for g in G.get(m.group(1), ())) and not re.search('REX_(?:LOOP_BARRIER|FORGET)', '\n'.join(L[i:i + 4])): out.append('\tREX_FORGET();'); n += 1
        if len(out) != len(L): wr(p, '\n'.join(out)); c += 1
    print('i5375_every_loop_head_forgets: %d heads in %d copies' % (n, c))
_CBH = re.compile(r'(?<![\w:])(?:sub_[0-9A-F]{8}\(ctx, base\)|REX_CALL_INDIRECT_FUNC_AT(?:_NC)?\([^;{}]*\)); (?=(?:\w_)?[rfv]\d+ = ctx\.)')
def i5376_nothing_kept_over_a_call(root):
    """Behind a real call, in front of the registers read back, an empty asm: to GCC's tree passes the copy's register locals may have changed there, so a sum or a mask worked out of them in front of the call is worked out again
    behind it and lies in no saved register and in no frame word over it (5324 does that for the address sums). Exact: no instruction, no value; the registers themselves stay where they are."""
    n = c = 0
    if not _fg(root): return print('no loop barrier in the header')
    for p in HOT(root):
        s = rd(p); t, k = _CBH.subn(lambda m: m.group(0) + 'REX_FORGET(); ', s)
        if k: wr(p, t); n += k; c += 1
    print('i5376_nothing_kept_over_a_call: %d calls in %d copies' % (n, c))
def _forget(root, name, f):
    n = c = 0
    if not _fg(root): return print('no loop barrier in the header')
    for p in HOT(root):
        s = rd(p); t, k = f(s)
        if k: wr(p, t); n += k; c += 1
    print('%s: %d places in %d copies' % (name, n, c))
def i5378_rare_arms_forget(root):
    """5375 at the start of every arm marked unlikely: what the arm needs of values worked out of registers it works out itself. Exact: no instruction, no value."""
    _forget(root, 'i5378_rare_arms_forget', lambda s: re.subn(r'(\[\[unlikely\]\] \{ )(?!REX_(?:LOOP_BARRIER|FORGET))', r'\1REX_FORGET(); ', s))
def _asm_text(L): return '__asm__(\n' + ''.join('    "%s\\n"\n' % x.replace('"', '\\"') for x in L).rstrip('\n') + ');\n'
def _clock_stub():
    S = ['stp x%d, x%d, [sp, #%d]' % (i, i + 1, 8 * i) for i in range(0, 18, 2)] + ['stp x18, x30, [sp, #144]'] + ['stp q%d, q%d, [sp, #%d]' % (2 * i, 2 * i + 1, 160 + 32 * i) for i in range(16)]
    n = 'rex_guest_ticks_kept'
    return _asm_text(['.pushsection .text.unlikely.%s,"axG",%%progbits,%s,comdat' % (n, n), '.p2align 4', '.weak ' + n, '.hidden ' + n, '.type %s, %%function' % n, n + ':', '.cfi_startproc', 'sub sp, sp, #672', '.cfi_def_cfa_offset 672']
                     + S + ['.cfi_offset 30, -520', 'bl rex_guest_ticks_c', 'str x0, [sp, #0]'] + [x.replace('stp', 'ldp') for x in S]
                     + ['add sp, sp, #672', '.cfi_def_cfa_offset 0', 'ret', '.cfi_endproc', '.size %s, .-%s' % (n, n), '.popsection'])
def i5397_seldom_clock_call_keeps_registers(root):
    """mftb reads the counter and works out the guest's ticks in place; past the clock's span (seldom: the runtime moves the line on long before) it calls Clock::QueryGuestTickCount, and every value of the function round it
    has to survive a C++ call there. The call goes through a stub that keeps every register but the answer's. Exact: the same function is asked, once, at the same place."""
    p = root + '/app/generated/renut_pch.h'; s = rd(p); a = re.search(r'(?m)^#define REX_QUERY_TIMEBASE\(\) rex::chrono::ReadGuestClock\(\)[^\n]*\n', s); k = 0
    if a and 'rex_guest_ticks_kept' not in s:
        new = ('#if defined(__SWITCH__) && defined(__aarch64__) && !defined(RENUT_CLOCK_CALL)  // batch 9 (5397): the runtime\'s answer by a call that keeps every register\n'
               + 'extern "C" [[gnu::used, gnu::noinline]] inline uint64_t rex_guest_ticks_c() { return rex::chrono::Clock::QueryGuestTickCount(); }  // (`used`: a link with LTO does not see that the asm needs the name)\n' + _clock_stub()
               + '[[gnu::always_inline]] inline uint64_t RexGuestTicks() {\n  uint64_t now, ticks;\n  __asm__ __volatile__("mrs %0, cntpct_el0" : "=r"(now));\n'
               + '  if (rex::chrono::GuestClockAt(*rex::chrono::g_guest_clock_line.load(std::memory_order_relaxed), now, ticks)) [[likely]] return ticks;\n'
               + '  register uint64_t rex_x0_ __asm__("x0");\n  __asm__ __volatile__("bl rex_guest_ticks_kept" : "=r"(rex_x0_) : : "x16", "x30", "cc", "memory");\n  return rex_x0_;\n}\n'
               + '#define REX_QUERY_TIMEBASE() RexGuestTicks()\n#else\n' + a.group(0) + '#endif\n')
        s = s[:a.start()] + new + s[a.end():]; wr(p, s); k = 1
    print('i5397_seldom_clock_call_keeps_registers: %d headers' % k)
def _card_asm(k, name=None):
    """k cards looked at together with the two linker scratch registers and one branch; the marks one after another behind the function's end"""
    cold = ''.join('%s:\\tadr x17, %df\\n\\tb RexQuietCardMark_%%w%d\\n' % ('8' if i == 0 else str(3 + i), 9 if i == k - 1 else 4 + i, i + 1) for i in range(k))
    look = '\\tlsr w16, %w1, #12\\n\\tlsr w17, %w2, #12\\n' + '\\tldrb w16, [%xB, x16]\\n\\tldrb w17, [%xB, x17]\\n\\torr w16, w16, w17\\n'.replace('B', str(k + 1))
    for i in range(3, k + 1): look += ('\\tlsr w17, %%w%d, #12\\n\\tldrb w17, [%%x%d, x17]\\n\\torr w16, w16, w17\\n' % (i, k + 1))
    a = 'abcd'[:k]
    return ('#define REX_CARD_ASM%d(%s) __asm__(".subsection 1\\n%s\\t.previous\\n%s\\tcbnz w16, 8b\\n9:" \\\n  : "+m"(*(unsigned char(*)[0x100000])base) : %s, "r"(base), "m"(*(const unsigned char(*)[])base) : "x16", "x17")\n'
            % (k, ', '.join(a), cold, look, ', '.join('"r"((%s))' % x for x in a)))
def i5399_a_groups_cards_are_one_look(root):
    """842i looks at two neighbouring store cards with one branch, in one asm; a group of three was that and a look of its own, a group of four two of them. Three and four go into one asm too: the third and fourth card's
    byte is ORed in with the same two scratch registers, one branch asks for all. Exact: the same bytes are read; a set card has all of its group marked, as 802 and 842i do for two (a mark on a clear card changes nothing
    but its group's byte, which costs a reader one look)."""
    p = root + '/app/generated/renut_pch.h'; s = rd(p); k = 0
    a = '#define REX_CARDS3(a, b, c) do { REX_CARD_ASM2(a, b); REX_CARD(c); } while (0)\n'; b = '#define REX_CARDS4(a, b, c, d) do { REX_CARD_ASM2(a, b); REX_CARD_ASM2(c, d); } while (0)\n'
    if s.count(a) == 1 and s.count(b) == 1 and '#define REX_CARD_ASM2(a, b) __asm__(' in s and 'REX_CARD_ASM3' not in s:
        s = s.replace(a, _card_asm(3) + '#define REX_CARDS3(a, b, c) REX_CARD_ASM3(a, b, c)\n').replace(b, _card_asm(4) + '#define REX_CARDS4(a, b, c, d) REX_CARD_ASM4(a, b, c, d)\n'); wr(p, s); k = 2
    print('i5399_a_groups_cards_are_one_look: %d macros' % k)
_WKH = re.compile(r'^(?:s\.Hit\(\d+\)|REX_LOOP_BARRIER(?:_W)?\(\)|REX_FORGET\(\)|REX_PF_\w+\(.*\)|REX_PREFETCH\w*\(.*\)|REX_NOP\w*\(.*\)|)\s*;?$', re.S)
_WKR = r'(?:l_|ll_)?(?:r|cr)\d+'
_WKL = re.compile(r'^(%s)\.u64 = (?:REX_VALUE_LOAD\()?REX_LOAD_(?:D_)?U32\((?:REX_RQ[EZ]?\((%s)(?:, \d+)?\), \d+|(%s)\.u32(?: \+ \d+)?)\)\)?;$' % (_WKR, _WKR, _WKR))
_WKC = re.compile(r'^(%s)\.compare<uint32_t>\((%s)\.u32, (?:(%s)\.u32|(\d+)), xer\);$' % (_WKR, _WKR, _WKR))
def _wk_dead(f, body, start, x):
    """nothing behind the loop reads x before a statement writes all of it. x a value of this function: a return ends its life; a reference (a parameter, or the context's own field): a call or a return reads it"""
    s = f.s; val = re.search(r'(?m)^\s*(?:PPCRegister|PPCCRRegister) %s(?:\{\}|;| = )' % x, s[body:f.b]) is not None
    rx = re.compile(r'(?<![\w.])%s\b' % x); wr_ = re.compile(r'(?:\{ )?%s\.(?:[us]64 = |compare<\w+>\()' % x); seen = set(); w = list(start)
    while w:
        z = w.pop()
        if z.i in seen: continue
        seen.add(z.i); t = z.t or ''
        if z is f.X or z.k in 'XR':
            if not val: return False
            continue
        if z.k not in 'LJ' and rx.search(t):
            m = wr_.match(t)
            if z.k == 'S' and m and not rx.search(t, m.end()) and t.count(';') == 1: continue
            return False
        if not val and z.k == 'S' and re.search(r'\bctx\b', t): return False
        w += z.succ
    return True
def _wk_loops(f):
    """(label, statements that count, condition, jump): the loops of one straight run"""
    for x in f.nodes:
        if x.k != 'C' or len(x.succ) != 2 or getattr(x, 'els', False): continue
        j = x.succ[0]
        if j.k != 'J' or not j.succ or j.succ[0].k != 'L' or j.succ[0].i >= x.i: continue
        h = j.succ[0]; B = []; q = h
        while len(q.succ) == 1 and q.succ[0].i > q.i and q.succ[0] is not x and q.succ[0].k == 'S': q = q.succ[0]; B.append(q)
        if q.succ != [x] or any(len(z.pred) != 1 for z in B) or len(x.pred) != 1: continue
        yield h, [t for t in (z.t.strip() for z in B) if not _WKH.match(t)], x, j
_WKA = re.compile(r'^(%s)\.[us]64 = ([^;]*);$' % _WKR)
def i5800_walk_nobody_reads(root):
    """`for (p = first; p != end; p = p->next);` with the count thrown away: a loop of one straight run that loads its pointer from its pointer, compares it, and writes nothing that is read behind it, goes; where the pointer
    is read behind it, it is the value the way out compared it with. So goes a loop that only steps a number nobody reads. Exact: no store, no call, no volatile load; every load's address comes from the turn before, so the
    loop is no wait for another thread's word; a list that never ends would never have left the loop."""
    W = _ns('W'); n = c = 0; why = collections.Counter()
    for p in HOT(root):
        s = rd(p); ed = []
        if '\n\tif (' not in s: continue
        for f in W['functions'](s):
            f.s = s
            for h, K, x, j in _wk_loops(f):
                L = {}; A = set(); cmp_ = None; ok = bool(K)
                for t in K:
                    m = _WKL.match(t)
                    if m: L[m[1]] = m[2] or m[3]; continue
                    m = _WKA.match(t)
                    if m and not re.search(r'LOAD|STORE|ctx|sub_|asm|[{}"]|TIMEBASE|CLOCK|\w+\((?=[^)]*&)|(?<![\w.])(?:base|s)\b', m[2]): A.add(m[1]); continue
                    m = re.match(r'^(%s)\.compare<u?int(?:32|64)_t>\([^;]*\);$' % _WKR, t)
                    if m and cmp_ is None: cmp_ = m; continue
                    ok = False; break
                if not ok or cmp_ is None or K[-1] != cmp_[0]: why['other work in it'] += 1; continue
                cr = cmp_[1]; q = _WKC.match(cmp_[0]); out = [x.succ[1]]
                if not re.fullmatch(r'!?%s\.(?:eq|lt|gt)' % cr, x.t.strip()): why['shape'] += 1; continue
                if L and (len(L) != 1 or [*L] != [*L.values()] or A & set(L)): why['more loads'] += 1; continue
                r = next(iter(L), None)
                if r and (not q or q[2] != r): why['more loads'] += 1; continue
                if not all(_wk_dead(f, f.a, out, v) for v in A | {cr}): why['read behind'] += 1; continue
                pre = ''
                if r and not _wk_dead(f, f.a, out, r):
                    if x.t.strip() != '!%s.eq' % cr or q[3] in A or q[3] == r: why['read behind'] += 1; continue
                    pre = '\n\t%s.u64 = %s;' % (r, q[3] + '.u32' if q[3] else q[4] + 'u')
                ed.append((h.b, j.b, '\n\t;  // (batch 9, 5800: a loop with nothing of it read behind it)' + pre)); n += 1
        if ed: wr(p, W['edit'](s, ed)); c += 1
    print('i5800_walk_nobody_reads: %d loops in %d copies %s' % (n, c, dict(why)))
def _r1_known(W, F):
    """[(member, node)]: the reloads `l_r1 = ctx.r1` that bring what l_r1 holds on every way, when a function called by a pointer gives r1 back as it got it (REX_R1_ASSUMED); one called by name only where the tree has the proof"""
    src = F[0].s if F else ''
    E = W['effect']; by = {f.name: f for f in F}; memo = {}; use = {}
    def tf(x):
        """(sure behind it, spoilt by it)"""
        if x.k not in 'SCR' or not x.t or 'r1' not in x.t and 'f_sub_' not in x.t and '(ctx' not in x.t: return 0, 0
        e = E(x.t); g = 'r1' in (e.st, e.ld); k = 'r1' in e.wr or 'r1' in e.wp or 'r1' in e.cw
        if re.search(r'(?<!\w)(?!f_)\w+\(ctx, base\)', x.t) and re.match(r'[^\n{}]*?\bl_r1 = ctx\.r1;', src[x.b:]): return 0, 1      # a function by name that is loaded back behind: tools/r1_preserve.py has no proof for it
        if e.call:
            if e.call[0] == 'm':
                f = by.get('sub_' + e.call[1][-8:]); return summ(f.name) if f else (0, 1)
            if e.call[0] == '?' and not re.match(r'^REX_\w+\(', x.t): return 0, 1
        return int(g and not k), int(k and not g)
    def flow(f, ent):
        n = len(f.nodes); I = [None] * n; I[0] = ent; w = [0]; T = [tf(x) for x in f.nodes]
        while w:
            i = w.pop(); o = 1 if T[i][0] else 0 if T[i][1] else I[i]
            for q in f.nodes[i].succ:
                v = o if I[q.i] is None else I[q.i] & o
                if v != I[q.i]: I[q.i] = v; w.append(q.i)
        return I
    def summ(nm):
        if nm in memo: return memo[nm]
        memo[nm] = (0, 1); f = by[nm]; a = flow(f, 0)[-1]; b = flow(f, 1)[-1]; memo[nm] = (a or 0, int(b == 0)); return memo[nm]
    out = []; order = []; seen = set()
    def post(nm):
        if nm in seen or nm not in by: return
        seen.add(nm)
        for m in re.findall(r'\bf_(sub_[0-9A-F]{8})\(ctx', by[nm].s[by[nm].a:by[nm].b]): post(m)
        order.append(nm)
    for f in F: post(f.name)
    called = {m for f in F for m in re.findall(r'\bf_(sub_[0-9A-F]{8})\(ctx', f.s[f.a:f.b])}
    for nm in reversed(order):
        f = by[nm]; I = flow(f, use.get(nm, 0) if nm in called else 0)
        for x in f.nodes:
            if I[x.i] is None or x.k not in 'SC' or not x.t: continue
            e = E(x.t)
            if e.call and e.call[0] == 'm': q = 'sub_' + e.call[1][-8:]; use[q] = use.get(q, 1) & I[x.i]
            if e.ld == 'r1' and I[x.i]: out.append((f, x))
    return out
_KRN = re.compile(r'(?<![\w.])((?:[lmt]_|ll_)?r\d+|rex_\w+_\d*|t\d+_\d*)\b')
_KRC = re.compile(r'(?<!f_)\bsub_[0-9A-F]{8}\(ctx|REX_CALL_IND|__imp__\w+\(ctx|Native\(')
def _over_calls(f):
    """the most integer values of a member that live over one of its calls (what is loaded back from the context behind the call not counted)"""
    N = f.nodes; ix = {}; U = []; D = []; C = []
    for x in N:
        t = (x.t or '') if x.k in 'SCRW' else ''; m = re.match(r'(?:\{ )?(?:const \w+ )?(\w+)(?:\.[us]64)? = ', t); d = m[1] if m and _KRN.fullmatch(m[1]) and 'f_sub' not in t else None; u = 0
        for y in _KRN.findall(t, m.end() if d else 0): u |= 1 << ix.setdefault(y, len(ix))
        U.append(u); D.append(~(1 << ix.setdefault(d, len(ix))) if d else -1)
        if x.k == 'S' and _KRC.search(t): C.append(x.i)
    if not C: return 0
    L = [0] * len(N); ch = True
    while ch:
        ch = False
        for i in range(len(N) - 1, -1, -1):
            o = 0
            for q in N[i].succ: o |= L[q.i]
            v = U[i] | (o & D[i])
            if v != L[i]: L[i] = v; ch = True
    m = 0
    for i in C:
        o = 0
        for q in N[i].succ: o |= L[q.i]
        k = i + 1
        while k < len(N) and N[k].k == 'S' and re.search(r' = ctx\.|REX_FORGET|STACK_RANGE', N[k].t):
            for y in re.findall(r'(\w+) = ctx\.', N[k].t):
                if y in ix: o &= ~(1 << ix[y])
            k += 1
        m = max(m, bin(o).count('1'))
    return m
def i5805_stack_pointer_kept_where_a_register_is_free(root, most=7):
    """Behind a call by a pointer the stack pointer is loaded back from the context, though the generated code goes on with its own r1 there (REX_R1_ASSUMED; 670 million such calls checked in the PC's verify
    build, none differed). Behind a call by name a reload stands only where tools/r1_preserve.py has no proof: it stays. Keeping it over the call takes one of
    the ten registers a call saves, and where they are all wanted GCC puts another value on the stack for it (520 took every place and lost). So only in a copy where the values that live over a call, the busiest member's on top of
    the function's own, leave one of the ten free (the context, the memory's base and r1 are the other three). Exact under the generated code's own assumption: the load brings what the register holds."""
    W = _ns('W'); n = c = 0
    for p in HOT(root):
        s = rd(p)
        if 'l_r1 = ctx.r1;' not in s: continue
        try: F = W['functions'](s)
        except W['Unsupported']: continue
        ed = {(x.a, x.b, '') for f, x in _r1_known(W, F) if x.t.strip() == 'l_r1 = ctx.r1;'}
        if not ed: continue
        O = {f.name[-8:]: _over_calls(f) for f in F}; own = O.pop(p[-10:-2], 0)
        if own + max(O.values(), default=0) > most: continue
        wr(p, W['edit'](s, sorted(ed))); n += len(ed); c += 1
    print('i5805_stack_pointer_kept_where_a_register_is_free: %d reloads in %d copies' % (n, c))
def _busy_calls(root):
    """app/busy_calls.txt (tools/busy_calls.py, from the hot copies' own block counts): [(caller, callee, weight)], the busiest first; None without the list"""
    p = root + '/app/busy_calls.txt'
    if not os.path.exists(p): return None
    q = [l.split() for l in rd(p).split('\n') if l.strip() and l[0] != '#']
    return sorted(((c, x, max(float(n) for n in v)) for c, x, *v in q if c != x), key=lambda t: (-t[2], t[0], t[1]))
_inline_calls = lambda t: _ns('P')['_inline_calls'](t); _in_a_ring = lambda G, a: _ns('P')['_in_a_ring'](G, a)      # (rule 541e asks as well)
def _names_of_their_own(body, mem, taken):
    """a callee's body and members {name: (declaration, definition)}, a member whose name another text has (taken(name, member)) under a name of its own, with the calls that say so; None when no name is free"""
    R = {}
    while True:
        put = lambda t: re.sub(r'\bf_(sub_[0-9A-F]{8})\(', lambda m: 'f_%s(' % R.get(m[1], m[1]), t); new = {R.get(y, y): (put(d[0]), put(d[1])) for y, d in mem.items()}
        bad = [y for y in mem if taken(R.get(y, y), new[R.get(y, y)])]
        if not bad: return put(body), new
        for y in bad:
            z = next((z for z in ('sub_%s%s' % (k, y[6:]) for k in ('8F', '8E', '8D', '8C', '8B')) if z not in new and z not in R.values() and not taken(z, None)), None)
            if z is None: return None
            R[y] = z
def _busy_calls_in(root, name, limit, room, own):
    Q = _busy_calls(root)
    if not Q: print('%s: 0 places (no app/busy_calls.txt)' % name); return
    P = _ns('P'); path = {p[-10:-2]: p for p in (P.get('EVERY') or P['HOT'])(root)}; hot = {p[-10:-2] for p in HOT(root)}; runs = {(c, x): v for c, x, v in Q}; every = collections.defaultdict(set)
    for c, x, _ in Q: every[c].add(x)
    def leads(a, b):
        seen = {a}; w = [a]
        while w:
            for z in every.get(w.pop(), ()):
                if z == b: return True
                if z not in seen: seen.add(z); w.append(z)
        return False
    down = {c: {x for x in v if not leads(x, c)} for c, v in every.items()}; order = []; seen = set(); known = {}; back = {}; n = made = copies = 0
    def post(c):
        if c in seen: return
        seen.add(c)
        for x in sorted(down.get(c, ())): post(x)
        if down.get(c): order.append(c)
    for c in sorted(down): post(c)
    bare = lambda t: re.sub(r'(?m)^\s*s\.Hit\(\d+\);[ \t]*\r?\n', '', t)
    def bodies(xs):
        """small_callees() of these copies alone"""
        keep = {k: P[k] for k in ('EVERY', 'HOT') if k in P}; P['EVERY'] = P['HOT'] = lambda r: [path[x] for x in xs]
        try: return P['small_callees'](root, limit, True, True, True, True)
        finally:
            P.pop('EVERY', None); P.update(keep)
    for c in order:
        if c not in path: continue
        want = sorted((x for x in down[c] if x in path), key=lambda x: (-runs[c, x], x)); new = [x for x in want if x not in known]; got = bodies(new); known.update({x: got.get(x) for x in new}); small = {x: known[x] for x in want if known[x]}
        s = rd(path[c]); h = P['Hdr'](s); P['touch'](h); P['freqs'](h); left = room; take = []
        for x in want:
            if x not in small or 'sub_' + x in h.by or 'sub_' + c in small[x][4]: continue
            sites = []
            for f in h.F:
                have = set(f.refs) | {e.ld for e in f.eff if e and e.ld}
                for m in P['RCALL'].finditer(s, f.a, f.b):
                    if m.group('x') != x: continue
                    at = m.start('ld') - 5; nd = next((q for q in f.nodes if q.a <= at < q.b), None)
                    if nd is not None: sites.append((f.en * f.fr[nd.i], x, m, have, f.name[-8:]))
            sites.sort(key=lambda q: -q[0])
            for q in sites[:3]:
                if small[x][2] <= left: left -= small[x][2]; take.append(q)
        ed = []; defs = []; ext = []; memb = {}; G = _inline_calls(s) if take else {}
        for x in sorted({q[1] for q in take}):
            body, decl, _, ex, mem = small[x]; mine = [q for q in take if q[1] == x]
            taken = lambda y, d: y in memb and memb[y] != d or y in h.by and (d is None or bare(s[slice(*P['def_span'](s, h.by[y]))]) != d[1]) or any('sub_' + q[1] == y for q in take)
            if any(taken(y, d) for y, d in mem.items()):
                q = _names_of_their_own(body, mem, taken) if own else None
                if q is None: continue
                body, mem = q
            new = _inline_calls('\n'.join('%s\n%s' % d for d in mem.values())); new[x] = set(re.findall(r'\bf_sub_([0-9A-F]{8})\(ctx', body)); G2 = {k: set(v) for k, v in G.items()}
            for y, v in new.items(): G2.setdefault(y, set()).update(v)
            for q in mine:
                if q[4] in G2: G2[q[4]].add(x)
            if any(_in_a_ring(G2, y) for y in new): continue      # (an inlined member that calls itself: no compiler takes it)
            G = G2
            regs = [r for r in decl if all(r in q[3] for q in mine)]; regs.sort(key=lambda r: ('fprvcx'.find(r[0]), int(re.sub(r'\D', '', r) or 0)))
            b = bare(P['CDECL'].sub(lambda m: ('\t' + m.group(3).strip() + '\n' if m.group(3) else '') if m.group(2) in regs else m.group(), body)); memb.update({y: d for y, d in mem.items() if y not in h.by})
            defs.append('template <class S>\n[[gnu::always_inline]] static inline void f_sub_%s(PPCContext& __restrict REX_CTX_NAME, uint8_t* base, [[maybe_unused]] S& s%s)' % (x, ''.join(', %s& l_%s' % (decl[r], r) for r in regs)) + ' {\n' + b.rstrip() + '\n}\n\n')
            ext += ex; made += c in hot
            for _, _, m, _, _ in mine:
                ld = ''.join(t for t in re.findall(r' l_\w+ = ctx\.\w+;| REX_STACK_RANGE\(l_r1\);', m.group('ld')) if not (t.startswith(' l_') and re.match(r' l_(\w+)', t).group(1) in regs) and not (t.startswith(' REX') and 'r1' in regs))
                ed.append((m.start(), m.end(), '{ if (s.Open()) return; %s%sf_sub_%s(ctx, base, s%s);%s if (s.Stopped()) return; }' % (m.group('st'), m.group('fl') or '', x, ''.join(', l_' + r for r in regs), ld))); n += c in hot
        if not ed: continue
        at = s.index('\nnamespace banjo::hot::n_'); at2 = min(P['def_span'](s, f)[0] for f in h.F); new = [t for t in dict.fromkeys(ext) if t not in s]
        if new: ed.append((at + 1, at + 1, '\n'.join(new) + '\n'))
        ed.append((at2, at2, '\n' + ''.join(d[0] + '\n' for d in memb.values()) + ''.join(d[1] + '\n\n' for d in memb.values()) + ''.join(defs)))
        if c in hot: copies += 1
        else: back[path[c]] = s      # (another process's copy: made here as well, for a caller of this process that builds it in; that process makes the same text)
        wr(path[c], P['edit'](s, sorted(ed))); known.pop(c, None)
    for q, s in back.items(): wr(q, s)
    print('%s: %d places, %d bodies in %d copies' % (name, n, made, copies))
def i5808_busy_calls_built_in(root, limit=700, room=1500):
    """541e builds small callees in by the estimate the text gives of how often a call runs. The calls the port's own counts name as busy (app/busy_calls.txt) are built in as well, up to `limit` statements a
    callee and `room` a caller, the busiest first; the callee may loop, hold a native's call and call members (P's i541k). Bottom up, so that a chain of calls grows together; a callee that comes back to its caller by
    the listed calls stays a call. Exact as 541e: the callee's own copy, statement for statement, with its write-backs; the stores in front of the call stay; a register the caller knows is handed over by reference.
    `all` in order.txt: it reads the callees as the rules in front of it left them, in every process."""
    _busy_calls_in(root, 'i5808_busy_calls_built_in', limit, room, False)
_CPF = re.compile(r'(?<![\w:.(&])((?:__imp__)?sub_[0-9A-F]{8})\(ctx, base\)|REX_CALL_GAME\(((?:__imp__)?sub_[0-9A-F]{8})\)')
_CPN = re.compile(r'(?:PPC\w+|static|const|bool|u?int\d+_t|u32|u64|\[\[|s\.\w+\(|REX_(?:CARD_RUN_DECL|FUNC_PROLOGUE|SSASR|STACK_RANGE|LOOP_LOCAL|LEAF_LOCAL|FORGET|LOOP_BARRIER|PF_|PREFETCH)|;|//)|\s*$')      # no work of the function's
def _cpf_macro(root):
    p = _ns('P')['_pch'](root); s = rd(p)
    if '#define REX_PF_CODE(' in s: return True
    wr(p, s.rstrip('\n') + '\n// batch 10, idea 5803: the first line of a function that is about to be called, brought to the second level cache (and its page to the TLB) while the caller works. RENUT_NO_CODE_PREFETCH: nothing\n'
       '#if defined(__SWITCH__) && defined(__aarch64__) && !defined(RENUT_NO_CODE_PREFETCH)\n#define REX_PF_CODE(f) __builtin_prefetch(reinterpret_cast<const void*>(&f), 0, 2)\n'
       '#define REX_PF_CODE3(f) do { const uintptr_t rex_f_ = reinterpret_cast<uintptr_t>(&f); __builtin_prefetch(reinterpret_cast<const void*>(rex_f_), 0, 2); __builtin_prefetch(reinterpret_cast<const void*>(rex_f_ + 64), 0, 2); __builtin_prefetch(reinterpret_cast<const void*>(rex_f_ + 128), 0, 2); } while (0)\n'
       '#else\n#define REX_PF_CODE(f) ((void)0)\n#define REX_PF_CODE3(f) ((void)0)\n#endif\n'); return True
def _cpf_sites(W, P, F, root, least, far):
    """[name]: the calls by name in the order of the text that the root's run makes with at least `least` odds, outside loops, with work or another call in front"""
    by = {f.name: f for f in F}; out = []; memo = {}
    class H: pass
    h = H(); h.F = F; h.by = by
    def loops(f):
        N = f.nodes; R = set()
        for x in N:
            for q in x.succ:
                if q.i <= x.i: R |= set(range(q.i, x.i + 1))
        return R
    def walk(f, en, d, depth):
        if f.name not in memo: memo[f.name] = (P['freq'](f), loops(f))
        fr, lo = memo[f.name]
        for x in f.nodes:
            if x.k not in 'SC' or not x.t: continue
            t = x.t; d += not _CPN.match(t); k = en * fr[x.i]
            if x.i in lo or k < least: continue
            m = re.search(r'\bf_(\w+)\(ctx, base, s', t)
            if m and m[1] in by and depth < 6 and by[m[1]] is not f: d = walk(by[m[1]], k, d, depth + 1); continue
            for m in _CPF.finditer(t):
                a = m[1] or m[2]
                if d >= far and a[-8:] != root and a not in out: out.append(a)
                d += far
        return d
    walk(by['sub_' + root], 1.0, 0, 0); return out
def _cpf_long(root, W, least=40):
    """the functions whose own body has at least `least` statements in its hot copy: longer than three lines of 64 bytes"""
    out = set()
    for p in HOT(root):
        s = rd(p); a = p[-10:-2]; i = s.find('f_sub_%s(PPCContext& __restrict REX_CTX_NAME, uint8_t* base, [[maybe_unused]] S& s) {' % a)
        if i >= 0 and len(re.findall(r'(?m)^\t[^\n]*;', s[i:s.index('\n}', i)])) - s.count(' = ctx.', i, s.index('\n}', i)) >= least: out.add('sub_' + a)
    return out
def _code_prefetch(root, name, least, far, most, lines=False, named=None):
    W = _ns('W'); P = _ns('P'); n = c = 0; long = _cpf_long(root, W) if lines else ()
    for p in HOT(root):
        s = rd(p); a = p[-10:-2]
        if not _CPF.search(s) or 'REX_PF_CODE' in s or named is not None and a not in named: continue
        try: F = W['functions'](s)
        except W['Unsupported']: continue
        f = next((f for f in F if f.name == 'sub_' + a), None)
        if f is None: continue
        L = [x for x in _cpf_sites(W, P, F, a, least, far) if named is None or x[-8:] in named[a]][:most]
        m = re.compile(r'(?m)^\tREX_FUNC_PROLOGUE\(\);[^\n]*\n').search(s, f.a, f.b)
        if not L or not m: continue
        wr(p, s[:m.end()] + '\t' + ' '.join('REX_PF_CODE%s(%s);' % ('3' if x.replace('__imp__', '') in long else '', x) for x in L) + '  // (batch 10, 5803)\n' + s[m.end():]); n += len(L); c += 1
    if n: _cpf_macro(root)
    print('%s: %d functions in %d copies' % (name, n, c))
def _once_calls(root):
    """app/once_calls.txt (tools/busy_calls.py --once): {caller: its callees that run about once a frame}; None without the list"""
    p = root + '/app/once_calls.txt'
    if not os.path.exists(p): return None
    out = {}
    for l in rd(p).split('\n'):
        x = l.split()
        if len(x) > 2 and re.fullmatch(r'[0-9A-F]{8}', x[0]) and re.fullmatch(r'[0-9A-F]{8}', x[1]): out.setdefault(x[0], set()).add(x[1])
    return out
def i5812_code_of_the_calls_made_once(root):
    """5803 by count: only a function that runs about once a frame finds its code gone from the caches when it is called (the console's samples: 143 cycles a run at its first word; 25 for one that runs 2 to 8 times, 2 for busier
    ones). app/once_calls.txt names the calls from such a function to such a function; the caller asks for their first lines at its entry, where twelve statements or another call stand in front. Without the list: nothing. A hint."""
    Q = _once_calls(root)
    if not Q: print('i5812_code_of_the_calls_made_once: 0 places (no app/once_calls.txt)'); return
    _code_prefetch(root, 'i5812_code_of_the_calls_made_once', 0, 12, 8, named=Q)
_SLOT_PLACE = '''// batch 10, idea 5809: the slots have words of their own (xmemory.cpp, beside rex_targets), placed by address / 4: slots stand next to each other, functions begin at multiples of 8
extern "C" __attribute__((visibility("hidden"))) uint64_t rex_slots[2048];
[[gnu::always_inline]] static inline uint32_t rex_slot_place_(uint32_t k) { return ((k ^ (k >> 11)) >> 2) & 2047u; }
[[gnu::always_inline]] static inline uint64_t rex_slot_word_(uint32_t k) { return *(const volatile uint64_t*)&rex_slots[rex_slot_place_(k)]; }
'''
def i5809_a_slots_own_word(root):
    """5358 keeps the slots of class tables among the 2,048 shared words, beside the functions. Their place there is the address / 8 (port 1551; a function begins at a multiple of 8), and slots are 4 bytes apart: of each pair one pushes
    the other out, and a busy function can stand in a slot's place too. The slots get 2,048 words of their own, placed by address / 4. Exact: a word is asked for its whole key as before; what is not found is looked up as before."""
    p = root + '/app/generated/renut_pch.h'; s = rd(p); name = 'i5809_a_slots_own_word'; q = root + '/sdk/src/system/xmemory.cpp'; a = '[[gnu::noinline, gnu::cold]] inline void RexCallSlotMiss('; k = 'rex_targets[rex_target_place_(k)]'
    if 'rex_slots[2048]' in s: print('%s: 0 places (done before)' % name); return
    if s.count(a) != 1 or s.count(k) != 2: print('%s: 0 places (no slots among the shared words)' % name); return
    if os.path.exists(q) and 'rex_slots[2048]' not in rd(q): print('%s: 0 places (the SDK has no rex_slots)' % name); return
    i = s.index(a); t = s[i:]; e = _SLOT_PLACE.replace('\n', '\r\n') if '\r\n' in s else _SLOT_PLACE
    t = t.replace('__atomic_load_n(&rex_targets[rex_target_place_(k)], __ATOMIC_RELAXED)', 'rex_slot_word_(k)').replace(k, 'rex_slots[rex_slot_place_(k)]')
    wr(p, s[:i] + e + t); print('%s: 2 places in 0 copies + pch' % name)
_KEPT_ASK = r'''    "\teor w16, w2, w2, lsr #10\n\tadrp x17, rex_targets\n\tand w16, w16, #0x3ff8\n\tadd x17, x17, :lo12:rex_targets\n\tldr x17, [x17, w16, uxtw]\n"  // batch 10, idea 5815: rex_target_word_, asked in front of the other stores
'''
_KEPT_GO = r'''    "\t.cfi_offset 30, -OFF\n\tmov x0, x27\n\tcmp w2, w17\n\tb.ne 2f\n\tadrp x16, RexSiteAnchor\n\tadd x16, x16, x17, asr #32\n\tblr x16\n1:\n"
'''
_KEPT_MISS = r'''"2:\n\tbl rex_call_target_kept_c\n\tb 1b\n\t.cfi_endproc\n"'''
def i5815_kept_stub_asks_itself(root):
    """The call behind a promoted site's guards (530) runs through three pieces of code: the stub (saves every register), rex_call_target_kept_c, RexCallTarget, which computes the word's place and loads it. The stub now loads the word itself,
    right behind the first of its 14 double stores: the load's wait lies under the other stores, two jumps and two pieces of code go, and only a word that is not the target's takes the old way.
    Exact: the same word by the same formula, compared as before; the target gets the same x0 (context), x1 (base) and a return address in the stub; x16 is in the asm's clobber list, x17 is saved before it is used."""
    p = root + '/app/generated/renut_pch.h'; s = rd(p); name = 'i5815_kept_stub_asks_itself'; nl = '\r\n' if '\r\n' in s else '\n'; t = s.replace('\r\n', '\n')
    if 'idea 5815' in t: print('%s: 0 places (done before)' % name); return
    forms = ('return *(const volatile uint64_t*)((const char*)rex_targets + (size_t)((t ^ (t >> 10)) & (2047u * 8u)));', 'uint64_t rex_targets[2048];', 'return (PPCFunc*)(rex_anchor_() + ((int64_t)word >> 32));',
             '  const uint64_t word = rex_target_word_(t);\n  if ((uint32_t)word == t) [[likely]] return rex_word_function_(word)(ctx, base);\n  return RexCallTargetMiss(ctx, base, t);\n', 'rex_call_target_kept_c(PPCContext& ctx, uint8_t* base, uint32_t t) { RexCallTarget(ctx, base, t); }')
    m = re.search(r'("rex_call_target_kept:\\n\\t\.cfi_startproc\\n\\tsub sp, sp, #(\d+)\\n\\t\.cfi_def_cfa_offset \2\\n"\n)((?:    "\\tstp [xq]\d+, [xq]\d+, \[sp, #\d+\]\\n"\n)+)    "\\t\.cfi_offset 30, -(\d+)\\n\\tmov x0, x27\\n\\tbl rex_call_target_kept_c\\n"\n'
                  r'((?:    "\\tldp [xq]\d+, [xq]\d+, \[sp, #\d+\]\\n"\n)+)    "\\tadd sp, sp, #\2\\n\\t\.cfi_def_cfa_offset 0\\n\\tret\\n\\t\.cfi_endproc\\n"\n', t)
    x = re.findall(r'    "\\tstp x16, x17, \[sp, #\d+\]\\n"\n', m.group(3)) if m else []
    if any(t.count(f) != 1 for f in forms) or not m or len(x) != 1 or m.group(3).replace('stp', 'ldp') != m.group(5) or 'bl rex_call_target_kept" : : "r"(a1), "r"(a2) : "x16", "x30", "cc", "memory"' not in t:
        print('%s: 0 places (the stub or the words have another form)' % name); return
    new = m.group(1) + x[0] + _KEPT_ASK + m.group(3).replace(x[0], '') + _KEPT_GO.replace('OFF', m.group(4)) + m.group(5) + r'    "\tadd sp, sp, #%s\n\t.cfi_def_cfa_offset 0\n\tret\n\t.cfi_def_cfa_offset %s\n"' % (m.group(2), m.group(2)) + '\n    ' + _KEPT_MISS + '\n'
    wr(p, (t[:m.start()] + new + t[m.end():]).replace('\n', nl)); print('%s: 1 place in 0 copies + pch' % name)
def i5816_asm_functions_once(root):
    """No gain, a repair. renut_pch.h defines whole functions in asm at file level; every file that includes it has them, and the object files' comdat groups leave one. With -flto the compiler writes the asm of all files into one text:
    `symbol rex_call_target_kept is already defined`, and the release build (LTO) does not link. Each of them now stands between `.ifndef NAME` and `.endif`. Without LTO the assembler sees the same text as before."""
    p = root + '/app/generated/renut_pch.h'; s = rd(p); name = 'i5816_asm_functions_once'; n = 0; out = []; at = 0
    for m in re.finditer(r'^__asm__\(', s, re.M):
        e = re.compile(r'\);[ \t]*(?://[^\n]*)?\r?$', re.M).search(s, m.end())
        if not e: continue
        t = s[m.end():e.start()]; k = re.search(r'\bREX_BULK_BEGIN_\("(\w+)"\)|%progbits, ?(\w+), ?comdat|@progbits, ?(\w+), ?comdat', t)
        if not k or '.ifndef' in t: continue
        f = k.group(1) or k.group(2) or k.group(3); out += [s[at:m.end()], '".ifndef %s\\n" ' % f, t, ' "\\n.endif\\n"']; at = e.start(); n += 1
    if n: wr(p, ''.join(out) + s[at:])
    print('%s: %d places in 0 copies + pch' % (name, n))
_CA_RO = None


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


i5311v_reloads_sink_where_nine_in_ten_do_without = _keep_reset_guard(i5311v_reloads_sink_where_nine_in_ten_do_without)
i5315_table_jump_in_one_asm = _keep_reset_guard(i5315_table_jump_in_one_asm)
i5322_carry_nobody_reads = _keep_reset_guard(i5322_carry_nobody_reads)
i5323_carry_struct_is_a_constant = _keep_reset_guard(i5323_carry_struct_is_a_constant)
i5325_halfword_swapped_in_64_bits = _keep_reset_guard(i5325_halfword_swapped_in_64_bits)
i5326_seldom_registers_stay_in_context = _keep_reset_guard(i5326_seldom_registers_stay_in_context)
i5336_calls_behind_a_failed_check_are_cold = _keep_reset_guard(i5336_calls_behind_a_failed_check_are_cold)
i5342_calls_without_a_promotion_are_cold = _keep_reset_guard(i5342_calls_without_a_promotion_are_cold)
i5346_listed_calls_on_rare_ways = _keep_reset_guard(i5346_listed_calls_on_rare_ways)
i5356b_rare_later_targets_without_a_guard = _keep_reset_guard(i5356b_rare_later_targets_without_a_guard)
i5357_site_word_by_class_table = _keep_reset_guard(i5357_site_word_by_class_table)
i5358_shared_words_by_slot = _keep_reset_guard(i5358_shared_words_by_slot)
i5359_two_permutes_for_a_table = _keep_reset_guard(i5359_two_permutes_for_a_table)
i5369_native_gets_numbers = _keep_reset_guard(i5369_native_gets_numbers)
i5371_note_names_no_memory = _keep_reset_guard(i5371_note_names_no_memory)
i5375_every_loop_head_forgets = _keep_reset_guard(i5375_every_loop_head_forgets)
i5376_nothing_kept_over_a_call = _keep_reset_guard(i5376_nothing_kept_over_a_call)
i5378_rare_arms_forget = _keep_reset_guard(i5378_rare_arms_forget)
i5397_seldom_clock_call_keeps_registers = _keep_reset_guard(i5397_seldom_clock_call_keeps_registers)
i5399_a_groups_cards_are_one_look = _keep_reset_guard(i5399_a_groups_cards_are_one_look)
i5800_walk_nobody_reads = _keep_reset_guard(i5800_walk_nobody_reads)
i5805_stack_pointer_kept_where_a_register_is_free = _keep_reset_guard(i5805_stack_pointer_kept_where_a_register_is_free)
i5809_a_slots_own_word = _keep_reset_guard(i5809_a_slots_own_word)
i5808_busy_calls_built_in = _keep_reset_guard(i5808_busy_calls_built_in)
i5812_code_of_the_calls_made_once = _keep_reset_guard(i5812_code_of_the_calls_made_once)
i5815_kept_stub_asks_itself = _keep_reset_guard(i5815_kept_stub_asks_itself)
i5816_asm_functions_once = _keep_reset_guard(i5816_asm_functions_once)

