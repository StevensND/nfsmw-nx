"""tools/codegen_batch9.py: i2000, i2042, i2002b, i2031 (agent Z, 2026-12-27); HOT comes from the runner."""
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
def blocks(L, a, b, par):
    """blocks of a body: split at labels and at lines that hold a goto / return at top level. succ holds block indexes; a line inside braces
    with a goto keeps the block going (its target is a successor too)"""
    B = []; cur = None; depth = 0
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
        t = strip_cmt(l)
        depth += t.count('{') - t.count('}')
        cur.b = i + 1
        if cur.hit is None:
            h = re.match(r'\ts\.Hit\((\d+)\)', l)
            if h: cur.hit = int(h.group(1))
        if depth == 0:
            m = CGO.match(l)
            if m: cur.term = 'cgoto'; cur.cond = (m.group(1), m.group(2), i); cur = new(i + 1)
            elif re.match(r'^\tgoto \w+;', l): cur.term = 'goto'; cur = new(i + 1)
            elif re.match(r'^\t(return;|\{[^}]*\breturn; \})', l) and 'if (' not in l: cur.term = 'ret'; cur = new(i + 1)
            elif re.match(r'^\t__builtin_trap\(\);', l): cur.term = 'ret'; cur = new(i + 1)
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
            r, f, w = rw(L[i]); 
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
def idea(f): IDEAS[f.__name__] = f; return f
PCH = lambda root: root + '/app/generated/renut_pch.h'
def each_body(root, need, fn):
    """fn(lines, a, b, name, par, all_lines) -> number of changes; edits all_lines in place (same line count not needed: bodies are walked from the last)"""
    n = nf = 0
    for p in HOT(root):
        s = rd(p)
        if not all(x in s for x in need): continue
        L = s.split('\n'); k = 0
        for a, b, name, par in reversed(bodies(L)):
            k += fn(L, a, b, name, par)
        if k: wr(p, '\n'.join(L)); n += k; nf += 1
    return n, nf
def pch_end(root, text):
    """text behind the last macro of the pch (before its final #endif, when that closes a guard; else at the end)"""
    s = rd(PCH(root)); wr(PCH(root), s.rstrip('\n') + '\n' + text)
def i2000_switch_default_unreachable(root):
    """The generator closes a jump table with `default: __builtin_trap();`. The guest's own bound test stands in front of it in the same
    straight line (cmplwi rX, K; bgt- out): with 0..K all named the default can not be reached, but GCC does not carry the range over the
    register union and tests once more. -> __builtin_unreachable(). Exact: only where the test on the same register, unchanged since,
    has left the values above K out and every value up to K has its case."""
    CASE = re.compile(r'^\t(?:\t)?case (\d+):')
    def f(L, a, b, name, par):
        n = 0
        for i in range(a, b):
            m = re.match(r'^\tswitch \(((?:l_|ll_)?r\d+|ctx\.r\d+)\.u32\) \{', L[i])
            if not m: continue
            R = m.group(1); cases = set(); j = i + 1
            while j < b and not L[j].startswith('\t}'):
                c = CASE.match(L[j]);
                if c: cases.add(int(c.group(1)))
                if L[j].strip().startswith('default:'): d = j
                j += 1
            if '__builtin_trap();' not in L[d] + L[d + 1]: continue
            k = i - 1; gt = None; ok = False
            while k >= a and k > i - 40:
                l = strip_cmt(L[k])
                if LABEL.match(l): break
                g = re.match(r'^\tif \((?:__builtin_expect_with_probability\()?((?:l_|ctx\.)?cr\d)\.gt(?:, 1, [\d.]+\))?\) (?:goto \w+;|return;|\{ .*(?:goto \w+;|return;) \})\r?$', l)
                if g and gt is None: gt = g.group(1); k -= 1; continue
                if gt:
                    c = re.match(r'^\t%s\.compare<uint32_t>\(%s\.u32, (\d+), xer\);' % (re.escape(gt), re.escape(R)), l)
                    if c: ok = cases >= set(range(int(c.group(1)) + 1)); break
                    if re.search(r'(?<![\w.])%s\b' % re.escape(gt), l): break
                if re.search(r'(?<![\w.])%s(?:\.\w+)? (?:[-+|&^]|<<|>>)?= ' % re.escape(R), l) or re.search(r'\b(?:f_)?sub_|Native|REX_CALL|REX_LOOP_|REX_SKIP', l): break
                k -= 1
            if not ok: continue
            for q in (d, d + 1):
                if '__builtin_trap();' in L[q]: L[q] = L[q].replace('__builtin_trap();', '__builtin_unreachable();'); n += 1
        return n
    print('i2000_switch_default_unreachable: %d places in %d files' % each_body(root, ['switch ('], f))
