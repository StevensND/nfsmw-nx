"""Batch 11, agent CC, set 22: counted pointers whose references cancel (ideas 5550b, 5552b, 5553 to 5555, 5557, 5558). Behind every other rule.
On the console an interlocked add costs 27 to 45 cycles (its exclusive store), so each one that can go counts. What may go is what no other thread can tell: an added and a taken reference become ONE pair of exclusives that writes the
same value (a plain load in their place is not enough: with the store the order goes that the game's lwsync gives it), or both go behind a look while the thread holds a reference of its own on the same count."""
import re, glob
HOT = lambda root: sorted(glob.glob(root + '/app/generated/hot/n_*.h'))
def rd(p): return open(p, encoding='utf-8', newline='').read()
def wr(p, t): open(p, 'w', encoding='utf-8', newline='').write(t)
PCH = lambda root: root + '/app/generated/renut_pch.h'
def pch_add(root, tag, lines):
    """a macro block at the end of the pch, once"""
    p = PCH(root); s = rd(p); nl = '\r\n' if '\r\n' in s else '\n'
    if tag not in s: wr(p, s.rstrip() + nl + nl.join(lines) + nl)
_TAG = 'ideas 5550b, 5552b, 5555 and 5557'
_PCH = ['// batch 11, %s: counted pointers whose references cancel (tools/batch9/cc22.py)' % _TAG,
        '// REX_ONE_COUNT: only where the exclusives stand and order nothing themselves (no isync in the game, not the strict switch)',
        '#if defined(REX_INTERLOCKED)',
        '#define REX_ONE_COUNT (REX_GUEST_CAS_ORDER == __ATOMIC_RELAXED && !REX_IL_STRICT_)',
        '#if !defined(REX_COUNT_TOUCHED)',
        '// the word as it lies there; one pair of exclusives writes it back unchanged (no card: nothing is new in it)',
        '#define REX_COUNT_TOUCHED(EA) ({ uint32_t rex_ct_, rex_cf_; __asm__ __volatile__("prfm pstl1keep, %2\\n1:\\tldxr %w0, %2\\n\\tstxr %w1, %w0, %2\\n\\tcbnz %w1, 1b" : "=&r"(rex_ct_), "=&r"(rex_cf_), "+Q"(*reinterpret_cast<uint32_t*>(REX_RAW_ADDR(EA)))); rex_ct_; })',
        '// the word as it lies there, not looked at before the value AFTER has come (the processor keeps an order of addresses)',
        '#define REX_COUNT_LOOK(EA, AFTER) ({ uint32_t rex_cz_; __asm__("eor %w0, %w1, %w1" : "=r"(rex_cz_) : "r"((uint32_t)(AFTER))); __atomic_load_n(reinterpret_cast<const uint32_t*>(REX_RAW_ADDR((uint32_t)(EA) + rex_cz_)), __ATOMIC_RELAXED); })',
        '#endif',
        '#else', '#define REX_ONE_COUNT false', '#define REX_COUNT_TOUCHED(EA) 0u', '#define REX_COUNT_LOOK(EA, AFTER) 0u', '#endif',
        '// what an interlocked add of K (1 or -1) leaves in the registers, the count (big-endian) being BE in front of a +1 and behind a -1',
        '#define REX_COUNT_IS(T, RES, BE, K) do { const uint32_t rex_ck_ = __builtin_bswap32(BE) + ((K) < 0 ? 1u : 0u); (RES).u32 = __builtin_bswap32(rex_ck_); (T).u64 = (uint64_t)((int64_t)(uint64_t)rex_ck_ + (K)); } while (0)',
        '// two words that share no byte, by the page offset (a page seen at two addresses is one)',
        '#define REX_WORDS_APART(x, y) __builtin_expect_with_probability((((((uint32_t)(x) - (uint32_t)(y)) + 3u) & 0xFFFu) >= 7u), 1, 0.99)',
        '// the word at EA shares no byte with the N bytes from LO (both by their page offset)',
        '#define REX_COUNT_OUTSIDE(EA, LO, N) __builtin_expect_with_probability((((((uint32_t)(EA) - (uint32_t)(LO)) + 3u) & 0xFFFu) >= (uint32_t)(N) + 3u), 1, 0.99)']
_R = r'(?:ctx\.|ll_|l_|m_)?r\d+'
_EQ = r'(?:__builtin_expect_with_probability\(cr6\.eq, 1, [\d.]+\)|cr6\.eq)'; _NE = r'(?:__builtin_expect_with_probability\(!cr6\.eq, 1, [\d.]+\)|!cr6\.eq)'
_P = lambda s, **kw: re.compile(s.replace('@R', _R).replace('@EQ', _EQ).replace('@NE', _NE), re.M)
# an interlocked loop as tools/interlocked.py leaves it: ad = x + d; [ad] += k; the sum in v (b behind the loop), the old word in res
_LOOPT = r'''\t(?P<ad>@R)\.s64 = (?:REX_ONE_SUM\()?(?P<x>@R)\.s64 \+ (?P<d>\d+)\)?;
(?:\tREX_LOOP_IN\((?P<a>@R), (?P<b>@R)\);
)?(?P<l0>loc_\w+):
\ts\.Hit\(\d+\);
\tREX_LOOP_BARRIER\w*\(\);
(?P<tr>(?:\tREX_PF_TRAIL\([^;\n]*\);
)*)#if defined\(REX_INTERLOCKED\)
\tea = (?P=ad)\.u32;
\tREX_INTERLOCKED_ADD\((?P<v>@R), (?P=v), (?P<res>\w+), ea, (?P<k>-?1), REX_CARD\);
(?P<cr>(?:\tcr0\.\w+ = [^;\n]*;
){4})#else[^\n]*
(?:[^#\n][^\n]*
)*#endif[^\n]*
\tif \((?:__builtin_expect_with_probability\(!cr0\.eq, 1, [\d.]+\)|!cr0\.eq)\) goto (?P=l0);
\ts\.Hit\(\d+\);
(?:\tREX_LOOP_OUT\((?P=a), (?P=b)\);
)?'''
_LOOP = _P(_LOOPT)
_GAP = _P(r'(?P<l1>loc_\w+):\n\ts\.Hit\(\d+\);\n\t(?P<y>@R)\.u64 = (?P<load>[^;\n]*\bREX_LOAD_(?:I_|D_)?U32\([^;\n]*);\n\tcr6\.compare<uint32_t>\((?P=y)\.u32, 0, xer\);\n\tif \(@EQ\) goto (?P<skip>loc_\w+);\n\ts\.Hit\(\d+\);\n')
_FRONT = _P(r'\tcr6\.compare<uint32_t>\((?P<x>@R)\.u32, 0, xer\);\n\tif \(@EQ\) goto (?P<l1>loc_\w+);\n\ts\.Hit\(\d+\);\n\Z')
_LOAD = _P(r'^(?:REX_VALUE_LOAD\()?REX_LOAD_(?:I_U32\((?:REX_RQZ?\()?(@R)(?:\.u32)?\)?|D_U32\((?:REX_RQZ?\()?(@R)(?:\.u32)?\)?, (-?\d+)|U32\((@R)\.u32)\)+$')
_HEAD = re.compile(r'^(?!\t)[^\n#/;]*\b([fo])_sub_([0-9A-F]{8})\([^;\n]*\{$', re.M)
def _bodies(s):
    """(start of the text behind the head, end, f or o, name) of every function"""
    H = list(_HEAD.finditer(s)); out = []
    for m in H:
        e = s.find('\n}\n', m.end()); out.append((m.end() + 1, e + 1 if e > 0 else len(s), m[1], m[2]))
    return out
def _slot(load):
    """(register, displacement) of the word a load reads; None: a form not known"""
    q = _LOAD.match(load); return q and (q[1] or q[2] or q[4], int(q[3] or 0))
def _regs(q, x, count):
    """the text for what loop q leaves in the registers, x being its object's register and `count` the word as it lies there"""
    return ' %s.s64 = %s.s64 + %s; ea = %s.u32; %sREX_COUNT_IS(%s, %s, %s, %s); %s' % (q['ad'], x, q['d'], q['ad'], ''.join(l.strip() + ' ' for l in q['tr'].split('\n')[:-1]), q['b'] or q['v'], q['res'], count, q['k'],
                                                                                         ' '.join(l.strip() for l in q['cr'].strip().split('\n')))
def _plain(q):
    """a loop whose registers are not mixed up"""
    return bool(q['a']) == ('ll_' in q['v']) and q['x'] not in (q['ad'], q['v'], q['b'], q['a']) and q['ad'] not in (q['v'], q['b'], q['a'])
def _label(body, l, n):
    t = 'loc_%08X' % (int(l[4:12], 16) + n)      # (an odd address: no label of the game's)
    return None if not re.fullmatch(r'loc_[0-9A-F]{8}', l) or t in body else t
