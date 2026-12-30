"""Port 1291 (tools/codegen_batch9.py): i890, i884, i847, i840, i845, i846, i849b, i850, i854, i876, i863, i809, i935."""
import glob, os, re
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
COMMON = lambda root: root + '/app/src/cpu/banjo_hot_common.h'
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
# --- a small reader of the hot copies' text: the f_ bodies (the running copy), line by line ---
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
_ADDR_ASM = '({ auto rex_p_ = base + (uint64_t)(u32)(r); __asm__("" : "+r"(rex_p_)); rex_p_ + (int64_t)(d); })'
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
_ADDR800 = '({ decltype(base + 0) rex_p_; __asm__("add %x0, %x1, %w2, uxtw" : "=r"(rex_p_) : "r"(base), "r"((u32)(r))); rex_p_ + (int64_t)(d); })'
_BR = re.compile(r'^\s*if \((.*)\) goto (\w+);\s*$')
_BRC = re.compile(r'^\s*if \((.*)\) \{ ((?:REX_CARD\([^;]*\); )*)goto (\w+); \}\s*$')
_GO = re.compile(r'^\s*goto (\w+);\s*$')
_RQ_DEF = '''struct RexR64 { u64 v; [[gnu::always_inline]] constexpr operator u32() const { return (u32)v; } };  // batch 9: a guest register handed to an address as its 64-bit self
[[gnu::always_inline]] static inline u64 rex_addr_reg_(RexR64 x) { return x.v; }
template <class T> [[gnu::always_inline]] static inline u32 rex_addr_reg_(T x) { return (u32)x; }
#define REX_RQ(r) (RexR64{(r).u64})
'''
def _put_before(path, line_has, text):
    s = rd(path); nl = '\r\n' if '\r\n' in s else '\n'; i = s.index(line_has); i = s.rindex('\n', 0, i) + 1
    wr(path, s[:i] + text.replace('\n', nl) + s[i:])
_DUSE = re.compile(r'(\b(?:REX_LOAD_D_\w+|BANJO_HOT_STORE_D_\w+)\()((?:l_|ll_|t_)?r\d+)\.u32, ')
def i809_address_takes_64bit_register(root):
    """The address asm of 800 takes the guest register as its 64-bit self (only the low half is used: uxtw), so that a loaded pointer is
    byte-swapped once (GCC kept a zero-extended swap for .u64 and a second 32-bit swap for .u32). The same address."""
    n = 0
    if _sub(PCH(root), _ADDR_ASM, _ADDR800.replace('"r"((u32)(r))', '"r"(rex_addr_reg_(r))')):
        _put_before(PCH(root), 'struct RexR1U32 {', _RQ_DEF)
        for p in HOT(root):
            s = rd(p); t, k = _DUSE.subn(r'\1REX_RQ(\2), ', s); n += k
            if k: wr(p, t)
    print('i809_address_takes_64bit_register: %d places' % n)
# --- the card sinker: cards keyed by the VALUE of their address (root + offset), delayed along the paths, emitted in groups ---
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
_RSTO = re.compile(r'^\s*BANJO_HOT_STORE_(D_)?(U8|U16|U32|U64)(?:_C)?\((?:REX_R1\()?((?:l_|ll_)?r\d+)\.u32\)?(?:, (-?\d+))?, ((?:l_|ll_)?r\d+)\.(u8|u16|u32|u64)\);\s*$')
_RW = {'U8': 1, 'U16': 2, 'U32': 4, 'U64': 8}
def i840_trail_entry_no_barrier(root):
    """The prefetch trail's asm (same instructions, same entries, same order) names the context's ring pointer as the memory it changes instead of
    being `volatile`: a volatile asm makes GCC forget every value it could share across it (addresses of the same register made again behind
    it). It cannot be dropped or doubled: it writes the context. The ring's words are read by the helper thread only, as before."""
    p = PCH(root); s = rd(p); n = 0
    def f(m):
        nonlocal n
        b = m.group(0)
        if '[%1, %2]' not in b or 'cbz' in b: return b
        k = b.count('"r"(e') ; n += 1
        fld = re.search(r'__builtin_offsetof\(PPCContext, (\w+)\)', b)
        if not fld: return m.group(0)
        b = b.replace('__asm__ __volatile__(', '__asm__(').replace('[%1, %2]', '%1').replace(': "=&r"(p)', ': "=&r"(p), "+m"(c.' + fld.group(1) + ')')
        b = re.sub(r': "r"\(&c\), "i"\(__builtin_offsetof\(PPCContext, \w+\)\), ', ': ', b)
        return re.sub(r'str %([wx]?)(\d), \[%0\]', lambda q: 'str %%%s%d, [%%0]' % (q.group(1), int(q.group(2)) - 1), b)
    s = re.sub(r'__asm__ __volatile__\("ldr %0, \[%1, %2\](?:[^;]|;(?!\r?\n))*?\);', f, s)
    if n: wr(p, s)
    print('i840_trail_entry_no_barrier: %d places' % n)
