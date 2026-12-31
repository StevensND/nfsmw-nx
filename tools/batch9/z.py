"""Port 1291 (tools/codegen_batch9.py): i2020b, i2044, i2005b, i2030."""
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
TEXTCMP = r'''
// Batch 9, idea 2005: the 360 compiler's inlined strcmp as one call that keeps every register but the seven it names. x0, x1: the texts (host addresses).
// Out: x0 how many bytes are equal and not zero, x3 the byte of the first text that ends it, x4 that byte minus the other text's. The reads are those of
// RexQuietSkipEqualText (eight at a time, never over a page's end) and there a byte at a time, as the loop's.
#if defined(__SWITCH__) && defined(__aarch64__) && defined(REX_QUIET_CHANGES_)
#define REX_TEXT_COMPARE_QUIET 1
__asm__(
    ".pushsection .text.hot.rex_quiet_compare, \"axG\", %progbits, RexQuietTextCompare, comdat\n.p2align 5\n.weak RexQuietTextCompare\n.hidden RexQuietTextCompare\n"
    ".type RexQuietTextCompare, %function\nRexQuietTextCompare:\n"
    "  mov x2, x0\n"
    "1:\n"
    "  orr w3, w0, w1\n"
    "  and w3, w3, #0xff8\n"
    "  cmp w3, #0xff8\n"
    "  b.eq 5f\n"
    "  ldr x3, [x0]\n"
    "  ldr x4, [x1]\n"
    "  mov x17, #0x0101010101010101\n"
    "  sub x16, x3, x17\n"
    "  bic x16, x16, x3\n"
    "  eor x17, x3, x4\n"
    "  and x16, x16, #0x8080808080808080\n"
    "  orr x16, x16, x17\n"
    "  cbz x16, 4f\n"
    "  rbit x16, x16\n"
    "  clz x16, x16\n"
    "  sub x0, x0, x2\n"
    "  and x17, x16, #56\n"
    "  add x0, x0, x16, lsr #3\n"
    "  lsr x3, x3, x17\n"
    "  lsr x4, x4, x17\n"
    "  and x3, x3, #255\n"
    "  sub x4, x3, w4, uxtb\n"
    "  ret\n"
    "4:\n"
    "  add x0, x0, #8\n"
    "  add x1, x1, #8\n"
    "  b 1b\n"
    "5:\n"
    "  ldrb w3, [x0]\n"
    "  ldrb w4, [x1]\n"
    "  cbz w3, 6f\n"
    "  cmp w3, w4\n"
    "  b.ne 6f\n"
    "  add x0, x0, #1\n"
    "  add x1, x1, #1\n"
    "  b 1b\n"
    "6:\n"
    "  sub x4, x3, x4\n"
    "  sub x0, x0, x2\n"
    "  ret\n"
    ".size RexQuietTextCompare, . - RexQuietTextCompare\n.popsection\n");
#define REX_TEXT_COMPARE(A, B, X, Y)                                                                                      \
  do {                                                                                                                    \
    register const uint8_t* rex_tc0_ __asm__("x0") = rex::ppc::ByteHost(base, (A).u32);                                   \
    register const uint8_t* rex_tc1_ __asm__("x1") = rex::ppc::ByteHost(base, (B).u32);                                   \
    register uint64_t rex_tc3_ __asm__("x3");                                                                             \
    register uint64_t rex_tc4_ __asm__("x4");                                                                             \
    __asm__("bl RexQuietTextCompare" : "+r"(rex_tc0_), "+r"(rex_tc1_), "=r"(rex_tc3_), "=r"(rex_tc4_) : REX_QUIET_READS_(base) : "x2", "x16", "x17", "x30", "cc"); \
    const uint64_t rex_tcn_ = reinterpret_cast<uintptr_t>(rex_tc0_);                                                      \
    (X).u64 = rex_tc3_;                                                                                                   \
    (Y).u64 = rex_tc4_;                                                                                                   \
    (A).s64 += rex_tcn_;                                                                                                  \
    (B).s64 += rex_tcn_;                                                                                                  \
  } while (0)
#else
#define REX_TEXT_COMPARE(A, B, X, Y)                                                                                      \
  do {                                                                                                                    \
    const uint32_t rex_tcn_ = rex::ppc::SkipEqualText(base, (A).u32, (B).u32);                                            \
    (A).s64 += rex_tcn_;                                                                                                  \
    (B).s64 += rex_tcn_;                                                                                                  \
    for (;; (A).s64 += 1, (B).s64 += 1) {                                                                                 \
      (X).u64 = REX_LOAD_U8((A).u32);                                                                                     \
      (Y).u64 = (X).u64 - REX_LOAD_U8((B).u32);                                                                           \
      if ((X).s32 == 0 || (Y).s32 != 0) break;                                                                            \
    }                                                                                                                     \
  } while (0)
#endif
'''
@idea
def i2005_text_compare_without_loop(root):
    """The inlined strcmp loops: REX_SKIP_STRCMP runs over the equal bytes and the loop makes the last turn (two byte loads, subtract, two tests, two
    adds). The skip has both bytes in its registers already: one shared piece of assembly (RexQuietTextCompare) returns the count, the byte and
    the difference, and the loop goes. Exact: the pointers, the two registers and the condition fields get what the loop's last turn gives
    (the exit in the middle keeps cr of the last full turn: 0 == 0 when there was one); reads stay within the pages the loop itself reads,
    bytes near a page's end one at a time and in the loop's order. Only loops of exactly this shape with no other way in."""
    R = r'((?:ctx\.)?(?:l_|ll_)?r\d+)'; C = r'((?:ctx\.)?(?:l_)?cr\d)'
    SK = re.compile(r'^\tREX_SKIP_STRCMP\(%s, %s, %s\);[ \t]*(?://.*)?\r?$' % (R, R, C))
    def f(L, a, b, name, par):
        n = 0
        for i in range(a, b):
            m = SK.match(L[i])
            if not m: continue
            A, B, CW = m.groups(); m = LABEL.match(L[i + 1])
            if not m: continue
            lab = m.group(1)
            if sum(1 for l in L[a:b] for g in GOTO.findall(l) if g == lab) != 1: continue
            q = [k for k in range(i + 2, min(i + 24, b)) if L[k].strip() and not L[k].startswith('\ts.Hit(') and not L[k].startswith('\t//')]
            T = [strip_cmt(L[k]).strip() for k in q]; e = lambda r: re.escape(r)
            if not T or not re.match(r'REX_LOOP_BARRIER(?:_W)?\(\);$', T[0]): continue   # (nothing behind it: the line goes)
            x = y = None; cz = None; out = None; incA = incB = 0; sub = 0; ok = True; back = None; stage = 0
            for k, t in zip(q[1:], T[1:]):
                z = re.match(r'%s\.u64 = REX_LOAD_(?:D_)?U8\(%s\.u32(?:, 0)?\);$' % (R, R), t)
                if z and stage == 0 and z.group(2) == A and x is None: x = z.group(1); continue
                if z and stage == 0 and z.group(2) == B and y is None: y = z.group(1); continue
                if x and y and stage == 0:
                    z = re.match(r'%s\.compare<int32_t>\(%s\.s32, 0, xer\);$' % (C, e(x)), t)
                    if z and cz is None: cz = z.group(1); continue
                    if t == '%s.u64 = %s.u64 - %s.u64;' % (y, x, y): sub = 1; continue
                    z = re.match(r'if \((?:__builtin_expect_with_probability\()?%s\.eq(?:, 1, [\d.]+\))?\) goto (\w+);$' % C, t)
                    if z and z.group(1) == cz and sub: out = z.group(2); stage = 1; continue
                if stage == 1:
                    if t == '%s.s64 = %s.s64 + 1;' % (A, A): incA += 1; continue
                    if t == '%s.s64 = %s.s64 + 1;' % (B, B): incB += 1; continue
                    if t == '%s.compare<int32_t>(%s.s32, 0, xer);' % (CW, y): stage = 2; continue
                if stage == 2 and re.match(r'if \((?:__builtin_expect_with_probability\()?%s\.eq(?:, 1, [\d.]+\))?\) goto %s;$' % (e(CW), lab), t): back = k; break
                ok = False; break
            if not ok or back is None or incA != 1 or incB != 1 or len({A, B, x, y}) != 4: continue
            ind = '\t'
            L[i] = ind + ('{ const u32 rex_tca_ = %s.u32; REX_TEXT_COMPARE(%s, %s, %s, %s); if (%s.u32 != rex_tca_) %s.compare<int32_t>(0, 0, xer); }' % (A, A, B, x, y, A, CW) if CW != cz else 'REX_TEXT_COMPARE(%s, %s, %s, %s);' % (A, B, x, y))
            for k, t in zip(q, T):
                if k > back: break
                if t.startswith('REX_LOOP_BARRIER') or 'REX_LOAD_' in t or t == '%s.u64 = %s.u64 - %s.u64;' % (y, x, y) or k == back: L[k] = '\t;'
            n += 1
        return n
    n, nf = each_body(root, ['REX_SKIP_STRCMP'], f)
    if n: pch_end(root, TEXTCMP)
    print('i2005_text_compare_without_loop: %d places in %d files' % (n, nf))
