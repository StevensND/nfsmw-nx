"""Port 1291 (tools/codegen_batch9.py): i3814c."""
import re, glob, sys, os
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
def idea(f): IDEAS[f.__name__] = f; return f
CHANGED = []   # (file, line numbers changed, before): what my home tool weighs
def each(root, fn, name, cond=None):
    """fn(L, a, b, name, par) -> number of places; L edited in place, one list entry a line (an entry may be made '' or hold several lines)"""
    n = 0; nf = 0
    for p in HOT(root):
        s = rd(p)
        if cond and not re.search(cond, s): continue
        L = s.split('\n'); O = list(L); k = 0
        for a, b, nm, par in bodies(L): k += fn(L, a, b, nm, par)
        if k: wr(p, '\n'.join(L)); n += k; nf += 1; CHANGED.append((p, [i for i in range(len(L)) if L[i] != O[i]], O))
    print('%s: %d places in %d files' % (name, n, nf))
# a move or a sum of registers and constants into a whole integer register: no memory, no trap
PUREINT = re.compile(r'^\t((?:l_|ll_)?r\d+)\.([us]64) = ([^;]*);(?:  //.*)?\r?$')
def constants(L, B):
    """for each block the registers that hold one known constant at its start"""
    TOP = None; inn = [None] * len(B); inn[0] = {}
    def step(st, l):
        t = strip_cmt(l); m = PUREINT.match(l); v = None
        if m:
            e = m.group(3)
            if re.fullmatch(r'-?\d+', e): v = int(e)
            else:
                q = re.fullmatch(r'((?:l_|ll_)?r\d+)\.[us]64(?: ([+-]) (-?\d+))?', e)
                if q and q.group(1) in st: v = st[q.group(1)] + (int(q.group(3)) * (1 if q.group(2) == '+' else -1) if q.group(2) else 0)
        r, f, w = rw(l)
        for x in w: st.pop(x, None)
        if m and v is not None: st[m.group(1)] = v
    ch = True
    while ch:
        ch = False
        for k, y in enumerate(B):
            if inn[k] is None: continue
            st = dict(inn[k])
            for i in range(y.a, y.b): step(st, ln(L, i))
            for s in y.succ:
                o = inn[s]
                n = dict(st) if o is None else {r: v for r, v in o.items() if st.get(r) == v}
                if n != o: inn[s] = n; ch = True
    return inn, step
_FST = re.compile(r'^\tBANJO_HOT_STORE_D_(U8|U16|U32|U64|F32BE|F64BE|F32ANY)\((?:REX_R1\()?l_r1\.u32\)?, (-?\d+), (.*)\);(?:  //.*)?\r?$')
_FSZ = {'U8': 1, 'U16': 2, 'U32': 4, 'F32BE': 4, 'F32ANY': 4, 'U64': 8, 'F64BE': 8}
_ANYLD = re.compile(r'REX_(?:MM_)?LOAD\w*\(((?:[^()]|\([^()]*\))*)\)')
# What reads the guest's memory beside the loads by name with an address of one or two parts (_ANYLD): four floats at once (i1810 to i1814), raw and unaligned vectors, a text or a block
# compared or copied in one step, a store that looks first, a load whose address is worked out inside it. None of these says where it reads: any of them may look at a word of the frame.
_LEAVES = re.compile(r'\bif \(s\.(?:Stopped|Open)\(\)\) return;?')
_PUTS = re.compile(r'\b(?:vst1q?_u8|REX_S[LP]\d?_STORE)\((?:\(uint8_t\*\))?REX_ADDR_D\((?:[^()]|\([^()]*\))*\)')
_READS_SOMEWHERE = re.compile(r'(?<!VALUE_)LOAD|REX_ADDR|REX_AT_B|REX_RAW|rex_vb|vld\d|TEXT_COMPARE|SKIP_|COPY|SILENT|MEMCMP|\bbase\b|\*\((?:const |volatile )*\w+\*\)')
def reads_somewhere(l):
    """does a line without its comment read guest memory by something else than a load that _ANYLD names with its address"""
    return _READS_SOMEWHERE.search(_ANYLD.sub(' ', _PUTS.sub(' ', _LEAVES.sub(' ', l)))) is not None