_PFD = '''#if !defined(REX_PF_AHEAD_D)  // batch 9: a prefetch's address from the pointer the accesses of the same register share, its whole distance in the instruction
#if defined(RENUT_PREFETCH_AHEAD) && defined(__SWITCH__) && !defined(RENUT_MISS_CENSUS)
template <int K, class... O>
[[gnu::always_inline]] static inline void rex_pf_lines_d_(const uint8_t* host, O... off) {
  (rex_pf_one_(host, 0, host, off >= REX_PF_FAR / 2 ? REX_PF_FAR + REX_PF_ROUND_(K + (off - REX_PF_FAR)) : REX_PF_ROUND_(K + off)), ...);
}
#define REX_PF_AHEAD_D(r, k, site, ...) REX_PF_IF_(site, rex_pf_lines_d_<(k)>((const uint8_t*)REX_ADDR_D(r, 0), __VA_ARGS__))
#else
#define REX_PF_AHEAD_D(r, k, site, ...) REX_PF_AHEAD((r) + (k), site, __VA_ARGS__)
#endif
#endif'''
#define REX_PF_AHEAD_D(r, k, site, ...) REX_PF_IF_(site, rex_pf_lines_d_<(k)>((const uint8_t*)REX_ADDR_D(r, 0), __VA_ARGS__))
#else
#define REX_PF_AHEAD_D(r, k, site, ...) REX_PF_AHEAD((r) + (k), site, __VA_ARGS__)
#endif
#endif'''
_RAH = re.compile(r'\bREX_PF_AHEAD\((((?:l_|ll_|t_|ctx\.)?r\d+)\.u32) \+ (-?\d+), ')
def i845_prefetch_from_shared_pointer(root):
    """The prefetch of a fixed distance from a register (REX_PF_AHEAD(r + k, ..., d)) made `base + u32(r + k)` and then `+ d`; now it is the pointer
    `base + r` the loads around it use, with k + d in the instruction (or one add). The same lines are asked for; a prefetch changes no value and
    never faults, so an address that wraps at 4 GB does not matter either."""
    _macro(root, '#define REX_PF_ROUND_(d) (d)'); _macro(root, _PFD); n = 0
    for p in HOT(root):
        s = rd(p); t, k = _RAH.subn(r'REX_PF_AHEAD_D(\1, \3, ', s); n += k
        if k: wr(p, t)
    print('i845_prefetch_from_shared_pointer: %d places' % n)
def i846_prefetch_distance_in_instruction(root):
    """A prefetch's distance is rounded down to a multiple of 8, the form PRFM has room for (else a mov and an add for each line): from an object
    that lies on a multiple of 8 it is the same 64-byte line. A prefetch changes no value."""
    n = _sub(PCH(root), 'static inline void rex_pf_one_(const uint8_t* base, u32 p, const uint8_t* host, int off) {', 'static inline void rex_pf_one_(const uint8_t* base, u32 p, const uint8_t* host, int off) {\n  off &= ~7;  // batch 9: PRFM scales its distance by 8; the line is the same from an object on a multiple of 8')
    print('i846_prefetch_distance_in_instruction: %d places' % n)