def _pairs(body):
    """(up, gap, down, slot) of `if (x) ++x->count; y = *p; if (y) --y->count;` in a body"""
    L = list(_LOOP.finditer(body)); out = []
    for u, w in zip(L, L[1:]):
        if u['k'] != '1' or w['k'] != '-1' or not _plain(u) or not _plain(w): continue
        f = _FRONT.search(body, max(0, u.start() - 400), u.start()); g = _GAP.match(body, u.end())
        if not f or not g or g.end() != w.start() or f['x'] != u['x'] or f['l1'] != g['l1'] or g['y'] != w['x'] or u['d'] != w['d'] or (u['v'], u['b'], u['res'], u['ad']) != (w['v'], w['b'], w['res'], w['ad']): continue
        p = _slot(g['load']); W = {u['ad'], u['v'], u['b'], u['a']}
        if not p or p[0] in W or p[0] == g['y'] or g['y'] in W or g['y'] == u['x']: continue
        out.append((u, g, w, p))
    return out
# ---- members that change counts
_QUIET = re.compile(r'\ts\.Hit\(\d+\);|\tREX_FUNC_PROLOGUE\(\);|\tREX_LOOP_LOCAL\([^;]*\);|\tstatic constexpr PPCXERRegister xer\{\};|\t(?:PPC\w+|uint32_t) \w+\{\};[^\n;]*|\tif \(s\.Stopped\(\)\) return;|\s*//.*|')
_CALL = r'\t(?:REX_ONE_FORM\(@R\); \t?)?\{ (?P<pre#>(?:[\w.]+ = [\w.]+(?: [+-] \d+)?; )*)f_sub_(?P<n#>[0-9A-F]{8})\(ctx, base, s(?P<args#>(?:, [\w.]+)*)\);(?P<post#>(?: [\w.]+ = [\w.]+(?: [+-] \d+)?;)*) if \(s\.Stopped\(\)\) return; \}\n'
_call = lambda k: _CALL.replace('#', k)
class _Members:
    """the members of a file: text, parameters, what each does to counts"""
    def __init__(self, s):
        self.s = s; self.at = {}
        for a, b, k, name in _bodies(s):
            if k == 'f': self.at.setdefault(name, (a, b))
        self.kinds = {}
    def head(self, n):
        a = self.at[n][0]; return self.s[self.s.rfind('\n', 0, a - 1) + 1:a]
    def text(self, n): return self.s[self.at[n][0]:self.at[n][1]]
    def params(self, n):
        h = self.head(n); q = re.search(r'\[\[maybe_unused\]\] S& s((?:, [\w:]+& \w+)*)\) \{\n$', h)
        return [x.split('& ')[1] for x in q[1].split(', ')[1:]] if q else None
    def kind(self, n):
        if n not in self.kinds: self.kinds[n] = self._kind(n) if n in self.at else None
        return self.kinds[n]
    def _kind(self, n):
        t = self.text(n); L = list(_LOOP.finditer(t))
        if not L or t.count('REX_INTERLOCKED_ADD(') != len(L) or not all(_plain(q) for q in L) or self.params(n) is None: return None
        q = L[0]; head = t[:q.start()].split('\n')[:-1]
        if len(L) == 1 and q['x'] == 'l_r3' and all(_QUIET.fullmatch(l) for l in head):
            if q['k'] == '1' and t[q.end():] in ('\treturn;\n', ''): return 'up', q
            if q['k'] == '-1': return 'down', q
        return None
def _wrote(M, n, q):
    """the parameters that loop q of member n writes, by place"""
    P = M.params(n); return {i for i, x in enumerate(P) if x in (q['ad'], q['b'] or q['v'], q['v'], q['res'], 'ea') or re.search(r'\b%s\.\w+ = ' % re.escape(x), q['cr'])}
def _new_member(s, n, new, extra, body):
    """the member n under the name new, with more parameters and another body, behind n; declared behind n's declaration"""
    M = _Members(s); a, b = M.at[n]; h = M.head(n); h2 = h.replace('f_sub_%s(' % n, 'f_sub_%s(' % new).replace(') {\n', extra + ') {\n'); i = a - len(h); pre = ''
    if s[:i].endswith('template <class S>\n'): pre = 'template <class S>\n'
    d = re.search(r'^%s%s;\n' % (re.escape(pre), re.escape(h[:-3])), s, re.M)
    if not d: raise SystemExit('cc22: %s is not declared' % n)
    s = s[:b + 2] + '\n' + pre + h2 + body + '}\n' + s[b + 2:]
    return s[:d.end()] + pre + h2[:-3] + ';\n' + s[d.end():]
_PAIR = _P(r'\tl_r3\.u64 = (?P<r>@R)\.u64;\n(?P<one>' + _call('1') + r')\tl_r3\.u64 = (?P=r)\.u64;\n(?P<two>' + _call('2') + ')')
def _file50(s):
    if s.count('REX_INTERLOCKED_ADD(') < 2: return s, 0
    M = _Members(s); out = []; at = 0; n = 0; need = {}; B = _bodies(s)
    for m in _PAIR.finditer(s):
        o = [b for b in B if b[0] <= m.start() < b[1]]
        if not o or o[0][2] == 'o': continue
        u, w = M.kind(m['n1']), M.kind(m['n2'])
        if not u or not w or u[0] != 'up' or w[0] != 'down' or u[1]['d'] != w[1]['d'] or m['pre1'] or m['post1'] or m['r'] == 'l_r3': continue
        a1, a2 = m['args1'].split(', ')[1:], m['args2'].split(', ')[1:]
        if len(a1) != len(M.params(m['n1'])) or len(a2) != len(M.params(m['n2'])): continue
        w1, w2 = {a1[i] for i in _wrote(M, m['n1'], u[1])}, {a2[i] for i in _wrote(M, m['n2'], w[1])}
        if not w1 <= w2 or 'l_r3' in w1 or m['r'] in w1 | set(a2): continue      # (what the first leaves the second writes over; its text in front of the loop reads nothing)
        new = '8E' + m['n2'][2:]
        if new in M.at and new not in need: continue
        need[new] = m['n2']; hd = '\tl_r3.u64 = %s.u64;\n' % m['r']
        out += [s[at:m.start()], hd, '\tif (REX_ONE_COUNT) {  // batch 11, idea 5550b: a reference taken and given back at once\n', m['two'].replace('f_sub_%s(' % m['n2'], 'f_sub_%s(' % new), '\t} else {\n', m['one'], hd, m['two'], '\t}\n']; at = m.end(); n += 1
    s = ''.join(out) + s[at:]
    for new, old in sorted(need.items()):
        t = _Members(s).text(old); q = _LOOP.search(t)
        s = _new_member(s, old, new, '', t[:q.start()] + '\t' + _regs(q, q['x'], 'REX_COUNT_TOUCHED(ea)').strip() + '  // idea 5550b\n' + t[q.end():])
    return s, n
def i5550b_reference_taken_and_given_back(root):
    """`AddRef(x); Release(x);`, two members with nothing between them: one pair of exclusives that writes the count back as it is, the registers and the look for the last reference as behind the second add. Exact as 5549b."""
    _run(root, _file50, 'i5550b_reference_taken_and_given_back')
# ---- 5552b
_MOVE = _P(r'\t(?P<to>@R)\.[su]64 = (?:REX_ONE_SUM\()?(?P<of>@R)\.[su]64(?: [+-] \d+)?\)?;(?:  // [^\n]*)?\Z')
_OWN = _P(r'\t(?:REX_\w+\()?BANJO_HOT_STORE_D_U(?:32|64)\(REX_R1\w*\([\w.]+\), -?\d+, [\w.]+\)+;(?:  // [^\n]*)?\Z|\tea = -?\d+ \+ [\w.]+;\Z|\tREX_LR_READ\(\w+\);\Z')
_BACK = _P(r'\t@R\.u64 = REX_LOAD_D_U(?:32|64)(?:_R)?\(REX_R1\w*\([\w.]+\), -?\d+\);\Z|\tREX_LR_WRITE_SAME\(\w+\);\Z|\treturn;\Z')
_ZERO = _P(r"""\t(?P<z>@R)\.u64 = (?P<v>@R)\.u64;
\t(?P=z)\.u64 = (?P=z)\.u32 & (?P<m>0x[0-9A-F]+);
\tcr6\.compare<int32_t>\((?P=z)\.s32, 0, xer\);
\tif \(@NE\) goto (?P<skip>loc_\w+);
""")
_PASS = re.compile(r'sub_|\bgoto\b|loc_|REX_GUEST_|fence|asm|INTERLOCKED|CALL|^#|\bif\b|[{}]')
def _set(M, n):
    """(up, gap, down, slot, mask) of a member that does `if (r4) AddRef(r4); if (*p) Release(*p); *p = r4;` and nothing else that another thread or its caller could tell; None: something else"""
    if n not in M.at or M.params(n) is None: return None
    t = M.text(n); L = _pairs(t)
    if len(L) != 1 or t.count('REX_INTERLOCKED_ADD(') != 2: return None
    u, g, w, p = L[0]; z = _ZERO.match(t, w.end())
    if not z or z['v'] != (w['b'] or w['v']) or z['z'] == z['v'] or z['skip'] != g['skip']: return None
    m = int(z['m'], 16); X = u['x']; k = t.find('\n%s:\n' % z['skip'], z.end())
    if m & (m + 1) or m < 3 or k < 0 or t.count(z['skip'] + ':\n') != 1: return None
    f = _FRONT.search(t, max(0, u.start() - 400), u.start()); head = t[:f.start()].split('\n')[:-1]; tail = t[k + 1:].split('\n')[1:-1]
    H = [q for q in map(_MOVE.match, head) if q]
    if not all(_QUIET.fullmatch(l) or _OWN.match(l) or _MOVE.match(l) for l in head): return None
    if X != 'l_r4' and [q['of'] for q in H if q['to'] == X] != ['l_r4'] or any(q['to'] == 'l_r4' for q in H): return None
    if X != 'l_r4' and not re.search(r'^\t%s\.u64 = l_r4\.u64;$' % re.escape(X), t[:f.start()], re.M): return None
    st = re.compile(r'\t(?:\{ )?BANJO_HOT_STORE_D_U32\((?:REX_RQZ?\()?%s(?:\.u32)?\)?, %d, %s\.u32\);(?: REX_CARD\(%s\.u64\); \})?' % (re.escape(p[0]), p[1], re.escape(X), re.escape(p[0])))
    S = [i for i, l in enumerate(tail) if st.fullmatch(l)]
    if len(S) != 1 or not all(i in S or _QUIET.fullmatch(l) or _BACK.match(l) or _MOVE.match(l) and _MOVE.match(l)['to'] not in (X, p[0]) or i > S[0] and re.fullmatch(r'\tREX_CARD\([\w.]+\);', l) or i > S[0] and _MOVE.match(l) for i, l in enumerate(tail)): return None
    if any(_BACK.match(l) and re.match(r'\t(?:%s|%s)\.' % (re.escape(X), re.escape(p[0])), l) for l in tail[:S[0]]): return None
    return u, g, w, p, m
