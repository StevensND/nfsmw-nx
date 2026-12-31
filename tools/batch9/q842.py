"""tools/codegen_batch9.py: i842i (agent Q, 2026-12-27; every page its card: agent P); HOT comes from the runner."""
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
CARDS = lambda root: root + '/app/src/cpu/banjo_hot_card_runs.h'
COMMON = lambda root: root + '/app/src/cpu/banjo_hot_common.h'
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
CARD = re.compile(r'^\s*REX_CARD\((.*)\);\s*$')
STC = re.compile(r'^(\s*)BANJO_HOT_STORE_D_(U8|U16|U32|U64|F32ANY|F64BE|F32BE)_C\(((?:l_|ll_|t_)?r\d+)\.u32, (-?\d+), (.*)\);\s*$')
STX = re.compile(r'^(\s*)BANJO_HOT_STORE_(U8|U16|U32|U64|F32ANY|F32BE)_C\(((?:l_|ll_|t_)?r\d+)\.u32(?: \+ ((?:l_|ll_|t_)?r\d+)\.u32)?, (.*)\);\s*$')
UNSAFE = re.compile(r'ctx\.(?!r\d|f\d|v\d|cr\d|fpscr)|\b(?:sub_|f_sub_|__imp__|REX_CALL|REX_PROMOTED|REX_TINY|reserved|REX_INTERLOCKED|REX_GUEST_CAS|__sync|lwsync|REX_SYNC|REX_LOOP_BARRIER|asm|volatile|goto|return|case|switch|REX_LOOP|REX_CARD_FLUSH|s\.Open)\b')
_CARDS_N = '''#if !defined(REX_CARDS2)  // batch 9: neighbouring store cards looked at together, one branch (they are nearly always all zero)
#if defined(__SWITCH__) && defined(REX_CARD_STRAIGHT) && defined(REX_QUIET_CARDS)
#define REX_CARD_BYTE_(ea) (*(volatile const u8*)(base + (uint64_t((u32)(ea)) >> 12)))
#define REX_CARD_MARK_COLD_(ea) __asm__ volatile("adr x17, 1f\\n\\tb RexQuietCardMark_%w0\\n1:" : : "r"((u32)(ea)), "m"(*(const unsigned char(*)[])base) : "x16", "x17")
#define REX_CARDS2(a, b) do { const u32 rex_c1_ = (u32)(a), rex_c2_ = (u32)(b); if (__builtin_expect((REX_CARD_BYTE_(rex_c1_) | REX_CARD_BYTE_(rex_c2_)) != 0, 0)) { REX_CARD_MARK_COLD_(rex_c1_); REX_CARD_MARK_COLD_(rex_c2_); } } while (0)
#define REX_CARDS3(a, b, c) do { const u32 rex_c1_ = (u32)(a), rex_c2_ = (u32)(b), rex_c3_ = (u32)(c); if (__builtin_expect((REX_CARD_BYTE_(rex_c1_) | REX_CARD_BYTE_(rex_c2_) | REX_CARD_BYTE_(rex_c3_)) != 0, 0)) { REX_CARD_MARK_COLD_(rex_c1_); REX_CARD_MARK_COLD_(rex_c2_); REX_CARD_MARK_COLD_(rex_c3_); } } while (0)
#define REX_CARDS4(a, b, c, d) do { const u32 rex_c1_ = (u32)(a), rex_c2_ = (u32)(b), rex_c3_ = (u32)(c), rex_c4_ = (u32)(d); if (__builtin_expect((REX_CARD_BYTE_(rex_c1_) | REX_CARD_BYTE_(rex_c2_) | REX_CARD_BYTE_(rex_c3_) | REX_CARD_BYTE_(rex_c4_)) != 0, 0)) { REX_CARD_MARK_COLD_(rex_c1_); REX_CARD_MARK_COLD_(rex_c2_); REX_CARD_MARK_COLD_(rex_c3_); REX_CARD_MARK_COLD_(rex_c4_); } } while (0)
#else
#define REX_CARDS2(a, b) do { REX_CARD(a); REX_CARD(b); } while (0)
#define REX_CARDS3(a, b, c) do { REX_CARD(a); REX_CARD(b); REX_CARD(c); } while (0)
#define REX_CARDS4(a, b, c, d) do { REX_CARD(a); REX_CARD(b); REX_CARD(c); REX_CARD(d); } while (0)
#endif
#endif'''
_CARD_RD = re.compile(r'^\(u32\)\(((?:l_|ll_|t_)?r\d+|rex_cd\d+)(?:\.u32)?\)(?: \+ \(u32\)\((?:0 \+ )?(-?\d+)\))?$')
def _card_parts(e):
    """(register, displacement) of a card's address, or None"""
    m = _CARD_RD.match(e.strip())
    return (m.group(1), int(m.group(2) or 0)) if m else None
@functools.lru_cache(1 << 18)
def _split_store(l):
    """(the store without its card, the card's address) of a carded store, or None"""
    m = STC.match(l)
    if m: return '%sBANJO_HOT_STORE_D_%s(%s.u32, %s, %s);' % m.groups(), '(u32)(%s.u32) + (u32)(%s)' % (m.group(3), m.group(4))
    m = STX.match(l)
    if m:
        a = m.group(3) + '.u32' + (' + %s.u32' % m.group(4) if m.group(4) else '')
        return '%sBANJO_HOT_STORE_%s(%s, %s);' % (m.group(1), m.group(2), a, m.group(5)), '(u32)(%s)' % a
    m = CARD.match(l)
    if m: return None, m.group(1)
    return None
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
_CMD = re.compile(r'\bf_sub_([0-9A-F]{8})\((.*)\)\s*\{\s*$')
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
def _transparent(lines, wide=False):
    """members a card may sink past: straight or branching forward only, no call out, no order for other threads; {address: which parameters it writes}"""
    D = {}
    for a, b in bodies(lines):
        m = _CMD.search(lines[a - 1])
        if m: D[m.group(1)] = ([x.strip().split(' ')[-1].lstrip('&') for x in m.group(2).split(',')][3:], lines[a:b])
    memo = {}
    def look(f, up):
        if f in memo: return memo[f]
        if f not in D or f in up: return None
        ps, L = D[f]; seen = set(); w = set(); ok = True
        for l in L:
            q = LABEL.match(l)
            if q: seen.add(q.group(1))
            m = _CMEM.match(l)
            if m:
                t = look(m.group(1), up | {f})
                if t is None: ok = False; break
                w |= {x for x, y in zip([x.strip() for x in m.group(2).split(',')][1:], t) if y} | set(re.findall(r'(\w+) = ctx\.', m.group(3)))
                continue
            if wide and _easyw(l):
                w |= set(re.findall(r'\b((?:l_|ll_|t_)?[rfv]\d+)(?:\.\w+)? = (?!=)', l)) | set(re.findall(r'REX_LOOP_OUT\(\w+, (\w+)\)', l)); continue
            u = l.replace('if (s.Stopped()) return;', '').replace('REX_CARD_FLUSH();', '')
            u = re.sub(r'\bgoto (\w+);', lambda g: 'goto_loop' if g.group(1) in seen else '', u); u = re.sub(r'\breturn;', '', u)
            if 'goto_loop' in u or UNSAFE.search(u) or re.search(r'\b(?:f_)?sub_[0-9A-F]{8}\(|::banjo|::katamari|^\s*(?:switch|for|while)|ctx\.lr\b|REX_DEAD_LR', u): ok = False; break
            w |= set(re.findall(r'\b((?:l_|ll_|t_)?[rfv]\d+)(?:\.\w+)? = (?!=)', u)) | set(re.findall(r'REX_LOOP_OUT\(\w+, (\w+)\)', u)) | set(re.findall(r'(\w+)\.u8, ', u))
        memo[f] = [p in w for p in ps] if ok else None
        return memo[f]
    for f in list(D): look(f, set())
    return {f: t for f, t in memo.items() if t is not None}
