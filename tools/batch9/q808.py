"""tools/codegen_batch9.py: i808b (agent Q's idea; brought for S17 by agent CB, 2026-12-27; every helper is word for word q.py's); HOT comes from the runner."""
import glob, os, re
import collections
def rd(p):
    with open(p, encoding='utf-8', newline='') as f: s = f.read()
    return _hide(s) if '/hot/n_' in p.replace('\\', '/') else s
def wr(p, t):
    with open(p, 'w', encoding='utf-8', newline='') as f: f.write(_show(t))
def _hide(s):
    """Comments over several lines in a hot copy, put out of the line parsers' sight (a `loc_X:` or `return;` inside one is no code): each such line becomes `//\x01<hex>`; _show brings them back."""
    if '/*' not in s: return s
    o = []; inside = False
    for l in s.split('\n'):
        cr = '\r' if l.endswith('\r') else ''; q = l[:-1] if cr else l; tail = ''
        if inside:
            k = q.find('*/')
            if k < 0: o.append('//\x01' + q.encode().hex() + cr); continue
            inside = False
            if not q[k + 2:].strip(): o.append('//\x01' + q.encode().hex() + cr); continue
            tail = '//\x01' + q[:k + 2].encode().hex() + '\x02' + cr + '\n'; q = q[k + 2:]
        at = 0
        while True:
            a = q.find('/*', at); c = q.find('//', at)
            if a < 0 or 0 <= c < a: break
            e = q.find('*/', a + 2)
            if e < 0: inside = True; q = q[:a] + '//\x01' + q[a:].encode().hex(); break
            at = e + 2
        o.append(tail + q + cr)
    return '\n'.join(o)
def _show(s):
    if '\x01' not in s: return s
    return re.sub(r'//\x01([0-9a-f]*)', lambda m: bytes.fromhex(m.group(1)).decode(), re.sub(r'(//\x01[0-9a-f]*)\x02\r?\n', r'\1', s))
_SH = [frozenset()]
_OUTW = re.compile(r'\bctx, base|\bREX_CALL|\bREX_PROMOTED|\bREX_TINY|__imp__|\bsub_[0-9A-F]{8}|\bf_sub_|Native\(|\bREX_MEM(?:CPY|SET)_CONST|\bREX_TRAP|\bREX_DECLINED|\bREX_R1_[SR]|\bREX_LEAF|\bREX_SKIP|\(ctx\b')
def _refs(head, L): return frozenset(re.findall(r'PPC\w+ ?& ?(\w+)', head)) | frozenset(m.group(1) for l in L if '& ' in l for m in [re.match(r'\s*PPC\w+ ?& ?(\w+) = ', l)] if m)
_AR = [None]   # {line number: registers written in the arms that end there}; None: not known, everything counts as written
def _arms(L):
    R = {}; D = []; B = []
    for i, l in enumerate(L):
        q = l.lstrip(); c = q.split('//')[0].rstrip()
        if q[:2] == '#e':
            R[i] = set(D[-1]) if D else None
            if q.startswith('#endif') and D: D.pop()
            continue
        if q[:3] == '#if': D.append(set()); continue
        w = _writes(l)
        for s in D + B: s |= w
        if q[:1] == '}':
            R[i] = set(B[-1]) if B else None
            if B: B.pop()
            if c.endswith('{'): B.append(set(R[i] or ()))
        elif c.endswith('{'): B.append(set())
    return R
def _touched(l):
    """the reference registers that a line may change without naming them"""
    if not _SH[0] or 'ctx' not in l and not _OUTW.search(l): return ()
    if _OUTW.search(l): return _SH[0]
    c = set(re.findall(r'\bctx\.(\w+)', l)); k = set(re.findall(r'\bctx\.(\w+)', _HANDED.sub('', l)))  # (5720)
    return {x for x in _SH[0] if x.split('_')[-1] in (k if x[:2] == 'l_' else c)}