_SIZE = lambda t: max([int(k) for k in re.findall(r'ea = -(\d+) \+ \w+\.u32;', t)] or [32])
_HOLD = _P(r'\tcr6\.compare<uint32_t>\((?P<r>@R)\.u32, 0, xer\);\n\tif \(@EQ\) goto (?P<l>loc_\w+);\n\ts\.Hit\(\d+\);\n\tl_r3\.u64 = (?P=r)\.u64;\n' + _call('1') + r'(?P=l):\n(?P<mid>(?:\t[^\n]*\n){0,8}?)' + '(?P<one>' + _call('2') + r')(?P<between>(?:\t[^\n]*\n){0,6}?)' + '(?P<two>' + _call('3') + ')')
def _file52(s):
    if s.count('REX_INTERLOCKED_ADD(') < 4: return s, 0
    M = _Members(s); out = []; at = 0; n = 0; need = {}; B = _bodies(s)
    for m in _HOLD.finditer(s):
        o = [b for b in B if b[0] <= m.start() < b[1]]; r = m['r']
        if not o or o[0][2] == 'o': continue
        u, a, b = M.kind(m['n1']), _set(M, m['n2']), _set(M, m['n3'])
        if not u or u[0] != 'up' or not a or not b or not u[1]['d'] == a[0]['d'] == b[0]['d']: continue
        if r.startswith('ctx.') or r in ('l_r3', 'l_r4') or any(r in m['args%d' % i].split(', ') for i in (1, 2, 3)) or re.search(r'(?<![\w.])%s\.\w+ = |(?<![\w.])%s = ' % (re.escape(r), re.escape(r)), m['mid'] + m['between'] + ''.join(m['%s%d' % (x, i)] for x in ('pre', 'post') for i in (1, 2, 3))): continue
        if any(_PASS.search(l) for l in m['mid'].split('\n')[:-1]): continue
        W = [_MOVE.match(l) for l in m['between'].split('\n')[:-1]]
        if not all(W) or [q['of'] for q in W if q['to'] == 'l_r4'] != [r] or '\tl_r4.u64 = %s.u64;\n' % r not in m['between'] or re.search(r'\bl_r4 = ', m['pre3']): continue
        sp = [dict(zip(M.params(m['n%d' % i]), m['args%d' % i].split(', ')[1:])).get('l_r1') for i in (2, 3)]
        if not sp[0] or sp[0] != sp[1] or any(q['to'] == sp[0] for q in W): continue
        N = ('8D' + m['n2'][2:], '8C' + m['n3'][2:])
        if any(x in M.at and x not in need for x in N): continue
        size = max(_SIZE(M.text(m['n%d' % i])) for i in (2, 3)); need[N[0]] = (m['n2'], 1); need[N[1]] = (m['n3'], 2)
        call = lambda t, i, new, more: t.replace('f_sub_%s(ctx, base, s%s);' % (m['n%d' % i], m['args%d' % i]), 'f_sub_%s(ctx, base, s%s, %s);' % (new, m['args%d' % i], more))
        out += [s[at:m.start('one')], '\t{ uint32_t rex_look_ = 0;  // batch 11, idea 5552b: the object given back by the one slot goes into the next\n', call(m['one'], 2, N[0], r + '.u32, rex_look_, %s.u32 - %du, %du' % (sp[0], size, size)), m['between'], call(m['two'], 3, N[1], 'rex_look_'), '\t}\n']; at = m.end(); n += 1
    s = ''.join(out) + s[at:]
    for new, (old, which) in sorted(need.items()):
        Q = _Members(s); t = Q.text(old); u, g, w, p, mask = _set(Q, old)
        if which == 1:
            lab = _label(t, w['l0'], 1); v = w['b'] or w['v']; e = '%s.u32 + %s' % (g['y'], w['d'])
            if not lab: raise SystemExit('cc22: no label left in %s' % old)
            arm = ('\tif (REX_ONE_COUNT && __builtin_expect_with_probability(%s.u32 == rex_held_, 1, 0.99) && REX_WORDS_APART(%s.u32 + %d, %s) && REX_COUNT_OUTSIDE(%s, rex_fr_, rex_fn_)) {  // idea 5552b: this thread holds a reference of its own on it and gives the next slot one\n'
                   '\trex_look_ = REX_COUNT_LOOK(%s, %s.u32);\n\tif (__builtin_expect_with_probability((__builtin_bswap32(rex_look_) & %s) > 1u, 1, 0.99)) {%s goto %s; }\n\trex_look_ = 0;\n\t}\n') % (
                g['y'], p[0], p[1], e, e, e, v, '0x%Xu' % mask, _regs(w, g['y'], '__builtin_bswap32(__builtin_bswap32(rex_look_) - 1u)'), lab)
            s = _new_member(s, old, new, ', const uint32_t rex_held_, uint32_t& rex_look_, const uint32_t rex_fr_, const uint32_t rex_fn_', t[:w.start()] + arm + t[w.start():w.end()] + lab + ':\n' + t[w.end():])
        else:
            arm = '\tif (__builtin_expect_with_probability(rex_look_ != 0u, 1, 0.99)) {%s goto %s; }  // idea 5552b: the reference the slot in front gave back\n' % (_regs(u, u['x'], '__builtin_bswap32(__builtin_bswap32(rex_look_) - 1u)'), g['l1'])
            s = _new_member(s, old, new, ', const uint32_t rex_look_', t[:u.start()] + arm + t[u.start():])
    return s, n
def i5552b_reference_moved_on(root):
    """`if (r) AddRef(r); set(p, q's); set(q, r);` with r what lies in p: set(p, ..) gives a reference on r back and set(q, r) takes one again, with only the store of *p between them. While the thread holds the reference it took
    itself the two cancel: the count is looked at once, behind the add on the other object; there has to be another reference left on it (its low bits above 1), else the old text runs. Exact: at the moment of the look the old text may
    make both adds with nobody between; the thread's own add in front, with no fence between, keeps the order of what stands before it, the look that of what comes behind; no word is read or written between that shares a byte
    with the count (the slot and the two members' frames are asked)."""
    _run(root, _file52, 'i5552b_reference_moved_on')
