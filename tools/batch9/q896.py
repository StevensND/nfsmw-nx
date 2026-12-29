"""tools/codegen_batch9.py: i896, i841, i858, i837, i875b, i895, i838b, i817 (agent Q, 2026-12-27); HOT comes from the runner."""
import functools, re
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
# Registers of a body that are references: a member's parameters, and P 506's `PPCRegister& l_r4 = ctx.r4;`. They may be the context's own registers, which every call writes without naming them here.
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
PCH = lambda root: root + '/app/generated/renut_pch.h'
def _sub(path, old, new, count=0):
    """plain text replacement in a file, keeping its line ends; number of places"""
    s = rd(path); nl = '\r\n' if '\r\n' in s else '\n'
    old = old.replace('\n', nl); new = new.replace('\n', nl); n = s.count(old)
    if n: wr(path, s.replace(old, new) if not count else s.replace(old, new, count))
    return n
def _macro(root, text):
    """a macro put at the end of the pch, once"""
    s = rd(PCH(root)); nl = '\r\n' if '\r\n' in s else '\n'; key = re.search(r'#define (\w+)', text).group(0)
    if key in s: return
    wr(PCH(root), s + ('' if s.endswith('\n') else nl) + text.replace('\n', nl) + nl)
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
@functools.lru_cache(1 << 18)
def _easy(l):
    """a line a card may sink past: no call, no jump, no order another thread was promised"""
    if _SIL.match(l): return True
    if UNSAFE.search(l.replace('if (s.Stopped()) return;', '')): return False
    if '{' in l or '}' in l or l.lstrip().startswith(('#', 'if ', 'else', 'for', 'while', 'do')) and not NOP.match(l): return False
    return bool(NOP.match(l) or PURE.match(l) or CMP.match(l) or STORE.match(l) or _EASY.match(l)) and 'REX_DEAD_LR' not in l
_BARE = re.compile(r'(?<![\w.])((?:l_|ll_|t_)?[rfv]\d+|temp|ctr)\b(?!\.)')
_WC = {}; _WK = [None]  # a line's writes, kept while the function's shared registers stay the same ones
def _writes(l):
    if _SH[0] is not _WK[0] or len(_WC) > 200000: _WC.clear(); _WK[0] = _SH[0]
    w = _WC.get(l)
    if w is None: w = _WC[l] = frozenset(_writes_of(l))
    return w
def _writes_of(l):
    m = WR.match(l)
    e = {'ea'} if re.search(r'(?<![\w.])ea = (?!=)', l) else set()  # 27 December: `ea = (r3.u32) & ~0x3;` and every other form a rule does not read is a new value of ea too (cards were lost)
    if '(' in l or ' = ' in l: e |= set(_BARE.findall(_HANDED.sub('', l).split('//')[0]))  # REX_FNEG(l_f9, f29), REX_LOOP_IN(ll_r9, l_r9), REX_LR_READ(r12), f_sub_...(.., l_r3): a register handed over by its name may be written (915 stored a value too late)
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
def i817_unaligned_load_no_wrap_test(root):
    """The merged unaligned vector loads (lvlx + lvrx, one 16-byte load) ask first whether [a, a + 16) runs over the end of the 4 GB
    window, with both forms of the load kept. On a host without the physical-view offset that is the only thing asked, and nothing is
    mapped there: the guest's highest view ends below 0xFFFFFFF0, so both forms fault there and the merged one is right everywhere else
    (REX_LOAD_UNALIGNED, idea 358, already loads without asking)."""
    _macro(root, '''#define REX_STRAIGHT_LOAD(a, n) (REX_PHYS_HOST_OFFSET(a) == REX_PHYS_HOST_OFFSET((u32)(a) + (n) - 1u))  // batch 9: an unaligned load's 16 bytes in one stretch of host memory''')
    n = 0
    for p in HOT(root):
        s = rd(p); t, k = re.subn(r'::banjo::hand::detail::Straight\(', r'REX_STRAIGHT_LOAD(', s); n += k
        if k: wr(p, t)
    print('i817_unaligned_load_no_wrap_test: %d places' % n)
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
@functools.lru_cache(1 << 18)
def _easyw(l):
    if _easy(l) or _LOUT.match(l) or _LLOC.match(l) or re.match(r'^\\s*//', l): return True
    return bool(_EASYW.match(l)) and 'volatile' not in l and 'asm' not in l
