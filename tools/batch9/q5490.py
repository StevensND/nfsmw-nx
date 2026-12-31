"""tools/codegen_batch9.py: i5490 (batch 10, agent CB, 2026-12-28); HOT and IDEAS come from the runner."""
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
    return out
LABEL = re.compile(r'^(loc_[0-9A-Za-z_]+|LOC\w*):')
GOTO = re.compile(r'\bgoto (\w+);')
def strip_cmt(l):
    k = l.find('  // ')
    return l if k < 0 else l[:k]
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
def idea(f): IDEAS[f.__name__] = f; return f
def each(root, fn, name):
    """fn(L, a, b, name, par) -> number of places; L edited in place, one list entry a line (an entry may be made '' or hold several lines)"""
    n = 0; nf = 0
    for p in HOT(root):
        s = rd(p); L = s.split('\n'); k = 0
        for a, b, nm, par in bodies(L): k += fn(L, a, b, nm, par)
        if k: wr(p, '\n'.join(L)); n += k; nf += 1
    print('%s: %d places in %d files' % (name, n, nf))
PCH = 'app/generated/renut_pch.h'
_AP90 = """// (batch 10, idea 5490) a word whose neighbour is read beside it and was stored alone a moment ago: volatile keeps GCC from making one load of the two
#define REX_LOAD_D_U32_APART(r, d) __builtin_bswap32(*(const volatile u32*)REX_ADDR_D(r, d))
"""
_WX90 = re.compile(r'^(\t)\{ const u64 rex_w2_ = REX_LOAD_D_U64\((.*), (-?\d+)\); ((?:l_|ll_|m_|t_|ctx\.)?r\d+)\.u64 = (REX_VALUE_LOAD\()?rex_w2_ >> 32\)?; ((?:l_|ll_|m_|t_|ctx\.)?r\d+)\.u64 = (REX_VALUE_LOAD\()?\(u32\)rex_w2_\)?; \}')
_WW90 = re.compile(r'^(\t\{ const u32 rex_wa_ = REX_LOAD_D_U32\((.*), (-?\d+)\), rex_wb_ = REX_LOAD_D_U32)(\(\2, (-?\d+)\); )')
_BR90 = re.compile(r'^(?:REX_\w+\()?((?:l_|ll_|m_|t_|ctx\.)?r\d+)(?:\.u(?:32|64))?\)?$')
_ST90 = re.compile(r'\bBANJO_HOT_STORE_D_(U8|U16|U32|U64|F32BE|F32ANY|F64BE|F64ANY)(?:_C|_R)?\(((?:REX_\w+\()?(?:l_|ll_|m_|t_|ctx\.)?r\d+(?:\.u(?:32|64))?\)?), (-?\d+), ')
_SZ90 = {'U8': 1, 'U16': 2, 'U32': 4, 'F32BE': 4, 'F32ANY': 4, 'U64': 8, 'F64BE': 8, 'F64ANY': 8}
_DF90 = re.compile(r'(?<![\w.])((?:l_|ll_|m_|t_|ctx\.)?r\d+)(?:\.[su](?:64|32|16|8))? (?:[-+|&^]|<<|>>)?= ')
_NO90 = re.compile(r'^\s*(?://.*|s\.Hit\(\d+\);.*|REX_LOOP_\w+\(.*\);.*|if \(s\.Stopped\(\)\) return;.*|\w+:)?\s*$')
_CL90 = re.compile(r'\b(?:f_)?sub_[0-9A-F]{8}\(|REX_CALL|REX_GUEST_|RexCall')
FAR90 = 14   # lines that do something. The console (Katamari's hub, 28 December 2026): 27 to 30 cycles at 9 lines, nothing at 18 and 27
def _base90(x):
    m = _BR90.match(x.strip()); return m.group(1) if m else None