_HANDED = re.compile(r'\bctx\.(\w+) = l_\1;')     # 5720: a hand-over changes no register: where l_X is the context's own field it stores the value into itself
FDEF = re.compile(r'^(?!\s).*\bf_sub_([0-9A-F]{8})\(.*\{\s*$')
def bodies(lines):
    """(first, last) line numbers of the running bodies: first = the line after the header, last = the closing brace"""
    i = 0; n = len(lines)
    while i < n:
        if lines[i][:1] not in ('\t', ' ', '}', '#', '/', '') and FDEF.match(lines[i]):
            j = i + 1
            while j < n and lines[j][:1] != '}': j += 1
            yield i + 1, j; i = j
        i += 1
def each_body(root, fn):
    """fn(list of the body's lines) -> (new list, places) for every running body"""
    tot = 0
    for p in HOT(root):
        s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'; L = s.split(nl); out = []; at = 0; ch = 0
        for a, b in bodies(L):
            _SH[0] = _refs(L[a - 1], L[a:b]); _AR[0] = None; r, k = fn(L[a:b])
            if k: out += L[at:a] + r; at = b; ch += k
        if ch: wr(p, nl.join(out + L[at:])); tot += ch
    _SH[0] = frozenset(); return tot
NOP = re.compile(r'^\s*(?:s\.Hit\(\d+\);|if \(s\.Stopped\(\)\) return;|REX_FUNC_PROLOGUE\(\);|REX_CARD_RUN_DECL|)\s*$')
LABEL = re.compile(r'^\s*(loc_[0-9A-F]{8}|[A-Za-z_]\w*):\s*(?:;)?\s*$')
PURE = re.compile(r'^\s*(?:(?:ll_|l_|t_)?[rfv]\d+|temp|fb\d+|ea|ctr)\.\w+ = [^;]*;(?:\s*//.*)?$')  # (one register written; its right side checked by the callers)
CMP = re.compile(r'^\s*(?:l_|ll_)?cr\d\.compare(?:<\w+>)?\([^;]*\);\s*$')
WR = re.compile(r'^\s*((?:ll_|l_|t_)?[rfv]\d+|temp|fb\d+|ea|ctr)\.\w+ =')
STORE = re.compile(r'^\s*(?:REX_\w+_SAVE\(|REX_CHAIN_STORE\()?BANJO_HOT_STORE_(?:D_)?\w+\(')
UNSAFE = re.compile(r'ctx\.(?!r\d|f\d|v\d|cr\d|fpscr)|\b(?:sub_|f_sub_|__imp__|REX_CALL|REX_PROMOTED|REX_TINY|reserved|REX_INTERLOCKED|REX_GUEST_CAS|__sync|lwsync|REX_SYNC|REX_LOOP_BARRIER|asm|volatile|goto|return|case|switch|REX_LOOP|REX_CARD_FLUSH|s\.Open)\b')
_EASY = re.compile(r'^\s*(?:simde_mm_store_\w+\((?:\([^)]*\))?(?:l_|ll_|t_)?v\d+\.\w+, |s\.Hit|if \(s\.Stopped\(\)\) return;|REX_PF_|REX_PREFETCH|REX_DP_|rex_\w+ = |cr\d\.\w+ = |xer\.\w+ = |REX_FNEG|REX_COMPARE_SINGLES\(|rex::ppc::CompareAnyMode\(|--ctr\.u64;|ctx\.fpscr\.\w+FlushMode\(\);|REX_FLUSH_KNOWN_O|REX_STACK_FWD4\(|const |auto )')
_SIL = re.compile(r'^\s*if \(REX_SILENT_D_\w+\([^;{}]*\)\) BANJO_HOT_STORE_D_(?:U8|U16|U32|U64)\([^;{}]*\);\s*$')
def _easy(l):
    """a line a card may sink past: no call, no jump, no order another thread was promised"""
    if _SIL.match(l): return True
    if UNSAFE.search(l.replace('if (s.Stopped()) return;', '')): return False
    if '{' in l or '}' in l or l.lstrip().startswith(('#', 'if ', 'else', 'for', 'while', 'do')) and not NOP.match(l): return False
    return bool(NOP.match(l) or PURE.match(l) or CMP.match(l) or STORE.match(l) or _EASY.match(l)) and 'REX_DEAD_LR' not in l