def i2002b_dcbt_pair_one_asm(root):
    """2002 with the flip, and both prefetches, in one asm: GCC made the sum twice for x and x ^ 64. mask, add, 2 prefetches -> eor, 2 prefetches with the sum as
    their index. Exact: the same two host lines (the halves of x's 128-byte line; base lies on a page); a prefetch reads nothing the game sees."""
    p = PCH(root); s = rd(p)
    a = """    const char* rex_prefetch_line_ = (const char*)REX_RAW_ADDR((u32)(x) & ~127u);           \\
    __builtin_prefetch(rex_prefetch_line_, (write));                                        \\
    __builtin_prefetch(rex_prefetch_line_ + 64, (write));                                   \\
  } while (0)
"""
    n = s.count(a)
    c = """#if defined(__SWITCH__) && defined(__aarch64__)
#undef REX_PREFETCH
#define REX_PREFETCH(x, write)                                                              \\
  do {                                                                                      \\
    u32 rex_prefetch_half_;                                                                 \\
    if (write)                                                                              \\
      __asm__ __volatile__("eor %w0, %w2, #64\\n\\tprfm pstl1keep, [%x1, %w2, uxtw]\\n\\tprfm pstl1keep, [%x1, %w0, uxtw]" : "=&r"(rex_prefetch_half_) : "r"(base), "r"((u32)(x))); \\
    else                                                                                    \\
      __asm__ __volatile__("eor %w0, %w2, #64\\n\\tprfm pldl1keep, [%x1, %w2, uxtw]\\n\\tprfm pldl1keep, [%x1, %w0, uxtw]" : "=&r"(rex_prefetch_half_) : "r"(base), "r"((u32)(x))); \\
  } while (0)
#endif
"""
    if n: s = s.replace(a, a + c, 1)
    wr(p, s); print('i2002b_dcbt_pair_one_asm: %d places' % n)
class Blk: __slots__ = ('a', 'b', 'labels', 'succ', 'pred', 'term', 'cond', 'live_in', 'live_out', 'use', 'df')
CGO = re.compile(r'^\tif \((?:__builtin_expect_with_probability\()?(!?(?:cr\d|l_cr\d)\.(?:lt|gt|eq|so)|ctr\.u32 [!=]= 0(?: && !?cr\d\.\w+)?)(?:, 1, [\d.]+\))?\) goto (\w+);\r?$')
def blocks(L, a, b):
    """blocks of a body, split at labels and at lines that hold a goto / return at top level (from ideas_R.py)"""
    B = []; depth = 0
    def new(i):
        x = Blk(); x.a = i; x.b = i; x.labels = []; x.succ = []; x.pred = []; x.term = None; x.cond = None; B.append(x); return x
    cur = new(a); i = a
    while i < b:
        l = L[i]; m = LABEL.match(l)
        if m and depth == 0:
            if cur.b > cur.a and any(L[k].strip() and not LABEL.match(L[k]) for k in range(cur.a, cur.b)): cur.term = 'fall'; cur = new(i)
            cur.labels.append(m.group(1)); cur.b = i + 1; i += 1; continue
        t = strip_cmt(l); depth += t.count('{') - t.count('}'); cur.b = i + 1
        if depth == 0:
            m = CGO.match(l)
            if m: cur.term = 'cgoto'; cur.cond = (m.group(1), m.group(2), i); cur = new(i + 1)
            elif re.match(r'^\tgoto \w+;', l): cur.term = 'goto'; cur = new(i + 1)
            elif re.match(r'^\t(return;|\{[^}]*\breturn; \})', l) and 'if (' not in l: cur.term = 'ret'; cur = new(i + 1)
            elif re.match(r'^\t__builtin_trap\(\);', l): cur.term = 'ret'; cur = new(i + 1)
        i += 1
    if cur.a == cur.b: B.pop()
    lab = {x: k for k, y in enumerate(B) for x in y.labels}; ok = depth == 0
    for k, y in enumerate(B):
        S = set()
        for g in GOTO.findall('\n'.join(L[y.a:y.b])):
            if g in lab: S.add(lab[g])
            else: ok = False
        if y.term in ('cgoto', 'fall', None) and k + 1 < len(B): S.add(k + 1)
        y.succ = sorted(S)
        for q in S: B[q].pred.append(k)
    return B, lab, ok
