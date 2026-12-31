#!/usr/bin/env python3
"""What one line of a hot copy (app/generated/hot) reads and writes: the one reader of all rules in tools/batch9.

Every rule that carries a value over a line asks this: rw_line(line) for the registers it reads, writes for certain and may write, effect(statement) for the
rules that read whole statements. Each of the seventeen rule files had a copy of its own. They all knew an assignment anywhere on a line, but a macro that
writes its arguments only where it stood FIRST on the line. i1716 writes `lfsw_3 = fb0.u32; REX_LFS_EXACT2(f30.f64, lfsw_2, f0.f64, lfsw_3);`: nobody saw that
f30 and f0 are new there, and i1113b compared the f0 of an earlier load with zero (banjo's sub_82958880: a wrong branch; 28 December 2026).

So what a macro or a function does with a register it is handed stands in a table here, whatever it stands behind:

  WRITES  name -> the arguments it may write (a register as a whole, or a view of one: `f0.f64`)
  READS   the names that only read what they are handed
  any other name may write every register it is handed, and unnamed() names it: tools/codegen_batch9.py takes a rule back that writes a line with one

A new macro that is handed a register needs its name here. false_names(text) holds the table against the macros' own text (`#define`s): codegen_batch9.py
asks it for every macro that a rule adds to renut_pch.h, tools/tests/line_reader_test.py for the SDK's.
"""
import functools
import os
import re
import sys

# ---- registers
REGT = r'(?:l_|ll_|t_)?(?:r\d+|f\d+|v\d+|cr\d|ctr|xer|fb\d+)|temp|vTemp|ea|reserved|rex_mv\d+|rex_dp\d+|rex_keep_\d+|rraw_\w+|mlw_\d+|mlk_\d+'
REG = re.compile(r'(?<![\w.])(%s)(?![\w(])' % REGT)
WFULL = re.compile(r'(?<![\w.])(%s)\.(?:u64|s64|f64) = ' % REGT)
WPART = re.compile(r'(?<![\w.])(%s)(?:\.\w+(?:\[\d+\])?)? (?:[-+|&^]|<<|>>)?= ' % REGT)
WVEC = re.compile(r'\bsimde_mm_store_(?:si128|ps)\(\s*(?:\(simde__m128i\*\))?(%s)\.\w+, ' % REGT)
WCMP = re.compile(r'(?<![\w.])(%s)\.(?:compare(?:<\w+>)?|setFromMask)\(' % REGT)
WCMP2 = re.compile(r"\b(?:CompareAnyMode|REX_COMPARE_SINGLES)\((%s), " % REGT)
INC = re.compile(r'(?:--|\+\+)(%s)\.\w+' % REGT)
_MEMBER = re.compile(r'\bf_\w+\(ctx, base, s, ')
_WHOLE = re.compile(r'\bREX_(?:LOOP_IN|LOOP_OUT|LOOP_LOCAL|INTERLOCKED_\w+|SKIP_\w+|STACK_FWD\w*|DEAD_\w+|SFWD_\w+|SLLV\w+|VUPK\w+)\(([^;]*)\);')
_ADDRESS_OF = re.compile(r'&(%s)\b' % REGT)


def strip_cmt(l):
    k = l.find('  // ')
    return l if k < 0 else l[:k]