def fresh(L, a, b, stem):
    """a name no line of the body uses"""
    T = '\n'.join(L[a:b]); k = 1
    while '%s%d' % (stem, k) in T: k += 1
    return '%s%d' % (stem, k)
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
GR = r'(?:ctx\.)?(?:l_|ll_)?r\d+'
class Loop: pass
def counted_loop(L, i, b):
    """The loop whose label stands on line i and whose body is one straight run of loads, stores, steps of registers by constants and a counter that
    goes down by one to zero. None, or: .end (the line behind the jump back), .count (the counter), .step {register: (bytes a turn, how it is written)},
    .loads [(register, bits, address)], .stores [(value register or load index, bits, address, vector?)], .cards, .eq (condition field set last), .ca.
    An address is (the registers it adds up, the constant), the registers' values those at the turn's start."""
    m = LABEL.match(L[i]); lab = m.group(1); q = Loop(); q.label = lab; q.loads = []; q.stores = []; q.cards = []; q.eq = None; q.ca = False; q.count = None; q.cmp = None
    off = {}; how = {}; val = {}; ea = None; T = 0; dead = set()   # off: what was added to a register this turn; val: register -> load index
    def adr(regs, k):
        for r in regs:
            if r in val: return None
        return (tuple(sorted(regs)), k + sum(off.get(r, 0) for r in regs))
    def parse(e):
        e = e.strip()
        if e == 'ea': return ea
        z = re.match(r'^(?:REX_SD\()?(%s)\.u32\)?$' % GR, e)
        if z: return adr([z.group(1)], 0)
        z = re.match(r'^(-?\d+) \+ (%s)\.u32$' % GR, e)
        if z: return adr([z.group(2)], int(z.group(1)))
        z = re.match(r'^(%s)\.u32 \+ (-?\d+)$' % GR, e)
        if z: return adr([z.group(1)], int(z.group(2)))
        z = re.match(r'^(%s)\.u32 \+ (%s)\.u32$' % (GR, GR), e)
        if z and z.group(1) != z.group(2): return adr([z.group(1), z.group(2)], 0)
        return None
    for j in range(i + 1, min(i + 40, b)):
        t = strip_cmt(L[j]).strip()
        if not t or t.startswith(('s.Hit(', '//')) or t == 'if (s.Stopped()) return;' or re.match(r'REX_LOOP_BARRIER(?:_W)?\(\);$', t): continue
        z = re.match(r'if \((.*)\) goto %s;$' % re.escape(lab), t)
        if z:
            if q.count is None or not q.stores: return None
            if q.count == 'ctr': 
                if z.group(1) != 'ctr.u32 != 0': return None
            elif not (q.eq and z.group(1) == '!%s.eq' % q.eq): return None
            q.end = j + 1; q.step = {r: (off[r], how[r]) for r in off if r != q.count}; q.back = j; return q
        if t == '--ctr.u64;':
            if q.count: return None
            q.count = 'ctr'; continue
        z = re.match(r'(%s)\.s64 = (%s)\.s64 \+ (-?\d+);$' % (GR, GR), t)
        if z:
            r = z.group(1)
            if r != z.group(2) or r in val or how.get(r, 's64') != 's64': return None
            off[r] = off.get(r, 0) + int(z.group(3)); how[r] = 's64'; continue
        z = re.match(r'(%s)\.u32 = ea;$' % GR, t)
        if z:
            r = z.group(1)
            if ea is None or ea[0] != (r,) or r in val or how.get(r, 'u32') != 'u32': return None
            off[r] = ea[1]; how[r] = 'u32'; continue
        z = re.match(r'ea = ([^&]*);$', t)
        if z:
            ea = parse(z.group(1))
            if ea is None: return None
            continue
        z = re.match(r'(%s)\.u64 = REX_LOAD_(?:D_)?U(8|16|32|64)\((.*)\);$' % GR, t)
        if z:
            e = z.group(3); m2 = re.match(r'^(.*), (-?\d+)$', e)
            x = parse(m2.group(1)) if m2 else parse(e)
            if x is None or z.group(1) in off: return None
            if m2: x = (x[0], x[1] + int(m2.group(2)))
            q.loads.append((z.group(1), int(z.group(2)), x)); val[z.group(1)] = len(q.loads) - 1; continue
        z = re.match(r'BANJO_HOT_STORE_(D_)?U(8|16|32|64)(_C)?\((.*), (%s)\.u(8|16|32|64)\);$' % GR, t)
        if z:
            e = z.group(4); k = 0
            if z.group(1):
                m2 = re.match(r'^(.*), (-?\d+)$', e)
                if not m2: return None
                e = m2.group(1); k = int(m2.group(2))
            x = parse(e); v = z.group(5)
            if x is None or z.group(2) != z.group(6) or v in off: return None
            q.stores.append((val[v] if v in val else v, int(z.group(2)), (x[0], x[1] + k), z.group(3) is not None)); q.first = e; continue
        z = re.match(r'REX_CARD\(\(u32\)\((%s)\.u32\) \+ \(u32\)\((-?\d+)\)\);$' % GR, t)
        if z: q.cards.append(1); continue
        z = re.match(r'xer\.ca = (%s)\.u32 > 0;$' % GR, t)
        if z: q.ca = z.group(1); continue
        z = re.match(r'((?:l_)?cr\d)\.compare<u?int32_t>\((%s)\.[us]32, 0, xer\);$' % GR, t)
        if z:
            if q.count or off.get(z.group(2)) != -1: return None
            q.eq = z.group(1); q.count = z.group(2); continue
        return None
    return None
