"""Port 1291 (tools/codegen_batch9.py): i1140, i1106b, i1172, i1171b, i1211, i1205c, i1167, i1173, i1207d, i1112."""
import re, glob, collections
_ANYCALL = re.compile(r'ctx, base|\bREX_CALL_INDIRECT|\bRexCallTarget|\brex_target_function_|__imp__')  # any call, a site of an indirect one too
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
from line_reader import REGT, REG, WFULL, WPART, WVEC, WCMP, WCMP2, INC, strip_cmt, Bodies, own, rw_here, context_written   # what a line reads and writes (one reader for all rules)
FCALL = re.compile(r'\bf_sub_[0-9A-F]{8}\(ctx, base, s(?:, ([^;{}]*?))?\);')
LABEL = re.compile(r'^(loc_[0-9A-Za-z_]+|LOC\w*):')
GOTO = re.compile(r'\bgoto (\w+);')
SHARED = frozenset()   # registers that are references (a parameter, `PPCRegister& l_r4 = ctx.r4`): they may be the context's own, which every call reads and writes
def shared_names(L, a, b, par):
    return frozenset(re.findall(r'PPC\w+& (\w+)', par)) | frozenset(re.findall(r'^\tPPC\w+& (\w+) = ', '\n'.join(L[a:b]), re.M))
PTR_IS_CALL = False   # 1207e: a call through a pointer (the macros do not show `ctx, base`) is a call as well
_HANDED = re.compile(r'\bctx\.(\w+) = l_\1;')
def rw(l):
    r, f, w = rw_here(l)
    if SHARED:
        t = strip_cmt(l)
        if _ANYCALL.search(t) or PTR_IS_CALL and re.search(r'\b(?:REX_CALL_INDIRECT\w*|RexCallTarget\w*|rex_target_function_)\s*\(', t): return r | SHARED, f, w | SHARED
        c = {x for x in SHARED if re.search(r'\bctx\.%s\b' % re.sub(r'^l+_', '', x), t)}; h = {x for x in SHARED if re.sub(r'^l+_', '', x) in context_written(t)}   # (h: a macro that is handed the register's name alone)
        if c or h: u = _HANDED.sub('', t); return r | c | h, f, w | h | {x for x in c if x[:2] != 'l_' or re.search(r'\bctx\.%s\b' % x[2:], u)}     # (5720: a hand-over reads the register and changes none)
    return r, f, w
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
PCH = lambda root: root + '/app/generated/renut_pch.h'
def idea(f): IDEAS[f.__name__] = f; return f
def each(root, fn, name):
    """fn(L, a, b, name, par) -> number of places; L edited in place, one list entry a line (an entry may be made '' or hold several lines)"""
    n = 0; nf = 0
    for p in HOT(root):
        s = rd(p); L = s.split('\n'); k = 0
        for a, b, nm, par in bodies(L): k += fn(L, a, b, nm, par)
        if k: wr(p, '\n'.join(L)); n += k; nf += 1
    print('%s: %d places in %d files' % (name, n, nf))
NOOP = re.compile(r'^\t(?:s\.Hit\(\d+\);|if \(s\.Stopped\(\)\) return;|//.*|)\r?$')
CONDX = r'!?(?:cr\d|l_cr\d)\.(?:lt|gt|eq)'
_PFA = 'if (((ea ^ (ea + step)) >> 12) == 0) [[likely]] {'
PLAINIF = re.compile(r'^\tif \((%s)\)( goto \w+;| return;| \{ .*(?:goto \w+;|return;) \})\r?$' % CONDX)
@idea
def i1112_denormal_rebuild_shared(root):
    """SingleToDoublePure (exact lfs): what comes out of the conversion as 0.0 and is no zero is a denormal single, which is rebuilt by ten integer
    instructions at each of thousands of places. The rebuild becomes one shared piece of assembly (the bits over the stack, the result in x16, x17 the way back, like the cards'),
    and the test in front of it only asks whether any bit below the sign is set. Exact: in the one flush mode the conversion gives 0.0 for zeros and
    denormals alone; the shared piece computes the same number: fraction * 2^-149 with the sign (scvtf of at most 23 bits and a multiply by a power of two are exact)."""
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    q = root + '/app/generated/renut_pch.h'; n = 0
    code = r'''
#if defined(REX_FPCR_ONE_MODE) && defined(__aarch64__) && defined(__SWITCH__) && !defined(REX_SSASR_PURE_FLUSH)
// batch 9, idea 1112: a denormal single's double, shared (the bits in a word at sp, not in x16: a far branch's veneer changes x16; back in x17, with the double's bits in x16 and the word gone)
__asm__(".pushsection .text.RexDenormalSingle,\"axG\",@progbits,RexDenormalSingle,comdat\n\t.weak RexDenormalSingle\n\t.type RexDenormalSingle,%function\n\t.p2align 2\n"
        "RexDenormalSingle:\n\tstp x0, x1, [sp, #-16]!\n\tldr w16, [sp, #16]\n\tand w0, w16, #0x7fffff\n\tclz w1, w0\n\tsub w1, w1, #8\n\tlsl w0, w0, w1\n\tand x0, x0, #0x7fffff\n\tlsl x0, x0, #29\n\tneg w1, w1\n\tadd w1, w1, #897\n\torr x0, x0, x1, lsl #52\n\tlsr w16, w16, #31\n\torr x16, x0, x16, lsl #63\n\tldp x0, x1, [sp], #32\n\tbr x17\n\t.size RexDenormalSingle, .-RexDenormalSingle\n\t.popsection");
[[gnu::always_inline]] inline double RexSingleToDoubleShared(uint32_t bits) noexcept {
  const double converted = double(std::bit_cast<float>(bits));
  if (converted != 0.0) [[likely]] return converted;
  if ((bits << 1) == 0) [[likely]] return converted;
  uint64_t v = bits;
  __asm__("str %x0, [sp, #-16]!\n\tadr x17, 1f\n\tb RexDenormalSingle\n1:\tmov %0, x16" : "+r"(v) : : "x16", "x17");
  return std::bit_cast<double>(v);
}
[[gnu::always_inline]] inline double RexSingleToDoubleSharedF(float single) noexcept {
  const double converted = double(single);
  if (converted != 0.0) [[likely]] return converted;
  uint64_t v = std::bit_cast<uint32_t>(single);
  if ((uint32_t(v) << 1) == 0) [[likely]] return converted;
  __asm__("str %x0, [sp, #-16]!\n\tadr x17, 1f\n\tb RexDenormalSingle\n1:\tmov %0, x16" : "+r"(v) : : "x16", "x17");
  return std::bit_cast<double>(v);
}
#else
#define RexSingleToDoubleShared rex::ppc::SingleToDoublePure
#define RexSingleToDoubleSharedF rex::ppc::SingleToDoublePureF
#endif
'''.replace('\n', nl)
    if 'RexSingleToDoubleShared' not in s: wr(p, s.rstrip() + nl + code); n += 1
    s = rd(p); u = s.replace('#define REX_STACK_LANE(v, n, old) (rex::ppc::SingleToDoublePureF(', '#define REX_STACK_LANE(v, n, old) (RexSingleToDoubleSharedF(')
    if u != s: wr(p, u); n += 1
    for f in HOT(root):
        t = rd(f); u = re.sub(r'\brex::ppc::SingleToDoublePure\(', 'RexSingleToDoubleShared(', t)
        if u != t: n += t.count('rex::ppc::SingleToDoublePure('); wr(f, u)
    print('i1112_denormal_rebuild_shared: %d places' % n)