# ---- 5553, 5554: a row of adds
_TAG2 = 'ideas 5553 and 5554'
_PCH2 = ['// batch 11, %s: interlocked adds behind one another as one pair of exclusives (tools/batch9/cc22.py)' % _TAG2,
         '// REX_ONE_ROW: where the exclusives stand and order nothing themselves',
         '#if defined(REX_INTERLOCKED)',
         '#define REX_ONE_ROW (REX_GUEST_CAS_ORDER == __ATOMIC_RELAXED && !REX_IL_STRICT_)',
         '#if !defined(REX_ROW_1)',
         '// one word: what it was; K is added to it',
         '#define REX_ROW_1(EA, K) __builtin_bswap32(rex::ppc::InterlockedAdd<false, false>(reinterpret_cast<uint32_t*>(REX_RAW_ADDR(EA)), (uint32_t)(K)))',
         'typedef uint64_t __attribute__((may_alias)) RexRowTwo_; typedef unsigned __int128 __attribute__((may_alias)) RexRowFour_;',
         '// 8 aligned bytes: K0 is added to the first word, K1 to the second; both as they were come back, the first in the upper half',
         '#define REX_ROW_8(EA, K0, K1) ({ uint64_t rex_ro_, rex_rn_, rex_rs_; uint32_t rex_rf_; __asm__ __volatile__("prfm pstl1keep, %4\\n1:\\tldxr %x0, %4\\n\\trev %x0, %x0\\n\\tadd %x1, %x0, %x5\\n\\tadd %w2, %w0, %w6\\n\\tbfi %x1, %x2, #0, #32\\n\\trev %x1, %x1\\n\\tstxr %w3, %x1, %4\\n\\tcbnz %w3, 1b" : "=&r"(rex_ro_), "=&r"(rex_rn_), "=&r"(rex_rs_), "=&r"(rex_rf_), "+Q"(*reinterpret_cast<RexRowTwo_*>(REX_RAW_ADDR(EA))) : "r"((uint64_t)(uint32_t)(K0) << 32), "r"((uint32_t)(K1))); rex_ro_; })',
         '// 16 aligned bytes, four words: the first two as they were in A, the other two in B',
         '#define REX_ROW_16(A, B, EA, K0, K1, K2, K3) do { uint64_t rex_rn_, rex_rm_; uint32_t rex_rf_; __asm__ __volatile__("prfm pstl1keep, %5\\n1:\\tldxp %x0, %x1, %5\\n\\trev %x0, %x0\\n\\trev %x1, %x1\\n\\tadd %x2, %x0, %x6\\n\\tadd %w4, %w0, %w7\\n\\tbfi %x2, %x4, #0, #32\\n\\tadd %x3, %x1, %x8\\n\\tadd %w4, %w1, %w9\\n\\tbfi %x3, %x4, #0, #32\\n\\trev %x2, %x2\\n\\trev %x3, %x3\\n\\tstxp %w4, %x2, %x3, %5\\n\\tcbnz %w4, 1b" : "=&r"(A), "=&r"(B), "=&r"(rex_rn_), "=&r"(rex_rm_), "=&r"(rex_rf_), "+Q"(*reinterpret_cast<RexRowFour_*>(REX_RAW_ADDR(EA))) : "r"((uint64_t)(uint32_t)(K0) << 32), "r"((uint32_t)(K1)), "r"((uint64_t)(uint32_t)(K2) << 32), "r"((uint32_t)(K3))); } while (0)',
         '#endif',
         '#else', '#define REX_ONE_ROW false', '#define REX_ROW_1(EA, K) 0u', '#define REX_ROW_8(EA, K0, K1) ((uint64_t)0)', '#define REX_ROW_16(A, B, EA, K0, K1, K2, K3) ((void)0)', '#endif',
         '// a word that shares no byte with the N bytes from AT, by the page offset',
         '#define REX_WORD_OUTSIDE(EA, AT, N) __builtin_expect_with_probability((((((uint32_t)(EA) - (uint32_t)(AT)) + 3u) & 0xFFFu) >= (uint32_t)(N) + 3u), 1, 0.99)',
         '// what an interlocked add of K leaves in the registers, the word having been B (T gets it, S the sum)',
         '#define REX_ROW_IS(T, S_, RES, B, K) do { const uint32_t rex_rb_ = (uint32_t)(B); const int64_t rex_rk_ = (int64_t)(K); (RES).u32 = __builtin_bswap32(rex_rb_); (T).u64 = rex_rb_; (S_).u64 = (uint64_t)rex_rb_ + (uint64_t)rex_rk_; } while (0)']
_ROWL = _P(r"""(?P<l0>loc_\w+):
\ts\.Hit\(\d+\);
\tREX_LOOP_BARRIER\w*\(\);
(?P<tr>(?:\tREX_PF_TRAIL\([^;\n]*\);
)*)#if defined\(REX_INTERLOCKED\)
\tea = (?P<ad>@R)\.u32;
\tREX_INTERLOCKED_ADD\((?P<t>@R), (?P<v>@R), (?P<res>\w+), ea, (?P<k>-?\d+|@R\.s64), REX_CARD\);
(?P<cr>(?:\tcr0\.\w+ = [^;\n]*;
){4})#else[^\n]*
(?:[^#\n][^\n]*
)*#endif[^\n]*
\tif \((?:__builtin_expect_with_probability\(!cr0\.eq, 1, [\d.]+\)|!cr0\.eq)\) goto (?P=l0);
(?:\ts\.Hit\(\d+\);
)?""")
_SET1 = _P(r'\t(?P<to>@R)\.[su]64 = (?:(?P<c>-?\d+)|(?:REX_ONE_SUM\()?(?P<of>@R)\.[su]64(?: (?P<sg>[+-]) (?P<d>-?\d+))?\)?);(?:  // [^\n]*)?\Z')
_INOUT = _P(r'\tREX_LOOP_(?:IN|OUT)\((?P<to>@R), (?P<of>@R)\);\Z')
_FRAME = _P(r'\t(?:REX_\w+\()?BANJO_HOT_STORE_D_U(?:32|64|16|8)\(REX_R(?:Q|QZ|1|1Z)\((?P<b>@R)\), (?P<d>-?\d+), (?P<v>@R)\.u\d+\)+;(?:  // [^\n]*)?\Z')
class _Regs:
    """what a stretch of register work leaves: name -> ('c', number) or (register at the start, distance)"""
    def __init__(self): self.v = {}; self.n = 0
    def get(self, r): return self.v.get(r, (r, 0))
    def fresh(self, r): self.n += 1; self.v[r] = ('?%d' % self.n, 0)
    def line(self, l):
        """a line of plain register work taken in: True; anything else: False"""
        q = _SET1.match(l)
        if q:
            if q['c'] is not None: self.v[q['to']] = ('c', int(q['c']))
            else: a = self.get(q['of']); self.v[q['to']] = (a[0], a[1] + int((q['sg'] or '+') + '1') * int(q['d'] or 0))
            return True
        q = _INOUT.match(l)
        if q: self.v[q['to']] = self.get(q['of']); return True
        return bool(re.fullmatch(r'\ts\.Hit\(\d+\);|\s*//.*|\t;|loc_\w+:|', l))
def _behind(R, q):
    """the registers behind loop q"""
    for r in (q['t'], q['v'], q['res']): R.fresh(r)
def _addend(R, k):
    return ('c', int(k)) if re.fullmatch(r'-?\d+', k) else R.get(k[:-4])
def _start(body, at):
    """the registers' values in front of place `at`, by the straight register work above it"""
    L = body[:at].split('\n')[:-1]; i = len(L); R = _Regs()
    while i and len(L) - i < 60:
        q = _Regs()
        if re.match(r'\w+:', L[i - 1]) or not q.line(L[i - 1]): break
        i -= 1
    for l in L[i:]: R.line(l)
    return R
def _effects(q, before):
    return '\tea = %s.u32;\n%s\tREX_ROW_IS(%s, %s, %s, %s, %s);\n%s' % (q['ad'], q['tr'], q['t'], q['v'], q['res'], before, q['k'], q['cr'])
def _bare(g):
    """a stretch without its labels and block notes: it runs on straight here"""
    return ''.join(l + '\n' for l in g.split('\n')[:-1] if not re.fullmatch(r'loc_\w+:|\ts\.Hit\(\d+\);', l))
def _text_of(v):
    return '%dll' % v[1] if v[0] == 'c' else v[0] + '.s64' if not v[1] else None