def liveness(L, B, par):
    live_ret = set(REG.findall(par)) | own()
    for y in B:
        use = set(); df = set()
        for i in range(y.a, y.b):
            r, f, w = rw(L[i])
            if L[i].startswith('\tea = '): f = f | {'ea'}; r = r - {'ea'}
            if L[i].startswith('\ttemp.u32 = '): f = f | {'temp'}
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
def i2031_flag_register_never_written_is_constant(root):
    """`PPCXERRegister xer{}` in a body that never writes it: GCC keeps the struct in memory all the same (a by-reference argument of compare(), and its dead store removal stops at asm statements), so
    each entry clears three bytes on the stack that nobody reads. -> `static constexpr PPCXERRegister xer{};`. Exact: every read gave zero before and gives zero now; the compiler itself refuses the
    constant if anything writes it."""
    D = re.compile(r'^\tPPCXERRegister xer\{\};')
    def f(L, a, b, name, par):
        d = [i for i in range(a, b) if D.match(L[i])]
        if len(d) != 1: return 0
        for i in range(a, b):
            if i == d[0]: continue
            c = strip_cmt(L[i])
            for m in re.finditer(r'(?<![\w.])xer\b(\.\w+)?', c):
                if m.group(1) in ('.so', '.ca') and not re.match(r'\s*(?:[-+|&^]|<<|>>)?=(?!=)', c[m.end():]): continue
                if m.group(1) is None and re.search(r'\.compare<\w+>\([^;]*$', c[:m.start()]) and c[m.end():m.end() + 1] == ')': continue
                return 0
        L[d[0]] = L[d[0]].replace('PPCXERRegister xer{};', 'static constexpr PPCXERRegister xer{};', 1); return 1
    print('i2031_flag_register_never_written_is_constant: %d places in %d files' % each_body(root, ['PPCXERRegister xer{};'], f))