def bulk_site(L, a, b, par, i, q, make):
    """puts make(q) in the loop's place: in front of the label when the loop is only entered from above, else behind it"""
    B, lab, ok = blocks(L, a, b)
    if not ok or q.label not in lab: return 0
    k = lab[q.label]; y = B[k]
    if y.cond is None or y.cond[1] != q.label: return 0
    liveness(L, B, par); after = set()
    for s in y.succ:
        if s != k: after |= B[s].live_in
    if q.back + 1 < b and k + 1 >= len(B): return 0
    if 'ea' in after: return 0
    q.kept = [r in after or r.startswith('ctx.') for r, bits, x in q.loads]
    if q.ca and q.ca != q.count: return 0
    txt = make(q)
    if txt is None: return 0
    c = q.count;
    v = fresh(L, a, b, 'rex_bn'); txt = txt.replace('rex_bn_', v); out = []
    for r, (st, how) in sorted(q.step.items()):
        if st == 0: continue
        out.append('%s.s64 += int64_t(%d) * int64_t(%s);' % (r, st, v) if how == 's64' else '%s.u32 += uint32_t(%d) * uint32_t(%s);' % (r, st, v))
    out.append('%s.u64 -= %s;' % (c, v))
    if q.ca: out.append('xer.ca = 1;')
    if q.eq: out.append('%s.compare<uint32_t>(0u, 0u, xer);' % q.eq)
    hits = [l for l in L[i + 1:q.end] if l.startswith('\ts.Hit(')]
    do = '\t%s = uint64_t(uint32_t(%s.u32 - 1u)) + 1u; %s' % (v, c, txt); then = '\t' + ' '.join(out)
    L[i:q.end] = [L[i], do, then] + hits   # behind the label, which keeps every way in right (the predictor counts it at each turn of the old loop: too dear, not too cheap)
    L.insert(a, '\t[[maybe_unused]] uint64_t %s;' % v)
    return 1