_NEGD = re.compile(r'\b(REX_LOAD_D_\w+|BANJO_HOT_STORE_D_\w+)\(((?:l_|ll_|t_)?r\d+)\.u32, -(\d+)')
_POSD = re.compile(r'\b(?:REX_LOAD_D_\w+|BANJO_HOT_STORE_D_\w+)\(((?:l_|ll_|t_)?r\d+)\.u32, \d+')
def i847_negative_displacement_shares(root):
    """An access a few bytes below a register that the same straight stretch also uses with a displacement of 0 or more takes the shared pointer and a
    negative displacement (ldur) instead of a sum of its own. The register is then a mapped address, far above the few bytes, so r - d does not
    wrap, the only thing the two forms could differ in (idea 310 does it for r1)."""
    def f(L):
        n = 0; st = []; L = list(L)
        def done():
            nonlocal n, st
            pos = {r for k, r, i in st if k}
            for k, r, i in st:
                if not k and r in pos:
                    t = _NEGD.sub(lambda m: '%s(REX_R1(%s.u32), -%s' % (m.group(1), m.group(2), m.group(3)) if m.group(2) == r and int(m.group(3)) <= 256 else m.group(0), L[i])
                    if t != L[i]: L[i] = t; n += 1
            st = []
        for i, l in enumerate(L):
            if LABEL.match(l) or not _easyw(l) and not NOP.match(l): done(); continue
            for m in _NEGD.finditer(l): st.append((0, m.group(2), i))
            for m in _POSD.finditer(l): st.append((1, m.group(1), i))
            w = _writes(l)
            if any(r in w for k, r, i in st): done()
        done(); return L, n
    print('i847_negative_displacement_shares: %d places' % each_body(root, f))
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
_KACN = re.compile(r'\b(REX_LOAD_|BANJO_HOT_STORE_)D_(\w+?)\(((?:l_|ll_|t_)?r\d+)\.u32, (-?\d+)')
_ISCALL = re.compile(r'\bsub_[0-9A-F]{8}\(|\bREX_PROMOTED_CALL|\bRexCall|\b__imp__')
_PLAINF = re.compile(r'(?:U8|U16|U32|U64|F32|F64|F64ANY|F32ANY|F32BE)(?:_C)?')  # accesses that have a form without a displacement
def i849b_lone_constant_address(root):
    """The only access near a known constant address in a stretch between labels and calls takes the finished address in one register (mov, movk, ldr [base, w]):
    the register's sum with a displacement needs an add more, and for a negative displacement GCC splits the constant in two halves of its own
    (mov, movk, add, ldr). The same address: constant + displacement modulo 2^32, as the original computes it."""
    _macro(root, '#define REX_KA(k) ({ u32 rex_k_ = (k); __asm__("" : "+r"(rex_k_)); rex_k_; })  // batch 9: an address GCC is not to take apart')
    def f(L):
        K = {m.group(1) for m in map(_CLIM.match, L) if m}
        if not any(q[2] in K for l in L if '_D_' in l for q in _KACN.findall(l)): return L, 0
        L = list(L); g = []; n = 0
        def done():
            nonlocal n
            for i, reg, k, d, z in g:
                a = (k + d) & 0xFFFFFFFF
                if a & 0xFFFF and k + d < 1 << 32 and not any(h is not me and abs(((h[2] + h[3]) & 0xFFFFFFFF) - a) < 16384 for me in [next(x for x in g if x[0] == i)] for h in g):
                    t = _KACN.sub(lambda m: '%s%s(REX_KA(0x%08Xu)' % (m.group(1), m.group(2), a) if m.group(3) == reg and _PLAINF.fullmatch(m.group(2)) else m.group(0), L[i])
                    if t != L[i]: L[i] = t; n += 1
            g.clear()
        for i, l, st in _states(L):
            if LABEL.match(l) or _GO.match(l) or _MEMB.search(l) or _ISCALL.search(l): done()
            q = _KACN.findall(l) if 'REX_RO_' not in l else []
            for _, t, reg, d in q:
                v = _cv(st, reg)
                if v[0] == ('k',) and len(q) == 1: g.append((i, reg, v[1] & 0xFFFFFFFF, int(d), 0))
        done(); return L, n
    print('i849b_lone_constant_address: %d places' % each_body(root, f))
def i850_prefetch_lines_from_access_pointer(root):
    """The host pointer a prefetch rule makes of a loaded object's address (REX_PF_LINES, REX_PREFETCH_GUEST) is the one the accesses of the same
    register use right behind it (REX_ADDR_D's), not a sum of its own. The same address; a prefetch changes nothing."""
    n = _sub(PCH(root), 'inline void rex_pf_lines_(const uint8_t* base, u32 p, O... off) {\n  const uint8_t* const host = (const uint8_t*)REX_RAW_ADDR(p);',
             '''inline void rex_pf_lines_(const uint8_t* base, u32 p, O... off) {
#if defined(__SWITCH__)  // batch 9: the accesses' own pointer
  const uint8_t* const host = REX_ADDR_D(p, 0);
#else
  const uint8_t* const host = (const uint8_t*)REX_RAW_ADDR(p);
#endif''')
    print('i850_prefetch_lines_from_access_pointer: %d places' % n)