def _row54(body):
    out = []; at = 0; n = 0; L = list(_ROWL.finditer(body)); i = 0
    while i < len(L):
        q = L[i]; R = _start(body, q.start()); R0 = dict(R.v); a = R.get(q['ad']); G = [(q, a, _addend(R, q['k']), '')]; j = i
        if not _apart(q) or q.start() < at: i += 1; continue
        base = a[1] & 0xFFFFFFFF if a[0] == 'c' else None;
        entry = lambda v: _text_of(v) if v[0] == 'c' else None if v[0].startswith('?') else next((r + '.s64' for r in [v[0], *R0] if R0.get(r, (r, 0)) == v), None)      # (a register that holds it in front of the first loop)
        while j + 1 < len(L):
            g = body[L[j].end():L[j + 1].start()]; p = L[j + 1]; T = _Regs(); T.v = dict(R.v); T.n = R.n; _behind(T, L[j])
            if not _apart(p) or not all(T.line(l) for l in g.split('\n')[:-1]): break
            b, k = T.get(p['ad']), _addend(T, p['k'])
            if a[0] == 'c': ok = b[0] == 'c' and not b[1] & 3 and not a[1] & 3 and (b[1] & 0xFFFFFFFF) >> 4 == base >> 4
            else: ok = b == a and not a[0].startswith('?')
            if not ok or entry(k) is None: break
            G.append((p, b, k, g)); R = T; j += 1
        if len(G) < 2: i += 1; continue
        # which words, and what is added to each
        W = {}
        for p, b, k, g in G: W.setdefault((b[1] & 0xFFFFFFFF) if a[0] == 'c' else 0, []).append(entry(k))
        nz = lambda K: ' + '.join('(uint32_t)(%s)' % x for x in K if x != '0ll') or '0u'
        if a[0] != 'c': arm = '\tconst uint32_t rex_row_ = REX_ROW_1(%s.u32, %s);\n' % (q['ad'], nz(W[0])); first = {0: 'rex_row_'}
        else:
            lo = min(W); wide = any(w >> 3 != lo >> 3 for w in W); e = lo & (0xFFFFFFF0 if wide else 0xFFFFFFF8); K = [nz(W.get(e + 4 * x, [])) for x in range(4 if wide else 2)]
            if len(W) == 1: arm = '\tconst uint32_t rex_row_ = REX_ROW_1(0x%Xu, %s);\n' % (lo, nz(W[lo])); first = {lo: 'rex_row_'}
            elif wide: arm = '\tuint64_t rex_row_, rex_rox_; REX_ROW_16(rex_row_, rex_rox_, 0x%Xu, %s);\n' % (e, ', '.join(K)); first = {e: '(rex_row_ >> 32)', e + 4: 'rex_row_', e + 8: '(rex_rox_ >> 32)', e + 12: 'rex_rox_'}
            else: arm = '\tconst uint64_t rex_row_ = REX_ROW_8(0x%Xu, %s);\n' % (e, ', '.join(K)); first = {e: '(rex_row_ >> 32)', e + 4: 'rex_row_'}
        lab = _label(body, G[-1][0]['l0'], 3)
        if not lab: i += 1; continue
        done = {}; X = []
        for m, (p, b, k, g) in enumerate(G):
            w = (b[1] & 0xFFFFFFFF) if a[0] == 'c' else 0; d = done.setdefault(w, [])
            X.append(_bare(g) + _effects(p, ' + '.join(['(uint32_t)(%s)' % first[w]] + d)))
            if entry(k) != '0ll': d.append('rex_rk%d_' % m); X.insert(0, '\tconst uint32_t rex_rk%d_ = (uint32_t)(%s);\n' % (m, entry(k)))
        out += [body[at:q.start()], '\tif (REX_ONE_ROW) {  // batch 11, idea 5554: %d adds behind one another, one pair of exclusives\n' % len(G), arm, *X, '\tREX_CARD(ea);\n\tgoto %s;\n\t}\n' % lab, body[q.start():G[-1][0].end()], lab + ':\n']; at = G[-1][0].end(); n += len(G) - 1; i = j + 1
    return ''.join(out) + body[at:], n
_TEST0 = r'''\tcr6\.compare<uint32_t>\(%s\.u32, 0, xer\);
\tif \((?:__builtin_expect_with_probability\(cr6\.eq, 1, [\d.]+\)|cr6\.eq)\) goto (loc_\w+);
\ts\.Hit\(\d+\);
'''
def _frame_reg(body, r):
    """r is the stack pointer or was made from it once, at the top"""
    if r in ('l_r1', 'm_r1'): return True
    A = re.findall(r'(?<![\w.])%s(?:\.[su](?:64|32))? = ([^;\n]*);' % re.escape(r), body)
    return len(A) == 1 and re.fullmatch(r'(?:REX_ONE_SUM\()?(?:l_r1|m_r1)\.[su]64(?: \+ -?\d+)?\)?', A[0]) is not None and not re.search(r'\bf_sub_\w+\([^;\n]*, %s[,)]' % re.escape(r), body)
def _row53(body):
    out = []; at = 0; n = 0; L = list(_LOOP.finditer(body))
    for u, w in zip(L, L[1:]):
        if not _plain(u) or not _plain(w) or u['x'] != w['x'] or u['d'] != w['d'] or u.start() < at: continue
        X = u['x']; f = _FRONT.search(body, max(0, u.start() - 400), u.start()); g = body[u.end():w.start()]; t = re.search(_TEST0 % re.escape(X) + r'\Z', g)
        if not f or not t or f['x'] != X: continue
        la, lb = f['l1'], t[1]; h = '%s:\n' % la
        if not g.startswith(h) or not body.startswith('%s:\n' % lb, w.end()) or la == lb: continue
        mid = g[len(h):t.start()]; R = _Regs(); S = []; ok = True
        for l in mid.split('\n')[:-1]:
            q = _FRAME.match(l)
            if q: S.append((q['b'], int(q['d']), 8 if 'D_U64' in l else 4)); continue
            ok &= l == '\tif (s.Stopped()) return;' or R.line(l)
        W = {u['ad'], u['v'], u['res'], w['ad'], w['v'], w['res'], X, *(y for y in (u['b'], u['a'], w['b'], w['a']) if y)}
        if not ok or W & set(R.v) or len({b for b, d, z in S}) > 1 or any(b in R.v or not _frame_reg(body, b) for b, d, z in S): continue
        ask = ''
        if S: lo = min(d for b, d, z in S); ask = ' && REX_WORD_OUTSIDE(%s.u32 + %s, %s.u32 + %d, %d)' % (X, u['d'], S[0][0], lo, max(d + z for b, d, z in S) - lo)
        eff = lambda q, b: '\t%s.s64 = %s.s64 + %s;\n%s' % (q['ad'], X, q['d'], '\tREX_LOOP_IN(%s, %s);\n' % (q['a'], q['b']) if q['a'] else '') + _effects({**q.groupdict(), 't': q['v']}, b) + ('\tREX_LOOP_OUT(%s, %s);\n' % (q['a'], q['b']) if q['a'] else '')
        arm = ('\tif (REX_ONE_ROW%s) {  // batch 11, idea 5553: two adds on one count, one pair of exclusives\n\tconst uint32_t rex_row_ = REX_ROW_1(%s.u32 + %s, %du);\n' % (ask, X, u['d'], (int(u['k']) + int(w['k'])) & 0xFFFFFFFF) + eff(u, 'rex_row_')
               + _bare(mid) + g[t.start():t.end()].split('\n')[0] + '\n' + eff(w, 'rex_row_ + (uint32_t)(%s)' % u['k']) + '\tREX_CARD(ea);\n\tgoto %s;\n\t}\n' % lb)
        out += [body[at:u.start()], arm, body[u.start():w.end()]]; at = w.end(); n += 1
    return ''.join(out) + body[at:], n
def _over(f, s):
    out = []; at = 0; n = 0
    for a, b, k, name in _bodies(s):
        if k == 'o': continue      # (the original beside the copy)
        t, c = f(s[a:b])
        if c: out += [s[at:a], t]; at = b; n += c
    return ''.join(out) + s[at:], n
_file53 = lambda s: _over(_row53, s)
_file54 = lambda s: _over(_row54, s)
def i5553_two_adds_on_one_count(root):
    """`if (x) ++x->count; slot = x; if (x) ++x->count;` (a counted pointer copied twice): one pair of exclusives adds both. Exact: nothing stands between but registers and stores into the function's own frame that share no byte with the count
    (asked), so no other thread can tell the two adds from two with nobody between; the order that a fence in front or behind gives them is the one pair's, too. Not where the exclusives order other accesses."""
    _run(root, _file53, 'i5553_two_adds_on_one_count', _TAG2, _PCH2)
def i5554_row_of_adds(root):
    """Interlocked adds behind one another with only register work between, on one word or on words of one 16 byte block (counters of a statistic, `add 0` as a read): one exclusive pair of 4, 8 or 16 bytes adds them all. Exact as 5553: the 8 and the
    16 aligned bytes are one access on ARMv8 when the exclusive store goes through; the addresses are numbers of the text, so the block is known to be aligned (behind a register only the same word counts)."""
    _run(root, _file54, 'i5554_row_of_adds', _TAG2, _PCH2)
# ---- 5555 and 5557: the member is told which release its caller does next
_TAG3 = 'idea 5557'
_PCH3 = ['// batch 11, %s: a release that the caller does next, done where the member stands (tools/batch9/cc22.py)' % _TAG3,
         '#if defined(REX_INTERLOCKED)', '#if !defined(REX_COUNT_DOWN2)',
         '// two references given back at once: the count in front; a count of 1 stays as it is (the first of the two is the last one: the old way)',
         '#define REX_COUNT_DOWN2(EA) ({ uint32_t rex_dw_, rex_dn_, rex_df_; __asm__ __volatile__("prfm pstl1keep, %3\\n1:\\tldxr %w0, %3\\n\\trev %w0, %w0\\n\\tsub %w1, %w0, #2\\n\\tcmp %w0, #1\\n\\tcsel %w1, %w0, %w1, eq\\n\\trev %w1, %w1\\n\\tstxr %w2, %w1, %3\\n\\tcbnz %w2, 1b" : "=&r"(rex_dw_), "=&r"(rex_dn_), "=&r"(rex_df_), "+Q"(*reinterpret_cast<uint32_t*>(REX_RAW_ADDR(EA))) : : "cc"); rex_dw_; })',
         '#endif', '#else', '#define REX_COUNT_DOWN2(EA) 1u', '#endif']