_RUNST = re.compile(r'^(\s*)BANJO_HOT_STORE_D_(U8|U16|U32)(_C)?\(((?:l_|ll_|t_)?r\d+)\.u32, (-?\d+), ([^;(){}]*)\);\s*$')
_STORE_RUN = '''#if !defined(REX_STORE_RUN2)  // batch 9: two neighbouring stores of values GCC knows: one of twice the width (GCC sees two addresses out of two asms and does not join them itself)
#define REX_STORE_RUN2(T, W, B, r, d, y0, y1) do { \\
    if (__builtin_constant_p((T)(y0)) && __builtin_constant_p((T)(y1))) BANJO_HOT_STORE_D_##W(r, d, (((u64)(T)(y0)) << (8 * sizeof(T))) | (u64)(T)(y1)); \\
    else { BANJO_HOT_STORE_D_##B(r, d, y0); BANJO_HOT_STORE_D_##B(r, (d) + (int)sizeof(T), y1); } } while (0)
#endif'''
#endif'''
def i837_neighbour_constant_stores(root):
    """Two stores next to each other in the code and in the memory, of values GCC knows (a zeroed register, mostly), as one store of twice the
    width. Exact: the same bytes; nothing stands between the two, so no other thread was promised to see one without the other."""
    _macro(root, _STORE_RUN); NX = {'U8': ('u8', 'U16', 1), 'U16': ('u16', 'U32', 2), 'U32': ('u32', 'U64', 4)}
    def f(L):
        out = []; i = 0; n = 0
        while i < len(L):
            a = _RUNST.match(L[i]); j = i + 1
            while a and j < len(L) and NOP.match(L[j]) and 's.Hit' not in L[j]: j += 1
            b = _RUNST.match(L[j]) if a and j < len(L) else None
            if b and a.group(2) == b.group(2) and a.group(4) == b.group(4) and abs(int(a.group(5)) - int(b.group(5))) == NX[a.group(2)][2]:
                lo, hi = (a, b) if int(a.group(5)) < int(b.group(5)) else (b, a); t, w, z = NX[a.group(2)]
                out.append('%sREX_STORE_RUN2(%s, %s, %s, %s.u32, %s, %s, %s);' % (a.group(1), t, w, a.group(2), a.group(4), lo.group(5), lo.group(6), hi.group(6)))
                if a.group(3) or b.group(3): out.append('%sREX_CARD((u32)(%s.u32) + (u32)(%s));' % (a.group(1), a.group(4), lo.group(5)))
                n += 1; i = j + 1; continue
            out.append(L[i]); i += 1
        return out, n
    print('i837_neighbour_constant_stores: %d places' % each_body(root, f))
_AI = re.compile(r'^\s*((?:l_|ll_)?r\d+)\.s64 = ((?:l_|ll_)?r\d+)\.s64 \+ (-?\d+);\s*$')
def i841_loop_barrier_no_volatile(root):
    """The loop barrier (an empty asm that says all guest memory may have changed, so that a loop loads again) without `volatile`: the memory it
    names keeps it in place and keeps every guest load behind it a new load; only what it says nothing about (registers, addresses) may cross."""
    print('i841_loop_barrier_no_volatile: %d places' % _sub(PCH(root), '#define REX_LOOP_BARRIER() __asm__ __volatile__("" : "+m"(', '#define REX_LOOP_BARRIER() __asm__("" : "+m"('))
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
_ISCALL = re.compile(r'\bsub_[0-9A-F]{8}\(|\bREX_PROMOTED_CALL|\bRexCall|\b__imp__')
_TR1 = re.compile(r'^(\s*)REX_PF_TRAIL(\d?)\((.*)\);\s*$')
def _targs(m):
    """the entries' addresses, the site and the rest of a REX_PF_TRAILn line"""
    a = []; d = 0; c = ''
    for ch in m.group(3):
        if ch == ',' and d == 0: a.append(c.strip()); c = ''; continue
        d += (ch == '(') - (ch == ')'); c += ch
    a.append(c.strip()); k = int(m.group(2) or 1)
    return a[:k], a[k:]
