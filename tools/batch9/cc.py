"""Port 1291 (tools/codegen_batch9.py), agent CC: the stack (ideas 5502 to 5537). Behind the other rules."""
import re, glob, sys, os
HOT = lambda root: sorted(glob.glob(root + '/app/generated/hot/n_*.h'))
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
CRET = re.compile(r'^\tif \((?:__builtin_expect_with_probability\()?(!?(?:cr\d|l_cr\d)\.(?:lt|gt|eq|so))(?:, 1, [\d.]+\))?\) return;')
SCOPED = set()   # lines of bare scopes `{ .. }` that hold a label (the same body): they run like any other, but a rule that writes into a loop leaves them (tools/reset_guard.py knows its loops by their text)
_OPEN28 = re.compile(r'^\t\{\s*(?://.*)?$')
def bare_scopes(L, a, b):
    """idea 5528: the lines `\\t{` and `\\t}` of a scope that only holds names and has a label in it: no braces to whoever follows the code's ways"""
    out = set(); SCOPED.clear(); i = a
    while i < b:
        if _OPEN28.match(L[i].rstrip('\r')):
            j = i + 1
            while j < b and L[j].rstrip('\r') != '\t}' and not _OPEN28.match(L[j].rstrip('\r')): j += 1
            if j < b and L[j].rstrip('\r') == '\t}' and any(LABEL.match(L[k]) for k in range(i, j)): out |= {i, j}; SCOPED.update(range(i, j + 1)); i = j
        i += 1
    return out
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
    cur = new(a); extra = {}; bare = bare_scopes(L, a, b)
    i = a
    while i < b:
        l = L[i]; m = LABEL.match(l)
        if m and depth == 0:
            if cur.b > cur.a and any(L[k].strip() and not LABEL.match(L[k]) for k in range(cur.a, cur.b)):
                cur.term = 'fall'; cur = new(i)
            cur.labels.append(m.group(1)); cur.b = i + 1; i += 1; continue
        if m: extra.setdefault(len(B) - 1, []).append(('L', m.group(1)))
        t = strip_cmt(l); was = depth
        if i not in bare: depth += t.count('{') - t.count('}')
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


PCH = lambda root: root + '/app/generated/renut_pch.h'
IDEAS = {}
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
def pch_add(root, tag, lines):
    """a macro block at the end of the pch, once"""
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    if tag not in s: wr(p, s.rstrip() + nl + nl.join(lines) + nl)
def pch_sub(root, name, pairs, files=None):
    n = 0
    for p in (files or [PCH(root)]):
        s = rd(p); t = s
        for old, new in pairs:
            if '\r\n' in s: old = old.replace('\n', '\r\n'); new = new.replace('\n', '\r\n')
            c = t.count(old); n += c; t = t.replace(old, new)
        if t != s: wr(p, t)
    print('%s: %d places' % (name, n))
NOOP = re.compile(r'^\t(?:s\.Hit\(\d+\);|if \(s\.Stopped\(\)\) return;|//.*|)\r?$')
CONDX = r'!?(?:cr\d|l_cr\d)\.(?:lt|gt|eq)'
CIF = re.compile(r'^\tif \((?:__builtin_expect_with_probability\()?(%s)(?:, 1, ([\d.]+)\))?\) goto (\w+);\r?$' % CONDX)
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
FDEF = re.compile(r'^\t((?:l_)?f\d+)\.f64 = ([^;]*);')
def fconstants(L, B):
    """for each block the float registers (and temp) that hold one known single constant (its bits) at its start"""
    inn = [None] * len(B); inn[0] = {}
    def step(st, l):
        t = strip_cmt(l); m = re.match(r'^\ttemp\.u32 = REX_RO_U32\(0x[0-9A-F]+, (0x[0-9A-F]+)\);', t); v = None; r = None
        if m: r, v = 'temp', int(m.group(1), 16)
        else:
            m = FDEF.match(t)
            if m:
                r = m.group(1); e = m.group(2); q = re.fullmatch(r'((?:l_)?f\d+)\.f64', e)
                if re.fullmatch(r'(?:double\(temp\.f32\)|rex::ppc::SingleToDouble(?:AnyMode|Pure)\(temp\.u32\)|RexSingleToDoubleShared\(temp\.u32\))', e): v = st.get('temp')
                elif q: v = st.get(q.group(1))
        for x in rw(l)[2]: st.pop(x, None)
        if v is not None: st[r] = v
    ch = True
    while ch:
        ch = False
        for k, y in enumerate(B):
            if inn[k] is None: continue
            st = dict(inn[k])
            for i in range(y.a, y.b): step(st, L[i])
            for s in y.succ:
                o = inn[s]; n = dict(st) if o is None else {r: v for r, v in o.items() if st.get(r) == v}
                if n != o: inn[s] = n; ch = True
    return inn, step
FR = r'(?:l_)?f\d+'
ISSINGLE = re.compile(r'(?:double\(REX_LOAD_(?:D_)?F32\(.*\)\)|double\(temp\.f32\)|REX_LOAD_(?:D_)?F64ANY\(.*\)|REX_F(?:ADDS|SUBS|MULS|DIVS|SQRTS|MADDS|MSUBS|NMADDS|NMSUBS)(?:_KNOWN|_L|_R)?\(.*\)|rex::ppc::RoundToSingle\w*\(.*\))$')
def singles(L, B):
    """for each block the float registers whose double is a single's value that is no denormal (or a NaN a single holds) at its start; step(state, line)"""
    inn = [None] * len(B); inn[0] = frozenset()
    def step(st, l):
        t = strip_cmt(l.rstrip('\r')); m = FDEF.match(t); s = False
        if m and t.endswith(';'):
            e = m.group(2).strip()
            if ISSINGLE.match(e) and e.count('(') == e.count(')') and '?' not in e: s = True
            else:
                q = re.fullmatch(r'(?:REX_F(?:NEG|ABS|MR)\(%s, )?(%s)(?:\.f64)?\)?' % (FR, FR), e)
                if q and q.group(1) in st: s = True
                q = re.fullmatch(r'rex::ppc::GeZeroAnyMode\(%s\.f64\) \? (%s)\.f64 : (%s)\.f64' % (FR, FR, FR), e)
                if q and q.group(1) in st and q.group(2) in st: s = True
        w = {r for r in rw(l)[2] if re.fullmatch(FR, r)}
        st = st - w
        if s: st = st | {m.group(1)}
        return st
    ch = True
    while ch:
        ch = False
        for k, y in enumerate(B):
            if inn[k] is None: continue
            st = inn[k]
            for i in range(y.a, y.b): st = step(st, L[i])
            for q in y.succ:
                n = st if inn[q] is None else inn[q] & st
                if n != inn[q]: inn[q] = n; ch = True
    return inn, step
def reaching(L, B, r, k, i):
    """the lines that may have written register r last before line i of block k; None among them: the entry"""
    out = set(); seen = set(); st = [(k, i)]
    while st:
        q, j = st.pop(); hit = False; j -= 1
        while j >= B[q].a:
            if r in rw(L[j])[2]: out.add(j); hit = True; break
            j -= 1
        if hit: continue
        if q == 0: out.add(None)
        for z in B[q].pred:
            if z not in seen: seen.add(z); st.append((z, B[z].b))
    return out
_V = r'(?:l_)?v\d+'
def lineflow(L, a, b, transfer):
    """forward must-analysis by lines: transfer(line index, state) -> state; states are frozensets, met by intersection. Returns the state before every line (None: not reached)"""
    pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}
    st = [None] * (b - a + 1); st[0] = frozenset(); work = [a]
    while work:
        i = work.pop()
        if i >= b: continue
        l = strip_cmt(L[i]); n = transfer(i, st[i - a]); nx = [pos[g] for g in GOTO.findall(l) if g in pos]
        if not re.match(r'^\t(?:goto \w+;|return;)', l): nx.append(i + 1)
        for j in nx:
            o = st[j - a]; m = n if o is None else o & n
            if o is None or m != o: st[j - a] = m; work.append(j)
    return st
# ---------------------------------------------------------------- end of the library

# ---- how far r1 stands from its value at the entry
_W55 = re.compile(r'(?<![\w.&])(PPCRegister )?l_r1(?:\.\w+)? (?:[-+|&^]|<<|>>)?= [^;]*;(?: REX_STACK_RANGE\(l_r1\);)?')
_C55 = re.compile(r'\bl_r1\.([us])64 = l_r1\.\1(?:64) ([-+]) (\d+);')
def _dist(L, a, b, good):
    """distance of l_r1 from its value at the entry, in front of every line; None where two ways disagree or a return is off"""
    pos = {}
    for i in range(a, b):
        m = LABEL.match(L[i])
        if m: pos[m.group(1)] = i
    st = {a: 0}; work = [a]
    while work:
        i = work.pop()
        if i >= b: continue
        t = strip_cmt(L[i]); k = st[i]; lead = t[:1] == '\t' and t[1:3] != '//'
        if lead:
            for m in _W55.finditer(t):
                c = _C55.fullmatch(m.group(0))
                if c:
                    if t[:m.start()].strip(): return None
                    k += int(c.group(3)) * (1 if c.group(2) == '+' else -1)
                elif 'ctx.r1' in m.group(0): pass
                else: k = 0
        g = [x for x in GOTO.findall(t)] if lead else []
        if lead and re.search(r'(?<!s\.Stopped\(\)\) )(?<!s\.Open\(\)\) )\breturn\b', t) and k != 0: return None
        nx = [pos[x] for x in g if x in pos]
        if not re.match(r'^\t(?:goto \w+;|return;|\{[^{}]*(?<!\) )return; \}\s*$)', t): nx.append(i + 1)
        for j in nx:
            if j not in st: st[j] = k; work.append(j)
            elif st[j] != k: return None
    return st

# ---- 5511b: frame words, singles and doubles followed over blocks and in and out of members, on the text as the other rules leave it (N's 4100 (codegen agent N) with today's forms of an address: it knows none of them behind rule 809)
FY_QUIET = set("""Stopped Hit Open if else REX_R1 REX_R1P REX_ONE_SUM REX_SD REX_FUNC_PROLOGUE REX_CARD_FLUSH __builtin_expect_with_probability REX_LOOP_OUT REX_LOOP_IN REX_LOOP_LOCAL REX_LOOP_BARRIER REX_LOOP_BARRIER_W REX_STACK_RANGE
 REX_LR_READ REX_LR_WRITE REX_LR_WRITE_SAME REX_DEAD_LR_SAVE REX_DEAD_SAVE REX_CHAIN_STORE REX_FLUSH_KNOWN_OFF REX_FLUSH_KNOWN_ON REX_FLUSH_HOIST_KNOWN_OFF disableFlushMode enableFlushMode disableFlushModeUnconditional
 enableFlushModeUnconditional double float compare REX_CARD REX_RO_U32 REX_RO_U64 REX_RO_V128 REX_RO_CFG_U32 REX_RO_CFG_U64 REX_RO_CFG_F32 REX_BSWAP128 REX_BSWAP128_TWO REX_SHUFFLE_TABLE REX_PREFETCH REX_PREFETCH_GUEST
 REX_PF_TRAIL REX_PF_TRAIL2 REX_PF_AHEAD REX_PF_RUN REX_PF_LINES REX_PF_ARRAY __builtin_bswap32 __builtin_bswap16 int64_t uint64_t uint32_t int32_t int16_t short char int REX_SSASR_MEMO_NOTE REX_DP_SUM REX_DP_PRODUCTS REX_DP_PAIR2
 __builtin_rotateleft32 __builtin_rotateleft64 REX_FADDS REX_FSUBS REX_FMULS REX_FDIVS REX_FMADDS REX_FMADDS_KNOWN REX_FADDS_L REX_FSUBS_L REX_FMULS_L REX_FDIVS_L REX_FSQRTS REX_FSQRTS_L REX_FMULS_KNOWN REX_FADDS_KNOWN
 REX_FDIVS_KNOWN REX_FNEG REX_FABS REX_FNEG_FUSED REX_SLLV16_M REX_SRAV16_M REX_SLLV8_M REX_SLLV_31 REX_DEAD_DEF REX_DEAD_REC __builtin_clz __builtin_clzll REX_LANE_U32 REX_VMADDFP REX_VNMSUBFP REX_COMPARE_SINGLES REX_CNTLZW
 REX_CNTLZW_ZERO REX_VPERM_LT32 REX_VPERM1 REX_VCFSX_N REX_VCFUX_N REX_VRSQRTEFP REX_VREFP REX_BLEND2 REX_MM_LOAD_U32 REX_LOAD_SPLAT REX_LOAD_UNALIGNED REX_STACK_LANE REX_STACK_LANE_PLAIN REX_STACK_WORD sqrt std::fma fma
 setFromMask static_cast reinterpret_cast
 REX_RQ REX_KA REX_VALUE_LOAD RexSingleToDoubleShared RexSpNegate RexSpSigns REX_MAT_ROW1 REX_FCTID_N REX_FCTIWZ_NS REX_FCTIDZ_NS REX_FSEL RexFsel REX_FMADDS_LANE REX_FMULS_LANE REX_F32X4_LANE REX_LOAD_UNALIGNED_D
 REX_SP_LOAD REX_BSWAP32X4 REX_CARDS2 REX_CARDS3 REX_CARDS4 REX_QUERY_TIMEBASE REX_PF_AHEAD_D REX_DP_QUAD2 REX_ADDR_D __builtin_shufflevector vfmaq_f32 vmulq_f32 vnegq_f32 vaddq_f32 vsubq_f32 vfmsq_f32 vdupq_n_f32 vgetq_lane_f32
 vget_lane_f32 REX_FCTID REX_LOAD_F32X2 REX_LOADED REX_PROMOTED_IS""".split())
FY_QUIETP = re.compile(r'REX_LOAD_(?:D_)?[UF]\d+\w*|rex::ppc::(?!simde)\w+|simde_mm_(?!store)\w+|compare|static_cast|std::bit_cast|REX_SHUF_\d+_\w*')
FY_ID = re.compile(r'([A-Za-z_][\w:]*)(?:<[^<>()]*>)?\(')
FY_ST = re.compile(r'BANJO_HOT_STORE_(D_)?(U8|U16|U32|U64|F32BE|F64BE|F32ANY|F32X2BE)(?:_C)?\((?:REX_R1P?\(|REX_SD\(|REX_RQ\()?((?:l_)?r\d+)(?:\.u32)?\)?, ')
FY_LD = re.compile(r'REX_LOAD_(D_)?([UF])(8|16|32|64)\((?:REX_R1P?\(|REX_SD\(|REX_RQ\()?((?:l_)?r\d+)(?:\.u32)?\)?(?:, (-?\d+))?\)')
FY_MV = re.compile(r'^\t((?:l_)?r\d+)\.[us]64 = (?:REX_ONE_SUM\((?=[^()]*\);))?((?:l_)?r\d+)\.[us](?:64|32)(?: ([+-]) (-?\d+))?\)?;')
FY_K = re.compile(r'^\t((?:l_)?r\d+)\.s64 = (-?\d+);$')      # a constant: an address of the image, or a number
FY_AV = re.compile(r'\bsimde_mm_store_(?:si128|ps)\(\s*')
FY_FV = re.compile(r'^\tif \(s\.Note\(\(u32\)\(ea\), 16\)\) simde_mm_store_(?:si128|ps)\((?:\(simde__m128i\*\))?REX_STACK_VEC\((?:REX_R1P?\(l_r1\.u32\)|l_r1\.u32), (-?\d+), ea\), ')
FY_VS = re.compile(r'\bsimde_mm_store_(?:si128|ps)\(\s*(?:\(simde__m128i\*\))?(?:l_)?v\d+\.')
FY_SZ = {'U8': 1, 'U16': 2, 'U32': 4, 'U64': 8, 'F32BE': 4, 'F64BE': 8, 'F32ANY': 4, 'F32X2BE': 8}
FY_CALL = re.compile(r'^\t(?:REX_ONE_FORM\((?P<of>r\d+)\);\s+)?\{ (?P<two>\{ )?(?:PPCV?Register t_\w+(?: = ctx\.\w+)?; +|ctx\.\w+ = l_\w+; +|REX_CARD_FLUSH\(\); +|if \(s\.Open\(\)\) return; +)*f_sub_(?P<f>[0-9A-F]{8})\(ctx, base, s(?:, (?P<a>[^;{}()]*))?\);(?P<post>(?: +(?:ctx\.\w+ = [lt]_\w+;|l_\w+ = ctx\.\w+;|if \(s\.Stopped\(\)\) return;|REX_STACK_RANGE\(\w+\);|\}(?=.*\})))*) *\}\r?$')
def fy_call(t):
    '''the member call of a line: (name, arguments, registers set again behind it), or None'''
    m = FY_CALL.match(t)
    if not m or m.group('post').count('}') != (1 if m.group('two') else 0): return None
    return m.group('f'), [q.strip() for q in (m.group('a') or '').split(',') if q.strip()], re.findall(r'\b(l_\w+) = ', m.group('post')) + ([m.group('of')] if m.group('of') else [])
def fy_cut(l):
    """a line without the comment at its end"""
    k = l.find('//'); return (l if k < 0 else l[:k]).rstrip()
def fy_args(t, i):
    """the end of the argument list that starts behind the opening parenthesis at i, and the start of its last argument"""
    d = 1; k = i; last = i
    while k < len(t):
        c = t[k]
        if c == '(': d += 1
        elif c == ')':
            d -= 1
            if d == 0: return k, last
        elif c == ',' and d == 1: last = k + 1
        k += 1
    return None, None
_FWD11B = {}
def fy_line(l, st=FY_ST, ld=FY_LD, mvs=FY_MV, pur=None):
    """(kind, data, match or name, registers it may write, (target, source, distance) of a move or a sum)"""
    t = fy_cut(l)
    if len(t.strip()) < 2 or len(t) < 3 or t[0] != '\t' or t.startswith(('\ts.Hit(', '\tif (s.Stopped()) return;', '\tPPCRegister l_r1 = ctx.r1;')): return (0,)
    m = fy_call(t)
    if m: return (1, m[1], m[0], tuple(rw(l)[2] | set(m[1]) | set(m[2])), tuple(m[2]))
    ids = FY_ID.findall(t); stores = st.findall(t) if 'BANJO_HOT_STORE' in t else []
    quiet = all(y in FY_QUIET or FY_QUIETP.fullmatch(y) or pur and pur(y) or y.startswith('BANJO_HOT_STORE') or y.startswith('simde_mm_store') and len(FY_VS.findall(t)) == len(FY_AV.findall(t)) or y == 'REX_RAW_ADDR' and not re.search(r'\*\s*\([^()]*\)\s*REX_RAW_ADDR\([^()]*\)\s*=(?!=)', t) or y in ('REX_STACK_VEC', 'REX_STACK_VEC_EA') for y in ids)
    kind = 5; A = m = None
    fv = FY_FV.match(t)
    if fv and 'BANJO_HOT_STORE' not in t and len(FY_AV.findall(t)) == len(FY_VS.findall(t)) + 1: return (3, ('l_r1', int(fv.group(1)) - 15, 46, None), None, tuple(rw(l)[2]), None)      # a vector of the frame: its sixteen bytes, wherever r1's low bits put them
    if not quiet or len(stores) > 1 or t.count('BANJO_HOT_STORE') != len(stores) or stores and re.match(r'^\t(?:if |\{|\} )', t): kind = 2
    elif stores:
        m = st.search(t); e, last = fy_args(t, m.end()); vs = m.end(); d = 0
        if m.group(1):
            q = re.match(r'(-?\d+), ', t[vs:]); d = int(q.group(1)) if q else None; vs += q.end() if q else 0
        kind = 2
        if d is not None and e is not None:
            v = t[vs:e]; kind = 3
            fv11 = re.fullmatch(r'(?:l_|ll_)?f\d+\.f64', v) if m.group(2) in ('F32BE', 'F64BE') and not t.startswith(('\tREX_DEAD', '\tREX_CHAIN')) else None      # 5511b: a single or a double: the bits the store makes, by its own expression
            if fv11: v = 'std::bit_cast<uint64_t>(double(%s))' % v if m.group(2) == 'F64BE' else 'std::bit_cast<uint32_t>(float(%s))' % v
            elif not (m.group(2)[0] == 'U' and re.fullmatch(r'\(?(?:\(?u?int\d+_t\)?\(?)?(?:l_)?(?:[rf]b?\d+|temp)\.[us]\d+\)*', v) and v.count('(') == v.count(')')) or t.startswith(('\tREX_DEAD', '\tREX_CHAIN')): v = None
            A = (m.group(3), d, FY_SZ[m.group(2)], v)
    else:
        m = ld.search(t) if 'REX_LOAD' in t else None
        if m and len(ld.findall(t)) == 1 and 'REX_STACK_' not in t and 'SFWD' not in t:
            d = re.match(r'^\t((?:l_)?\w+)\.\w+ = ', t)
            if d and not (d.group(1) == 'r12' or re.fullmatch(r'r(1[4-9]|[23]\d)', d.group(1)) and re.search(r'REX_R1[PZ]?\(', t)): kind = 4
        if kind == 5: m = None
    if t.startswith(('\tBANJO_HOT_STORE', '\tREX_DEAD_', '\tREX_CHAIN', '\tREX_CARD', '\tREX_PF', '\tREX_PREFETCH', '\tREX_STACK_RANGE', '\tREX_LR_')): return (kind, A, m, (), None)
    q = FY_K.match(t)
    if q: return (5, None, None, (q.group(1),), (q.group(1), '#', int(q.group(2))))
    q = mvs.match(t); mv = (q.group(1), q.group(2), int(q.group(4)) * (1 if q.group(3) == '+' else -1) if q.group(3) else 0) if q and '.u32' not in t and '.s32' not in t else None
    w = tuple(rw(l)[2])
    return (0,) if kind == 5 and not w else (kind, A, m, w, mv)