_HIT = r'(?:\ts\.Hit\(\d+\);\n)?'
_FRAMEW = re.compile(r'\t(?:REX_\w+\()*BANJO_HOT_STORE_D_U(?:32|64)\(REX_R1\w*\([\w.]+\), -?\d+, [\w.]+\)+;(?:  // [^\n]*)?|\tea = -?\d+ \+ [\w.]+;|\tREX_LR_READ\(\w+\);|\tm_r1\.u64 = l_r1\.u64 - \d+;(?:  // [^\n]*)?|\tl_r1\.u64 = l_r1\.u64 - \d+;(?:  // [^\n]*)?')
def _down(M, n):
    """member n gives back a reference of its object l_r3 before it does anything that others see: its loop; else None"""
    if n not in M.at or M.params(n) is None: return None
    t = M.text(n); q = _LOOP.search(t)
    if not q or q['k'] != '-1' or not _plain(q): return None
    x = 'l_r3'
    for l in t[:q.start()].split('\n')[:-1]:
        if l == '\t%s.u64 = l_r3.u64;' % q['x']: x = q['x']; continue
        if re.match(r'\t%s\.\w+ = |\tl_r3\.\w+ = ' % re.escape(q['x']), l) or not (_QUIET.fullmatch(l) or _FRAMEW.fullmatch(l) or re.fullmatch(r'\tbool \w+\{\};.*', l)): return None
    return q if x == q['x'] else None
def _add_left(s, n):
    """member n (a release) whose count is known already: 8B......"""
    new = '8B' + n[2:]; M = _Members(s)
    if new in M.at: return s
    t = M.text(n); q = _LOOP.search(t)
    return _new_member(s, n, new, ', uint32_t rex_left_', t[:q.start()] + '\t' + _regs(q, q['x'], '__builtin_bswap32(rex_left_)').strip() + '  // the count is known: the pair of exclusives stands in the member that was called before\n' + t[q.end():])
def _args(M, n, a): return a and len(a.split(', ')[1:]) == len(M.params(n) or ())
_ASSIGN = _P(r'\t(?P<A>@R)\.u64 = [^;\n]*\bREX_LOAD_(?:I_|D_)?U32\((?:REX_RQZ?\()?(?P<S>@R)(?:\.u32)?\)?(?:, 0)?\)+;\n\tcr6\.compare<uint32_t>\((?P<x>@R)\.u32, (?P=A)\.u32, xer\);\n\tif \(@EQ\) goto (?P<l9>loc_\w+);\n' + _HIT
             + r'\tcr6\.compare<uint32_t>\((?P=x)\.u32, 0, xer\);\n\tif \(@EQ\) goto (?P<l1>loc_\w+);\n' + _HIT)
_ASSIGN2 = _P(r'(?P<l1>loc_\w+):\n' + _HIT + r'\tl_r3\.u64 = [^;\n]*\bREX_LOADV?_(?:I_|D_)?U32\((?:REX_RQZ?\()?(?P<S>@R)(?:\.u32)?\)?(?:, 0)?\)+;\n\tcr6\.compare<uint32_t>\(l_r3\.u32, 0, xer\);\n\tif \(@EQ\) goto (?P<lz>loc_\w+);\n' + _HIT)
def _assign(M, n):
    """member n is `if (x != *p) { if (x) ++x->count; if (*p) release(*p); *p = x; }`, p = l_r3: (its one loop, the matches); else None"""
    if n not in M.at or M.params(n) is None: return None
    t = M.text(n); L = list(_LOOP.finditer(t))
    if len(L) != 1 or L[0]['k'] != '1' or t.count('REX_INTERLOCKED_ADD(') != 1 or not _plain(L[0]): return None
    q = L[0]; a = next((m for m in _ASSIGN.finditer(t) if m.end() == q.start()), None); b = _ASSIGN2.match(t, q.end())
    if not a or not b or a['x'] != q['x'] or a['S'] != b['S'] or a['l1'] != b['l1'] or a['l1'] == a['l9']: return None
    if {a['S'], a['x']} & {q['ad'], q['v'], q['b'], q['a'], q['res'], 'l_r3', a['A']} or q['ad'] not in (a['A'], 'r11') or t[:a.start()].count('\t%s.u64 = l_r3.u64;\n' % a['S']) != 1 or len(re.findall(r'(?<![\w.])%s\.\w+ = ' % a['S'], t[:b.end()])) != 1: return None
    z = t.find('\n%s:\n' % b['lz'], b.end())
    if z < 0: return None
    for l in t[z + 1:].split('\n')[:-1]:      # (behind it: the slot, the frame, registers)
        if not (_QUIET.fullmatch(l) or _BACK.match(l) or _MOVE.match(l) or re.fullmatch(r'loc_\w+:|\t\{ BANJO_HOT_STORE_D_U32\(REX_RQZ?\(%s\), 0, %s\.u32\); REX_CARD\(%s\.u64\); \}' % ((re.escape(a['S']), re.escape(a['x']), re.escape(a['S']))), l)): return None
    return q, a, b
_TAIL = re.compile(r'loc_\w+:|\ts\.Hit\(\d+\);|\tREX_FORGET\(\);|\t(?:l_)?r\d+\.[su]64 = (?:REX_ONE_SUM\()?(?:l_|m_)?r\d+\.[su]64(?: [+-] \d+)?\)?;(?:  // [^\n]*)?|\treturn;|\s*//.*|\t;|')
def _getter(M, n):
    """member n returns its l_r3 (a place of the caller's) and its last visible work is one call of an _assign member: that call's match; else None"""
    if n not in M.at or M.params(n) is None: return None
    t = M.text(n); C = [m for m in re.finditer(_call('1'), t, re.M) if _assign(M, m['n1'])]
    if len(C) != 1 or not _args(M, C[0]['n1'], C[0]['args1']): return None
    rest = t[C[0].end():].split('\n')[:-1]
    if not all(_TAIL.fullmatch(l) for l in rest) or '\treturn;' not in rest: return None
    r = [re.fullmatch(r'\tl_r3\.u64 = ((?:l_)?r\d+)\.u64;', l) for l in rest[:rest.index('\treturn;')]]; r = [x[1] for x in r if x]
    if len(r) != 1 or len(re.findall(r'(?<![\w.])%s\.\w+ = ' % re.escape(r[0]), t)) != 1 or '\t%s.u64 = l_r3.u64;\n' % r[0] not in t[:t.find('f_sub_')] or re.search(r'(?<![\w.])l_r3\.\w+ = |goto|\breturn\b', t[:t.index('\t%s.u64 = l_r3.u64;\n' % r[0])].replace('\tif (s.Stopped()) return;\n', '')): return None
    return C[0]
_REL = r'(?P<lines>(?:\t[^\n]*\n)*?)\tif \(@EQ\) goto (?P<l2>loc_\w+);\n' + _HIT
_ROOT55 = _P(r'\tl_r3\.u64 = (?:REX_ONE_SUM\()?l_r1\.s64 \+ (?P<t>\d+)\)?;\n(?:\trex_card_run = 0;\n)?(?P<one>' + _call('1') + r')' + _REL + r'(?P<two>' + _call('2') + r')(?P=l2):\n')
def _between(txt, t):
    """the lines between the call that returned l_r1 + t and the release: the frame's word that l_r3 is taken from, or None when a line is not plain"""
    ret = {'l_r3'}; into = None
    for l in txt.split('\n')[:-1]:
        q = re.fullmatch(r'\t((?:l_)?r\d+)\.u64 = ((?:l_)?r\d+)\.u64;', l)
        if q and 'r10' not in l and 'r1.' not in l:
            (ret.add if q[2] in ret else ret.discard)(q[1]); into = None if q[1] == 'l_r3' else into; continue
        q = re.fullmatch(r'\t((?:l_)?r\d+)\.u64 = (?:REX_VALUE_LOAD\()?REX_LOAD_(?:D_U32\((?:REX_R\w+\()?((?:l_)?r\d+)(?:\.u32)?\)?, (\d+)|U32\(((?:l_)?r\d+)\.u32)\)+;', l)
        if q and q[1] not in ('l_r1', 'l_r10'):
            b, d = q[2] or q[4], int(q[3] or 0)
            if b == 'l_r1': d -= t
            elif b not in ret: return None
            if not 0 <= d <= 4: return None
            ret.discard(q[1]); into = d + t if q[1] == 'l_r3' else into; continue
        if not re.fullmatch(r'\tcr6\.compare<uint32_t>\(l_r3\.u32, 0, xer\);|\ts\.Hit\(\d+\);|\s*//.*', l): return None
    return into if txt.rstrip().endswith('cr6.compare<uint32_t>(l_r3.u32, 0, xer);') or '\tcr6.compare<uint32_t>(l_r3.u32, 0, xer);\n' in txt else None
def _with(call, k, name, extra):
    """a call's line with another member and more arguments"""
    return call.replace('f_sub_%s(ctx, base, s%s)' % k, 'f_sub_%s(ctx, base, s%s%s)' % (name, k[1], extra))