def i858_trail_entries_of_a_stretch(root):
    """Two trail entries of one straight stretch (no label, call or jump between) in one statement at the second one's place: the ring's pointer is loaded, wrapped
    and stored once. The same entries in the same order; the reader, another thread, sees the first a few instructions later. Only where the first one's
    address still has its registers at the second place."""
    def f(L):
        if sum('REX_PF_TRAIL' in l for l in L) < 2: return L, 0
        L = list(L); n = 0; last = None; drop = set()
        for i, l in enumerate(L):
            m = _TR1.match(l)
            if m:
                a, r = _targs(m)
                if last is not None:
                    j, a0, r0, regs = last
                    if len(a0) + len(a) <= 4 and r0[-1] == r[-1] == '0':  # (port 1850: one on trial keeps its own statement and with it its mark)
                        L[i] = '%sREX_PF_TRAIL%d(%s, %s);' % (m.group(1), len(a0) + len(a), ', '.join(a0 + a), ', '.join(r)); drop.add(j); n += 1; a = a0 + a
                last = (i, a, r, set(re.findall(r'\b(?:l_|ll_|t_)?r\d+\b|\bea\b|\btemp\b', ' '.join(a)))); continue
            if LABEL.match(l) or ' goto ' in l or _ISCALL.search(l) or re.match(r'^\s*(?:switch|case|default|return|if \(REX_PROM|\{|\}|#)', l) or 'REX_PF_FAN' in l or 'REX_PF_RUN' in l: last = None; continue
            if last is not None:
                w = re.match(r'^\s*((?:l_|ll_|t_)?r\d+|ea|temp)(?:\.\w+)? = ', l)
                if (w and w.group(1) in last[3]) or 'REX_LOOP_' in l or (not w and re.search(r'\b(?:%s)(?:\.\w+)? = ' % '|'.join(map(re.escape, last[3])), l)): last = None
        return [l for i, l in enumerate(L) if i not in drop], n
    print('i858_trail_entries_of_a_stretch: %d places' % each_body(root, f))
_NM = re.compile(r'\b(?:l_|ll_|t_)?[rf]\d+\b'); _DEFN = re.compile(r'^\s*((?:l_|ll_|t_)?[rf]\d+)\.(?:u64|s64|f64) = (.*)$'); _GTO = re.compile(r'\bgoto (loc_\w+)')
def _liveness(L):
    """live names at the end of every basic block: (block start lines, live-out set per block start), names of locals only; a line that is no plain register assignment reads all it names"""
    lab = {}; heads = {0}
    for i, l in enumerate(L):
        m = LABEL.match(l)
        if m: lab[m.group(1)] = i; heads.add(i)
        if 'goto ' in l or l.lstrip().startswith('return') or 'switch' in l: heads.add(i + 1)
    H = sorted(h for h in heads if h < len(L)); nxt = {h: (H[k + 1] if k + 1 < len(H) else len(L)) for k, h in enumerate(H)}
    use = {}; de = {}; suc = {}
    for h in H:
        u = set(); d = set(); s = set(); e = nxt[h]; fall = True
        for i in range(h, e):
            c = L[i]
            if '//' in c: c = c.split('//')[0]
            m = _DEFN.match(c)
            r = _NM.findall(m.group(2) if m else c)
            for x in r:
                if x not in d: u.add(x)
            if m: d.add(m.group(1))
            if 'goto ' in c:
                for g in _GTO.findall(c):
                    if g in lab: s.add(lab[g])
                if i == e - 1 and c.lstrip().startswith('goto '): fall = False
            if i == e - 1 and c.lstrip().startswith('return'): fall = False
        if fall and e < len(L): s.add(e)
        use[h] = u; de[h] = d; suc[h] = s
    li = {h: set(use[h]) for h in H}; ch = True
    while ch:
        ch = False
        for h in reversed(H):
            o = set()
            for s in suc[h]: o |= li[s]
            z = o - de[h] | use[h]
            if len(z) != len(li[h]): li[h] = z; ch = True
    out = {}
    for h in H:
        o = set()
        for s in suc[h]: o |= li[s]
        out[h] = o
    return H, nxt, out
