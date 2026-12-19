#!/usr/bin/env python3
"""renut-ultimate (2026-12-13, game-code batch 3): the integer registers of a generated function (or a machine copy's
running body) as symbols: at each statement, which registers hold the same unknown value plus which constants. A library
for the late passes (tools/vec_unaligned_loads.py; `python tools/tests/guest_values_test.py` tests it).

A value is (root, constant): root None for a plain constant, else the place that made it: (line, register), "what the
latest run of that line gave". Two registers with one root always differ by exactly the difference of their constants,
modulo 2^32, whatever path and however many loop turns led there. Where paths join, a register keeps its value if every
path brings the same one and is named anew otherwise (static single assignment, worked out to a fixed point over the labels
and gotos). A name cannot survive to the next run of its own line and mean an older result: the way round passes a label
where the function's first way to that line joins, on which the line had not run, so the register is named anew there.

What a statement does is read off its text, always towards knowing less:
  r10.s64 = r31.s64 + 576;   r9.s64 = 16;   ea = -8 + l_r1.u32;   temp.u32 = r11.u32 + r22.u32;     followed
  a register assigned, stepped, named whole (REX_LOOP_IN(ll_r10, l_r10)) or by its address         written
  r10.u32 as an operand of a known load, store, comparison or conversion                           read
  r10.u32 handed to anything else                                                                  may have been written
  two names of one register (REX_LOOP_LOCAL, REX_LEAF_LOCAL, REX_R1_LOCAL: references or copies)   a write of one is one of both
  a call that is given ctx, or a macro of unknown meaning                                            wrote every ctx.*
  a statement under an if, an else, an #if or in an inner block                                      may or may not have run
Functions with loops of C++ (for, while, do) inside or an unbalanced text are refused (None).
"""
import re

G = r'(?:(?:ctx\.|l_|ll_|m_|t_)?r\d+|r1l|(?:ctx\.)?temp|ea)'
V = r'(?:ctx\.|l_|ll_|m_|t_)?v\d+'
W = r'^(%s)(?:\.[su](?:32|64))? = ' % G
R = r'(%s)\.[su](?:32|64)' % G
MOVES = [(re.compile(W + p + r';(?:\s*//.*)?$'), f) for p, f in [
    (r'(-?\d+)', lambda m, at: (None, int(m.group(2)) & 0xFFFFFFFF)),
    (r'(%s)(?:\.[su](?:32|64))?' % G, lambda m, at: at(m.group(2))),
    (R + r' \+ (-?\d+)', lambda m, at: plus(at(m.group(2)), (None, int(m.group(3))))),
    (r'(-?\d+) \+ ' + R, lambda m, at: plus(at(m.group(3)), (None, int(m.group(2))))),
    (R + r' \+ ' + R, lambda m, at: plus(at(m.group(2)), at(m.group(3)))),
]]
REG = r'(?<![\w.:])(%s)(?![\w(])' % G
ASSIGNED = re.compile(REG + r'(?:\.\w+(?:\[[^\]]*\])?)? ?(?:(?:[-+|&^*/]|<<|>>)?=(?!=)|\+\+|--)')
STEPPED = re.compile(r'(?:\+\+|--|&) ?' + REG)
WHOLE = re.compile(REG + r'(?!\.\w)')
ANY = re.compile(REG + r'\.\w+')
BARE = re.compile(r'(?<![\w.])r(\d+)(?=[,)])')          # REX_LEAF_STORE(l_r3, r3): ctx.r3
ALIAS = re.compile(r'\b(?:REX_LOOP_LOCAL\(PPCRegister, (\w+), ([\w.]+)\)|REX_LEAF_LOCAL\(PPCRegister, (\w+), (\w+)\)|(REX_R1_LOCAL)\(\))')
CALLEE = re.compile(r'([A-Za-z_][\w:.]*)(?:<[^<>()]*>)?\(')
# What takes a register's value and cannot write it back.
PURE = re.compile(r'^(?:REX_(?:LOAD|STORE|RO_|RAW_ADDR|DEAD_SAVE|DEAD_LR_SAVE|CHAIN_STORE|CARD|STV|SD$|PREFETCH|PF_|BSWAP|SHUFFLE|SFWD|F[A-Z]|V[A-Z]|DP_|MAT_|'
                  r'PROMOTED_IS|LANE_U32|DCBZ|GUEST_CAS|NX_)|BANJO_HOT_STORE|s\.(?:Note|Stopped|Open|Hit)$|simde_|(?:ctx\.)?cr\d\.compare$|'
                  r'__builtin_|rex::ppc::|std::|::?banjo::hot::merged_loads::|(?:::)?banjo::hand::detail::Straight$|if$|return$|sizeof$|'
                  r'(?:u?int\d+_t|[su](?:8|16|32|64)|double|float|bool|int|static_cast|reinterpret_cast|bit_cast|short)$)')