# ---- names
WRITES = {
    'REX_LFS_EXACT2': (0, 2), 'REX_LFS_EXACT3': (0, 2, 4),
    'REX_FNEG': (0,), 'REX_FABS': (0,), 'REX_FNABS': (0,), 'REX_LR_READ': (0,),
    'REX_COMPARE_FLOATS': (0,), 'REX_COMPARE_SINGLES': (0,), 'REX_CMP_SINGLE_ZERO': (0,), 'REX_CMP_ZERO_SINGLE': (0,),
    'CompareAnyMode': (0,), 'CompareSlow': (0,),
    'REX_TEXT_COMPARE': (0, 1, 2, 3), 'REX_SKIP_COPY': (0, 1, 2), 'REX_SKIP_MEMCMP': (0, 1, 2, 3, 4), 'REX_SKIP_STRCMP': (0, 1, 2), 'REX_SKIP_STRCPY': (0, 1),
    'REX_SKIP_STRLEN': (0,), 'REX_SKIP_STORE_': (0, 1),
    'REX_INTERLOCKED_ADD': (0, 1, 2), 'REX_INTERLOCKED_SET': (0, 1),
    'REX_COUNT_IS': (0, 1), 'REX_ROW_IS': (0, 1, 2), 'REX_ROW_16': (0, 1), 'REX_FRONT_ROW2': (0,), 'REX_FRONT_ROW4': (0,),
    'REX_LOOP_IN': (0,), 'REX_LOOP_OUT': (1,), 'REX_LOOP_LOCAL': (1,), 'REX_LEAF_LOCAL': (1,),
    'REX_STACK_FWD4': (0,), 'REX_STACK_FWD4W': (0,), 'REX_STACK_PUT4': (0,), 'REX_STACK_SET4': (0,), 'REX_STACK_COPY4': (0,),
    'REX_VUPKD3D_COLOR': (0,), 'REX_VUPKD3D_SHORT2': (0, 1),
}
# name -> the argument that is the NAME of a context register it writes (`r5` stands for ctx.r5)
NAMES = {'REX_HAND_PAIR': 0, 'REX_DEAD_DEF': 0, 'REX_DEAD_REC': 0, 'REX_LEAF_DEAD_R': 1, 'REX_LEAF_DEAD_F': 1, 'REX_LEAF_STORE': 1}
# (REX_ONE_FORM is an empty asm that says it changes a register, so that GCC forgets what it knows of it: the value stays, so it only reads)
READS = re.compile(
    r'(?:if|switch|while|for|return|goto|asm|__asm__|__asm|volatile|__volatile__|sizeof|defined|decltype|alignof|compare|setFromMask|Note|Hit|Open|Stopped|Native'
    r'|BANJO_HOT_(?:STORE|LOAD|CARD)\w*|REX_ONE_FORM|REX_COUNT_(?:DOWN2|LOOK|OUTSIDE|TOUCHED)|REX_ROW_[18]|REX_WORDS?_(?:APART|OUTSIDE)|REX_FRONT(?:2|4|_FITS|_OF[24]|_ROW_FITS)'
    r'|REX_(?:ADDR|AT_B|BASE_B|RAW_ADDR|KA|BSWAP|BULK_FILL|CALL_FWD|CALL_INDIRECT|TRUSTED_CALL|PROMOTED|CARD|CNTLZ|CHAIN_STORE|DCBZ|DP_|LANE|MAT_ROW|MM_|PERM|PF_'
    r'|PREFETCH|R1|RQ|SD|SFWD|SILENT|CHANGED|SL4|SINGLE_AS_STORED|STACK_(?:LANE|WORD|RANGE|VEC|ADDR)|STRAIGHT|ST[LR]?V|STORE|LOADV?_|LOW_|LR_WRITE|LFS_FOR|VALUE_LOAD|VEC3|VS[LR]'
    r'|VM[AI]|VMADD|VNMSUB|VREFP|VRSQRTE|VCF|VCT|SHUFFLE_TABLE|TABLE_INDEX|RO_|ONE_SUM|GUEST_CAS|INTERLOCKED_SOON|AT_MOST|F(?:ADDS|SUBS|MULS|DIVS|SQRTS|N?MADDS|N?MSUBS|SEL|CTI|NEG_FUSED|MR_VALUE|RSP)'
    r'|LIKELY|UNLIKELY|PICK|Q16|SHUF_|BLEND2|VPERM|SP_LOAD|LVSL_INDEX|LVSR_INDEX|DEAD_SAVE|DEAD_LR_SAVE|SL2_|SP_STORE|U32Z|WORD_AS_|ALL_GE_ZERO|EXT_RAW|V3_WORD_|SRAV16_M|SWAP_TABLE|AT_I_|COPY_|IS_ZERO_VEC_|DECLINED|PLACES_APART|FRAME_ARG|FCTI|SLLV|SIGN|HALF|HAND_HALF|LOAD_HAND_PAIR|MEMO|SSASR|CAST_SITE|SPLAT|F32X|SINGLES)\w*'
    r'|Rex(?!Call|Site|Target|Memcpy|Memset|Kept|Keep)[A-Z]\w*'
    r'|__builtin_\w+|simde_\w+|v[a-z]\w*_[a-z]\d+\w*|v[a-z]+q?_\w+|(?:static|reinterpret|const)_cast|bit_cast|fma|sqrt|fabs|floor|abs|min|max|float|double|bool|int|u?int\d+_t|[us]\d+|__u?int128(?:_t)?'
    r'|divd?u?|divwu?|fctiwz?|fctidz?|SingleToDouble\w*|DoubleToSingle\w*|RoundToSingle\w*|GeZeroAnyMode|QuietSingleBits|(?:Add|Sub|Mul|Div)Single\w*|V(?:Max|Min)Fp|Pack\w+'
    r'|Check|RightBytesMask|rex_(?:raw_[bdhw]|swap16|addr_reg|f32x4_of_words|card_span|pf_(?:one|lines(?:_d)?|list|peek_[hlq]|run_post)|(?:slot|target)_(?:place|word))_|Straight|OutOfLineShuffle\w*|Load\w*|Lvsl\w*|Lvsr\w*|vrlimi\w*)$')