_HARD = re.compile(r'REX_GUEST_|SYNC|EIEIO|__sync|volatile|\breserved\.|REX_TRAP|_sub_|REX_CALL|REX_PROMOTED|REX_TINY|BARRIER|INTERLOCK|REX_SKIP|ctx, base|Native')
_RZP = re.compile(r'\b(?!(?:l_|ll_)?r1\.)\w+(?:\.\w+)? = [^;]*\b(?:l_|ll_)?r1\.[su](?:32|64) (?:\+ -|- )\d')
_RZS = re.compile(r'^\s*BANJO_HOT_STORE_D_(U64|U32)\(REX_R1\(((?:l_|ll_)?r1)\.u32\), -(\d+), [^;{}]*\);\s*$')
def i875b_overwritten_scratch_store(root):
    """A store below the guest stack pointer (the scratch slot of an int-to-float conversion: std r, -16(r1) whose lfd takes the register already) that the same straight
    stretch overwrites, with no branch, call or load of that slot between: only the last one stays. What lies below r1 belongs to nobody else, and the slot
    ends with the same value. (875 was wrong in 1 body: lvlx / lvrx read such slots through registers made as r1 - 72. A body that takes the address of anything below r1 is left alone.)"""
    def f(L):
        if any(_RZP.search(l) for l in L): return L, 0
        L = list(L); n = 0; W = {'U64': 8, 'U32': 4}; pend = {}
        for i, l in enumerate(L):
            if NOP.match(l): continue
            if LABEL.match(l) or 'goto' in l or 'return' in l or _HARD.search(l) or 'switch' in l: pend = {}; continue
            m = _RZS.match(l)
            if m:
                o = -int(m.group(3)); w = W[m.group(1)]
                for (q, z), k in list(pend.items()):
                    if o <= q and q + z <= o + w: L[k] = '\t// (batch 9: a scratch slot written again below, nobody reads this one)'; n += 1; del pend[(q, z)]
                    elif not (q + z <= o or o + w <= q): del pend[(q, z)]
                pend[(o, w)] = i; continue
            if pend and re.search(r'\br1\b|(?:l_|ll_)r1\b', l):
                if re.match(r'^\s*(?:l_|ll_)?r\d+\.s64 = (?:l_|ll_)?r1\.s64 \+ \d+;', l) and not re.match(r'^\s*(?:l_|ll_)?r1\.', l): continue
                g = re.findall(r'\((?:REX_R1\()?(?:l_|ll_)?r1\.u32\)?, (-?\d+)', l); s = re.sub(r'\((?:REX_R1\()?(?:l_|ll_)?r1\.u32\)?, -?\d+', '', l)
                if re.search(r'(?:\b|l_|ll_)r1\b', s) or not g: pend = {}; continue
                pend = {k: v for k, v in pend.items() if all(int(x) >= k[0] + k[1] or int(x) + 16 <= k[0] for x in g)}
        return L, n
    print('i875b_overwritten_scratch_store: %d places' % each_body(root, f))