LABEL = re.compile(r'^\s*([A-Za-z_]\w*)\s*:(?!:)\s*$')
GOTO = re.compile(r'\bgoto (\w+);')
LOOP = re.compile(r'^\s*(?:while|for|do)\b')
# Text after which every ctx.* may be another value: anything handed the context, and the call macros.
CTX = re.compile(r'\(ctx\b|, ctx\b|\bREX_CALL|\bREX_INL|\bREX_LEAF|\binl_|setjmp|longjmp|\bREX_FUNC_PROLOGUE')
COMMENT = re.compile(r'\s*//.*$')


def plus(a, b):
    if a is None or b is None or (a[0] is not None and b[0] is not None):
        return None
    return (a[0] if a[0] is not None else b[0], (a[1] + b[1]) & 0xFFFFFFFF)


class State(dict):
    """register -> value; a register not in it still has the value it had at self.ctx (ctx.*) or at the start."""
    __slots__ = ('start', 'ctx')

    def copy(self):
        s = State(self)
        s.start, s.ctx = self.start, self.ctx
        return s

    def at(self, r):
        v = self.get(r)
        return v if v is not None else ((self.ctx if r.startswith('ctx.') else self.start, r), 0)

    def put(self, r, v, x):
        """r = v at line x; v None: a value of its own."""
        self[r] = v if v is not None else ((x, r), 0)

    def clobber_ctx(self, x):
        for q in [q for q in self if q.startswith('ctx.')]:
            del self[q]
        self.ctx = x


def join(a, b, x):
    """The state where a and b meet, at label line x. Returns (state, changed against a)."""
    if a is None:
        return b.copy(), True
    out = a.copy()
    changed = False
    if a.ctx != b.ctx:
        if a.ctx != x:
            # a register that neither state names had its value at two places: at the label it is a new one
            out.ctx = x
            changed = True
    for r in set(a) | set(b) | ({'ctx.r%d' % k for k in range(32)} if a.ctx != b.ctx else set()):
        va, vb = a.at(r), b.at(r)
        if va != vb and va != ((x, r), 0):
            out[r] = ((x, r), 0)
            changed = True
        elif out.at(r) != va:
            out[r] = va
    return out, changed


def written(t):
    """The registers a statement may write, from its text."""
    out = set(ASSIGNED.findall(t)) | set(STEPPED.findall(t)) | set(WHOLE.findall(t)) - {'ea'}
    if 'ea' in t and re.search(r'&\s*ea\b', t):
        out.add('ea')
    if any(not PURE.match(n) for n in CALLEE.findall(t)):
        out |= set(ANY.findall(t))
        if re.search(r'\bea\b', t):
            out.add('ea')
    if 'REX_LEAF' in t or 'REX_DEAD_DEF' in t:
        out |= {'ctx.r' + n for n in BARE.findall(t)}
    if 'REX_R1_' in t:
        out |= {'r1l', 'ctx.r1'}
    return out


def step(s, x, l, maybe, aliases):
    """The state after the statement of line x (maybe: it may not have run): the registers it may have written."""
    t = COMMENT.sub('', l).strip()
    if not t or t in ('{', '}') or t.startswith('//'):
        return set()
    if not maybe and not t.startswith(('if ', 'if(', 'else')):
        for p, f in MOVES:
            m = p.match(t)
            if m:
                s.put(m.group(1), f(m, s.at), x)
                also = aliases.get(m.group(1), set())
                for r in also:
                    s.put(r, None, x)
                return {m.group(1)} | also
    regs = written(t)
    if CTX.search(t):
        regs |= {'ctx.r%d' % k for k in range(32)}
    for r in set(regs):
        regs |= aliases.get(r, set())
    for r in regs:
        s.put(r, None, x)
    if CTX.search(t):
        s.clobber_ctx(x)
    return regs