@idea
def i1106b_guess_wraps_in_page(root):
    """i1106 with the array forms' page test gone: the entry `step` further on is looked at in the same 4 KB page always, its page taken from ea and its place in the
    page from ea + step (one bit-field insert): the same entry when it lies on the page, a word of the game's own page when not. The list form as in i1106.
    Only prefetches depend on what is read."""
    p = PCH(root); s = rd(p); n = 0; nl = '\r\n' if '\r\n' in s else '\n'
    new = '{ const u32 ea2_ = (ea & ~0xFFFu) | ((ea + step) & 0xFFFu);'
    for a in ('rex_pf_array_(', 'rex_pf_rel_(', 'rex_pf_via_(', 'rex_pf_path2_(', 'rex_pf_path3_('):
        i = s.index('[[gnu::always_inline]] static inline void ' + a); j = s.index(nl + '}' + nl, i)
        f = s[i:j]; g = f.replace(_PFA, new).replace('rex_pf_peek_(base, ea + step)', 'rex_pf_peek_(base, ea2_)').replace('REX_RAW_ADDR(ea + step)', 'REX_RAW_ADDR(ea2_)')
        if g != f: s = s.replace(f, g); n += 1
    a = '[[gnu::always_inline]] static inline void rex_pf_list_('; i = s.index(a); j = s.index(nl + '}' + nl, i)
    f = s[i:j]; g = f.replace('if (rex_pf_object_(p)) [[likely]] {', '{ u32 at_ = rex_pf_object_(p) ? p + link : 0u; __asm__("" : "+r"(at_));').replace('rex_pf_peek_(base, p + link)', 'rex_pf_peek_(base, at_)')
    if g != f: s = s.replace(f, g); n += 1
    wr(p, s); print('i1106b_guess_wraps_in_page: %d places' % n)
@idea
def i1140_card_set_is_rare(root):
    """A store's card found set: __builtin_expect says 10 % (GCC's number for a plain expect), and GCC keeps registers for the asm's x16 / x17 and lays the
    code out for that. A card is set by the renderer's reads and cleared by the first store after them: rare by construction: one in a thousand. A hint only."""
    n = 0
    for q in [PCH(root)] + sorted(glob.glob(root + '/app/src/cpu/*.h')):
        s = rd(q); t, c = re.subn(r'__builtin_expect\(\*\(volatile const (u8|uint8_t)\*\)card != 0, 0\)', r'__builtin_expect_with_probability(*(volatile const \1*)card != 0, 0, 0.999)', s)
        if c: wr(q, t); n += c
    print('i1140_card_set_is_rare: %d places' % n)
ANYIF = re.compile(r'^\tif \((?:__builtin_expect_with_probability\((.*), 1, ([\d.]+)\)|(!?cr\d\.(?:lt|gt|eq|so)))\) (goto \w+;|\{[^{}]*goto \w+; \})\r?$')
P2CMP = re.compile(r'^\tcr\d\.compare<u?int32_t>\([^;{}]*\);$')
NOISE = re.compile(r'^\t(?:s\.Hit\(\d+\);|if \(s\.Stopped\(\)\) return;|)$')
SIZE = {'8': 1, '6': 2, '2': 4, '4': 8}
CALLISH = re.compile(r'sub_|\(ctx, base|CALL_INDIRECT|native|Native|__imp__')
MACC = re.compile(r'(?:REX_LOAD|BANJO_HOT_STORE)_D_(U8|U16|U32|U64|S8|S16|S32|F32\w*|F64\w*)\w*\((?:REX_R1\()?((?:l_)?r\d+)\.u32\)?, (-?\d+)')
def accessed(L, a, b):
    """line -> {register: frozenset of (offset, size)}: what has been read or written off the register's present value on every way to the line, since the last call"""
    pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}
    st = [None] * (b - a + 1); st[0] = {}; work = [0]; info = [None] * (b - a)
    def inf(i):
        l = strip_cmt(L[a + i].rstrip('\r'))
        if CALLISH.search(l): kill = None
        else: kill = rw(l)[2]
        acc = []
        cond = l.startswith('\tif') and not l.startswith('\tif (s.Note') or '?' in l or l.startswith('\t\t')
        if kill is not None and not cond:
            for q in MACC.finditer(l):
                t = q.group(1); acc.append((q.group(2), (int(q.group(3)), 8 if '64' in t else 4 if '32' in t else 2 if '16' in t else 1)))
        go = [pos[g] - a for g in GOTO.findall(l) if g in pos]
        end = re.match(r'^\t(?:goto \w+;|return;)', l) is not None
        return kill, acc, go, end
    while work:
        i = work.pop()
        if i >= b - a: continue
        if info[i] is None: info[i] = inf(i)
        kill, acc, go, end = info[i]; s = st[i]
        if kill is None: n = {}
        else:
            n = {r: v for r, v in s.items() if r not in kill}
            for r, x in acc:
                if r not in kill: n[r] = n.get(r, frozenset()) | {x}
        for j in go + ([] if end else [i + 1]):
            o = st[j]
            if o is None: st[j] = n; work.append(j)
            else:
                m = {r: o[r] & n[r] for r in o if r in n and o[r] & n[r]}
                if m != o: st[j] = m; work.append(j)
    return st