class FYBody: pass
class FrameWords11B:
    """per file: every body once, its registers as (register at entry, distance), the words it stores, which of them hold on every path"""
    memo = _FWD11B
    def __init__(h, L):
        h.L = L; h.F = {}; h.Y = bodies(L)
        for k, (a, b, nm, par) in enumerate(h.Y):
            x = FYBody(); x.k, x.own = k, own(); x.a, x.b, x.nm, x.par = a, b, nm, par; x.P = [q.strip().split('&')[-1].strip() for q in par.split(',')[3:]]
            x.inl = '[[gnu::always_inline]]' in L[a - 1]; x.sum = None; x.busy = False; x.uses = []; x.ins = {}; x.outs = {}; x.need = set(); x.st = {}; x.calls = {}; h.F[nm[6:]] = x
        for x in h.F.values(): h.solve(x)
    def line(h, l): return fy_line(l)
    def own(h, b): return b == 'l_r1'
    def way(h, S, on): return S      # what a way to another block brings there (on: forward)
    def hits(h, o, n, o2, n2): return o < o2 + n2 and o2 < o + n
    def apart(h, k, c):
        '''the bytes of k and of c can never be the same: same register at entry and no overlap, or the thread's stack (REX_STACK_RANGE: below 0x7F000000) against an address of the image (0x80000000 and up)'''
        if k[0] == c[0]: return not h.hits(k[1], k[2], c[1], c[2])
        q = c if h.own(k[0]) else k if h.own(c[0]) else None
        return q is not None and q[0] == '#' and 0x80000000 <= (q[1] & 0xFFFFFFFF) < 0xFFFF0000
    def store(h, S, key):
        """a store of n bytes at (register at entry, distance): what it may overwrite goes; between two registers nothing is known here: a condition for the caller"""
        b, o, n = key
        for k in list(S[1]):
            if k[0] == b:
                if h.hits(o, n, k[1], k[2]): del S[1][k]
            elif h.apart(k, key): pass
            else:
                c = S[1][k] | {key}
                if len(c) > 24: del S[1][k]
                else: S[1][k] = c
        if S[2] is not None: S[2] = S[2] | {key} if len(S[2]) < 60 else None
    def step(h, x, S, i, rec=None):
        l = x.within.get(i) or h.L[i]; D = h.memo.get((l, x.own))
        if D is None:
            for _ in h.Y.walk([x.k]): D = h.memo[l, x.own] = h.line(l)   # (what a call in it writes is this body's own matter)
        if x.refs and 'ctx.' in l:
            for r in re.findall(r'\bctx\.(\w+)(?:\.\w+)? = (?!l_\1;)', l): S[0].pop('l_' + r, None)      # the field written by its own name: the reference has another value
        if D[0] == 0: return
        kind, A, m, W_, mv = D; F, W, E = S
        if kind == 1:      # an inlined member
            g = h.F.get(m)
            if g is not None: h.solve(g)
            if g is not None and len(A) < len(g.P) and all(re.search('[*] rex_f', q) for q in g.P[len(A):]): A = A + [''] * (len(g.P) - len(A))      # (5511b's own, left out at this call)
            if g is None or g.sum is None or len(A) != len(g.P): S[0] = {}; S[1] = {}; S[2] = None; return
            mp = {p: F.get(q) for p, q in zip(g.P, A)}; ins, outs, eff, fac = g.sum
            def at(k):
                if k[0] == '#': return k
                f = mp.get(k[0]); return None if f is None else (f[0], f[1] + k[1], k[2])
            if rec:
                for k, cons in ins.items():
                    q = at(k)
                    if q is None or not h.own(q[0]) or not all(at(c) is not None and h.apart(q, at(c)) for c in cons): continue
                    v = h.find(W, q)
                    if v: rec('in', i, g, k, v)
            old = {q: frozenset(z for z in c if type(z) is str) for q, c in W.items() if h.find(W, q)}
            if eff is None or any(at(k) is None for k in eff): S[1] = {}; S[2] = None
            else:
                for k in eff: h.store(S, at(k))
            for k, cons in outs.items():
                q = at(k); mk = frozenset(c for c in cons if type(c) is str); cons = [c for c in cons if type(c) is not str]
                if mk: mk |= old.get(q, frozenset())      # (made by a load: the caller's own fact goes on with its age)
                if q is None or any(at(c) is None for c in cons) or any(at(c)[0] == q[0] and h.hits(at(c)[1], c[2], q[1], q[2]) for c in cons): continue
                S[1][q] = mk | frozenset(at(c) for c in cons if not h.apart(q, at(c)))
                if rec: rec('out', i, g, k, q)
            new = {}
            for p, q in zip(g.P, A):
                f = fac.get(p); f0 = mp.get(f[0]) if f else None
                if f0 and A.count(q) == 1: new[q] = (f0[0], f0[1] + f[1])
            for r in W_: F.pop(r, None)
            for r in x.refs: F.pop(r, None)
            F.update(new)
            for r in mv or (): F.pop(r, None)      # what the line sets again behind the member
            return
        if kind == 2:
            S[1] = {}; S[2] = None
            for r in x.refs: F.pop(r, None)
        elif kind == 3:    # one store: base, distance, size, value
            b, d, n, v = A
            if b not in F: S[1] = {}; S[2] = None
            else:
                f = F[b]; key = (f[0], f[1] + d, n); h.store(S, key)
                if v is not None:
                    S[1][key] = frozenset()
                    if rec: rec('st', i, key, v, None)
        elif kind == 4 and rec and m.group(4) in F:      # one load
            f = F[m.group(4)]; k = (f[0], f[1] + int(m.group(5) or 0), int(m.group(3)) // 8); v = h.find(W, k)
            if v and h.own(k[0]): rec('ld', i, m, v, None)
            elif not h.own(k[0]) and k[0] in x.P and E is not None and not v: rec('par', i, m, k, E)
        new = ('#', mv[2]) if mv and mv[1] == '#' else (F[mv[1]][0], F[mv[1]][1] + mv[2]) if mv and mv[1] in F else None
        for r in W_: F.pop(r, None)
        if new: F[mv[0]] = new
    def prepare(h, x, B, lab): pass
    def find(h, W, k):
        for q, c in W.items():
            if q[0] == k[0] and q[1] <= k[1] and k[1] + k[2] <= q[1] + q[2]: return (q, 8 * (q[1] + q[2] - k[1] - k[2])) if not [z for z in c if type(z) is tuple] else None
        return None
    def solve(h, x):
        if x.sum is not None or x.busy: return
        x.busy = True; L = h.L; B, lab, ok = blocks(L, x.a, x.b, x.par); x.refs = set(re.findall(r'\bPPCV?Register& (l_\w+) = ctx\.\w+;', '\n'.join(L[x.a:x.b]))); x.within = {i: '\tif (may) { ' + strip_cmt(L[i]).strip() + ' }' for i in INSIDE}
        if not ok or not B or len(B) > 1500: return
        h.prepare(x, B, lab)
        inn = [None] * len(B); F0 = {p: (p, 0) for p in x.P if re.fullmatch(r'l_r\d+', p)}      # (a parameter is the caller's register, by reference)
        if 'l_r1' not in x.P: F0['l_r1'] = ('l_r1', 0)
        inn[0] = [F0, {}, frozenset()]; todo = [0]; it = 0
        def join(o, s):
            if o is None: return [dict(s[0]), dict(s[1]), s[2]]
            return [{r: v for r, v in o[0].items() if s[0].get(r) == v}, {k: c | s[1][k] for k, c in o[1].items() if k in s[1]}, None if o[2] is None or s[2] is None else o[2] | s[2]]
        ex = None; X = set()
        while todo:
            k = min(todo); todo.remove(k); it += 1
            if it > 12000: return
            S = [dict(inn[k][0]), dict(inn[k][1]), inn[k][2]]
            for i in range(B[k].a, B[k].b): h.step(x, S, i)
            for q in B[k].succ:
                n = join(inn[q], h.way(S, q > k))
                if n != inn[q]:
                    inn[q] = n
                    if q not in todo: todo.append(q)
        x.B = B; x.inn = inn; lines = {}
        first = re.compile(r'PPCRegister l_r1 = ctx\.r1;')
        # what holds at every return
        for k, y in enumerate(B):
            if inn[k] is None: continue
            S = [dict(inn[k][0]), dict(inn[k][1]), inn[k][2]]
            for i in range(y.a, y.b):
                if re.search(r'\breturn;', L[i]) and not re.match(r'^\tif \(s\.\w+\(\)\) return;', L[i]) and not fy_call(strip_cmt(L[i].rstrip('\r')).rstrip()) and re.sub(r'if \(s\.\w+\(\)\) return;', '', L[i]).count('return;'): ex = join(ex, S)
                h.step(x, S, i, lambda *r: lines.setdefault(i, []).append(r))
            if y.term != 'ret' and not y.succ: ex = join(ex, S)
        x.rec = lines; ins = {}
        for i, R in lines.items():
            for r in R:
                if r[0] == 'par': ins[r[3]] = ins.get(r[3], frozenset()) | r[4]
        if ex is None: ex = [{}, {}, None]
        x.sum = (ins, {k: c for k, c in ex[1].items() if k[0] in x.P and k[0] != 'l_r1' and '@' not in c} if x.inl else {}, ex[2], {p: f for p, f in ex[0].items() if p in x.P}); x.busy = False
        if not x.inl: x.sum = ({},) + x.sum[1:]
def fy_name(k): return '%s_%s%d_%d' % (k[0], 'm' if k[1] < 0 else '', abs(k[1]), k[2])
def fy_load(m):
    """the text of the load FY_LD or _LD47 found: a plain address without a displacement inside another bracket (REX_VALUE_LOAD(REX_LOAD_U32(l_r9.u32))) brings that one's end along"""
    t = m.group(0); return t[:-1] if t.count(')') > t.count('(') else t
def fy_split(t):
    """the top-level pieces of a parameter or argument list"""
    r = []; d = a = 0
    for i, c in enumerate(t):
        if c in '([{': d += 1
        elif c in ')]}': d -= 1
        elif c == ',' and not d: r.append(t[a:i]); a = i + 1
    return r + [t[a:]]
def fy_defaults(L, nm):
    """the parameters of a member before this pass adds its own: the default of each (None: it has none), from its first declaration"""
    for l in L:
        if '\tf_sub_' in l: continue
        m = re.search(r'\bvoid %s\((.*)\)(?: \{|;)\r?$' % nm, l)
        if m: return [(q.split('=', 1)[1].strip() if '=' in q else None) for q in fy_split(m.group(1))]
    assert 0, nm
def fy_file(s, K=FrameWords11B, y='f'):
    L = s.split('\n'); h = K(L); n = 0; w_w, w_o, w_i = ('rex_%s%s_' % (y, q) for q in 'woi')      # own word, word answered, word taken
    for x in h.F.values():
        if x.sum is None: x.rec = {}
    # what is wanted: words of a body's own frame that some load reads; from there the members' words
    want = {}; chg = True
    for f, x in h.F.items(): want[f] = [set(), set(), set()]      # own words, words answered through a parameter, words taken through a parameter
    for f, x in h.F.items():
        for i, R in x.rec.items():
            for r in R:
                if r[0] == 'ld': want[f][0].add(r[3][0]); n += 1
                elif r[0] == 'in': want[f][0].add(r[4][0]); want[r[2].nm[6:]][2].add(r[3]); n += 1
    if not n: return s, 0
    while chg:
        chg = False
        for f, x in h.F.items():
            for i, R in x.rec.items():
                for r in R:
                    if r[0] == 'out' and (r[4] in want[f][0] or r[4] in want[f][1]):
                        g = want[r[2].nm[6:]][1]
                        if r[3] not in g: g.add(r[3]); chg = True
    pos = {f: [(w_o + fy_name(k), 'uint64_t*', k) for k in sorted(want[f][1])] + [(w_i + fy_name(k), 'const uint64_t*', k) for k in sorted(want[f][2])] for f in h.F}
    had = {f: fy_defaults(L, x.nm) for f, x in h.F.items() if pos[f]}
    for f, x in h.F.items():
        own, ans, tak = want[f]
        for i, R in x.rec.items():
            l = L[i]; call = {}; g = None
            for r in R:
                if r[0] == 'ld':
                    m = r[2]; (k, sh) = r[3]; v = w_w + fy_name(k); v = '(%s >> %d)' % (v, sh) if sh else v; v = 'uint%s_t(%s)' % (m.group(3), v)
                    if m.group(2) == 'F': v = 'std::bit_cast<%s>(%s)' % ('float' if m.group(3) == '32' else 'double', v)
                    g_ = fy_load(m); assert l.count(g_) == 1; l = l.replace(g_, v)
                elif r[0] == 'par' and r[3] in tak:
                    m = r[2]; v = 'uint%s_t(*%s)' % (m.group(3), w_i + fy_name(r[3]))
                    if m.group(2) == 'F': v = 'std::bit_cast<%s>(%s)' % ('float' if m.group(3) == '32' else 'double', v)
                    g_ = fy_load(m); assert l.count(g_) == 1; l = l.replace(g_, '(%s ? %s : %s)' % (w_i + fy_name(r[3]), v, g_))
                elif r[0] == 'st':
                    k, v = r[2], r[3]; a = ''
                    if k in own: a += ' %s = uint%d_t(%s);' % (w_w + fy_name(k), 8 * k[2], v)
                    if k in ans: a += ' if (%s) *%s = uint%d_t(%s);' % (w_o + fy_name(k), w_o + fy_name(k), 8 * k[2], v)
                    if a:
                        c = fy_cut(l); l = c + a + l[len(c):]
                elif r[0] == 'out':
                    g = r[2]
                    if r[3] in want[g.nm[6:]][1]:
                        if r[4] in own: call[w_o + fy_name(r[3])] = '&' + w_w + fy_name(r[4])
                        elif r[4] in ans: call[w_o + fy_name(r[3])] = w_o + fy_name(r[4])
                        if r[4] in own and r[4] in ans: call['+' + fy_name(r[4])] = r[4]
                elif r[0] == 'in':
                    g = r[2]; k, sh = r[4]
                    if sh == 0: call[w_i + fy_name(r[3])] = '&' + w_w + fy_name(k)
            if g is not None and any(q[0] != '+' for q in call):
                P = pos[g.nm[6:]]; A = [call.get(q[0], 'nullptr') for q in P]
                while A and A[-1] == 'nullptr': A.pop()
                m = re.search(r'(%s\(ctx, base, s[^;{}()]*)\);' % g.nm, l)
                # nfsmw-nx (2026-12-29): an earlier pass leaves the defaulted arguments at the end of a call out; without them these
                # came to stand in that pass's places (sub_82171DE8: a curve's count was the last curve's answer)
                A = had[g.nm[6:]][len(fy_split(m.group(1).split('(', 1)[1])):] + A; assert None not in A, l[:200]
                l = l[:m.end(1)] + ', ' + ', '.join(A) + ');' + ''.join(' if (%s) *%s = %s;' % (w_o + q[1:], w_o + q[1:], w_w + q[1:]) for q in call if q[0] == '+') + l[m.end():]
            L[i] = l
        if own: L[x.a] = '\tuint64_t ' + ', '.join('%s = 0' % (w_w + fy_name(k)) for k in sorted(own)) + ';\n' + L[x.a]
    for f, x in h.F.items():
        if not pos[f]: continue
        first = True
        for i in range(len(L)):
            if '\tf_sub_' in L[i] or not re.search(r'\bvoid %s\(' % x.nm, L[i]): continue
            m = re.search(r'\bvoid %s\((.*)\)( \{|;)\r?$' % x.nm, L[i]); assert m, L[i][:200]
            L[i] = L[i][:m.end(1)] + ''.join(', %s %s%s' % (t, q, ' = nullptr' if first else '') for q, t, k in pos[f]) + L[i][m.end(1):]; first = False
    return '\n'.join(L), n
@idea
def i5511b_frame_word_or_single_a_member_stored(root):
    """A word stored into the function's own frame and loaded back on every path that leads there takes the stored value: over labels, through a register that is r1 + k, out of an inlined member that stores through a pointer argument
    (QueryPerformanceCounter(&t); t.QuadPart), into one that loads through it. N's 4100, whose reader stops at each `REX_RQ(..)` the later rules write; and a store to an address of the image leaves the frame's words alone (the stack lies below
    0x7F000000). Exact: the store stays; any other store through an unknown pointer, call or native between ends it; a register that is a reference to the context's is given up at every call."""
    n = nf = 0
    for p in HOT(root):
        s = rd(p)
        if 'l_r1' not in s: continue
        t, k = fy_file(s)
        if k: wr(p, t); n += k; nf += 1
    print('i5511b_frame_word_or_single_a_member_stored: %d places in %d files' % (n, nf))

# ---- 5502: a frame word written over, with reads between that cannot touch it
_FS55 = re.compile(r'^\tBANJO_HOT_STORE_D_(U8|U16|U32|U64|F32BE|F64BE|F32ANY)\((?:REX_R1P?\(l_r1\.u32\)|REX_RQ\(l_r1\)|l_r1\.u32), (-?\d+), ((?:l_)?\w+)\.\w+\);')
_FSZ = {'U8': 1, 'U16': 2, 'U32': 4, 'U64': 8, 'F32BE': 4, 'F64BE': 8, 'F32ANY': 4}
_FL55 = re.compile(r'REX_LOAD_D_(U8|U16|U32|U64|F32|F32ANY|F64|F64ANY)(?:_R)?\((?:REX_R1P?\(l_r1\.u32\)|REX_RQ\(l_r1\)|l_r1\.u32), (-?\d+)\)')
_FLZ = {'U8': 1, 'U16': 2, 'U32': 4, 'U64': 8, 'F32': 4, 'F32ANY': 4, 'F64': 8, 'F64ANY': 8}
_GL55 = re.compile(r'REX_LOAD_D_(?:U8|U16|U32|U64|F32|F32ANY|F64|F64ANY)(?:_R)?\((?:REX_RQ\(((?:l_)?r\d+)\)|((?:l_)?r\d+)\.u32), (-?\d+)\)')
# statements over registers alone: no memory but what the two patterns above took out of them
_QUIET55 = re.compile(r'\b(?!REX_(?:FSUBS|FADDS|FMULS|FMADDS|FMSUBS|FNMSUBS|FDIVS|FCTI\w+|VALUE_LOAD|RO_U\d+|CNTLZW?|ROTL\w*|FRSP|R1|R1P|ONE_SUM|RQ|LOADED|STACK_RANGE|STACK_VEC_EA)\b)(?!(?:double|float|bool|u8|u16|u32|u64|s8|s16|s32|s64|uint\d+_t|int\d+_t|if|__builtin_\w+|std::bit_cast|compare|RexSingleToDouble\w*|rex::ppc::QuietSingleBits)\b)[A-Za-z_][\w:]*(?:<[^<>]*>)?\s*\(')
_FV55 = re.compile(r'^\tif \(s\.Note\(\(u32\)\(ea\), 16\)\) simde_mm_store_si128\(\(simde__m128i\*\)REX_STACK_VEC\((?:REX_R1P?\(l_r1\.u32\)|l_r1\.u32), (-?\d+), ea\), (?:REX_BSWAP128(?:X32)?\(simde_mm_load_si128\(\(simde__m128i\*\)(?:l_)?v\d+\.u8\)\)|rraw_\w+)\);$')
_FP55 = re.compile(r'^\tREX_STACK_PUT4\((\w+), l_r1\.u32, (-?\d+), (\w+), (\w+), (\w+), (\w+)\);$')
_VREG55 = re.compile(r'^\tsimde_mm_store_(?:ps|si128)\((?:\(simde__m128i\*\))?(?:(?:l_)?v\d+|vTemp)\.\w+, (?:simde_mm_\w+|REX_V\w+|REX_BSWAP128\w*)\(.*\)\);$')
def _image55(L, a, i, r):
    """the register holds a constant of the game's image in front of line i (the last write in the same straight stretch says so)"""
    for j in range(i - 1, a - 1, -1):
        if LABEL.match(L[j]): return False
        if r in rw(L[j])[2]:
            m = re.match(r'^\t%s\.[su]64 = (-?\d+);' % re.escape(r), strip_cmt(L[j])); return bool(m) and 0x80010000 <= int(m.group(1)) & 0xFFFFFFFF < 0xFFFF0000 and not GOTO.search(L[j])
    return False
def _over55(L, a, b):
    st = _dist(L, a, b, None)
    if st is None: return []
    pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}; kind = {}
    for i in range(a, b):
        l = L[i]; t = re.sub(r'\s*/\*.*?\*/', '', strip_cmt(l).rstrip('\r'))
        if i not in st or not t.strip() or t.startswith('\t//') or LABEL.match(t) or re.match(r'^\t(?:s\.Hit\(\d+\);|if \(s\.Stopped\(\)\) return;|REX_STACK_RANGE\(l_r1\);|ctx\.fpscr\.(?:dis|en)ableFlushMode\(\);|goto \w+;)$', t): kind[i] = ('n',); continue
        if INC.search(t) and 'ctr' not in t: kind[i] = ('x',); continue
        m = _FS55.match(t)
        if m and m.end() == len(t): kind[i] = ('s', int(m.group(2)) + st[i], _FSZ[m.group(1)]); continue
        m = _FV55.match(t) or _FP55.match(t)
        if m: kind[i] = ('s', int(m.group(1 if m.re is _FV55 else 2)) + st[i], 16); continue
        if _VREG55.match(t) and not re.search(r'REX_RAW|REX_ADDR|REX_STACK|REX_LV|REX_LOAD|VectorMask|VectorShift|\bea\b|\[', t) and all(re.fullmatch(r'(?:l_)?v\d+\.\w+|vTemp\.\w+', x) for x in re.findall(r'load_(?:si128|ps)\((?:\(simde__m128i\*\))?([^()]*)\)', t)): kind[i] = ('r', []); continue
        if '{' in t or 'STORE' in t or 'return' in t: kind[i] = ('x',); continue
        rd_ = [(int(m.group(2)) + st[i], _FLZ[m.group(1)]) for m in _FL55.finditer(t)]
        u = _FL55.sub('0', t); g = [(m.group(1) or m.group(2)) for m in _GL55.finditer(u)]; u = _GL55.sub('0', u)
        if all(_image55(L, a, i, r) for r in g) and '*' not in re.sub(r' \* ', ' ', u) and '[' not in u and 'asm' not in u and not _QUIET55.search(u): kind[i] = ('r', rd_)
        else: kind[i] = ('x',)
    out = {}; ch = True
    def after(i):
        t = strip_cmt(L[i]); lead = t[:3] != '\t//'; nx = [pos[g] for g in GOTO.findall(t) if g in pos] if lead else []
        if not re.match(r'^\tgoto \w+;', t):
            if i + 1 < b: nx.append(i + 1)
            else: return frozenset()
        v = [out[j] for j in nx if j in out]
        return frozenset.intersection(*v) if v else None
    while ch:
        ch = False
        for i in range(b - 1, a - 1, -1):
            S = after(i); k = kind[i]
            if k[0] == 'x': S = frozenset()
            if S is None: continue
            if k[0] == 's': S = S | frozenset(range(k[1], k[1] + k[2]))
            elif k[0] == 'r':
                for o, n in k[1]: S = S - frozenset(range(o, o + n))
            if out.get(i) != S: out[i] = S; ch = True
    return [i for i in range(a, b) if kind[i][0] == 's' and (after(i) or frozenset()) >= frozenset(range(kind[i][1], kind[i][1] + kind[i][2]))]
def i5502_frame_word_written_over(root):
    def fn(L, a, b, nm, par):
        D = _over55(L, a, b)
        for i in D:
            m = _FP55.match(strip_cmt(L[i]).rstrip('\r'))
            L[i] = '\tREX_STACK_SET4(%s, %s, %s, %s, %s);  // idea 5502' % (m.group(1), m.group(3), m.group(4), m.group(5), m.group(6)) if m else '\t;  // idea 5502: a word of the frame that is written over before anybody can read it'
        return len(D)
    pch_add(root, 'REX_STACK_SET4', ['', '// rexglue ports: a vector put together in the frame whose frame copy is written over before it is read (game-code idea 5502): the register alone', '#ifndef REX_STACK_SET4',
        '#define REX_STACK_SET4(vd, w0, w1, w2, w3) simde_mm_store_si128((simde__m128i*)(vd).u8, RexPack4Lanes(w3, w2, w1, w0))', '#endif'])
    each(root, fn, '5502', r'\bl_r1\b')
IDEAS['i5502_frame_word_written_over'] = i5502_frame_word_written_over

