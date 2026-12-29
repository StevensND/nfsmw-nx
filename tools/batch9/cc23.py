"""Batch 11, agent CC: bytes and halfwords beside each other are read at once (5559), a remainder by a power of two is a mask (5560), the class table names the function in front of a promoted
call (5561), a tiny function at its call works on the copy's registers (5562), a word of the
context nobody reads is not written (5563), a loop without calls works on locals, not on the context's registers (5564), a value that
only the plain statements of one function read stands in a local (5565), an lvlx of which only the first
bytes are read loads those alone (5566)"""
import re, os, sys, glob
if (TOOLS_ := os.path.dirname(os.path.dirname(os.path.abspath(globals().get('__file__') or 'x')))) not in sys.path: sys.path.append(TOOLS_)
import line_reader   # (which names write a register they are handed)
IDEAS = {}
_B = r'(?:REX_RQZ?\((?:ctx\.|l_|ll_|m_|t_)?r\d+\)|(?:ctx\.|l_|ll_|m_|t_)?r\d+\.u32)'
_D = r'(?:ctx\.|l_|ll_|m_|t_)?r\d+'
_N8 = re.compile(r'\t(?P<d>%s)\.u64 = (?P<v>REX_VALUE_LOAD\()?REX_LOAD_D_U8\((?P<b>%s), (?P<o>-?\d+)\)(?(v)\));(?:  // [^\n]*)?\Z' % (_D, _B))
_N16 = re.compile(r'\t(?P<d>%s)\.u64 = (?P<v>REX_VALUE_LOAD\()?(?P<q>REX_Q16\()?REX_LOAD_D_U16\((?P<b>%s), (?P<o>-?\d+)\)(?(q)\))(?(v)\));(?:  // [^\n]*)?\Z' % (_D, _B))
_CALM = re.compile(r'\t(?:(?:ctx\.|l_|ll_|m_|t_)?[rf]b?\d+\.\w+ = [^;{}]*;|cr\d\.compare<\w+>\([^;{}]*\);|REX_PF_\w+\([^;{}]*\);|ea = [^;{}]*;)?(?:\s*//[^\n]*)?\Z')
_HARD = re.compile(r'STORE|_sub_|CALL|BARRIER|SYNC|GUEST|asm|fence|INTERLOCKED|DCB|__imp|REX_MM')
reg = lambda b: re.search(r'(?:ctx\.|l_|ll_|m_|t_)?r\d+', b)[0]
_word = lambda r: r'(?<![\w.])%s(?!\w)' % re.escape(r)
_other = lambda r: r'(?<![\w.])(?:l+|m|t)_%s(?!\w)' % r[4:] if r.startswith('ctx.') else r'\bctx\.%s(?!\w)' % r.split('_')[-1]      # the name it may have as well (`PPCRegister& l_r9 = ctx.r9;`)
_HEAD = re.compile(r'(?:.*\b)?static .*?\b([fo])_sub_\w+\(PPCContext.*\{\Z')
_NST = re.compile(r'STORE_D_(U8|U16|U32|F32BE|U64|F64BE)\((?:REX_\w+\()?((?:ctx\.|l_|ll_|m_|t_)?r\d+)(?:\.u32)?\)?, (-?\d+),')
def _stored(L, i, b, o, size, back=40):
    """a store narrower than SIZE to one of the bytes, a few lines before: a load that spans it waits until it has left the store buffer (27 to 43 cycles on the console)"""
    for l in L[max(0, i - back):i]:
        for m in _NST.finditer(l):
            z = {'U8': 1, 'U16': 2, 'U32': 4, 'F32BE': 4}.get(m[1], 8)
            if m[2] == b and z < size and int(m[3]) < o + size and o < int(m[3]) + z: return True
    return False
def _file59(s):
    if s.count('REX_LOAD_D_U8(') + s.count('REX_LOAD_D_U16(') < 2: return s, 0
    L = s.split('\n'); n = 0; i = -1; rare = False
    while i + 1 < len(L):
        i += 1
        if L[i].endswith('{') and 'PPCContext' in L[i]: h = _HEAD.match(L[i]); rare = bool(h) and h[1] == 'o'      # (the way back into the whole function: runs next to never)
        if rare: continue
        a, w = _N8.match(L[i]), 1
        if not a: a, w = _N16.match(L[i]), 2
        if not a: continue
        b0 = reg(a['b'])
        if b0 == a['d'] or re.fullmatch(_other(b0), a['d']) or re.fullmatch(r'(?:ctx\.|l_|ll_|m_)r1', b0): continue
        for j in range(i + 1, min(len(L), i + 60)):
            l = L[j]; q = (_N8 if w == 1 else _N16).match(l)
            if q and reg(q['b']) == b0 and abs(int(q['o']) - int(a['o'])) == w:
                between = '\n'.join(L[i + 1:j])
                if q['d'] == a['d'] or re.search(_word(q['d']) + '|' + _other(q['d']), between) or re.fullmatch(_other(q['d']), a['d']): break
                lo, hi = (a, q) if int(a['o']) < int(q['o']) else (q, a); o = int(lo['o'])
                if w == 2 and o & 3: break        # (a word that is not aligned may lie on two lines)
                if _stored(L, i, b0, o, 2 * w): break
                val = lambda m, t: '%s.u64 = %s;' % (m['d'], 'REX_VALUE_LOAD(%s)' % t if m['v'] else t)
                L[i] = ('\t{ const uint32_t rex_n2_ = __builtin_bswap16(REX_LOAD_D_U16(%s, %d)); %s %s }  // batch 11, idea 5559: two bytes' % (a['b'], o, val(lo, 'rex_n2_ & 0xFFu'), val(hi, '(uint32_t)(rex_n2_ >> 8)')) if w == 1 else
                        '\t{ const uint32_t rex_n2_ = REX_LOAD_D_U32(%s, %d); %s %s }  // batch 11, idea 5559: two halfwords' % (a['b'], o, val(lo, '(uint32_t)(rex_n2_ >> 16)'), val(hi, 'rex_n2_ & 0xFFFFu')))
                L[j] = '\t// (idea 5559: this load is part of the one above)'; n += 1; break
            if not _CALM.match(l) or _HARD.search(l): break
            x = re.match(r'\t(\S+?)\.\w+ = ', l)
            if x and (x[1] == b0 or re.fullmatch(_other(b0), x[1])): break
    return '\n'.join(L), n
def wr(p, t): open(p, 'w', encoding='utf-8', newline='').write(t)
_R = r'(?:ctx\.|l_|ll_|m_|t_)?r\d+'
_DIV = re.compile(r'\t(?P<q>%s)\.u64 = rex::ppc::divwu\((?P<n>%s)\.u32, (?P<d>%s)\.u32\);\Z' % (_R, _R, _R))
_TRAP = re.compile(r'\tif \(REX_NX_TRAPS_ON && [^{}]*\)(?: \[\[unlikely\]\])? \{ (?:REX_TRAP_SAID\(\d+\);|s\.Open\(\); return;) \}\Z')
_WRITES = re.compile(r'\t(%s)(?:\.\w+)? (?:=|\+=|-=|\|=|&=) ' % _R)
def _file60(s):
    if 'divwu(' not in s: return s, 0
    L = s.split('\n'); n = 0; rare = False
    for i in range(len(L)):
        if L[i].endswith('{') and 'PPCContext' in L[i]: h = _HEAD.match(L[i]); rare = bool(h) and h[1] == 'o'
        m = _DIV.match(L[i])
        if rare or not m: continue
        q, a, d = m['q'], m['n'], m['d']
        if q in (a, d) or a == d: continue
        mul = re.compile(r'\t(%s)\.s64 = (?:int64_t\(%s\.s32\) \* int64_t\(%s\.s32\)|int64_t\(%s\.s32\) \* int64_t\(%s\.s32\));\Z' % ((_R,) + tuple(map(re.escape, (q, d, d, q)))))
        j = k = None; p = None; wrote = set()
        for x in range(i + 1, min(len(L), i + 14)):
            l = L[x]
            if j is None:
                g = mul.match(l)
                if g and not wrote & {q, d, a}: j, p, late = x, g[1], set(); continue
            elif re.fullmatch(r'\t%s\.u64 = %s\.u64 - %s\.u64;' % (_R, re.escape(a), re.escape(p)), l) and not late & {a, p} and p != a: k = x; break
            if not (_CALM.match(l) or _TRAP.match(l)) or _HARD.search(l): break
            w = _WRITES.match(l)
            if w: (wrote if j is None else late).add(w[1])
        if k is None or re.search(_word(p), '\n'.join(L[i + 1:j])) and p not in (q, d): continue
        # the divisor may be the product's register: the test of the trap reads it before it is written over
        t = L[k].split('.u64 = ')[0].strip()
        L[i] = ('\t{ const uint64_t rex_dn_ = %s.u64; const uint32_t rex_dd_ = %s.u32; int64_t rex_dp_; uint64_t rex_dm_;  // batch 11, idea 5560: the remainder by a power of two is a mask\n'
                '\tif (__builtin_expect_with_probability((int32_t)rex_dd_ > 1 && !(rex_dd_ & (rex_dd_ - 1u)), 1, 0.9)) { %s.u64 = (uint32_t)rex_dn_ >> __builtin_ctz(rex_dd_); rex_dp_ = (int64_t)(rex_dn_ & (uint64_t)(0u - rex_dd_)); rex_dm_ = rex_dn_ & ~(uint64_t)(0u - rex_dd_); }\n'
                '\telse { %s.u64 = rex::ppc::divwu((uint32_t)rex_dn_, rex_dd_); rex_dp_ = int64_t(%s.s32) * int64_t((int32_t)rex_dd_); rex_dm_ = rex_dn_ - (uint64_t)rex_dp_; }') % (a, d, q, q, q)
        L[j] = '\t%s.s64 = rex_dp_;' % p; L[k] = '\t%s.u64 = rex_dm_; }' % t; n += 1
    return '\n'.join(L), n