_SL = re.compile(r'^(\s*)if \(s\.Note\(\(u32\)\(ea\), 16u - \(\(u32\)\(ea\) & 0xFu\)\)\) REX_STVLX_C\(ea, (\w+)\);\s*$')
_SR = re.compile(r'^(\s*)if \(s\.Note\(\(u32\)\(ea\) & ~0xFu, \(u32\)\(ea\) & 0xFu\)\) REX_STVRX_C\(ea, (\w+)\);\s*$')
def i854_split_unaligned_store_joined(root):
    """stvlx v, a ... stvrx v, a + 16 with only register work between (the tool joined them only as direct neighbours, with a test at run time):
    where the values prove the second address to be the first + 16, one unaligned 16-byte store at the first place. The two write exactly
    the bytes a .. a + 15 of v's guest bytes in order; nothing reads or writes memory between them, and v does not change."""
    def f(L):
        if not any('REX_STVLX_C' in l for l in L): return L, 0
        L = list(L); n = 0; pend = None; dead = {}
        for i, l, st in _states(L):
            a = _SL.match(l); b = _SR.match(l)
            if a: pend = (i, a.group(2), _cv(st, 'ea'), a.group(1)); continue
            if b and pend:
                v = _cv(st, 'ea'); p = pend; pend = None
                if b.group(2) == p[1] and v[0] == p[2][0] and v[1] == p[2][1] + 16 and v[0] != ('k',): dead[i] = p
                continue
            if LABEL.match(l) or (pend and not (NOP.match(l) or re.match(r'^\s*(?:ea = [^;]*;|%s\.\w+ = [^;*]*;|simde_mm_store_\w+\(\((?:simde__m128i|float)?\*?\)?[^;]*;)\s*(?://.*)?$' % R_, l) and not re.search(r'REX_RAW_ADDR|LOAD|STORE|REX_STACK|ctx\.', l))): pend = None; continue
            if pend and re.match(r'^\s*simde_mm_store_\w+\((?:\([^()]*\))?%s\b' % pend[1], l): pend = None
        for i, p in dead.items():
            L[p[0]] = p[3] + 'if (s.Note((u32)(ea), 16u)) { simde_mm_storeu_si128((simde__m128i*)REX_RAW_ADDR(ea), REX_BSWAP128(simde_mm_load_si128((simde__m128i*)%s.u8))); REX_CARD(ea); }' % p[1]
            L[i] = p[3] + '// (batch 9: the right half went with the left one)'; n += 1
        return L, n
    print('i854_split_unaligned_store_joined: %d places' % each_body(root, f))
R_ = r'(?:l_|ll_|t_)?[rv]\d+'
_PLN = re.compile(r'^\s*((?:l_|ll_|t_)?r\d+)\.u64 = REX_LOAD_D_(U8|U16|U32)\(((?:l_|ll_|t_)?r\d+)\.u32, (-?\d+)\);\s*$')
def _pairs(L, W, far, fmt):
    """neighbouring loads of width W from one register at d and d + W, up to `far` lines apart with only register statements and loads between: fmt(lo dest, hi-address dest, base, d)"""
    L = list(L); n = 0; i = 0; bits = {8: 'U8', 16: 'U16', 32: 'U32'}[W]
    while i < len(L):
        a = _PLN.match(L[i])
        if not a or a.group(2) != bits or a.group(1) == a.group(3): i += 1; continue
        k = 0
        for j in range(i + 1, min(len(L), i + 40)):
            l = L[j]; b = _PLN.match(l)
            if b and b.group(2) == bits and b.group(3) == a.group(3) and abs(int(b.group(4)) - int(a.group(4))) == W // 8:
                between = '\n'.join(L[i + 1:j])
                if b.group(1) != a.group(1) and not re.search(r'\b%s\b' % re.escape(b.group(1)), between):
                    lo, hi = (a, b) if int(a.group(4)) < int(b.group(4)) else (b, a)
                    L[i] = '\t' + fmt(lo.group(1), hi.group(1), a.group(3), int(lo.group(4))); L[j] = '\t// (batch 9: this load is part of the one above)'; n += 1; k = 1
                break
            if NOP.match(l) or l.lstrip().startswith('//'): continue
            if not (_PLN.match(l) or re.match(r'^\s*(?:(?:l_|ll_|t_)?[rf]b?\d+\.\w+ = [^;{}]*;|cr\d\.compare[^;]*;|REX_PF_\w+\(.*\);)\s*(?://.*)?$', l)) or re.search(r'STORE|_sub_|CALL|BARRIER|SYNC', l): break
            w = re.match(r'^\s*((?:l_|ll_|t_)?r\d+)\.', l)
            if w and w.group(1) == a.group(3): break
            if j - i > far: break
        i += 1
    return L, n
def i863_two_words_one_doubleword(root):
    """Two neighbouring word loads as one doubleword load, one byte swap and a shift. The same bytes, read at one moment instead of two."""
    f = lambda x, y, b, d: '{ const u64 rex_w2_ = REX_LOAD_D_U64(%s.u32, %d); %s.u64 = rex_w2_ >> 32; %s.u64 = (u32)rex_w2_; }  // batch 9: two words' % (b, d, x, y)
    print('i863_two_words_one_doubleword: %d places' % each_body(root, lambda L: _pairs(L, 32, 8, f)))
