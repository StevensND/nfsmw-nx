"""Port 1291 (tools/codegen_batch9.py): i2302b, i2311b."""
import re, os, glob, collections, sys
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
def _guarded(s, at):
    """Would tools/reset_guard.py take the loop that begins at `at`? It then skips every round but the last, which is more than any rule here can save (console, 27 December 2026: the main thread -1.94 %)."""
    if os.environ.get('RENUT_RESET_GUARD') == '0': return False
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    try: import reset_guard as rg
    except ImportError: return False
    finally: sys.path.pop(0)
    L = s[at:at + 12000].replace('\r', '').split('\n')
    if L[0] != rg.HEAD: return False
    j = next((k for k in range(len(L)) if L[k] == '\t}' and re.search(r'\bgoto loc_', L[k - 1])), None)
    if j is None: return False
    try: rg.plan(L, 0, j + 1)
    except rg.No: return False
    return True
def i2302b_silent_loop_eight_turns(root):
    """2302 with eight turns in one. The entries of the eight turns and those the prefetch rule asks for further on are words of one list: when all of them lie on one page (one question, the one REX_PF_ARRAY
    asks at every turn), they are read from one host pointer, two words an instruction, each once (the first two of the prefetch rule are the last two of the eight). The limit is made in front (`list count - 8`,
    held at INT32_MIN), and again behind the old loop. Not on one page, or something changes: the old loop for these turns.
    Exact: as 2302. The words read beyond the eight are on the page of the first; the old loop read them for its prefetches."""
    n = 0; q = 0
    head = re.compile(r'\t\{  // game-code idea 272[^\n]*\n((?:\tu32 rex_keep_\d+ = [^\n]*\n)+)(loc_[0-9A-F]{8}):\r?\n')
    for p in HOT(root):
        s = rd(p)
        if 'game-code idea 272' not in s: continue
        out = []; at = 0; k0 = n
        for m in head.finditer(s):
            if _guarded(s, m.start()): continue
            lab = m.group(2); e = re.search(r'\n\tif \((cr\d|l_cr\d)\.lt\) goto %s;\r?\n\t\}\r?\n' % lab, s[m.end():m.end() + 6000])
            if not e: continue
            body = s[m.end():m.end() + e.start() + 1].split('\n'); body = [l.rstrip('\r') for l in body if l.strip()]
            if any(LABEL.match(l) or 'goto ' in l or 'ctx' in l or 'f_sub_' in l or 'return' in l and 's.Stopped()' not in l for l in body): continue
            # the changed test and its arm
            i = next((k for k, l in enumerate(body) if l.startswith('\tif (__builtin_expect((REX_CHANGED_')), None)
            if i is None: continue
            j = next((k for k in range(i + 1, len(body)) if body[k] == '\t}'), None); c = re.match(r'\tif \(__builtin_expect\((\(.*\)|REX_CHANGED_\w+\(.*\)) != 0, 0\)\) \{$', body[i])
            if j is None or not c or sum(l.startswith('\tif (') for l in body) != 1: continue
            A = [l for l in body[:i] if not re.match(r'\t(s\.Hit\(|REX_LOOP_BARRIER)', l)]; C = body[j + 1:]
            if any('STORE' in l or 'REX_CARD' in l for l in A + C): continue
            cmp_ = re.match(r'\t%s\.compare<(u?int32_t)>\((\w+)\.[su]32, (\w+)\.[su]32, xer\);$' % e.group(1), C[-1]) if C else None
            if not cmp_: continue
            C = C[:-1]; W = set(); step = {}; ok = True; seen = set(); lim = None
            for l in A + C:
                st = re.match(r'\t(\w+)\.s64 = \1\.s64 \+ (-?\d+);$', l); r, f, w = rw(l)
                if st and st.group(1) not in seen and st.group(1) not in step: step[st.group(1)] = int(st.group(2)); W.add(st.group(1)); continue
                if re.match(r'\tREX_PF_ARRAY\(', l): r = set(REG.findall(l)); f = w = set()
                if any(x in w and x not in f for x in w): ok = False
                for x in r:
                    if x not in seen and x not in step: step.setdefault('?' + x, 0)      # read before it is written: must not be written at all, or be a step made later
                for x in w:
                    if x in step: ok = False
                    seen.add(x); W.add(x)
                g = re.match(r'\t(\w+)\.u64 = (rex_keep_\d+);$', l)
                if g and g.group(1) == cmp_.group(3): lim = g.group(2)
            for x in [x for x in step if x[0] == '?']:
                del step[x]
                if x[1:] in seen and x[1:] not in step: ok = False
            I = cmp_.group(2)
            if not ok or lim is None or step.get(I, 0) <= 0 or cmp_.group(1) != 'int32_t': continue
            W.add(e.group(1)); g = 'g'
            ren = lambda l: re.sub(r'(?<![\w.])(%s)(?!\w)' % '|'.join(sorted(map(re.escape, W), key=len, reverse=True)), lambda z: z.group(1) + g, l)
            # the prefetch of an array entry whose address steps by a constant: once for the four
            pf = []; A4 = []
            for l in A:
                z = re.match(r'\tREX_PF_ARRAY\((\w+)\.u32 \+ (\w+)\.u32, (0x[0-9A-F]+u), (\d+), ([-\d, ]+)\);$', l)
                if z and (z.group(1) in step) != (z.group(2) in step):
                    pf.append((l, z)); A4.append('PF%d' % (len(pf) - 1))
                else: A4.append(l)
            T = 8
            if len(pf) != 1: continue
            z = pf[0][1]; at_ = A.index(pf[0][0]); x = z.group(1) if z.group(1) in step else z.group(2); S = int(z.group(4))
            ld = [k for k, l in enumerate(A) if re.match(r'\t(\w+)\.u64 = REX_LOAD_U32\(%s\.u32 \+ %s\.u32\);$' % (z.group(1), z.group(2)), l)]
            if ld != [at_ + 1] or step[x] != 4 or S % 4 or S <= 0 or any(re.match(r'\t%s\.' % x, l) for l in A[:at_]): continue
            y = re.match(r'\t(\w+)', A[at_ + 1]).group(1); un = 'loc_F2302%03X' % (2 * n); so = 'loc_F2302%03X' % (2 * n + 1); go = 'loc_F2302%03X' % (0x800 + n)
            A8 = A[:at_] + ['PF', 'LD'] + A[at_ + 2:]
            L = ['\tuint32_t rex_solo = 0;', '\tint32_t rex_lim;', '%s:' % go,
                 '\t{ const int64_t rex_l = int64_t(int32_t(%s)) - %d; rex_lim = rex_l < -2147483648LL ? int32_t(-2147483648LL) : int32_t(rex_l); }' % (lim, T * step[I]), '/*', '%s:' % lab, '*/', 'loc_F2302%03X:' % (0xC00 + n), '/*', '%s:' % lab, '*/',
                 '\tif (%s.s32 < rex_lim) [[likely]] {  // idea 2302b: eight turns in one' % I, '\t\tREX_LOOP_BARRIER_W();', '\t\tuint32_t rex_chg = 0;']
            L += ['\t\tPPCRegister %sg%s;' % (w_, ' = ' + w_ if w_ in step else '{}') for w_ in sorted(W) if not re.search(r'cr\d$', w_)]
            for l in A[:at_]: L.append('\t' + ren(l))
            L += ['\t\tconst u32 rex_ea = (u32)(%s.u32 + %s.u32);' % tuple(v + g if v in W else v for v in (z.group(1), z.group(2))),
                  '\t\tif (((rex_ea ^ (rex_ea + %d)) >> 12) != 0) [[unlikely]] { rex_solo = %d; goto %s; }' % (4 * (T - 1) + S, T, so)]
            for t in range(T):
                if t == 1: L.append('%s:  // the turns two to eight' % un)
                for l in (A8 if t else A8[at_:]) + ['CHG'] + C:
                    if l == 'PF': L.append('\t\tREX_PF_LINES(REX_LOAD_D_U32(rex_ea, %d), %s, %s);' % (4 * t + S, z.group(3), z.group(5)))
                    elif l == 'LD': L.append('\t\t%s.u64 = REX_LOAD_D_U32(rex_ea, %d);' % (y + g if y in W else y, 4 * t))
                    elif l == 'CHG': L.append('\t\trex_chg |= %s;' % ren(c.group(1)))
                    else: L.append('\t' + ren(l))
            L += ['/*', '%s: (the test and the latch)' % lab, '*/', '\t\tif (__builtin_expect(rex_chg == 0, 1)) { %s goto loc_F2302%03X; }' % (' '.join('%s = %sg;' % (v, v) for v in sorted(step)), 0xC00 + n), '\t\trex_solo = %d;' % T, '\t}', '%s:  // one turn' % so]
            new = m.group(0)[:m.group(0).rindex(lab)].rstrip('\r') + '\n'.join(L) + '\n'
            tail = s[m.end():m.end() + e.start() + 1] + '\tif (%s.lt) { if (rex_solo > 1) { --rex_solo; goto %s; } goto %s; }\n\t}\n/*\n%s: (what follows the loop belongs to its last block, as before)\n*/\n' % (e.group(1), so, go, lab)
            out.append(s[at:m.start()] + new + tail); at = m.end() + e.end(); n += 1; q += len(pf)
        if n != k0: wr(p, ''.join(out) + s[at:])
    print('i2302b_silent_loop_eight_turns: %d places' % n)