def part_just_stored(L, B, at, i, r, d):
    """is one of the words r+d, r+d+4 written alone at most FAR90 lines before line i on some way to it? Two words stored next to each other
    are one store (GCC pairs them), and a store of all eight bytes hands both on: neither counts"""
    best = {}; todo = [(at[i], i, 0, None)]
    while todo:
        k, j, n, late = todo.pop(); j -= 1; end = False     # late: the word seen stored last on this way, and at which count
        while j >= B[k].a:
            t = strip_cmt(L[j]).rstrip()
            if _NO90.match(t): j -= 1; continue
            n += 1
            if n > FAR90 or _CL90.search(t): end = True
            m = None if end else _ST90.search(t)
            if m and _base90(m.group(2)) == r:
                p, z = int(m.group(3)), _SZ90[m.group(1)]
                if p < d + 8 and p + z > d:
                    if p <= d and p + z >= d + 8: end = True
                    elif z == 4 and p in (d, d + 4):
                        if late is None: late = (p, n)
                        elif late[0] == p: return True
                        elif n - late[1] <= 2: end = True; late = None
                        else: return True
                    else: return True
            if not end and any(x == r for x in _DF90.findall(t)): end = True
            if end: break
            j -= 1
        if end:
            if late: return True
            continue
        if not B[k].pred or k == 0:
            if late: return True
        for q in B[k].pred:
            key = (q, late)
            if best.get(key, 99) > n: best[key] = n; todo.append((q, B[q].b, n, late))
    return False
@idea
def i5490_words_apart_behind_a_store(root):
    """Two word loads that batch 9 made one (863's doubleword, 5407's pair, which GCC makes an ldp) are two loads again where one of the words was stored alone at most 14 lines before, also round a loop: the Cortex-A57
    hands a store on to a load that lies within it, not to one that wants four bytes more; such a load waits until the store is in the cache (27 to 30 cycles on the console, 370 times a frame in the hub). The word loads the guest
    code has, in its order; one of them volatile, or GCC pairs them again. No value changes."""
    def fn(L, a, b, nm, par):
        X = [i for i in range(a, b) if ('rex_w2_' in L[i] and _WX90.match(strip_cmt(L[i]))) or ('rex_wa_' in L[i] and _WW90.match(L[i]))]
        if not X: return 0
        B, lab, ok = blocks(L, a, b, par)
        if not ok: return 0
        at = {j: k for k, y in enumerate(B) for j in range(y.a, y.b)}; n = 0
        for i in X:
            x = _WX90.match(strip_cmt(L[i])); w = None if x else _WW90.match(L[i]); p, d = (x.group(2), int(x.group(3))) if x else (w.group(2), int(w.group(3))); r = _base90(p)
            if r is None or (w and int(w.group(5)) != d + 4) or not part_just_stored(L, B, at, i, r, d): continue
            if x:
                v = lambda g, e: 'REX_VALUE_LOAD(%s)' % e if g else e
                L[i] = '\t{ const u32 rex_wa_ = REX_LOAD_D_U32(%s, %d), rex_wb_ = REX_LOAD_D_U32_APART(%s, %d); %s.u64 = %s; %s.u64 = %s; }' % (p, d, p, d + 4, x.group(4), v(x.group(5), 'rex_wa_'), x.group(6), v(x.group(7), 'rex_wb_')) + L[i][len(strip_cmt(L[i])):]
            else: L[i] = w.group(1) + '_APART' + L[i][w.end(1):]
            n += 1
        return n
    each(root, fn, 'i5490_words_apart_behind_a_store')
    p = root + '/' + PCH; s = rd(p); a = '#define REX_LOAD_D_U32(r, d) '
    if 'REX_LOAD_D_U32_APART' not in s and any('REX_LOAD_D_U32_APART' in rd(q) for q in HOT(root)):
        # (one definition behind each form of the plain load: the Switch's is the last; elsewhere the two are the same, the wait is the A57's)
        o = [m.end() for m in re.finditer(re.escape(a) + r'[^\n]*\n', s)]
        for i, k in reversed(list(enumerate(o))):
            nl = '\r\n' if s[k - 2:k] == '\r\n' else '\n'
            s = s[:k] + (_AP90 if i == len(o) - 1 else '#define REX_LOAD_D_U32_APART(r, d) REX_LOAD_D_U32(r, d)\n').replace('\n', nl) + s[k:]
        wr(p, s)