SAFE_CALLS = re.compile(r'\b(?:compare<\w+>|uint32_t|int32_t|static_cast<\w+>|__builtin_rotateleft32|__builtin_rotateleft64|int64_t|uint64_t|int8_t|int16_t|u32|s32|u64|s64)\(')
def rare(m): return m.group(2) is not None and not 0.2 <= float(m.group(2)) <= 0.8
PFOK2 = re.compile(r'^\tREX_(?:PF_LINES|PF_AHEAD|PREFETCH\w*)\([^;{}]*\);$')
P3SET = re.compile(r'^\t((?:l+_)?r\d+)\.[us]64 = ([^;{}?]*);$')
P3LOAD = re.compile(r'REX_LOAD_(?:D_)?(U8|U16|U32|U64|S8|S16|S32)\(((?:l+_)?r\d+)\.u32(?:, (-?\d+))?\)')
def scan(L, i, b, ends, maxload, maxst):
    """statements from line i + 1 to the next line `ends` matches: (line, [body lines]) when all of it is register arithmetic, compares, loads, plain prefetches"""
    j = i + 1; body = []; nl = 0
    while j < b:
        l = strip_cmt(L[j].rstrip('\r'))
        if NOISE.match(l) or l.startswith('//') or PFOK2.match(l): j += 1; continue
        if ends.match(L[j]): return (j, body) if len(body) <= maxst and nl <= maxload else None
        if not (P3SET.match(l) or P2CMP.match(l)): return None
        u, k = P3LOAD.subn('', l); nl += k
        if re.search(r'[a-zA-Z_]\w*\(', SAFE_CALLS.sub('', u)) or 'temp' in u or 'xer.ca' in u: return None
        body.append(j); j += 1
    return None
def spreg(L, a, b): return 'l_r1' if any(re.search(r'(?<![\w.])l_r1\b', l) for l in L[max(0, a - 3):b]) else None
def guard_loads(L, body, g, s, sp):
    """the lines of body with every load not proven safe by s taken from `g ? stack pointer : address`; None when that cannot be done"""
    out = {}; seen = set()
    for z in body:
        l = L[z]
        for h in P3LOAD.finditer(strip_cmt(L[z])):
            r, o, ty = h.group(2), int(h.group(3) or 0), h.group(1); w = s.get(r) if s and r not in seen else None
            if w:
                lo = min(x[0] for x in w); hi = max(x[0] + x[1] for x in w)
                if lo <= o and o + SIZE[ty[-1]] <= hi and hi - lo <= 4096: continue
            if not sp: return None
            l = l.replace(h.group(0), 'REX_LOAD_%s((%s) ? %s.u32 : %s.u32%s)' % (ty, g, sp, r, ' + %d' % o if o > 0 else ' - %d' % -o if o < 0 else ''), 1)
        out[z] = l; seen |= rw(L[z])[2]
    return out
@idea
def i1167_forward_exits_joined(root):
    """`if (A) goto X; S; if (B) goto Y;` where both jumps go forward and nothing says they are even odds: `if (A | B) { if (A) goto X; goto Y; }`: the straight way takes one jump instead of two. What S sets
    and X reads is kept aside and put back; loads in S are guarded as in 1156."""
    def fn(L, a, b, nm, par):
        pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}; cand = []; i = a
        while i < b:
            m = ANYIF.match(L[i]); step = i + 1
            if m and m.group(2) is None or m and float(m.group(2)) <= 0.2:
                r = scan(L, i, b, ANYIF, 2, 6)
                if r:
                    j, body = r; n = ANYIF.match(L[j]); x, y = [re.search(r'goto (\w+);', q.group(4)).group(1) for q in (m, n)]
                    if (n.group(2) is None or float(n.group(2)) <= 0.2) and x != y and pos.get(x, 0) > j and pos.get(y, 0) > j: cand.append((i, j, m, n, x, body)); step = j + 1
            i = step
        if not cand: return 0
        B, lab, ok = blocks(L, a, b, par)
        if not ok: return 0
        liveness(L, B, par); at = {}; k = 0; decl = []; sp = spreg(L, a, b); st = accessed(L, a, b)
        for y in B:
            for q in range(y.a, y.b): at[q] = y
        for i, j, m, n, x, body in cand:
            sets = set()
            for z in body: sets |= rw(L[z])[2]
            need = sorted((at[pos[x]].live_in | set(REG.findall(m.group(4)))) & sets)
            if any(not re.match(r'(?:l+_)?r\d+$', w) for w in need) or len(need) > 2: continue
            e = guard_loads(L, body, 't5_%d' % k, st[i - a], sp)
            if e is None: continue
            cr = '\r' if L[i].endswith('\r') else ''
            L[i] = '\tt5_%d = %s;%s' % (k, m.group(1) or m.group(3), ''.join(' t5_%d_%s = %s;' % (k, w, w) for w in need)) + cr
            for z, l in e.items(): L[z] = l
            L[j] = '\tif ((t5_%d) | (%s)) { if (t5_%d) { %s%s } %s }' % (k, n.group(1) or n.group(3), k, ''.join('%s = t5_%d_%s; ' % (w, k, w) for w in need), m.group(4).strip('{} '), n.group(4).strip('{} ')) + cr
            decl += ['bool t5_%d{};' % k] + ['PPCRegister t5_%d_%s{};' % (k, w) for w in need]; k += 1
        if k: L[a] = '\t' + ' '.join(decl) + '  // 1167\n' + L[a]
        return k
    each(root, fn, 'i1167_forward_exits_joined')
def simple_loops(L, a, b):
    """(line of the label, line of the jump back, its match) of loops entered only from above and left only by the jump back's fall through"""
    pos = {}; uses = collections.Counter()
    for i in range(a, b):
        g = LABEL.match(L[i])
        if g: pos[g.group(1)] = i
        for t in GOTO.findall(strip_cmt(L[i])): uses[t] += 1
    for i in range(a, b):
        m = CGO.match(L[i])
        if not m or pos.get(m.group(2), i) >= i or uses[m.group(2)] != 1: continue
        s = pos[m.group(2)]; ok = True
        for j in range(s + 1, i):
            t = strip_cmt(L[j].rstrip('\r'))
            if NOISE.match(t): continue
            if 'return' in t and not t.startswith('\tif (s.Open()) return;') and 'if (s.Open()) return;' not in t: ok = False; break
            g = LABEL.match(L[j])
            if g and uses[g.group(1)] and any(g.group(1) in GOTO.findall(strip_cmt(L[q])) for q in list(range(a, s)) + list(range(i + 1, b))): ok = False; break
            if any(not s < pos.get(x, -1) < i for x in GOTO.findall(t)): ok = False; break
        if ok: yield s, i, m