def _file55(s):
    if s.count('REX_INTERLOCKED_ADD(') < 2: return s, 0
    M = _Members(s); B = _bodies(s); out = []; at = 0; n = 0; need = []
    for m in _ROOT55.finditer(s):
        o = [b for b in B if b[0] <= m.start() < b[1]]
        if not o or o[0][2] == 'o' or o[0][3][:2] in ('8A', '8B'): continue
        g, w = _getter(M, m['n1']), _down(M, m['n2'])
        if not g or not w or not _args(M, m['n1'], m['args1']) or not _args(M, m['n2'], m['args2']) or 'l_r3' in (m['pre1'] + m['post1'] + m['pre2']) or 'l_r10' in m['pre2']: continue
        into = _between(m['lines'], int(m['t'])); q = _assign(M, g['n1'])[0]
        if into is None or q['d'] != w['d'] or (M.params(m['n2']).index('l_r3') if 'l_r3' in M.params(m['n2']) else -1) != ([''] + m['args2'].split(', ')[1:]).index('l_r3') - 1: continue
        need.append((m['n1'], g['n1'], m['n2']))
        a = m['one'].index('\t{ '); two = m['two']
        out += [s[at:m.start('one')], '\t{ bool rex_done_ = false; uint32_t rex_left_ = 0;  // batch 11, idea 5555: the member copies a reference that this function gives back at once\n',
                _with(m['one'], (m['n1'], m['args1']), '8A' + m['n1'][2:], ', l_r1.u32 + %du, rex_done_, rex_left_' % into), m['lines'], s[m.end('lines'):m.start('two')],
                '\tif (__builtin_expect_with_probability(rex_done_, 1, 0.95)) {\n', _with(two, (m['n2'], m['args2']), '8B' + m['n2'][2:], ', rex_left_'), '\t} else {\n', two, '\t}\n\t}\n', m['l2'], ':\n']; at = m.end(); n += 1
    s = ''.join(out) + s[at:]
    for G, C, D in sorted(set(need)):
        s = _add_left(s, D); M = _Members(s); X = ', uint32_t rex_into_, bool& rex_done_, uint32_t& rex_left_'
        if '8A' + C[2:] not in M.at:
            t = M.text(C); q, a, b = _assign(M, C)
            arm = ('\tif (REX_ONE_COUNT && __builtin_expect_with_probability(%s.u32 == rex_into_ && %s.u32 == 0u && rex_into_ - l_r1.u32 < 512u, 1, 0.99) && REX_COUNT_OUTSIDE(%s.u32 + %s, l_r1.u32 - 32u, rex_into_ - l_r1.u32 + 40u)) {%s rex_left_ = %s.u32 - 1u; rex_done_ = true; l_r3.u64 = 0; cr6.compare<uint32_t>(l_r3.u32, 0, xer); goto %s; }  // idea 5555: taken and given back in one\n'
                   % (a['S'], a['A'], q['x'], q['d'], _regs(q, q['x'], 'REX_COUNT_TOUCHED(ea)'), q['b'] or q['v'], b['lz']))
            s = _new_member(s, C, '8A' + C[2:], X, t[:q.start()] + arm + t[q.start():])
        M = _Members(s)
        if '8A' + G[2:] not in M.at:
            t = M.text(G); g = _getter(M, G)
            s = _new_member(s, G, '8A' + G[2:], X, t[:g.start()] + _with(g[0], (C, g['args1']), '8A' + C[2:], ', rex_into_, rex_done_, rex_left_') + t[g.end():])
    return s, n
def i5555_copy_the_caller_drops(root):
    """`T t = get(); use nothing but t's own words; release t`: a counted pointer that a member copies into the caller's frame and the caller gives back at once. The member is told the place the caller gives back from; it takes and gives
    back in one pair of exclusives (5550b), the caller's release goes on with the count that this left, its last reference included. Exact: between the two adds stand only registers and words of the function's own frame that share no byte with the
    count (asked), so nobody can tell the release from one done a moment earlier."""
    _run(root, _file55, 'i5555_copy_the_caller_drops', _TAG3, _PCH3)
_ROOT57 = _P(r'(?P<one>' + _call('1') + r')(?P<res>\t(?P<A>r\d+)\.u64 = l_r3\.u32 & 0xFF;\n\tcr6\.compare<uint32_t>\((?P=A)\.u32, 0, xer\);\n)\tif \(@EQ\) goto (?P<l1>loc_\w+);\n')
_LAST57 = r'(?P<head>\tcr6\.compare<uint32_t>\((?P<y>@R)\.u32, 0, xer\);\n)\tif \(@EQ\) (?:goto (?P<l2>loc_\w+);|\{ goto (?P<l3>loc_\w+); \})\n' + _HIT + r'(?P<mv>\tl_r3\.u64 = (?P=y)\.u64;\n)(?P<two>' + _call('2') + r')'
def _zero_way(t, at):
    """from place `at` of member text t only registers, back to the caller, with l_r3 = 0"""
    zero = None; hops = 0
    while True:
        e = t.find('\n', at); l = t[at:e]; at = e + 1
        if e < 0: return False
        q = re.fullmatch(r'\tgoto (loc_\w+);', l)
        if q:
            at = t.find('\n%s:\n' % q[1]); hops += 1
            if at < 0 or hops > 8: return False
            at += 1; continue
        if l == '\treturn;': return zero is True
        q = re.fullmatch(r'\tl_r3\.s64 = (-?\d+);', l)
        if q: zero = q[1] == '0'; continue
        if not _TAIL.fullmatch(l) or re.match(r'\tl_r3\.|\tl_r10\.', l): return False
def _sites57(M, n):
    if n not in M.at or M.params(n) is None: return []
    t = M.text(n); return [m for m in re.finditer(_call('1'), t, re.M) if _down(M, m['n1']) and _args(M, m['n1'], m['args1']) and 'l_r3' in m['args1'].split(', ') and 'l_r3' not in m['pre1'] + m['post1'] and _zero_way(t, m.end())]
def _file57(s):
    if s.count('REX_INTERLOCKED_ADD(') < 1: return s, 0
    M = _Members(s); B = _bodies(s); out = []; at = 0; n = 0; need = {}
    for m in _ROOT57.finditer(s):
        o = [b for b in B if b[0] <= m.start() < b[1]]
        if not o or o[0][2] == 'o' or o[0][3][:2] in ('89', '8A', '8B') or m.start() < at or not _args(M, m['n1'], m['args1']): continue
        body = s[o[0][0]:o[0][1]]; k = body.find('\n%s:\n' % m['l1']); S = _sites57(M, m['n1'])
        w = k >= 0 and S and _P(re.escape(m['l1']) + r':\n' + _HIT + _LAST57).match(body, k + 1)
        if not w or {x['n1'] for x in S} != {w['n2']} or not _args(M, w['n2'], w['args2']) or w['y'] in ('l_r3', m['A']) or 'l_r3' in w['pre2'] + w['post2'] + m['post1'] or not body.startswith('%s:\n' % (w['l2'] or w['l3']), w.end()): continue
        if re.search(r'(?<![\w.])%s\b' % re.escape(w['y']), m['pre1'] + m['post1']) or w['y'] in m['args1'].split(', '): continue
        need.setdefault(m['n1'], w['n2'])
        out += [s[at:m.start()], '\t{ bool rex_done_ = false; uint32_t rex_left_ = 0;  // batch 11, idea 5557: the member gives back a reference, this function the next one of the same object\n',
                _with(m['one'], (m['n1'], m['args1']), '89' + m['n1'][2:], ', %s.u32, rex_done_, rex_left_' % w['y']), '\tif (__builtin_expect_with_probability(rex_done_, 1, 0.95)) {\n', m['res'], w['head'], w['mv'], _with(w['two'], (w['n2'], w['args2']), '8B' + w['n2'][2:], ', rex_left_'),
                '\tgoto %s;\n\t}\n\t}\n' % (w['l2'] or w['l3']), s[m.start('res'):m.end()]]; at = m.end(); n += 1
    s = ''.join(out) + s[at:]
    for F, D in sorted(need.items()):
        s = _add_left(s, D); M = _Members(s)
        if '89' + F[2:] in M.at: continue
        t = M.text(F); d = _down(M, D)['d']; o = []; at = 0
        for m in _sites57(M, F):
            old = 'f_sub_%s(ctx, base, s%s);' % (m['n1'], m['args1']); i = m[0].index(old); size = lambda x: max([int(k) for k in re.findall(r'ea = -(\d+) \+ l_r1\.u32;', x)] or [32]); ff, fd = size(t), size(M.text(D)); sp = m['args1'].split(', ')[1:][M.params(D).index('l_r1')] if 'l_r1' in M.params(D) else 'l_r1'
            o += [t[at:m.start()], m[0][:i], '{ uint32_t rex_was_ = 0; if (REX_ONE_COUNT && __builtin_expect_with_probability(rex_next_ == l_r3.u32, 1, 0.99) && REX_COUNT_OUTSIDE(l_r3.u32 + %s, %s.u32 - %du, %du) && __builtin_expect_with_probability((rex_was_ = REX_COUNT_DOWN2(l_r3.u32 + %s)) != 1u, 1, 0.99)) { REX_CARD(l_r3.u32 + %s); rex_done_ = true; rex_left_ = rex_was_ - 2u; f_sub_8B%s(ctx, base, s%s, rex_was_ - 1u); } else %s }' % (d, sp, fd, fd + ff, d, d, D[2:], m['args1'], old), m[0][i + len(old):]]; at = m.end()
        s = _new_member(s, F, '89' + F[2:], ', uint32_t rex_next_, bool& rex_done_, uint32_t& rex_left_', ''.join(o) + t[at:])
    return s, n