_HARD = re.compile(r'REX_GUEST_|SYNC|EIEIO|__sync|volatile|\breserved\.|REX_TRAP|_sub_|REX_CALL|REX_PROMOTED|REX_TINY|BARRIER|INTERLOCK|REX_SKIP|ctx, base|Native')
_FST = re.compile(r'^(\s*)BANJO_HOT_STORE_D_(F32BE|F32ANY)(?:_C)?\((?:REX_R1\()?((?:l_|ll_|t_)?r\d+)\.u32\)?, (-?\d+), ((?:l_|ll_|t_)?f\d+)\.f64\);\s*$')
_FLD = re.compile(r'^(\s*)(\w+)\.(u32|u64|f64) = (?:double\()?REX_LOAD_D_(U32|F32)\((?:REX_R1\()?((?:l_|ll_|t_)?r\d+)\.u32\)?, (-?\d+)\)\)?;\s*$')
def i876_single_just_stored_taken_from_its_register(root):
    """A load of the single the same straight stretch has just stored (stfs f, d(r) ... lfs of d(r)) takes float(f) from the float register instead of the memory: no load, no
    byte swap, no wait for the store. No label, call or order for other threads stands between, and no store that could touch the place but one through the same base value at
    other bytes. The store itself stays. float(f) is what the store wrote, bit for bit."""
    def f(L):
        if not any('_F32BE' in l for l in L): return L, 0
        L = list(L); n = 0; AV = {}; names = []
        for i, l, st in list(_states(L)):
            if LABEL.match(l) or _HARD.search(l) or re.match(r'\s*(?:\}|#e)', l): AV = {}; continue  # (an arm's store may not have run)
            m = _FST.match(l)
            if m:
                v = _cv(st, m.group(3)); o = v[1] + int(m.group(4)); AV = {k: q for k, q in AV.items() if k[0] == v[0] and (k[1] + 4 <= o or o + 4 <= k[1])}
                if m.group(2) == 'F32BE': AV[(v[0], o)] = (i, m.group(5), [None])
                continue
            m = _FLD.match(l)
            if m:
                v = _cv(st, m.group(5)); h = AV.get((v[0], v[1] + int(m.group(6))))
                if h and (m.group(4) == 'F32') == (m.group(3) == 'f64'):
                    if h[2][0] is None:
                        h[2][0] = 'rex_sf%d_' % len(names); names.append(h[2][0]); L[h[0]] += '\n\t%s = float(%s.f64);  // batch 9: what the store above wrote' % (h[2][0], h[1])
                    x, s = m.group(2), m.group(3)
                    L[i] = m.group(1) + ('%s.f64 = double(%s);' if s == 'f64' else 'temp.f32 = %s%s;' if x == 'temp' else '%s.' + s + ' = std::bit_cast<u32>(%s);') % (('', h[2][0]) if x == 'temp' and s != 'f64' else (x, h[2][0])) + '  // (batch 9: just stored)'; n += 1
                continue
            if re.search(r'STORE|_SAVE|REX_STACK_VEC\(|REX_STV|DCBZ|SILENT|simde_mm_store\w+\(\(simde__m128i\*\)REX_', l):
                g = _RSTO.match(l)
                if g:
                    v = _cv(st, g.group(3)); o = v[1] + int(g.group(4) or 0); AV = {k: q for k, q in AV.items() if k[0] == v[0] and (k[1] + 4 <= o or o + _RW[g.group(2)] <= k[1])}
                elif not re.match(r'^\s*REX_CARD', l): AV = {}
        if n: L.insert(0, '\tfloat ' + ', '.join(names) + ';  // batch 9: singles just stored')
        return [y for x in L for y in x.split('\n')], n
    print('i876_single_just_stored_taken_from_its_register: %d places' % each_body(root, f))