_BARE = re.compile(r'(?<![\w.])((?:l_|ll_|t_)?[rfv]\d+|temp|ctr)\b(?!\.)')
def _writes(l):
    m = WR.match(l)
    e = {'ea'} if re.search(r'(?<![\w.])ea = (?!=)', l) else set()  # 27 December: `ea = (r3.u32) & ~0x3;` and every other form a rule does not read is a new value of ea too (cards were lost in 829F2ED0)
    if '(' in l or ' = ' in l: e |= set(_BARE.findall(_HANDED.sub('', l).split('//')[0]))  # REX_FNEG(l_f9, f29), REX_LOOP_IN(ll_r9, l_r9), REX_LR_READ(r12), f_sub_...(.., l_r3): a register handed over by its name may be written (915 stored a value too late in 8275A198)
    e |= set(_touched(l))  # (a reference to a context register changes in every call)
    if m: return {m.group(1)} | e
    return set(re.findall(r'\b((?:l_|ll_|t_)?r\d+|ea|temp)\.\w+(?:\[[^]]*\])? (?:[-+*|&^]|<<|>>)?= ', l)) | set(re.findall(r'(?:\+\+|--)((?:l_|ll_|t_)?r\d+)\.', l)) | e
_BR = re.compile(r'^\s*if \((.*)\) goto (\w+);\s*$')
_BRC = re.compile(r'^\s*if \((.*)\) \{ ((?:REX_CARD\([^;]*\); )*)goto (\w+); \}\s*$')
_GO = re.compile(r'^\s*goto (\w+);\s*$')
_CADD = re.compile(r'^\s*((?:l_|ll_|t_)?r\d+)\.(?:s64|u64|u32) = ((?:l_|ll_|t_)?r\d+)\.(?:s64|u64|u32)(?: ([+-]) (?:(-?\d+)|((?:l_|ll_|t_)?r\d+)\.(?:s64|u64|u32)))?;\s*(?://.*)?$')
_CLIM = re.compile(r'^\s*((?:l_|ll_|t_)?r\d+)\.(?:s64|u64|u32) = (-?\d+);\s*(?://.*)?$')
_CEA = re.compile(r'^\s*ea = \(?((?:l_|ll_|t_)?r\d+)\.u32(?: \+ (?:((?:l_|ll_|t_)?r\d+)\.u32|(-?\d+)))?\)?(?: & ~(?:0xF|15|127))?;\s*$')
_CEB = re.compile(r'^\s*ea = (-?\d+) \+ ((?:l_|ll_|t_)?r\d+)\.u32;\s*$')
_CUP = re.compile(r'^\s*((?:l_|ll_|t_)?r\d+)\.u32 = ea;\s*$')
_CVEC = re.compile(r'^(\s*if \(s\.Note\(\(u32\)\(ea\), \d+\)\) )REX_CARD\(ea\), ((?:simde_mm_store_si128|REX_DCBZ)[^{}]*;)\s*$')
_CRET = re.compile(r'^\s*(?:if \([^;{}]*\) )?(?:return;|\{ (?:ctx\.(\w+) = l_\1; )+return; \})\s*$')     # (5720: also with the registers handed over on the way out)
_CMEM = re.compile(r'^\s*\{ (?:PPC\w+ t_\w+ = ctx\.\w+; |ctx\.\w+ = \w+; )*f_sub_([0-9A-F]{8})\(ctx, base, s((?:, [\w.]+)*)\);((?: ctx\.\w+ = t_\w+;| \w+ = ctx\.\w+;)*) if \(s\.Stopped\(\)\) return; \}\s*$')
def _cv(st, r): return st.get(r, (('in', r), 0))
def _cstep(l, i, st, trans):
    """the registers' values after the line; the registers it gave a new value to"""
    m = _CADD.match(l)
    if m:
        a, b, sg, k, c = m.groups(); v = _cv(st, b)
        if c:
            w = _cv(st, c)
            if w[0] == ('k',) and sg == '+': v = (v[0], v[1] + w[1])
            elif w[0] == ('k',): v = (v[0], v[1] - w[1])
            elif v[0] == ('k',) and sg == '+': v = (w[0], w[1] + v[1])
            else: v = (('d', i, a), 0)
        elif k: v = (v[0], v[1] + (int(k) if sg == '+' else -int(k)))
        return {a: v}
    m = _CLIM.match(l)
    if m: return {m.group(1): (('k',), int(m.group(2)))}
    m = _CEA.match(l) or _CEB.match(l)
    if m:
        if m.re is _CEB: v = _cv(st, m.group(2)); return {'ea': (v[0], v[1] + int(m.group(1)))}
        v = _cv(st, m.group(1))
        if m.group(3): v = (v[0], v[1] + int(m.group(3)))
        elif m.group(2):
            w = _cv(st, m.group(2))
            v = (v[0], v[1] + w[1]) if w[0] == ('k',) else (w[0], w[1] + v[1]) if v[0] == ('k',) else (('d', i, 'ea'), 0)
        return {'ea': v}
    m = _CUP.match(l)
    if m: return {m.group(1): _cv(st, 'ea')}
    if NOP.match(l) or LABEL.match(l): return {}
    m = _CMEM.match(l)
    if m and trans is not None and m.group(1) in trans:
        t = trans[m.group(1)]; args = [x.strip() for x in m.group(2).split(',')][1:]
        w = {x for x, wr_ in zip(args, t) if wr_} | set(re.findall(r'(\w+) = ctx\.', m.group(3)))
        return {x: (('d', i, x), 0) for x in w}
    if _BR.match(l) or _GO.match(l) or _BRC.match(l) or _CRET.match(l) or _CVEC.match(l): return {}
    if UNSAFE.search(l) or re.search(r'[{}]|^\s*(?:#|else\b)', l) or _MEMB.search(l): return {x: (('d', i, x), 0) for x in set(re.findall(r'\b(?:l_|ll_|t_)?r\d+\b|\bea\b', l)) | set(st) if x[:6] != 'rex_cd'}
    return {x: (('d', i, x), 0) for x in _writes(l) if x == 'ea' or re.match(r'(?:l_|ll_|t_)?r\d+$', x)}