# ---- 5503: frame bytes that a register of another kind or width still holds
_R55 = r'(?:REX_R1P?\(l_r1\.u32\)|REX_RQ\(l_r1\)|l_r1\.u32)'
_ST553 = re.compile(r'^\t(?:BANJO_HOT_STORE_D_(U8|U16|U32|U64|F64BE)\(%s, (-?\d+), ((?:l_)?[rf]\d+)\.(u8|u16|u32|u64|f64)\);)$' % _R55)
_LD553 = re.compile(r'^\t((?:l_)?[rf]\d+)\.(u64|f64) = (REX_VALUE_LOAD\()?REX_LOAD_D_(U8|U16|U32|U64|F64)(?:_R)?\(%s, (-?\d+)\)\)?;$' % _R55)
_GST55 = re.compile(r'^\tBANJO_HOT_STORE_D_\w+\((?:REX_RQ\(((?:l_)?r\d+)\)|((?:l_)?r\d+)\.u32), (-?\d+), [^()]*\);$')
_LSZ = {'U8': 1, 'U16': 2, 'U32': 4, 'U64': 8, 'F64': 8, 'F64BE': 8}
def i5503_frame_bytes_from_another_register(root):
    def fn(L, a, b, nm, par):
        T = '\n'.join(L[a:b])
        if not re.search(r'\bl_r1\b', T) or not re.search(r'STORE_D_U64|STORE_D_F64BE|LOAD_D_U64|LOAD_D_F64', T): return 0
        st = _dist(L, a, b, None)
        if st is None: return 0
        def tr(i, S):
            t = re.sub(r'\s*/\*.*?\*/', '', strip_cmt(L[i]).rstrip('\r')); k = st.get(i)
            if t[:1] != '\t' or t[1:3] == '//' or k is None or re.match(r'^\t(?:s\.Hit\(\d+\);|if \(s\.Stopped\(\)\) return;)$', t): return S
            m = _ST553.match(t); w = rw(t)[2]; S = frozenset(x for x in S if x[2] not in w)
            if m:
                o = int(m.group(2)) + k; n = _LSZ[m.group(1)]; S = frozenset(x for x in S if x[0] >= o + n or o >= x[0] + x[1])
                return S | {(o, n, m.group(3))}
            m = _LD553.match(t)
            if m: return S | {(int(m.group(5)) + k, _LSZ[m.group(4)], m.group(1))}
            f = _FS55.match(t)
            if f and f.end() == len(t):
                o = int(f.group(2)) + k; n = _FSZ[f.group(1)]; return frozenset(x for x in S if x[0] >= o + n or o >= x[0] + x[1])
            g = _GST55.match(t)
            if g: return S if _image55(L, a, i, g.group(1) or g.group(2)) else frozenset()
            if re.search(r'STORE|store_(?!ps\((?:l_)?v\d|si128\(\(simde__m128i\*\)(?:l_)?v\d)|REX_STV|vst\d|memcpy|memset|REX_STACK_(?:PUT|COPY|FWD)|DCBZ|BULK|INTERLOCK|sub_|CALL|Native|asm|\*\(|REX_(?!LOAD|STACK_RANGE|FSUBS|FADDS|FMULS|FMADDS|FMSUBS|FNMSUBS|FDIVS|FCTI|VALUE_LOAD|RO_U|CNTLZ|ROTL|FRSP|R1P?\b|ONE_SUM\b|RQ\b|LOADED|PF_|PREFETCH|CARD\b|STACK_VEC_EA|V[A-Z]+|BSWAP128|FLUSH_KNOWN|FNEG|FABS|FSEL)', t): return frozenset()
            return S
        F = lineflow(L, a, b, tr); n = 0; new = {}
        for i in range(a, b):
            S = F[i - a]; k = st.get(i)
            if S is None or not S or k is None: continue
            m = _LD553.match(strip_cmt(L[i]).rstrip('\r'))
            if not m or 'REX_LOAD_D_' + m.group(4) + '_R' in L[i]: continue
            o = int(m.group(5)) + k; z = _LSZ[m.group(4)]; h = sorted(x for x in S if x[0] <= o and o + z <= x[0] + x[1])
            if not h: continue
            h.sort(key=lambda x: (x[2].lstrip('l_')[0] == 'f', x[1], x[2])); x = h[0]; sh = 8 * (x[0] + x[1] - o - z)
            if m.group(2) == 'f64' and x[1] != 8: continue
            if x[2] == m.group(1) and x[1] == z: e = '%s.u64' % x[2] if z == 8 or False else None
            else: e = '%s.u64' % x[2]
            if e is None: continue
            if sh: e = '(%s >> %d)' % (e, sh)
            if z < 8: e = '(%s)%s' % ({1: 'u8', 2: 'u16', 4: 'u32'}[z], e)
            new[i] = '\t%s.u64 = %s;  // idea 5503: these bytes of the frame, from the register they were stored from' % (m.group(1), e); n += 1
        for i, x in new.items(): L[i] = x
        return n
    each(root, fn, '5503', r'\bl_r1\b')
IDEAS['i5503_frame_bytes_from_another_register'] = i5503_frame_bytes_from_another_register

import collections
# ---- 5504: a run of vector statements in the order that keeps the fewest values alive
_VD54 = re.compile(r'^\tconst float32x4_t (\w+) = (.*);$')
_VL54 = re.compile(r'^\t((?:l_)?f\d+)\.f64 = double\(vgetq_lane_f32\((\w+), \d\)\);$')
_VS54 = re.compile(r'^\tif \(s\.Note\([^;]*\)\) REX_SP_STORE\(REX_ADDR_D\((?:l_)?r\d+\.u32, -?\d+\), (\w+)\);$')
_VX54 = re.compile(r'(?:vfmaq_f32|vfmsq_f32|vmulq_f32|vaddq_f32|vsubq_f32|vnegq_f32|__builtin_shufflevector|RexSpNegate|RexSpSigns<[01, ]+>\(\)|vmulq_laneq_f32|vfmaq_laneq_f32|vdupq_laneq_f32|[\w]+|[(), -])*')
def _live54(order, use, last, dfn):
    """(most values alive at once, sum of alive values) of an order"""
    left = {v: len(u) for v, u in last.items()}; al = {v for v in last if v not in dfn}; mx = len(al); sm = 0
    for n in order:
        for v in use[n]:
            left[v] -= 1
            if not left[v]: al.discard(v)
        d = dfn.get(n)
        if d is not None and left.get(d): al.add(d)
        k = len(al); mx = max(mx, k + (0 if d is None else 0)); sm += k
    return mx, sm
def _order54(items, width=400):
    """items: (names used, name made or None, chain) -> best order found (indexes). A beam over the partial orders, kept by most alive, then the sum; ties by the order itself, so that it is the same each time"""
    N = len(items); made = {d: k for k, (u, d, c) in enumerate(items) if d}; rd_ = collections.Counter(v for u, d, c in items for v in u)
    pre = [{made[v] for v in u if v in made} for u, d, c in items]; lastc = {}
    for k, (u, d, c) in enumerate(items):
        if c is not None:
            if c in lastc: pre[k].add(lastc[c])
            lastc[c] = k
    ext = frozenset(v for v in rd_ if v not in made)
    B = [(len(ext), 0, (), frozenset(), ext, {})]
    B = [((len(ext), 0), (), frozenset(), ext)]
    use = [tuple(sorted(u)) for u, d, c in items]
    for _ in range(N):
        nx = {}
        for (mx, sm), o, done, al in B:
            for k in range(N):
                if k in done or not pre[k] <= done: continue
                dn = done | {k}
                a = set(al)
                for v in use[k]:
                    if all(j in dn for j in range(N) if v in use[j]): a.discard(v)
                d = items[k][1]
                if d and rd_.get(d): a.add(d)
                q = (max(mx, len(a)), sm + len(a)); e = (q, o + (k,), dn, frozenset(a)); p = nx.get(dn)
                if p is None or (e[0], e[1]) < (p[0], p[1]): nx[dn] = e
        B = sorted(nx.values(), key=lambda e: (e[0], e[1]))[:width]
    return B[0][1], B[0][0]
def _cost54(items, order):
    N = len(items); made = {d for u, d, c in items if d}; left = collections.Counter(v for u, d, c in items for v in u); al = {v for v in left if v not in made}; mx = len(al); sm = 0
    for k in order:
        u, d, c = items[k]
        for v in u:
            left[v] -= 1
            if not left[v]: al.discard(v)
        if d and left[d]: al.add(d)
        mx = max(mx, len(al)); sm += len(al)
    return mx, sm
@idea
def i5504_vector_run_with_fewest_alive(root):
    """A long straight run of vector statements (rows of a matrix product or inverse, each made once from earlier ones) asks for more than the 24 vector registers a function may use freely: GCC takes v8 to v15 too and saves
    and restores them at every entry of the copy the run was inlined in, whether the run is reached or not. The statements stand in the order that keeps the fewest values alive (a search over the orders their operands allow); a
    lane read by a register right behind the value it is read from; the stores in their old order. Every statement makes the same value from the same operands: they are pure, each name is made once, and all loads stand before."""
    memo = {}; tot = [0, 0, 0]
    def fn(L, a, b, nm, par):
        n = 0; i = a
        while i < b:
            if not _VD54.match(L[i].rstrip('\r')): i += 1; continue
            j = i; its = []; names = set(); lanes = set(); ok = True
            while j < b:
                t = strip_cmt(L[j].rstrip('\r')); m = _VD54.match(t)
                if m:
                    if not _VX54.fullmatch(m.group(2)) or m.group(1) in names: break
                    names.add(m.group(1)); its.append((frozenset(re.findall(r'\brex_\w+', m.group(2))), m.group(1), None)); j += 1; continue
                m = _VL54.match(t)
                if m:
                    if m.group(1) in lanes: break
                    lanes.add(m.group(1)); its.append((frozenset([m.group(2)]), None, None)); j += 1; continue
                m = _VS54.match(t)
                if m: its.append((frozenset([m.group(1)]), None, 's')); j += 1; continue
                break
            if len(its) >= 16:
                # names from outside must not be made again inside
                key = tuple((tuple(sorted(u)), d, c) for u, d, c in its); ren = {}
                kk = tuple((tuple(sorted(ren.setdefault(v, len(ren)) for v in u)), None if d is None else ren.setdefault(d, len(ren)), c) for u, d, c in its)
                old = _cost54(its, range(len(its)))
                if kk not in memo: memo[kk] = _order54(its)
                o, new = memo[kk]; tot[1] = max(tot[1], old[0]); tot[2] = max(tot[2], new[0])
                if new < old: L[i:j] = [L[i + k] for k in o]; n += 1
            i = j + 1
        return n
    each(root, fn, 'i5504_vector_run_with_fewest_alive')
    print('5504: most values alive in a run: %d before, %d after' % (tot[1], tot[2]))

# ---- 5505: a plain value that only the way out of the loop reads is made on that way
_PV55 = re.compile(r'^\t((?:l_|ll_)?r\d+)\.(?:u64|s64) = ([^;{}]*);\s*$')
_PX55 = re.compile(r'(?:(?:l_|ll_)?r\d+\.(?:u|s)(?:8|16|32|64)|-?\b(?:0x[0-9A-Fa-f]+|\d+)[uUlL]*|\((?:u32|u64|s32|s64|uint32_t|uint64_t|int32_t|int64_t)\)|(?:u32|u64|s32|s64|uint32_t|uint64_t|int32_t|int64_t)(?=\()|__builtin_rotateleft32(?=\()|[-+&|^~() ,]|<<|>>)+')
def _loops55(B):
    """for each block the innermost loop it lies in (a set of blocks) by back edges to a block that stands before (the text's order is the layout), or None"""
    LP = []
    for t, y in enumerate(B):
        for h in y.succ:
            if h <= t:
                S = {h, t}; W = [t] if t != h else []
                while W:
                    q = W.pop()
                    for p in B[q].pred:
                        if p not in S and p != h: S.add(p); W.append(p)
                if min(S) >= h or True: LP.append(frozenset(S))
    M = {}
    for S in LP: M.setdefault(min(S), set()).update(S)
    return [min((S for S in M.values() if x in S), key=len, default=None) for x in range(len(B))]
@idea
def i5505_value_for_the_way_out_made_there(root):
    """A register sum, mask, shift, copy or constant made in every turn of a loop of which only the way out of the loop reads the result (the next turn writes the register again): it is made on the way out. GCC sinks a value into a block that
    only the jump reaches; where several ways out meet at one label (the usual case: the register is handed over at the end), it leaves the value in the loop. Exact: a plain expression of local registers, none of them written and the result not
    read between the old place and the jump; the result is not live on the other side (liveness over the whole body, with what the exits hand over); nothing moves over a line that names the context or calls (a register may be a reference to the context's own)."""
    def fn(L, a, b, nm, par):
        if not any(LABEL.match(L[i]) for i in range(a, b)): return 0
        B, lab, ok = blocks(L, a, b, par)
        if not ok: return 0
        liveness(L, B, par); LP = _loops55(B); k = 0; ed = {}
        for x, y in enumerate(B):
            if y.term != 'cgoto' or x + 1 >= len(B) or LP[x] is None: continue
            t = lab.get(y.cond[1]); f = x + 1; ci = y.cond[2]
            if t is None or t == f: continue
            tin, fin = t in LP[x], f in LP[x]
            if tin == fin: continue
            out, stay = (f, t) if tin else (t, f)
            need = set(B[out].live_in); oth = set(B[stay].live_in); R = set(rw(L[ci])[0]); W = set(); mv = []
            for i in range(ci - 1, y.a - 1, -1):
                l = L[i].rstrip('\r'); t_ = strip_cmt(l)
                if re.search(r'\bctx\b|sub_|Native|\bcall', t_): break   # a register may be a reference to the context's: nothing moves over a line that could look at it
                m = _PV55.match(t_) if i not in INSIDE else None; r, fu, w = rw(ln(L, i))
                if m and _PX55.fullmatch(m.group(2)):
                    X = m.group(1); src = set(re.findall(r'(?:l_|ll_)?r\d+(?=\.)', m.group(2)))
                    if X not in R and X not in W and not src & W and X in need and X not in oth:
                        mv.append(i); need = need - {X} | src; continue
                R |= r; W |= w
            if not mv: continue
            st = [strip_cmt(L[i].rstrip('\r')).strip() for i in reversed(mv)]
            if out == t:
                m = re.match(r'^(\tif \(.*\)) (goto \w+;)(\s*(?://.*)?)$', L[ci].rstrip('\r'))
                if not m: continue
                ed[ci] = '%s { %s %s }  // batch 11, idea 5505: made on the way out' % (m.group(1), ' '.join(st), m.group(2))
            else: ed[ci] = L[ci].rstrip('\r') + '\n' + '\n'.join('\t%s  // batch 11, idea 5505: made on the way out' % s for s in st)
            for i in mv: L[i] = '\t;  // batch 11, idea 5505: made on the way out of the loop'
            k += len(mv)
        for i, s in ed.items(): L[i] = s
        return k
    each(root, fn, 'i5505_value_for_the_way_out_made_there')

# ---- 5506: a frame vector of singles just stored, one lane of which the next shuffle drops
_LV56 = re.compile(r'^\tsimde_mm_store_(?:si128|ps)\((?:\(simde__m128i\*\))?((?:l_)?v\d+)\.\w+, (REX_BSWAP32X4|REX_BSWAP128_TWO|REX_BSWAP128)\(simde_mm_load_si128\(\(simde__m128i\*\)REX_STACK_VEC\((?:REX_R1P?\(l_r1\.u32\)|l_r1\.u32), (-?\d+), ea\)\)\)\);\s*$')
_SH56 = re.compile(r'^\tsimde_mm_store_(?:si128|ps)\((?:\(simde__m128i\*\))?((?:l_)?v\d+)\.\w+, simde_mm_shuffle_epi32\(simde_mm_load_si128\(\(simde__m128i\*\)((?:l_)?v\d+)\.\w+\), (0x[0-9A-Fa-f]+|\d+)\)\);\s*$')
_SF56 = re.compile(r'^\tBANJO_HOT_STORE_D_F32BE\((?:REX_R1P?\(l_r1\.u32\)|REX_RQ\(l_r1\)|l_r1\.u32), (-?\d+), ((?:l_)?f\d+)\.f64\);\s*$')
_OK56 = re.compile(r'^\t(?:;|s\.Hit\(\d+\);|if \(s\.Stopped\(\)\) return;|(?:l_)?(?:r|f|fb)\d+\.\w+ = [^;]*;|ea = [^;]*;|ctx\.fpscr\.(?:dis|en)ableFlushModeUnconditional\(\);|REX_FLUSH_KNOWN_ON\(\);|rex_scr\w+ = [^;]*;|simde_mm_store_(?:si128|ps)\((?:\(simde__m128i\*\))?(?:l_)?v\d+\.\w+, [^;]*\);)?\s*$')
_SV56 = re.compile(r'^\tif \(s\.Note\(\(u32\)\(ea\), 16\)\) simde_mm_store_si128\(\(simde__m128i\*\)REX_STACK_VEC\((?:REX_R1P?\(l_r1\.u32\)|l_r1\.u32), (-?\d+), ea\), [^;]*\);\s*$')
_H56 = '''// batch 11, idea 5506: a frame vector whose words were stored as singles a moment ago, one of them unused, is put together from the singles: a load of
// sixteen bytes behind narrower stores waits on the Cortex-A57 until those stores are in the cache. Lane 0 first.
#if defined(__aarch64__) || defined(_M_ARM64)
[[gnu::always_inline]] static inline simde__m128 RexLanesOfSingles(float a, float b, float c, float d) { const float32x4_t v = {a, b, c, d}; return simde__m128_from_neon_f32(v); }
#else
[[gnu::always_inline]] static inline simde__m128 RexLanesOfSingles(float a, float b, float c, float d) { return simde_mm_set_ps(d, c, b, a); }
#endif
'''
_OK56B = re.compile(_OK56.pattern.replace(r'rex_scr\w+', r'rex_\w+'))
_SA56 = re.compile(_SF56.pattern.replace('_F32BE', '_F32(BE|ANY)'))
_H56B = _H56 + '''#if defined(REX_FPCR_ONE_MODE) && (defined(__aarch64__) || defined(_M_ARM64)) && !defined(REX_FLOAT_LOADS_INTEGER)
#define REX_SINGLE_AS_STORED(v) float(v)
#else
#define REX_SINGLE_AS_STORED(v) std::bit_cast<float>(rex::ppc::DoubleToSingleAnyMode(v))
#endif
'''
@idea
def i5506b_vector_of_singles_just_stored(root):
    """5506, and a store of any double as a single (the macro's own two forms) counts too. `stfs f10,-208(r1); stfs f0,-204(r1); stfs f0,-200(r1); lvx v0,r1-208; vpermwi v0,v0,0x24`: the vector is loaded over three narrower stores and the word nobody stored is dropped by the shuffle behind it. The vector is put together from the
    three singles (kept in locals at their stores, converted as the store converts them); the stores stay. Exact: same straight stretch, r1 unchanged in it, no other store than into other bytes of the frame between, and the shuffle takes no lane
    that was not stored here."""
    used = [0]
    def fn(L, a, b, nm, par):
        n = 0; decl = []
        for i in range(a, b - 1):
            m = _LV56.match(strip_cmt(L[i].rstrip('\r')))
            if not m: continue
            q = _SH56.match(strip_cmt(L[i + 1].rstrip('\r')))
            if not q or q.group(2) != m.group(1) or q.group(1) != m.group(1): continue
            K = int(m.group(3)); im = int(q.group(3), 0); word = (lambda k: 4 * k) if m.group(2) == 'REX_BSWAP32X4' else (lambda k: 12 - 4 * k)
            want = [word((im >> (2 * d)) & 3) for d in range(4)]; got = {}
            j = i - 1
            while j >= a and set(want) - set(got):
                t = strip_cmt(L[j].rstrip('\r')); f = _SA56.match(t); v = _SV56.match(t)
                if f:
                    o = int(f.group(2)) - K
                    if o in want and o not in got: got[o] = (j, 'float(%s.f64)' % f.group(3) if f.group(1) == "BE" else 'REX_SINGLE_AS_STORED(%s.f64)' % f.group(3))
                    elif -4 < o < 16 and o not in (0, 4, 8, 12): break
                elif v:
                    if abs(int(v.group(1)) - K) < 16: break
                elif not _OK56B.match(t) or re.search(r'\bl_r1\.\w+ = |sub_|asm|STORE', t): break
                j -= 1
            if set(want) - set(got): continue
            nm_ = {}
            for o, (j, r) in sorted(got.items()):
                used[0] += 1; z = 'rex_sf%d_%d_' % (n, o); nm_[o] = z; decl.append(z); L[j] = '\t%s = %s;  // batch 11, idea 5506\n' % (z, r) + L[j]
            L[i] = '\t;  // batch 11, idea 5506: put together below'
            L[i + 1] = '\tsimde_mm_store_ps(%s.f32, RexLanesOfSingles(%s));  // batch 11, idea 5506' % (m.group(1), ', '.join(nm_[o] for o in want))
            n += 1
        if decl: L[a] = '\tfloat %s;  // batch 11, idea 5506\n' % ', '.join(decl) + L[a]
        return n
    each(root, fn, 'i5506b_vector_of_singles_just_stored', cond=r'BANJO_HOT_STORE_D_F32')
    if used[0]: pch_add(root, 'batch 11, idea 5506', _H56B.rstrip('\n').split('\n'))

# ---- 5507: a register that only waits for its hand-over waits in the context, not in the host's registers
_HO57 = re.compile(r'\bctx\.((?:r(?:[3-9]|1[0-2])|f(?:\d|1[0-3])|v(?:\d|1[0-3]))) = l_\1; ?')
_LD57 = re.compile(r'\bl_((?:r(?:[3-9]|1[0-2])|f(?:\d|1[0-3])|v(?:\d|1[0-3]))) = ctx\.\1;')
_CL57 = re.compile(r'(?<![\w:])((?:__imp__)?sub_[0-9A-F]{8}\(ctx, base\);)')
_OTH57 = re.compile(r'\bctx\b(?!\.)|\bctx\.\w+(?:\.\w+)?(?:\[\d+\])? (?:[-+|&^]|<<|>>)?= |sub_[0-9A-F]{8}\(|Native|REX_CALL|\bf_\w+\(')
def _simple57(l):
    """a line that is one plain real call with its hand-overs in front and its reloads behind: (text before the call, the call, text behind), else None"""
    t = strip_cmt(l.rstrip('\r'))
    if not t.startswith('\t{ ') or not t.endswith('}') or t.startswith('\t\t'): return None
    c = _CL57.findall(t)
    if len(c) != 1 or 'Native' in t or 'REX_CALL' in t or 'PROMOTED' in t or 'f_sub_' in t or ' else ' in t or re.search(r'\bREX_TINY|REX_INL', t): return None
    if re.search(r'\bif \((?!s\.(?:Open|Stopped)\(\)\))', t): return None
    m = _CL57.search(t); return t[:m.start()], m.group(1), t[m.end():]
def _st57(L, B, regs):
    """must-analysis: ctx.X holds l_X, before each line: {line: set}. A plain call that does not load X back while l_X is wanted behind it leaves both alone (the copy was made that way)"""
    IN = [None] * len(B); IN[0] = frozenset(); AT = {}; EDGE57.clear()
    def step(i, S):
        l = ln(L, i); t = strip_cmt(l.rstrip('\r')); AT[i] = S; p = _simple57(L[i]) if i not in INSIDE else None
        if p:
            a, c, z = p; S = S | {x for x in _HO57.findall(a)}
            back = set(_LD57.findall(z)); keep = {x for x in S if x in ASK57 and PROG57[0].quiet(c, x)}
            return frozenset(keep | back)
        w = rw(l)[2]; cond = i in INSIDE or t.lstrip().startswith('if ') or ' else ' in t
        S = S - {x[2:] for x in w if x.startswith('l_')}
        bare = _LD57.sub('', _HO57.sub('', t))
        if _OTH57.search(bare): return frozenset()
        if not cond and not re.search(r'\bPPC\w+& ', t): S = S | set(_HO57.findall(t)) | set(_LD57.findall(t))
        return frozenset(S)
    W = [0]
    while W:
        k = W.pop(); S = IN[k]; y = B[k]
        for i in range(y.a, y.b):
            if GOTO.search(L[i]) or 'return' in L[i]:
                # a way out in the middle of a line: only what held in front of the line and is not touched by it
                S0 = S; S = step(i, S); out = S & S0
                if i != y.b - 1 or y.term != 'cgoto': S1 = out
                else: S1 = S
                for q in y.succ:
                    if i != y.b - 1: EDGE57[k, q] = EDGE57.get((k, q), S1) & S1
                    n = S1 if IN[q] is None else IN[q] & S1
                    if n != IN[q]: IN[q] = n; W.append(q)
            else: S = step(i, S)
        for q in y.succ:
            if y.term != 'cgoto' and any(GOTO.search(L[i]) for i in range(y.a, y.b)): EDGE57[k, q] = EDGE57.get((k, q), S) & S
            else: EDGE57[k, q] = S
            n = S if IN[q] is None else IN[q] & S
            if n != IN[q]: IN[q] = n; W.append(q)
    return AT