_DAC = re.compile(r'\b(REX_LOAD_D_\w+?|BANJO_HOT_STORE_D_\w+?|REX_SILENT_D_\w+?|REX_CHANGED_D_\w+?)\(((?:l_|ll_|t_)?r\d+)\.u32, (-?\d+)')
def i884_one_pointer_for_one_object(root):
    """Accesses of one straight stretch through two registers whose values are the same one plus constants (r11 = r31 + 96, or a copy) take one register's pointer, with the
    difference in the displacement: one base + register for all of them. The register that the stretch uses most stays; the same addresses (they are mapped objects, so the
    sum does not wrap, the assumption idea 310 makes for r1)."""
    def f(L):
        L = list(L); n = 0; S = {}
        def done():
            nonlocal S, n
            for ro, A in S.items():
                R = {}
                for i, m, r, of, d, liv in A: R.setdefault(r, []).append((i, of, d))
                if len(R) < 2 or ro == ('k',): continue
                # the register to keep: its value must hold at every line of the others
                for r in sorted(R, key=lambda x: (-len(R[x]), x)):
                    ch = 0
                    for i, m, q, of, d, liv in A:
                        if q == r or r not in liv: continue
                        nd = of + d - liv[r]
                        if not 0 <= nd < 4096 or (nd & (_ALN(m) - 1)): continue
                        old = '%s(%s.u32, %d' % (m, q, d)
                        if old in L[i]: L[i] = L[i].replace(old, '%s(%s.u32, %d' % (m, r, nd)); ch += 1
                    n += ch
                    if ch: break
            S = {}
        for i, l, st in list(_states(L)):
            if LABEL.match(l) or _HARD.search(l): done(); continue
            for m in _DAC.finditer(l):
                if m.group(2)[-2:] == 'r1' and m.group(2) in ('r1', 'l_r1', 'll_r1'): pass
                v = _cv(st, m.group(2)); ro = v[0]
                if ro == ('k',): continue
                liv = {x: st[x][1] for x in st if re.fullmatch(r'(?:l_|ll_|t_)?r\d+', x) and st[x][0] == ro}
                if m.group(2) not in liv: liv[m.group(2)] = v[1]
                S.setdefault(ro, []).append((i, m.group(1), m.group(2), v[1], int(m.group(3)), liv))
        done(); return L, n
    print('i884_one_pointer_for_one_object: %d places' % each_body(root, f))
def _ALN(m): return 1 if '_U8' in m else 2 if '_U16' in m else 8 if '64' in m else 4
_REG = r'((?:l_|ll_|t_)?r\d+)'
_XACC = re.compile(r'\b(REX_LOAD_|BANJO_HOT_STORE_)(U8|U16|U32|U64|F32|F64|F64ANY|F32BE|F64BE|F32ANY)(_C)?\(' + _REG + r'\.u32 \+ ' + _REG + r'\.u32([,)])')
_XEA = re.compile(r'^(\s*(?:ea|temp\.u32) = \(?|\s*REX_PREFETCH\(|\s*REX_PF_\w+\()' + _REG + r'\.u32 \+ ' + _REG + r'\.u32')
_SZT = {'U8': 1, 'U16': 2, 'U32': 4, 'U64': 8, 'F32': 4, 'F64': 8, 'F64ANY': 4, 'F32BE': 4, 'F64BE': 8, 'F32ANY': 4}
def i890_known_index_in_displacement(root):
    """An address made of two registers of which one holds a small constant GCC cannot see any more (set before a loop, or before a label: `li r5,32 ... lvlx v0,r5,r11`) takes the
    constant itself: base + r11 with 32 in the instruction, the pointer the neighbours share. The same address."""
    def f(L):
        if not any('.u32 + ' in l for l in L): return L, 0
        L = list(L); n = 0
        for i, l, st in _states(L):
            if '.u32 + ' not in l: continue
            def k(r):
                v = _cv(st, r); return v[1] if v[0] == ('k',) and 0 <= v[1] < 16384 else None
            def acc(m):
                nonlocal n
                a, b = m.group(4), m.group(5); x = k(b); r = a
                if x is None: x = k(a); r = b
                if x is None or x & (_SZT[m.group(2)] - 1): return m.group(0)
                n += 1; return '%sD_%s%s(%s.u32, %d%s' % (m.group(1), m.group(2), m.group(3) or '', r, x, m.group(6))
            def adr(m):
                nonlocal n
                a, b = m.group(2), m.group(3); x = k(b); r = a
                if x is None: x = k(a); r = b
                if x is None: return m.group(0)
                n += 1; return '%s%s.u32 + %du' % (m.group(1), r, x) if 'REX_PF_' not in m.group(1) else '%s%s.u32 + %d' % (m.group(1), r, x)
            t = _XEA.sub(adr, _XACC.sub(acc, l))
            if t != l: L[i] = t
        return L, n
    print('i890_known_index_in_displacement: %d places' % each_body(root, f))