BULK_TXT = r'''
// Batch 9, ideas 2020 to 2029: a loop that fills or copies, made in one go by a shared piece of assembly.
#if defined(__SWITCH__) && defined(__aarch64__) && defined(REX_QUIET_CARDS)
#define REX_BULK_ON 1
#define REX_BULK_BEGIN_(n) ".pushsection .text.hot.rex_bulk." n ", \"axG\", %progbits, " n ", comdat\n.p2align 5\n.weak " n "\n.hidden " n "\n.type " n ", %function\n" n ":\n"
#define REX_BULK_END_(n) ".size " n ", . - " n "\n.popsection\n"
// The store cards of the pages from x3 to x4 (host addresses, x4 behind the last byte), each looked at after the last store.
#define REX_BULK_CARDS_ \
  "  adrp x16, rex_quiet_base\n" \
  "  ldr x16, [x16, #:lo12:rex_quiet_base]\n" \
  "  sub x4, x4, #1\n" \
  "  sub x3, x3, x16\n" \
  "  sub x4, x4, x16\n" \
  "  lsr x4, x4, #12\n" \
  "20:\n" \
  "  lsr x2, x3, #12\n" \
  "  ldrb w17, [x16, x2]\n" \
  "  cbnz w17, 22f\n" \
  "21:\n" \
  "  add x3, x3, #4096\n" \
  "  cmp x2, x4\n" \
  "  b.lo 20b\n" \
  "  ret\n" \
  "22:\n" \
  "  adr x17, 23f\n" \
  "  b RexQuietCardMark_w3\n" \
  "23:\n" \
  "  adrp x16, rex_quiet_base\n" \
  "  ldr x16, [x16, #:lo12:rex_quiet_base]\n" \
  "  b 21b\n"
// x0: where, x1: bytes (not 0), x2: eight bytes of the pattern.
__asm__(REX_BULK_BEGIN_("RexBulkFill")
    "  mov x3, x0\n"
    "  add x4, x0, x1\n"
    "  subs x1, x1, #64\n"
    "  b.lo 2f\n"
    "1:\n"
    "  stp x2, x2, [x0]\n"
    "  stp x2, x2, [x0, #16]\n"
    "  stp x2, x2, [x0, #32]\n"
    "  stp x2, x2, [x0, #48]\n"
    "  add x0, x0, #64\n"
    "  subs x1, x1, #64\n"
    "  b.hs 1b\n"
    "2:\n"
    "  tbz w1, #5, 3f\n"
    "  stp x2, x2, [x0]\n"
    "  stp x2, x2, [x0, #16]\n"
    "  add x0, x0, #32\n"
    "3:\n"
    "  tbz w1, #4, 4f\n"
    "  stp x2, x2, [x0], #16\n"
    "4:\n"
    "  tbz w1, #3, 5f\n"
    "  str x2, [x0], #8\n"
    "5:\n"
    "  tbz w1, #2, 6f\n"
    "  str w2, [x0], #4\n"
    "6:\n"
    "  tst w1, #3\n"
    "  b.eq 8f\n"
    "  tbz w1, #1, 7f\n"
    "  strh w2, [x0], #2\n"
    "7:\n"
    "  tbz w1, #0, 8f\n"
    "  strb w2, [x0]\n"
    "8:\n"
    REX_BULK_CARDS_ REX_BULK_END_("RexBulkFill"));
#define REX_BULK_ALL_ "+m"(*reinterpret_cast<uint8_t(*)[]>(base))
#define REX_BULK_FILL(ea, bytes, pattern)                                                              \
  do {                                                                                                 \
    register uint8_t* rex_b0_ __asm__("x0") = reinterpret_cast<uint8_t*>(REX_RAW_ADDR((u32)(ea)));     \
    register uint64_t rex_b1_ __asm__("x1") = (bytes);                                                 \
    register uint64_t rex_b2_ __asm__("x2") = (pattern);                                               \
    __asm__("bl RexBulkFill" : "+r"(rex_b0_), "+r"(rex_b1_), "+r"(rex_b2_), REX_BULK_ALL_ : : "x3", "x4", "x16", "x17", "x30", "cc"); \
  } while (0)
#else
#define REX_BULK_FILL(ea, bytes, pattern)                                                              \
  do {                                                                                                 \
    const uint64_t rex_bp_ = (pattern), rex_bb_ = (bytes);                                             \
    for (uint64_t rex_bi_ = 0; rex_bi_ < rex_bb_; ++rex_bi_)                                           \
      REX_RAW_ADDR((u32)(ea))[rex_bi_] = uint8_t(rex_bp_ >> (8 * (rex_bi_ & 7)));                      \
    for (uint64_t rex_bg_ = (u32)(ea) >> 12; rex_bg_ <= ((u32)(ea) + rex_bb_ - 1) >> 12; ++rex_bg_) REX_CARD(rex_bg_ << 12); \
  } while (0)
#endif
[[gnu::always_inline]] static inline uint64_t RexBulkPattern8(uint8_t v) { return v * 0x0101010101010101ull; }
[[gnu::always_inline]] static inline uint64_t RexBulkPattern16(uint16_t v) { return __builtin_bswap16(v) * 0x0001000100010001ull; }
[[gnu::always_inline]] static inline uint64_t RexBulkPattern32(uint32_t v) { const uint64_t r = __builtin_bswap32(v); return r | r << 32; }
[[gnu::always_inline]] static inline uint64_t RexBulkPattern64(uint64_t v) { return __builtin_bswap64(v); }
'''
def bulk_text(root):
    if 'Batch 9, ideas 2020' not in rd(PCH(root)): pch_end(root, BULK_TXT)
