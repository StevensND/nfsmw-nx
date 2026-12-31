"""Port 1291 (tools/codegen_batch9.py): i2908."""
import re, glob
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
def eachbody(root, need, fn):
    """fn(L, a, b, par) -> number of changes, over every f_ body of the files that hold `need`"""
    n = 0
    for p in HOT(root):
        s = rd(p)
        if need not in s: continue
        L = s.split('\n'); k = 0
        for a, b, name, par in bodies(L): k += fn(L, a, b, par)
        if k: n += k; wr(p, '\n'.join(x for x in L if x is not None))
    return n
def i2908_words_of_a_vector_ored_for_zero(root):
    """`rA = word 2 of v; rB = word 1 of v; rB |= rA; rA = word 3 of v; rB |= rA; compare rB with 0` (the guest's `is any of x, y, z set`, after a vector store and
    three loads): two lane moves to float registers, an orr there, fmov, a third lane move, orr, cmp: 7 instructions. Two neighbouring words are one 64-bit lane:
    umov x, v.d[1]; umov w, v.s[1]; orr; cbz (n_8221BF20.h:188). Exact: the or is zero exactly when all three words are; rA and rB are overwritten before
    they are read again (liveness), the compare with 0 gives the same lt (never), gt and eq."""
    A = re.compile(r'^\t(\w+)\.u64 = REX_STACK_WORD\((\w+), (\d), .*\);\r?$'); O = re.compile(r'^\t(\w+)\.u64 = (\w+)\.u64 \| (\w+)\.u64;\r?$')
    C = re.compile(r'^\t(\w+)\.compare<uint32_t>\((\w+)\.u32, 0, xer\);\r?$')
    def fn(L, a, b, par):
        k = 0; B = None
        for i in range(a, b - 6):
            m = [A.match(L[i]), A.match(L[i + 1]), O.match(L[i + 2]), A.match(L[i + 3]), O.match(L[i + 4]), C.match(L[i + 5])]
            if not all(m): continue
            ra, rb, rc = m[0].group(1), m[1].group(1), m[3].group(1); v = m[0].group(2)
            if m[1].group(2) != v or m[3].group(2) != v or ra == rb or m[5].group(2) != m[4].group(1): continue
            if {m[2].group(1), m[2].group(2), m[2].group(3)} != {ra, rb} or rc == m[2].group(1): continue
            if {m[4].group(2), m[4].group(3)} != {m[2].group(1), rc}: continue
            wd = sorted(int(x.group(3)) for x in (m[0], m[1], m[3]))
            if wd not in ([1, 2, 3], [0, 2, 3], [0, 1, 2], [0, 1, 3]): continue
            # dead behind the compare: written before read in this straight run, or not live where it ends
            if B is None:
                B, lab, ok = blocks(L, a, b, par)
                if not ok: return k
                liveness(L, B, par)
            y = next(z for z in B if z.a <= i < z.b); dead = True
            for r in {ra, rb, rc}:
                st = None
                for j in range(i + 6, y.b):
                    R, F, W = rw(ln(L, j))
                    if r in R or (r in W and r not in F) or 'return' in L[j] and r in set(REG.findall(par)): st = 'live'; break
                    if r in F: st = 'dead'; break
                if st == 'live' or st is None and r in y.live_out: dead = False
            if not dead: continue
            d, w = (1, [x for x in wd if x < 2][0]) if 2 in wd and 3 in wd else (0, [x for x in wd if x > 1][0])
            L[i] = '\t{ const u64 rex_any = ((const u64*)%s.u8)[%d] | %s.u32[%d]; %s.compare<uint64_t>(rex_any, 0, xer); }  // batch 9 idea 2908' % (v, d, v, w, m[5].group(1))
            for j in range(i + 1, i + 6): L[j] = None
            for j in range(i + 1, i + 6): L[j] = ''
            k += 1
        return k
    n = eachbody(root, 'REX_STACK_WORD', fn)
    print('i2908_words_of_a_vector_ored_for_zero: %d places' % n)