def _ALN(m): return 1 if '_U8' in m else 2 if '_U16' in m else 8 if '64' in m else 4
_REG = r'((?:l_|ll_|t_)?r\d+)'
_ACCD = r'(\b(?:REX_LOAD_D_\w+|BANJO_HOT_STORE_D_\w+|REX_SILENT_D_\w+|REX_CHANGED_D_\w+)\()%s\.u32, (-?\d+)'
_ACCP = r'\b(REX_LOAD_|BANJO_HOT_STORE_)(U8|U16|U32|U64|F32|F64|F64ANY|F32BE|F64BE|F32ANY)(_C)?\(%s\.u32([,)])'
_CARD1 = r'REX_CARD\(\(u32\)\(%s\.u32\) \+ \(u32\)\((-?\d+)\)\)'
def i838b_address_constant_in_displacement(root):
    """`X = Y + K` whose only uses, up to X's next value or its death at the end of the block, are addresses made of X: the accesses take Y and K + d (and their cards the same
    sum), the addition goes. X = Y + K points into mapped memory, so Y + K does not wrap for the accesses that are made."""
    def f(L):
        if not any(_AI.match(l) for l in L): return L, 0
        import bisect
        H, nxt, out = _liveness(L); L = list(L); n = 0; dead = set()
        for i, l in enumerate(L):
            m = _AI.match(l)
            if not m or m.group(1) == m.group(2) or not 0 < int(m.group(3)) < 16384 or m.group(2)[-2:] == 'r1' and m.group(2) in ('r1', 'l_r1', 'll_r1') or m.group(1) in ('r1', 'l_r1', 'll_r1'): continue
            x, y, k = m.group(1), m.group(2), int(m.group(3)); rx = re.compile(_ACCD % x); rp = re.compile(_ACCP % x); rc = re.compile(_CARD1 % x)
            h = H[bisect.bisect_right(H, i) - 1]; e = nxt[h]; E = {}; ok = None
            for j in range(i + 1, e):
                q = L[j]; code = q.split('//')[0]
                if j in dead or not (_easyw(q) or NOP.match(q) or code.lstrip().startswith('if (') and ' goto ' in code) and re.search(r'\b(?:%s|%s)\b' % (x, y), code): ok = False; break
                if x in _SH[0] and _silent(code) or y in _touched(code): ok = False; break
                if x not in code and y not in code: continue
                w = _writes(q) if _easyw(q) else ()
                t = rx.sub(lambda a: '%s%s.u32, %d' % (a.group(1), y, int(a.group(2)) + k), code)
                t = rp.sub(lambda a: '%sD_%s%s(%s.u32, %d%s' % (a.group(1), a.group(2), a.group(3) or '', y, k, a.group(4)), t)
                t = rc.sub(lambda a: 'REX_CARD((u32)(%s.u32) + (u32)(%d))' % (y, int(a.group(1)) + k), t)
                body = re.sub(r'^\s*%s\.\w+ = ' % x, '', t) if x in w else t
                if re.search(r'\b%s\b' % x, body): ok = False; break
                if t != code:
                    if any(not 0 <= int(b) < 32760 for b in re.findall(r'\b%s\.u32, (-?\d+)' % y, t)) or any((int(d) & (_ALN(a) - 1)) for a, d in re.findall(r'\b(\w+_D_\w+)\(%s\.u32, (\d+)' % y, t)): ok = False; break
                    E[j] = t
                if x in w: ok = True; break
                if y in w: ok = False; break
            if ok is None: ok = x not in out[h]
            if ok and E:
                for j, t in E.items(): L[j] = t.rstrip()
                L[i] = re.match(r'\s*', l).group(0) + '// (batch 9: %s = %s + %d, in the displacements)' % (x, y, k); dead.add(i); n += 1
        return L, n
    print('i838b_address_constant_in_displacement: %d places' % each_body(root, f))