def adr_text(x): return ' + '.join(['%s.u32' % r for r in x[0]] + (['(u32)(%d)' % x[1]] if x[1] else []))
def step_of(q, x): return sum(q.step.get(r, (0,))[0] for r in x[0])
def bulk_rule(root, name, make, need):
    def f(L, a, b, nm, par):
        n = 0; i = a
        while i < b:
            if L[i].startswith('loc_'):
                q = counted_loop(L, i, b)
                if q:
                    before = len(L); k = bulk_site(L, a, b, par, i, q, make); n += k; b += len(L) - before
            i += 1
        return n
    n, nf = each_body(root, need, f)
    if n: bulk_text(root)
    print('%s: %d places in %d files' % (name, n, nf))
def fill_make(q):
    if q.loads or not q.stores: return None
    v, bits, x, c = q.stores[0]; E = bits // 8
    if any(isinstance(s[0], int) or s[0] != v or s[1] != bits or s[2][0] != x[0] for s in q.stores) or v == q.count or v in q.step: return None        # (v in step: `*p = (char)p; p++`, every turn another value)
    o = sorted(s[2][1] for s in q.stores); st = step_of(q, x)
    if o != [o[0] + E * k for k in range(len(o))] or st != E * len(o) or q.count in x[0]: return None
    return 'REX_BULK_FILL(%s, uint64_t(%d) * rex_bn_, RexBulkPattern%d(%s.u%d));' % (adr_text((x[0], o[0])), st, bits, v, bits)
@idea
def i2020_fill_loop_in_one_go(root):
    """A loop that writes the same register's value to each place of a row (`stw r, 0(p); p += 4; bdnz`, also stb, sth, std, stwu, or a few of them side by side) and nothing
    else: one call of a shared piece of assembly that stores sixteen bytes at a time and looks at each page's store card once, behind the last store. The pointer, the counter
    and the flags get the values the loop leaves. Exact: the same bytes; the value is in a register, so no store can change it; stores of a loop have no order another thread
    could rely on (no sync stands between them), a word is never written in halves (the 16-byte stores split at 16-byte lines only); a counter of 0 means 2^32 turns in both."""
    bulk_rule(root, 'i2020_fill_loop_in_one_go', fill_make, ('goto',))