def _files(root): return sorted(glob.glob(root + '/app/generated/hot/n_*.h'))
def i5559_narrow_neighbours_at_once(root):
    """Two bytes (or halfwords) that lie beside each other, read off one register in one straight stretch with only register work and loads between: one load of twice the width, taken apart. The same bytes, read at one moment instead of
    two, which the guest's two loads may do as well (nothing is ordered between them: no fence, no store, no call in between)."""
    n = 0; k = 0
    for f in _files(root):
        s = open(f, encoding='utf-8', newline='').read(); t, m = _file59(s)
        if m:
            n += m; k += 1; wr(f, t)
    print('i5559_narrow_neighbours_at_once: %d places in %d files' % (n, k))
def i5560_remainder_by_a_power_of_two(root):
    """`q = n / d; n - q * d` with a divisor known at run time only (the size of a hash table, of a ring, an alignment): is d a power of two (above 1, below 2^31)? Then the quotient is a shift, the product and the remainder are masks; else the
    old text. The same three registers, bit for bit; the trap for a divisor of 0 stays where it stands."""
    n = 0; k = 0
    for f in _files(root):
        s = open(f, encoding='utf-8', newline='').read(); t, m = _file60(s)
        if m: n += m; k += 1; wr(f, t)
    print('i5560_remainder_by_a_power_of_two: %d places in %d files' % (n, k))
IDEAS['i5560_remainder_by_a_power_of_two'] = i5560_remainder_by_a_power_of_two
IDEAS['i5559_narrow_neighbours_at_once'] = i5559_narrow_neighbours_at_once

# ---- 5561: the class table names the function
_TABLES61 = {}
def _class_tables(root):
    """{(slot, function): the class tables of the image's read-only data that hold it there} (tools/trusted_calls.py's reader, as idea 3508b's), once a process; None where the driver gave no image (IMAGE_PATH)"""
    path = globals().get('IMAGE_PATH'); gen = root + '/app/generated'
    if not path: return None
    if (path, gen) not in _TABLES61:
        tools = os.path.dirname(os.path.dirname(os.path.abspath(globals().get('__file__') or 'x')))   # (batch9/ lies in tools/)
        if os.path.isfile(tools + '/trusted_calls.py') and tools not in sys.path: sys.path.insert(0, tools)
        import io, guest_image, trusted_calls   # io.open: the driver's `open` would keep the image
        known = set()
        for p in glob.glob(gen + '/*_init.cpp'):
            with io.open(p, encoding='utf-8', errors='replace') as f: known.update(int(x, 16) for x in re.findall(r'\{ 0x([0-9A-Fa-f]{8}), \w+ \}', f.read()))
        with io.open(path, 'rb') as f: data = f.read()
        try: image = trusted_calls.Image(data, known or trusted_calls.functions_of(gen), guest_image.gen_image_base(gen))
        except SystemExit as e: raise RuntimeError(str(e))   # (not a PE image: this rule only is taken back)
        for (slot, fn), v in image.at.items():
            if any(image.word(t + slot) != fn for t in v): raise RuntimeError('a class table does not hold what its list says')
        _TABLES61[path, gen] = {k: tuple(v) for k, v in image.at.items()}
    return _TABLES61[path, gen]
_ASK = re.compile(r'REX_PROMOTED_IS\(ctr\.u32, 0x([0-9A-F]{8})u\)')
_CTR = re.compile(r'\tctr\.u64 = (%s)\.u64;\Z' % _R)
_SLOT = re.compile(r'\t(?P<x>%s)\.u64 = (?P<e>REX_LOAD_D_U32\((?:REX_RQZ?\()?(?P<t>%s)(?:\.u32)?\)?, (?P<o>\d+)\)|REX_LOAD_U32\((?P<g>t\w+) \? m?l?_?r1\.u32 : (?P<t2>%s)\.u32(?: \+ (?P<o2>\d+))?\));\Z' % (_R, _R, _R))
_OBJ = re.compile(r'\t(?P<t>%s)\.u64 = (?:REX_VALUE_LOAD\()?(?:REX_LOAD_D_U32\((?:REX_RQZ?\()?(?P<a>%s)(?:\.u32)?\)?, 0\)|REX_LOAD_I_U32\((?:REX_RQZ?\()?(?P<b>%s)(?:\.u32)?\)?\)|REX_LOAD_U32\((?:t\w+ \? m?l?_?r1\.u32 : )?(?P<c>%s)\.u32\))' % (_R, _R, _R, _R))
def _places61(L, at):
    """(slot's line, its match, the register, F, the class tables that hold F there, the object's register within its function)"""
    rare = False; head = 0; P = []
    for i in range(len(L)):
        if L[i].endswith('{') and 'PPCContext' in L[i]: h = _HEAD.match(L[i]); rare = bool(h) and h[1] == 'o'; head = i
        F = _ASK.findall(L[i])
        if rare or not F: continue        # (several functions asked one behind the other: the first is the usual one; the value is the slot's own word for all of them)
        r = None
        for j in range(i - 1, max(0, i - 40), -1):
            l = L[j]
            if l.startswith('loc_') or l[:1] == '}': break
            if r is None:
                c = _CTR.match(l)
                if c: r = c[1]
                elif re.search(r'\bctr\.\w+ = ', l): break
                continue
            m = _SLOT.match(l)
            if m and m['x'] == r:
                t = m['t'] or m['t2']; V = at.get((int(m['o'] or m['o2'] or 0), int(F[0], 16)), ()); o = None
                if not V or t in ('l_r1', 'm_r1', 'ctx.r1'): break
                for k in range(j - 1, max(head, j - 30), -1):
                    q = _OBJ.match(L[k])
                    if q and q['t'] == t: o = q['a'] or q['b'] or q['c']; break
                    if re.search(_word(t) + r'\.\w+ (?:=|\+=) ', L[k]): break
                P.append((j, m, r, F[0], V, (head, o) if o else None)); break
            if re.search(_word(r) + r'\.\w+ (?:=|\+=) ', l): break
    return P
def _file61(s, at):
    if 'REX_PROMOTED_IS(' not in s: return s, 0
    L = s.split('\n'); n = 0; P = _places61(L, at)
    for j, m, r, F, V, o in P:
        # more than two tables: those that hold the functions of the other calls through this register, too (a choice only: each table asked for holds F)
        if len(V) > 2 and o:
            for q in sorted((q for q in P if q[5] == o and q[4] != V), key=lambda q: (len(q[4]), abs(q[0] - j))):
                W = tuple(v for v in V if v in q[4]); V = W or V
                if len(V) <= 2: break
        if len(V) > 2: continue
        t = m['t'] or m['t2']; ask = '%s.u32 == 0x%08Xu' % (t, V[0]) if len(V) == 1 else '(%s.u32 == 0x%08Xu) | (%s.u32 == 0x%08Xu)' % (t, V[0], t, V[1])
        if m['g']: ask = '(!%s) & (%s)' % (m['g'], ask)
        L[j] = '\t%s.u64 = __builtin_expect_with_probability(%s, 1, 0.98) ? 0x%su : (uint64_t)(%s);  // batch 11, idea 5561: the class table names the function' % (r, ask, F, m['e']); n += 1
    return '\n'.join(L), n
def i5561_class_table_names_the_function(root):
    """A promoted virtual call whose function F stands at this slot in one class table V of the image, or in two (of more only those that hold the functions of the other calls on this object, too): `table == V` gives F, the slot is loaded for other tables only. Exact: V lies in the image's read-only data, its word at the slot is F
    (looked up here); the register and ctr hold the same number on both ways, the test behind stays. (Idea 3810b's thought, as a value instead of another test: nothing else in the line changes.)"""
    at = _class_tables(root)
    if not at: print('i5561_class_table_names_the_function: 0 places (no image given)'); return
    n = 0; k = 0
    for f in _files(root):
        s = open(f, encoding='utf-8', newline='').read(); t, m = _file61(s, at)
        if m: n += m; k += 1; wr(f, t)
    print('i5561_class_table_names_the_function: %d places in %d files' % (n, k))