_NAME = re.compile(r'(?<![\w])([A-Za-z_]\w*)(?:<[^;(){}]{0,80}?>)?\(')
_KIND = {}
_PLACE = r'(?:ctx\.)?(?:%s)' % REGT
_HANDED = re.compile(r'\s*&?\(?((?:ctx\.)?(?:%s))\)?(?:\.\w+(?:\[\d+\])?)?\s*$' % REGT)
_ANY = re.compile(r'(?<![\w.])((?:ctx\.)?(?:%s))(?![\w(])' % REGT)
_ASM_OUT = re.compile(r'"([=+])&?\w+"\s?\(\(?((?:ctx\.)?(?:%s))\b' % REGT)


def _kind(n):
    k = _KIND.get(n)
    if k is None:
        k = _KIND[n] = 'w' if n in WRITES else 'n' if n in NAMES else 'f' if n.startswith('f_') else '' if READS.match(n) else '?'
    return k


def _arguments(t, i):
    """the arguments of the call whose bracket ends at i - 1"""
    d, a, out, n = 1, i, [], len(t)
    while i < n and d:
        c = t[i]
        if c in '([{':
            d += 1
        elif c in ')]}':
            d -= 1
        elif c == ',' and d == 1:
            out.append(t[a:i])
            a = i + 1
        i += 1
    out.append(t[a:i - 1] if not d else t[a:])
    return out


@functools.lru_cache(1 << 17)
def handed(t):
    """(the registers that a macro, a function or an asm statement anywhere in the text t may write, `ctx.f1` for the context's own; the names of those that
    nobody knows and that are handed one)"""
    out, odd = set(), set()
    for m in _NAME.finditer(t):
        k = _kind(m.group(1))
        if not k:
            continue
        a = _arguments(t, m.end())
        if k == 'w':
            a = [a[i] for i in WRITES[m.group(1)] if i < len(a)]
        elif k == 'n':
            x = a[NAMES[m.group(1)]].strip() if len(a) > NAMES[m.group(1)] else ''
            out.add('ctx.' + x)
            if m.group(1) == 'REX_HAND_PAIR':
                out.add('ctx.%s%d' % (x[:1], int(x[1:]) + 1))
            elif m.group(1) == 'REX_DEAD_REC':
                out.add('cr0')
            continue
        elif k == 'f':  # a member takes the registers that stand there whole by reference
            a = [x for x in a if '.' not in x.replace('ctx.', '')]
        elif k == '?':
            x = {q for y in a for q in _ANY.findall(y)}
            if x:
                out |= x
                odd.add(m.group(1))
            continue
        out |= {q.group(1) for q in map(_HANDED.match, a) if q}
    if '"' in t:
        for m in _ASM_OUT.finditer(t):
            if m.group(1) == '=' or not re.search(r'asm(?:__)?\s*(?:__volatile__|volatile)?\s*\(\s*""', t[:m.start()]):
                out.add(m.group(2))
    return frozenset(out), frozenset(odd)