TRAP_TXT = r'''
// Batch 9, idea 2030: a trap that only writes a line to the log (types 0 and 22: a division by zero nobody handles), called so that no register of the code around it changes.
// The type is in the entry's name, not in x16: a far branch's veneer changes x16 (port 1541).
#if defined(__SWITCH__) && defined(__aarch64__)
extern "C" [[gnu::used, gnu::cold, gnu::noinline]] inline void RexTrapSaid(PPCContext* c, u8* base, uint32_t type) { ppc_trap(*c, base, (u16)type); }
__asm__(".pushsection .text.unlikely.RexQuietTrap, \"axG\", %progbits, RexQuietTrap, comdat\n.p2align 4\n.weak RexQuietTrap\n.hidden RexQuietTrap\n.type RexQuietTrap, %function\n"
    ".irp n, 0, 22\n.weak RexQuietTrap_\\n\n.hidden RexQuietTrap_\\n\n.type RexQuietTrap_\\n, %function\nRexQuietTrap_\\n:\n  mov w16, #\\n\n  b RexQuietTrap\n.endr\n"
    "RexQuietTrap:\n"
    "  stp x29, x30, [sp, #-176]!\n"
    "  mov x29, sp\n"
    "  stp x0, x1, [sp, #16]\n"
    "  stp x2, x3, [sp, #32]\n"
    "  stp x4, x5, [sp, #48]\n"
    "  stp x6, x7, [sp, #64]\n"
    "  stp x8, x9, [sp, #80]\n"
    "  stp x10, x11, [sp, #96]\n"
    "  stp x12, x13, [sp, #112]\n"
    "  stp x14, x15, [sp, #128]\n"
    "  stp x17, x18, [sp, #144]\n"
    "  sub sp, sp, #512\n"
    "  stp q0, q1, [sp, #0]\n"
    "  stp q2, q3, [sp, #32]\n"
    "  stp q4, q5, [sp, #64]\n"
    "  stp q6, q7, [sp, #96]\n"
    "  stp q8, q9, [sp, #128]\n"
    "  stp q10, q11, [sp, #160]\n"
    "  stp q12, q13, [sp, #192]\n"
    "  stp q14, q15, [sp, #224]\n"
    "  stp q16, q17, [sp, #256]\n"
    "  stp q18, q19, [sp, #288]\n"
    "  stp q20, q21, [sp, #320]\n"
    "  stp q22, q23, [sp, #352]\n"
    "  stp q24, q25, [sp, #384]\n"
    "  stp q26, q27, [sp, #416]\n"
    "  stp q28, q29, [sp, #448]\n"
    "  stp q30, q31, [sp, #480]\n"
    "  mov x0, x27\n"
    "  adrp x1, rex_quiet_base\n"
    "  ldr x1, [x1, #:lo12:rex_quiet_base]\n"
    "  mov w2, w16\n"
    "  bl RexTrapSaid\n"
    "  ldp q0, q1, [sp, #0]\n"
    "  ldp q2, q3, [sp, #32]\n"
    "  ldp q4, q5, [sp, #64]\n"
    "  ldp q6, q7, [sp, #96]\n"
    "  ldp q8, q9, [sp, #128]\n"
    "  ldp q10, q11, [sp, #160]\n"
    "  ldp q12, q13, [sp, #192]\n"
    "  ldp q14, q15, [sp, #224]\n"
    "  ldp q16, q17, [sp, #256]\n"
    "  ldp q18, q19, [sp, #288]\n"
    "  ldp q20, q21, [sp, #320]\n"
    "  ldp q22, q23, [sp, #352]\n"
    "  ldp q24, q25, [sp, #384]\n"
    "  ldp q26, q27, [sp, #416]\n"
    "  ldp q28, q29, [sp, #448]\n"
    "  ldp q30, q31, [sp, #480]\n"
    "  add sp, sp, #512\n"
    "  ldp x0, x1, [sp, #16]\n"
    "  ldp x2, x3, [sp, #32]\n"
    "  ldp x4, x5, [sp, #48]\n"
    "  ldp x6, x7, [sp, #64]\n"
    "  ldp x8, x9, [sp, #80]\n"
    "  ldp x10, x11, [sp, #96]\n"
    "  ldp x12, x13, [sp, #112]\n"
    "  ldp x14, x15, [sp, #128]\n"
    "  ldp x17, x18, [sp, #144]\n"
    "  ldp x29, x30, [sp], #176\n"
    "  br x17\n"
    ".size RexQuietTrap, . - RexQuietTrap\n.popsection\n");
#define REX_TRAP_SAID(type) __asm__ __volatile__("adr x17, 1f\n\tb RexQuietTrap_%c0\n1:" : : "i"(type) : "x16", "x17", "cc")
#else
#define REX_TRAP_SAID(type) ppc_trap(ctx, base, type)
#endif
'''
@idea
def i2030_trap_arm_leaves_registers(root):
    """The trap behind an integer division (`twllei r, 0`): its arm stored registers into the context and called ppc_trap, a call that made the compiler keep every value of the code around it in saved registers.
    For the types 0 and 22 ppc_trap writes one line to the log, reads nothing of the context and returns: the arm is now [[unlikely]] and goes through one shared piece of cold assembly that saves and restores all
    registers a call may change. Exact: the same line in the log; the context fields the arm wrote are read by nobody (the way around the arm does not write them either, so nothing behind it may rely on them)."""
    P = re.compile(r'^(\tif \(REX_NX_TRAPS_ON && \([^{}]*\)\)) \{ if \(s\.Open\(\)\) return; (?:ctx\.\w+ = \w+; )*REX_CARD_FLUSH\(\); ppc_trap\(ctx, base, (0|22)\); \}', re.M)
    n = nf = 0
    for p in HOT(root):
        s = rd(p)
        if 'ppc_trap(' not in s: continue
        t, k = P.subn(r'\1 [[unlikely]] { REX_TRAP_SAID(\2); }', s)
        if k: wr(p, t); n += k; nf += 1
    if n: pch_end(root, TRAP_TXT)
    print('i2030_trap_arm_leaves_registers: %d places in %d files' % (n, nf))