IDEAS['i5561_class_table_names_the_function'] = i5561_class_table_names_the_function
# ---- 5562: a tiny function at its call works on the copy's own registers
_TB = re.compile(r'static inline void tiny_sub_([0-9A-F]{8})\(PPCContext& __restrict ctx, uint8_t\* base\) \{\r?\n(.*?)\r?\n\}', re.S)
_CTX = re.compile(r'\bctx\.(\w+)')
_NOTE = re.compile(r'REX_(?:PROMOTED_(?:IS|CALL)|TRUSTED_CALL|CARD\w*|PF_\w+|PREFETCH\w*|ONE_FORM|STACK_RANGE|LOW_|RQZ?|LOAD\w*|STORE\w*|VALUE_LOAD|KA|R1\w*|WORDS_APART|COUNT_\w+|SSASR_MEMO_NOTE|FUNC_PROLOGUE|FORGET|QUERY_TIMEBASE|LOOP_(?:IN|OUT|LOCAL|BARRIER\w*))\Z|(?:dis|en)ableFlushMode\w*\Z')
_CALLISH = re.compile(r'sub_[0-9A-F]{8}|CALL|LEAF|INL\b|INL_|Native|hand::|setjmp|longjmp|DECLINED|TRAP_SAID|OWN\b|\bctx\b(?!\.)|__imp__')
class _Fail(Exception): pass
def _quiet_macros(text):
    """the header's macros none of whose forms names the context, itself or through another macro"""
    body = {}
    for m in re.finditer(r'^[ \t]*#[ \t]*define[ \t]+(\w+)(?:\(([^)\n]*)\))?((?:[^\n]*\\\r?\n)*[^\n]*)', text, re.M): body.setdefault(m[1], []).append(m[3])
    uses = {n: set(re.findall(r'[A-Za-z_]\w*', re.sub(r'\b(?:ctx|REX_CTX_NAME)\.fpscr\b', '', ' '.join(b)))) for n, b in body.items()}; loud = {n for n, u in uses.items() if u & {'ctx', 'REX_CTX_NAME', 'PPCContext', 'setjmp', 'longjmp'}}
    while True:
        more = {n for n, u in uses.items() if n not in loud and u & loud}
        if not more: return set(uses) - loud
        loud |= more
def _tiny_bodies(text):
    """{address: (the statements, the context's registers it reads before it writes them, those it writes, the function it ends in or None)} of the tiny functions without a jump or another call"""
    out = {}
    for m in _TB.finditer(text):
        b = [re.sub(r'\s*//.*', '', l).strip() for l in m[2].split('\n')]; b = [l for l in b if l and l != 'REX_FUNC_PROLOGUE();']
        if b[-2:] == ['{ REX_CARD_FLUSH_G(); return; }', 'REX_CARD_FLUSH_G();']: b[-2:] = ['REX_CARD_FLUSH_G();', 'return;']      # (the same on its one way)
        t = re.match(r'REX_MUSTTAIL return ((?:__imp__)?sub_[0-9A-F]{8})\(ctx, base\);\Z', b[-1]) if b else None
        if len(b) < 2 or not t and b[-1] != 'return;' or re.search(r'\b(?:if|goto|return|for|while|switch|static|asm)\b|\bctx\b(?!\.)|sub_|__imp__|CALL|loc_|[{}]|SYNC|INTERLOCK|CAS|REX_MM|TRAIL', re.sub(r'\{\}', '', '\n'.join(b[:-1]))): continue
        read, wrote = set(), set()
        for l in b[:-1]:
            w = re.match(r'ctx\.(\w+)\.(?:u64|s64|f64) = ', l); r = set(_CTX.findall(l[w.end():] if w else l))
            read |= r - wrote
            if w: wrote.add(w[1])
        if not (read | wrote) - {'r1', 'r13'} or wrote & {'r1', 'r13', 'lr'} or 'fpscr' in read: continue
        out[m[1]] = (b[:-1], read, wrote, t and t[1])
    return out
_bare = lambda l: re.sub(r'("(?:[^"\\]|\\.)*")|\s*//.*|\s*/\*.*?\*/', lambda m: '""' if m[1] else '', l)      # without comments and the insides of strings
def _split(t):
    """one line's statements: ('s', text) | ('b', [..]) | ('if', condition, then, else); None where the line is no whole"""
    i = 0; n = len(t)
    def closing(i):
        d = 0
        while i < n:
            if t[i] in '([{': d += 1
            elif t[i] in ')]}':
                d -= 1
                if not d: return i
            elif t[i] == '"':
                i = t.find('"', i + 1)
                if i < 0: raise ValueError
            i += 1
        raise ValueError
    def skip(i):
        while i < n and (t[i].isspace() or t.startswith('[[', i) or t.startswith('//', i)):
            i = n if t.startswith('//', i) else t.index(']]', i) + 2 if t[i] == '[' else i + 1
        return i
    def one(i):
        i = skip(i)
        if i >= n: raise ValueError
        if t[i] == '{': return block(i)
        if t[i] == '}': raise ValueError
        m = re.compile(r'if (?:constexpr )?\(').match(t, i)
        if m:
            e = closing(m.end() - 1); a, j = one(e + 1); k = skip(j)
            if t.startswith('else', k) and not t[k + 4:k + 5].isalnum(): b, j = one(k + 4)
            else: b = None
            return ('if', t[m.end():e], a, b), j
        if re.compile(r'(?:for|while|do|switch|else|case|default)\b').match(t, i): raise ValueError
        j = i; d = 0
        while j < n and (t[j] != ';' or d):
            if t[j] in '([{': d += 1
            elif t[j] in ')]}':
                d -= 1
                if d < 0: raise ValueError
            j += 1
        if j >= n: raise ValueError
        return ('s', t[i:j].strip(), i), j + 1
    def block(i):
        e = closing(i); out = []; j = skip(i + 1)
        while j < e: x, j = one(j); out.append(x); j = skip(j)
        if j != e: raise ValueError
        return ('b', out), e + 1
    try:
        out = []; i = skip(0)
        while i < n: x, i = one(i); out.append(x); i = skip(i)
        return out
    except (ValueError, IndexError): return None