PFPAIR = re.compile(r'^\tREX_PF_ARRAY\(((?:[^,()]|\([^()]*\))*), (0x[0-9A-F]+u), (-?\d+), ([^;]*)\);(\r?)\n\tREX_PF_VIA\(\1, 0x[0-9A-F]+u, (-?\d+), (-?\d+), ([^;]*)\);\r?$', re.M)
@idea
def i1172_two_looks_one_page_test(root):
    """Two prefetch rules that look further along the same pointer array (`REX_PF_ARRAY(p, .., 8, ..); REX_PF_VIA(p, .., 4, ..)`) ask twice whether they stay on p's page: the test of the farther look covers
    the nearer one. Prefetches only."""
    n = 0
    for p in HOT(root):
        s = rd(p)
        def one(m):
            e, site, a, ao, cr, b_, fld, vo = m.groups()
            if not 0 < int(b_) <= int(a): return m.group(0)
            return '\tREX_PF_ARRAY_VIA(%s, %s, %s, (%s), %s, %s, (%s));%s\n' % (e, site, a, ao, b_, fld, vo, cr)
        t = PFPAIR.sub(one, s); k = t.count('REX_PF_ARRAY_VIA(')
        if t != s: wr(p, t); n += k
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'; new = ('#define REX_PF_UNP_(...) __VA_ARGS__' + nl + '#define REX_PF_ARRAY_VIA(ea, site, a, ao, b, field, vo) REX_PF_IF_(site, { const u32 rex_pe_ = (u32)(ea); if (((rex_pe_ ^ (rex_pe_ + (u32)(a))) >> 12) == 0) [[likely]] { '
        'rex_pf_lines_(base, rex_pf_peek_(base, rex_pe_ + (u32)(a)), REX_PF_UNP_ ao); rex_pf_list_(base, rex_pf_peek_(base, rex_pe_ + (u32)(b)), (field), REX_PF_UNP_ vo); } })' + nl)
    a = '#define REX_PF_VIA(ea, site, step, field, ...) REX_PF_IF_('; assert a in s
    s = s.replace(a, new + a, 1).replace('#define REX_PF_VIA(ea, site, step, field, ...) ((void)0)', '#define REX_PF_ARRAY_VIA(...) ((void)0)' + nl + '#define REX_PF_VIA(ea, site, step, field, ...) ((void)0)', 1); wr(p, s)
    print('i1172_two_looks_one_page_test: %d places' % n)
VALLOAD = re.compile(r'^(\t)((?:l_|ll_)?r\d+)\.u64 = (REX_LOAD_(?:D_)?U32\([^;]*\));(\s*(?://.*)?\r?)$')
def value_loads(L, a, b, par, name, PAT=None, MAC='REX_VALUE_LOAD(%s)', joined=1):
    k = 0
    for i in range(a, b):
        m = (PAT or VALLOAD).match(L[i])
        if not m: continue
        r = m.group(2); rx = re.compile(r'(?<![\w.])%s\b(?:\.(\w+))?' % r); n32 = wide = ptr = 0; live = True
        for j in range(i + 1, min(b, i + 120)):
            l = strip_cmt(L[j])
            if LABEL.match(l): wide += joined; break
            if l.startswith('#'): continue
            if 'REX_SKIP_' in l and rx.search(l): ptr += 1; break
            w = WFULL.match(l.strip()); t = l; memb = [q.group(1) or '' for q in FCALL.finditer(l)]
            if any(re.search(r'(?<![\w.])%s\b' % r, q) for q in memb): n32 += 1; wide += 1; break
            if w and w.group(1) == r: t = l.split(' = ', 1)[1]
            for q in rx.finditer(t):
                mem = q.group(1); aft = t[q.end():q.end() + 14]; bef = t[max(0, q.start() - 40):q.start()]
                if mem in ('u32', 's32'):
                    if re.search(r'_D_\w+\($', bef): ptr += 1
                    elif re.search(r'compare<\w+>\($', bef) and aft.startswith(', 0, xer'): pass
                    elif re.search(r'STORE_\w*U32\w*\(.*, $', t[:q.start()]) and aft.startswith(')'): pass
                    else: n32 += 1
                else: wide += 1
            if w and w.group(1) == r: break
            if re.match(r'^\s*(?:return;|goto )', l): break
        if ptr or not (n32 and wide): continue
        L[i] = '%s%s.u64 = %s;%s' % (m.group(1), r, MAC % m.group(3), m.group(4)); k += 1
    return k
@idea
def i1173_loaded_value_swapped_once(root):
    """A loaded word that is used both as 32 bits (index, compare, arithmetic) and as the whole register (copied, passed on, joined) was byte-swapped twice, once for each width (two `rev` of one load):
    its swapped value goes through an empty asm as 64 bits, so one swap serves both. Loads used as the base of a `_D_` access are left to Q's 810. The same value."""
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    wr(p, s.rstrip() + nl + '// batch 9, idea 1173' + nl + '#define REX_VALUE_LOAD(v) ({ uint64_t rex_v_ = (uint32_t)(v); if (!__builtin_constant_p(rex_v_)) __asm__("" : "+r"(rex_v_)); rex_v_; })' + nl)
    each(root, lambda L, a, b, nm, par: value_loads(L, a, b, par, nm), 'i1173_loaded_value_swapped_once')