_ULD = '''#if !defined(REX_LOAD_UNALIGNED_D)  // batch 9: 16 bytes at a register plus a displacement, from the pointer the register's other accesses use
#if defined(_WIN32) || !defined(__aarch64__)
#define REX_LOAD_UNALIGNED_D(r, d) REX_LOAD_UNALIGNED((u32)(r) + (u32)(d))
#else
#define REX_LOAD_UNALIGNED_D(r, d) REX_BSWAP128(simde_mm_loadu_si128((const simde__m128i*)(REX_ADDR_D(REX_R1(r), d))))
#endif
#endif'''
#if defined(_WIN32) || !defined(__aarch64__)
#define REX_LOAD_UNALIGNED_D(r, d) REX_LOAD_UNALIGNED((u32)(r) + (u32)(d))
#else
#define REX_LOAD_UNALIGNED_D(r, d) REX_BSWAP128(simde_mm_loadu_si128((const simde__m128i*)(REX_ADDR_D(REX_R1(r), d))))
#endif
#endif'''
_UN = re.compile(r'REX_LOAD_UNALIGNED\(' + r'((?:l_|ll_|t_)?r\d+|temp)\.u32(?: ([-+]) (\d+)u?)?\)')
_TMPA = re.compile(r'^\s*temp\.u32 = ' + _REG + r'\.u32(?: \+ (\d+)u|(?: \+ ' + _REG + r'\.u32))?;')
def i895_unaligned_vectors_share_pointer(root):
    """The unaligned 16-byte loads of a straight stretch that lie at constant distances from one register use the register's pointer, each with its distance in the instruction (two
    neighbours can then be one ldp q, q); each made its own 32-bit sum and its own sum with the base. All sixteen bytes are read in both forms, from mapped memory, so no sum wraps."""
    _macro(root, _ULD)
    def f(L):
        if not any('REX_LOAD_UNALIGNED(' in l for l in L): return L, 0
        L = list(L); n = 0; t = None
        for i, l, st in _states(L):
            if LABEL.match(l): t = None; continue
            m = _TMPA.match(l)
            if m:
                k = int(m.group(2) or 0); r = m.group(1)
                if m.group(3):
                    a, b = _cv(st, m.group(1)), _cv(st, m.group(3)); t = None
                    if b[0] == ('k',) and b[1] < 16384: t = (m.group(1), b[1])
                    elif a[0] == ('k',) and a[1] < 16384: t = (m.group(3), a[1])
                else: t = (r, k)
                continue
            if 'temp.u32 = ' in l: t = None
            def rep(m):
                nonlocal n
                k = int(m.group(3) or 0) * (-1 if m.group(2) == '-' else 1); r = m.group(1)
                if r == 'temp':
                    if t is None: return m.group(0)
                    r, k = t[0], t[1] + k
                if not (0 <= k < 65536 and k % 16 == 0 or -256 <= k < 256): return m.group(0)
                n += 1; return 'REX_LOAD_UNALIGNED_D(%s.u32, %d)' % (r, k)
            q = _UN.sub(rep, l)
            if q != l: L[i] = q
            if t and _easyw(l) and t[0] in _writes(l): t = None
            elif not _easyw(l) and not NOP.match(l) and re.search(r'\b%s\b' % (t[0] if t else 'zz'), l) and 'simde_mm_' not in l and 'REX_PF' not in l: t = None
        return L, n
    print('i895_unaligned_vectors_share_pointer: %d places' % each_body(root, f))