class _Later:
    """who reads the context's register X behind a place of a copy, over jumps, members and their callers: dead(line, offset, X)"""
    def __init__(self, L, tiny, whole, quiet):
        self.L = L; self.tiny = tiny; self.whole = whole; self.quiet = quiet; self.trees = {}; self.fn = [None] * len(L); self.lab = {}; self.heads = {}; self.calls = {}; self.close = {}; self.open = {}; self.bad = set(); h = None; st = []; pp = []
        for i, l in enumerate(L):
            if l.endswith('{') and 'PPCContext' in l and l[:1] not in '\t ':
                h = i; m = re.search(r'\b([fo]_sub_\w+)\(PPCContext', l); st = [i]
                if m: self.heads[m[1]] = i
            self.fn[i] = h
            if 'f_sub_' in l:                                       # (every place that names a member calls it, in whatever form)
                for m in re.finditer(r'\bf_sub_[0-9A-F]{8}\b(?!\(PPCContext)', l): self.calls.setdefault(m[0], []).append((i, m.start()))
            if h is None: continue
            m = re.match(r'(loc_\w+):', l)
            if m: self.lab[h, m[1]] = i
            if l[:1] == '#':
                d = l[1:].split()[0] if l[1:].split() else ''
                if d in ('if', 'ifdef', 'ifndef'): pp.append([i])
                elif d in ('else', 'elif') and pp: pp[-1].append(i)
                elif d == 'endif' and pp:
                    g = pp.pop() + [i]
                    for k, a in enumerate(g[:-1]): self.close.setdefault(a, set()).update(g[k + 1:])
                elif d in ('else', 'elif', 'endif'): self.bad.add(h)
                continue
            q = '' if i == h else _bare(l)
            for c in q:
                if c == '{' : st.append(i)
                elif c == '}' and not st: self.bad.add(h)
                elif c == '}':
                    a = st.pop()
                    if a != i and a != h: self.close.setdefault(a, set()).add(i); self.open.setdefault(i, set()).add(a)
            if l[:1] == '}':
                if st or pp: self.bad.add(h)
                h = None; st = []; pp = []
    def tree(self, i):
        if i not in self.trees: self.trees[i] = _split(re.sub(r'^loc_\w+:;?|"(?:[^"\\]|\\.)*"|/\*.*?\*/', lambda m: ' ' * len(m[0]), self.L[i]))
        return self.trees[i]
    def dead(self, i, off, X):
        self.X = X; self.w = re.compile(r'\bctx\.%s(?!\w)' % X); self.full = re.compile(r'ctx\.%s(?:\.(?:u64|s64|f64))? = ' % X); self.todo = []; self.seen = set()
        try:
            self.line(i, off)
            while self.todo: self.line(*self.todo.pop())
            return True
        except _Fail: return False
    def dead_from(self, i, X):
        """the same for all that stands from line i on"""
        self.X = X; self.w = re.compile(r'\bctx\.%s(?!\w)' % X); self.full = re.compile(r'ctx\.%s(?:\.(?:u64|s64|f64))? = ' % X); self.todo = [(i, None)]; self.seen = {(i, None)}
        try:
            while self.todo: self.line(*self.todo.pop())
            return True
        except _Fail: return False
    def push(self, i, off=None):
        if (i, off) not in self.seen: self.seen.add((i, off)); self.todo.append((i, off))
    def line(self, i, off):
        l = self.L[i]
        if self.fn[i] is None or self.fn[i] in self.bad: raise _Fail
        if off is None and l[:1] == '}': return self.leave(i)      # (the end of a function)
        if off is None and l[:1] == '#':
            for e in self.close.get(i, ()): self.push(e + 1)
            return self.push(i + 1)
        c = _bare(l)
        if re.search(r'\b(?:break|continue)\b|\bgoto (?!loc_)|\[[&=]', c): raise _Fail      # (ways this reader does not follow)
        if re.search(r'\bswitch\b', c):                             # (to every one of its cases; to its end by the edge below)
            for e in self.close.get(i, ()):
                for k in range(i + 1, e):
                    if re.match(r'\s*(?:case|default)\b', self.L[k]): self.push(k)
        t = self.tree(i)
        if t is None:                                               # part of a construct over lines: its writes prove nothing
            if off is not None or c.rstrip()[-1:] not in ('{', '}', ';', ':') and c.strip() not in self.quiet and not _NOTE.match(c.strip()): raise _Fail
            for x in re.split(r'[;{}]', re.sub(r'\bif \(s\.(?:Open|Stopped)\(\)\) return;', '', c)):
                x = x.strip(); g = re.search(r'\bgoto (loc_\w+)', x); r = re.search(r'\breturn\b', x)
                if g and g.start(): self.reads(x[:g.start()]); x = x[g.start():]
                elif r and r.start(): self.reads(x[:r.start()]); x = x[r.start():]
                self.stmt(x, i)
            for e in self.close.get(i, ()): self.push(e)
            for a in self.open.get(i, ()): self.push(a)
            return self.push(i + 1)
        self.at = off; self.i = i; self.live = off is None
        if self.seq(t): self.push(i + 1)
        elif off is not None and not self.met: raise _Fail
    def seq(self, t):
        """does a way go on behind these statements with X as it was?"""
        self.met = False if self.at is not None and not self.live else True
        on = self.live
        for x in t: on = self.node(x, on)
        return on
    def node(self, x, on):
        if x[0] == 'b':
            for y in x[1]: on = self.node(y, on)
            return on
        if x[0] == 'if':
            if x[1] in ('s.Open()', 's.Stopped()') and x[3] is None: return on
            if on: self.reads(x[1])
            a = self.node(x[2], on); b = on if x[3] is None else self.node(x[3], on)
            return a or b
        if not on:
            if self.at is not None and x[2] <= self.at < x[2] + len(x[1]): self.met = True; return True      # the place itself: from here on
            return False
        return self.stmt(x[1], self.i)
    def reads(self, t):
        if self.w.search(t): raise _Fail
        c = _CALLISH.search(re.sub(r'REX_(?:PROMOTED_IS|TRUSTED_CALL|PROMOTED_CALL)\([^()]*(?:\([^()]*\))?[^()]*\)', '', t))
        if c: raise _Fail
        for n in re.findall(r'([A-Za-z_]\w*)\s*(?:<[^;(){}]{0,60}>)?\(', t):
            if not (n in self.quiet or _NOTE.match(n) or line_reader._kind(n) in ('', 'w', 'n')): raise _Fail
    def stmt(self, t, i):
        """one statement: True where X is as it was behind it"""
        if not t: return True
        g = re.match(r'goto (loc_\w+)', t)
        if g:
            if (self.fn[i], g[1]) not in self.lab: raise _Fail
            self.push(self.lab[self.fn[i], g[1]]); return False
        if t == 'return': self.leave(i); return False
        if t.startswith('return'): raise _Fail
        m = re.match(r'REX_TINY\((?:__imp__)?sub_([0-9A-F]{8})\)\(ctx, base\)\Z', t)
        if m:
            if m[1] in self.whole: return True       # (does nothing)
            b = self.tiny.get(m[1])
            if not b or self.X in b[1] or b[3] and self.X not in b[2]: raise _Fail
            return self.X not in b[2]
        m = re.search(r'\b(f_sub_[0-9A-F]{8})\(ctx, base(.*)\Z', t)
        if m:
            if m[1] not in self.heads or t[:m.start()].strip() or self.w.search(m[2]) or _CALLISH.search(m[2]): raise _Fail
            self.push(self.heads[m[1]] + 1); return False
        m = self.full.match(t)
        if m: self.reads(t[m.end():]); return False
        self.reads(t); return True
    def leave(self, i):
        h = self.fn[i]; m = re.search(r'\b(f_sub_\w+)\(PPCContext', self.L[h])
        if not m: raise _Fail                                       # the root's caller, or the way back: they see the context
        if m[1] not in self.calls: raise _Fail
        for j, o in self.calls.get(m[1], ()): self.push(j, o)
_KNOWN62 = re.compile(r'\s*ctx\.\w+\.(?:u64|s64|f64) = ')
_HID62 = re.compile(r'\bctx\.\w+(?:\.\w+)?\s*(?:(?:[-+*/%|&^]|<<|>>)?=(?!=)|\+\+|--)|(?:\+\+|--)\s*\(*ctx\.|\*\s*\)\s*&?\s*\(*ctx\.|(?:^|[(,=?:;])\s*&\s*\(*ctx\.|\bctx\.\w+\.\w+(?:<[^<>;]*>)?\(|\bctx\.\w+\b(?!\s*\.)')
def _plain62(body, used):
    """r and f registers only, each written in `ctx.rN.u64 = ..;` alone: a write through a pointer, in part, by a function or as a vector would be taken for a read, and its value would stay in the local"""
    return all(re.match(r'[rf]\d+\Z', X) for X in used) and not any(_HID62.search(re.sub(r'\bREX_RQZ?\(ctx\.\w+\)', '', _KNOWN62.sub('', l, 1))) for l in body)
_PLACE62 = re.compile(r'REX_TINY\((?:__imp__)?sub_([0-9A-F]{8})\)\(ctx, base\);')
_ARM = r'\{ (?:REX_PROMOTED_CALL\(\w+, \w+\); )?\{[^{}]*\} \}'
_BOTH = re.compile(r'\{ if \(s\.Open\(\)\) return; ((?:ctx\.\w+ = (?:l_|ll_|m_)?\w+; )+)if \((REX_PROMOTED_IS\(ctr\.u32, 0x[0-9A-F]{8}u\)|__builtin_expect_with_probability\(REX_PROMOTED_IS\(ctr\.u32, 0x[0-9A-F]{8}u\), 1, [\d.]+\))\) \[\[likely\]\] '
                   r'(ARM(?: else if \(REX_PROMOTED_IS\(ctr\.u32, 0x[0-9A-F]{8}u\)\) \[\[unlikely\]\] ARM)* else \[\[unlikely\]\] ARM) ((?:(?:l_|ll_|m_)?\w+ = ctx\.\w+; )*)\}'.replace('ARM', _ARM))
_FRONT = re.compile(r'(?:ctx\.\w+(?:\.(?:u64|s64|f64))? = [^=;{}]*|REX_CARD_FLUSH\(\)|if \(s\.Open\(\)\) return)\Z')
_SEG62 = re.compile(r'\{([^{}]*)REX_TINY\((?:__imp__)?sub_([0-9A-F]{8})\)\(ctx, base\);([^{}]*)\}')
def _lent(s):
    """(the context's registers that some name of the copy stands for, does each such name end in the register's own)"""
    lent = set(); own = True; bare = lambda x: re.sub(r'^\w*_', '', x); heads = {m[1]: [re.split(r'[\s&]+', a.strip())[-1] for a in m[2].split(',')][3:] for m in re.finditer(r'\b(f_sub_\w+)\(PPCContext([^)]*)\) \{', s)}
    for m in re.finditer(r'& ?(?:__restrict )?(\w+) = ctx\.(\w+)', s): lent.add(m[2]); own &= bare(m[1]) == m[2]
    for m in re.finditer(r'\b(f_sub_[0-9A-F]{8})\(ctx, base, s((?:[^()]|\([^()]*\))*)\)', s):
        a = [x.strip() for x in m[2].split(',')][1:]; names = heads.get(m[1], []); lent |= set(_CTX.findall(m[2]))
        if len(a) > len(names): own = False
        for x, n in zip(a, names):
            if re.match(r'(?:ctx\.|\w+_)?[rfv]\d+\Z', x) and re.sub(r'^(?:ctx\.|\w*_)', '', x) != bare(n): own = False
    return lent, own