def rw_line(l):
    """(read registers, fully written registers, all written registers) of one line"""
    t = strip_cmt(l)
    allr = REG.findall(t)
    full, part, c = set(), set(), {}
    for r in allr:
        c[r] = c.get(r, 0) + 1
    for m in WFULL.finditer(t):
        full.add(m.group(1))
        c[m.group(1)] -= 1
    for m in WPART.finditer(t):
        if not WFULL.match(t, m.start()):
            part.add(m.group(1))
    for x in (WVEC, WCMP, WCMP2):
        for m in x.finditer(t):
            full.add(m.group(1))
            c[m.group(1)] -= 1
    for m in INC.finditer(t):
        part.add(m.group(1))
    for m in _WHOLE.finditer(t):
        part.update(REG.findall(m.group(1)))
    for m in _MEMBER.finditer(t):
        for x in _arguments(t, m.end()):
            part.update(REG.findall(x))
    u = t.strip()
    if re.match(r'(?:rex::ppc::|::)?[A-Z]\w+\(', u) and not re.match(r'(?:rex::ppc::CompareAnyMode|REX_COMPARE_SINGLES)\((?:l_)?cr|BANJO_HOT_STORE\w*\([^;]*\);$|REX_(?:CARD|PF|PREFETCH|LR_|MM_STORE|DCBZ|STV)\w*\(', u):
        part.update(REG.findall(u))
    part.update(_ADDRESS_OF.findall(t))
    if allr and '(' in t:
        part.update(r for r in handed(t)[0] if r not in full and r[:4] != 'ctx.')
    reads = {r for r, k in c.items() if k > 0}
    if u.startswith('if ') or u.startswith('if(') or u.startswith('} else') or ' else ' in u:
        # writes under a condition are not full ones
        part |= full
        reads |= full
        full = set()
    return reads, full - part, full | part


# ---- the registers of a body that are the context's own
# i506d gives a register that a copy mostly hands on no local: `PPCVRegister& l_v127 = ctx.v127;`, and its hand-overs (`ctx.v127 = l_v127;` in front of a call, `l_v127 = ctx.v127;`
# behind it) go. A call then reads and writes it, and a return hands it back, without a word in the text. i1730c took a value for unused that way and turned the lanes of the v127 that a
# function gives back to its caller (Table Tennis, sub_82282328; 28 December 2026). So the walk over a file's bodies says which body is in hand, and rw_here() adds what the text leaves out.
CALLS = re.compile(r'\b(?:ctx|REX_CTX_NAME), base\b|\bREX_CALL_\w+\(|\bREX_DECLINED\(|\bRexCall\w*\(|\brex_target_function_|\b__imp__\w+\(')
_OWN = re.compile(r'\bPPC\w+ ?& ?(?:__restrict )?(\w+) = ')
_TO_MEMBER = re.compile(r'\b(f_\w+)\(ctx, base, s(?=[,)])')
_BACK = re.compile(r'(?<!\w)return;')
_LEAVES = re.compile(r'\bif \(s\.(?:Stopped|Open)\(\)\) return;')
_GIVEN = re.compile(r'\bctx\.(\w+) = l_\1;')