_CJ_PRE = re.compile(r'\bif \((?:__builtin_expect_with_probability\()?([^;?]*?)(?:, 1, [\d.]+\))?\) goto (\w+);\s*(?://.*)?$')
_L8 = re.compile(r'^loc_([0-9A-F]{8}):')
def _here(cur): return []  # (a note for the predictor stood here: a comment with a label in it, which later rules took for the label)
_T2_BAD = re.compile(r'\(ctx\b|\bctx, base|REX_CALL|REX_PROMOTED|__sync|REX_GUEST_CAS|INTERLOCKED|\bsync\(|_mm_[lms]?fence|switch \(|__builtin_trap|REX_LOOP_IN|REX_LOOP_OUT|REX_LOOP_LOCAL|\bcase \d')
_BAR = re.compile(r'^\tREX_LOOP_BARRIER(?:_W)?\(\);\r?$')
def _known_at(L, B, h, body):
    """constants in registers at the entry of the loop with header block h (walks back over blocks with one way in)"""
    ent = [q for q in B[h].pred if q not in body]
    if len(ent) != 1 or B[ent[0]].b != B[h].a: return None
    ch = [ent[0]]
    while len(B[ch[-1]].pred) == 1 and len(ch) < 6 and B[ch[-1]].pred[0] not in ch: ch.append(B[ch[-1]].pred[0])
    K = {}
    for q in reversed(ch):
        for i in range(B[q].a, B[q].b):
            m = re.match(r'^\t(\w+)\.(?:s64|u64) = (-?\d+);\s*$', L[i]); c = re.match(r'^\t(\w+)\.u64 = (\w+)\.u(64|32);\s*$', L[i]); v = None
            if m: v = int(m.group(2))
            elif c and c.group(2) in K and K[c.group(2)] >= 0: v = K[c.group(2)]
            r, f, w = rw(L[i])
            for x in set(f) | set(w): K.pop(x, None)
            if v is not None: K[(m or c).group(1)] = v
    return K