CMPAT = re.compile(r'^\t(cr\d)\.compare<\w+>\(((?:l+_)?r\d+)\.[su](?:32|64), [^;]*, xer\);\r?$')
CAAT = re.compile(r'^\txer\.ca = ((?:l+_)?r\d+)\.u32 > \d+;\r?$')
STEP1 = re.compile(r'^\t((?:l+_)?r\d+)\.[su]64 = \1\.[su]64 ([+-]) (-?\d+);(?:\s*//.*)?\r?$')
def steps_last(L, s, i):
    """in the loop s..i: the steps of registers by constants, and the compares of them, moved down to the jump back when nothing between reads them. L edited in place"""
    q = i - 1
    while q > s and not LABEL.match(L[q]) and not GOTO.search(strip_cmt(L[q])) and 'return' not in strip_cmt(L[q]).replace('if (s.Stopped()) return;', ''): q -= 1
    mv = []; rd_ = set(); wt = set(); k = 0
    for j in range(i - 1, q, -1):
        l = L[j]
        if not l.strip() or l.startswith('//') or NOOP.match(l): continue
        if l.startswith('#') or 'LOOP_BARRIER' in l or 'LOOP_OUT' in l: 
            if l.startswith('#'): return 0
        r, f, w = rw(l)
        ok = STEP1.match(l) or CMPAT.match(l) or CAAT.match(l)
        if CAAT.match(l): w = w | {'xer'}; f = f | {'xer'}
        if CMPAT.match(l): r = r - {'xer'} if 'xer' not in w else r
        if ok and not (w & (rd_ | wt)) and not (r & wt): mv.append(j)
        else: rd_ |= r; wt |= w
    if not mv: return 0
    last = max(j for j in range(q + 1, i) if L[j].strip() and not NOOP.match(L[j]) and not L[j].startswith('//'))
    mv.sort(); t = [L[j].rstrip('\n') for j in mv]
    # already at the end?
    rest = [j for j in range(mv[0], i) if j not in mv and L[j].strip() and not NOOP.match(L[j]) and not L[j].startswith('//')]
    if not rest: return 0
    for j in mv: L[j] = ''
    L[i] = '\n'.join(t) + '\n' + L[i]
    return 1
COPY1 = re.compile(r'^\t((?:l+_)?r\d+)\.[su]64 = ((?:l+_)?r\d+)\.[su]64;(?:\s*//.*)?\r?$')
def copies_out(L, s, i, ln):
    """in the loop: a copy R = X whose readers in the loop can read X, made behind the loop"""
    k = 0; idx = [j for j in range(s + 1, i + 1)]
    body = [(j, u) for j in idx for u in range(len(L[j].split('\n')))]
    F = {j: L[j].split('\n') for j in idx}; seq = [(j, u) for j in idx for u in range(len(F[j]))]
    if any(LABEL.match(F[j][u]) or F[j][u].startswith('#') for j, u in seq): return 0
    out = []
    for p, (j, u) in enumerate(seq):
        m = COPY1.match(F[j][u])
        if not m or m.group(1) == m.group(2): continue
        R_, X = m.groups(); rx = re.compile(r'(?<![\w.])%s\b' % R_); ok = True; xs = 0; use = []
        for q in range(p):
            if rx.search(strip_cmt(F[seq[q][0]][seq[q][1]])) or R_ in SHARED and R_ in rw(F[seq[q][0]][seq[q][1]])[2]: ok = False; break
        if not ok: continue
        for q in range(p + 1, len(seq)):
            l = F[seq[q][0]][seq[q][1]]; r, f, w = rw(l)
            if R_ in w: ok = False; break
            if R_ in r:
                if xs is None or not re.fullmatch(r'(?:(?!X).)*', '') or len(rx.findall(strip_cmt(l))) != len(re.findall(r'(?<![\w.])%s\.(?:u32|s32|u8|u16|u64|s64)\b' % R_, strip_cmt(l))): ok = False; break
                if xs and re.search(r'(?<![\w.])%s\.(?!u32)' % R_, strip_cmt(l)): ok = False; break
                use.append((q, xs))
            if X in w:
                st = STEP1.match(l)
                if st and st.group(1) == X: xs += int(st.group(3)) * (1 if st.group(2) == '+' else -1)
                else: ok = False; break
        if not ok: continue
        for q, d in use:
            jj, uu = seq[q]
            F[jj][uu] = rx.sub(X, F[jj][uu]) if not d else re.sub(r'(?<![\w.])%s\.u32\b' % R_, '(%s.u32 - %du)' % (X, d) if d > 0 else '(%s.u32 + %du)' % (X, -d), F[jj][uu])
        F[j][u] = ''; out.append('\t{ uint64_t rex_x_ = %s.u64; __asm__("" : "+r"(rex_x_)); %s.u64 = rex_x_%s; }' % (X, R_, ' - %d' % xs if xs > 0 else ' + %d' % -xs if xs < 0 else '')); k += 1
    for p, (j, u) in enumerate(seq):
        m = CAAT.match(F[j][u])
        if not m or any(re.search(r'\bxer\.ca\b', F[y][z]) for q, (y, z) in enumerate(seq) if q != p): continue
        X = m.group(1); xs = 0
        for q in range(p + 1, len(seq)):
            l = F[seq[q][0]][seq[q][1]]
            if X in rw(l)[2]:
                st = STEP1.match(l)
                if st and st.group(1) == X: xs += int(st.group(3)) * (1 if st.group(2) == '+' else -1)
                else: xs = None; break
        if xs is None: continue
        out.append(F[j][u].replace(X + '.u32', '(uint32_t)(%s.u32 - (%d))' % (X, xs)).rstrip('\r')); F[j][u] = ''; k += 1
    if k:
        for j in idx: L[j] = '\n'.join(F[j])
        L[i] = L[i] + '\n' + '\n'.join(out)
    return k
W_REG = r'(?:l+_)?r\d+'
# (port 2099, sasrt-nx: the closing bracket of REX_R1(..) only with its opening one: `(rex_cf0 = REX_LOAD_U32(x))` of call_reloads.py lost its own, a line that does not compile)
WLOAD = re.compile(r'REX_LOAD_(D_)?(U8|U16|U32|U64|S8|S16|S32)\((REX_R1\(%s\.u32\)|%s\.u32)(?:, (-?\d+)|((?: \+ (?:%s\.u32|\d+))+))?\)' % (W_REG, W_REG, W_REG))
WFLOAD = re.compile(r'REX_LOAD_D_F64ANY\((%s\.u32), (-?\d+)\)' % W_REG)
WSET = re.compile(r'^\t(?:((?:l+_)?[rf]\d+)\.(?:[us]64|f64)|xer\.ca|temp\.\w+) = ([^;{}?]*);$')
WCMPF = re.compile(r'^\t(?:cr\d\.compare(?:<u?int32_t>)?\([^;{}?]*\)|rex::ppc::CompareAnyMode\(cr\d, [^;{}?]*\)|REX_COMPARE_SINGLES\(cr\d, [^;{}?]*\));$')
WTRAIL = re.compile(r'^\tREX_PF_TRAIL\(([^,;]*), (0x[0-9A-F]{8}u, \w+)\);$')
WMODE = re.compile(r'^\tctx\.fpscr\.(?:dis|en)ableFlushMode\(\);$')
WPURE = re.compile(r'\b(?:compare(?:<\w+>)?|CompareAnyMode|REX_COMPARE_SINGLES|uint32_t|int32_t|static_cast<\w+>|__builtin_rotateleft32|__builtin_rotateleft64|int64_t|uint64_t|int8_t|int16_t|u32|s32|u64|s64|float|double|REX_F(?:ADDS|SUBS|MULS)(?:_L)?|REX_R1)\(')
def wide_scan(L, i, b, maxload, maxst):
    j = i + 1; body = []; nl = 0
    while j < b:
        l = strip_cmt(L[j].rstrip('\r'))
        if NOISE.match(l) or l.startswith('//') or WMODE.match(l): j += 1; continue
        if ANYIF.match(L[j]): return (j, body, nl) if len(body) <= maxst and nl <= maxload else None
        if PFOK2.match(l): body.append(j); j += 1; continue
        if not (WSET.match(l) or WCMPF.match(l) or WTRAIL.match(l)): return None
        u, k = WLOAD.subn('', l); u, k2 = WFLOAD.subn('', u); nl += k + k2
        if not WTRAIL.match(l) and re.search(r'[a-zA-Z_]\w*\(', WPURE.sub('', u)): return None
        body.append(j); j += 1
    return None