_STEA = re.compile(r'^(\s*)BANJO_HOT_STORE_(U8|U16|U32|U64|F32ANY|F32BE)_C\(ea, (.*)\);\s*$')
def _split2(l, st, vec):
    """(line without its card, value of the card's address) or None"""
    if l.lstrip().startswith('REX_CHAIN'): return None
    m = _CVEC.match(l)
    if m: return (m.group(1) + m.group(2), _cv(st, 'ea')) if vec else None
    m = _STEA.match(l)
    if m: return '%sBANJO_HOT_STORE_%s(ea, %s);' % m.groups(), _cv(st, 'ea')
    sp = _split_store(l)
    if not sp: return None
    q = _card_parts(sp[1])
    if q: v = _cv(st, q[0]); return sp[0], (v[0], v[1] + q[1])
    m = re.match(r'^\(u32\)\(((?:l_|ll_|t_)?r\d+)\.u32 \+ ((?:l_|ll_|t_)?r\d+)\.u32\)$', sp[1])
    if m:
        a, b = _cv(st, m.group(1)), _cv(st, m.group(2))
        if b[0] == ('k',): return sp[0], (a[0], a[1] + b[1])
        if a[0] == ('k',): return sp[0], (b[0], a[1] + b[1])
    if sp[1].strip() == 'ea': return sp[0], _cv(st, 'ea')
    return None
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
def _each_file(root, fn, wide=False):
    """fn(list of the body's lines, transparent members of the file) -> (new list, places)"""
    tot = 0
    for p in HOT(root):
        s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'; L = s.split(nl); T = _transparent(L, wide); out = []; at = 0; ch = 0
        for a, b in bodies(L):
            _SH[0] = _refs(L[a - 1], L[a:b]); _AR[0] = None; r, k = fn(L[a:b], T)
            if k: out += L[at:a] + r; at = b; ch += k
        if ch: wr(p, nl.join(out + L[at:])); tot += ch
    return tot
_SPAN_DEF = '''#if !defined(REX_CARD_SPAN)  // batch 9: the cards of a whole range [lo, end) at once. A card counts for its page and the next one: one look for up to 4 KB, the rest out of the way.
[[gnu::always_inline]] static inline void rex_card_span_(uint8_t* base, u32 lo, u32 end) {
#define REX_CARD_SPAN(lo, end) rex_card_span_(base, (u32)(lo), (u32)(end))
  const u32 pages = (u32)(end - lo) >> 12;
  if (__builtin_expect((*(volatile const u8*)(base + (uint64_t(lo) >> 12)) | pages) != 0, 0)) {
    if ((int32_t)(end - lo) >= 0) {
      u32 page = lo >> 12; const u32 last = end >> 12;
      do { REX_CARD(page << 12); page += 2; } while (page <= last);
    }
  }
}
#endif'''
#endif'''
_STW = re.compile(r'BANJO_HOT_STORE_(?:D_)?(U8|U16|U32|U64|F32ANY|F32BE|F64BE)')
_STWN = {'U8': 0, 'U16': 1, 'U32': 3, 'U64': 7, 'F32ANY': 3, 'F32BE': 3, 'F64BE': 7}
_INC = re.compile(r'^\s*((?:l_|ll_|t_)?r\d+)\.(?:s64|u64|u32) = \1\.(?:s64|u64|u32) ([+-]) (-?\d+);\s*(?://.*)?$')
_STX2 = re.compile(r'^\(u32\)\(((?:l_|ll_|t_)?r\d+)\.u32 \+ ((?:l_|ll_|t_)?r\d+)\.u32\)$')
def _loop_cards(L):
    """a loop without a call whose stores walk with constant steps: its cards are looked at once, behind the loop, for the range it walked"""
    lab = {}; uses = {}
    for i, l in enumerate(L):
        m = LABEL.match(l)
        if m: lab[m.group(1)] = i
        for t in _CALLED.findall(l): uses.setdefault(t, []).append(i)
    cand = [(s, uses[t][0]) for t, s in lab.items() if len(uses.get(t, [])) == 1 and uses[t][0] > s and _BR.match(L[uses[t][0]])]
    if not cand: return L, 0
    VI = _flowvals(L); ins = {}; rep = {}; tot = 0; done = []; decl = []
    def where(s, e, r, r2):
        """(line in front of which the look goes, line in front of which the start is taken): behind the fall-through's s.Hit, so that its cost is not the loop's"""
        if e + 1 >= len(L): return e + 1, s
        m = LABEL.match(L[e + 1])
        if not m: return (e + 2 if L[e + 1].lstrip().startswith('s.Hit(') else e + 1), s
        js = uses.get(m.group(1), [])
        if e + 2 >= len(L) or not L[e + 2].lstrip().startswith('s.Hit(') or not js or not all(j < s and _BR.match(L[j]) for j in js): return e + 1, s
        j = min(js)
        for i in range(j, s):
            if LABEL.match(L[i]) or 'return;' in L[i].replace('if (s.Stopped()) return;', '') or _GO.match(L[i]) or 'REX_LOOP_LOCAL' in L[i]: return e + 1, s
            if i != j and i not in js and (set(_cstep(L[i], i, {}, None)) & {r, r2} or UNSAFE.search(L[i])): return e + 1, s
        return e + 3, j
    for s, e in sorted(cand, key=lambda x: x[1] - x[0]):
        if any(s < b and a < e for a, b in done): continue
        ok = True; cond = []; inner = {q: i for q, i in lab.items() if s < i < e}
        for i in range(s + 1, e):
            l = L[i]; q = _BR.match(l) or _GO.match(l); m = LABEL.match(l)
            if m:
                if any(not s < u < i for u in uses.get(m.group(1), [])): ok = False; break
                continue
            if re.match(r'^\s*REX_LOOP_BARRIER(?:_W)?\(\);\s*$', l): continue
            if q:
                x = q.group(q.lastindex)
                if x not in inner or inner[x] <= i: ok = False; break
                cond.append((i, inner[x], bool(_GO.match(l)))); continue
            if not (_easy(l) or _CEA.match(l) or _CEB.match(l) or _CUP.match(l) or _CVEC.match(l) or _split2(l, {}, True)): ok = False; break
        if not ok: continue
        written = set(); incs = {}; other = set()
        for i in range(s + 1, e):
            w = set(_cstep(L[i], i, {}, None)); written |= w; m = _INC.match(L[i])
            if m: incs.setdefault(m.group(1), []).append(int(m.group(3)) if m.group(2) == '+' else -int(m.group(3)))
            else: other |= w
        inv = {x: v for x, v in VI.get(s, {}).items() if v[0] == ('k',) and x not in written}
        heads = set(inner.values()); st = dict(inv); C = []; bs = dict(inv); blk = []
        def close():
            for i, sp, a2, b2, u in blk: C.append((i, sp, a2, b2, dict(bs), u))
            blk.clear()
        for i in range(s + 1, e):
            l = L[i]
            if i in heads or _BR.match(l) or _GO.match(l):
                close(); bs.clear(); bs.update(inv)
                if i in heads:
                    for a, b, g in cond:
                        if b == i:
                            for j in range(a, b):
                                for x in _cstep(L[j], j, {}, None): st[x] = (('d', i, x), 0)
                continue
            sp = _split2(l, st, True); sb = _split2(l, bs, True)
            if not sp and not sb:
                q = _split_store(l) if not l.lstrip().startswith('REX_CHAIN') else None  # register + register that stays the same in the loop
                m = _STX2.match(q[1]) if q else None
                if m:
                    a, b = m.groups()
                    if a not in written: a, b = b, a
                    if a in incs and a not in other and b not in written: blk.append((i, q[0], None, _cv(bs, a) + (b,), any(a_ < i < b_ for a_, b_, g in cond)))
                    continue
            if sp: blk.append((i, sp[0], sp[1], sb[1], any(a < i < b for a, b, g in cond))); continue
            st.update(_cstep(l, i, st, None)); bs.update(_cstep(l, i, bs, None))
        close(); G = {}
        for i, sp, whole, part, end, u in C:
            m = _STW.search(L[i]); w = 15 if 'simde' in L[i] else 127 if 'DCBZ' in L[i] else _STWN[m.group(1)] if m else 7
            # the whole round: the register moves by a constant each time and the store is made each time
            if whole is not None and not u and whole[0][0] == 'in':
                r = whole[0][1]; v = _cv(st, r)
                if r != 'ea' and v[0] == whole[0] and 0 < abs(v[1]) <= 4096:
                    G.setdefault((r, None), []).append((i, sp, whole[1], v[1], w)); continue
            # its own stretch: the register only ever steps one way in the loop, and steps in the stretch of the store
            if part is not None and part[0][0] == 'in' and part[0][1] in incs and part[0][1] not in other:
                r = part[0][1]; v = end.get(r)
                if v and v[0] == part[0] and v[1] and abs(v[1]) <= 4096 and all((x > 0) == (v[1] > 0) for x in incs[r]):
                    G.setdefault((r, part[2] if len(part) > 2 else None), []).append((i, sp, part[1], v[1], w))
        for (r, r2), W in sorted(G.items(), key=str):
            up = W[0][3] > 0
            if any((c > 0) != up for i, sp, d, c, w in W): continue
            if up: lo = min(d for i, sp, d, c, w in W); hi = max(d - c + w + 1 for i, sp, d, c, w in W)
            else: lo = min(d - c for i, sp, d, c, w in W); hi = max(d + w + 1 for i, sp, d, c, w in W)
            if max(d for i, sp, d, c, w in W) - min(d for i, sp, d, c, w in W) > 4000: continue
            if up: hi = max(hi, lo)
            v = 'rex_ls%d_%s' % (s, r); x = ' + (u32)(%s.u32)' % r2 if r2 else ''
            if v not in decl: ins.setdefault(s, []).append('\t%s = %s.u32;' % (v, r)); decl.append(v)
            a, b = ('%s + (u32)(%d)' % (v, lo), '(u32)(%s.u32) + (u32)(%d)' % (r, hi)) if up else ('(u32)(%s.u32) + (u32)(%d)' % (r, lo), '%s + (u32)(%d)' % (v, hi))
            w_, at_ = where(s, e, r, r2)
            if at_ != s: ins.setdefault(at_, []).append('\t%s = %s.u32;' % (v, r))
            ins.setdefault(w_, []).append('\tREX_CARD_SPAN(%s%s, %s%s);' % (a, x, b, x)); tot += 1
            for i, sp, d, c, w in W: rep[i] = sp
            if (s, e) not in done:
                done.append((s, e))
                if not any('REX_LOOP_BARRIER' in L[i] for i in range(s + 1, e)): ins.setdefault(s + 1, []).append('\tREX_LOOP_BARRIER();')  # (as the card's own asm did: GCC neither unrolls nor peels it)
    if not tot: return L, 0
    out = ['\t[[maybe_unused]] u32 ' + ', '.join('%s = 0' % v for v in decl) + ';']
    for i, l in enumerate(L):
        out += ins.get(i, [])
        if i in rep:
            if rep[i]: out.append(rep[i])
        else: out.append(l)
    return out, tot