def context_own(lines, found):
    """[the registers that are, or may be, the context's own] for each body (first line, line of the closing brace, name, parameters): its references, and the parameters for which some call in
    the file lends such a register or the context's field itself (every reference, if a call of the body is not understood)"""
    names, own = {}, []
    for a, b, name, par in found:
        q = [re.search(r'(\w+)\s*$', x) for x in _arguments(par + ')', 0)][3:]
        names.setdefault(name, []).append([m.group(1) if m and '&' in x else None for m, x in zip(q, _arguments(par + ')', 0)[3:])])
        own.append({m.group(1) for l in lines[a:b] if '& ' in l for m in _OWN.finditer(strip_cmt(l))})
    calls = []
    for k, (a, b, name, par) in enumerate(found):
        for l in lines[a:b]:
            if ', base, s' in l and not l.lstrip().startswith('//'):
                t = strip_cmt(l)
                calls += [(k, m.group(1), [x.strip() for x in _arguments(t, m.end())[1:]]) for m in _TO_MEMBER.finditer(t) if m.group(1) in names]
    at = {}
    for k, f in enumerate(found):
        at.setdefault(f[2], []).append(k)
    more = True
    while more:
        more = False
        for k, g, args in calls:
            for j, p in zip(at[g], names[g]):
                x = {y for y in p if y} if len(p) != len(args) else {y for y, z in zip(p, args) if y and (z in own[k] or 'ctx.' in z)}
                if not x <= own[j]:
                    own[j] |= x
                    more = True
    return [frozenset(x) for x in own]


class Bodies(list):
    """the bodies of a file as a rule walks over them: while one is in hand, own() names its registers that are the context's own"""

    here = None

    def __init__(self, found, lines):
        super().__init__(found)
        self.lines, self.sets = list(lines), None

    def walk(self, order):
        """the bodies by their numbers, each in hand while the loop works on it"""
        old = Bodies.here
        try:
            for k in order:
                Bodies.here = (self, k)
                yield self[k]
        finally:
            Bodies.here = old

    def hold(self, some):
        """each of `some` (tuples that begin with the first line of a body), that body in hand while the loop works on it"""
        at = {self[k][0]: k for k in range(len(self))}
        for x in some:
            for _ in self.walk([at[x[0]]]):
                yield x

    def __iter__(self):
        return self.walk(range(len(self)))

    def __reversed__(self):
        return self.walk(range(len(self) - 1, -1, -1))

    def own_of(self, k):
        if self.sets is None:
            self.sets = context_own(self.lines, [self[i] for i in range(len(self))])
        return self.sets[k]


def own():
    """the registers of the body in hand that are the context's own; outside of a walk nobody can say, and "none" would be the old fault again: an error (rw_line() is the plain reading of a line)"""
    if Bodies.here is None:
        f, who = sys._getframe(1), []
        while f and len(who) < 4:
            if f.f_code.co_filename != __file__:
                who.append('%s:%d %s' % (os.path.basename(f.f_code.co_filename), f.f_lineno, f.f_code.co_name))
            f = f.f_back
        raise LookupError('no body is in hand (%s): walk over bodies() itself, not over a list of it' % ' < '.join(who))
    return Bodies.here[0].own_of(Bodies.here[1])


_FIELD = re.compile(r'\bctx\.(\w+)')


def _own_name(y):
    """the context's name of a register: l_r4 -> r4"""
    return re.sub(r'^[a-z]+_', '', y)


@functools.lru_cache(maxsize=256)
def _names(s):
    n = {}
    for y in s:
        n.setdefault(_own_name(y), []).append(y)
    return n