_MEMB = re.compile(r'\bf_sub_[0-9A-F]{8}\(')
_GOES_ON = re.compile(r'if \(s\.(?:Stopped|Open)\(\)\) return;')  # behind a call: the comparison's way out, the body goes on (`{ f_sub_X(...); if (s.Stopped()) return; }` is no return)
def _flowvals(L, trans=None):
    """the registers' values where each block starts: {line: state}"""
    _AR[0] = _arms(L)
    n = len(L); lead = {0}; lab = {}
    for i, l in enumerate(L):
        m = LABEL.match(l)
        if m: lead.add(i); lab[m.group(1)] = i
        if 'goto ' in l or 'return;' in l.replace('if (s.Stopped()) return;', ''): lead.add(i + 1)
    lead = sorted(x for x in lead if x < n); B = list(zip(lead, lead[1:] + [n])); at = {a: k for k, (a, b) in enumerate(B)}
    VI = {0: {}}; work = [0]; cnt = 0
    while work:
        cnt += 1
        if cnt > 40 * len(B) + 200: return {}
        k = work.pop(0); a, b = B[k]; st = dict(VI[a]); l = L[b - 1]
        for i in range(a, b): st.update(_cstep(L[i], i, st, trans))
        nx = [lab[t] for t in _CALLED.findall(l) if t in lab]
        if b < n and not (_GO.match(l) or re.search(r'\breturn;\s*\}?\s*$', _GOES_ON.sub('', l)) and not l.lstrip().startswith('if')): nx.append(b)
        for y in nx:
            if y not in VI: VI[y] = dict(st); work.append(at[y]); continue
            o = VI[y]; r = {x: (_cv(o, x) if _cv(o, x) == _cv(st, x) else (('phi', y, x), 0)) for x in set(o) | set(st)}
            if r != o: VI[y] = r; work.append(at[y])
    return VI