def wide_guard(l, v, sp, s, seen):
    t = WTRAIL.match(strip_cmt(l.rstrip('\r')))
    if t: return '\tREX_PF_TRAIL(%s ? %s.u32 : u32(%s), %s);' % (v, sp, t.group(1), t.group(2)) + ('\r' if l.endswith('\r') else '')
    def one(m):
        r = re.sub(r'^REX_R1\(|\)$', '', m.group(3))[:-4]
        if r in ('l_r1', 'r1'): 
            if m.group(5) is None and 0 <= int(m.group(4) or 0) < 4096: return m.group(0)
        w = s.get(r) if s and r not in seen and m.group(5) is None else None
        if w:
            lo = min(x[0] for x in w); hi = max(x[0] + x[1] for x in w); o = int(m.group(4) or 0)
            if lo <= o and o + SIZE[m.group(2)[-1]] <= hi and hi - lo <= 4096: return m.group(0)
        o = int(m.group(4) or 0)
        return 'REX_LOAD_%s(%s ? %s.u32 : %s%s)' % (m.group(2), v, sp, r + '.u32', m.group(5) or (' + %d' % o if o > 0 else ' - %d' % -o if o < 0 else ''))
    l = WLOAD.sub(one, l)
    return WFLOAD.sub(lambda m: 'rex::ppc::SingleToDoubleAnyMode(u32(REX_LOAD_U32(%s ? %s.u32 : %s + %s)))' % (v, sp, m.group(1), m.group(2)), l)
def merge_wide(L, a, b, par, name, maxload, maxst, both, keepmax=0):
    if sum(1 for l in L[a:b] if ANYIF.match(l)) < 2: return 0
    sp = spreg(L, a, b)
    pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}; cand = []
    for i in range(a, b):
        m = ANYIF.match(L[i])
        if not m or rare(m): continue
        r = wide_scan(L, i, b, maxload, maxst)
        if not r: continue
        j, body, nl = r
        if not sp and (nl or any(WTRAIL.match(strip_cmt(L[q].rstrip('\r'))) for q in body)): continue
        n = ANYIF.match(L[j]); t1, t2 = m.group(4), n.group(4); tgt = re.search(r'goto (\w+);', t1).group(1)
        if tgt not in pos or rare(n): continue
        if both:
            if '{' not in t1 and pos[tgt] > j and all(NOISE.match(strip_cmt(L[q].rstrip('\r'))) for q in range(j + 1, pos[tgt])): cand.append((i, j, tgt, body))
        elif t1 == t2: cand.append((i, j, tgt, body))
    if not cand: return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return 0
    liveness(L, B, par); at = {}
    for y in B:
        for i in range(y.a, y.b): at[i] = y
    st = accessed(L, a, b); names = 0; var = {}; decl = []
    for i, j, tgt, body in cand:
        if both and i in var: continue
        m = var[i][0] if i in var else ANYIF.match(L[i]); n = ANYIF.match(L[j]); cr = set()
        if not m or not n: continue
        t1 = m.group(4)
        for q in body: cr |= rw(L[q])[2]
        need = sorted(((at[pos[tgt]].live_in | set(REG.findall(t1))) - {'temp'}) & cr)
        if need and (not keepmax or i in var or len(need) > keepmax or any(not re.match(r'(?:l+_)?[rf]\d+$', w) for w in need)): continue
        # in a chain of tests the loads of the bodies before may have gone to the stack pointer's word: what stands is what was read or written in front of the chain, off registers no body has set
        s, gone = (var[i][2], var[i][3]) if i in var else (st[i - a], frozenset()); s = {r: x for r, x in (s or {}).items() if r not in gone}; e = '\r' if L[i].endswith('\r') else ''; c1 = '(%s)' % (m.group(1) or m.group(3))
        if i in var: v = var[i][1]; L[i] = '\t%s = %s | %s;' % (v, v, c1) + e
        else: v = '%s_%d' % (name, names); names += 1; L[i] = '\t%s = %s;' % (v, c1) + e
        if need and both:
            L[i] = L[i].rstrip('\r') + ''.join(' %s_%s = %s;' % (v, w, w) for w in need) + e; decl += ['PPCRegister %s_%s{};' % (v, w) for w in need]; n4 = n.group(4)
        elif need:
            L[i] = L[i].rstrip('\r') + ''.join(' %s_%s = %s;' % (v, w, w) for w in need) + e; decl += ['PPCRegister %s_%s{};' % (v, w) for w in need]
            n4 = '{ if (%s) { %s} %s }' % (v, ''.join('%s = %s_%s; ' % (w, v, w) for w in need), n.group(4).strip('{} '))
        else: n4 = n.group(4)
        seen = set()
        for q in body: L[q] = wide_guard(L[q], v, sp, s, seen); seen |= rw(L[q])[2]
        L[j] = '\tif ((%s%s) %s (%s)) %s' % ('!' if both else '', v, '&' if both else '|', n.group(1) or n.group(3), n4) + e
        if need and both: L[j] += ''.join('\n\t%s.u64 = %s ? %s_%s.u64 : %s.u64;' % (w, v, v, w, w) for w in need)
        if not both and not need: var[j] = (n, v, s, gone | seen)
    if names: L[a] = '\tbool ' + ', '.join('%s_%d{}' % (name, q) for q in range(names)) + ';' + (' ' + ' '.join(decl) if decl else '') + '\n' + L[a]
    return names