def with_own(l, r, f, w):
    """what a line reads, writes for certain and may write, with what a call or a return in it does to the registers that are the context's own"""
    if Bodies.here is None:
        own()  # (raises, whatever the line holds)
    if 'ctx' not in l and 'REX' not in l and 'return' not in l and '__imp__' not in l and 'rex_target_function_' not in l:
        return r, f, w
    s = own()
    if not s:
        return r, f, w
    t = strip_cmt(l)
    if CALLS.search(t):
        return r | s, f - s, w | s
    if 'return;' in t and _BACK.search(_LEAVES.sub('', t)):
        r = r | s
    n, c, h = _names(s), set(), set()
    if 'ctx.' in t:
        c = {y for m in _FIELD.finditer(t) for y in n.get(m.group(1), ())}
    if '(' in t:
        h = {y for z in handed(t)[0] if z[:4] == 'ctx.' for y in n.get(z[4:], ())}
    if c or h:  # the context's field by its own name; a hand-over (`ctx.r4 = l_r4;`) reads the register and changes none
        k = set(_FIELD.findall(_GIVEN.sub('', t)))
        c2 = {y for y in c if y[:2] != 'l_' or _own_name(y) in k}
        return r | c | h, f - c2 - h, w | c2 | h
    return r, f, w


def rw_here(l):
    """rw_line(l) in the body in hand"""
    return with_own(l, *rw_line(l))


# ---- statements (the rules of agents P and W)
_MEN = re.compile(r'\b(ctx\.|l_)(\w+)')
_XFER = re.compile(r'^(?:ctx\.(\w+) = l_(\w+)|(?:PPC\w+ )?l_(\w+) = ctx\.(\w+));$')
_LHS = re.compile(r'^(?:PPC\w+ )?l_(\w+)(?:\.(\w+))? = (?!=)')
_VST = re.compile(r'^(?:/\*raw\*/ )?simde_mm_store\w*\(\((?:simde__m128i\*|float\*)\)l_(\w+)\.\w+,|^simde_mm_store\w*\(l_(\w+)\.\w+,')
_CMP = re.compile(r'^l_(cr\d)\.compare(?:<\w+>)?\(')
_CALL = re.compile(r'(?<![\w:])(f_sub_[0-9A-F]{8}|f_\w+)\(ctx, base, s((?:, \w+(?:\.\w+)?)*)\)|::banjo::hand::n_(\w+)::Native\(ctx, base, s\)|(REX_TINY\((\w+)\))\(ctx, base\)|(REX_CALL_INDIRECT\w*)\(|(?<![\w])(__imp__\w+|sub_[0-9A-F]{8}|\w+)\((?:\*?ctx|REX_CTX_NAME), base\)')
_ANYCTX = re.compile(r'[(,]\s*[*&]?ctx\s*[,)]')
_RO = re.compile(r'^(?:REX_STACK_RANGE\((\w+)\);|REX_AT_MOST\((\w+), \d+\);|REX_LOOP_LOCAL\(\w+, \w+, (\w+)\);|REX_LOOP_IN\(\w+, (\w+)\);|const auto s_\w+ = (\w+);)$')
_OUT = re.compile(r'^(?:REX_LOOP_OUT\(\w+, (\w+)\)|REX_F(?:NEG|ABS|NABS)\((\w+), (\w+)\));$')
FULL = {'u64', 's64', 'f64'}



class Eff:
    """what one statement does: call (kind, name, references), ld / st (the register of a plain read or write of the context), cw / cr the context's registers
    written / read, rd / wr / wp the locals read / written whole / in part"""
    __slots__ = ('ld', 'st', 'cw', 'cr', 'call', 'rd', 'wr', 'wp')

    def __init__(self):
        self.ld = self.st = self.call = None
        self.cw = self.cr = self.rd = self.wr = self.wp = ()


_cache = {}


def effect(t):
    e = _cache.get(t)
    if e is None:
        e = _cache[t] = _effect(t)
    return e