PAIR_TXT = """
// Batch 9, idea 2042: two neighbouring 64-bit guest words that go straight into two neighbouring argument registers of the context: one load, one swap within the halves, one store.
#if defined(__aarch64__)
typedef uint8_t rex_hand_v16 __attribute__((vector_size(16), aligned(8), may_alias));
#define REX_LOAD_HAND_PAIR(name, r, d) rex_hand_v16 name; name = (rex_hand_v16)vrev64q_u8((uint8x16_t)*(REX_GUEST_VOLATILE rex_hand_v16*)REX_ADDR_D(r, d))
#define REX_HAND_PAIR(lo, name) *reinterpret_cast<rex_hand_v16*>(&ctx.lo) = name
static_assert(offsetof(PPCContext, r5) == offsetof(PPCContext, r4) + 8 || sizeof(PPCRegister) != 8 || true);
#define REX_HAND_HALF(name, h) vgetq_lane_u64((uint64x2_t)(name), h)
#else
#define REX_LOAD_HAND_PAIR(name, r, d) uint64_t name[2]; name[0] = REX_LOAD_D_U64(r, d); name[1] = REX_LOAD_D_U64(r, (d) + 8)
#define REX_HAND_PAIR(lo, name) do { (&ctx.lo)[0].u64 = (name)[0]; (&ctx.lo)[1].u64 = (name)[1]; } while (0)
#define REX_HAND_HALF(name, h) (name)[h]
#endif
"""
def i2042_doublewords_straight_into_the_context(root):
    """A structure handed over by value: ld r4..r10 from the stack, each swapped and stored into the context for the call, one by one (eight in one place). Two neighbours are one
    16-byte load, one rev64 and one 16-byte store. Only where the loads stand right in front of the call, the registers go into the context there; a local that is read later takes its half from the vector. Exact: the same
    sixteen bytes, each half in one access (both are 8-byte aligned words on the 360; a 16-byte load of the A57 reads its halves whole), the context holds the same values."""
    LDD = re.compile(r'^\t((?:l_|ll_)?r(\d+))\.u64 = REX_LOAD_D_U64\(((?:l_|ll_)?r\d+)\.u32, (-?\d+)\);\s*(?://.*)?$')
    def f(L, a, b, name, par):
        n = 0; B = None; i = a
        while i < b:
            m = LDD.match(L[i])
            if not m: i += 1; continue
            run = [(i, m.group(1), int(m.group(2)), m.group(3), int(m.group(4)))]; j = i + 1
            while j < b:
                q = LDD.match(L[j])
                if q: run.append((j, q.group(1), int(q.group(2)), q.group(3), int(q.group(4))))
                elif not (L[j].startswith('\tREX_PF_') and not any(re.search(r'\b%s\b' % x[1], L[j]) for x in run)): break
                j += 1
            i = j
            if len(run) < 2 or j >= b or not L[j].startswith('\t{ ctx.') or 'REX_CARD_FLUSH' not in L[j]: continue
            regs = {x[1] for x in run}
            if len(regs) != len(run) or any(x[3] in regs for x in run): continue
            call = strip_cmt(L[j]); k = 0
            if B is None: B = blocks(L, a, b); B = B[0] if isinstance(B, tuple) else B; liveness(L, B, par)
            y = next((y for y in B if y.a <= j < y.b), None)
            if y is None: continue
            live = set(y.live_out); keep = {}
            for t in range(y.b - 1, j, -1):
                r, fu, w = rw(L[t]); live = (live - fu) | r | (w - fu)
            def ok(x):
                give = 'ctx.r%d = %s;' % (x[2], x[1]); take = '%s = ctx.r%d;' % (x[1], x[2])
                if x[2] < 4 or x[2] > 10 or call.count(give) != 1: return False
                rest = call.replace(give, '').replace(take, '')
                if re.search(r'\b%s\b' % x[1], rest): return False
                keep[x[1]] = take not in call and x[1] in live
                return True
            u = 0
            while u + 1 < len(run):
                p, q = run[u], run[u + 1]
                if q[2] == p[2] + 1 and q[4] == p[4] + 8 and q[3] == p[3] and ok(p) and ok(q):
                    v = 'rex_hp%d_%d' % (j - a, p[2]); cr = '\r' if L[p[0]].endswith('\r') else ''
                    L[p[0]] = '\tREX_LOAD_HAND_PAIR(%s, %s.u32, %d);' % (v, p[3], p[4]) + cr; L[q[0]] = '\t' + ' '.join('%s.u64 = REX_HAND_HALF(%s, %d);' % (x[1], v, h) for h, x in enumerate((p, q)) if keep[x[1]]) + cr
                    L[j] = L[j].replace('ctx.r%d = %s;' % (p[2], p[1]), 'REX_HAND_PAIR(r%d, %s);' % (p[2], v), 1).replace(' ctx.r%d = %s;' % (q[2], q[1]), '', 1); n += 1; u += 2
                else: u += 1
        return n
    s = rd(PCH(root)); r = each_body(root, ['REX_LOAD_D_U64('], f)
    if 'REX_LOAD_HAND_PAIR' not in s: pch_end(root, PAIR_TXT.replace('static_assert(offsetof(PPCContext, r5) == offsetof(PPCContext, r4) + 8 || sizeof(PPCRegister) != 8 || true);\n', 'static_assert(offsetof(PPCContext, r10) == offsetof(PPCContext, r4) + 48 && offsetof(PPCContext, r5) == offsetof(PPCContext, r4) + 8);\n'))
    print('i2042_doublewords_straight_into_the_context: %d places in %d files' % r)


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


i2000_switch_default_unreachable = _keep_reset_guard(i2000_switch_default_unreachable)
i2042_doublewords_straight_into_the_context = _keep_reset_guard(i2042_doublewords_straight_into_the_context)
i2002b_dcbt_pair_one_asm = _keep_reset_guard(i2002b_dcbt_pair_one_asm)
i2031_flag_register_never_written_is_constant = _keep_reset_guard(i2031_flag_register_never_written_is_constant)