def i815b_loop_cards_at_exit(root):
    """A loop that calls nothing and whose stores move by a constant each time round: no card inside, one look at the walked range behind the loop."""
    _macro(root, _SPAN_DEF); print('i815b_loop_cards_at_exit: %d places' % each_body(root, _loop_cards))
_CRR = re.compile(r'^\s*if \(([^;{}]*)\) return;\s*$')
_CALLM = re.compile(r'\bf_sub_([0-9A-F]{8})\(ctx, base, s((?:, [\w.]+)*), rex_card_run\);')
_RR = r'(?:l_|ll_|t_)?r\d+'
_LOUT = re.compile(r'^\s*REX_LOOP_(OUT|IN)\((\w+), (\w+)\);\s*$')
_LLOC = re.compile(r'^\s*REX_LOOP_LOCAL\((\w+), (\w+), (\w+)\);\s*$')
_PAGE0 = [False]
_NEAR = 240  # a store of up to 16 bytes that begins at most so far behind a card ends within kSpill (256) bytes of it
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
def _nc(ls): return sum(len(re.findall(r'_C\((?!ea)|REX_CARDS?\d?\((?!\(u32\)\([\w.]+\) \+ \(u32\)\(0 \+ )', l)) for l in ls)  # (a group's last store that needs no look of its own is none)
def _sinkw(L, group=4, hold=2, trans=None, edge=True, leave=None, me=None, enter=None, entered=False, xhold=0):
    """leave: {member: it hands its last card to its caller in rex_card_run}; me: this body's own member name when it does"""
    leave = leave or {}; enter = enter or set(); mine = me is not None and leave.get(me, False)
    n = len(L); lead = {0}; lab = {}
    def ends(l): return 'goto ' in l or 'return;' in l.replace('if (s.Stopped()) return;', '')
    for i, l in enumerate(L):
        m = LABEL.match(l)
        if m: lead.add(i); lab[m.group(1)] = i
        if ends(l): lead.add(i + 1)
    lead = sorted(x for x in lead if x < n); B = list(zip(lead, lead[1:] + [n])); at = {a: k for k, (a, b) in enumerate(B)}
    N = len(B); T = [None] * N; F = [None] * N; kind = [''] * N; vs = [[] for _ in B]
    for k, (a, b) in enumerate(B):
        l = L[b - 1]; m = _BR.match(l) or _BRC.match(l); g = _GO.match(l); c = _CRR.match(l)
        if 'if (s.Stopped()) return;' in l and not ends(l): c = None
        vs[k] = [at[lab[t]] for t in re.findall(r'goto (\w+);', l) if t in lab]
        nofall = g or re.search(r'\breturn;\s*\}?\s*$', _GOES_ON.sub('', l)) and ends(l) and not l.lstrip().startswith('if')
        if not nofall and k + 1 < N: vs[k].append(k + 1)
        if m and m.group(m.lastindex) in lab: kind[k] = 'br'; T[k] = at[lab[m.group(m.lastindex)]]; F[k] = k + 1 if k + 1 < N else None
        elif g and g.group(1) in lab: kind[k] = 'go'; T[k] = at[lab[g.group(1)]]
        elif c and ends(l): kind[k] = 'cr'; F[k] = k + 1 if k + 1 < N else None
        elif re.match(r'^\s*return;\s*$', l): kind[k] = 'ret'
        elif ends(l): kind[k] = 'x'
        elif k + 1 < N: kind[k] = 'fall'; F[k] = k + 1
        else: kind[k] = 'end'
    pred = [[] for _ in B]
    for k in range(N):
        for x in (T[k], F[k]):
            if x is not None: pred[x].append(k)
    head = {x for k, q in enumerate(vs) for x in q if x <= k} | {x for k, q in enumerate(vs) for x in q if x not in (T[k], F[k])}
    VI = [None] * N; VI[0] = {}; work = [0]; cnt = 0
    def step(l, i, st):
        m = _LOUT.match(l); q = _LLOC.match(l)
        if m: a, b = m.group(2), m.group(3); return {b: _cv(st, a)} if m.group(1) == 'OUT' else {a: _cv(st, b)}
        if q: return {q.group(2): (('d', i, q.group(2)), 0)}
        if _easyw(l) and not _easy(l): return {x: (('d', i, x), 0) for x in set(re.findall(r'^\s*(?:PPCRegister )?(' + _RR + r'|ea)\b(?:\.\w+)?(?: = |\{)', l))}
        new = _cstep(l, i, st, trans)
        if _CALLM.search(l): new['rex_card_run'] = (('d', i, 'rex_card_run'), 0)
        return new
    while work:
        cnt += 1
        if cnt > 40 * N + 200: return L, 0
        k = work.pop(0); st = dict(VI[k])
        for i in range(*B[k]): st.update(step(L[i], i, st))
        for y in vs[k]:
            if VI[y] is None: VI[y] = dict(st); work.append(y); continue
            o = VI[y]; r = {x: (_cv(o, x) if _cv(o, x) == _cv(st, x) else (('phi', y, x), 0)) for x in set(o) | set(st)}
            if r != o: VI[y] = r; work.append(y)
    known = [bool(pred[k]) and k not in head and VI[k] is not None for k in range(N)]
    def name(st, root):
        c = [x for x, v in st.items() if v[0] == root and x != 'ea'] + ([root[1]] if root[0] == 'in' and root[1] not in st and root[1] != 'ea' else [])
        if root[0] == 'phi' and root[2] not in st and root[2] != 'ea': c.append(root[2])
        return min(c, key=lambda x: (not x.startswith('r'), x.startswith('l_'), len(x), x)) if c else None
    cost = [0]; SEEN = {}
    def addrs(P, roots, st):
        """the looks for the waiting stores: one at the lowest when the last begins at most 240 bytes behind it, else one at the lowest and one at the last (no more than 4,080 apart: every byte between lies on the
        page of one of the two). A card speaks for its own page and the next one's first 256 bytes, no more (cpu/reset_guard.h, kSpill)."""
        A = []
        for q in sorted(roots, key=str):
            ds = sorted(P[q]); r = name(st, q) if q != ('k',) else None; v = _cv(st, r)[1] if r else 0
            def one(d): A.append('(u32)(%d)' % d if q == ('k',) else '(u32)(%s%s) + (u32)(%d)' % (r, '' if r[:3] == 'rex' else '.u32', d - v))
            while ds:
                lo = ds[0]; hi = max(d for d in ds if d - lo <= 4080)
                if _PAGE0[0] and r and 0 <= lo - v and hi - v <= (_NEAR if hi - lo <= _NEAR else 4080): lo = v  # the page the register points at: no `add`
                ds = [d for d in ds if d > hi]; one(lo)
                if hi - lo > _NEAR: one(hi)
        return A
    def text(A):
        o = []
        while A: g = A[:group]; A = A[group:]; o.append('REX_CARD(%s);' % g[0] if len(g) == 1 else 'REX_CARDS%d(%s);' % (len(g), ', '.join(g)))
        return o
    def leaving(P, st):
        """statements at an exit of this member"""
        A = addrs(P, P, st)
        if not mine: return text(A)
        if len(A) % group == 1: x = A.pop(); return text(A) + ['rex_card_run = %s;' % ('rex_card_run' if x == '(u32)(rex_card_run) + (u32)(0)' else x)]
        return text(A) + ['rex_card_run = 0;']
    def walk(k, P0, out):
        a, b = B[k]; st = dict(VI[k]) if VI[k] is not None else {}; P = {}
        for r, ds in P0.items():
            v = _cv(st, r); P.setdefault(v[0], set()).update(d + v[1] for d in ds)
        def flush(roots, ind):
            for x in text(addrs(P, roots, st)):
                if out is not None: out.append(ind + x)
            for q in list(roots): P.pop(q)
        ind = '\t'
        for i in range(a, b):
            l = L[i]; ind = re.match(r'\s*', l).group(0) or '\t'
            if i == b - 1 and kind[k] in ('br', 'go', 'cr', 'ret'): break
            z = SEEN.get(i)  # (what a line does to the values it finds is the same on every walk)
            sp = z[0] if z else _split2(l, st, True); q2 = _split_store(l) if xhold and not sp and not l.lstrip().startswith('REX_CHAIN') else None
            if q2 or sp and xhold and name(st, sp[1][0]) is None and sp[1][0] != ('k',):  # an address no register holds: into a local
                e = q2[1] if q2 else 'ea'; b_ = q2[0] if q2 else sp[0]
                if b_ is not None:
                    if out is not None: out.append(b_)
                    H = [r for r in P if (name(st, r) or '')[:6] in ('rex_cx', 'rex_cd')]
                    if len(H) >= xhold: flush(list(P), ind)
                    x = 'rex_cx%d' % i; held.add(x); st[x] = (('in', x), 0); P[('in', x)] = {0}
                    if out is not None: out.append('%s%s = %s;' % (ind, x, e if e == 'ea' else re.sub(r'^\(u32\)', '', e)))
                    continue
            if sp:
                SEEN[i] = (sp,)
                if out is not None and sp[0]: out.append(sp[0])
                P.setdefault(sp[1][0], set()).add(sp[1][1])
                if name(st, sp[1][0]) is None and sp[1][0] != ('k',):
                    if out is not None: out.append(ind + 'REX_CARD(ea);')
                    P[sp[1][0]].discard(sp[1][1])
                    if not P[sp[1][0]]: P.pop(sp[1][0])
                continue
            if z:
                _, m, cm, new, ok, every = z
                if every: new = dict(new); new.update({x: (('d', i, x), 0) for x in st if x[:6] == 'rex_cx'})
            else:
                m = _CMEM.match(l) if trans is not None else None; cm = [q[0] for q in _CALLM.findall(l)]; new = step(l, i, st)
                ok = _easyw(l) or LABEL.match(l) or _CEA.match(l) or _CEB.match(l) or _CUP.match(l) or bool(m and m.group(1) in trans)
                every = 'rex_cx' in step(l, i, dict(st, rex_cx=(('in', 'rex_cx'), 0)))  # (a line that ends every value ends the held addresses' too)
                SEEN[i] = (sp, m, cm, {x: v for x, v in new.items() if x[:6] != 'rex_cx'}, ok, every)
            give = None
            if m0_ := (_CMEM.match(l) if cm and cm[0] in enter else None):
                if not (m and m.group(1) in trans):
                    A = addrs(P, P, st); give = '0'
                    if len(A) % group == 1: give = A.pop()
                    if out is not None: out += [ind + x for x in text(A)]
                    P.clear()
            if P and not ok: flush(list(P), ind)
            elif P and new:
                s2 = dict(st); s2.update(new); now = set()
                for q in sorted((q for q in P if q != ('k',) and name(s2, q) is None), key=str):
                    if hold and sum(1 for x in st if x[:6] == 'rex_cd' and any(st[x][0] == p for p in P)) < hold:
                        r = name(st, q); x = 'rex_cd%d' % i  # (two addresses parked at one line: a name each)
                        while x in now: x = 'rex_cd%d' % (int(x[6:]) + 100000)
                        now.add(x); held.add(x)
                        if out is not None: out.append('%s%s = %s%s;' % (ind, x, r, '' if r[:3] == 'rex' else '.u32'))
                        st[x] = _cv(st, r); s2[x] = st[x]
                    else: flush([q], ind)
            if any(f in enter for f in cm):
                if give is None: give = '0'
                if out is not None: out.append('%srex_card_run = %s;' % (ind, give))
            st.update(new)
            if mine and i == b - 1 and kind[k] == 'x': l = re.sub(r'(?<!Stopped\(\)\) )\breturn;', 'rex_card_run = 0; return;', l)
            if any(leave.get(f) for f in cm):
                if _CMEM.match(l): P[('d', i, 'rex_card_run')] = {0}
                else: l = _CALLM.sub(lambda q: q.group(0) + (' REX_CARD(rex_card_run);' if leave.get(q.group(1)) else ''), l)
            if out is not None: out.append(l)
        E = {}; R = {}
        for q, ds in P.items():
            r = name(st, q) if q != ('k',) else None
            if r is not None: R[q] = r; E[r] = {d - _cv(st, r)[1] for d in ds}
        def lacks(x): return {q for q in P if x is None or q not in R or IN[x] is None or R[q] not in IN[x]}
        if out is not None:
            l = L[b - 1]; kd = kind[k]
            if kd in ('fall', 'go'): flush(lacks(F[k] if kd == 'fall' else T[k]), ind)
            elif kd == 'br':
                t, f = lacks(T[k]), lacks(F[k])
                if (t ^ f): split.add(k)
                flush(t & f, ind); t -= f; f = {q for q in f if q in P}; t = {q for q in t if q in P}
                if t:
                    c = ' '.join(text(addrs(P, t, st))); g = re.search(r'goto \w+;', l)
                    l = l[:g.start()] + ('' if _BRC.match(l) else '{ ') + c + ' ' + g.group(0) + ('' if _BRC.match(l) else ' }') + l[g.end():]
                out.append(l)
                for x in text(addrs(P, f, st)): out.append(ind + x)
                return E
            elif kd == 'cr':
                f = lacks(F[k])
                if not mine: flush(f, ind); f = set()
                q = leaving(P, st)
                if q and P: split.add(k)
                out.append('%sif (%s) { %s return; }' % (ind, _CRR.match(l).group(1), ' '.join(q)) if q else l)
                for x in text(addrs(P, f, st)): out.append(ind + x)
                return E
            elif kd == 'ret': out += [ind + x for x in leaving(P, st)]
            elif kd in ('x', 'end'):
                if P: flush(list(P), ind) if kd == 'end' and not mine else None
                if kd == 'end' and mine: out += [ind + x for x in leaving(P, st)]
            if kd in ('go', 'ret'): out.append(l)
        return E
    held = set(); IN = None; nosplit = set(); split = set()
    def solve():
        nonlocal IN
        IN = [None if known[k] else {} for k in range(N)]; IN[0] = {'rex_card_run': {0}} if entered else {}; work = [k for k in range(N) if known[k]]; it = 0; O = [None] * N; inq = set(work)
        for k in range(N):
            if not known[k]: O[k] = walk(k, IN[k], None)
        while work:
            it += 1
            if it > 60 * N + 100: return None
            k = work.pop(0); inq.discard(k); S = None
            for p in pred[k]:
                if O[p] is None: continue
                S = {q: set(v) for q, v in O[p].items()} if S is None else {q: S[q] | O[p][q] for q in S if q in O[p]}
            if S is None: continue
            if IN[k] is not None: S = {q: v | IN[k][q] for q, v in S.items() if q in IN[k]}
            if IN[k] is None or S != IN[k]:
                IN[k] = S; O[k] = walk(k, S, None)
                for y in (T[k], F[k]):
                    if y is not None and known[y] and y not in inq: inq.add(y); work.append(y)
                if k in nosplit:  # both ways or neither: the other successor's pending cards shrink with this one's
                    pass
        for k in range(N):
            if IN[k] is None: IN[k] = {}
        # a branch that splits nothing: what one successor cannot take the other does not get either
        ch = True
        while ch:
            ch = False
            for k in nosplit:
                t = IN[T[k]] if T[k] is not None else {}; f = IN[F[k]] if F[k] is not None else {}
                both = set(t) & set(f)
                for y in (T[k], F[k]):
                    if y is not None and set(IN[y]) - both:
                        for q in set(IN[y]) - both: IN[y].pop(q)
                        ch = True
            if ch:
                again = True
                while again:
                    again = False
                    for k in range(N):
                        if not known[k] or not IN[k]: continue
                        for p in pred[k]:
                            o = walk(p, IN[p], None); q = set(IN[k]) - set(o)
                            if q:
                                for x in q: IN[k].pop(x)
                                again = True
        out = []; held.clear(); split.clear()
        for k in range(N): walk(k, IN[k], out)
        return out
    out = solve()
    if out is None: return L, 0
    best = _nc(out); names = set(held)  # (the held addresses of the solution that is kept: a try that lost had others, and its names were declared)
    for k in sorted(split):
        if k not in split: continue
        nosplit.add(k); o = solve()
        if o is not None and _nc(o) <= best: out = o; best = _nc(o); names = set(held)
        else: nosplit.discard(k)
    if nosplit: out = solve(); names = set(held)
    if names: out.insert(0, '\t[[maybe_unused]] u32 ' + ', '.join('%s = 0' % x for x in sorted(names)) + ';')
    return out, _nc(L) - _nc(out)