LIVE57 = {}; EDGE57 = {}
def _live57(L, B, par):
    """what lives behind each plain call line"""
    liveness(L, B, par); LIVE57.clear()
    for y in B:
        S = set(y.live_out)
        for i in range(y.b - 1, y.a - 1, -1):
            if i not in INSIDE and _simple57(L[i]):
                z = _simple57(L[i])[2]; LIVE57[i] = (S - {'l_' + x for x in _LD57.findall(z)}) | set(rw('\t' + z)[0])
            r, f, w = rw(ln(L, i)); S = (S - f) | r | (w - f)
class _Prog57:
    """what a function's whole call tree names of the context, read or written, from the generated text (its own body, its copy where it has one, every direct callee). A call through a pointer, an import, a hand native
    or a function that is not found: everything"""
    def __init__(s, root):
        s.root = root; s.src = {}; s.pos = None; s.om = {}; s.tm = {}
    def read(s):
        s.pos = {}      # (only a process that has a place to ask about reads the program: 150 MB)
        for p in sorted(glob.glob(s.root + '/app/generated/renut_recomp.*.cpp')):
            t = rd(p); s.src[p] = t
            for m in re.finditer(r'(?m)^DEFINE_REX_FUNC\((?:__imp__)?(sub_[0-9A-F]{8})\) \{', t): s.pos[m.group(1)] = (p, m.end())
    def own(s, f):
        if f in s.om: return s.om[f]
        if s.pos is None: s.read()
        if f not in s.pos: s.om[f] = (set(), set(), True); return s.om[f]
        p, a = s.pos[f]; t = s.src[p]; m = re.compile(r'(?m)^\}').search(t, a); t = t[a:m.start()] if m else ''
        h = s.root + '/app/generated/hot/n_%s.h' % f[4:]
        if os.path.isfile(h): t += rd(h)
        t = re.sub(r'//[^\n]*', '', t); c = set(re.findall(r'(?<!\w)(?:__imp__|f_)?(sub_[0-9A-F]{8})\)?\(ctx, base', t)) - {f}
        s.om[f] = (set(re.findall(r'\bctx\.(\w+)', t)), c, not m or bool(re.search(r'REX_CALL_INDIRECT|RexCallTarget|Native\(|\b__imp__(?!sub_)\w+\(ctx|\bctx\b(?!\.\w|, base)', t))); return s.om[f]
    def quiet(s, f, X):
        """no function of f's call tree names ctx.X"""
        f = re.search(r'sub_[0-9A-F]{8}', f).group(0)
        if f not in s.tm:
            seen = {f}; W = [f]; R = set()
            while W:
                r, c, u = s.own(W.pop()); R |= r
                if u: R = None; break
                for x in c - seen: seen.add(x); W.append(x)
            s.tm[f] = R
        return s.tm[f] is not None and X not in s.tm[f]
PROG57 = [None]; ASK57 = set()
@idea
def i5507b_waits_in_the_context_whole_tree_asked(root):
    """A volatile register that lives over a real call only to be handed over behind it (`sub_X(ctx, base); .. ctx.r9 = l_r9; return;`) is handed over in front of the call; the later stores, whose field holds the value already, go. The host kept
    the value over the call in a saved register or a stack slot (a store and a load each, or a push and a pop) and then stored it into the context: the context is its slot. Exact: no function of the callee's whole call tree names ctx.X, asked of the program's text (_Prog57; form 5507 took `not loaded back` as the proof,
    which is false for a value that is only handed back: the callee may have written the field); a later store goes only where
    on every way there the context holds the local's value (must-analysis over the body; every line that takes the context, calls, or writes the local ends it). Only where all stores the value can reach from the call go, and none more often run:
    call and stores in the same innermost loop."""
    PROG57[0] = _Prog57(root)
    def fn(L, a, b, nm, par):
        if not any(_simple57(L[i]) for i in range(a, b)): return 0
        T = '\n'.join(L[a:b]); refs = set(re.findall(r'(?m)^\tPPC\w+& ?((?:l_)?\w+) = ', T)) | set(REG.findall(par))
        B, lab, ok = blocks(L, a, b, par)
        if not ok or any('l_' in x for x in re.findall(r'[(,=]\s*&(l_\w+)', T)): return 0
        LP = _loops55(B); k = 0
        blk = {i: q for q, y in enumerate(B) for i in range(y.a, y.b)}
        for c in range(a, b):
            if c in INSIDE: continue
            p = _simple57(L[c])
            if not p: continue
            _live57(L, B, par); had = set(_HO57.findall(p[0])); back = set(_LD57.findall(p[2]))
            for X in sorted({x[2:] for x in LIVE57[c] if x.startswith('l_')} - had - back):
                r = 'l_' + X
                if r in refs or not re.fullmatch(r'r(?:[3-9]|1[0-2])|f(?:\d|1[0-3])|v(?:\d|1[0-3])', X): continue
                # every line the value reaches: only hand-overs may read it
                seen = set(); st = [(blk[c], c + 1)]; stores = []; bad = False
                while st and not bad:
                    q, i = st.pop(); y = B[q]; go = True
                    while i < y.b:
                        t = strip_cmt(ln(L, i).rstrip('\r')); h = X in _HO57.findall(t); t2 = _HO57.sub(lambda m: '' if m.group(1) == X else m.group(0), t)
                        rr, ff, ww = rw(t2)
                        if i not in INSIDE and t.startswith('\t{ ') and ' else ' not in t and not re.search(r'\bif \((?!s\.(?:Open|Stopped)\(\)\))', t) and X in _LD57.findall(t2):
                            z = _LD57.sub(lambda m: '' if m.group(1) == X else m.group(0), t2)      # loaded back: written whole
                            if r not in rw(z)[0] | rw(z)[2]: rr = rr - {r}; ff = ff | {r}
                        if h: stores.append(i)
                        if r in rr or (r in ww and r not in ff): bad = True; break
                        if r in ff: go = False; break
                        i += 1
                    if bad or not go: continue
                    for z in y.succ:
                        if z not in seen: seen.add(z); st.append((z, B[z].a))
                if bad or not stores or any(LP[blk[i]] != LP[blk[c]] for i in stores): continue
                if not PROG57[0].quiet(p[1], X): continue
                old = L[c]; L[c] = L[c].replace('REX_CARD_FLUSH(); ' + p[1], 'ctx.%s = %s; REX_CARD_FLUSH(); %s' % (X, r, p[1]), 1)
                if L[c] == old: continue
                ASK57.clear(); ASK57.add(X)
                AT = _st57(L, B, None)
                und = {c: old}; good = True
                for i in sorted(set(stores)):
                    if X in AT.get(i, ()): continue
                    q = blk[i]; y = B[q]; st_ = 'ctx.%s = %s;' % (X, r)      # the store of a join: on the ways that do not come from the call
                    if any(X in _HO57.findall(L[j]) or r in rw(ln(L, j))[2] or _OTH57.search(_LD57.sub('', _HO57.sub('', strip_cmt(L[j])))) for j in range(y.a, i)) or q == 0 or q in y.pred: good = False; break
                    for p_ in set(y.pred):
                        if X in EDGE57.get((p_, q), ()): continue
                        e = B[p_].b - 1; t = strip_cmt(L[e].rstrip('\r')); g = [m for m in re.finditer(r'\bgoto (\w+);', t) if m.group(1) in y.labels]
                        und.setdefault(e, L[e])
                        if len(g) == 1 and (B[p_].term == 'goto' or p_ + 1 != q): L[e] = t[:g[0].start()] + '{ ' + st_ + ' ' + g[0].group() + ' }' + t[g[0].end():]
                        elif not g and p_ + 1 == q and e not in INSIDE and re.match(r'^\t[^\t#].*;$', t) and not re.match(r'^\t(?:if|goto|return|\{)', t): L[e] = t + ' ' + st_
                        else: good = False; break
                    if not good: break
                if good: AT = _st57(L, B, None); good = all(X in AT.get(i, ()) for i in set(stores))
                if not good:
                    for i, l in und.items(): L[i] = l
                    continue
                for i in set(stores):
                    L[i] = re.sub(r'\bctx\.%s = %s; ?' % (X, r), '', L[i], count=1)
                    if not strip_cmt(L[i]).strip(): L[i] = '\t;  // batch 11, idea 5507: the context holds them since the call'
                k += 1
        return k
    each(root, fn, 'i5507b_waits_in_the_context_whole_tree_asked', r'\bctx\.\w+ = l_\w+;')

# ---- 5508: a frame doubleword with a part stored over it is put together from the registers
_ST58 = re.compile(r'^\tBANJO_HOT_STORE_D_(U8|U16|U32|U64|F64BE)\((?:REX_R1P?\(l_r1\.u32\)|REX_RQ\(l_r1\)|l_r1\.u32), (-?\d+), ((?:l_)?[rf]\d+)\.(u8|u16|u32|u64|f64)\);\s*$')
_LD58 = re.compile(r'^\t((?:l_)?[rf]\d+)\.u64 = REX_LOAD_D_U64\((?:REX_R1P?\(l_r1\.u32\)|REX_RQ\(l_r1\)|l_r1\.u32), (-?\d+)\);\s*$')
_SP58 = re.compile(r'^\t(?:REX_DEAD_LR_SAVE|REX_DEAD_SAVE|REX_CHAIN_STORE)?\(?(?:if \(s\.Note\([^;]*\)\) )?(?:BANJO_HOT_STORE_D_(\w+?)\((?:REX_R1P?\(l_r1\.u32\)|REX_RQ\(l_r1\)|l_r1\.u32), (-?\d+), [^;]*\)|simde_mm_store_si128\(\(simde__m128i\*\)REX_STACK_VEC\((?:REX_R1P?\(l_r1\.u32\)|l_r1\.u32), (-?\d+), ea\), [^;]*\))\)?;\s*$')
_NM58 = re.compile(r'^\t(?:;|s\.Hit\(\d+\);|if \(s\.Stopped\(\)\) return;|(?:l_)?(?:r|f|fb|v|cr)\d+\.(?:\w+ = |compare[<(])[^;]*;|ea = [^;]*;|temp\.\w+ = [^;]*;|ctx\.fpscr\.\w+\(\);|REX_FLUSH_KNOWN_\w+\(\);|rex_\w+ = [^;]*;|t\d+_\w+ = [^;]*;)?\s*$')
_SZ58 = {'U8': 1, 'U16': 2, 'U32': 4, 'U64': 8, 'F64BE': 8, 'F32BE': 4, 'F32ANY': 4, 'F32': 4, 'F64': 8}
_H58 = '''// batch 11, idea 5508: a double with one of its halfwords or words (0 the lowest) replaced, as the game does it through its stack frame (frexp, ldexp, log): in the register
#if defined(__aarch64__) || defined(_M_ARM64)
#define REX_DOUBLE_PART_(N, K, T, Q) [[gnu::always_inline]] static inline double RexDoublePart##N##_##K(double d, uint64_t p) { return vget_lane_f64(vreinterpret_f64_##Q(vset_lane_##Q((T)p, vreinterpret_##Q##_f64(vdup_n_f64(d)), K)), 0); }
#else
#define REX_DOUBLE_PART_(N, K, T, Q) [[gnu::always_inline]] static inline double RexDoublePart##N##_##K(double d, uint64_t p) { return std::bit_cast<double>((std::bit_cast<uint64_t>(d) & ~(uint64_t((T)~(T)0) << (N * K))) | (uint64_t((T)p) << (N * K))); }
#endif
REX_DOUBLE_PART_(16, 0, uint16_t, u16) REX_DOUBLE_PART_(16, 1, uint16_t, u16) REX_DOUBLE_PART_(16, 2, uint16_t, u16) REX_DOUBLE_PART_(16, 3, uint16_t, u16)
REX_DOUBLE_PART_(32, 0, uint32_t, u32) REX_DOUBLE_PART_(32, 1, uint32_t, u32)'''
@idea
def i5508_doubleword_with_a_part_stored_over(root):
    """`stfd f1,-16(r1); sth r11,-16(r1); lfd f0,-16(r1)` (frexp, ldexp, log, copysign): the double takes the halfword in its register (one lane insert), not from memory, where the load of eight bytes behind the store of two waits on the Cortex-A57
    until both are in the cache. The same for a word, and for a doubleword of two words. Exact: the same straight stretch, r1 the same, between the stores and the load only register work and stores to other known bytes of the frame (a store through
    any other register ends it); the values are kept in locals where they are stored; the stores stay."""
    def fn(L, a, b, nm, par):
        n = 0; M = {}; dec = {}; ins = {}
        def keep(j):
            if j not in dec:
                m = _ST58.match(strip_cmt(L[j].rstrip('\r'))); f = m.group(1) == 'F64BE'; dec[j] = ('rex_pd%d_' if f else 'rex_pw%d_') % len(dec)
                ins[j] = '\t%s = %s.%s;  // batch 11, idea 5508\n' % (dec[j], m.group(3), m.group(4))
            return dec[j]
        out = {}
        for i in range(a, b):
            t = strip_cmt(L[i].rstrip('\r')); m = _LD58.match(t)
            if m:
                o = int(m.group(2)); S = [M.get(k) for k in range(o, o + 8)]
                if None not in S and len(set(S)) > 1:
                    P = {}
                    for j in set(S):
                        q = _ST58.match(strip_cmt(L[j].rstrip('\r'))); P[j] = (q.group(1), int(q.group(2))) if q else None
                    v = None
                    if None not in P.values():
                        base = [j for j in P if P[j][0] == 'F64BE' and P[j][1] == o]; rest = [j for j in P if j not in base]
                        whole = all(all(S[k] == j for k in range(8) if P[j][1] <= o + k < P[j][1] + _SZ58[P[j][0]]) and o <= P[j][1] and P[j][1] + _SZ58[P[j][0]] <= o + 8 for j in rest)
                        if whole and len(base) == 1 and rest and all(P[j][0] in ('U16', 'U32') and (o + 8 - P[j][1] - _SZ58[P[j][0]]) % _SZ58[P[j][0]] == 0 for j in rest):
                            v = keep(base[0])
                            for j in sorted(rest): z = _SZ58[P[j][0]]; v = 'RexDoublePart%d_%d(%s, %s)' % (8 * z, (o + 8 - P[j][1] - z) // z, v, keep(j))
                            v = '.f64 = ' + v if m.group(1).lstrip('l_')[0] == 'f' else '.u64 = std::bit_cast<uint64_t>(%s)' % v
                        elif whole and not base and all(P[j][0] == 'U32' for j in rest):
                            h, l = sorted(rest, key=lambda j: P[j][1]); v = '.u64 = (uint64_t(uint32_t(%s)) << 32) | uint32_t(%s)' % (keep(h), keep(l))
                    if v: out[i] = '\t%s%s;  // batch 11, idea 5508' % (m.group(1), v); n += 1
                continue
            if t.startswith('\t//') or not t.strip(): continue
            q = _SP58.match(t)
            if q:
                o, z = (int(q.group(3)), 16) if q.group(3) else (int(q.group(2)), _SZ58.get(q.group(1), 0))
                if not z: M = {}; continue
                for k in range(o, o + z): M[k] = i
                continue
            if not _NM58.match(t) or re.search(r'\bl_r1\.\w+ = |STORE|asm|sub_', t): M = {}
        if n:
            for i, s in out.items(): L[i] = s
            for j, s in ins.items(): L[j] = s + L[j]
            pw = [x for x in dec.values() if x[5] == 'w']; pd = [x for x in dec.values() if x[5] == 'd']
            L[a] = (('\tuint64_t %s;' % ', '.join(pw) if pw else '\t') + (' double %s;' % ', '.join(pd) if pd else '') + '  // batch 11, idea 5508\n') + L[a]; got[0] = 1
        return n
    got = [0]
    each(root, fn, 'i5508_doubleword_with_a_part_stored_over', cond=r'BANJO_HOT_STORE_D_(?:U16|U32)\(')
    if got[0]: pch_add(root, 'batch 11, idea 5508', _H58.split('\n'))

# ---- 5513: a store through a pointer into the caller's frame that the caller writes over before anybody can read it (what 5511 leaves behind once the value goes by a register), and the same in one body
_ADD13 = re.compile(r' (?:rex_fw_\w+ = uint\d+_t\([^;]*\);|if \(rex_fo_\w+\) \*rex_fo_\w+ = [^;]*;)')
_NIL13 = re.compile(r'^\t(?:s\.Hit\(\d+\);|if \(s\.Stopped\(\)\) return;|REX_STACK_RANGE\(l_r1\);|REX_FUNC_PROLOGUE\(\);|ctx\.fpscr\.(?:dis|en)ableFlushMode\(\);|goto \w+;|return;|;|\{ if \(s\.Open\(\)\) return; \w+\.u64 = REX_QUERY_TIMEBASE\(\); \})$')
_MST13 = re.compile(r'^\tBANJO_HOT_STORE_(D_)?(U8|U16|U32|U64|F32BE|F64BE)\((?:REX_R1P?\(|REX_SD\(|REX_RQ\()?((?:l_)?r\d+)(?:\.u32)?\)?, (?:(-?\d+), )?(?:(?:l_|ll_)?\w+\.\w+)\);$')
def _plain13(l): return _ADD13.sub('', re.sub(r'\s*/\*.*?\*/', '', strip_cmt(l).rstrip('\r'))).rstrip()
def _next13(L, i, b, pos):
    t = strip_cmt(L[i]); nx = [pos[g] for g in GOTO.findall(t) if g in pos] if t[:3] != '\t//' else []
    if not re.match(r'^\t(?:goto \w+|return);', t): nx.append(i + 1)      # (b: the end of the body)
    return nx
def _dead13(L, a, b):
    """5502's flow, with 5511's additions behind a store passed over: after(i) = the bytes (from r1 at the entry) that every way behind line i writes over before anything may read them"""
    st = _dist(L, a, b, None)
    if st is None: return None, None
    pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}; kind = {}
    for i in range(a, b):
        t = _plain13(L[i])
        if i not in st or not t.strip() or t.startswith('\t//') or LABEL.match(t) or _NIL13.match(t) and 'return;' not in t.replace('if (s.Stopped()) return;', '').replace('if (s.Open()) return;', ''): kind[i] = ('n',); continue
        if INC.search(t) and 'ctr' not in t: kind[i] = ('x',); continue
        m = _FS55.match(t)
        if m and m.end() == len(t): kind[i] = ('s', int(m.group(2)) + st[i], _FSZ[m.group(1)]); continue
        m = _FV55.match(t) or _FP55.match(t)
        if m: kind[i] = ('v', int(m.group(1 if m.re is _FV55 else 2)) + st[i], 16); continue
        if '{' in t or 'STORE' in t or 'return' in t: kind[i] = ('x',); continue
        rd_ = [(int(m.group(2)) + st[i], _FLZ[m.group(1)]) for m in _FL55.finditer(t)]
        u = _FL55.sub('0', t); g = [(m.group(1) or m.group(2)) for m in _GL55.finditer(u)]; u = _GL55.sub('0', u)
        if all(_image55(L, a, i, r) for r in g) and '*' not in re.sub(r' \* ', ' ', u) and '[' not in u and 'asm' not in u and not _QUIET55.search(u): kind[i] = ('r', rd_)
        else: kind[i] = ('x',)
    out = {}; ch = True
    def after(i):
        nx = _next13(L, i, b, pos)
        if not nx or b in nx: return frozenset()
        v = [out[j] for j in nx if j in out]
        return frozenset.intersection(*v) if v else None
    while ch:
        ch = False
        for i in range(b - 1, a - 1, -1):
            S = after(i); k = kind[i]
            if k[0] == 'x': S = frozenset()
            if S is None: continue
            if k[0] in 'sv': S = S | frozenset(range(k[1], k[1] + k[2]))
            elif k[0] == 'r':
                for o, n in k[1]: S = S - frozenset(range(o, o + n))
            if out.get(i) != S: out[i] = S; ch = True
    return kind, after
def _facts13(h, x):
    """per line the registers known as (register at entry, distance), in front of it"""
    F = {}
    for k, y in enumerate(getattr(x, 'B', ())):
        if x.inn[k] is None: continue
        S = [dict(x.inn[k][0]), dict(x.inn[k][1]), x.inn[k][2]]
        for i in range(y.a, y.b): F[i] = dict(S[0]); h.step(x, S, i)
    return F