def _turns(L, s, e, K, W, most):
    """the number of turns of the loop of the lines s .. e, from the constants K at its entry; None where it is not known or above `most`"""
    c = _CJ_PRE.search(L[e]).group(1).strip()
    m = re.match(r'^((?:l_)?ctr)\.u32 != 0$', c)
    if m:
        k = K.get(m.group(1))
        if k is None or not re.match(r'^\t--%s\.u64;' % m.group(1), L[e - 1]) or any(m.group(1) in rw(L[i])[2] for i in range(s + 1, e - 1)): return None
        return k if 1 <= k <= most else None
    m = re.match(r'^(!?)((?:l_|ll_)?cr\d)\.(lt|gt|eq)$', c)
    if not m: return None
    q = None
    for i in range(e - 1, s, -1):
        if m.group(2) in rw(L[i])[2]: q = i; break
        if LABEL.match(L[i]) or 'goto' in L[i]: return None
    z = q and re.match(r'^\t%s\.compare<(u?int32_t|u?int64_t)>\((\w+)\.([su])(32|64), (?:(\w+)\.[su](?:32|64)|(-?\d+)), xer\);\s*$' % m.group(2), L[q])
    if not z: return None
    x = z.group(2); y = z.group(5)
    if x not in K or y and (y in W or y not in K): return None
    lim = K[y] if y else int(z.group(6)); w = [i for i in range(s + 1, e) if x in rw(L[i])[2]]
    if len(w) != 1 or w[0] > q: return None
    for i in range(w[0], q):
        if LABEL.match(L[i]) or 'goto' in L[i]: return None
    t = re.match(r'^\t%s\.s64 = %s\.s64 \+ (-?\d+);\s*$' % (x, x), L[w[0]])
    if not t: return None
    v = K[x]; st = int(t.group(1))
    for k in range(1, most + 1):
        v += st
        if not (0 <= v < 1 << 31 and 0 <= lim < 1 << 31): return None      # one meaning in 32 and 64 bits, with and without a sign
        g = {'lt': v < lim, 'gt': v > lim, 'eq': v == lim}[m.group(3)]
        if bool(m.group(1)) == g: return k
    return None