def _callees(L): return {f for l in L for f in _MEMC.findall(l)}
_MEMC = re.compile(r'\bf_sub_([0-9A-F]{8})\(')
def _w_file(root, leaving, entering=False, **kw):
    """every running body through _sinkw; leaving: members (callees first) whose exits all have one card left hand it to their caller"""
    tot = 0; given = 0
    for p in HOT(root):
        s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'; L = s.split(nl); T = _transparent(L, True); BS = list(bodies(L)); own = {}; res = {}; leave = {}
        for a, b in BS:
            m = _CMD.search(L[a - 1])
            if m and 'always_inline' in L[a - 1] and 'u32& rex_card_run)' in L[a - 1]: own[m.group(1)] = (a, b)
        inside = set(i for a, b in BS for i in range(a, b))
        stray = {f for i, l in enumerate(L) if i not in inside for f, q in _CALLM.findall(l)}
        cal = {f: _callees(L[a:b]) & set(own) for f, (a, b) in own.items()}; order = []; seen = set()
        def visit(f):
            if f in seen: return
            seen.add(f)
            for g in sorted(cal[f]): visit(g)
            order.append(f)
        for f in sorted(own): visit(f)
        for f in order if leaving else []:
            a, b = own[f]
            if f in stray or f in cal[f]: continue
            _SH[0] = _refs(L[a - 1], L[a:b]); _AR[0] = None; r, k = _sinkw(L[a:b], trans=T, leave=dict(leave, **{f: True}), me=f, **kw); j = '\n'.join(r)
            if r is not L and 'rex_card_run = 0;' not in j and re.search(r'\brex_card_run = (?:\(|rex_card_run;)', j): leave[f] = True; given += 1
        out = []; at = 0; ch = 0; enter = set()
        for f in order if entering else []:
            a, b = own[f]
            if f in stray or f in cal[f] or f in T: continue
            q = dict(trans=T, leave=leave, me=f if f in leave else None, **kw)
            _SH[0] = _refs(L[a - 1], L[a:b]); _AR[0] = None; r0, k0 = _sinkw(L[a:b], **q); r1, k1 = _sinkw(L[a:b], entered=True, **q)
            if _nc(r0) and _nc(r1) <= _nc(r0): enter.add(f)
        _w_file.e += len(enter)
        for a, b in BS:
            m = _CMD.search(L[a - 1]); f = m.group(1) if m and (a, b) == own.get(m.group(1)) else None
            must = f in leave or f in enter or any(g in leave or g in enter for g in _callees(L[a:b]))
            _SH[0] = _refs(L[a - 1], L[a:b]); _AR[0] = None; r, k = _sinkw(L[a:b], trans=T, leave=leave, me=f if f in leave else None, enter=enter, entered=f in enter, **kw)
            if (k > 0 or must) and r != L[a:b]: out += L[at:a] + r; at = b; ch += k; tot += 1
        if at: wr(p, nl.join(out + L[at:])); 
        res[p] = ch; _w_file.n += ch
    return given