SWI = re.compile(r'^\tswitch \(((?:l+_)?r\d+)\.u32\) \{\r?$')
def switch_at(L, i, b):
    """(register, {value: label}, line of the closing brace, default is a trap) of a switch whose cases are all gotos"""
    m = SWI.match(L[i])
    if not m: return None
    C = {}; pend = []; j = i + 1; trap = False
    while j < b:
        t = strip_cmt(L[j].rstrip('\r')).strip()
        if t == '}': return (m.group(1), C, j, trap) if not pend else None
        g = re.fullmatch(r'case (\d+):', t)
        if g: pend.append(int(g.group(1)))
        elif re.fullmatch(r'goto \w+;', t):
            if pend is None: return None
            for v in pend: C[v] = t[5:-1]
            pend = []
        elif t == 'default:': pend = []; trap = True
        elif t.startswith('__builtin_trap();') or t.startswith('__builtin_unreachable();'): pass
        elif t: return None
        j += 1
    return None
UCMP = re.compile(r'^\t(cr\d)\.compare<uint32_t>\(((?:l+_)?r\d+)\.u32, (\d+), xer\);')
def at_most(L, B):
    """per block: {register: K} with register.u32 <= K at its start, from `compare; if (gt) goto` on every way in"""
    I = [None] * len(B); I[0] = {}; W = [0]
    def step(l, U, C):
        m = UCMP.match(l)
        w = rw(l)[2]
        for r in list(U):
            if r in w: del U[r]
        for c in list(C):
            if c in w or C[c][0] in w: del C[c]
        if '&' in l or '(ctx' in l:
            for r in REG.findall(strip_cmt(l)):
                if re.search(r'f_sub_\w+\([^;]*\b%s\b|(?<![\w.])%s = ' % (r, r), l): U.pop(r, None)
        if m: C[m.group(1)] = (m.group(2), int(m.group(3)))
    while W:
        k = W.pop(); U = dict(I[k]); C = {}; y = B[k]
        for i in range(y.a, y.b): step(ln(L, i), U, C)
        for q in y.succ:
            V = dict(U)
            if y.cond:
                c, tgt, _ = y.cond; g = re.fullmatch(r'(!?)(cr\d)\.gt', c)
                if g and g.group(2) in C:
                    r, K = C[g.group(2)]; taken = tgt in B[q].labels; fall = q == k + 1
                    if taken != fall and (fall if not g.group(1) else taken): V[r] = min(K, V.get(r, K))
            N = V if I[q] is None else {r: max(v, V[r]) for r, v in I[q].items() if r in V}
            if N != I[q]: I[q] = N; W.append(q)
    return I
def table_switches(root, name, minc, tight=False, mint=0):
    def fn(L, a, b, nm, par):
        S = [(i, switch_at(L, i, b)) for i in range(a, b) if SWI.match(L[i])]; S = [(i, s) for i, s in S if s]
        if not S: return 0
        B, lab, ok = blocks(L, a, b, par)
        if not ok: return 0
        I = at_most(L, B); k = 0
        for i, (r, C, e, trap) in S:
            n = max(C) + 1 if C else 0
            if sorted(C) != list(range(n)) or not 0 < n <= 40: continue
            runs = 1 + sum(C[v] != C[v - 1] for v in range(1, n))
            if not minc <= runs < 11 or len(set(C.values())) < mint: continue
            z = next(q for q, y in enumerate(B) if y.a <= i < y.b)
            if I[z] is None: continue
            U = dict(I[z])
            for q in range(B[z].a, i):
                for w in rw(L[q])[2]: U.pop(w, None)
            if U.get(r, 1 << 40) > n - 1: continue
            pad = 12 - runs; x = 'sw%d_%d' % (i - a, k)
            t = '\t{ u32 %s = %s.u32; __asm__("" : "+r"(%s)); %sswitch (%s) {  // 1171' % (x, r, x, 'if (%s > %du) __builtin_unreachable(); ' % (x, n + pad - 1) if tight else '', x)
            if tight == 2:
                D = [C[n - 1]]; two = [q for q in dict.fromkeys(C[v] for v in range(n))]
                while len(D) <= pad: D.append(next(q for q in two if q != D[-1]))
                t += ''.join('\n\tcase %d: goto %s;' % (v, C[v]) for v in range(n)) + ''.join('\n\tcase %d: goto %s;' % (n + q, D[q + 1]) for q in range(pad)) + '\n\tdefault: __builtin_unreachable(); } }'
            else: t += ''.join('\n\tcase %d: goto %s;' % (v, C[v]) for v in range(n)) + ''.join('\n\tcase %d: __asm__ volatile("nop // %d"); __builtin_unreachable();' % (n + q, q) for q in range(pad)) + '\n\tdefault: __builtin_unreachable(); } }'
            L[i] = t
            for q in range(i + 1, e + 1): L[q] = ''
            k += 1
        return k
    each(root, fn, name)
@idea
def i1171b_switch_by_table(root):
    """1171 without the table's own range test (the bound is told again behind the asm)"""
    table_switches(root, 'i1171b_switch_by_table', 4, True)
def steps_pinned(L, s, i, only=None):
    """in the loop s .. i: `R += C` that is R's only write there and stands behind every other use but compares: its new value goes through an empty asm, so old and new share one register"""
    k = 0; seq = [(j, u) for j in range(s + 1, i + 1) for u in range(len(L[j].split('\n')))]
    F = {j: L[j].split('\n') for j in range(s + 1, i + 1)}
    end = next((p for p, (j, u) in enumerate(seq) if CGO.match(F[j][u]) and j == i), None)
    if end is None: return 0
    seq = seq[:end]
    for p, (j, u) in enumerate(seq):
        m = STEP1.match(F[j][u])
        if not m: continue
        R_ = m.group(1); rx = re.compile(r'(?<![\w.])%s\b' % R_)
        if any(q != p and R_ in rw(F[y][z])[2] for q, (y, z) in enumerate(seq)): continue
        if any(rx.search(strip_cmt(F[y][z])) and not re.match(r'^\tcr\d\.compare<', F[y][z]) for y, z in seq[p + 1:]): continue
        if not any(rx.search(strip_cmt(F[y][z])) for q, (y, z) in enumerate(seq) if q != p): continue
        F[j][u] = F[j][u].rstrip('\r') + ' __asm__("" : "+r"(%s.u64));' % R_; k += 1
    if k:
        for j in F: L[j] = '\n'.join(F[j])
    return k