_DCL = re.compile(r'\s*(?:\[\[[^\]]*\]\]\s*)*(?:(?:const|constexpr|static|volatile|unsigned)\s+)*(?!(?:return|goto|else|if|for|while|do|switch|case|default|break|continue|using|typedef|throw|delete|asm|__asm__|__asm)\b)'
                  r'[A-Za-z_]\w*(?:::\w+)*(?:<[^;()]*>)?(?:\s+const)?(?:\s*[*&]+\s*|\s+)([A-Za-z_]\w*)\s*(?=[;={,\[(]|\Z)')
def _declared(body):
    """the names that a turn's own statements declare (not those inside a block of theirs): `float32x4_t q; q = ..;` once is right, twice in one scope no compiler takes"""
    out = []; d = 0; t = ''; s = '\n'.join(l.split('//')[0] for l in body if l[:1] != '#') + '\n;'
    for i, c in enumerate(s):
        if c in '([{': d += 1
        elif c in ')]}': d -= 1
        if d or c not in ';}' or c == '}' and re.match(r'\s*[;,]', s[i + 1:i + 9]): t += c; continue      # (`bool t{};`: no end of a block)
        if c == ';':
            t = re.sub(r'^\s*\w+:(?!:)', '', t); m = _DCL.match(t)
            if m:
                out.append(m.group(1)); e = 0; u = ''
                for x in t[m.end():]:
                    e += (x in '([{') - (x in ')]}')
                    u += '\0' if x == ',' and not e else x
                out += [y.group(1) for y in (re.match(r'\s*[*&]*\s*([A-Za-z_]\w*)', z) for z in u.split('\0')[1:]) if y]
        t = ''
    return out