def _reads13(l, F):
    """the words a statement may read, as (register at entry, distance, bytes), and with a '!' in front those it writes; None: anything"""
    t = _plain13(l)
    if not t.strip() or t.startswith('\t//') or LABEL.match(t) or _NIL13.match(t): return []
    m = _MST13.match(t)
    if m:      # a store is no read; but one that may leave the thread's stack could tell another thread to look: it has to be a word of the frame too (asked at the call)
        f = F.get(m.group(3)); return None if f is None or f[0] == '#' else [('!', f[0], f[1] + int(m.group(4) or 0), FY_SZ[m.group(2)])]
    if '{' in t or 'STORE' in t or 'f_sub_' in t or INC.search(t): return None
    R = []
    for m in FY_LD.finditer(t):
        f = F.get(m.group(4))
        if f is None: return None
        R.append((f[0], f[1] + int(m.group(5) or 0), int(m.group(3)) // 8))
    u = FY_LD.sub('0', t)
    if '*' in re.sub(r' \* ', ' ', u) or '[' in u or 'asm' in u or 'LOAD' in u.replace('REX_VALUE_LOAD(', '(') or _QUIET55.search(u): return None
    return [k for k in R if not (k[0] == '#' and 0x80010000 <= (k[1] & 0xFFFFFFFF) < 0xFFFF0000)]
def _given13(h, x):
    """the stores of an inlined member through a register it was given: {(register, distance, bytes): (its lines, the words that may be read behind them)}; only keys whose every store can be judged"""
    L = h.L; F = _facts13(h, x); pos = {LABEL.match(L[i]).group(1): i for i in range(x.a, x.b) if LABEL.match(L[i])}; G = {}; bad = set()
    for i in range(x.a, x.b):
        m = _MST13.match(_plain13(L[i])) if i in F else None
        if not m or i in x.within: continue
        f = F[i].get(m.group(3))
        if f is None or f[0] == '#' or f[0] not in x.P or f[0] == 'l_r1': continue
        key = (f[0], f[1] + int(m.group(4) or 0), FY_SZ[m.group(2)]); seen = set(); work = [j for j in _next13(L, i, x.b, pos)]; R = set(); ok = True
        while work and ok:
            j = work.pop()
            if j in seen or j >= x.b: continue
            seen.add(j); r = _reads13(L[j], F[j]) if j in F else None
            if r is None: ok = False; break
            R.update(r); t = _plain13(L[j])
            if t != '\treturn;': work += _next13(L, j, x.b, pos)
        if not ok: bad.add(key); continue
        g = G.setdefault(key, ([], set())); g[0].append(i); g[1].update(R)
    return {k: v for k, v in G.items() if k not in bad}
def _file13(s):
    L = s.split('\n'); h = FrameWords11B(L); n = 0; given = {}; flags = {}; todo = []
    for f, x in h.F.items():
        if x.sum is None or not getattr(x, 'B', None): continue
        kind = after = F = None
        for i in range(x.a, x.b):
            c = fy_call(fy_cut(L[i])); own = _FS55.match(L[i]) and _ADD13.search(L[i])
            if not c and not own: continue
            if c:
                g = h.F.get(c[0]); A = c[1]
                if g is None or not g.inl or g is x or g.sum is None: continue
                for _ in h.Y.walk([g.k]) if g.nm not in given else (): given[g.nm] = _given13(h, g)
                if not given[g.nm]: continue
            if kind is None:
                for _ in h.Y.walk([x.k]): kind, after = _dead13(L, x.a, x.b)
                if kind is None: break
                F = _facts13(h, x)
            S = after(i) or frozenset()
            if not S: continue
            if own:
                if kind[i][0] == 's' and S >= frozenset(range(kind[i][1], kind[i][1] + kind[i][2])): todo.append((i, None, None))
                continue
            if i not in F or i in x.within: continue
            mp = dict(zip(g.P, (F[i].get(q) for q in A)))
            def at(k): return k if k[0] == '#' else None if mp.get(k[0]) is None else (mp[k[0]][0], mp[k[0]][1] + k[1], k[2])
            hit = []
            for k, (lines, R) in given[g.nm].items():
                q = at(k)
                if q is None or q[0] != 'l_r1' or not S >= frozenset(range(q[1], q[1] + q[2])): continue
                if all(at(r[1:]) is not None and at(r[1:])[0] == 'l_r1' if r[0] == '!' else at(r) is not None and h.apart(q, at(r)) for r in R): hit.append(k)
            if hit: todo.append((i, g, hit))
    name = lambda k: 'rex_dw_' + fy_name(k)
    for i, g, hit in todo:
        if g is None:
            m = _FS55.match(L[i]); L[i] = '\t;' + L[i][m.end():].rstrip('\r') + ('' if '//' in L[i] else '  // idea 5513: a word of the frame that is written over before anybody can read it'); n += 1; continue
        flags.setdefault(g.nm, set()).update(hit)
    for i, g, hit in todo:
        if g is None: continue
        W = sorted(flags[g.nm]); m = re.search(r'(%s\(ctx, base, s[^;{}()]*)\);' % g.nm, L[i]); A = [q for q in m.group(1).split(', ')[3:]]; P = len(g.par.split(',')) - 3
        assert len(A) <= P and all(re.match(r'\s*(?:const )?uint64_t\* rex_f[oi]_', q) for q in g.par.split(',')[3 + len(A):]), L[i][:200]
        L[i] = L[i][:m.end(1)] + ''.join(', nullptr' for _ in range(P - len(A))) + ''.join(', true' if k in hit else ', false' for k in W) + L[i][m.end(1):]; n += len(hit)
    for f, x in h.F.items():
        if x.nm not in flags: continue
        W = sorted(flags[x.nm])
        for k in W:
            for i in given[x.nm][k][0]: L[i] = '\tif (!%s) ' % name(k) + L[i][1:]
        first = True
        for i in range(len(L)):
            if '\tf_sub_' in L[i] or not re.search(r'\bvoid %s\(' % x.nm, L[i]): continue
            m = re.search(r'\bvoid %s\((.*)\)( \{|;)\r?$' % x.nm, L[i]); assert m, L[i][:200]
            L[i] = L[i][:m.end(1)] + ''.join(', bool %s%s' % (name(k), ' = false' if first else '') for k in W) + L[i][m.end(1):]; first = False
    return '\n'.join(L) if n else s, n
def i5513_store_the_caller_writes_over(root):
    n = nf = 0
    for p in HOT(root):
        s = rd(p)
        if 'rex_f' not in s: continue
        t, k = _file13(s)
        if k: wr(p, t); n += k; nf += 1
    print('i5513_store_the_caller_writes_over: %d places in %d files' % (n, nf))
IDEAS['i5513_store_the_caller_writes_over'] = i5513_store_the_caller_writes_over

# ---- 5519: a loaded word asked in both widths anywhere on its way is swapped once
_CALL19 = re.compile(r'\bf_sub_([0-9A-F]{8})\(ctx, base, s(?:, (.*?))?\);')
_LD19 = re.compile(r'^\t((?:l_|ll_)?r\d+)\.u64 = (REX_LOAD_(?:D_)?U32\((?:[^;()]|\((?:[^;()]|\([^;()]*\))*\))*\));(\s*(?:/\*fwd\*/)?\s*)$')
_PAIR19 = re.compile(r'(?<![\w.])((?:l_|ll_)?r\d+)\.u64 = (rex_w[ab]_);')
_SUM19 = re.compile(r'^\t((?:l_|ll_)?r\d+)\.[us]64 = ((?:l_|ll_)?r\d+)\.[us]64 [+-] (?:(-?\d+)|((?:l_|ll_)?r\d+)\.[us]64);\s*$')
_CP19 = re.compile(r'^\t((?:l_|ll_|t_|m_)?r\d+)\.[us]64 = ((?:l_|ll_|t_|m_)?r\d+)\.[us]64;(?:\s*(?:/\*fwd\*/)?\s*)$')
_OCC19 = re.compile(r'(?<![\w.])((?:l_|ll_|t_|m_)?r\d+)(?![\w(])(?:\.(\w+))?')
_EQ19 = re.compile(r'\b((?:l_)?cr\d)\.compare<\w+>\(')
def _needs19(t, eq):
    """(register, class) of every reading of a general register in one statement: W the whole register, N its low word, S stored as a word (GCC stores the word as it was loaded), E asked for equality only, Z against nothing, G greater or less than nothing"""
    out = []
    for m in _OCC19.finditer(t):
        r, f = m.group(1), m.group(2); p = t[:m.start()]; a = t[m.end():m.end() + 24]
        if f in ('u64', 's64', None) and re.match(r' = ', a) and not re.search(r'[=(]\s*$', p): continue
        if f is None:
            q = re.search(r'\b(\w+)\($', p)
            if q and q.group(1) == 'REX_RQ_LESS': out.append((r, 'N')); continue
            out.append((r, 'W'))
            if q and re.search(r'\bBANJO_HOT_STORE_D_\w+_C\(REX_\w+\($', p): out.append((r, 'N'))
        elif f in ('u64', 's64'): out.append((r, 'W'))
        elif f in ('u32', 's32'):
            if re.search(r'\b(?:REX_LOAD_(?!D_)\w+|REX_RAW_ADDR|BANJO_HOT_STORE_(?!D_)\w+)\($', p) and re.match(r'[,)]', a):
                out.append((r, 'W'))
                if re.search(r'STORE_\w+_C\($', p): out.append((r, 'N'))
            elif re.search(r'\bcompare<\w+>\($', p) and a.startswith(', 0, xer'): out.append((r, 'Z' if eq else 'G'))
            elif re.search(r'STORE_\w*U32\w*\(.*, $', p) and a.startswith(')'): out.append((r, 'S'))
            elif eq and re.search(r'\bcompare<\w+>\((?:[^;]*, )?$', p): out.append((r, 'E'))
            else: out.append((r, 'N'))
        else: out.append((r, 'N'))
    return out
_VL19 = re.compile(r'^\t((?:l_|ll_)?r\d+)\.u64 = REX_VALUE_LOAD\((REX_LOAD_(?:D_)?U32\(.*\))\);(\s*(?:/\*fwd\*/)?\s*)$')
_CALC19 = re.compile(r'^(\t((?:l_|ll_)?r\d+)\.u64 = )(\(\(uint32_t\)\((?:l_|ll_)?r\d+\.u32 << \d+\)\)|\(?(?:l_|ll_)?r\d+\.u32 >> \d+\)?|\(?(?:l_|ll_)?r\d+\.u(?:32|16|8) & (?:0x[0-9A-Fa-f]{1,8}u?|\d+)\)?|\(\((?:l_|ll_)?r\d+\.u32 >> \d+\) & 0x[0-9A-Fa-f]{1,8}u?\)|\(?\(?__builtin_rotateleft32\((?:l_|ll_)?r\d+\.u32, \d+\)(?: & 0x[0-9A-Fa-f]{1,8}u?\)?)?\)?);')
def _file19(s, mode='load'):
    no = set('SE') - {'loadE': set('E'), 'loadS': set('S'), 'loadSE': set('SE'), 'loadX': set('SE')}.get(mode, set())
    L = s.split('\n'); Y = bodies(L); n = 0
    twice = collections.Counter(nm for a, b, nm, par in Y); P = {}; info = {}; done = {}
    for a, b, nm, par in Y: P[nm[6:]] = [q.strip().split('&')[-1].strip() for q in par.split(',')[3:]]
    names = {x[2][6:]: x for x in Y if twice[x[2]] == 1}; at = {x[2][6:]: k for k, x in enumerate(Y)}
    # what a member asks of the registers it is handed, and which of them it may set: the members of members first
    calls = {f: [g for i in range(a, b) for g, A in _CALL19.findall(strip_cmt(L[i]) if not L[i].startswith('\t//') else '')] for f, (a, b, nm, par) in names.items()}
    order = []; seen = set()
    def visit(f, d=0):
        if f in seen or f not in names or d > 60: return
        seen.add(f)
        for g in calls[f]: visit(g, d + 1)
        order.append(f)
    for f in sorted(names): visit(f)
    for f, (a, b, nm, par) in zip(order, Y.walk([at[f] for f in order])):
        B, lab, ok = blocks(L, a, b, par); inside = set(INSIDE); scoped = set(SCOPED)
        if not ok or not B or len(B) > 1500: continue
        liveness(L, B, par); mine = set(P[f])
        T = [strip_cmt(L[i]) if not L[i].startswith('\t//') and not L[i].startswith('#') else '' for i in range(a, b)]; W = {}; N_ = {}
        def line(i):
            if i in N_: return N_[i]
            t = T[i - a]; eq = False; m = _EQ19.search(t)
            if m:
                eq = True; cr = m.group(1)
                for j in range(i + 1, min(b, i + 14)):
                    u = T[j - a]
                    if re.search(r'(?<![\w.])%s\.(?:lt|gt|so)\b|[(,] ?%s[,)]' % (cr, cr), u): eq = False; break
                    if re.search(r'(?<![\w.])%s\.compare' % cr, u) or re.match(r'^\t(?:return|goto )', u): break
            c = _CALL19.search(t)
            if c:
                A = [z.strip() for z in c.group(2).split(',')] if c.group(2) else []; t2 = t[:c.start()] + t[c.end():]
                N_[i] = (_needs19(t2, eq), c.group(1), A)
            else: N_[i] = (_needs19(t, eq), None, ())
            W[i] = set(rw(L[i])[2])
            if c and c.group(1) in info:
                g = c.group(1); o = {q for p, q in zip(P[g], A) if p not in info[g][1]}
                W[i] -= {q for q in o if not re.search(r'(?<![\w.])%s(?:\.\w+)? = ' % re.escape(q), t2)}
            return N_[i]
        need = {}; feed = {}; defs = {}
        here = {i: k for k, y in enumerate(B) for i in range(y.a, y.b)}
        def step(S, i, rec):
            t = T[i - a]
            if not t or t.startswith('\ts.Hit'): return
            m = _CP19.match(t)
            if m and i not in inside: S[m.group(1)] = S.get(m.group(2), ('in', m.group(2))); return
            nd, g, A = line(i); q = _SUM19.match(t) if i not in inside else None
            if rec:
                if q:
                    for r in (q.group(2), q.group(4)):
                        if r: feed.setdefault(S.get(r, ('in', r)), set()).add(('at', i, q.group(1)))
                else:
                    for r, c in nd:
                        v = S.get(r, ('in', r)); need.setdefault(v, set()).add(c)
                        if mode == 'loadX' and c in 'NG' and v[0] == 'at': need[v].add('N'); need[v].add('H' if here.get(v[1]) == here.get(i) else 'L')      # as a number in its own block; as a number in a later one
                if g:
                    for p, r in zip(P.get(g, ()), A):
                        if not re.match(r'(?:l_|ll_|t_|m_)?r\d+$', r): continue
                        v = S.get(r, ('in', r))
                        if g in info:
                            need.setdefault(v, set()).update(info[g][0].get(p, ()))
                        else: need.setdefault(v, set()).update('NW')
                        if r in W[i] and g in info and p in info[g][2]: need.setdefault(v, set()).add('W')
            for r in W[i]:
                S[r] = ('at', i, r)
        inn = [None] * len(B); inn[0] = {}; todo = [0]; it = 0
        while todo:
            k = min(todo); todo.remove(k); it += 1
            if it > 9000: break
            S = dict(inn[k])
            for i in range(B[k].a, B[k].b): step(S, i, 0)
            for q in B[k].succ:
                if inn[q] is None: m = dict(S)
                else:
                    m = {}
                    for r in set(S) | set(inn[q]):
                        x, y = S.get(r, ('in', r)), inn[q].get(r, ('in', r)); m[r] = x if x == y else ('phi', q, r)
                if m != inn[q]:
                    inn[q] = m
                    if q not in todo: todo.append(q)
        if todo: continue
        out = {}; thru = set()
        for k, y in enumerate(B):
            if inn[k] is None: continue
            S = dict(inn[k])
            for i in range(y.a, y.b): step(S, i, 1)
            for q in y.succ:
                for r in B[q].live_in:
                    v = S.get(r, ('in', r))
                    if inn[q].get(r, ('in', r)) != v: need.setdefault(v, set()).add('W')
            if y.term == 'ret' or not y.succ:
                for r in mine:
                    v = S.get(r, ('in', r))
                    if v[0] != 'in': need.setdefault(v, set()).add('W')
                    else: thru.add(r)
        ch = True
        while ch:
            ch = False
            for v, F in feed.items():
                g = set().union(*(need.get(x, set()) for x in F)); g = ({'W'} if 'W' in g else set()) | ({'N'} if g & set('NSE') else set())
                if not g <= need.setdefault(v, set()): need[v] |= g; ch = True
        wr_ = set().union(*(W[i] for i in W)) & mine if W else set()
        info[f] = ({r: set(need.get(('in', r), ())) for r in mine}, wr_, thru)
        for i in range(a, b):
            if i in inside or i in scoped or not T[i - a]: continue
            t = T[i - a]; m = _LD19.match(t)
            if mode == 'sum':
                q = _SUM19.match(t); m = None
                if q and not re.match(r'(?:l_|m_)?r1$', q.group(1)):
                    v = need.get(('at', i, q.group(1)), set())
                    if {'N', 'W'} <= v: n += 1; done[i] = 'sum'; L[i] = '\t%s.u64 = REX_ONE_SUM(%s);' % (q.group(1), t.split(' = ', 1)[1].rstrip().rstrip(';')) + L[i][len(t.rstrip()):]
                continue
            if mode == 'calc':
                q = _CALC19.match(t)
                if q:
                    v = need.get(('at', i, q.group(2)), set())
                    if {'N', 'W'} <= v: n += 1; done[i] = 'calc'; L[i] = q.group(1) + 'REX_VALUE_LOAD(' + q.group(3) + ');' + L[i][len(t.rstrip()):]
                continue
            if mode in ('back', 'eq'):
                q = _VL19.match(t)
                if q:
                    v = need.get(('at', i, q.group(1)), set())
                    if not {'N', 'W'} <= v and (mode == 'back' or 'N' not in v and v & set('SE')): n += 1; done[i] = mode + ' ' + ''.join(sorted(v)); L[i] = '\t%s.u64 = %s;' % (q.group(1), q.group(2)) + L[i][len(t.rstrip()):]
                continue
            if m:
                v = need.get(('at', i, m.group(1)), set())
                if ({'N', 'W'} <= v or {'H', 'L'} <= v) and not v & no: done[i] = 'load'; L[i] = '\t%s.u64 = REX_VALUE_LOAD(%s);%s' % (m.group(1), m.group(2), L[i][len(t.rstrip()) - len(m.group(3).rstrip()):]) ; n += 1
            elif 'rex_wa_' in t:
                def one(q):
                    nonlocal n
                    v = need.get(('at', i, q.group(1)), set())
                    if ({'N', 'W'} <= v or {'H', 'L'} <= v) and not v & no: n += 1; done[i] = 'pair'; return '%s.u64 = REX_VALUE_LOAD(%s);' % (q.group(1), q.group(2))
                    return q.group(0)
                L[i] = _PAIR19.sub(one, t) + L[i][len(t):]
    return ('\n'.join(L), n, done) if n else (s, 0, done)
def _run19(root, mode, name):
    n = nf = 0
    if 'REX_VALUE_LOAD' in rd(PCH(root)):
        for p in HOT(root):
            s = rd(p); t, k, _ = _file19(s, mode)
            if k: wr(p, t); n += k; nf += 1
    print('%s: %d places in %d files' % (name, n, nf))
def i5519_word_in_both_widths_swapped_once(root):
    """A loaded word asked as 32 bits (a compare, a sum, the store card of its address) and as the whole register (the base of an access, a copy, a value that lives on over a join) anywhere on its way, followed through copies, sums and the
    members it is handed to: its swapped value goes through 1173's empty asm as 64 bits, so one byte swap serves both widths. 1173 asks only the straight stretch behind the load and leaves every base of a displaced access out. The same value."""
    _run19(root, 'load', 'i5519_word_in_both_widths_swapped_once')
IDEAS['i5519_word_in_both_widths_swapped_once'] = i5519_word_in_both_widths_swapped_once
def i5529_number_here_and_later_on(root):
    """A loaded word that is a number in the block that loads it (a compare, also greater or less than nothing) and a number again in a later block: GCC carries it there as the whole register beside the 32 bits it looks at here, two byte swaps.
    Behind 5519, 5523 and 5523s: 1173's empty asm, one register. The same value."""
    _run19(root, 'loadX', 'i5529_number_here_and_later_on')
IDEAS['i5529_number_here_and_later_on'] = i5529_number_here_and_later_on

# ---- 5530: an access a few bytes below a register hands the register to the address as the accesses above it do
_NEG30 = re.compile(r'\bREX_R1(E?)\(((?:l_|ll_|t_)?r(?!1\b)\d+)\.u32(?:, (\d+))?\)(?=, -\d+\b)')
_PCH30 = r'''
// batch 10, agent CC (5530): the 64-bit self of a register that is known to point into the map (847), for an access a few bytes below it: the same address asm as for the accesses above it, so GCC makes the address once
#if defined(__SWITCH__) && defined(__aarch64__) && !defined(REX_RQN) && !defined(REX_ADDR_SHARED_OFF)
template <int K> struct RexR64N { u64 v; [[gnu::always_inline]] constexpr operator u32() const { return (u32)v; } };
template <int K> [[gnu::always_inline]] static inline u64 rex_addr_reg_(RexR64N<K> x) { return x.v; }
@TRAITS@
#define REX_RQN(r, k) (RexR64N<(k)>{(r).u64})
#elif !defined(REX_RQN)
#define REX_RQN(r, k) REX_R1((r).u32)
#endif
'''
_TRAITS30 = ('template <int K> inline constexpr int rex_ep_v<RexR64N<K>> = K;\ntemplate <int K> inline constexpr bool rex_is_r1e_v<RexR64N<K>> = true;',   # (with CA's 5324)
             'template <int K> inline constexpr bool rex_is_r1_v<RexR64N<K>> = true;')                                                                 # (without it)
def i5530_negative_displacement_by_the_registers_64_bits(root):
    """Q's 847 lets an access a few bytes below a register share its host pointer (the register is known to point into the map), but hands the register over as 32 bits (REX_R1, the frame's form), while the accesses at 0 and above hand
    over the 64-bit register (REX_RQ, 809): two different operands of the address asm for GCC, the address is made twice. The asm reads the low half only: the same address. The frame's own accesses stay as they are."""
    s = rd(PCH(root)); n = nf = 0; ep = 'rex_is_r1e_v<RexR1E<K>>' in s; at = s.find('#define REX_R1E(x, k) REX_R1(x)') if ep else s.find('#define REX_STORE_D_U64(r, d, y) (*(')
    if at < 0 or 'bool rex_is_r1_v = ' not in s: print('i5530: 0 places in 0 files'); return
    for p in HOT(root):
        t = rd(p); u, k = _NEG30.subn(lambda m: 'REX_RQN(%s, %s)' % (m.group(2), m.group(3) or 0), t)
        if k: wr(p, u); n += k; nf += 1
    if n and 'REX_RQN' not in s:
        e = s.index('#endif', at); e = s.index('\n', e) + 1; nl = '\r\n' if '\r\n' in s else '\n'
        wr(PCH(root), s[:e] + _PCH30.replace('@TRAITS@', _TRAITS30[0 if ep else 1]).lstrip('\n').replace('\n', nl) + s[e:])
    print('i5530_negative_displacement_by_the_registers_64_bits: %d places in %d files' % (n, nf))
IDEAS['i5530_negative_displacement_by_the_registers_64_bits'] = i5530_negative_displacement_by_the_registers_64_bits

# ---- 5531: a vector register that 506d left in the context is worked on in a local by a member that calls nothing
_ROOT31 = re.compile(r'^\tPPCVRegister& l_(v\d+) = ctx\.\1;', re.M)
_SEE31 = re.compile(r'\bctx\b(?!\.(?!v\d))|\bREX_CALL|\bREX_PROMOTED|\bPPC_CALL|\bsub_[0-9A-F]{8}\b|\bNative\b')
_FM31 = re.compile(r'\bf_sub_([0-9A-F]{8})\(ctx, base, s(?=[,)])')
_RET31 = re.compile(r'(?<!s\.Stopped\(\)\) )(?<!s\.Open\(\)\) )\breturn;')
def _quiet31(L, Y):
    """names of the bodies whose text, and that of every member they call, hands the context to nobody and names it nowhere"""
    no = set(); g = collections.defaultdict(set); seen = collections.Counter(y[2][-8:] for y in Y)
    for a, b, nm, par in Y:
        f = nm[-8:]
        if seen[f] > 1: no.add(f)
        for i in range(a, b):
            t = L[i]
            if t.startswith('\t//') or t.startswith('\ts.Hit('): continue
            t = strip_cmt(t); g[f] |= set(_FM31.findall(t))
            if _SEE31.search(_FM31.sub('', t)) or t.startswith('#'): no.add(f)
    ch = True
    while ch:
        ch = False
        for f, k in g.items():
            if f not in no and (k & no or not k <= set(seen)): no.add(f); ch = True
    return set(seen) - no
def _file31(s):
    refs = set(_ROOT31.findall(s))
    if not refs: return s, 0
    L = s.split('\n'); Y = bodies(L); q = _quiet31(L, Y); n = 0
    for a, b, nm, par in reversed(Y):
        if nm[-8:] not in q: continue
        for v in [x for x in re.findall(r'PPCVRegister& l_(v\d+)', par) if x in refs]:
            R = re.compile(r'(?<![\w.])l_%s\b' % v); k = 0; rows = []
            for i in range(a, b):
                t = L[i]; e = t.rstrip('\r'); c = strip_cmt(e) if not e.startswith('\t//') else ''
                if R.search(c): k += len(R.findall(c)); rows.append(i)
            if k < 3 or re.search(r'\bn_%s\b' % v, '\n'.join(L[a:b])): continue
            nl = '\r' if L[a].endswith('\r') else ''
            for i in rows: c = strip_cmt(L[i].rstrip('\r')); L[i] = R.sub('n_' + v, c) + L[i][len(c):]
            for i in range(a, b):
                if L[i].startswith('\t//'): continue
                c = strip_cmt(L[i].rstrip('\r'))
                if 'return;' in c: L[i] = _RET31.sub('{ l_%s = n_%s; return; }' % (v, v), c) + L[i][len(c):]
            last = b - 1
            while last > a and (not L[last].strip() or L[last].startswith('\t//')): last -= 1
            if 'if (' in L[last] or not re.match(r'^\t(?:\{ l_v\d+ = n_v\d+; )*return;|^\t\{.*\breturn; (?:\} ?)+\s*$', L[last].rstrip('\r')): L[last] += '\n\tl_%s = n_%s;' % (v, v) + nl
            L[a] = '\tPPCVRegister n_%s = l_%s;  // 5531' % (v, v) + nl + '\n' + L[a]; n += 1
    return '\n'.join(L), n
def i5531_vector_in_the_context_worked_on_in_a_local(root):
    """506d leaves a vector register that a copy mostly hands on in the context (`PPCVRegister& l_v9 = ctx.v9;`): every statement of a matrix product that works on it loads and stores the context. A member that calls nothing (nor do its own
    members), so that nobody can look at the context while it runs, takes the register into a local at its entry and writes it back at each return. The same value at every place that can see it."""
    n = nf = 0
    for p in HOT(root):
        s = rd(p); t, k = _file31(s)
        if k: wr(p, t); n += k; nf += 1
    print('i5531_vector_in_the_context_worked_on_in_a_local: %d places in %d files' % (n, nf))
IDEAS['i5531_vector_in_the_context_worked_on_in_a_local'] = i5531_vector_in_the_context_worked_on_in_a_local

# ---- 5536: words copied one by one between two places nothing is known about go as blocks, behind one test whether the places lie apart
_OP36 = r'(?P<%s>REX_R(?:Q|1)[A-Z]*\((?P<%s1>\w+)(?:\.u32)?(?:, \d+)?\)|(?P<%s2>\w+)\.u32)'      # how an address is written: r.u32, REX_RQ(r), REX_RQE(r, 3), REX_R1(r.u32) ..
def _op36(g): return _OP36 % ((g,) * 3)
def _reg36(m, g): return next(m.group(g + k) for k in '12' if m.group(g + k))
_LD36 = re.compile(r'^\t(?P<r>\w+)\.(?P<f>u64|u32) = (?P<w>REX_VALUE_LOAD\()?REX_LOAD_D_U(?P<z>8|16|32|64)\(' + _op36('s') + r', (?P<d>-?\d+)\)(?(w)\));$')
_QU36 = re.compile(r'^\ttemp\.u32 = (?P<q>rex::ppc::QuietSingleBits\()?(?P<v>fb\d+)\.u32(?(q)\));$')
_FD36 = re.compile(r'^\t(?P<r>(?:l_|ll_)?f\d+)\.f64 = (?:RexSingleToDoubleShared|rex::ppc::SingleToDouble\w*)\((?P<v>fb\d+)\.u32\);$')
_ST36 = re.compile(r'^\t(?:if \(REX_SILENT_D_U(?:8|16|32|64)\((?P<sil>[^;]*)\)\) )?BANJO_HOT_STORE_D_U(?P<z>8|16|32|64)(?P<c>_C)?\((?P<all>' + _op36('t') + r', (?P<d>-?\d+), (?P<v>\w+)\.u(?P<vz>8|16|32|64))\);$')
_CA36 = re.compile(r'^\t(?:REX_CARDS?2?\([^;{}]*\)|rex_card_run = [^;{}]*);$')      # the look at a page's mark: behind the stores, wherever it stood between them
_PF36 = re.compile(r'^\tREX_PF_TRAIL\d?\((?:(?:\w+\.u32(?: \+ -?\d+)?|0x[0-9A-F]+u|\d+)(?:, |(?=\))))+\);$')   # a note of the prefetch trail: asks for lines, changes nothing
_CM36 = re.compile(r'^\t(?P<r>(?:l_|ll_|m_)?r\d+)\.[us]64 = (?P<e>[\w.+\- ()]*);$')
_CF36 = re.compile(r'\b(\w+)\(')
_PCH36 = r'''
// batch 9, idea 5536: words copied one by one, moved as blocks where the two places lie apart
#if defined(__aarch64__)
template <int K> [[gnu::always_inline]] static inline uint32_t rex_raw_w_(uint8x16_t v) noexcept { return __builtin_bswap32(vgetq_lane_u32(vreinterpretq_u32_u8(v), K)); }
template <int K> [[gnu::always_inline]] static inline uint64_t rex_raw_d_(uint8x16_t v) noexcept { return __builtin_bswap64(vgetq_lane_u64(vreinterpretq_u64_u8(v), K)); }
template <int K> [[gnu::always_inline]] static inline uint32_t rex_raw_h_(uint8x16_t v) noexcept { return __builtin_bswap16(vgetq_lane_u16(vreinterpretq_u16_u8(v), K)); }
template <int K> [[gnu::always_inline]] static inline uint32_t rex_raw_b_(uint8x16_t v) noexcept { return vgetq_lane_u8(v, K); }
#else
template <int K> static inline uint32_t rex_raw_w_(uint8x16_t v) noexcept { uint32_t x[4]; __builtin_memcpy(x, &v, 16); return __builtin_bswap32(x[K]); }
template <int K> static inline uint64_t rex_raw_d_(uint8x16_t v) noexcept { uint64_t x[2]; __builtin_memcpy(x, &v, 16); return __builtin_bswap64(x[K]); }
template <int K> static inline uint32_t rex_raw_h_(uint8x16_t v) noexcept { uint16_t x[8]; __builtin_memcpy(x, &v, 16); return __builtin_bswap16(x[K]); }
template <int K> static inline uint32_t rex_raw_b_(uint8x16_t v) noexcept { uint8_t x[16]; __builtin_memcpy(x, &v, 16); return x[K]; }
#endif
// the target does not begin in the source's first n bytes. Asked of the offset in a page: the guest's mirrors of one physical page count as one place
#define REX_PLACES_APART(d, s, n) (((uint32_t)((uintptr_t)(d) - (uintptr_t)(s)) & 0xFFFu) >= (n))
// a single copied by lfs / stfs keeps its bits (where the build quiets a signalling NaN the old statements stay)
// n words copied one after the other, each stored before the next is loaded (the places overlap closely: a word may read what the one in front of it wrote)
#define REX_STORE_WORDS_UP_(r, e, q, d, n, F) do { uint8_t* rex_wd_ = (uint8_t*)REX_ADDR_D(r, e); const uint8_t* rex_ws_ = (const uint8_t*)REX_ADDR_D(q, d); \
    for (uint32_t rex_wi_ = 0; rex_wi_ != 4u * (n); rex_wi_ += 4) { uint32_t rex_ww_; __builtin_memcpy(&rex_ww_, rex_ws_ + rex_wi_, 4); __asm__("" : "+r"(rex_ww_)); rex_ww_ = F(rex_ww_); \
      __builtin_memcpy(rex_wd_ + rex_wi_, &rex_ww_, 4); } } while (0)
#define REX_WORD_AS_IT_IS(w) (w)
#define REX_WORD_AS_SINGLE(w) __builtin_bswap32(rex::ppc::QuietSingleBits(__builtin_bswap32(w)))
#define REX_STORE_WORDS_UP(r, e, q, d, n) REX_STORE_WORDS_UP_(r, e, q, d, n, REX_WORD_AS_IT_IS)
#define REX_STORE_SINGLES_UP(r, e, q, d, n) REX_STORE_WORDS_UP_(r, e, q, d, n, REX_WORD_AS_SINGLE)
#define REX_SINGLES_KEEP_BITS (rex::ppc::QuietSingleBits(0x7F800001u) == 0x7F800001u)
'''
def _parts36(lo, hi):
    """[lo, hi) in pieces of 16, 8, 4, 2 and 1 bytes, upwards"""
    P = []
    while lo < hi: z = next(z for z in (16, 8, 4, 2, 1) if lo + z <= hi); P.append((lo, z)); lo += z
    return P
def _fits36(P, defs):
    """can every register's last value be taken out of one piece: its bytes lie in one, at a multiple of their number"""
    seg = []
    for p in P:
        if seg and seg[-1][1] == p[1]: seg[-1][1] = p[1] + p[2]
        else: seg.append([p[1], p[1] + p[2]])
    R = [q for g in seg for q in _parts36(*g)]
    return all(any(lo <= x[1] and x[1] + x[2] <= lo + z and (x[1] - lo) % x[2] == 0 for lo, z in R) for x in (q[2] for q in defs.values()))
QU36_ = 'QuietSingleBits('
LOOP36 = 8      # the loop's instructions
def _copies36(L, a, b, loop=LOOP36):
    """runs of (load, store of what was loaded) upwards through both places: [(first line, last line, pairs, calm lines, cards, single words)]"""
    out = []; T = [None] * (b - a)
    for i in range(a, b):
        t = L[i].rstrip('\r'); T[i - a] = strip_cmt(t).rstrip() if not t.lstrip().startswith('//') else ''
    i = a
    while i < b:
        m = _LD36.match(T[i - a])
        if not m: i += 1; continue
        S = _reg36(m, 's'); D = None; load = {}; P = []; calm = []; card = []; wrote = set(); quiet = False; best = None; j = i; open_ = 0; defs = {}
        while j < b:
            t = T[j - a]
            if not t or t == '\t;' or t == '\tif (s.Stopped()) return;': j += 1; continue
            m = _LD36.match(t)
            if m:
                r = m.group('r')
                if _reg36(m, 's') != S or r in (S, D) or r[:2] == 'm_': break
                x = [j, int(m.group('d')), int(m.group('z')) // 8, m.group('s'), False]; load[r] = x; defs[r] = (j, 'L', x, m.group('f')); wrote.add(r); open_ += 1; j += 1; continue
            m = _QU36.match(t)
            if m and m.group('v') in load:
                load['temp'] = load[m.group('v')]; defs['temp'] = (j, t, load['temp'], m.group('v')); wrote.add('temp'); quiet |= bool(m.group('q')); j += 1; continue
            m = _FD36.match(t)
            if m and m.group('v') in load: defs[m.group('r')] = (j, t, load[m.group('v')], m.group('v')); wrote.add(m.group('r')); load.pop(m.group('r'), None); j += 1; continue
            m = _ST36.match(t)
            if m:
                x = load.get(m.group('v')); r = _reg36(m, 't')
                if x is None or r == S or D not in (None, r) or r in wrote or x[4] or int(m.group('z')) != int(m.group('vz')) or x[2] * 8 != int(m.group('z')) or m.group('sil') not in (None, m.group('all')): break
                e = int(m.group('d'))
                again = P and P[-1][1:4] == (x[1], x[2], e)      # the same field once more, straight behind itself (two bit fields of one half word)
                if P and not again and (e - x[1] != P[0][3] - P[0][1] or x[1] < P[-1][1] + P[-1][2]): break
                D = r; x[4] = True; open_ -= 1; P[-1:] = [P[-1][:5] + (P[-1][5] or bool(m.group('c')), P[-1][6], x[2], j, P[-1][9])] if again else P[-1:] + [(x[0], x[1], x[2], e, m.group('t'), bool(m.group('c')), x[3], 0, j, 'temp' in (m.group('v'),) and any(QU36_ in T[k - a] for k in range(x[0], j)))]; j += 1
                if open_ == 0: best = (j, len(P), len(calm), len(card), dict(defs), set(wrote), quiet)
                continue
            m = _CA36.match(t); names = set(re.findall(r'\b([A-Za-z_]\w*)\.', t))
            if m and not names & wrote:
                card += [(j, r) for r in names | {'rex_card_run'}]; j += 1
                # the group's own mark straight behind its last store goes into both arms, where tools/card_spill.py sees whose it is
                if best and open_ == 0 and best[1] == len(P) and names == {D} and t.startswith('\tREX_CARD('): best = (j, len(P), len(calm), len(card), dict(defs), set(wrote), quiet)
                continue
            if _PF36.match(t) and not set(re.findall(r'(\w+)\.u32', t)) & wrote: calm.append(j); j += 1; continue
            m = _CM36.match(t)
            if m and m.group('r') not in wrote | {S, D} and not set(re.findall(r'\b([A-Za-z_]\w*)\.', m.group('e'))) & wrote and set(_CF36.findall(m.group('e'))) <= {'REX_SUM_ONE', 'REX_ONE_SUM', 'uint64_t', 'u32', 'u64'} \
                    and m.group('r') not in {c[1] for c in card}: calm.append(j); j += 1; continue
            break
        if best:
            e, n, nc, nk, defs, wrote, quiet = best; P = P[:n]; calm = [c for c in calm[:nc]]; seg = []
            # a load read ahead for a pair behind the end would not be in P: open_ == 0 says there is none; upwards on both sides: checked at each store, the loads here
            if all(x[0] < y[0] for x, y in zip(P, P[1:])) and all(L_[0] >= i for L_ in P) \
                    and not {strip_cmt(L[c]).split('.')[0].strip() for c in calm} & wrote and _fits36(P, defs):
                for p in P:
                    if seg and seg[-1][1] == p[1]: seg[-1][1] = p[1] + p[2]
                    else: seg.append([p[1], p[1] + p[2]])
                M = sum((sum(z == 16 for _, z in _parts36(*g)) + 1) // 2 + sum(z < 16 for _, z in _parts36(*g)) for g in seg)
                keep = {next(k for k, p in enumerate(P) if p[1] == d[2][1]) for d in defs.values()}; edge = [-1] + sorted(keep) + [n]
                u, v = max(((x + 1, y) for x, y in zip(edge, edge[1:])), key=lambda q: (q[1] - q[0], q[0]))      # fields u .. v - 1
                plain = len(seg) == 1 and all(p[2] == 4 and not p[7] for p in P) and all(p[8] < q[0] for p, q in zip(P, P[1:]))
                if plain and v - u >= 4 and len({p[9] for p in P[u:v]}) == 1 and 2 * n - 2 * M - 4 - 2 * (n - v + u if loop else 0) - loop > 0 and seg[0][1] - seg[0][0] <= 1024: out.append((i, e, P, calm, sorted({c[0] for c in card[:nk]}), defs, quiet, seg, (u, v))); i = e; continue
        i += 1
    return out
def _write36(L, c, nl):
    i, e, P, calm, card, defs, quiet, seg, (ua, ub) = c; lo = P[0][1]; delta = P[0][3] - lo; span = seg[-1][1] - lo
    S, D = P[0][6], P[0][4]; dr = _reg36(_ST36.match('\tBANJO_HOT_STORE_D_U32(%s, 0, r0.u32);' % D), 't')
    o = [L[k].rstrip('\r') for k in calm]
    # A target in front of the source never writes what is still to be read; one that begins 32 bytes or more inside the source is written before the blocks read it, as word by word: at most 32 bytes are read ahead
    o.append('\t{ if (%sREX_PLACES_APART(REX_ADDR_D(%s, %d), REX_ADDR_D(%s, %d), 32u)) [[likely]] {  // batch 9, idea 5536: %d words' % ('REX_SINGLES_KEEP_BITS && ' if quiet else '', D, lo + delta, S, lo, len(P)))
    N = []
    for g in seg:
        R = _parts36(*g); k = 0
        while k < len(R):
            pair = R[k:k + 2] if R[k][1] == 16 and R[k + 1:k + 2] and R[k + 1][1] == 16 else R[k:k + 1]; k += len(pair); names = []
            for x, z in pair: names.append(('rex_c%d_' % len(N), x, z)); N.append(names[-1])
            for v, x, z in names: o.append('\tconst uint8x16_t %s = vld1q_u8((const uint8_t*)REX_ADDR_D(%s, %d));' % (v, S, x) if z == 16 else '\tconst uint64_t %s = REX_LOAD_D_U%d(%s, %d);' % (v, 8 * z, S, x))
            for v, x, z in names:
                e_ = x + delta
                o.append('\t{ if (s.Note((u32)(%s.u32) + (u32)(%d), 16)) vst1q_u8((uint8_t*)REX_ADDR_D(%s, %d), %s); }' % (dr, e_, D, e_, v) if z == 16 else '\tBANJO_HOT_STORE_D_U%d(%s, %d, (uint%d_t)%s);' % (8 * z, D, e_, 8 * z, v))
    now = {}
    def fetch(r, x, f):
        v, p, z = next(q for q in N if q[1] <= x[1] and x[1] + x[2] <= q[1] + q[2]); w = x[2]; k = z - (x[1] - p) - w
        e_ = 'rex_raw_%s_<%d>(%s)' % ({8: 'd', 4: 'w', 2: 'h', 1: 'b'}[w], (x[1] - p) // w, v) if z == 16 else v if w == z else '(uint%d_t)(%s >> %d)' % (8 * w, v, 8 * k) if k else '(uint%d_t)%s' % (8 * w, v)
        o.append('\t%s.%s = %s;' % (r, f, e_ if f != 'u32' or z == 16 else '(u32)(%s)' % e_)); now[r] = x[1]
    for r, q in sorted(defs.items(), key=lambda q: q[1][0]):
        if q[1] == 'L':
            if now.get(r) != q[2][1]: fetch(r, q[2], q[3])
        else:
            if now.get(q[3]) != q[2][1]: fetch(q[3], q[2], 'u32')
            o.append(q[1])
    f = [p for p in P if p[5]]
    for p in ([f[0], f[-1]] if len(f) > 1 else f): o.append('\tREX_CARD((u32)(%s.u32) + (u32)(%d));' % (dr, p[3]))
    o += [L[k].rstrip('\r') for k in card]; o.append('\tif (s.Stopped()) return;'); o.append('\t} else {')
    old = lambda x, y: [L[k].rstrip('\r') for k in range(x, y) if k not in set(calm)]; x, y = P[ua][0], P[ub][0] if ub < len(P) else e
    o += old(i, x); o.append('\t{ if (s.Note((u32)(%s.u32) + (u32)(%d), %d)) REX_STORE_%s_UP(%s, %d, %s, %d, %d); }' % (dr, P[ua][3], 4 * (ub - ua), 'SINGLES' if P[ua][9] else 'WORDS', D, P[ua][3], S, P[ua][1], ub - ua))
    f = [p for p in P[ua:ub] if p[5]]
    for p in ([f[0], f[-1]] if len(f) > 1 else f): o.append('\tREX_CARD((u32)(%s.u32) + (u32)(%d));' % (dr, p[3]))
    o += [L[k].rstrip('\r') for k in card if x <= k < y] + old(y, e); o.append('\t} }')
    L[i:e] = [x + nl for x in '\n'.join(o).split('\n')]
def _run36(root, name, loop):
    n = nf = 0
    for p in HOT(root):
        s = rd(p)
        if s.count('BANJO_HOT_STORE_D_U') < 5: continue
        L = s.split('\n'); k = 0
        for a, b, nm, par in reversed(bodies(L)):
            for c in reversed(_copies36(L, a, b, loop)): _write36(L, c, '\r' if L[a].endswith('\r') else ''); k += 1
        if k: wr(p, '\n'.join(L)); n += k; nf += 1
    if n: pch_add(root, 'idea 5536', _PCH36.strip().split('\n'))
    print(name + ': %d places in %d files' % (n, nf))
def i5536c_words_copied_at_once_where_apart(root):
    """Words or singles copied upwards one by one (lwz / stw, lfs / stfs) from one register's place to another's: the 360's compiler wrote every load and every store, and GCC must keep each of them, for a store might
    write a word that a later load reads. One test of the two addresses says that it does not (the target does not begin in the source's first 32 bytes, asked of the offset in a page, so that two mirrors of one physical page
    count as one place): then the bytes go in blocks of 32 and 16, the registers get the values of the last loads, and the cards are marked as before. Else the words go one after the other in a loop, and those whose values
    registers keep by the old statements. That arm hardly ever runs, so its length does not count in what a run must bring. (Q's idea 917, which never compiled.)"""
    _run36(root, 'i5536c_words_copied_at_once_where_apart', 0)
IDEAS['i5536c_words_copied_at_once_where_apart'] = i5536c_words_copied_at_once_where_apart

_PCH37 = r'''
// batch 9, idea 5537: the vector that four words would make in memory, from the registers that hold them (REX_LOAD_D_F32X4 without the way through memory)
[[gnu::always_inline]] static inline float32x4_t rex_f32x4_of_words_(uint32_t a, uint32_t b, uint32_t c, uint32_t d) noexcept {
  return float32x4_t{__builtin_bit_cast(float, a), __builtin_bit_cast(float, b), __builtin_bit_cast(float, c), __builtin_bit_cast(float, d)};
}
'''
_AD37 = r'(?:REX_\w+\((?P<r%s>\w+)(?:\.u32)?(?:, \d+)?\)|(?P<q%s>\w+)\.u32), (?P<d%s>-?\d+)'
_ST37 = re.compile(r'^\tBANJO_HOT_STORE_D_U32(?:_C)?\(' + _AD37.replace('%s', '') + r', (?P<v>\w+)\.u32\);$')
_LD37 = re.compile(r'^\tfloat32x4_t (?P<n>\w+); (?P=n) = REX_LOAD_D_F32X4\(' + _AD37.replace('%s', '') + r'\);$')
_SU37 = re.compile(r'^\t(?P<t>\w+)\.(?:u64|s64) = (?:(?:REX_ONE_SUM|REX_SUM_ONE|REX_LOW_)\()?(?P<b>\w+)\.(?:u64|s64) (?P<s>[+-]) (?P<k>\d+)u?\)?;$')
_WR37 = re.compile(r'(?<![\w.])(\w+)(?:\.\w+)? ?(?:[-+|&^*]|<<|>>)?=(?!=)|(?:\+\+|--)(\w+)|(\w+)(?:\.\w+)?(?:\+\+|--)')
_OK37 = re.compile(r'^\t(?:\{ )?(?:const u\d+ \w+ = |\w+\.(?:u64|s64|u32|f64) = |ctx\.fpscr\.disableFlushMode\(\);|if \(s\.Stopped\(\)\) return;|;$|REX_PF_TRAIL\d?\()')      # nothing here writes guest memory
_NO37 = re.compile(r'STORE|vst1|RAW_ADDR|DCBZ|STV|CAS|f_sub_|sub_[0-9A-F]{8}|Native|REX_CALL|goto|asm|memcpy|memset|&(?!&)\w')
def i5537_vector_of_words_registers_hold(root):
    """`stw r7,0(r10); stw r4,4(r10); stw r5,8(r10); stw r6,12(r10); lfs f1,84(r1) .. lfs f4,96(r1)` with r10 = r1 + 84: a structure of four singles handed over by its words and read again as singles. The four lfs became one
    vector load; the A57 cannot hand four stores on to one load, so it waits until they are in the cache. The registers still hold the four words: the lanes come from them. Exact: the same bits (the load turns the bytes of each
    word, as the stores did); the stores stay; only words of the function's own frame, with nothing between that writes memory but these stores, and no register among the four written since."""
    n = nf = 0
    for p in HOT(root):
        s = rd(p)
        if 'REX_LOAD_D_F32X4(' not in s: continue
        L = s.split('\n'); k_ = 0
        for a, b, nm, par in bodies(L):
            al = {}; mem = {}
            at = lambda m: (lambda r: (al[r][0], al[r][1] + int(m.group('d'))) if r in al else (r, int(m.group('d'))))(m.group('r') or m.group('q'))
            for i in range(a, b):
                if L[i].lstrip().startswith('//'): continue
                t = strip_cmt(L[i].rstrip('\r')).rstrip()
                if not t: continue
                if LABEL.match(L[i]): al = {}; mem = {}; continue
                m = _LD37.match(t)
                if m:
                    r, d = at(m); v = [mem.get((r, d + 4 * j)) for j in range(4)]
                    if r in ('l_r1', 'm_r1') and all(v):
                        L[i] = '\tfloat32x4_t %s; %s = rex_f32x4_of_words_(%s);  // batch 9, idea 5537' % (m.group('n'), m.group('n'), ', '.join(x + '.u32' for x in v)) + ('\r' if L[i].endswith('\r') else ''); k_ += 1
                    continue
                m = _ST37.match(t)
                if m:
                    r, d = at(m)
                    if r not in ('l_r1', 'm_r1'): mem = {}; continue
                    for x in range(d - 3, d + 4): mem.pop((r, x), None)
                    mem[r, d] = m.group('v'); continue
                if not _OK37.match(t) or _NO37.search(t): mem = {}
                m = _SU37.match(t); new = None
                if m:
                    r, d = al.get(m.group('b'), (m.group('b'), 0)); new = (m.group('t'), (r, d + int(m.group('s') + m.group('k')))) if r in ('l_r1', 'm_r1') and m.group('t') not in ('l_r1', 'm_r1') else None
                for w in {x for q in _WR37.findall(t) for x in q if x}:
                    al.pop(w, None); mem = {k: v for k, v in mem.items() if v != w and k[0] != w}; al = {k: v for k, v in al.items() if v[0] != w}
                if 'f_sub_' in t or 'ctx, base' in t: al = {}
                if new: al[new[0]] = new[1]
        if k_: wr(p, '\n'.join(L)); n += k_; nf += 1
    if n: pch_add(root, 'idea 5537', _PCH37.strip().split('\n'))
    print('i5537_vector_of_words_registers_hold: %d places in %d files' % (n, nf))
IDEAS['i5537_vector_of_words_registers_hold'] = i5537_vector_of_words_registers_hold

# ---- 5542: an exact lfs whose readers, over a copy and its members together, all round to single first
def _mod42(name):
    """another agent's rule file next to this one, for its analyses (loaded under a name of its own)"""
    import importlib.util
    q = os.path.join(os.path.dirname(os.path.abspath(__file__)), name + '.py'); spec = importlib.util.spec_from_file_location('batch9_%s_for_cc' % name, q); m = importlib.util.module_from_spec(spec)
    g = globals(); m.HOT = HOT; m.EVERY = g.get('EVERY') or HOT; m.IDEAS = {}; m.IMAGE_PATH = g.get('IMAGE_PATH'); spec.loader.exec_module(m); m.HOT = HOT
    for x in ('open', 'glob'):
        if x in g: setattr(m, x, g[x])
    return m
_LFS42 = re.compile(r'^(\t((?:l_|ll_)?f\d+)\.f64 = )(REX_STACK_LANE(?:_R)?\(((?:l_|ll_|ctx\.)?v\d+), (\d), )?(?:RexSingleToDoubleShared|rex::ppc::SingleToDoublePure)\((fb\d+|temp)\.u32\)\)?;')
_CALL42 = re.compile(r'\b(f_sub_[0-9A-F]{8})\(ctx, base, s(?:, ([^()]*))?\);')
_SURE42 = re.compile(r'^\t(?:\{ )?@;(?: l_r1\.u64 = m_r1\.u64 [+-] \d+;)?(?: if \(s\.Stopped\(\)\) return;)?(?: \})?\s*$')      # the line is this one call and nothing that decides about it
_BACK42 = re.compile(r'(?<![\w.])(?:l_|ll_)?f\d+ = (?=ctx\.f\d+;)')      # a register taken back from the context whole: written, not read
_REF42 = re.compile(r'^\t(?:const )?(?:PPCRegister|auto) ?& ?((?:l_|ll_)?f\d+) = ')
_NEG42 = re.compile(r'^\tREX_FNEG\(((?:l_|ll_)?f\d+), ((?:l_|ll_)?f\d+)\);')
_LIN42 = re.compile(r'^\tREX_LOOP_(?:LOCAL\(PPCRegister, |IN\()(?P<d>(?:l_|ll_)?f\d+), (?P<s>(?:l_|ll_)?f\d+)\);\s*$|^\tREX_LOOP_OUT\((?P<s2>(?:l_|ll_)?f\d+), (?P<d2>(?:l_|ll_)?f\d+)\);\s*$')      # a loop's own copy, and back
_text42 = lambda l: '' if l.lstrip().startswith('//') else strip_cmt(l).rstrip('\r')      # a comment holds old code
def single42(t, y):
    """without what rounds to single first, in the forms written behind 1713b"""
    t = re.sub(r'(?<![\w.:])float\(%s\)' % y._FX, '', t); t = re.sub(r'\bREX_FMULS_LANE\(%s, ' % y._FX, '(', t)
    return re.sub(r'\bREX_FMADDS_LANE\((%s|[^,()]+), (\w+), (\d), (%s)\)' % (y._FX, y._FX), lambda m: '()' if re.fullmatch(y._FX, m.group(1)) else m.group(1), t)
_ANY42 = re.compile(r'\bf_sub_[0-9A-F]{8}\b')
def told42(L, y, insens=None):
    """(for every body: a, b, the state after each line) with the state = the float registers of which some later reader, in this body, in a member called later or in a caller behind the return, can tell a denormal single from a zero.
    A member's callers all stand in the same copy, so what is read behind its return is asked of their text, not of the guest program: a rule may have put a register where the game reads its stack frame."""
    B = bodies(L); P = {}; ins = insens or y.INSENS; F = lambda t: frozenset(y.FNAME.findall(_BACK42.sub('', t)))
    for a, b, nm, par in B: P[nm] = None if nm in P else [re.findall(r'\w+', q)[-1] for q in par.split(',')][3:]
    refs = {nm: F(par) for a, b, nm, par in B}; IN = {nm: frozenset() for nm in P}; OUT = {nm: frozenset() for nm in P}; S = {}; blind = set()
    calls = {}
    for a, b, nm, par in B:
        for i in range(a, b):
            if 'f_sub_' not in L[i]: continue
            l = _text42(L[i])
            if not _ANY42.search(l): continue
            C = []; rest = l
            for m in _CALL42.finditer(l):
                k = m.group(1); q = [x.strip() for x in (m.group(2) or '').split(',') if x.strip()]; g = [x for x in q if y.FNAME.fullmatch(x)]
                if P.get(k) is None or len(q) != len(P[k]) or len(set(g)) != len(g) or any(F(x) for x in q if not y.FNAME.fullmatch(x)): continue
                C.append((k, q)); rest = rest.replace(m.group(0), '@;', 1)
            blind |= set(_ANY42.findall(rest))      # a call of another form: everything it names is read, and everything behind its return
            if C: calls[i] = (C, F(rest), len(C) == 1 and bool(_SURE42.match(rest)))
    for nm in blind & set(P): OUT[nm] = refs[nm]
    SH = {nm: frozenset() for nm in P}; own = {}      # registers that are, or may be, the context's own: a call and a return read them without a name
    for a, b, nm, par in B:
        own[nm] = frozenset(m.group(1) for i in range(a, b) for m in [_REF42.match(L[i])] if m); SH[nm] = SH[nm] | own[nm] | (refs[nm] if nm in blind or P[nm] is None else frozenset())
        if any(re.search(r'\[[&=][^\]]*\]', strip_cmt(L[i])) for i in range(a, b)): SH[nm] = SH[nm] | frozenset(x for i in range(a, b) for x in y.FNAME.findall(L[i]))      # a function inside the function: not followed
    while True:
        was = dict(SH)
        for a, b, nm, par in B:
            for i in range(a, b):
                for k, q in calls.get(i, ((),))[0]:
                    s = frozenset(p for x, p in zip(q, P[k]) if p in refs[k] and (not y.FNAME.fullmatch(x) or x in SH[nm]))
                    if not s <= SH[k]: SH[k] = SH[k] | s
        if was == SH: break
    def look(i):
        """a line as (written, read so that a denormal shows) or (written, handed on when read)"""
        l = _text42(L[i]); m = y.FMOVE.match(l) or _NEG42.match(l)
        if m: return m.group(1), m.group(2), None
        m = _LIN42.match(l)
        if m: return m.group('d') or m.group('d2'), m.group('s') or m.group('s2'), None
        m = y.FSEL.match(l)
        if m: return m.group(1), m.group(3, 4), frozenset((m.group(2),))
        if re.match(r'^\tPPCRegister (?:l_|ll_)?f\d+(?:\{\}| = ctx\.f\d+);', l): return F(l), None, frozenset()
        m = y.FKILL.match(l); t = l[m.end():] if m else l; g = 'f' in t and F(t) or frozenset()
        if g:
            for k, p in enumerate(ins):
                if k < len(ins) - 1 or y.STF32.match(l): t = p.sub('', t)
            t = single42(t, y)
            if y.STF32.match(l) and 'X2BE' in l: t = re.sub(r', %s, %s\)' % (y._FX, y._FX), ')', strip_cmt(L[i]))
            g = F(t)
        return frozenset((m.group(1),)) if m else frozenset(), None, g
    seen = {}; done = {}; need = {nm: sorted({k for i in range(a, b) for k, q in calls.get(i, ((),))[0]}) for a, b, nm, par in B}
    def solve(a, b, nm):
        def tr(i, st):
            if i in calls:
                C, rest, sure = calls[i]; st = st | rest; r = st
                for k, q in C:
                    f = [(x, p) for x, p in zip(q, P[k]) if p in refs[k]]
                    for x, p in f:
                        if not y.FNAME.fullmatch(x) or x in st: OUT[k] = OUT[k] | {p}      # handed over under another name: read behind the return
                    if sure: r = r - {x for x, p in f}
                    r = r | {x for x, p in f if p in IN[k] and y.FNAME.fullmatch(x)}
                return r | SH[nm]
            if i not in seen: seen[i] = look(i)
            k, v, g = seen[i]
            if v is None: return (st - k) | g | SH[nm]
            if g is None: return (st - {k}) | ({v} if k in st else frozenset()) | SH[nm]
            return (st - {k}) | g | (frozenset(v) if k in st else frozenset()) | SH[nm]
        r = y.backflow(L, a, b, tr, OUT[nm] | SH[nm]); return r, tr(a, r[0]) if b > a else OUT[nm]
    while True:
        was = (dict(IN), dict(OUT))
        for a, b, nm, par in B:
            key = (OUT[nm], tuple(IN[k] for k in need[nm]))
            if done.get((a, b)) == key: continue
            S[(a, b)], e = solve(a, b, nm); IN[nm] = IN[nm] | (e & refs[nm]); done[(a, b)] = key
        if was == (IN, OUT): break
    return [(a, b, nm, S[(a, b)], OUT[nm], IN) for a, b, nm, par in B]
def lfs42(L, y):
    """(line, match) of every exact lfs of which no reader can tell a denormal single from a zero, and which is read at all"""
    if not any(_LFS42.match(l) for l in L): return []
    out = []; Y = bodies(L)
    for k, (a, b, nm, S, own, IN) in enumerate(told42(L, y)):   # (one entry a body, in their order)
        T = [(i, m) for i in range(a, b) for m in [_LFS42.match(L[i])] if m and m.group(2) not in S[i - a]]
        if not T: continue
        for _ in Y.walk([k]): V = y.float_live(L, a, b, ' '.join(sorted(own)))
        out += [(i, m) for i, m in T if m.group(2) in V[i - a]]
    return out
_PCH42 = ['// batch 11, idea 5542: a single whose readers all round to single first: with one flush mode the plain widening gives them the same bits as the exact one. Two modes (the PC): exact, as before',
          '#if defined(REX_FPCR_ONE_MODE)', '#define REX_LFS_FOR_SINGLES(w) double(std::bit_cast<float>(uint32_t(w)))', '#define REX_STACK_LANE_FOR_SINGLES(v, n, w) REX_STACK_LANE_PLAIN(v, n, double(std::bit_cast<float>(uint32_t(w))))',
          '#define REX_STACK_LANE_R_FOR_SINGLES(v, n, w) REX_STACK_LANE_PLAIN_R(v, n, double(std::bit_cast<float>(uint32_t(w))))',
          '#else', '#define REX_LFS_FOR_SINGLES(w) rex::ppc::SingleToDoublePure(w)', '#define REX_STACK_LANE_FOR_SINGLES(v, n, w) REX_STACK_LANE(v, n, rex::ppc::SingleToDoublePure(w))',
          '#define REX_STACK_LANE_R_FOR_SINGLES(v, n, w) REX_STACK_LANE_R(v, n, rex::ppc::SingleToDoublePure(w))', '#endif']
def i5542_lfs_of_singles_over_members(root):
    """Y's 1713b (an exact lfs whose readers all round it to a single first needs no test for a denormal: in the one flush mode float() of the widened denormal is the zero of its sign, which the plain widening gives at once) over a copy
    and its members together. 1713b must take a register handed in by reference for read behind the return, and one handed to a member for read in it; here both are asked of the text: every caller of a member stands in the same copy.
    Exact: every reader gets the same bits; the register's own bits differ only where nobody reads them. A call of a form the reader does not know counts as reading everything."""
    y = _mod42('y'); n = nf = 0
    for p in HOT(root):
        s = rd(p)
        if 'RexSingleToDoubleShared(' not in s and 'SingleToDoublePure(' not in s: continue
        L = s.split('\n'); R = lfs42(L, y)
        for i, m in R: L[i] = m.group(1) + ('%s_FOR_SINGLES(%s, %s, %s.u32);' % ((m.group(3).split('(')[0],) + m.group(4, 5, 6)) if m.group(3) else 'REX_LFS_FOR_SINGLES(%s.u32);' % m.group(6)) + L[i][m.end():]
        if R: wr(p, '\n'.join(L)); n += len(R); nf += 1
    if n: pch_add(root, 'idea 5542', _PCH42)
    print('i5542_lfs_of_singles_over_members: %d places in %d files' % (n, nf))
IDEAS['i5542_lfs_of_singles_over_members'] = i5542_lfs_of_singles_over_members

# ---- 5543: are all of these singles at least zero?
_ALL43 = re.compile(r'^\tsimde_mm_store_ps\((l_v\d+|v\d+)\.f32, simde_mm_cmpge_ps\(simde_mm_load_ps\((l_v\d+|v\d+)\.f32\), simde_mm_load_ps\((v\d+)\.f32\)\)\);')
_LAN43 = re.compile(r'^\tsimde_mm_store_ps\((l_v\d+|v\d+)\.f32, RexLanesOfSingles\((\w+), (\w+), (\w+), (\w+)\)\);')
_MSK43 = re.compile(r'^\t(cr\d|l_cr\d)\.setFromMask\(simde_mm_load_ps\((l_v\d+|v\d+)\.f32\), 0xF\);(?=\r?$)')
_VRD43 = r'simde_mm_load_(?:ps|si128)\((?:\(simde__m128i\*\))?%s\.\w+\)'
_VSET43 = re.compile(r'^\tsimde_mm_store_(?:ps|si128)\((?:\(simde__m128i\*\))?(v\d+)\.\w+, (.*)\);$')
_ZERO43 = re.compile(r'REX_RO_V128W?\(0x[0-9A-Fa-f]+, 0x0+ull, 0x0+ull\)|simde_mm_setzero_(?:ps|si128)\(\)|simde_mm_set1_(?:epi8|epi16|epi32)\((?:\w+\()?(?:0|0x0+)u?\)?\)')
_SHUF43 = re.compile(r'(?:REX_SHUF_DONE\()?simde_mm_(?:shuffle_epi32|permute_ps)\(simde_mm_load_(?:ps|si128)\((?:\(simde__m128i\*\))?(v\d+)\.\w+\), (?:0x[0-9A-Fa-f]+|\d+)\)\)?')
_XOR43 = re.compile(r'simde_mm_xor_(?:ps|si128)\((simde_mm_load_(?:ps|si128)\((?:\(simde__m128i\*\))?(?:l_)?v\d+\.\w+\)), \1\)')
def zero_vectors(L, a, b):
    """a function's own vector registers that hold zero wherever they are read: every assignment writes zero or shuffles such a register, and every other mention is a plain read"""
    own = {}; bad = set()
    for i in range(a, b):
        l = strip_cmt(L[i]).rstrip().rstrip('\r')
        if 'v' not in l: continue
        m = re.match(r'^\tPPCVRegister (v\d+)\{\};$', l)
        if m: own.setdefault(m.group(1), []); continue
        m = _VSET43.match(l); t = l
        if m: own.setdefault(m.group(1), []).append(m.group(2)); t = m.group(2)
        t = re.sub(_VRD43 % r'v\d+', '', t)
        bad |= set(re.findall(r'(?<![\w.])(v\d+)\b', t))
    dec = {m.group(1) for i in range(a, b) for m in [re.match(r'^\tPPCVRegister (v\d+)\{\};', L[i])] if m}
    Z = {v for v in own if v in dec and v not in bad}
    while True:
        q = {v for v in Z if not all(_ZERO43.fullmatch(e) or _XOR43.fullmatch(e) or (_SHUF43.fullmatch(e) and _SHUF43.fullmatch(e).group(1) in Z) for e in own[v])}
        if not q: return Z
        Z -= q
def ge43(L):
    """(line of the setFromMask, its text) for every one that asks whether all lanes of a vector just put together from singles are at least zero"""
    out = []
    for a, b, nm, par in bodies(L):
        T = [i for i in range(a, b) if _MSK43.match(L[i])]
        if not T: continue
        Z = None
        for i in T:
            m = _MSK43.match(L[i]); j = i - 1
            c = _ALL43.match(L[j]) if j > a else None
            if not c or c.group(1) != m.group(2): continue
            j -= 1
            while j > a and re.fullmatch(r'\s*(?:;|ctx\.fpscr\.enableFlushModeUnconditional\(\);|REX_FLUSH_KNOWN_ON\(\);)?', strip_cmt(L[j]).rstrip()): j -= 1
            q = _LAN43.match(L[j])
            if not q or q.group(1) != c.group(2): continue
            if Z is None: Z = zero_vectors(L, a, b)
            if c.group(3) not in Z: continue
            w = list(dict.fromkeys(q.groups()[1:]))
            if not all(re.fullmatch(r'rex_sf\w+', x) for x in w) or not 2 <= len(w) <= 4: continue
            e = w[0]
            for x in w[1:]: e = 'RexLeastSingle(%s, %s)' % (e, x)
            out.append((i, '\t%s %s.lt = REX_ALL_GE_ZERO(%s.lt, %s);  // batch 11, idea 5543' % (L[i].rstrip('\r').strip(), m.group(1), m.group(1), e)))
    return out
_PCH43 = ['// batch 11, idea 5543: all lanes of a vector of singles >= 0: the least of the singles is. fmin gives a NaN for a NaN (then no, as the lane\'s compare says) and flushes what the compare flushes',
          '#if defined(__aarch64__) && defined(REX_FPCR_ONE_MODE)',
          '[[gnu::always_inline]] static inline float RexLeastSingle(float a, float b) { float r; __asm__("fmin %s0, %s1, %s2" : "=w"(r) : "w"(a), "w"(b)); return r; }',
          '#define REX_ALL_GE_ZERO(old, least) uint8_t(__builtin_isgreaterequal((least), 0.0f))', '#else',
          '[[gnu::always_inline]] static inline float RexLeastSingle(float a, float b) { return a != a ? a : b != b ? b : a < b ? a : b; }  // not asked: the mask answers',
          '#define REX_ALL_GE_ZERO(old, least) (old)', '#endif']
def i5543_all_singles_at_least_zero(root):
    """`vcmpgefp. v0,v0,v24` with v24 zero and v0 put together from singles that were made a moment ago (5506), asked for `all lanes`: the lanes are joined (three shuffles), compared, narrowed, taken to a general register and compared
    with -1. The least of the singles is compared with zero: two fmin, one fcmp. Exact: fmin of a NaN is a NaN and no NaN is >= 0; -0.0 >= 0 both ways; one float mode, so a denormal is flushed in both or in neither. The vector's
    statements stay (dead where nobody reads the mask), the other fields of the condition register come from the mask as before."""
    n = nf = 0
    for p in HOT(root):
        s = rd(p)
        if 'RexLanesOfSingles(' not in s or 'setFromMask(' not in s: continue
        L = s.split('\n'); R = ge43(L)
        for i, t in R: L[i] = t + ('\r' if L[i].endswith('\r') else '')
        if R: wr(p, '\n'.join(L)); n += len(R); nf += 1
    if n: pch_add(root, 'idea 5543', _PCH43)
    print('i5543_all_singles_at_least_zero: %d places in %d files' % (n, nf))
IDEAS['i5543_all_singles_at_least_zero'] = i5543_all_singles_at_least_zero

_LANE44 = re.compile(r'REX_STACK_(?:LANE|LANE_PLAIN|LANE_R|LANE_PLAIN_R|LANE_FOR_SINGLES|WORD)\(((?:l_)?v\d+), (\d), ')
def _bare44(l):
    """a statement without the memory arms of its lanes: the Switch reads those from the register"""
    out = ''; i = 0
    for m in _LANE44.finditer(l):
        if m.start() < i: continue
        d = 1; j = m.end()
        while j < len(l) and d: d += {'(': 1, ')': -1}.get(l[j], 0); j += 1
        out += l[i:m.start()] + 'REX_LANE_OF_(%s, %s)' % m.groups(); i = j
    return out + l[i:]
# ---- 5545, 5546: a frame word whose value every way brings along
_B45 = r'(?:REX_\w+\()?(ctx\.r1|l_r1|m_r1|ll_r1)(?:\.u32)?(?:, \d+)?\)?'
_STO45 = re.compile(r'\bBANJO_HOT_STORE_D_(\w+?)(?:_C|_R)?\(' + _B45 + r', (-?\d+), ')
_RUN45 = re.compile(r'\bREX_STORE_RUN2\(u32, U64, U32, ' + _B45 + r', (-?\d+), ((?:l_|ll_|m_)?r\d+\.u32), ((?:l_|ll_|m_)?r\d+\.u32)\);')
_SIM45 = re.compile(r'^\tBANJO_HOT_STORE_D_U32(?:_C)?\(' + _B45 + r', (-?\d+), ((?:l_|ll_|m_)?r\d+\.u32|temp\.u32)\);\s*$')
_VST45 = re.compile(r'simde_mm_storeu?_si128\(\(simde__m128i\*\)REX_STACK_VEC\(' + _B45 + r', (-?\d+), ea\), ')
_VSI45 = re.compile(r'^\tif \(s\.Note\(\(u32\)\(ea\), 16\)\) (?:REX_STACK_VEC_CARD\(ea\), )?simde_mm_storeu?_si128\(\(simde__m128i\*\)REX_STACK_VEC\(' + _B45 + r', (-?\d+), ea\), REX_BSWAP128(?:_BY|_TWO)?\(simde_mm_load_si128\(\(simde__m128i\*\)((?:l_|ll_)?v\d+)\.u8\)(?:, rex_swt)?\)\);\s*$')
_LDW45 = re.compile(r'\bREX_LOAD_D_U32\(' + _B45 + r', (-?\d+)\)')
_LDF45 = re.compile(r'^\t((?:ctx\.|l_|ll_)?f\d+)\.f64 = (REX_LOAD_D_F64ANY\(' + _B45 + r', (-?\d+)\)|double\(REX_LOAD_D_F32\(' + _B45 + r', (-?\d+)\)\));')
_DCZ45 = re.compile(r'^\tif \(s\.Note\(\(u32\)\(ea\), 128\)\) REX_DCBZ128\(ea\);\s*$')
_ASM45 = re.compile(r'__asm__\("" : "\+[rw]"\([\w.]+\)\);')      # (an empty one that only names a register)
_LFT45 = re.compile(r'^\tif \(s\.Note\(\(u32\)\(ea\), 16u - \(\(u32\)\(ea\) & 0xFu\)\)\) REX_STVLX(?:_C)?\(ea, (?:ctx\.|l_|ll_)?v\d+\);\s*$')
_R1W45 = re.compile(r'(?<![\w.])(ctx\.r1|l_r1|m_r1|ll_r1)(?:\.\w+)? (?:[-+|&^*]|<<|>>)?=(?!=)|REX_LOOP_(?:IN|OUT)\(\w+, (l_r1|m_r1|ll_r1)\)')
_MIS45 = re.compile(r'^\tm_r1\.u64 = l_r1\.u64 - (\d+);\s*$')
_LIN45 = re.compile(r'^\tREX_LOOP_IN\(ll_r1, l_r1\);\s*$')
_NAM45 = re.compile(r'(?<![\w.>])([A-Za-z_][\w:.]*)(?:<[\w:]+>)?\s*\(')
_PUR45 = re.compile(r'(?:if|while|switch|float|double|bool|sizeof|int|u?int(?:8|16|32|64)_t|[us](?:8|16|32|64)|static_cast|std::(?:bit_cast|fma|abs|min|max|isnan|sqrt|fabs|floor)\w*|RexSingleToDouble\w*|RexLanesOfSingles|'
    r'RexLeastSingle|rex::ppc::(?:SingleToDouble|DoubleToSingle|QuietSingle|GeZero|Compare)\w*|__builtin_(?:bswap|expect|rotate|clz|ctz|prefetch|sqrt|fabs|trunc|constant_p)\w*|simde_mm_(?!stream|maskmove|clflush)\w+|'
    r'REX_(?:LOAD_(?!C|V)|RO_|BSWAP|F(?:MUL|ADD|SUB|MADD|MSUB|NMADD|NMSUB|DIV|SQRT|RES|RSQRTE|CTID|CTIW|SEL|NEG)|V[A-Z]|DP_|MAT_|COMPARE_|CMP_|FLUSH_KNOWN|STACK_|LANE_|SHUF|RAW_ADDR|PF_|PREFETCH|VALUE_LOAD|ONE_|LOW_|CNTLZW|'
    r'SWAP_TABLE|Q16|KA|RQ|R1|CARD|LOOP_LOCAL|LOOP_IN|LOOP_OUT|LOOP_BARRIER_W|FORGET|LOOP_BARRIER|SINGLE|LFS_|ALL_)\w*|'
    r's\.(?:Hit|Stopped|Note)|(?:ctx\.)?cr\d\.(?:compare|setFromMask)\w*|ctx\.fpscr\.(?:disable|enable)FlushMode\w*)$')
_WRT45 = re.compile(r'STORE|REX_GUEST_CAS|INTERLOCKED|simde_mm_store\w*\(\(simde__m128\w*\*\)REX_|memcpy|memset|REX_STV|REX_DCB|REX_FILL|REX_COPY|LOADV|SYNC|RESERVE|NATIVE')
_VWR45 = re.compile(r'simde_mm_store\w*\((?:\(simde__m128\w*\*\))?((?:ctx\.|l_|ll_)?v\d+)\.|(?<![\w.])((?:ctx\.|l_|ll_)?v\d+)(?:\.\w+(?:\[[^\]]*\])?)?\s*=(?!=)|(?<![\w.])((?:ctx\.|l_|ll_)?v\d+)(?![\w.\[])')
_Z45 = lambda k: 16 if 'X4' in k else 8 if '64' in k and 'ANY' not in k or 'X2' in k else 2 if '16' in k else 1 if k in ('U8', 'S8') else 4
_FAR45 = 1 << 40      # a distance from m_r1 where nothing says how far that is from l_r1: such places know nothing of the others
_LNV45 = re.compile(r'\bREX_STACK_(?:LANE|WORD)\w*\((?:ctx\.|l_|ll_)?v\d+, ')
class _Frame45:
    """facts of a body, true on every way: ('w', d) the word at r1 + d holds what a plain store of this body put there; ('v', d, V) the sixteen bytes at r1 + d are V's; ('m', n) m_r1 = l_r1 - n; ('l',) ll_r1 = l_r1.
    Distances are from l_r1 (from ctx.r1 in a body without l_r1)"""
    def __init__(s, L, a, b):
        s.L = L; s.a = a; s.b = b; s.T = [strip_cmt(L[i]).rstrip('\r').rstrip() for i in range(a, b)]; s.own = 'l_r1' if any('l_r1' in t for t in s.T) else 'ctx.r1'
        s.pos = {LABEL.match(t).group(1): i for i, t in enumerate(s.T) if LABEL.match(t)}; n = len(s.T); s.suc = []
        for i, t in enumerate(s.T):
            w = [s.pos[g] for g in re.findall(r'\bgoto (\w+);', t) if g in s.pos]
            if ('if (' in t or not re.match(r'^\t(?:goto \w+;|return;|\{.*(?:return;|goto \w+;) \})$', t)) and i + 1 < n: w.append(i + 1)      # (`{ f_sub_X(...); if (s.Stopped()) return; }` goes on)
            s.suc.append(w)
        s.ok = not any(re.search(r'\bswitch \(|\[[&=][^\]]*\]', t) for t in s.T)
        s.head = sorted({0} | set(s.pos.values()) | {i + 1 for i, t in enumerate(s.T) if ('goto ' in t or 'return;' in t) and '.Stopped()' not in t and i + 1 < n})
    def at(s, S, base, d):
        """the distance from the body's own r1, or None"""
        if base == s.own: return d
        if base == 'm_r1' and s.own == 'l_r1': return next((d - f[1] for f in S if f[0] == 'm'), d + _FAR45)
        if base == 'll_r1' and s.own == 'l_r1': return d if ('l',) in S else None
        return None
    def step(s, i, S):
        t = s.T[i]
        if not t or t[0] != '\t': return S
        if _MIS45.match(t): return frozenset(f for f in S if f[0] != 'm' and not (f[0] in 'wv' and f[1] > _FAR45 // 2)) | {('m', int(_MIS45.match(t).group(1)))}
        if _LIN45.match(t): return S | {('l',)}
        t = _ASM45.sub('', t); N = _NAM45.findall(t); W = _WRT45.search(t)
        for m in _R1W45.finditer(t):
            x = m.group(1) or m.group(2)
            if x == s.own: return frozenset()
            S = frozenset(f for f in S if f[0] != ('m' if x == 'm_r1' else 'l') and not (x == 'm_r1' and f[0] in 'wv' and f[1] > _FAR45 // 2))
        for m in _VWR45.finditer(_LNV45.sub('(', t)):
            v = m.group(1) or m.group(2) or m.group(3); S = frozenset(f for f in S if f[0] != 'v' or f[2] != v)
        if _DCZ45.match(t) or _LFT45.match(t): return frozenset(f for f in S if f[0] != 'v')      # (a line cleared: the words are asked about behind it)
        O = []; K = set()
        if W:
            q = t
            for r, z in ((_STO45, None), (_VST45, 16)):
                for m in r.finditer(t):
                    g = m.groups(); d = s.at(S, g[-2], int(g[-1])); z2 = z or _Z45(g[0])
                    if d is None: return frozenset(f for f in S if f[0] in 'ml')
                    O.append((d, z2))
                q = r.sub('@(', q)
            for m in _RUN45.finditer(t):
                d = s.at(S, m.group(1), int(m.group(2)))
                if d is None: return frozenset(f for f in S if f[0] in 'ml')
                O.append((d, 8)); K |= {('w', d), ('w', d + 4)}
            q = _RUN45.sub('@(', q)
            if _WRT45.search(re.sub(r'REX_(?:DEAD_SAVE|DEAD_LR_SAVE|CHAIN_STORE)\(', '(', q)): return frozenset(f for f in S if f[0] in 'ml')
            m = _SIM45.match(t)
            if m: K.add(('w', s.at(S, m.group(1), int(m.group(2)))))
            m = _VSI45.match(t)
            if m: K.add(('v', s.at(S, m.group(1), int(m.group(2))), m.group(3)))
        for x in N:
            if not (_PUR45.match(x) or W and re.match(r'BANJO_HOT_STORE_D_|REX_STORE_RUN2$|REX_DEAD_|REX_CHAIN_STORE$', x)): return frozenset()
        for d, z in O: S = frozenset(f for f in S if f[0] in 'ml' or (f[1] > _FAR45 // 2) == (d > _FAR45 // 2) and (f[1] + (4 if f[0] == 'w' else 16) <= d or d + z <= f[1]))
        return S | K
    def solve(s):
        I = {0: frozenset()}; sp = s.spins(); e = {h: (s.head[k + 1] if k + 1 < len(s.head) else len(s.T)) for k, h in enumerate(s.head)}; w = [0]
        while w:
            h = w.pop(); S = I[h]
            for i in range(h, e[h]): S = s.step(i, S)
            for y in s.suc[e[h] - 1]:
                N = frozenset(f for f in S if f[0] in 'ml') if y in sp else S; J = N if y not in I else I[y] & N
                if y not in I or J != I[y]:
                    I[y] = J
                    if y not in w: w.append(y)
        s.IN = [None] * len(s.T)
        for h, S in I.items():
            for i in range(h, e[h]): s.IN[i] = S; S = s.step(i, S)
        return s
    def spins(s):
        """heads of loops that may wait for somebody: the compiler is held to load again there (a barrier or a volatile load) and the loop loads guest memory at all. What was stored in front of such a loop is not known inside it"""
        n = len(s.T); pre = [[] for _ in range(n)]; out = set()
        for i, w in enumerate(s.suc):
            for y in w: pre[y].append(i)
        for i, w in enumerate(s.suc):
            for y in w:
                if y > i: continue
                Z = {y, i}; q = [i] if i != y else []      # everything that reaches the jump back without passing the head
                while q:
                    for x in pre[q.pop()]:
                        if x not in Z: Z.add(x); q.append(x)
                if any('REX_LOOP_BARRIER()' in s.T[k] or 'REX_FORGET()' in s.T[k] or 'LOADV' in s.T[k] for k in Z) and any('LOAD' in s.T[k] or 'REX_RAW_ADDR' in s.T[k] for k in Z): out.add(y)
        return out
def _lanes46(s):
    """5546: [(line, new text)]"""
    R = []
    for i, t in enumerate(s.T):
        S = s.IN[i]
        if not S or 'LOAD_D_' not in t or not any(f[0] == 'v' for f in S): continue
        def lane(base, d):
            d = s.at(S, base, d)
            for f in sorted(S):
                if d is not None and f[0] == 'v' and f[1] <= d < f[1] + 16 and (d - f[1]) % 4 == 0: return f[2], 3 - (d - f[1]) // 4
        m = _LDF45.match(t)
        if m:
            q = lane(m.group(3) or m.group(5), int(m.group(4) or m.group(6)))
            if q: R.append((i, '\t%s.f64 = REX_STACK_LANE_PLAIN(%s, %d, %s);' % ((m.group(1),) + q + (m.group(2),)) + s.T[i][m.end():], m))
            continue
    return R
def _words45(s):
    """5545: (the words taken from a local, the loads that take them [(line, distance)], the stores that fill them [(line, distance, value)], the lines cleared whose place has to be looked at [(line, distances)])"""
    U = []
    for i, t in enumerate(s.T):
        S = s.IN[i]
        if not S or 'REX_LOAD_D_U32(' not in t: continue
        for m in _LDW45.finditer(_bare44(t)):
            d = s.at(S, m.group(1), int(m.group(2)))
            if d is not None and ('w', d) in S: U.append((i, d, m.group(1), int(m.group(2))))
    # a word loaded again where nothing but plain statements stand between is GCC's own business: only a line cleared or a join of ways makes it worth a local
    n = len(s.T); pre = [[] for _ in range(n)]
    for i, w in enumerate(s.suc):
        for y in w: pre[y].append(i)
    D = {}; Q = {}; V = []
    for d in sorted({u[1] for u in U}):
        L1 = [u for u in U if u[1] == d]; F = {}; Z = set(); seen = set(); w = [x for u in L1 for x in pre[u[0]]]
        while w:
            k = w.pop()
            if k in seen: continue
            seen.add(k); t = s.T[k]; S = s.IN[k]
            if S is None: continue
            m = _SIM45.match(t)
            if m and s.at(S, m.group(1), int(m.group(2))) == d: F[k] = m.group(3); continue
            m = _RUN45.search(t)
            if m and s.at(S, m.group(1), int(m.group(2))) in (d, d - 4): F[k] = m.group(3 if s.at(S, m.group(1), int(m.group(2))) == d else 4); continue
            if _DCZ45.match(t) or _LFT45.match(t): Z.add(k)
            w += pre[k]
        V.append((d, L1, sorted(F.items()), sorted(Z)))
    return V
def i5545_frame_words_over_a_line_clear(root):
    """5545: a word this body stored in its own frame, loaded back behind a line clear (or a part store of a vector): from a local. The store stays; behind the clear one look whether it met the frame"""
    np = nf = 0
    for p in HOT(root):
        s0 = rd(p)
        if 'REX_DCBZ128(' not in s0: continue
        L = s0.split('\n'); E = []; k0 = np
        for a, b, nm, par in bodies(L):
            if not any('REX_DCBZ128(' in l for l in L[a:b]): continue
            s = _Frame45(L, a, b)
            if not s.ok: continue
            s.solve(); V = [v for v in _words45(s) if v[3] and v[2]]
            top = next((i for i in range(a, b) if L[i].rstrip() == '\tREX_FUNC_PROLOGUE();'), None)
            if not V or top is None: continue
            name = lambda d: 'rex_h%s%d_' % ('m' if d > _FAR45 // 2 else 'n' if d < 0 else '', d - _FAR45 if d > _FAR45 // 2 else abs(d))
            ins = {}; rep = {}; look = {}
            for d, U, F, Z in V:
                for k, v in F: ins.setdefault(k, []).append('%s = (u32)(%s);' % (name(d), v))
                for k in Z: look.setdefault(k, []).append(d)
                for i, _, base, dd in U: rep.setdefault(i, []).append((base, dd, name(d))); np += 1
            for i, R in rep.items():
                l = L[a + i]
                for base, dd, n in R:
                    l, c = re.subn(r'\bREX_LOAD_D_U32\((?:REX_\w+\()?%s(?:\.u32)?(?:, \d+)?\)?, %d\)' % (re.escape(base), dd), n, l)
                    if c < 1: raise ValueError('5545: %s %s' % (p, l))
                E.append((a + i, 0, l))
            for k, A in ins.items(): E.append((a + k, 1, '\t' + ' '.join(A)))
            for k, D in look.items():
                S = s.IN[k]; G = {}
                for d in D: G.setdefault(d > _FAR45 // 2, []).append(d)
                for far, D2 in G.items():
                    base = 'm_r1' if far else 'll_r1' if ('l',) in S else s.own; D2 = sorted(D2); off = _FAR45 if far else 0; lo = D2[0] - off; hi = D2[-1] - off + 4
                    z = 128 if _DCZ45.match(s.T[k]) else 16
                    E.append((a + k, 1, '\tif ((((u32)(%s.u32 + (u32)(%d)) - ((u32)(ea) & ~%du)) & 0xFFFu) < %du) [[unlikely]] { %s }  // (what was cleared lies in the frame, in whatever mirror)' % (base, hi - 1, z - 1, z + hi - lo - 1, ' '.join('%s = REX_LOAD_D_U32(%s.u32, %d);' % (name(d), base, d - off) for d in D2))))
            E.append((top, 1, '\tu32 %s;' % ', '.join(name(v[0]) + ' = 0' for v in V)))
        if not E: continue
        for i, k, l in sorted(E, key=lambda e: (-e[0], -e[1])):
            if k: L.insert(i + 1, l)
            else: L[i] = l
        nf += 1; wr(p, '\n'.join(L))
    print('i5545_frame_words_over_a_line_clear: %d places in %d files' % (np, nf))
def i5546_lane_of_a_vector_stored_blocks_ago(root):
    """5546: `lfs` of a word of the frame where every way brings the vector that was stored over it, and the register still holds it: its lane (stack_vectors.py does it inside one straight piece only)"""
    n = nf = 0
    for p in HOT(root):
        s0 = rd(p)
        if 'REX_STACK_VEC(' not in s0: continue
        L = s0.split('\n'); k = n
        for a, b, nm, par in bodies(L):
            if not any('REX_STACK_VEC(' in l for l in L[a:b]): continue
            s = _Frame45(L, a, b)
            if not s.ok: continue
            s.solve()
            for i, l, m in _lanes46(s): L[a + i] = l + ('\r' if L[a + i].endswith('\r') else ''); n += 1
        if n > k: nf += 1; wr(p, '\n'.join(L))
    print('i5546_lane_of_a_vector_stored_blocks_ago: %d places in %d files' % (n, nf))
IDEAS['i5545_frame_words_over_a_line_clear'] = i5545_frame_words_over_a_line_clear
IDEAS['i5546_lane_of_a_vector_stored_blocks_ago'] = i5546_lane_of_a_vector_stored_blocks_ago

# ---- 5547: 5511b once more behind the other rules
_B47 = r'(?:REX_R1[PZ]?\(|REX_SD\(|REX_RQZ?\()?((?:ctx\.r1|(?:l_|ll_|m_)?r\d+))(?:\.u32)?\)?'
_ST47 = re.compile(r'BANJO_HOT_STORE_(D_)?(U8|U16|U32|U64|F32BE|F64BE|F32ANY|F32X2BE)(?:_C|_R)?\(' + _B47 + ', ')
_LD47 = re.compile(r'REX_LOAD_([DI]_)?([UF])(8|16|32|64)(?:_R)?\(' + _B47 + r'(?:, (-?\d+))?\)')
_MV47 = re.compile(r'^\t((?:l_|ll_|m_)?r\d+)\.[us]64 = (?:(?:REX_ONE_SUM|REX_LOW_)\((?=[^()]*\);))?((?:l_|ll_|m_)?r\d+)\.[us](?:64|32)(?: ([+-]) (-?\d+))?\)?;')
_LS47 = re.compile(r'^\t((?:l_|ll_)?r\d+)\.u64 = (?:REX_VALUE_LOAD\()?REX_LOAD_(?:[DI]_)?U(?:8|16|32|64)(?:_R)?\(' + _B47 + r'(?:, (-?\d+))?\)\)?;$')      # a load that leaves the word in a register
_BK47 = re.compile(r'(?:^|[;{] ?)(m_r1|l_r1) = ctx\.r1; +(?:REX_STACK_RANGE\(\1\); +)?(?:l_r1\.u64 = m_r1\.u64 \+ (\d+); )?')      # r1 read back behind a real call
_NO47 = re.compile('STORE|LOADV|store|FORGET|STV|DCB|CAS|INTERLOCK|memcpy|memset|FILL|COPY|NATIVE|SYNC|RESERVE|RAW_ADDR|STACK_(?:PUT|SET|FWD)')
_LP47 = re.compile(r'^\tREX_LOOP_(IN|OUT)\((ll_r\d+), ((?:ctx\.|l_)r\d+)\);$')
_M147 = re.compile(r'(?<![\w.])(m_r1)\.[us]64 = |(?<![\w.])(m_r1) = ')
def _line47(l):
    t = re.sub(r'__asm__\("" : "\+[rw]"\([\w.]+\)\);', '', fy_cut(l)); q = _LP47.match(t)      # (an empty asm only names a register)
    if q: return (6, q.group(1), None, (), (q.group(2), q.group(3)))
    D = fy_line(t, _ST47, _LD47, _MV47, lambda y: _PUR45.match(y) and not _NO47.search(y)); q = _M147.search(t)
    if q and len(D) == 1:
        m = _MV47.match(t); D = (5, None, None, (), (m.group(1), m.group(2), int(m.group(4) or 0) * (-1 if m.group(3) == '-' else 1)) if m else None)
    return D[:3] + (tuple(D[3]) + ('m_r1',),) + D[4:] if q else D
class FrameWords47(FrameWords11B):
    """5511b, and: a word loaded into a register is known like one stored; r1 read back behind a real call is a base of its own, new each time the call is made ('s7': the call at line 7 of the body); today's forms of an
    address. Marks of a fact: 'L' a load made it, '@' it has gone round a loop once. A second time round it is dropped: a loop that waits for a word of the frame loads it again in every round but the first"""
    memo = {}
    def line(h, l): return _line47(l)
    def own(h, b): return b == 'l_r1' or re.fullmatch(r's\d+', b) is not None
    def way(h, S, on): return S if on else [S[0], {k: c | {'@'} for k, c in S[1].items() if '@' not in c}, S[2]]
    def prepare(h, x, B, lab):
        T = [fy_cut(h.L[i]) for i in range(x.a, x.b)]; x.r1out = any('REX_LOOP_OUT(ll_r1' in t for t in T)
        w = {m.group(1) for t in T for m in [re.match(r'^\tm_r1\.u64 = l_r1\.u64 - (\d+);$', t)] if m}; rest = [_BK47.sub(lambda m: ';' if m.group(1) == 'm_r1' and {m.group(2)} == w else m.group(0), t) for t in T if not re.match(r'^\tm_r1\.u64 = l_r1\.u64 - \d+;$', t)]
        x.rel = w.pop() if len(w) == 1 and not x.r1out and not any(re.search(r'(?<![\w.])[ml]_r1(?:\.\w+)? (?:[-+|&^]|<<|>>)?= |f_sub_\w+\([^;]*(?<![\w.&])[ml]_r1[,)]', t) for t in rest) else None      # l_r1 = m_r1 + this, wherever m_r1 is set
        for y in B:      # `{ .. goto L; }`: there is no other way on
            q = re.match(r'^\t\{ (?:(?!\bif\b)[^{}])*\bgoto (\w+); \}\s*$', fy_cut(h.L[y.b - 1])) if y.succ and y.b - 1 not in x.within else None
            if q and len(GOTO.findall('\n'.join(h.L[y.a:y.b]))) == 1 and q.group(1) in lab: y.succ = [lab[q.group(1)]]
    def step(h, x, S, i, rec=None):
        l = x.within.get(i) or h.L[i]; D = h.memo.get((l, x.own))
        if D is None:
            for _ in h.Y.walk([x.k]): D = h.memo[l, x.own] = h.line(l)
        F = S[0]
        if D[0] == 6:      # a loop's own copy of a register
            a, b = D[4] if D[1] == 'IN' else D[4][::-1]; f = F.pop(b, None); F.pop(a, None)
            if f:
                F[a] = f
                if b == 'l_r1' and D[1] == 'IN' and not x.r1out: F[b] = f
            return
        k = q = None
        if D[0] == 4 and 'rex_fi_' in l: D = (5, None, None) + D[3:]; h.memo[l, x.own] = D      # (5511b's: answered by the caller already)
        if D[0] == 4 and i not in x.within and D[2].group(4) in F:
            f = F[D[2].group(4)]; k = (f[0], f[1] + int(D[2].group(5) or 0), int(D[2].group(3)) // 8); q = None if h.find(S[1], k) else _LS47.match(re.sub(r'(; if \(rex_\w+\) \*?rex_\w+ = [^;]*|; rex_\w+ = [^;]*)+;$', ';', fy_cut(l)))
        a, b = F.get('l_r1'), F.get('m_r1'); near = str(a[1] - b[1]) if a and b and a[0] == b[0] else x.rel
        FrameWords11B.step(h, x, S, i, rec)
        if q:
            for z in [z for z in S[1] if z[0] == k[0] and h.hits(z[1], z[2], k[1], k[2])]: del S[1][z]
            S[1][k] = frozenset('L')
            if rec: rec('st', i, k, q.group(1) + '.u64', None)
        if D[0] == 2 and 'ctx.r1; ' in l:      # (an arm that does not read it back leaves it as it was: the name stands for what the line leaves there)
            y = 's%d' % (i - x.a); q = set(_BK47.findall(l))
            for r in [r for r in F if F[r][0] == y or r in ('l_r1', 'm_r1')]: del F[r]
            if len(q) == 1 and i not in x.within:
                r, d = q.pop()
                if r == 'l_r1': F['l_r1'] = (y, 0)
                elif near is not None and d == near: F['m_r1'] = (y, 0); F['l_r1'] = (y, int(d))
def i5547_frame_word_loaded_before(root):
    """5511b behind the other rules once more, for what it leaves: a word of the function's own frame that every way brings along from a load (a member that counts through a pointer into the caller's frame loads the word, and stores it
    on one way only: the caller's loop loads it again at its head), over a real call's end (r1 is read back there), over a loop's jump back. Exact: the value is what this thread stored there or loaded from there since the last call or
    store that could have touched the word, and no older than one round of a loop, so a loop that waits for somebody still loads."""
    n = nf = 0
    for p in HOT(root):
        s = rd(p)
        if 'l_r1' not in s: continue
        t, k = fy_file(s, FrameWords47, 'g')
        if k: wr(p, t); n += k; nf += 1
    print('i5547_frame_word_loaded_before: %d places in %d files' % (n, nf))
IDEAS['i5547_frame_word_loaded_before'] = i5547_frame_word_loaded_before