_CEA = re.compile(r'^\s*ea = \(?((?:l_|ll_|t_)?r\d+)\.u32(?: \+ (?:((?:l_|ll_|t_)?r\d+)\.u32|(-?\d+)u?))?\)?(?: & ~(?:0xF|15|127))?;\s*$')  # also '+ 16u', as idea 890 writes it
_PC_TOP = '''#ifndef REX_RQ  // batch 9: the PC's forms of the names the Switch's rules write into the copies
#define REX_RQ(r) ((r).u32)
#define REX_R1Q(r) ((r).u32)
#define REX_RQK(r, k) ((r).u32)
#define REX_R1QK(r, k) ((r).u32)
#endif
'''
_PC_LANES = '''
#if !defined(__aarch64__) && !defined(_M_ARM64) && !defined(REX_PC_LANES)  // batch 9 idea 935: the PC's forms of the lane operations that 1810b and 1813 write: one IEEE operation a lane, multiply-add fused as fmaf is
#define REX_PC_LANES 1
#ifndef REX_ADDR_D  // here, behind the last test of the name (REX_STACK_VEC): only the copies' text sees it
#define REX_ADDR_D(r, d) REX_RAW_ADDR((u32)(r) + (u32)(d))
#endif
typedef float float32x4_t __attribute__((vector_size(16)));
typedef float float32x2_t __attribute__((vector_size(8)));
typedef unsigned uint32x4_t __attribute__((vector_size(16)));
#define REX_PC_BOTH_(T, q, ...) \\
[[gnu::always_inline]] static inline T vadd##q##_f32(T a, T b) noexcept { return a + b; } \\
[[gnu::always_inline]] static inline T vsub##q##_f32(T a, T b) noexcept { return a - b; } \\
[[gnu::always_inline]] static inline T vmul##q##_f32(T a, T b) noexcept { return a * b; } \\
[[gnu::always_inline]] static inline T vdiv##q##_f32(T a, T b) noexcept { return a / b; } \\
[[gnu::always_inline]] static inline T vneg##q##_f32(T a) noexcept { return -a; } \\
[[gnu::always_inline]] static inline T vdup##q##_n_f32(float x) noexcept { return T{__VA_ARGS__}; } \\
[[gnu::always_inline]] static inline T vfma##q##_f32(T a, T b, T c) noexcept { T r; for (unsigned i = 0; i < sizeof(T) / 4; ++i) r[i] = __builtin_fmaf(b[i], c[i], a[i]); return r; }
REX_PC_BOTH_(float32x4_t, q, x, x, x, x)
REX_PC_BOTH_(float32x2_t, , x, x)
#undef REX_PC_BOTH_
#define vgetq_lane_f32(v, i) ((v)[i])
#define vget_lane_f32(v, i) ((v)[i])
template <class T> [[gnu::always_inline]] static inline T RexPcLanesBe(const void* p) noexcept { T r; for (unsigned i = 0; i < sizeof(T) / 4; ++i) { u32 w; __builtin_memcpy(&w, (const uint8_t*)p + 4 * i, 4); r[i] = std::bit_cast<float>(__builtin_bswap32(w)); } return r; }
template <class T> [[gnu::always_inline]] static inline void RexPcLanesToBe(void* p, T v) noexcept { for (unsigned i = 0; i < sizeof(T) / 4; ++i) { const u32 w = __builtin_bswap32(std::bit_cast<u32>(float(v[i]))); __builtin_memcpy((uint8_t*)p + 4 * i, &w, 4); } }
typedef uint8_t uint8x16_t __attribute__((vector_size(16)));
typedef uint8_t uint8x8_t __attribute__((vector_size(8)));
#define REX_PC_BYTES_(B, F, q) \\
[[gnu::always_inline]] static inline B vld1##q##_u8(const uint8_t* p) noexcept { B r; __builtin_memcpy(&r, p, sizeof(r)); return r; } \\
[[gnu::always_inline]] static inline void vst1##q##_u8(uint8_t* p, B v) noexcept { __builtin_memcpy(p, &v, sizeof(v)); } \\
[[gnu::always_inline]] static inline B vrev32##q##_u8(B v) noexcept { B r; for (unsigned i = 0; i < sizeof(B); ++i) r[i] = v[i ^ 3u]; return r; } \\
[[gnu::always_inline]] static inline F vreinterpret##q##_f32_u8(B v) noexcept { return (F)v; } \\
[[gnu::always_inline]] static inline B vreinterpret##q##_u8_f32(F v) noexcept { return (B)v; }
REX_PC_BYTES_(uint8x16_t, float32x4_t, q)
REX_PC_BYTES_(uint8x8_t, float32x2_t, )
#undef REX_PC_BYTES_
#define REX_SL4_LOAD(p) RexPcLanesBe<float32x4_t>(p)
#define REX_SL4_STORE(p, v) RexPcLanesToBe<float32x4_t>((p), (v))
#define REX_SL2_LOAD(p) RexPcLanesBe<float32x2_t>(p)
#define REX_SL2_STORE(p, v) RexPcLanesToBe<float32x2_t>((p), (v))
#define REX_SP_LOAD(p) RexPcLanesBe<float32x4_t>(p)
#define REX_SP_STORE(p, v) RexPcLanesToBe<float32x4_t>((p), (v))
template <int A, int B, int C, int D> [[gnu::always_inline]] static inline uint32x4_t RexSpSigns() noexcept { return uint32x4_t{A ? 0x80000000u : 0u, B ? 0x80000000u : 0u, C ? 0x80000000u : 0u, D ? 0x80000000u : 0u}; }
#if defined(REX_FNMADD_SIGN_EXACT)
[[gnu::always_inline]] static inline float32x4_t RexSpNegate(float32x4_t v, uint32x4_t m) noexcept { return (float32x4_t)((uint32x4_t)v ^ (m & (uint32x4_t)(v == v))); }
#else
[[gnu::always_inline]] static inline float32x4_t RexSpNegate(float32x4_t v, uint32x4_t m) noexcept { return (float32x4_t)((uint32x4_t)v ^ m); }
#endif
#endif
'''
def i935_pc_forms(root):
    """Not an idea, nothing on the Switch changes (text only in branches it does not take): the forms the PC build needs for the names and helpers that 809, 850, 916, Y's 1700, 1712, 1730 and J's 2909
    write: the 32-bit register for the address's 64-bit self, the double's conversions for the single's, SSE for NEON. Runs last."""
    n = 0; p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'; s = s.replace('\r\n', '\n'); t = s
    def put(a, b):
        nonlocal s, n
        if a in s and b not in s: s = s.replace(a, b, 1); n += 1
    m = re.search(r'^#define REX_R1\(x\) \(\(u32\)\(x\)\).*\n', s, re.M)
    if m and '#ifndef REX_RQ ' not in s: s = s[:m.end()] + _PC_TOP + s[m.end():]; n += 1
    put('REX_COPY_RAW(n, rd, e, rs, d) (s.Note((u32)(rd) + (u32)(e), (n)) ? rex_copy_raw_<(n)>(REX_ADDR_D(rd, e), REX_ADDR_D(rs, d)) : (void)0)\n',
        'REX_COPY_RAW(n, rd, e, rs, d) (s.Note((u32)(rd) + (u32)(e), (n)) ? rex_copy_raw_<(n)>(REX_COPY_AT_(rd, e), REX_COPY_AT_(rs, d)) : (void)0)\n#if defined(REX_ADDR_D)\n#define REX_COPY_AT_(r, d) REX_ADDR_D(r, d)\n#else\n#define REX_COPY_AT_(r, d) REX_RAW_ADDR((u32)(r) + (u32)(d))\n#endif\n')
    # Y 1712: conversions of a single
    a = s.find('[[gnu::always_inline]] static inline int64_t RexFctidzS(double d)')
    if a >= 0 and '#if defined(__aarch64__)  // 935' not in s:
        b = s.index('#endif', a); pc = ''.join('[[gnu::always_inline]] static inline int64_t %s(double d) noexcept { return rex::ppc::%s(d); }\n' % (x, y) for x, y in (('RexFctidzS', 'fctidz'), ('RexFctidS', 'fctid'), ('RexFctiwzS', 'fctiwz'), ('RexFctiwS', 'fctiw')))
        s = s[:a] + '#if defined(__aarch64__)  // 935\n' + s[a:b] + '#else\n' + pc + '#endif\n' + s[b:]; n += 1
    # Y 1700: four words as two pairs
    a = s.find('simde__m128i RexPack4Lanes(u32 l0, u32 l1, u32 l2, u32 l3) noexcept {\n')
    if a >= 0 and '  // 935b' not in s:
        a = s.index('{\n', a) + 2; b = s.index('\n}', a); s = s[:a] + '#if defined(__aarch64__)  // 935b\n' + s[a:b] + '\n#else\n  return simde_mm_set_epi32((int)l3, (int)l2, (int)l1, (int)l0);\n#endif' + s[b:]; n += 1
    # Y 1730: the bytes of each word
    x = '#define REX_BSWAP32X4(v) simde__m128i_from_neon_u8(vrev32q_u8(simde__m128i_to_neon_u8(v)))\n'
    if x in s and '  // 935c' not in s:
        s = s.replace(x, '#if defined(__aarch64__)  // 935c\n' + x + '#else\n#define REX_BSWAP32X4(v) simde_mm_shuffle_epi8((v), simde_mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3))\n#endif\n', 1); n += 1
    if ('RexSpNegate(' in s or 'REX_SL4_LOAD(' in s or 'REX_FMULS_LANE(' in s) and 'REX_PC_LANES' not in s:
        a = s.find('// batch 10, idea 1836')  # (1836's own PC forms use the names)
        s = s[:a] + _PC_LANES.lstrip('\n') + s[a:] if a >= 0 else s.rstrip('\n') + '\n' + _PC_LANES.lstrip('\n'); n += 1
    if s != t: wr(p, s.replace('\n', nl))
    print('i935_pc_forms: %d places' % n)