_STEP = re.compile(r'^\s*' + _REG + r'\.s64 = ' + _REG + r'\.s64 \+ (-?\d+);\s*$')
def i896_step_behind_its_use(root):
    """A pointer is stepped and then used with the step taken off again (`addi r11,r11,4; lwz r9,-4(r11)`): the step goes behind that access, which then uses the register as it is:
    one sum less, and the pointer that the accesses in front of the step made is used again. The same address, the same order of accesses."""
    dx = re.compile(r'\b((?:REX_LOAD_|BANJO_HOT_STORE_|REX_SILENT_|REX_CHANGED_)D_\w+)\((REX_R1\()?%s\.u32(\))?, (-?\d+)')
    def f(L):
        L = list(L); n = 0; i = 0
        while i < len(L):
            m = _STEP.match(L[i])
            if not m or m.group(1) != m.group(2) or m.group(1) in ('r1', 'l_r1', 'll_r1'): i += 1; continue
            x, k = m.group(1), int(m.group(3)); rx = re.compile(r'\b((?:REX_LOAD_|BANJO_HOT_STORE_|REX_SILENT_|REX_CHANGED_)D_\w+)\(%s\.u32, (-?\d+)' % x)
            ru = re.compile(r'\bREX_LOAD_UNALIGNED\(%s\.u32 - (\d+)u?\)' % x); E = {}; last = None
            for j in range(i + 1, min(i + 40, len(L))):
                q = L[j]; code = q.split('//')[0]
                if x not in code:
                    if LABEL.match(q) or 'goto ' in code or not (_easyw(q) or NOP.match(q) or 'simde_mm_store_' in code and 'Note' not in code): break
                    continue
                t = rx.sub(lambda a: '%s(%s.u32, %d' % (a.group(1), x, int(a.group(2)) + k), code)
                t = ru.sub(lambda a: 'REX_LOAD_UNALIGNED(%s.u32)' % x if int(a.group(1)) == k else a.group(0) if False else 'REX_LOAD_UNALIGNED(%s.u32 + %du)' % (x, k - int(a.group(1))), t)
                if t == code: break
                left = re.sub(r'\w+_D_\w+\(%s\.u32, -?\d+|REX_LOAD_UNALIGNED\(%s\.u32(?: \+ -?\d+u)?\)' % (x, x), '', t)
                if re.search(r'\b%s\b' % x, left) or 'goto ' in code: break
                ds = [int(b) for b in re.findall(r'_D_\w+\(%s\.u32, (-?\d+)' % x, t)]
                if any(d < 0 for d in ds) or 'u)' in t and re.search(r'%s\.u32 \+ -' % x, t): break
                E[j] = t
                if x in (_writes(q) if _easyw(q) else ()): break
                neg = [int(b) for b in re.findall(r'_D_\w+\(%s\.u32, (-\d+)' % x, code)] + [1 for _ in ru.findall(code)]
                if neg: last = j
            if last is None: i += 1; continue
            s = L[i]
            for j, t in E.items():
                if j <= last: L[j] = t.rstrip()
            L[i:last + 1] = L[i + 1:last + 1] + [s]; n += 1; i += 1
        return L, n
    print('i896_step_behind_its_use: %d places' % each_body(root, f))
_CEA = re.compile(r'^\s*ea = \(?((?:l_|ll_|t_)?r\d+)\.u32(?: \+ (?:((?:l_|ll_|t_)?r\d+)\.u32|(-?\d+)u?))?\)?(?: & ~(?:0xF|15|127))?;\s*$')  # also '+ 16u', as idea 890 writes it
def _bbs(L):
    lab = {}; heads = {0}
    for i, l in enumerate(L):
        m = LABEL.match(l)
        if m: lab[m.group(1)] = i; heads.add(i)
        if 'goto ' in l or l.lstrip().startswith('return') or 'switch' in l: heads.add(i + 1)
    H = sorted(h for h in heads if h < len(L)); nxt = {h: (H[k + 1] if k + 1 < len(H) else len(L)) for k, h in enumerate(H)}; suc = {}
    for h in H:
        e = nxt[h]; s = set(); fall = True
        for i in range(h, e):
            for g in _GTO.findall(L[i].split('//')[0]):
                if g in lab: s.add(lab[g])
            if i == e - 1 and re.match(r'^\s*(?:goto |return)', L[i]): fall = False
        if fall and e < len(L): s.add(e)
        suc[h] = s
    return H, nxt, suc