_CALLED = re.compile(r'goto (\w+);')
_LOUT = re.compile(r'^\s*REX_LOOP_(OUT|IN)\((\w+), (\w+)\);\s*$')
_LLOC = re.compile(r'^\s*REX_LOOP_LOCAL\((\w+), (\w+), (\w+)\);\s*$')
_EASYW = re.compile(r'''^\s*(?:
  (?:PPC\w+|uint32_t|u32|u64|simde__m128i?|const\ u32)\ \w+(?:\{\}|\ =\ ctx\.[rfv]\d+)?;(?:\s*REX_STACK_RANGE\(\w+\);)?
 |\[\[maybe_unused\]\]\ [\w:]+\ [\w\s,=]+;
 |/\*raw\*/\ \w+\ =\ simde_mm_load_si128\(\(simde__m128i\*\)REX_(?:RAW_ADDR|STACK_VEC|VEC_AT)\([^;{}]*\);(?:\ simde_mm_store_si128\(\(simde__m128i\*\)(?:l_|ll_|t_)?v\d+\.\w+,\ [^;{}]*\);)?
 |ea\ =\ REX_STACK_VEC_EA\([^;{}]*\);
 |if\ \(s\.Note\(\(u32\)\(ea\),\ 16\)\)\ simde_mm_store_si128\(\(simde__m128i\*\)REX_STACK_VEC\([^;{}]*\);
 |(?:l_|ll_|t_)?r\d+\.u64\ =\ ctx\.lr;|REX_LR_(?:READ|WRITE|WRITE_SAME)\(r\d+\);
 |REX_DEAD_LR_SAVE\(BANJO_HOT_STORE_D_U32\(REX_R1\(l_r1\.u32\),\ -?\d+,\ r\d+\.u32\)\);
 |REX_SSASR_MEMO_NOTE\(\w+\);|REX_FABS\([\w.,\ ]*\);
 |(?:ctx\.[rfv]\d+\ =\ \w+;\s*)+$|(?:l_|s_)?(?:cr\d|xer|ctr)\ =\ (?:l_|s_)?(?:cr\d|xer|ctr);|ctx\.ctr\ =\ \w+;
 |(?:l_|ll_|t_)?[rf]\d+\.\w+\ =\ (?:l_|ll_|t_)?[rf]\d+\.\w+;
 |ctx\.fpscr\.\w+\(\);
 )\s*(?:(?://|/\*).*)?$''', re.X)
def _easyw(l):
    if _easy(l) or _LOUT.match(l) or _LLOC.match(l) or re.match(r'^\\s*//', l): return True
    return bool(_EASYW.match(l)) and 'volatile' not in l and 'asm' not in l
_CKEEP = [False]
_cstep0 = _cstep
def _cstep(l, i, st, trans):
    r = _cstep0(l, i, st, trans)
    arm = re.match(r'\s*(?:\}|#e)', l)
    if arm:
        w = (_AR[0] or {}).get(i)
        return r if w is None else {x: (('d', i, x), 0) for x in w if x == 'ea' or re.match(r'(?:l_|ll_|t_)?r\d+$', x)}
    if _CKEEP[0] and (set(r) - {'ea'} > set(st) - {'ea'} - set(re.findall(r'\b(?:l_|ll_|t_)?r\d+\b', l)) or len(r) > 3):
        t = set(re.findall(r'\b(?:l_|ll_|t_)?r\d+\b', l)); r = {x: v for x, v in r.items() if x in t or x == 'ea' or x[:3] == 'rex'}
    h = _touched(l)  # references: a call, or a line with ctx.rN in it, changes them without a word
    if h: r = dict(r); r.update({x: (('d', i, x), 0) for x in h if re.match(r'(?:l_|ll_|t_)?r\d+$', x)})
    return r