def _file62(s, tiny, whole, quiet=frozenset()):
    if 'REX_TINY(' not in s: return s, 0, 0
    L = s.split('\n'); kind = [None] * len(L); h = None; at = []; n = gone = 0
    for i, l in enumerate(L):
        if l.endswith('{') and 'PPCContext' in l and l[:1] not in '\t ': h = 'o' if re.search(r'\bo_sub_\w+\(PPCContext', l) else 'f'
        kind[i] = h
        if l[:1] == '}': h = None
        if kind[i] != 'f' or 'REX_TINY(' not in l or l[:1] == '#': continue
        if not any(x in tiny for x in _PLACE62.findall(l)): continue
        # the words handed over in front of all ways, and taken back behind them, go into each
        def both(m):
            if not any(x in tiny for x in _PLACE62.findall(m[3])): return m[0]
            return '{ if (s.Open()) return; if (%s) [[likely]] %s }' % (m[2], re.sub(r'\{([^{}]*)\}', lambda a: '{ %s%s %s}' % (m[1], a[1].strip(), m[4]), m[3]))
        L[i] = _BOTH.sub(both, l); at.append(i)
    if not at: return s, 0, 0
    lent, own = _lent('\n'.join(L))
    later = _Later(L, tiny, whole, quiet); new = {}
    for i in at:
        out = []; pos = 0; l = L[i]
        for m in _SEG62.finditer(l):
            if m[2] not in tiny: continue
            body, read, wrote, tail = tiny[m[2]]; used = read | wrote
            front = [x.strip() for x in m[1].split(';') if x.strip()]; back = []; o = m.start(3)
            if used & lent or not _plain62(body, used) or any(not _FRONT.match(x) for x in front): continue
            for x in re.finditer(r'\s*([^;]*);', m[3]): back.append((x[1], o + x.start(1)))
            src = {}; keep = []; ok = True
            for k, x in enumerate(front):
                w = re.match(r'ctx\.(\w+)(\.\w+)? = (.*)\Z', x)
                if w and w[1] in used and not any(re.search(r'\bctx\.%s\b' % w[1], y) for y in front[k + 1:]): src[w[1]] = (w[2] or '', w[3], len(keep)); keep.append(None)
                else: keep.append(x)
                if w and _CTX.search(w[3]): ok = False
            mark = m.start(0) + m[0].index('REX_TINY('); take = {}
            for k, (x, p) in enumerate(back):
                w = re.match(r'((?:l_|ll_)?[rf]\d+) = ctx\.(\w+)\Z', x)
                if not w: break
                if w[2] in wrote and not tail: take[k] = w; mark = p
            if not ok: continue
            rest = ' '.join(x for k, (x, p) in enumerate(back) if k not in take)
            dead = {X: not tail and X not in lent and X not in _CTX.findall(rest) and later.dead(i, mark, X) for X in sorted(used)}       # (the function it ends in may read them all)
            if not any(dead[X] and (X in wrote or X in src) or X in src and X in wrote for X in used): continue
            t = '{ '; stores = 0
            for X in sorted(used):
                v = 'rex_t_%s_' % X
                if X in src: t += 'PPCRegister %s%s ' % (v, ' = %s;' % src[X][1] if not src[X][0] else '{}; %s%s = %s;' % (v, src[X][0], src[X][1]))
                else: t += 'PPCRegister %s%s; ' % (v, ' = ctx.%s' % X if X in read else '{}')
            t += '{ %s } ' % ' '.join(_CTX.sub(lambda q: 'rex_t_%s_' % q[1] if q[1] in used else q[0], x) for x in body)
            for X in sorted(wrote):
                if not dead[X]: t += 'ctx.%s = rex_t_%s_; ' % (X, X)
                else: stores += 1
            for X, (a, b, k) in src.items():
                if dead[X] or X in wrote: stores += 1
                else: keep[k] = 'ctx.%s%s = %s' % (X, a, b)
            t += ''.join('%s = rex_t_%s_; ' % (take[k][1], take[k][2]) for k in sorted(take)) + ('%s(ctx, base); }' % tail if tail else '}')
            rest = [x for k, (x, p) in enumerate(back) if k not in take]
            if len({w[1] for w in take.values()} | {x.split(' = ')[0] for x in rest if ' = ' in x}) != len(take) + sum(' = ' in x for x in rest): continue
            out.append((m.start(0), m.end(0), '{ %s }' % ' '.join([x + ';' for x in keep if x] + [t] + [x + ';' for x in rest]))); n += 1; gone += stores
        if out:
            for a, b, x in reversed(out): l = l[:a] + x + l[b:]
            new[i] = l + ('' if '  // ' in l else '  // idea 5562')
    if not new: return s, 0, 0
    for i in at: L[i] = new.get(i, L[i])
    if not all(i in new for i in at):
        old = s.split('\n')
        for i in at:
            if i not in new: L[i] = old[i]
    return '\n'.join(L), n, gone
def _tiny(root):
    """(the bodies of the tiny functions that may stand at their calls, the addresses of those that do nothing)"""
    p = root + '/app/generated/hot/rex_tiny.h'
    if not os.path.isfile(p): return {}, set()
    with open(p, encoding='utf-8') as f: h = f.read()
    return _tiny_bodies(h), {m[1] for m in _TB.finditer(h) if m[2].split() == ['REX_FUNC_PROLOGUE();', 'return;']}
def i5562_tiny_function_on_the_copys_registers(root):
    """A call of a tiny function (tools/tiny_calls.py: a getter, a constant) runs its few statements on the copy's own registers. The context's words for its argument and its result are written only where
    somebody may read them: _Later follows every way on from the call, over jumps, members and their callers, and wants the word written again before a read, a real call, or the end of the root. Exact: the
    same statements on the same values (its stores in their order, the function it ends in called with the words it would find); every word of the context is what it was wherever it is read or a function outside of the copy runs."""
    tiny, whole = _tiny(root)
    if not tiny: print('i5562_tiny_function_on_the_copys_registers: 0 places (no tiny calls)'); return
    with open(root + '/app/generated/renut_pch.h', encoding='utf-8') as f: quiet = _quiet_macros(f.read())
    n = k = g = 0
    for f in _files(root):
        with open(f, encoding='utf-8', newline='') as x: s = x.read()
        t, a, b = _file62(s, tiny, whole, quiet)
        if a: n += a; g += b; k += 1; wr(f, t)
    print('i5562_tiny_function_on_the_copys_registers: %d places in %d files, %d words of the context not written' % (n, k, g))
IDEAS['i5562_tiny_function_on_the_copys_registers'] = i5562_tiny_function_on_the_copys_registers
# ---- 5564: a loop without calls keeps the context's registers it works on in locals
_USE64 = re.compile(r'(?<![\w.])ctx\.([rfv]\d+)\b')
_GO64 = re.compile(r'\bgoto (loc_\w+);')
_WRITE64 = r'(?<![\w.])ctx\.%s(?:\.\w+(?:\[[^\]]*\])?)? (?:[-+*/|&^]|<<|>>)?= '
_SET64 = re.compile(r'(?:\.\w+(?:\[[^\]]*\])?)? (?:[-+*/|&^]|<<|>>)?= ')
def _loops64(later, a, b):
    """(first line, last line) of the innermost loops of the lines a..b that are entered at their first line only"""
    L = later.L; gos = [(i, m[1]) for i in range(a, b) if 'goto ' in L[i] for m in _GO64.finditer(L[i])]; h = later.fn[a]; last = {}
    for i, g in gos:
        t = later.lab.get((h, g))
        if t is None: return []
        if t <= i: last[t] = max(last.get(t, 0), i)
    out = []
    for t, e in sorted(last.items()):
        if any(u > t and u <= e for u in last): continue
        if any(t < later.lab[h, g] <= e and not t <= i <= e for i, g in gos): continue
        out.append((t, e))
    return out