def run(lines, i, j, visit=None, label=None):
    """Follow lines[i:j] (the function's opening line first). visit(x, line, state, maybe) is called before every
    statement (closing braces and elses are none), in order, with the final states; label(x) at every label, between them. Returns False when the text is not one this reads."""
    at_label, where, aliases = {}, {}, {}
    for x in range(i + 1, j):
        if LOOP.match(lines[x]):
            return False
        for m in ALIAS.finditer(lines[x]):
            a, b = ('r1l', 'ctx.r1') if m.group(5) else (m.group(1), m.group(2)) if m.group(1) else (m.group(3), 'ctx.' + m.group(4))
            aliases.setdefault(a, set()).add(b)
            aliases.setdefault(b, set()).add(a)
        m = LABEL.match(lines[x])
        if m and m.group(1) != 'default':
            where[m.group(1)] = x

    def sweep(final):
        changed = False
        s = State()
        s.start = s.ctx = i
        inner = []          # an open block, #if or pending else: the registers written in it
        pending, last = None, set()
        for x in range(i + 1, j):
            l = lines[x]
            t = COMMENT.sub('', l).strip()
            if not t or t.startswith('//'):
                continue
            m = LABEL.match(l)
            if m and m.group(1) in where:
                if label and final:
                    label(x)
                old = at_label.get(m.group(1))
                if s is not None:
                    new, ch = join(old, s, x)
                    if ch:
                        at_label[m.group(1)] = new
                        changed = True
                    old = at_label[m.group(1)]
                s = old.copy() if old is not None else None
                inner, pending = [], None
                continue
            if s is None:       # not reached (yet)
                if t.endswith('{') and t.count('{') > t.count('}'):
                    inner.append(set())
                elif t == '}' and inner:
                    inner.pop()
                continue
            if t.startswith('#'):
                if t.startswith('#if'):
                    inner.append(set())
                elif inner:
                    regs = inner.pop()
                    for r in regs:
                        if pending is None:
                            s.put(r, None, x)
                    if pending is not None:
                        pending |= regs
                    if t.startswith('#endif'):
                        if inner:
                            inner[-1] |= regs
                    else:       # #else, #elif: the registers as the other part leaves them
                        inner.append(set(regs))
                continue
            if visit and final and not t.startswith(('}', 'else')):
                visit(x, l, s, bool(inner) or pending is not None)
            if t == 'else':
                pending = set(last)
                continue
            if t.startswith('}'):
                if not inner:
                    return None
                regs = inner.pop()
                for r in regs:
                    s.put(r, None, x)
                if inner:
                    inner[-1] |= regs
                if t.endswith('{'):
                    inner.append(set(regs))
                last = regs
                continue
            pending_was = pending
            last = step(s, x, l, pending is not None, aliases)
            if pending is not None:
                for r in pending | last:
                    s.put(r, None, x)
                last = pending | last
                pending = None
            if inner:
                inner[-1] |= last
            for g in GOTO.findall(t):
                if g not in where:
                    return None
                new, ch = join(at_label.get(g), s, where[g])
                if ch:
                    at_label[g] = new
                    changed = True
            if t.endswith('{') and t.count('{') > t.count('}'):
                inner.append(set())
            elif t.count('{') != t.count('}'):
                return None
            elif not inner and pending_was is None and not re.search(r'\bif \(', t) and re.match(
                    r'^(?:goto \w+;|return\b[^;]*;|\{[^{}]*\b(?:goto \w+;|return\b[^;]*;)\s*\})$', t):
                s = None
        return changed

    for _ in range(40):
        ch = sweep(False)
        if ch is None:
            return False
        if not ch:
            return True if visit is None else sweep(True) is not None
    return False