def i5557_two_releases_in_a_row(root):
    """A member gives its by-value argument's reference back and returns 0; for that result its caller gives back its own reference on the same object: one pair of exclusives takes both. The member is told the object; both releases go on with the
    count each of them would have seen, the test for the last reference included. A count of 1 stays (the member's own release is the last one): the old way. Exact: registers and the own frame stand between the two, nothing else."""
    _run(root, _file57, 'i5557_two_releases_in_a_row', _TAG3, _PCH3)
# ---- 5558: a member that adds to a counter, called twice
_WORK = _P(r'\t(?P<to>@R)\.[su]64 = (?P<e>[^;\n]*);(?:  // [^\n]*)?\Z')
_PUREX = re.compile(r'(?:REX_VALUE_LOAD|REX_ONE_SUM|REX_LOW_|\(uint32_t\)|\(u32\)|\(int64_t\)|\(uint64_t\)|(?:ctx\.|ll_|l_|m_)?r\d+\.[su](?:64|32)|-?\d+|0x[0-9A-Fa-f]+|<<|>>|[-+&|^() ])+')
_reads = lambda e: set(re.findall(r'(?:ctx\.|ll_|l_|m_)?r\d+(?=\.)', e))
def _counter(M, n):
    """member n: register work that makes an address, one interlocked add there, register work: (its loop, the text in front, the text behind, what it reads of its caller's); else None"""
    if n not in M.at or M.params(n) is None: return None
    t = M.text(n); L = list(_ROWL.finditer(t))
    if len(L) != 1 or t.count('REX_INTERLOCKED_ADD(') != 1 or not _apart(L[0]) or L[0]['tr'] or not re.fullmatch(r'-?\d+|(?:l_)?r\d+\.s64', L[0]['k']): return None
    q = L[0]; W = set(); In = set(); pre = []; post = []
    for part, txt in ((pre, t[:q.start()]), (post, t[q.end():])):
        L2 = txt.split('\n')[:-1]
        if part is post:
            if L2 and L2[-1] == '\treturn;': L2.pop()
        for l in L2:
            if _QUIET.fullmatch(l): continue
            w = _WORK.match(l)
            if not w or not _PUREX.fullmatch(w['e']): return None
            In |= _reads(w['e']) - W; W.add(w['to']); part.append(l + '\n')
        if part is pre:
            if q['ad'] not in W: return None
            In |= {q['k'][:-4]} - W if q['k'].endswith('.s64') else set(); W |= {q['t'], q['v']}
    if not In <= set(M.params(n)) or any(r.startswith('ctx.') for r in W | In): return None
    return q, ''.join(pre), ''.join(post), In
def _file58(s):
    M = _Members(s); B = _bodies(s); out = []; at = 0; n = 0; need = set()
    for m in re.finditer(_call('1'), s, re.M):
        o = [b for b in B if b[0] <= m.start() < b[1]]
        if m.start() < at or not o or o[0][2] == 'o' or o[0][3][:2] == '88': continue
        c = _counter(M, m['n1'])
        if not c or m['pre1'] or m['post1'] or not _args(M, m['n1'], m['args1']): continue
        g = _P(r'(?P<mv>(?:\t@R\.[su]64 = [^;\n]*;\n)*)' + _call('2')).match(s, m.end())
        if not g or g['n2'] != m['n1'] or g['args2'] != m['args1'] or g['pre2'] or g['post2']: continue
        P, A = M.params(m['n1']), m['args1'].split(', ')[1:]; name = dict(zip(P, A)); q, pre, post, In = c
        if any(x != 'rex_card_run' and x not in P for x in P) or len(set(A)) != len(A): continue
        # the second call's own words: made from what the first call does not write
        W = {name[x] for x in (set(re.findall(r'^\t((?:l_|ll_|m_)?r\d+)\.[su]64 = ', pre + post, re.M)) | {q['t'], q['v']}) if x in name}; new = {}; ok = True
        for l in g['mv'].split('\n')[:-1]:
            w = _WORK.match(l); w = w if w and _PUREX.fullmatch(w['e']) else None
            if not w or w['to'] not in A or _reads(w['e']) & (W | set(new)): ok = False; break
            new[w['to']] = w['e']
        if not ok or not {name[x] for x in In} - set(new) <= set(A) - W: continue
        X = sorted(In); need.add((m['n1'], tuple(X)))
        val = lambda x: '(uint64_t)(%s)' % new[name[x]] if name[x] in new else name[x] + '.u64'
        out += [s[at:m.start()], '\tif (REX_ONE_ROW) {  // batch 11, idea 5558: two counters behind one another\n\t{ f_sub_88%s(ctx, base, s%s%s); if (s.Stopped()) return; }\n\t} else {\n' % (m['n1'][2:], m['args1'], ''.join(', ' + val(x) for x in X)), s[m.start():g.end()], '\t}\n']; at = g.end(); n += 1
    s = ''.join(out) + s[at:]
    for D, X in sorted(need):
        M = _Members(s)
        if '88' + D[2:] in M.at: continue
        q, pre, post, In = _counter(M, D); t = M.text(D); decl = ''.join(l + '\n' for l in t[:q.start()].split('\n')[:-1] if _QUIET.fullmatch(l))
        loc = sorted((set(re.findall(r'^\t((?:l_|ll_|m_)?r\d+)\.[su]64 = ', pre, re.M)) | set(X))); again = ''.join('\t%s.u64 = rex_b_%s;\n' % (x, x) for x in X); bump = lambda b: '\tea = %s.u32;\n%s\tREX_ROW_IS(%s, %s, %s, %s, %s);\n%s' % (q['ad'], '', q['t'], q['v'], q['res'], b, q['k'], q['cr'])
        body = (decl + pre + '\tuint32_t rex_e2_, rex_k2_;\n\t{\n\tPPCRegister %s;\n' % ', '.join(x + '{}' for x in loc) + again + pre + '\trex_e2_ = %s.u32; rex_k2_ = (uint32_t)(%s);\n\t}\n' % (q['ad'], q['k'])
                + '\tif (rex_e2_ == %s.u32 + 4u && !(%s.u32 & 7u)) {\n\tconst uint64_t rex_row_ = REX_ROW_8(%s.u32, (uint32_t)(%s), rex_k2_);\n\tREX_CARD(%s.u32);\n' % (q['ad'], q['ad'], q['ad'], q['k'], q['ad']) + bump('(uint32_t)(rex_row_ >> 32)') + post + again + pre + bump('(uint32_t)rex_row_') + post + '\treturn;\n\t}\n'
                + '\t{ f_sub_%s(ctx, base, s%s); if (s.Stopped()) return; }\n' % (D, ''.join(', ' + x for x in M.params(D))) + again + '\t{ f_sub_%s(ctx, base, s%s); if (s.Stopped()) return; }\n\treturn;\n' % (D, ''.join(', ' + x for x in M.params(D))))
        s = _new_member(s, D, '88' + D[2:], ''.join(', uint64_t rex_b_%s' % x for x in X), body)
    return s, n
def i5558_two_counters_by_a_member(root):
    """`add(4, a); add(5, b);` with one member that makes the counter's place from its argument: when the two words lie in one 8 byte block (asked; numbers of the text, so the compiler knows), one pair of exclusives adds to both. Exact as 5554: only
    register work stands between the two adds, and what the second call is given does not come from the first."""
    _run(root, _file58, 'i5558_two_counters_by_a_member', _TAG2, _PCH2)
def _apart(q):
    return q['ad'] not in (q['t'], q['v']) and q['k'][:-4] not in (q['t'], q['v'])
def _run(root, f, name, tag=_TAG, pch=_PCH):
    n = nf = 0
    for p in HOT(root):
        s = rd(p)
        if 'REX_INTERLOCKED_ADD(' not in s or '\r\n' in s: continue
        t, k = f(s)
        if k: wr(p, t); n += k; nf += 1
    for a, b in ((_TAG, _PCH), (tag, pch)) if n else ():
        if a == tag or tag == _TAG3: pch_add(root, a, b)
    print('%s: %d places in %d files' % (name, n, nf))
IDEAS = {f.__name__: f for f in (i5552b_reference_moved_on, i5550b_reference_taken_and_given_back, i5553_two_adds_on_one_count, i5554_row_of_adds, i5555_copy_the_caller_drops, i5557_two_releases_in_a_row, i5558_two_counters_by_a_member)}