def _file64(s, quiet, tiny, whole):
    if 'ctx.' not in s or 'goto ' not in s: return s, 0, 0
    L = s.split('\n'); lent, own = _lent(s); later = _Later(list(L), tiny, whole, quiet); later.w = re.compile(r'(?!)'); n = rounds = 0; add = {}; decl = {}; done = {}
    for h, l in enumerate(L):
        m = re.search(r'\bf_sub_[0-9A-F]{8}\(PPCContext([^)]*)\)', l) if later.fn[h] == h else None
        if not m or h in later.bad: continue
        e = h + 1
        while e < len(L) and later.fn[e] == h: e += 1
        for t, z in _loops64(later, h + 1, e - 1):
            use = {}; out = lambda g: '' if not t <= later.lab[h, g[1]] <= z else g[0]
            for j in range(t, z + 1):                               # (hand-overs on a way out are no work of the loop)
                c = re.sub(r'\{ (?:[\w.]+ = [\w.]+; ?)+goto (loc_\w+); \}', out, L[j])
                if j == z: c = re.sub(r'\belse \{ (?:[\w.]+ = [\w.]+; ?)+\}', '', c)
                for x in _USE64.findall(c): use.setdefault(x, []).append(j)
            if not use: continue
            deep = 0; ok = True
            for j in range(t, z + 1):                               # nothing but the loop itself sees the context
                if L[j][:1] == '#': ok = ok and not re.match(r'#\s*(?:define|undef)', L[j]); continue
                c = _bare(L[j]); d = re.sub(r'\bif \(s\.(?:Open|Stopped)\(\)\) return;', '', c)
                if re.search(r'\breturn\b|\b(?:break|continue)\b|\bgoto (?!loc_)|\[[&=]|\bREX_(?:TINY|HAND_PAIR|DEAD_DEF|DEAD_REC|LEAF_\w+)\b', d): ok = False; break
                try: later.reads(d)
                except _Fail: ok = False; break
                for x in c:
                    deep += (x == '{') - (x == '}')
                    if deep < 0: ok = False
            if not ok or deep: continue
            X = [x for x in sorted(use) if not (x in lent and (not own or re.search(r'\bl+_%s\b' % x, '\n'.join(L[h + 1:e]))))]
            put = {x: any(re.search(_WRITE64 % x, L[j]) for j in use[x]) for x in X}
            for x in X:                                             # handed to something that may write it, or a view of it that is an array: as if written
                put[x] = put[x] or x[0] == 'v' and any(re.search(r'\bctx\.%s\b' % x, re.sub(r'simde_mm_loadu?_\w+\(\([^()]*\)ctx\.%s\.\w+\)' % x, '', L[j])) for j in use[x]) or any(('ctx.' + x) in line_reader.handed(_bare(L[j]))[0] or re.search(r'[(,&]\s*ctx\.%s\s*[,)]|(?:\+\+|--|&)\s*ctx\.%s\b(?!\.\w+ [<>=&|]=? )' % (x, x), L[j]) for j in use[x])
            first = next((j for j in range(t, z + 1) if 'goto ' in L[j]), z)
            X = [x for x in X if put[x] or min(use[x]) <= first]
            if not X: continue
            outs = {}
            for j in range(t, z + 1):
                for g in _GO64.findall(L[j]):
                    k = later.lab[h, g]
                    if not t <= k <= z: outs[k] = None
            def seen(k, x):
                keep = later.w; r = x in lent or not later.dead_from(k, x); later.w = keep; return r
            back = {k: [x for x in X if put[x] and seen(k, x)] for k in list(outs) + [z + 1]}
            name = lambda x: 'x_%s_' % x
            store = {k: ' '.join('ctx.%s = %s;' % (x, name(x)) for x in v) for k, v in back.items()}
            taken = set()
            for x in X:                                             # its last write in front of the loop goes into the local alone
                if not put[x]: continue
                for j in range(t - 1, max(h, t - 14), -1):
                    c = _bare(L[j])
                    if later.tree(j) is None or re.search(r'\bgoto\b|\breturn\b|\{|^\w+:', c) or L[j][:1] == '#': break
                    f = re.match(r'\tctx\.%s\.(?:u64|s64|f64) = ([^;]*);\s*\Z' % x, c)
                    if f and not _USE64.search(f[1]):
                        if all(i == t - 1 or t <= i <= z or later.lab[h, g] != t for i in range(h + 1, e) for g in _GO64.findall(L[i])): done.setdefault(j, []).append(x); taken.add(x)
                        break
                    if re.search(r'\bctx\.%s\b' % x, c): break
                    try: later.reads(c)
                    except _Fail: break
            load = ' '.join('%s = ctx.%s;' % (name(x), x) for x in X if x not in taken); loadall = ' '.join('%s = ctx.%s;' % (name(x), x) for x in X)
            for i in range(h + 1, e):
                if 'goto ' not in L[i]: continue
                if t <= i <= z: L[i] = _GO64.sub(lambda g: '{ %s %s }' % (store[later.lab[h, g[1]]], g[0]) if store.get(later.lab[h, g[1]]) and not t <= later.lab[h, g[1]] <= z else g[0], L[i])
                else: L[i] = _GO64.sub(lambda g: '{ %s %s }' % (loadall, g[0]) if later.lab[h, g[1]] == t else g[0], L[i])
            pat = re.compile(r'(?<![\w.])ctx\.(%s)\b' % '|'.join(X))
            for j in range(t, z + 1):                               # (what stands at the ways out names the context itself; so does a write there of a register that the loop only reads)
                L[j] = ''.join(q if k % 2 else pat.sub(lambda g: name(g[1]) if put[g[1]] or not _SET64.match(g.string, g.end()) else g[0], q) for k, q in enumerate(re.split(r'(\{ (?:ctx\.\w+ = x_\w+_; ?)+goto \w+; \})', L[j])))
            if load: add.setdefault(t, []).append(load)
            if store[z + 1]: add.setdefault(z + 1, []).insert(0, store[z + 1])
            for x in X: decl.setdefault(h, set()).add(x)
            L[z] += '' if '  // ' in L[z] else '  // idea 5564'; n += 1; rounds += len(X)
    if not n: return s, 0, 0
    for j, X in done.items():
        for x in X: L[j] = L[j].replace('\tctx.%s.' % x, '\tx_%s_.' % x, 1)
    for j, v in add.items(): L[j] = ''.join('\t%s\n' % x for x in v) + L[j]
    for h, X in decl.items(): L[h] += '\n\t' + ' '.join('%s x_%s_{};' % ('PPCVRegister' if x[0] == 'v' else 'PPCRegister', x) for x in sorted(X))
    return '\n'.join(L), n, rounds
def i5564_loop_works_on_locals(root):
    """An innermost loop without a call, a return or a mention of the context that works on some of its registers (ctx.rN in its own lines) has them in locals: loaded where the loop is entered, stored where it
    is left (not where _Later finds that nobody reads the word). Exact: inside of the loop only the loop sees them; a register that a member holds by reference under another name is left alone."""
    with open(root + '/app/generated/renut_pch.h', encoding='utf-8') as f: quiet = _quiet_macros(f.read())
    tiny, whole = _tiny(root); n = k = g = 0
    for f in _files(root):
        with open(f, encoding='utf-8', newline='') as x: s = x.read()
        t, a, b = _file64(s, quiet, tiny, whole)
        if a: n += a; g += b; k += 1; wr(f, t)
    print('i5564_loop_works_on_locals: %d places in %d files, %d registers' % (n, k, g))
IDEAS['i5564_loop_works_on_locals'] = i5564_loop_works_on_locals
# ---- 5565: a value that only the plain statements of one function read stands in a local, not in the context
_ONE65 = re.compile(r'\tctx\.([rf]\d+)(?:\.(?:u64|s64|f64))? = ([^;{}]*);\s*\Z')
class _Web(_Later):
    """_Later that notes the plain reads of X in one function (dead_from: does nobody else read it), and walks from any place on for the values that others have put there"""
    def follow(self, i, X, h, simple):
        self.home = h; self.simple = simple; self.got = set(); self.far = False
        return self.got if self.dead_from(i, X) else None
    def reach(self, starts, X, h, mine, simple):
        """the lines that read X and may see a value that no line of `mine` has put there; None: not to be followed"""
        self.home = h; self.simple = simple; self.got = set(); self.far = True; self.mine = mine; self.X = X
        self.w = re.compile(r'\bctx\.%s(?!\w)' % X); self.full = re.compile(r'(?!)'); self.todo = [(i, None) for i in starts]; self.seen = set(self.todo)
        try:
            while self.todo: self.line(*self.todo.pop())
            return self.got
        except _Fail: return None
    home = None; far = False
    def line(self, i, off):
        if self.far and self.L[i][:1] == '}': return               # (whoever comes next is an origin of its own: the function's head, the line behind a call)
        if self.home is not None and self.fn[i] == self.home and off is None and self.L[i][:1] not in '}#':
            k = self.simple.get(i)
            if k is not None:                                       # (1: writes it, 2: reads it, 3: both)
                if k & 2: self.got.add(i)
                if k & 1 and (not self.far or i in self.mine): return
                if self.far or k & 1: self.ways(i); return
                keep = self.w; self.w = re.compile(r'(?!)')
                try: _Later.line(self, i, off)
                finally: self.w = keep
                return
            if self.far: self.ways(i); return
        _Later.line(self, i, off)
    def ways(self, i):
        """every line that may come behind line i, whatever it does"""
        c = _bare(self.L[i]); h = self.fn[i]
        if re.search(r'\b(?:break|continue)\b|\bgoto (?!loc_)|\[[&=]', c): raise _Fail
        for g in re.findall(r'\bgoto (loc_\w+)', c):
            if (h, g) not in self.lab: raise _Fail
            self.push(self.lab[h, g])
        if re.search(r'\bswitch\b', c):
            for e in self.close.get(i, ()):
                for k in range(i + 1, e):
                    if re.match(r'\s*(?:case|default)\b', self.L[k]): self.push(k)
        for e in self.close.get(i, ()): self.push(e)
        for a in self.open.get(i, ()): self.push(a)
        if not re.match(r'\t(?:goto loc_\w+|return);', c): self.push(i + 1)