def _effect(t):
    e = Eff()
    if 'ctx' not in t and 'l_' not in t and 'REX_CALL_INDIRECT' not in t and 'REX_LR_' not in t and 'REX_HAND_PAIR' not in t:
        return e
    m = _RO.match(t)
    if m:
        e.rd = frozenset(x[2:] for x in m.groups() if x and x.startswith('l_'))
        return e
    m = _OUT.match(t)
    if m:
        a, b = (m.group(1), None) if m.group(1) else (m.group(2), m.group(3))
        if a.startswith('l_'):
            e.wr = frozenset((a[2:],))
        if b and b.startswith('l_'):
            e.rd = frozenset((b[2:],))
        return e
    m = _XFER.match(t)
    if m:
        if m.group(1) and m.group(1) == m.group(2):
            e.st = m.group(1)
            return e
        if m.group(3) and m.group(3) == m.group(4):
            e.ld = m.group(3)
            return e
    cw, cr, rd, wr, wp = set(), set(), set(), set(), set()
    if 'REX_LR_READ' in t:
        cr.add('lr')
    if 'REX_LR_WRITE(' in t:
        cw.add('lr')
    c = _CALL.search(t)
    if c:
        if c.group(1):
            e.call = ('m', c.group(1)[2:], tuple(x.strip() for x in c.group(2).split(',')[1:]))
        elif c.group(3):
            e.call = ('n', c.group(3), ())
        elif c.group(4):
            e.call = ('t', c.group(5), ())
        elif c.group(6):
            e.call = ('i', c.group(6), ())
        else:
            e.call = ('r', c.group(7), ())
    elif _ANYCTX.search(t):
        e.call = ('?', t[:60], ())
    k = _LHS.match(t)
    end = 0
    if k:
        x, fld = k.group(1), k.group(2)
        if fld is None or fld in FULL:
            wr.add(x)
        else:
            wp.add(x)
        end = k.end()
    else:
        k = _VST.match(t)
        if k:
            wr.add(k.group(1) or k.group(2))
            end = k.end()
        else:
            k = _CMP.match(t)
            if k:
                wr.add(k.group(1))
                end = k.end()
    for m in _MEN.finditer(t, end):
        x = m.group(2)
        q = t[m.end():m.end() + 12]
        a = re.match(r'(\.\w+)?(\[\d+\])?\s*(=(?!=)|[-+|&^*]=|<<=|>>=|\+\+|--)?', q)
        amp = t[:m.start()].rstrip()[-1:] in ('&',) and t[:m.start()].rstrip()[-2:] not in ('&&',) and not re.search(r'[\w)] & $', t[:m.start()])
        if m.group(1) == 'ctx.':
            if x in ('fpscr', 'trail'):
                continue
            if a.group(3) or amp:
                cw.add(x)
            elif not a.group(1) and x != 'lr' and not re.match(r'\s*[;)]', q):
                cw.add(x)
            cr.add(x)
            continue
        if a.group(3):
            wp.add(x)
            rd.add(x)
        elif a.group(1) is None or amp:  # a whole register handed to something
            wp.add(x)
            rd.add(x)
        elif re.match(r'\.(compare|set|setFrom)', q):
            wp.add(x)
            rd.add(x)
        else:
            if x[0] == 'v' and re.search(r'simde_mm_store\w*\((?:\([^()]*\))?$', t[:m.start()]):
                wp.add(x)
            rd.add(x)
    dead = t.startswith('REX_DEAD_')
    for r in handed(t)[0]:  # a view of a register that a macro writes
        if r[:4] == 'ctx.':
            if not dead:  # (REX_DEAD_DEF(r4, ..): nobody reads that r4 again; only a build that checks this writes the context's field, a poison)
                cw.add(r[4:])
        elif r[:2] == 'l_' and r[2:] not in wr:
            wp.add(r[2:])
            rd.add(r[2:])
    if e.call and e.call[0] == 'm':  # the references of a member are its business (summaries)
        for r in e.call[2]:
            if r.startswith('l_'):
                wp.discard(r[2:])
                rd.discard(r[2:])
    e.cw, e.cr, e.rd, e.wr, e.wp = map(frozenset, (cw, cr, rd, wr, wp))
    return e


def context_written(line):
    """the context's registers (`r4`) that a macro on this line writes without the text saying ctx.r4"""
    return {r[4:] for r in handed(strip_cmt(line))[0] if r[:4] == 'ctx.'}