_w_file.n = _w_file.e = 0
_CSTM = re.compile(r'^(\s*)REX_CARDS?(\d?)\((.*)\);\s*$')
def _cargs(s):
    out = []; d = 0; c = ''
    for ch in s:
        if ch == ',' and d == 0: out.append(c.strip()); c = ''; continue
        d += (ch == '(') - (ch == ')'); c += ch
    return out + [c.strip()]
def _join_cards(L, trans=None):
    """S: a card statement that ends an arm (a label or a goto to it stands behind); D: the first card statement behind the label, less than four
    addresses, nothing between that ends the wait. S's addresses go into locals (zero else: page 0, whose card is never set), D looks at them too."""
    L = list(L); lab = {}; n = 0; names = []; ch = True
    while ch:
        ch = False; lab = {}; uses = {}
        for i, l in enumerate(L):
            m = LABEL.match(l)
            if m: lab[m.group(1)] = i
            for t in re.findall(r'goto (\w+);', l): uses.setdefault(t, []).append(i)
        for t, j in lab.items():
            if any(u > j for u in uses.get(t, [])): continue  # a loop's head
            k = j + 1; ok = False
            while k < len(L):
                l = L[k]; d = _CSTM.match(l)
                if d: ok = True; break
                m = _CMEM.match(l)
                if _split_store(l) or not (_easy(l) or _CEA.match(l) or _CEB.match(l) or _CUP.match(l) or (m and trans and m.group(1) in trans)): break
                k += 1
            if not ok: continue
            free = 4 - int(d.group(2) or 1)
            if free <= 0: continue
            S = []
            for u in [j] + uses.get(t, []):  # the lines in front of the label, of each goto
                if u != j and not _GO.match(L[u]): continue
                q = u - 1
                while q > 0 and NOP.match(L[q]): q -= 1
                c = _CSTM.match(L[q])
                if c and int(c.group(2) or 1) <= free: S.append((q, _cargs(c.group(3))))
                elif u == j and (_GO.match(L[q]) or 'return;' in L[q]): pass
            if not S: continue
            w = max(len(a) for q, a in S); v = ['rex_cj%d_%d' % (len(names), x) for x in range(w)]; names += v
            ind = d.group(1); g = _cargs(d.group(3)) + v
            L[k] = '%sREX_CARDS%d(%s); %s' % (ind, len(g), ', '.join(g), ' '.join('%s = 0;' % x for x in v))
            for q, a in S: L[q] = '\t' + ' '.join('%s = %s;' % (x, y) for x, y in zip(v, a))
            n += len(S); ch = True; break
    if names: L.insert(0, '\t[[maybe_unused]] u32 ' + ', '.join('%s = 0' % x for x in names) + ';')
    return L, n