def _written_out(root, name, most=8, lines=150, part=0):
    n = 0
    for p in HOT(root):
        s0 = rd(p); nl = '\r\n' if '\r\n' in s0 else '\n'; L = s0.split(nl); out = []; at = 0; k0 = n
        for a, b, fn, par in bodies(L):
            lab = {}; uses = {}
            for i in range(a, b):
                m = LABEL.match(L[i])
                if m: lab[m.group(1)] = i
                for g in GOTO.findall(L[i]): uses.setdefault(g, []).append(i)
            B = None
            for t, s in sorted(lab.items(), key=lambda x: x[1]):
                back = uses.get(t, [])
                if len(back) != 1 or back[0] < s or s < at: continue
                e = back[0]; body = L[s + 1:e]
                if not L[e].startswith('\tif (') or not _CJ_PRE.search(L[e]) or e - s > 60 or any(_T2_BAD.search(l) or 'REX_LABEL_ADDR' in l or ('return;' in l and 's.Stopped()' not in l) for l in body): continue
                inner = {q: i for q, i in lab.items() if s < i < e}
                if any(j <= s or j > e or j > i for q, i in inner.items() for j in uses.get(q, [])): continue
                if B is None:
                    B, _, ok = blocks(L, a, b, par)
                    if not ok: break
                hb = [k for k, y in enumerate(B) if y.a <= s < y.b or t in y.labels]
                if not hb: continue
                h = hb[-1]; bl = {k for k, y in enumerate(B) if y.a >= B[h].a and y.b <= e + 1}
                K = _known_at(L, B, h, bl)
                if not K: continue
                W = set()
                for l in body: W |= rw(l)[2]
                k = _turns(L, s, e, K, W, 4096 if part else most); work = sum(1 for l in body if l.strip() and not re.match(r'\t(?:s\.Hit|if \(s\.Stopped|REX_LOOP_BARRIER|REX_PF)', l))
                again = None
                if k and k > most:      # k turns in rounds of f: the count is asked once a round
                    f = [d for d in range(8, 1, -1) if k % d == 0 and d * work <= part]
                    if not f or inner: continue
                    again = L[e]; k = f[0]
                if not k or k * work > lines: continue
                own = _declared(body) if k > 1 else []      # each later turn has names of its own for them; a name that stands outside of the turns, too, may be read there: left alone
                if own:
                    rest = '\n'.join(L[a:s + 1] + L[e + (again is not None):b]); one = re.compile(r'(?<![\w.])(?:%s)\b' % '|'.join(sorted(set(own), key=len, reverse=True)))
                    if len(set(own)) < len(own) or one.search(rest) or re.search(r'\b(?:%s)_t[2-8]\b' % '|'.join(own), '\n'.join(L[a:b])): continue
                    if any(re.search(r'\bstatic\s', l) or any(q not in inner for q in GOTO.findall(l)) for l in body): continue      # (a jump out of a turn would pass the next turns' names being given their values)
                body = [l for l in body if not _BAR.match(l)]; N = [L[s]] + body
                for j in range(2, k + 1):
                    N.append('loc_F6%05X%X:;  // idea 2311, turn %d' % (n - k0 & 0xFFFFF, j, j))  # (agent P) counted by copy: the same names whatever the number of processes
                    for l in body:
                        for x in inner: l = re.sub(r'\b%s\b' % x, 'loc_F7%03X%X%s' % (n - k0 & 0xFFF, j, '%02X' % (sorted(inner).index(x) & 0xFF)), l)
                        N.append(one.sub(lambda m: '%s_t%d' % (m.group(0), j), l) if own else l)
                if again: N.append(one.sub(lambda m: '%s_t%d' % (m.group(0), k), again) if own else again)
                N += _here(([fn[-8:]] + [_L8.match(z).group(1) for z in L[a:e] if _L8.match(z)])[-1]); out += L[at:s] + N; at = e + 1; n += 1
        if n > k0: wr(p, nl.join(out + L[at:]))
    print('%s: %d places' % (name, n))
def i2311b_constant_loop_by_rounds(root):
    """2311, and a loop of more turns (n_827E2D90.h loc_827DDF40: 36 times eight bytes) goes round in groups of up to eight turns, as many as divide its number: the count is asked once a group.
    Exact: the number of turns is a multiple of the group, so the jumps left out are all known to be taken."""
    _written_out(root, 'i2311b_constant_loop_by_rounds', part=64)