@idea
def i1207d_stepped_value_in_one_register(root):
    """1207; a register that is a reference may be the context's own (506 makes them so): every call reads and writes it, so no copy and no step of it moves across a call."""
    def fn(L, a, b, nm, par):
        global SHARED
        k = 0; SHARED = shared_names(L, a, b, par)
        try:
            for s, i, m in list(simple_loops(L, a, b)): steps_last(L, s, i); copies_out(L, s, i, None); k += steps_pinned(L, s, i)
        finally: SHARED = frozenset()
        return k
    each(root, fn, 'i1207d_stepped_value_in_one_register')
@idea
def i1205c_tests_merged_widely(root):
    """1205, the same"""
    each(root, lambda L, a, b, nm, par: merge_wide(L, a, b, par, 't6_', 4, 10, False), 'i1205c_tests_merged_widely')
PROMO = re.compile(r'^\tif \((REX_PROMOTED_IS\(ctr\.u32, 0x[0-9A-F]+u\))\)( \[\[likely\]\])? \{')
CTRSET = re.compile(r'^\tctr\.u64 = (?:l+_)?r\d+\.u64;$')
def brace_end(l, i):
    d = 0
    for k in range(i, len(l)):
        if l[k] == '{': d += 1
        elif l[k] == '}':
            d -= 1
            if d == 0: return k
    return -1
def promo_scan(L, i, b, maxload, maxst):
    j = i + 1; body = []; nl = 0; ok = False
    while j < b:
        l = strip_cmt(L[j].rstrip('\r'))
        if NOISE.match(l) or l.startswith('//'): j += 1; continue
        if PROMO.match(L[j]): return (j, body, nl) if ok and len(body) <= maxst and nl <= maxload else None
        if PFOK2.match(l): body.append(j); j += 1; continue
        if CTRSET.match(l): ok = True; body.append(j); j += 1; continue
        if not (WSET.match(l) or WCMPF.match(l) or WTRAIL.match(l)): return None
        u, k = WLOAD.subn('', l); u, k2 = WFLOAD.subn('', u); nl += k + k2
        if not WTRAIL.match(l) and re.search(r'[a-zA-Z_]\w*\(', WPURE.sub('', u)): return None
        body.append(j); j += 1
    return None
def guard_with_target(L, a, b, par, name, maxload, maxst, odds):
    cand = []; sp = spreg(L, a, b)
    if not sp: return 0
    pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}
    for i in range(a, b):
        m = ANYIF.match(L[i])
        if not m or rare(m) or '{' in m.group(4): continue
        r = promo_scan(L, i, b, maxload, maxst)
        if r and re.search(r'goto (\w+);', m.group(4)).group(1) in pos: cand.append((i,) + r)
    if not cand: return 0
    B, lab, ok = blocks(L, a, b, par)
    if not ok: return 0
    liveness(L, B, par); at = {}
    for y in B:
        for i in range(y.a, y.b): at[i] = y
    st = accessed(L, a, b); k = 0; decl = []
    for i, j, body, nl in cand:
        m = ANYIF.match(L[i]); cr = set(); tgt = re.search(r'goto (\w+);', m.group(4)).group(1)
        for q in body: cr |= rw(L[q])[2]
        need = sorted((at[pos[tgt]].live_in - {'temp'}) & cr)
        if any(not re.match(r'(?:l+_)?[rf]\d+$', w) for w in need) or 'ctr' in at[pos[tgt]].live_in: continue
        p = PROMO.match(L[j]); o = L[j].index('{'); z = brace_end(L[j], o)
        if z < 0: continue
        e = '\r' if L[i].endswith('\r') else ''; v = '%s_%d' % (name, k); k += 1
        L[i] = '\t%s = (%s);' % (v, m.group(1) or m.group(3)) + ''.join(' %s_%s = %s;' % (v, w, w) for w in need) + e
        decl += ['bool %s{};' % v] + ['PPCRegister %s_%s{};' % (v, w) for w in need]
        s = st[i - a]; seen = set()
        for q in body: L[q] = wide_guard(L[q], v, sp, s, seen); seen |= rw(L[q])[2]
        c = '(!%s) & %s' % (v, p.group(1)); back = '{ %sgoto %s; }' % (''.join('%s = %s_%s; ' % (w, v, w) for w in need), tgt)
        if odds: head = '\tif (__builtin_expect_with_probability(%s, 1, 0.450)) {' % c; mid = ' else if (%s) [[likely]] %s' % (v, back)
        else: head = '\tif (%s)%s {' % (c, p.group(2) or ''); mid = ' else if (%s) %s' % (v, back)
        L[j] = head + L[j][o + 1:z + 1] + mid + L[j][z + 1:]
    if decl: L[a] = '\t' + ' '.join(decl) + '\n' + L[a]
    return k
@idea
def i1211_guard_joins_the_target_test(root):
    """`if (p == 0) goto L; r11 = load(p); r11 = load(r11 + 464); if (r11 == its likely target) {..}`: one branch for an object that is there and is of the usual kind: `r11 = load(p == 0 ? r1 : p) .. ;
    if (p != 0 & r11 == target) {..} else if (p == 0) goto L; else ..`. The loads are made at the same addresses exactly when they were made before, else at the stack pointer's word (1156); what L still reads
    of the registers set in between is put back on the way there."""
    each(root, lambda L, a, b, nm, par: guard_with_target(L, a, b, par, 't9_', 4, 12, False), 'i1211_guard_joins_the_target_test')
def odds(root, name, want):
    """want(L, B, k, taken block, fall block) -> odds of the jump that ends block k (forward: k < taken), or None"""
    def fn(L, a, b, nm, par):
        B, lab, ok = blocks(L, a, b, par)
        if not ok: return 0
        n = 0
        for k, y in enumerate(B):
            if not y.cond or len(set(y.succ)) != 2 or y.cond[1] not in lab: continue
            i = y.b - 1; m = PLAINIF.match(L[i]); w = re.match(r'^\tif \(__builtin_expect_with_probability\((.*), 1, [\d.]+\)\)(.*)$', L[i].rstrip('\r')) if not m else None
            if not m and not w: continue
            t = lab[y.cond[1]]; f = next(q for q in y.succ if q != t); p = want(L, B, k, t, f)
            if p is None: continue
            c, r = (m.group(1), m.group(2)) if m else w.groups()
            L[i] = '\tif (__builtin_expect_with_probability(%s, 1, %.3f))%s' % (c, p, r); n += 1
        return n
    each(root, fn, name)