def _file65(s, quiet, tiny, whole):
    if 'ctx.' not in s: return s, 0, 0
    L = s.split('\n'); lent, own = _lent(s); web = _Web(L, tiny, whole, quiet); n = reads = 0; decl = {}; new = {}
    for h, l in enumerate(L):
        if web.fn[h] != h or h in web.bad or not re.search(r'\bf_sub_[0-9A-F]{8}\(PPCContext', l): continue
        e = h + 1
        while e < len(L) and web.fn[e] == h: e += 1
        at = {}
        for i in range(h + 1, e):
            if L[i][:1] != '#' and 'ctx.' in L[i]:
                for x in set(re.findall(r'(?<![\w.])ctx\.([rf]\d+)\b', L[i])): at.setdefault(x, []).append(i)
        if any(re.match(r'#\s*(?:define|undef)', L[i]) for i in range(h + 1, e)): continue
        calls = above = None
        def named():
            """the texts of this function and of all that call it, over any number of members"""
            nonlocal above
            if above is None:
                H = {h}; w = [h]
                while w:
                    m = re.search(r'\b(f_sub_\w+)\(PPCContext', L[w.pop()].split('\n')[0])
                    for k in {web.fn[j] for j, _ in web.calls.get(m[1], ())} - H - {None} if m else (): H.add(k); w.append(k)
                above = []
                for k in H:
                    z = k + 1
                    while z < len(L) and web.fn[z] == k: z += 1
                    above.append('\n'.join(web.L[k:z]))
            return above
        for x, lines in sorted(at.items()):
            if x in ('r1', 'r13') or x in lent and (not own or any(re.search(r'\bl+_%s\b' % x, t) for t in named())): continue        # (a caller that holds it by reference, `PPCRegister& l_r9 = ctx.r9;`, reads it by that name behind the call)
            simple = {}; w = re.compile(r'(?<![\w.])ctx\.%s\b' % x)
            for i in lines:
                c = _bare(L[i]); m = _ONE65.match(c)
                if m and m[1] == x:
                    k = 1 | 2 * bool(w.search(m[2])); d = m[2]
                else: k = 2; d = c
                if w.search(d) and (re.search(_WRITE64 % x, d) or 'ctx.' + x in line_reader.handed(d)[0] or re.search(r'[(,&]\s*ctx\.%s\s*[,)]|(?:\+\+|--|&)\s*ctx\.%s\b(?!\.\w+ [<>=&|]=? )|\bctx\.%s\s*;' % (x, x, x), d)): continue
                web.w = re.compile(r'(?!)')
                try: web.reads(re.sub(r'\b(?:return|goto \w+);|\bif \(s\.(?:Open|Stopped)\(\)\)', '', d))
                except _Fail: continue
                if web.tree(i) is None and k & 2: continue
                simple[i] = k
            mine = {}
            for i, k in simple.items():
                if k & 1:
                    got = web.follow(i + 1, x, h, simple)
                    if got is not None: mine[i] = got
            if not mine: continue
            if calls is None:                                       # every line that may put a value there without a plain statement
                calls = []
                for i in range(h + 1, e):
                    if L[i][:1] == '#': continue
                    c = _bare(L[i]); web.w = re.compile(r'(?!)')
                    try: web.reads(c)
                    except _Fail: calls.append(i); continue
                    if re.search(r'\bREX_(?:TINY|HAND_PAIR|DEAD_DEF|DEAD_REC|LEAF_\w+)\b', c): calls.append(i)
            while mine:
                far = web.reach([h + 1] + calls + [i for i in lines if i not in simple] + [i + 1 for i, k in simple.items() if k & 1 and i not in mine], x, h, mine, simple)
                if far is None: mine = {}; break
                out = [i for i, got in mine.items() if got & far]
                if not out: break
                for i in out: del mine[i]
            if not mine: continue
            got = set().union(*mine.values()); y = 'y_%s_' % x
            for i in got | set(mine):
                c = new.get(i, L[i]); k = c.find('//'); c, tail = (c, '') if k < 0 else (c[:k], c[k:])
                if simple[i] & 1:
                    j = c.index(' = '); a, b = c[:j], c[j:]
                    if i in mine: a = w.sub(y, a)
                    if i in got: b = w.sub(y, b)
                    c = a + b
                else: c = w.sub(y, c)
                new[i] = c + tail
            decl.setdefault(h, []).append(x); n += len(mine); reads += len(got)
    if not n: return s, 0, 0
    for i, l in new.items(): L[i] = l
    for h, X in decl.items(): L[h] += '\n\t' + ' '.join('PPCRegister y_%s_{};' % x for x in X) + '  // idea 5565'
    return '\n'.join(L), n, reads
def i5565_value_of_plain_statements_only(root):
    """A value that a plain statement puts into a register of the context and that only plain statements of the same function read (over jumps, blocks and loops) stands in a local: neither its store nor its
    loads are made. Exact: _Later finds every way behind the write to end in another write before a call, a member or a caller could read the word; each such read sees no value but those of the taken writes
    (every other origin - the head, a line with a call, a line that writes in another form - is followed too, and what it reaches is left as it is)."""
    with open(root + '/app/generated/renut_pch.h', encoding='utf-8') as f: quiet = _quiet_macros(f.read())
    tiny, whole = _tiny(root); n = k = g = 0
    for f in _files(root):
        with open(f, encoding='utf-8', newline='') as x: s = x.read()
        t, a, b = _file65(s, quiet, tiny, whole)
        if a: n += a; g += b; k += 1; wr(f, t)
    print('i5565_value_of_plain_statements_only: %d places in %d files, %d reads' % (n, k, g))
IDEAS['i5565_value_of_plain_statements_only'] = i5565_value_of_plain_statements_only
# ---- 5566: half a vector of which only the first bytes are read
_TAG66 = 'idea 5566'
_PCH66 = ['// batch 11, %s: an lvlx whose first K (2, 4) bytes alone are read, from an address that is a multiple of K: those bytes only (tools/batch9/cc23.py)' % _TAG66,
          '#define REX_FRONT_FITS(a, k) (!((uint32_t)(a) & ((k) - 1)))',
          '// neighbours read by one load of up to 8 bytes that stays in its page',
          '#define REX_FRONT_ROW_FITS(a, k) (REX_FRONT_FITS(a, k) && ((uint32_t)(a) & 0xFFF) <= 0xFF8)',
          '#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(REX_FRONT_PLAIN)',
          '#define REX_FRONT2(p) simde__m128i_from_neon_u8(vrev16q_u8(vreinterpretq_u8_u16(vld1q_dup_u16(reinterpret_cast<const uint16_t*>(p)))))',
          '#define REX_FRONT4(p) simde__m128i_from_neon_u8(vrev32q_u8(vreinterpretq_u8_u32(vld1q_dup_u32(reinterpret_cast<const uint32_t*>(p)))))',
          '#define REX_FRONT_ROW2(name, p, n) const uint16x4_t name = vreinterpret_u16_u8(vrev16_u8((n) > 4 ? vld1_u8(p) : vreinterpret_u8_u32(vld1_dup_u32(reinterpret_cast<const uint32_t*>(p)))))',
          '#define REX_FRONT_ROW4(name, p, n) const uint32x2_t name = vreinterpret_u32_u8(vrev32_u8(vld1_u8(p)))',
          '#define REX_FRONT_OF2(name, i) simde__m128i_from_neon_u16(vdupq_lane_u16(name, i))',
          '#define REX_FRONT_OF4(name, i) simde__m128i_from_neon_u32(vdupq_lane_u32(name, i))',
          '#else',
          '#define REX_FRONT2(p) simde_mm_set1_epi16((int16_t)__builtin_bswap16(*reinterpret_cast<const uint16_t*>(p)))',
          '#define REX_FRONT4(p) simde_mm_set1_epi32((int32_t)__builtin_bswap32(*reinterpret_cast<const uint32_t*>(p)))',
          '#define REX_FRONT_ROW2(name, p, n) const uint8_t* const name = (p)',
          '#define REX_FRONT_ROW4(name, p, n) const uint8_t* const name = (p)',
          '#define REX_FRONT_OF2(name, i) REX_FRONT2((name) + 2 * (i))',
          '#define REX_FRONT_OF4(name, i) REX_FRONT4((name) + 4 * (i))',
          '#endif']