def _switch_out(L, i, lab):
    """a switch's own ways out: the labels its cases jump to"""
    s = set()
    for j in range(i + 1, min(len(L), i + 4000)):
        for g in _GTO.findall(L[j].split('//')[0]):
            if g in lab: s.add(lab[g])
        if re.match(r'^\s*\}\s*$', L[j]): break
    return s
def _bbs(L):
    lab = {}; heads = {0}
    for i, l in enumerate(L):
        m = LABEL.match(l)
        if m: lab[m.group(1)] = i; heads.add(i)
        if 'goto ' in l or l.lstrip().startswith('return') or 'switch' in l: heads.add(i + 1)
    H = sorted(h for h in heads if h < len(L)); nxt = {h: (H[k + 1] if k + 1 < len(H) else len(L)) for k, h in enumerate(H)}; suc = {}
    for h in H:
        e = nxt[h]; s = set(); fall = True
        for i in range(h, e):
            for g in _GTO.findall(L[i].split('//')[0]):
                if g in lab: s.add(lab[g])
            if i == e - 1 and re.match(r'^\s*(?:goto |return)', L[i]): fall = False
            if 'switch' in L[i] and re.match(r'^\s*switch \(', L[i]): s |= _switch_out(L, i, lab)
        if fall and e < len(L): s.add(e)
        suc[h] = s
    return H, nxt, suc
def _silent(c):
    """does a line (without its comment) hand the reference registers on without naming them: a call, a return, a line with the context in it"""
    return bool(_SH[0]) and bool('ctx' in c or _OUTW.search(c) or 'return;' in c and not NOP.match(c))
def _liveness(L):
    """live names at the end of every basic block: (block start lines, live-out set per block start); a line that is no plain register assignment reads all it names, and a register that is a reference (a
    member's parameter, `PPCRegister& l_r4 = ctx.r4;`) is read by every call and every return as well"""
    H, nxt, suc = _bbs(L); use = {}; de = {}
    for h in H:
        u = set(); d = set()
        for i in range(h, nxt[h]):
            c = L[i]
            if '//' in c: c = c.split('//')[0]
            m = _DEFN.match(c)
            for x in _NM.findall(m.group(2) if m else c):
                if x not in d: u.add(x)
            if _silent(c): u |= _SH[0] - d
            if m: d.add(m.group(1))
        if not suc[h] or nxt[h] >= len(L): u |= _SH[0] - d
        use[h] = u; de[h] = d
    li = {h: set(use[h]) for h in H}; ch = True
    while ch:
        ch = False
        for h in reversed(H):
            o = set()
            for s in suc[h]: o |= li[s]
            z = o - de[h] | use[h]
            if len(z) != len(li[h]): li[h] = z; ch = True
    out = {}
    for h in H:
        o = set()
        for s in suc[h]: o |= li[s]
        out[h] = o
    return H, nxt, out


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


i896_step_behind_its_use = _keep_reset_guard(i896_step_behind_its_use)
i841_loop_barrier_no_volatile = _keep_reset_guard(i841_loop_barrier_no_volatile)
i858_trail_entries_of_a_stretch = _keep_reset_guard(i858_trail_entries_of_a_stretch)
i837_neighbour_constant_stores = _keep_reset_guard(i837_neighbour_constant_stores)
i875b_overwritten_scratch_store = _keep_reset_guard(i875b_overwritten_scratch_store)
i895_unaligned_vectors_share_pointer = _keep_reset_guard(i895_unaligned_vectors_share_pointer)
i838b_address_constant_in_displacement = _keep_reset_guard(i838b_address_constant_in_displacement)
i817_unaligned_load_no_wrap_test = _keep_reset_guard(i817_unaligned_load_no_wrap_test)