@idea
def i3814c_frame_word_written_over(root):
    """A store into the function's own frame (r1 + d) that every way writes over again before anything can read it (`std r11,80(r1); lfd f0,80(r1); .. stfd f0,80(r1)`: the load took the register long ago, the first store
    stayed): dropped. Backward analysis over the blocks; a call, a return, a vector access, a barrier, a load through a pointer that is not a known constant or another frame word, or a new r1 ends it. Exact: no read of the thread's
    own stack between the two stores; the word that stays is the last one."""
    def fn(L, a, b, nm, par):
        if not nm.startswith('f_') or sum(1 for i in range(a, b) if _FST.match(L[i])) < 2: return 0
        B, lab, ok = blocks(L, a, b, par)
        if not ok: return 0
        cin, cstep = constants(L, B); known = {}
        for k, y in enumerate(B):
            if cin[k] is None: continue
            st = dict(cin[k])
            for i in range(y.a, y.b): known[i] = {r: v for r, v in st.items() if r in L[i]}; cstep(st, ln(L, i))
        ALL = frozenset(range(-512, 4096))
        def back(S, i, kill=None):
            l = strip_cmt(L[i]); m = _FST.match(L[i]) if i not in INSIDE else None
            if m and 'LOAD' not in m.group(3):
                R = set(range(int(m.group(2)), int(m.group(2)) + _FSZ[m.group(1)]))
                if kill is not None and R <= S: kill.append(i)
                return S | R
            if not l.strip() or l.startswith('\t//') or LABEL.match(l): return S
            if re.search(r'REX_DEAD|REX_CHAIN|REX_LR', l): return S if 'STORE' in l else frozenset() if 'REX_LR_WRITE(' in l and False else S
            if re.search(r'sub_[0-9A-F]{8}\(|CALL|Native|return|BARRIER|INTERLOCK|SKIP_|DCBZ|memcpy|simde_mm_\w*(?:load|store)\w*\(\(simde__m128\w*\*\)REX|REX_STACK|REX_ST|UNALIGNED|merged|MM_LOAD|memory', _LEAVES.sub(' ', l)) or reads_somewhere(l): return frozenset()
            if 'l_r1' in rw(l)[2]: return frozenset()
            for q in _ANYLD.finditer(l):
                e = q.group(1); t = re.match(r'(?:REX_R1\()?(l_r1)\.u32\)?, (-?\d+)$', e)
                if t: S = S - set(range(int(t.group(2)) - 0, int(t.group(2)) + 16)); continue
                r = re.match(r'((?:l_|ll_)?r\d+)\.u32(?:, (-?\d+))?$', e)
                if r and i in known and r.group(1) in known[i] and ((known[i][r.group(1)] + int(r.group(2) or 0)) & 0xFFFFFFFF) >= 0x80000000: continue
                return frozenset()
            return S
        out = [ALL] * len(B); inn = [None] * len(B); ch = True
        for k, y in enumerate(B):
            if y.term == 'ret' or not y.succ: out[k] = frozenset()
        while ch:
            ch = False
            for k in range(len(B) - 1, -1, -1):
                y = B[k]
                if y.succ and y.term != 'ret':
                    o = ALL
                    for q in y.succ: o = o & (inn[q] if inn[q] is not None else ALL)
                    out[k] = o
                S = out[k]
                for i in range(y.b - 1, y.a - 1, -1): S = back(S, i)
                S = frozenset(S)
                if S != inn[k]: inn[k] = S; ch = True
        kill = []
        for k, y in enumerate(B):
            if cin[k] is None: continue
            S = out[k]
            for i in range(y.b - 1, y.a - 1, -1): S = back(S, i, kill)
        for i in kill:                                       # a value that sets something on its way (rex_c1 = ..) is still worked out
            v = _FST.match(L[i]).group(3); q = re.match(r'(?:\(\w+\))*\((\w+ = .*)\)$', v); L[i] = ('' if not re.search(r'(?<![=!<>])=(?!=)|\+\+|--', v) else '\t%s;' % q.group(1) if q else '\t(void)(%s);' % v) + '\t// (idea 3814c, written over: %s)' % L[i].strip()
        return len(kill)
    each(root, fn, 'i3814c_frame_word_written_over', r'BANJO_HOT_STORE_D_\w+\((?:REX_R1\()?l_r1')