def unnamed(line):
    """the names on this line that are handed a register and that stand in no table here"""
    return handed(strip_cmt(line).strip())[1]


# ---- the table held against the macros' own text
_NOT_REGISTERS = re.compile(r'REX_(?:LOOP_LOCAL|CALL_INDIRECT_\w+|PROMOTED_CALL|DECLINED|PF_\w+|PERM_CLOSE_|LOAD_HAND_PAIR|CTX_CHECK|DIET_FP_BARRIER|FPU_CENSUS_CLEAN|SITE_MISS_)$')  # (these write a variable of their own kind; LOOP_LOCAL's is a copy or a second name, PROMOTED_CALL's and DECLINED's a function, CALL_INDIRECT_FUNC_AT's the site's slot)
_VIEW = r'(?:\.\w+(?:\[[^\]]*\])?)?'
_WRITE = (r'(?<![\w.#])%s' + _VIEW + r'\s*(?:[-+*|&^]|<<|>>)?=(?!=)', r'(?<!\w)\(%s\)' + _VIEW + r'\s*(?:[-+*|&^]|<<|>>)?=(?!=)', r'(?<![\w.])\(?%s\)?\.(?:compare|setFrom)',
          r'(?:\+\+|--)\(?%s\b', r'"[+=]&?\w+"\s*\(\(?%s\b', r'\b(?:simde_mm_store\w*|vst1\w*)\(\s*(?:\([^()]*\)\s*)?\(?%s\)?\.\w+\s*,', r'(?<![\w)&])\s*&\s*\(?%s\b')


def written_arguments(text):
    """{name: {arguments}} of the macros and functions in this C++ text that may write an argument, by their text (a macro may ask another one)"""
    s = re.sub(r'\\\n', ' ', re.sub(r'//[^\n]*', '', text.replace('\r', '')))
    s = re.sub(r'/\*.*?\*/', ' ', s, flags=re.S)
    s = re.sub(r'asm(?:__)?\s*\(\s*""\s*:[^;]*;?', ' ', s)  # (an empty asm keeps the value)
    macros, found = {}, {}
    for m in re.finditer(r'^[ \t]*#[ \t]*define[ \t]+(\w+)\(([^)]*)\)(.*)$', s, re.M):
        macros.setdefault(m.group(1), []).append(([p.strip() for p in m.group(2).split(',')], m.group(3)))
    for m in re.finditer(r'\b(\w+)\(([^(){};]*)\)[^;{}()\n]*\{', s):
        for i, p in enumerate(m.group(2).split(',')):
            if re.search(r'\b(?:PPC\w*Register|CR|T|auto|[us]\d+|u?int\d+_t|f32|f64|float|double|simde__m128i?|\w+x\d+_t)\s*&\s*(?:__restrict\s+)?\w+$', p.strip()) and not re.search(r'\bconst\b', p):
                found.setdefault(m.group(1), set()).add(i)
    again = True
    while again:
        again = False
        for n, texts in macros.items():
            for names, body in texts:
                for i, p in enumerate(names):
                    if not p or p == '...' or i in found.get(n, ()):
                        continue
                    q = re.escape(p)
                    w = any(re.search(x % q, body) for x in _WRITE)
                    for m in () if w else _NAME.finditer(body):
                        a = _arguments(body, m.end())
                        k = m.group(1)
                        w = w or any(j < len(a) and re.fullmatch(r'\s*\(?%s\)?(?:\.\w+)?\s*' % q, a[j]) for j in set(WRITES.get(k, ())) | found.get(k, set()))
                    if w:
                        found.setdefault(n, set()).add(i)
                        again = True
    return found


def false_names(text):
    """{name: arguments} of the macros and functions in this C++ text that write an argument though the table says that they do not"""
    out = {}
    for n, v in written_arguments(text).items():
        v = v - set(WRITES.get(n, ()))
        if v and _kind(n) in ('w', '') and not _NOT_REGISTERS.match(n):
            out[n] = sorted(v)
    return out