@idea
def i2005b_text_compare_shorter_helper(root):
    """2005 with its shared routine trimmed for the way nearly all compares take (the texts part within the first eight bytes): the start is remembered only on the long way, the count is one shift.
    22 instructions for 24 (the skip routine the plain copies call: 17). Exact: see 2005; the same reads in the same order."""
    IDEAS['i2005_text_compare_without_loop'](root)
    p = PCH(root); s = rd(p)
    if 'RexQuietTextCompare:' not in s: return  # (this process' part of the files has no such compare)
    a = s.index('RexQuietTextCompare:\\n"') + len('RexQuietTextCompare:\\n"'); b = s.index('    ".size RexQuietTextCompare', a)
    N = """
  orr w3, w0, w1
  mov x17, #0x0101010101010101
  and w3, w3, #0xff8
  cmp w3, #0xff8
  b.eq 5f
  ldr x3, [x0]
  ldr x4, [x1]
  sub x16, x3, x17
  bic x16, x16, x3
  eor x17, x3, x4
  and x16, x16, #0x8080808080808080
  orr x16, x16, x17
  cbz x16, 4f
  rbit x16, x16
  clz x16, x16
  lsr x0, x16, #3
  and x16, x16, #56
  lsr x3, x3, x16
  lsr x4, x4, x16
  and x3, x3, #255
  sub x4, x3, w4, uxtb
  ret
4:
  mov x2, x0
  add x0, x0, #8
  add x1, x1, #8
  b 1f
5:
  mov x2, x0
1:
  orr w3, w0, w1
  and w3, w3, #0xff8
  cmp w3, #0xff8
  b.eq 7f
  ldr x3, [x0]
  ldr x4, [x1]
  mov x17, #0x0101010101010101
  sub x16, x3, x17
  bic x16, x16, x3
  eor x17, x3, x4
  and x16, x16, #0x8080808080808080
  orr x16, x16, x17
  cbnz x16, 8f
  add x0, x0, #8
  add x1, x1, #8
  b 1b
8:
  rbit x16, x16
  clz x16, x16
  sub x0, x0, x2
  add x0, x0, x16, lsr #3
  and x16, x16, #56
  lsr x3, x3, x16
  lsr x4, x4, x16
  and x3, x3, #255
  sub x4, x3, w4, uxtb
  ret
7:
  ldrb w3, [x0]
  ldrb w4, [x1]
  cbz w3, 6f
  cmp w3, w4
  b.ne 6f
  add x0, x0, #1
  add x1, x1, #1
  b 1b
6:
  sub x4, x3, x4
  sub x0, x0, x2
  ret
"""
    wr(p, s[:a] + '\n' + ''.join('    "%s\\n"\n' % l for l in N.strip('\n').split('\n')) + s[b:])
    print('i2005b_text_compare_shorter_helper: the routine')
