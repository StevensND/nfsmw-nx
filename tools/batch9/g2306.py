"""tools/codegen_batch9.py: i2306 (agent G, 2026-12-27); HOT comes from the runner."""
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
    return Bodies(out, lines)   # (line_reader: a walk over them says which registers are the context's own)
import os, sys
if (TOOLS_ := os.path.dirname(os.path.dirname(os.path.abspath(__file__)))) not in sys.path: sys.path.append(TOOLS_)
from line_reader import REGT, REG, WFULL, WPART, WVEC, WCMP, WCMP2, INC, strip_cmt, Bodies, own, rw_here as rw   # what a line reads and writes (one reader for all rules)
FCALL = re.compile(r'\bf_sub_[0-9A-F]{8}\(ctx, base, s(?:, ([^;{}]*?))?\);')
LABEL = re.compile(r'^(loc_[0-9A-Za-z_]+|LOC\w*):')
GOTO = re.compile(r'\bgoto (\w+);')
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
_ST_INV = re.compile(r'^(\t+)BANJO_HOT_STORE_D_(U8|U16|U32|U64)_C\((\w+)\.u32, (-?\d+), (\w+)\.(\w+)\);(\r?)$')
def _dom_loops(B):
    """natural loops of the blocks: header -> set of blocks"""
    n = len(B); full = set(range(n)); dom = [set(full) for _ in B]; dom[0] = {0}; ch = True
    while ch:
        ch = False
        for q in range(1, n):
            P = [dom[p] for p in B[q].pred]; d = (set.intersection(*P) if P else set()) | {q}
            if d != dom[q]: dom[q] = d; ch = True
    R = {}
    for q in range(n):
        for h in B[q].succ:
            if h in dom[q]:
                body = {h}; st = [q]
                while st:
                    x = st.pop()
                    if x in body: continue
                    body.add(x); st += B[x].pred
                R.setdefault(h, set()).update(body)
    return R
def _invariant_stores(L):
    """line numbers of the store lines that some loop (of their body, or of a caller of the member they stand in) repeats with one address and one value"""
    BB = bodies(L); M = {n[-8:]: (a, b, par) for a, b, n, par in BB}; defs = {}; sets = {}   # line: what it may write
    for a, b, n, par in BB:
        D = {}
        for i in range(a, b):
            sets[i] = rw(L[i])[2]
            for x in sets[i]: D.setdefault(x, []).append(i)
        defs[n[-8:]] = D
    hit = set(); todo = []; done = set()
    def holds(fn, x, inva, at):
        """does x hold, in this body at line `at`, a constant or the value of an argument that never changes over the loop?"""
        a, b, par = M[fn]; D = defs[fn]; d = D.get(x, [])
        if not d: return x in inva
        if len(d) > 1 or d[0] > at: return False
        z = re.match(r'^\t%s\.s64 = -?\d+;' % x, L[d[0]])
        if z: return True
        z = re.match(r'^\t%s\.u64 = (\w+)\.u64;' % x, L[d[0]])
        return bool(z and z.group(1) in inva and not [t for t in defs[fn].get(z.group(1), []) if t < d[0]])
    def args(i, lo, test):
        """parameters of the member called in line i that hold loop-invariant values: test(register, line) for the caller's side"""
        c = FCALL.search(L[i]); g = re.search(r'f_sub_([0-9A-F]{8})\(ctx, base, s', L[i]).group(1)
        if g not in M: return None
        P = re.findall(r'PPCRegister& (\w+)', M[g][2]); A = [x.strip() for x in (c.group(1) or '').split(',')]; r = set()
        for pn, an in zip(P, A):
            for k in range(i - 1, lo - 1, -1):
                if an in sets.get(k, ()):
                    z = re.match(r'^\t%s\.u64 = (\w+)\.u64;' % an, L[k])
                    if z and test(z.group(1), k) or re.match(r'^\t%s\.s64 = -?\d+;' % an, L[k]): r.add(pn)
                    break
                if 'goto' in L[k] or LABEL.match(L[k]): 
                    if test(an, k): r.add(pn)
                    break
            else:
                if test(an, lo): r.add(pn)
        return g, frozenset(r)
    for a, b, n, par in BB:
        B, lab, ok = blocks(L, a, b, par)
        if not ok: continue
        for h, body in _dom_loops(B).items():
            W = set()
            for q in body:
                for i in range(B[q].a, B[q].b): W |= sets[i]
            for q in body:
                for i in range(B[q].a, B[q].b):
                    m = _ST_INV.match(L[i])
                    if m and m.group(3) not in W and m.group(5) not in W: hit.add(i)
                    if FCALL.search(L[i]) and not L[i].startswith('\tif'):
                        g = args(i, B[q].a, lambda x, k: x not in W)
                        if g: todo.append(g + (1,))
    while todo:
        g, inva, depth = todo.pop()
        if (g, inva) in done or depth > 3: continue
        done.add((g, inva)); a, b, par = M[g]
        for i in range(a, b):
            m = _ST_INV.match(L[i])
            if m and holds(g, m.group(3), inva, i) and holds(g, m.group(5), inva, i): hit.add(i)
            if FCALL.search(L[i]) and not L[i].startswith('\tif'):
                x = args(i, a, lambda y, k: holds(g, y, inva, k))
                if x and x[1]: todo.append(x + (depth + 1,))
    return hit
def i2306_store_repeated_by_a_loop(root):
    """`BANJO_HOT_STORE_D_U8_C(r28.u32, 8, r27.u8);` ("this set has changed", 1 into the same byte for each of n entries): a store whose address and value no turn of a loop round it changes, in the
    loop itself or in a member the loop calls -> `if (memory differs) store`: from the second turn on the value is there: a load and a test, no store, no card's address, load and test.
    Exact: a store of the value the memory holds already changes nothing (idea 215's rule, here where it is known to repeat itself, by the text alone); the card is looked at whenever a store is made."""
    n = 0
    for p in HOT(root):
        s = rd(p); L = s.split('\n'); H = _invariant_stores(L)
        for i in H:
            m = _ST_INV.match(L[i]); L[i] = '%sif (REX_SILENT_D_%s(%s.u32, %s, %s.%s)) %s' % (m.group(1), m.group(2), m.group(3), m.group(4), m.group(5), m.group(6), L[i].lstrip('\t')); n += 1
        if H: wr(p, '\n'.join(L))
    if n:       # tools/silent_stores.py puts these macros into the header of a game that has a silent_stores.txt; another game gets them here
        from silent_stores import MACROS
        h = root + '/app/generated/renut_pch.h'; s = rd(h); nl = '\r\n' if '\r\n' in s else '\n'
        if '#define REX_SILENT_D_U8(' not in s: wr(h, s.rstrip('\r\n') + nl + MACROS.replace('\n', nl))
    print('i2306_store_repeated_by_a_loop: %d places' % n)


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


i2306_store_repeated_by_a_loop = _keep_reset_guard(i2306_store_repeated_by_a_loop)