def _states(L):
    """(line number, line, values before it) of a body, constants kept over calls (a C++ local that a line does not name keeps its value)"""
    _CKEEP[0] = True
    try:
        VI = _flowvals(L); st = {}; lead = set(VI); ar = _AR[0]
        for i, l in enumerate(L):
            if i in lead: st = dict(VI[i])
            elif LABEL.match(l): st = {}
            yield i, l, st
            _AR[0] = ar  # (behind `}`, #else, #endif the other arm may have run: what an arm wrote is unknown there)
            st = dict(st); st.update(_cstep(l, i, st, None))
    finally: _CKEEP[0] = False
def i808b_aligned_vectors_one_base(root):
    """808 by values instead of names: the aligned vector accesses of a straight stretch whose addresses are one unknown value plus constants that
    differ by multiples of 16 share one masked host pointer, each with its displacement: (a + 16 n) & ~15 = (a & ~15) + 16 n. All of them are made in
    any case, so all lie in mapped memory and no sum of two of them wraps."""
    top = [0]
    def f(L):
        if sum('REX_RAW_ADDR(ea)' in l for l in L) < 2: return L, 0
        L = list(L); G = {}; n = 0; decl = []
        def done():
            nonlocal n
            for root_, g in G.items():
                by = {}
                for i, off in g: by.setdefault(off & 15, []).append((i, off))
                for q in by.values():
                    if len(q) < 2 or max(o for _, o in q) - min(o for _, o in q) > 16000: continue
                    v = 'rex_vb%d' % len(decl); decl.append(v); i0, o0 = q[0]
                    for i, off in q:
                        e = '(%s + (%d))' % (v, off - o0)
                        if i == i0: L[i] = re.sub(r'^(\s*)', lambda m: '%s%s = REX_ADDR_D((u32)(ea), 0); ' % (m.group(1), v), L[i], count=1)
                        L[i] = L[i].replace('REX_RAW_ADDR(ea)', e); n += 1
            G.clear()
        cur = None
        for i, l, st in _states(L):
            if LABEL.match(l) or not (NOP.match(l) or _easyw(l) or _CEA.match(l) or _CEB.match(l) or re.match(r'^\s*(?:ea = REX_STACK_VEC_EA\(|/\*raw\*/ |if \(s\.Note\(\(u32\)\(ea\), 16\)\) (?:REX_CARD\(ea\), )?simde_mm_|simde_mm_)', l)): done()
            if _CEA.match(l) or _CEB.match(l): cur = _cv(_cstep(l, i, st, None), 'ea')
            elif 'REX_RAW_ADDR(ea)' in l and re.match(r'^\s*(?:/\*raw\*/ |if \(s\.Note\(\(u32\)\(ea\), 16\)\) |simde_mm_|rraw_)', l) and 'simde_mm_' in l and cur and cur[0] != ('k',) and l.count('REX_RAW_ADDR(ea)') == 1:
                if _cv(st, 'ea') == cur: G.setdefault(cur[0], []).append((i, cur[1]))
        done()
        if decl: L.insert(0, '\tdecltype(base + 0) ' + ', '.join('%s%s' % ('' if k == 0 else '', v) for k, v in enumerate(decl)) + ';')
        return L, n
    print('i808b_aligned_vectors_one_base: %d places' % each_body(root, f))
_CEA = re.compile(r'^\s*ea = \(?((?:l_|ll_|t_)?r\d+)\.u32(?: \+ (?:((?:l_|ll_|t_)?r\d+)\.u32|(-?\d+)u?))?\)?(?: & ~(?:0xF|15|127))?;\s*$')  # also '+ 16u', as idea 890 writes it