_LV66 = re.compile(r'\tsimde_mm_store_si128\(\(simde__m128i\*\)((?:ll_|l_|n_|m_)?v\d+)\.u8, REX_SHUFFLE_TABLE\(simde_mm_load_si128\(\(simde__m128i\*\)REX_RAW_ADDR\(temp\.u32 & ~0xF\)\), &VectorMaskL\[\(temp\.u32 & 0xF\) \* 16\]\)\);')
_TO66 = re.compile(r'\tsimde_mm_store_\w+\((?:\(simde__m128i\*\))?((?:\w*_)?v\d+)\.\w+, ')
_EASY66 = re.compile(r'\t(?:(?:(?:ll_|l_|m_|n_)?[rf]\d+|temp)\.\w+ = [^;{}]*;|cr\d\.compare<\w+>\([^;{}]*\);|simde_mm_store_\w+\((?:\(simde__m128i\*\))?(?:ll_|l_|m_|n_)?v\d+\.\w+, [^;{}]*\);|;)?\s*(?://[^\n]*)?\Z')
_NOT66 = re.compile(r'STORE|_sub_|CALL|BARRIER|SYNC|asm|fence|INTERLOCKED|DCB|__imp|REX_MM|ctx\b|REX_LOAD')
_VIA66 = ((r'simde_mm_cvtepi16_epi32\(simde_mm_unpackhi_epi64\(ME, ME\)\)', lambda n: (n + 3) // 4 * 2), (r'REX_VCFSX_N\(ME, \d+\)', lambda n: (n + 3) // 4 * 4), (r'simde_mm_shuffle_epi32\(ME, 0xFF\)', lambda n: 4),
          (r'simde_mm_permute_ps\(ME, 228\), 8(?=\))', lambda n: 4), (r'simde_mm_unpackhi_epi(?:8|16|32|64)\(ME, ME\)', lambda n: 8))
_ME66 = r'(?:simde_mm_load_si128\(\(simde__m128i\*\)%s\.\w+\)|simde_mm_load_ps\(%s\.f32\))'
def _own66(web, v, h):
    """is the vector v of the function that begins at line h the context's own (`PPCVRegister& l_v127 = ctx.v127;`): then calls read it and a return hands it back, without a word in the text"""
    if not hasattr(web, 'own66'): web.own66 = {(web.fn[k], m[1]) for k, l in enumerate(web.L) if '& ' in l for m in [re.match(r'\s*PPCV\w* ?& ?(?:__restrict )?(\w+) = ', l)] if m}
    return (h, v) in web.own66
def _front66(web, i, v, h, deep=0):
    """how many of its first bytes are read of the value that line i puts into the vector v (0: nobody reads it, 16: more than 8, or not to be told)"""
    base = re.search(r'v\d+\Z', v)[0]; w = re.compile(r'\b(?:\w*_)?%s\b' % base); me = _ME66 % (re.escape(v), re.escape(v)); k = [0]; todo = [i + 1]; seen = {i + 1}
    if deep > 4 or re.search(r'PPCVRegister& %s\b' % v, web.L[h]) or _own66(web, v, h): return 16
    while todo:
        j = todo.pop(); l = web.L[j]
        if web.fn[j] != h: return 16
        if l[:1] == '}': continue                                  # (the end of the function: v is a local of it)
        c = _bare(l) if l[:1] != '#' else ''
        if w.search(c):
            m = _TO66.match(c); e = c[m.end():] if m else c; done = False
            if not m or c.count(';') != 1: return 16
            far = [None]
            def of(n): k[0] = max(k[0], n); return ''
            def via(f):
                if far[0] is None: far[0] = _front66(web, j, m[1], h, deep + 1)
                return of(f(far[0]) if far[0] else 0)
            e = re.sub(r'(simde_mm_alignr_epi8\(simde_mm_load_si128\(\(simde__m128i\*\)\w+\.\w+\), )%s, (8|12|14)\)' % me, lambda q: of(16 - int(q[2])) + q[1], e)
            for a, f in _VIA66: e = re.sub(a.replace('ME', me), lambda q: via(f), e)
            if w.search(e) or k[0] > 8: return 16
            if m[1] == v: continue
            if re.search(r'(?:\A|_)%s\Z' % base, m[1]): return 16     # (another name of the same register)
        web.todo = []; web.seen = seen
        try:
            if l[:1] == '#':
                for q in web.close.get(j, ()): web.push(q + 1)
                web.push(j + 1)
            else: web.ways(j)
        except _Fail: return 16
        todo += [q for q, _ in web.todo]
    return k[0]
def _file66(s, quiet):
    if 'VectorMaskL[' not in s: return s, 0, 0
    L = s.split('\n'); web = _Web(list(L), {}, set(), quiet); n = rows = 0; out = {}
    def value(j0, j):
        """the registers' low words behind the lines j0..j as (name of a root, distance)"""
        val = {}; t = 0                                             # (a root is a value, not a register: what the register of that name held in front of line j0, or #t)
        for q in range(j0, j + 1):
            m = re.match(r'\t([\w.]+)\.u(?:64|32) = (?:REX_ONE_SUM\()?([\w.]+)\.[us](?:64|32)(?: \+ (-?\d+))?\)?;', L[q]); x = re.match(r'\t([\w.]+)\.\w+ = ', L[q])
            if m: a = val.get(m[2], (m[2], 0)); val[m[1]] = (a[0], a[1] + int(m[3] or 0))
            else:
                for y in {x[1]} if x else line_reader.handed(L[q])[0]: t += 1; val[y] = ('#%d' % t, 0)
        return val
    i = 0
    while i < len(L):
        h = web.fn[i]
        if h is None or h in web.bad or not re.search(r'\bf_sub_[0-9A-F]{8}\(PPCContext', L[h]) or not _LV66.match(L[i]): i += 1; continue
        j0 = i                                                      # the straight stretch round it
        while j0 - 1 > h and _EASY66.match(L[j0 - 1]) and not _NOT66.search(_bare(L[j0 - 1])): j0 -= 1
        j1 = i
        while j1 + 1 < len(L) and _EASY66.match(L[j1 + 1]) and not _NOT66.search(_bare(L[j1 + 1])): j1 += 1
        head = L[h]; row = []
        for j in range(j0, j1 + 1):
            m = _LV66.match(L[j])
            if not m or re.search(r'PPCVRegister& %s\b' % m[1], head) or not re.match(r'\ttemp\.u32 = [\w.]+\.u32;', L[j - 1]): continue
            k = _front66(web, j, m[1], h)
            if 0 < k <= 4: row.append((j, m[1], 2 if k <= 2 else 4))             # (8: addresses that are no multiple of 8 are too many)
        i = j1 + 1
        while row:
            j, v, k = row[0]; a = value(j0, j).get('temp', ('?', 0)); mates = [(j, v, 0)]
            for q, u, z in row[1:]:
                b = value(j0, q).get('temp', ('??', 0))
                if z != k or b[0] != a[0]: break
                d = b[1] - a[1]
                if d % k or not -8 < d < 8 or max([d] + [x[2] for x in mates]) - min([d] + [x[2] for x in mates]) + k > 8: break
                mates.append((q, u, d))
            row = row[len(mates):]; n += len(mates)
            if len(mates) > 1:
                lo = min(x[2] for x in mates); size = max(x[2] for x in mates) - lo + k; rows += 1; at = {q: (u, (d - lo) // k) for q, u, d in mates}; e = mates[-1][0]; T = []
                for q in range(j, e + 1): T.append('\tsimde_mm_store_si128((simde__m128i*)%s.u8, REX_FRONT_OF%d(rex_fh_, %d));' % (at[q][0], k, at[q][1]) if q in at else L[q])
                x = 'temp.u32' if not lo else '(u32)(temp.u32 %s %du)' % ('-' if lo < 0 else '+', abs(lo))
                out[j] = '\tif (REX_FRONT_ROW_FITS(%s, %d)) [[likely]] {  // batch 11, %s\n\tREX_FRONT_ROW%d(rex_fh_, REX_RAW_ADDR(%s), %d);\n' % (x, k, _TAG66, k, x, size) + '\n'.join(T) + '\n\t} else {\n' + '\n'.join(L[j:e + 1]) + '\n\t}'
                for q in range(j + 1, e + 1): out[q] = None
            else: out[j] = '\tif (REX_FRONT_FITS(temp.u32, %d)) [[likely]] simde_mm_store_si128((simde__m128i*)%s.u8, REX_FRONT%d(REX_RAW_ADDR(temp.u32)));\n\telse [[unlikely]] %s' % (k, v, k, L[j].lstrip())
    if not n: return s, 0, 0
    return '\n'.join(x for x in (out.get(j, l) for j, l in enumerate(L)) if x is not None), n, rows
def i5566_first_bytes_of_a_vector_only(root):
    """An lvlx (the block of 16 bytes, a row of the mask table, a shuffle) of whose value only the first 2 or 4 bytes are read on every way (vsldoi into a history; vupkhsh, vcfsx and a word's splat behind it): where its address
    is a multiple of that number, these bytes lie in one block and are loaded alone; else the old text. Neighbours in one straight stretch share one load. Exact: the bytes that are read are the same."""
    p = root + '/app/generated/renut_pch.h'
    with open(p, encoding='utf-8', newline='') as f: h = f.read()
    quiet = _quiet_macros(h); n = k = g = 0
    for f in _files(root):
        with open(f, encoding='utf-8', newline='') as x: s = x.read()
        t, a, b = _file66(s, quiet)
        if a: n += a; g += b; k += 1; wr(f, t)
    if n and 'REX_FRONT_FITS' not in h:
        nl = '\r\n' if '\r\n' in h else '\n'
        wr(p, h.rstrip() + nl + nl.join(_PCH66) + nl)
    print('i5566_first_bytes_of_a_vector_only: %d places in %d files, %d rows' % (n, k, g))
IDEAS['i5566_first_bytes_of_a_vector_only'] = i5566_first_bytes_of_a_vector_only
# ---- 5563: a word of the context nobody reads is not written
_PUT63 = re.compile(r'(?<![\w.])ctx\.([rf](?:[3-9]|1[0-2]))(?: = (?:l_|ll_|m_)?[rf]\d+|\.[us]64 = (?:-?\d+|(?:l_|ll_)?r\d+\.[us]64)); ?')
def _file63(s, tiny, whole, quiet=frozenset()):
    if not _PUT63.search(s): return s, 0
    L = s.split('\n'); lent = _lent(s)[0]; later = _Later(L, tiny, whole, quiet); out = {}; n = 0
    for i, l in enumerate(L):
        h = later.fn[i]
        if h is None or 'ctx.' not in l or not re.search(r'\bf_sub_[0-9A-F]{8}\(PPCContext', L[h]): continue
        cut = [m for m in _PUT63.finditer(l) if m[1] not in lent and re.search(r'(?:^|[;{}:])\s*\Z', l[:m.start()]) and later.dead(i, m.start(), m[1])]
        for m in reversed(cut): l = l[:m.start()] + (';' if not l[:m.start()].strip() and not l[m.end():].strip() else '') + l[m.end():]
        if cut: n += len(cut); out[i] = l
    for i, l in out.items(): L[i] = l
    return ('\n'.join(L) if n else s), n
def i5563_word_nobody_reads(root):
    """A statement that writes one register of the context goes where _Later finds that every way on writes the word again before anything reads it (i604's idea once more, behind the rules that made more of
    them). Exact: no reader ever sees the word."""
    with open(root + '/app/generated/renut_pch.h', encoding='utf-8') as f: quiet = _quiet_macros(f.read())
    tiny, whole = _tiny(root); n = k = 0
    for f in _files(root):
        with open(f, encoding='utf-8', newline='') as x: s = x.read()
        t, a = _file63(s, tiny, whole, quiet)
        if a: n += a; k += 1; wr(f, t)
    print('i5563_word_nobody_reads: %d places in %d files' % (n, k))
IDEAS['i5563_word_nobody_reads'] = i5563_word_nobody_reads