_CARDS_B = """
  adrp x16, rex_quiet_base
  ldr x16, [x16, #:lo12:rex_quiet_base]
  sub x4, x4, #1
  sub x3, x3, x16
  sub x4, x4, x16
  lsr x4, x4, #12
20:
  lsr x2, x3, #12
  ldrb w17, [x16, x2]
  cmp x2, x4
  ccmp w17, #0, #0, hs
  b.ne 22f
  ret
22:
  cbz w17, 21f
  adr x17, 23f
  b RexQuietCardMark_w3
23:
  adrp x16, rex_quiet_base
  ldr x16, [x16, #:lo12:rex_quiet_base]
21:
  add x3, x3, #4096
  cmp x2, x4
  b.lo 20b
  ret
"""
@idea
def i2020b_fill_shorter_helper(root):
    """2020 with its shared routine trimmed: the usual fill lies on one page whose card is not set, and one compare with a conditional compare says both (`last page and card clear`: return); values of
    four bytes and more have a routine without the tests for a halfword and a byte left over. Exact: see 2020; every byte is still stored once, the cards looked at after the last store."""
    IDEAS['i2020_fill_loop_in_one_go'](root)
    p = PCH(root); s = rd(p)
    if 'define REX_BULK_CARDS_ ' not in s: return
    a = s.index('#define REX_BULK_CARDS_ '); b = s.index('// x0: where, x1: bytes (not 0)', a)
    s = s[:a] + '#define REX_BULK_CARDS_ \\\n' + ' \\\n'.join('  "%s\\n"' % l for l in _CARDS_B.strip('\n').split('\n')) + '\n' + s[b:]
    a = s.index('__asm__(REX_BULK_BEGIN_("RexBulkFill")'); b = s.index('REX_BULK_END_("RexBulkFill"));', a) + len('REX_BULK_END_("RexBulkFill"));'); r = s[a:b]
    x = r.index('    "6:\\n"'); y = r.index('    "8:\\n"')
    w = (r[:x] + '    "6:\\n"\n' + r[y:].split('\n', 1)[1]).replace('"RexBulkFill"', '"RexBulkFillWords"')
    s = s[:b] + '\n// The same for values of four bytes and more.\n' + w + s[b:]
    m = re.search(r'#define REX_BULK_FILL\(ea, bytes, pattern\) .*?while \(0\)\n', s, re.S)
    s = s[:m.end()] + m.group(0).replace('REX_BULK_FILL(', 'REX_BULK_FILL_WORDS(').replace('bl RexBulkFill"', 'bl RexBulkFillWords"') + s[m.end():]
    e = s.index('#else\n#define REX_BULK_FILL('); s = s[:e] + '#else\n#define REX_BULK_FILL_WORDS REX_BULK_FILL\n' + s[e + 6:]; wr(p, s); n = 0
    for q in HOT(root):
        t = rd(q)
        if 'REX_BULK_FILL(' not in t: continue
        t, k = re.subn(r'REX_BULK_FILL\((?=[^;]*?, uint64_t\((?:4|8|16)\) \*)', 'REX_BULK_FILL_WORDS(', t); n += k
        if k: wr(q, t)
    print('i2020b_fill_shorter_helper: %d places with values of four bytes and more' % n)
@idea
def i2044_compare_stands_at_its_branch(root):
    """The 360's compiler compares early and branches late (its branches want the flags ready). Where a store with its card test, or any other test, stands in between, the machine block is split there and
    GCC carries a copy of the compared register to the branch: `sub x0, x0, #1; mov w15, w0; ... cbnz w0, card; ... cbnz w15` (n_82220388.h loc_824C0110). -> the integer compare stands right in front
    of the branch that reads it. (Agent R's 1177 moves a loop's steps and compares to its end; this is every compare in a straight line.) Exact: the compare only sets a flag register that is a
    local of the body; it is moved over statements that neither name that register nor write what it compares, nor xer.so; no guest access moves, and a way out in between does not hand the flags back."""
    CMP = re.compile(r'^\t(cr\d)\.compare<\w+>\(((?:l_|ll_)?r\d+)\.\w+, (?:((?:l_|ll_)?r\d+)\.\w+|-?\d+), xer\);\s*(?://.*)?$')
    def f(L, a, b, name, par):
        body = '\n'.join(L[a:b]); n = 0
        for i in range(a, b):
            m = CMP.match(L[i].rstrip('\r'))
            if not m: continue
            cr = m.group(1)
            if not re.search(r'^\tPPCCRRegister %s\{\};' % cr, body, re.M): continue
            regs = {m.group(2), m.group(3)} - {None}; split = 0; depth = 0
            for j in range(i + 1, min(b, i + 60)):
                l = strip_cmt(L[j].rstrip('\r'))
                if re.search(r'\b%s\b' % cr, l):
                    if split and depth == 0 and re.match(r'^\tif \([^{}]*\) goto loc_[0-9A-F]{8};\s*$', l):
                        x = L[i]; L[i:j] = L[i + 1:j] + [x]; n += 1
                    break
                if LABEL.match(l) or 'goto ' in l or 'xer.so' in l or l.startswith('#') or '__asm__' in l: break
                r, fu, w = rw(L[j])
                if regs & (set(w) | set(fu)): break
                depth += l.count('{') - l.count('}')
                if depth < 0: break
                if re.search(r'STORE|REX_CARD|Stopped|\bif\b|\? ', l): split = 1
        return n
    print('i2044_compare_stands_at_its_branch: %d places in %d files' % each_body(root, ['.compare<'], f))
IDEAS['i2005_text_compare_without_loop'] = i2005_text_compare_without_loop
IDEAS['i2020_fill_loop_in_one_go'] = i2020_fill_loop_in_one_go