_CARD_BYTE0 = '''#define REX_CARD_NONE 0u
#if defined(REX_CARD_BYTE_)  // batch 9: address 0 = no card pending
#undef REX_CARD_BYTE_
#define REX_CARD_BYTE_(ea) (__builtin_constant_p((u32)(ea) == 0u) && (u32)(ea) == 0u ? 0u : (u32)*(volatile const u8*)(base + (uint64_t((u32)(ea)) >> 12)))
#endif'''
def i822_cards_of_sums_held(root):
    """820, and the address of an indexed store (a + b, or an ea no register holds) is kept in a local, so that its card waits and joins the others too."""
    _macro(root, _CARDS_N); _macro(root, _CARD_BYTE0); _w_file.n = _w_file.e = 0; g = _w_file(root, True, True, xhold=3); print('i822_cards_of_sums_held: %d cards fewer, %d members give, %d take' % (_w_file.n, g, _w_file.e))
def i823_all_card_rules(root):
    """815b, 822 and 821 one after another."""
    i815b_loop_cards_at_exit(root); i822_cards_of_sums_held(root); print('i823_all_card_rules: %d places' % _each_file(root, lambda L, T: _join_cards(L, T), True))
_CARD_ASM = '''#if !defined(REX_CARD_ASM1)  // batch 9: a card's look as one asm statement: no basic block of its own in front of GCC, the rare mark behind the function's end
#if defined(__SWITCH__) && defined(REX_CARD_STRAIGHT) && defined(REX_QUIET_CARDS)
#define REX_CARD_ASM1(ea) __asm__ __volatile__(".subsection 1\\n8:\\tadr x17, 9f\\n\\tb RexQuietCardMark_%w0\\n\\t.previous\\n\\tlsr w16, %w0, #12\\n\\tldrb w16, [%x1, x16]\\n\\tcbnz w16, 8b\\n9:" \\
  : : "r"((u32)(ea)), "r"(base), "m"(*(const unsigned char(*)[])base) : "x16", "x17")
#undef REX_CARD
#define REX_CARD(ea) ({ REX_CARD_ASM1(ea); (void)0; })
#endif
#endif'''
#undef REX_CARD
#define REX_CARD(ea) ({ REX_CARD_ASM1(ea); (void)0; })
#endif
#endif'''
_CARDS_ASM = '''#if defined(REX_CARD_ASM1) && !defined(REX_CARD_ASM2)
#define REX_CARD_ASM2(a, b) __asm__ __volatile__(".subsection 1\\n8:\\tadr x17, 7f\\n\\tb RexQuietCardMark_%w0\\n7:\\tadr x17, 9f\\n\\tb RexQuietCardMark_%w1\\n\\t.previous\\n\\tlsr w16, %w0, #12\\n\\tlsr w17, %w1, #12\\n\\tldrb w16, [%x2, x16]\\n\\tldrb w17, [%x2, x17]\\n\\torr w16, w16, w17\\n\\tcbnz w16, 8b\\n9:" \\
  : : "r"((u32)(a)), "r"((u32)(b)), "r"(base), "m"(*(const unsigned char(*)[])base) : "x16", "x17")
#undef REX_CARDS2
#undef REX_CARDS3
#undef REX_CARDS4
#define REX_CARDS2(a, b) REX_CARD_ASM2(a, b)
#define REX_CARDS3(a, b, c) do { REX_CARD_ASM2(a, b); REX_CARD(c); } while (0)
#define REX_CARDS4(a, b, c, d) do { REX_CARD_ASM2(a, b); REX_CARD_ASM2(c, d); } while (0)
#endif'''
#undef REX_CARDS2
#undef REX_CARDS3
#undef REX_CARDS4
#define REX_CARDS2(a, b) REX_CARD_ASM2(a, b)
#define REX_CARDS3(a, b, c) do { REX_CARD_ASM2(a, b); REX_CARD(c); } while (0)
#define REX_CARDS4(a, b, c, d) do { REX_CARD_ASM2(a, b); REX_CARD_ASM2(c, d); } while (0)
#endif'''
def _asm_cards(root, more):
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    a = '#define REX_CARD(ea) rex_card_direct_g_(base, (u32)(ea))'; n = 0
    if a in s: s = s.replace(a, a + nl + _CARD_ASM.replace('\n', nl), 1); wr(p, s); n += 1
    p = CARDS(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    a = '#define REX_CARD(ea) rex_card_direct_(base, (u32)(ea))'
    if a in s and 'REX_CARD_ASM1' not in s: s = s.replace(a, a + nl + _CARD_ASM.replace('#if !defined(REX_CARD_ASM1)', '#if 1').replace('#define REX_CARD_ASM1', '#undef REX_CARD_ASM1\n#define REX_CARD_ASM1').replace('\n', nl), 1); wr(p, s); n += 1
    if more:
        s = rd(PCH(root)); nl = '\r\n' if '\r\n' in s else '\n'
        wr(PCH(root), s + ('' if s.endswith('\n') else nl) + _CARDS_ASM.replace('\n', nl) + nl); n += 1
    return n
def i826_card_rules_base_page(root):
    """823, and a pending card is looked at by the page its register points at (no `add` of the displacement) when every store of it lies within
    240 bytes above (see addrs)."""
    _PAGE0[0] = True
    try: i823_all_card_rules(root)
    finally: _PAGE0[0] = False
    print('i826_card_rules_base_page: 1 places')
def i827_card_rules_base_page_asm(root):
    """826 with 824's form."""
    i826_card_rules_base_page(root); print('i827_card_rules_base_page_asm: %d places' % _asm_cards(root, True))
def i832_single_card_base_page(root):
    """The card of one D-form store by the page its register points at (no `add` of the displacement) when 0 <= d <= 240: a card speaks for the
    first 256 bytes of the next page too (cpu/reset_guard.h, kSpill), the store's last byte is at most d + 15."""
    n = 0
    for p in (COMMON(root), PCH(root)):
        s = rd(p); a = 'REX_CARD((u32)(r) + (u32)(d))'; k = s.count(a)
        if not k: continue
        nl = '\r\n' if '\r\n' in s else '\n'
        s = s.replace(a, 'REX_CARD((u32)(r) + REX_CARD_D0(d))'); m = re.search(r'^#define (?:BANJO_HOT|REX)_STORE_\w+_C\(', s, re.M)
        # the first of these defines may stand inside an #if: the helper goes to the head of the file, behind its #pragma once
        q = '#ifndef REX_CARD_D0' + nl + '#define REX_CARD_D0(d) ((unsigned)(d) <= 240u ? 0u : (unsigned)(d))' + nl + '#endif' + nl
        i = s.find('#pragma once'); i = s.find('\n', i) + 1 if i >= 0 else 0
        wr(p, s[:i] + q + s[i:]); n += k
    print('i832_single_card_base_page: %d macros' % n)
def i833_all_cards(root):
    """815b, 822, 821 (a card waits for the end of its stretch, over branches, members and joins), by the base's page (826, 832), in 824's form."""
    i827_card_rules_base_page_asm(root); i832_single_card_base_page(root); print('i833_all_cards: 1 places')
def i836_card_look_no_barrier(root):
    """833 with a card's look that is not `volatile` (a volatile asm holds every instruction of its stretch in place, to GCC's scheduler and to
    its motion of values): it reads all of the guest's memory (no guest store before it may sink below it, none behind it may rise above it) and
    writes the card table, the first megabyte of the guest's window, which is what the mark does (so it is never dropped)."""
    global _CARD_ASM, _CARDS_ASM
    a, b = _CARD_ASM, _CARDS_ASM
    def one(s):
        s = s.replace('__asm__ __volatile__(', '__asm__(').replace('  : : "r"', '  : "+m"(*(unsigned char(*)[0x100000])base) : "r"')
        return re.sub(r'%([wx])([012])', lambda m: '%%%s%d' % (m.group(1), int(m.group(2)) + 1), s)
    _CARD_ASM, _CARDS_ASM = one(a), one(b)
    try: i833_all_cards(root)
    finally: _CARD_ASM, _CARDS_ASM = a, b
    print('i836_card_look_no_barrier: 1 places')
def i842_card_takes_64bit_register(root):
    """836, and a card's address goes into the asm as the register's 64-bit self (plus the displacement); the asm reads its low half: no copy of
    the register made only to cut its upper half off."""
    i836_card_look_no_barrier(root)
    for p in (PCH(root), CARDS(root)):
        s = rd(p); s = s.replace(' : "r"((u32)(ea)), "r"(base)', ' : "r"((uint64_t)(ea)), "r"(base)').replace(' : "r"((u32)(a)), "r"((u32)(b)), "r"(base)', ' : "r"((uint64_t)(a)), "r"((uint64_t)(b)), "r"(base)'); wr(p, s)
    n = 0; q = re.compile(r'\(u32\)\(((?:l_|ll_|t_)?r\d+)\.u32\) \+ \(u32\)\((-?\d+)\)')
    for p in HOT(root):
        s = rd(p); L = s.split('\n'); ch = 0
        for a, b in list(bodies([x.rstrip('\r') for x in L])):
            for i in range(a, b):
                if re.match(r'^\s*(?:if \([^{}]*\) (?:\{ )?)?REX_CARDS?\d?\(', L[i]):
                    t = re.sub(r'(REX_CARDS?\d?)\(((?:[^()]|\([^()]*\))*)\);', lambda m: m.group(1) + '(' + q.sub(lambda z: '%s.u64' % z.group(1) + ('' if z.group(2) == '0' else ' + (uint64_t)(int64_t)(%s)' % z.group(2)), m.group(2)) + ');', L[i])
                    if t != L[i]: L[i] = t; ch += 1
        if ch: wr(p, '\n'.join(L)); n += ch
    print('i842_card_takes_64bit_register: %d places' % n)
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
def _with(names, fn, root):
    old = {k: globals()[k] for k in names}; globals().update(names)
    try: fn(root)
    finally: globals().update(old)
def i842d_card_rules_without_loops(root):
    """842 without 815b (the loops' cards stay in the loops): the predictor counts what stands behind a loop, before the next label, at the loop's own visits, so it
    cannot see that rule's gain; this one is 842 as it can be judged."""
    _with({'_loop_cards': lambda L: (L, 0)}, i842_card_takes_64bit_register, root); print('i842d_card_rules_without_loops: 1 places')
_X1 = re.compile(r'BANJO_HOT_STORE_(U8|U16|U32|U64|F32BE|F32ANY)_C\(((?:l_|ll_|t_)?r\d+)\.u32, ([^;]*)\);')
def i842f_card_of_plain_address_64bit(root):
    """842d, and the card of a store at a register's own address (stw r, 0(r) written as an X-form) takes the register's 64-bit self too: no copy of the register."""
    i842d_card_rules_without_loops(root)
    def f(L):
        n = 0; L = list(L)
        for i, l in enumerate(L):
            t = _X1.sub(lambda m: '{ BANJO_HOT_STORE_%s(%s.u32, %s); REX_CARD(%s.u64); }' % (m.group(1), m.group(2), m.group(3), m.group(2)), l)
            if t != l: L[i] = t; n += 1
        return L, n
    print('i842f_card_of_plain_address_64bit: %d places' % each_body(root, f))
_CEA = re.compile(r'^\s*ea = \(?((?:l_|ll_|t_)?r\d+)\.u32(?: \+ (?:((?:l_|ll_|t_)?r\d+)\.u32|(-?\d+)u?))?\)?(?: & ~(?:0xF|15|127))?;\s*$')  # also '+ 16u', as idea 890 writes it
def i842g_card_rules_given_cards_looked_at(root):
    """842f with the fault of 819-822 (and so of every 842 before this one) repaired: a member that hands its last card up in rex_card_run was called at about 30 places whose caller
    then never looked at it (the caller's search gave pairs, the member's number was compared with a pair). Now the caller holds it with its own pending cards, as described in 819."""
    i842f_card_of_plain_address_64bit(root)
_UNC = re.compile(r'(?:\bBANJO_HOT_STORE_D_\w+?(?<!_C)|\bREX_ADDR_D)\((?:REX_RQ\()?((?:l_|ll_|t_)?r\d+)(?:\.u32)?\)?, (-?\d+)')
_UN2 = re.compile(r'\bREX_STORE_RUN2\(\w+, \w+, \w+, ((?:l_|ll_|t_|m_)?r\d+)\.u32, (-?\d+),')
_UNX = re.compile(r'\bBANJO_HOT_STORE_(?!D_)\w+?(?<!_C)\((ea|(?:l_|ll_|t_)?r\d+\.u32(?: \+ (?:l_|ll_|t_)?r\d+\.u32)?), |\bREX_RAW_ADDR\((ea|(?:l_|ll_|t_)?r\d+\.u32(?: \+ (?:l_|ll_|t_)?r\d+\.u32)?)\)')
_ANYC = re.compile(r'REX_CARD\(((?:[^()]|\([^()]*\))*)\);')
_SEEN = [0, 0]
def _ends(L):
    """A card behind a group of stores (tools/store_cards.py) names the group's first store only: the last one gets a card statement too. Where it begins more than _NEAR bytes behind the first it is a card like
    any other; nearer, its displacement is written `0 + d`: the rules see it among the waiting stores, and _drop_ends takes out what is left of them."""
    st = {}; U = {}; out = []; n = 0
    def at(e):
        q = _card_parts(e)
        if q: v = _cv(st, q[0]); return q[0], v[0], v[1] + q[1], q[1]
    for i, l in enumerate(L):
        if LABEL.match(l): st = {}; U = {}; out.append(l); continue
        m = CARD.match(l); b = None if m else _BRC.match(l)
        if m or b and b.group(2):
            def more(z):
                nonlocal n
                x = at(z.group(1))
                if not x: return z.group(0)
                r, q, d, k = x; w = U.get(q)
                if not w: _SEEN[1] += 1; return z.group(0) if '(u32)(0 + ' in z.group(0) else z.group(0) + ' REX_CARD((u32)(%s.u32) + (u32)(%d));' % (r, k + 4080)  # (no store found: anything up to a page)
                hi = max(w)
                if hi - d <= 0: return z.group(0)
                if hi - d <= _NEAR and b: return z.group(0)
                n += 1; _SEEN[0] += 1; return z.group(0) + ' REX_CARD((u32)(%s.u32) + (u32)(%s%d));' % (r, '0 + ' if hi - d <= _NEAR else '', k + hi - d)
            if m:
                t = _ANYC.sub(more, l.rstrip()); x = at(m.group(1)); ind = re.match(r'\s*', l).group(0)
                if x: U.pop(x[1], None)
                out += [ind + z.strip() for z in re.findall(r'REX_CARD\((?:[^()]|\([^()]*\))*\);', t)]; continue
            out.append(l[:b.start(2)] + _ANYC.sub(more, b.group(2)) + l[b.end(2):]); continue
        if 'STORE' in l or 'store' in l or 'vst1' in l:
            for z in list(_UNC.finditer(l)) + list(_UN2.finditer(l)): v = _cv(st, z.group(1)); U.setdefault(v[0], []).append(v[1] + int(z.group(2)))
            for z in _UNX.finditer(l):
                e = (z.group(1) or z.group(2)).replace('.u32', '').split(' + '); v = _cv(st, e[0])
                if len(e) == 2:
                    w = _cv(st, e[1]); v = (v[0], v[1] + w[1]) if w[0] == ('k',) else (w[0], v[1] + w[1]) if v[0] == ('k',) else (('d', i, 'sum'), 0)
                U.setdefault(v[0], []).append(v[1])
        st.update(_cstep(l, i, st, None)); out.append(l)
    return out, n + sum(1 for x, y in zip(L, out) if x != y) + abs(len(L) - len(out))
_ENDL = re.compile(r'^\s*REX_CARD\(\(u32\)\([\w.]+\) \+ \(u32\)\(0 \+ -?\d+\)\);\s*$')
def _drop_ends(L):
    out = [re.sub(r' ?REX_CARD\(\(u32\)\([\w.]+\) \+ \(u32\)\(0 \+ -?\d+\)\);', '', l) if '(u32)(0 + ' in l else l for l in L if not _ENDL.match(l)]
    return out, sum(1 for l in L if '(u32)(0 + ' in l)
def i842i_card_rules_own_page(root):
    """842h with a card for every page: a card on page P speaks for page P + 1's first 256 bytes and no more (the reset guard, cpu/reset_guard.h, ports 1288 and 1560; Renut's own checks look at the page in front always).
    A waiting card, a store's own or a group's of tools/store_cards.py, stands for stores up to 240 bytes behind it; where the last one lies further on it gets a look of its own (two pages, two looks, one branch)."""
    _SEEN[0] = _SEEN[1] = 0; each_body(root, _ends)
    i842g_card_rules_given_cards_looked_at(root)
    n = each_body(root, _drop_ends); print('i842i_card_rules_own_page: %d groups\' ends, %d groups with no store found, %d ends needed no look' % (_SEEN[0], _SEEN[1], n))
