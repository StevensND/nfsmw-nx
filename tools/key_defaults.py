"""What a C++ condition of the program is with every key at its default (port 1580; tools/tests/usual_way_test.py, dead_way_test.py).

    from key_defaults import Sources, UNKNOWN
    s = Sources()                       the sources, the keys' defaults (their definitions, then app/katamari_switch_defaults.toml)
    s.value('DeltasOn() && !g.x', text)  True, False, a number, or UNKNOWN; s.missing: the names it could not follow, s.used: the keys it read

A name is followed to what sets it (in 'text', the functions given; else wherever it is set from a key), a function to what it returns or
latches, host50's numbers to the default list of ideas left out. UNKNOWN goes through && and || as it should: false && UNKNOWN is false."""
import bisect
import glob
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


class Unknown:
    def __repr__(self):
        return 'UNKNOWN'

    def __bool__(self):
        raise ValueError('an unknown value has no truth')


UNKNOWN = Unknown()
VA, BYTES, SLOT = 0x40123400, 0x140123400, 21
# What is no key: its value in a run nobody measures or checks, on the Switch, for the drawing device.
KNOWN = {'Deko3D': 'Deko3D', 'true': True, 'false': False, 'g_banjo_store_cards': True, 'nullptr': 0, 'g_ab_off_plain': 0, 'g_ab_off': 0, 'ab': 0}
DRAWING = {'g_marks_failed': False, 'g_layout_mismatch': False, 'g_tags_narrow': False, 'c.guard_ready': True, 'device_va': VA, 'h.dev_va': VA,
           'sh.dev_va': VA, 'bytes': BYTES, 'sh.dev_bytes': BYTES, 'slot': SLOT, 'h.dev_slot': SLOT}
CASTS = ('bool', 'int', 'u8', 'u16', 'u32', 'u64', 'int8_t', 'uint8_t', 'uint32_t', 'uint64_t', 'i32', 'float', 'size_t')
LATCHES = ('EnhancementActive', 'UltLate', 'RENUT_DRAW_SWITCH_LOCAL', 'LatchedFlag', 'LatchedSwitch', 'DrawSwitchFill', 'DrawSwitchValue')  # (a slot, then a value or a function)
TOKEN = re.compile(r'\s*(0x[0-9A-Fa-f]+[uU]?|\d+(?:\.\d+)?[fuU]?|"[^"]*"|(?:::)?[A-Za-z_]\w*(?:(?:::|\.|->)[A-Za-z_]\w*)*|&&|\|\||[=!<>]=|<<|>>|[-+*/%()\[\]{}?:!~&|^<>,=])')
LEVELS = (('||',), ('&&',), ('|',), ('^',), ('&',), ('==', '!='), ('<', '>', '<=', '>='), ('<<', '>>'), ('+', '-'), ('*', '/', '%'))
DO = {'|': lambda a, b: int(a) | int(b), '^': lambda a, b: int(a) ^ int(b), '&': lambda a, b: int(a) & int(b), '==': lambda a, b: a == b,
      '!=': lambda a, b: a != b, '<': lambda a, b: a < b, '>': lambda a, b: a > b, '<=': lambda a, b: a <= b, '>=': lambda a, b: a >= b,
      '<<': lambda a, b: a << b, '>>': lambda a, b: a >> b, '+': lambda a, b: a + b, '-': lambda a, b: a - b, '*': lambda a, b: a * b,
      '/': lambda a, b: a // b, '%': lambda a, b: a % b}
NOT_NAMES = ('if', 'for', 'while', 'switch', 'catch', 'return', 'sizeof', 'alignas', 'decltype')


def strip(text):
    """without comments, every line in its place"""
    return re.sub(r'"(?:[^"\\\n]|\\.)*"|//[^\n]*|/\*.*?\*/', lambda m: m[0] if m[0][0] == '"' else '\n' * m[0].count('\n'), text, flags=re.S)


def closing(text, i):
    """i: at an opening bracket; the place after its closing one"""
    n = 0
    for m in re.compile(r'"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)+\'|[(){}\[\]]').finditer(text, i):
        c = m[0]
        if c in '({[':
            n += 1
        elif c in ')}]':
            n -= 1
            if not n:
                return m.end()
    raise ValueError('no closing bracket')


def upto(text, i):
    """from i to the ';' or ',' or closing bracket that ends an expression"""
    j = i
    while text[j] not in ';,)}':
        j = closing(text, j) if text[j] in '({[' else text.index('"', j + 1) + 1 if text[j] == '"' else j + 1
    return text[i:j]


def parts(e, op='&&'):
    """a && b && c, apart at the top"""
    out, last, i = [], 0, 0
    while i < len(e):
        if e[i] in '([{':
            i = closing(e, i)
        elif e.startswith(op, i):
            out.append(e[last:i])
            i = last = i + 2
        else:
            i += 1
    return [re.sub(r'\s+', ' ', x).strip() for x in out + [e[last:]]]


class Sources:
    def __init__(self, folders=('app/src/renut_engine',), swap=None, most=1 << 22):
        """swap: {file name, with as much of its path as tells it apart: another file read in its place}"""
        self.text, swap = {}, swap or {}
        for folder in folders:
            for p in sorted(glob.glob(ROOT + '/' + folder + '/**/*', recursive=True)):
                if p.endswith(('.cpp', '.h', '.inl')) and os.path.getsize(p) < most:
                    n = os.path.relpath(p, ROOT).replace('\\', '/')
                    p = next((swap[x] for x in swap if ('/' + n).endswith('/' + x)), p)
                    self.text[n] = strip(open(p, encoding='utf-8', errors='replace').read())
        self.starts, at = [], 0
        for n, t in self.text.items():
            self.starts.append((at, n))
            at += len(t) + 1
        self.all = '\n'.join(self.text.values())
        self.keys = {}  # (a key may be defined anywhere, a folder of its own or not)
        for folder in ('app/src', 'sdk/src'):
            for p in sorted(glob.glob(ROOT + '/' + folder + '/**/*.cpp', recursive=True)):
                n = os.path.relpath(p, ROOT).replace('\\', '/')
                t = self.text.get(n) or open(p, encoding='utf-8', errors='replace').read()
                if 'REXCVAR_DEFINE_' in t:
                    self.keys.update((m[1], m[2].strip()) for m in re.finditer(r'REXCVAR_DEFINE_\w+\(\s*(\w+),\s*("[^"]*"|[^,]+),', t))
        # (tabletennis-nx, 2026-12-28: a port's own file by its own name, <game>_switch_defaults.toml)
        toml = open(sorted(glob.glob(ROOT + '/app/*_switch_defaults.toml'))[0], encoding='utf-8').read()
        for m in re.finditer(r'^(\w+)\s*=\s*("[^"]*"|[^\s#]+)', toml, re.M):
            if m[1] in self.keys:
                self.keys[m[1]] = m[2]
        off = self.keys.get('ssasr_renut_host50_off', '""').strip('"')
        self.off = {int(x) for x in off.split(',') if x} if self.keys.get('ssasr_renut_host50', 'true') == 'true' else set(range(1000))
        self.functions, self.sets = {}, {}
        for m in re.finditer(r'\b([A-Za-z_]\w*)\([^;{}()]*\)(?: const| noexcept)*\s*\{', self.all):
            if m[1] not in NOT_NAMES:
                self.functions.setdefault(m[1], []).append(m.end() - 1)
        for m in re.finditer(r'\b([A-Za-z_]\w*)(?:\s*=(?!=)\s*|\.store\(|\.compare_exchange_strong\(\w+,\s*)', self.all):
            self.sets.setdefault(m[1], []).append((m.start(), m.end()))
        self.bits = {m[1]: m.span() for m in re.finditer(r'\bbit\((k\w+),', self.all)}
        # (an item of a table of switches by its key: X(kItem, key, ..) and on[kItem] = REXCVAR_GET(key))
        self.items = {m[1]: m[2] for m in re.finditer(r'\bX\((k\w+),\s*(\w+),', self.all) if m[2] in self.keys}
        self.items.update((m[1], m[2]) for m in re.finditer(r'\.on\[(k\w+)\] = REXCVAR_GET\((\w+)\)', self.all))
        self.set_answers = {}
        # (the lines at a file's left edge that open a function, with where it begins, and those that close one: 0)
        self.heads = []
        for m in re.finditer(r'^(?:(\}|namespace\b)|[^\s#}][^\n]*\([^\n]*\{[ \t]*$)', self.all, re.M):
            self.heads.append((m.start(), 0 if m[1] else m.end()))
        self.answers, self.missing, self.used = {}, [], set()
        self.known = dict(KNOWN)
        self.calls = {'IsDeko3D': True, 'ActiveBackend': 'Deko3D', 'CensusOn': False, 'ActiveNow': True, 'Active': True, 'H30AbOff': False, 'DrawDataAbOff': False,
                      'DrawLogFrameLocked': False}  # (the A/B halves' off tests; the draw log's frames, whose key is a time, 0)

    def file_of(self, at):
        return self.starts[bisect.bisect_right(self.starts, (at, '\uffff')) - 1]

    def body(self, name, start):
        """the function whose definition in that file starts so: from its brace to the line that closes it"""
        t = self.text[name]
        at = t.index(start)
        return t[t.index('{', at + len(start.rstrip('{'))) + 1:t.index('\n}', at)]

    def around(self, at):
        """the function a place is in: its text; '' at file level"""
        i = bisect.bisect_right(self.heads, (at,)) - 1
        if i >= 0 and self.heads[i][1]:
            return self.all[self.heads[i][1]:self.all.index('\n}', at)]
        return ''

    def key(self, name):
        if name not in self.keys:
            self.missing.append('the key ' + name)
            return UNKNOWN
        self.used.add(name)
        v = self.keys[name]
        try:
            return v == 'true' if v in ('true', 'false') else v.strip('"') if v[:1] == '"' else float(v) if '.' in v else int(v, 0)
        except ValueError:
            self.missing.append('the key ' + name)
            return UNKNOWN

    def value(self, e, where='', constants=False):
        """'constants': of what 'where' (the function around) sets, its constants alone; no field of anything"""
        self.missing, self.used = [], set()
        try:
            return Value(self, e, where, 0, constants).v
        except (ValueError, IndexError, TypeError, KeyError, ZeroDivisionError) as x:
            self.missing.append('%s: %s' % (type(x).__name__, x))
            return UNKNOWN


class Value:
    def __init__(self, src, e, where, depth, constants=False):
        if depth > 25:
            raise ValueError('too deep: ' + e[:60])
        self.src, self.e, self.i, self.where, self.depth, self.constants = src, e, 0, where, depth, constants
        self.bit = False
        self.v = self.ternary()
        if self.peek():
            raise ValueError('left over: ' + e[self.i:][:60])

    def peek(self):
        m = TOKEN.match(self.e, self.i)
        return m[1] if m else self.e[self.i:].strip()[:1]

    def take(self):
        m = TOKEN.match(self.e, self.i)
        if not m:
            raise ValueError('not read: ' + self.e[self.i:][:60])
        self.i = m.end()
        return m[1]

    def lost(self, name):
        self.src.missing.append(name)
        return UNKNOWN

    def ternary(self):
        v = self.binary(0)
        if self.peek() != '?':
            return v
        self.take()
        a = self.ternary()
        if self.take() != ':':
            raise ValueError('no colon: ' + self.e[:60])
        b = self.ternary()
        return (a if a is not UNKNOWN and b is not UNKNOWN and a == b else UNKNOWN) if v is UNKNOWN else a if v else b

    def binary(self, level):
        if level == len(LEVELS):
            return self.unary()
        v = self.binary(level + 1)
        while self.peek() in LEVELS[level]:
            op, known = self.take(), len(self.src.missing)
            was = self.bit
            if op == '&':
                self.bit = True
            b = self.binary(level + 1)
            bit = op == '&' and self.bit is None
            if op == '&':
                self.bit = was
            if op in ('||', '&&'):
                decides = op == '||'
                if v is not UNKNOWN and bool(v) == decides:
                    del self.src.missing[known:]  # (decided by the left side)
                    v = decides
                elif b is not UNKNOWN and bool(b) == decides:
                    v = decides
                else:
                    v = UNKNOWN if v is UNKNOWN or b is UNKNOWN else not decides
            elif bit:  # (word & kBit: the bit's own condition, whatever word it is)
                del self.src.missing[known:]
                v = b
            elif v is UNKNOWN or b is UNKNOWN:
                v = 0 if op == '&' and (v is not UNKNOWN and not int(v) or b is not UNKNOWN and not int(b)) else UNKNOWN
            else:
                v = DO[op](v, b)
        return v

    def unary(self):
        op = self.peek()
        if op in ('!', '~', '-', '&', '*'):
            self.take()
            v = self.unary()
            if v is UNKNOWN or op in '&*':
                return self.lost(op) if op in '&*' else UNKNOWN
            return not v if op == '!' else ~int(v) & 0xFFFFFFFF if op == '~' else -v
        return self.primary()

    def primary(self):
        t = self.take()
        if t == '(':
            v = self.ternary()
            if self.take() != ')':
                raise ValueError('no bracket: ' + self.e[:60])
            return v
        if t[0] == '"':
            return t.strip('"')
        if t[0].isdigit():
            return int(t.rstrip('uU'), 16) if t[:2] == '0x' else float(t.rstrip('f')) if '.' in t else int(t.rstrip('uUf'))
        if not (t[0].isalpha() or t[0] in '_:'):
            raise ValueError('not read: ' + self.e[:60])
        space = re.match(r'(?:\w*::)*(\w+)::[a-z]\w*$', t)  # (of two globals of one name the one in that namespace)
        t = re.sub(r'(?:\w*::)+', '', t.replace('->', '.'))
        m = re.match(r'\s*<[\w:]+>(?=\()', self.e[self.i:])  # (a cast)
        if m:
            self.i += m.end()
        if self.peek() == '=':  # (a = b = value)
            self.take()
            return self.ternary()
        if self.e[self.i:self.i + 1] != '(':
            v = self.name(t, space and space[1])
        else:
            j = closing(self.e, self.i)
            args, self.i = self.e[self.i + 1:j - 1].strip(), j
            m = re.match(r'(?:\.|->)(\w+)(?![\w(])', self.e[self.i:])
            if t.endswith('.load'):
                v = self.name(re.sub(r'\.load$', '', t))
            elif m:  # (Latch().field)
                self.i += m.end()
                v = self.set_elsewhere(m[1], True)
            else:
                v = self.call(t, args)
        if isinstance(v, str) and self.e[self.i:self.i + 8] == '.empty()':
            self.i += 8
            v = not v
        while self.e[self.i:self.i + 1] in ('[', '.', '-') and re.match(r'\[|\.\w|->', self.e[self.i:]):  # (a part of something: not followed)
            if self.e[self.i] == '[':
                self.i = closing(self.e, self.i)
            else:
                m = re.match(r'(?:\.|->)\w+(?:<[\w:]+>)?', self.e[self.i:])
                self.i += m.end()
                if self.e[self.i:self.i + 1] == '(':
                    self.i = closing(self.e, self.i)
            v = self.lost('a part of ' + t)
        return v

    def again(self, e):
        return Value(self.src, e, self.where, self.depth + 1, self.constants).v

    def call(self, what, args):
        s = self.src
        if what == 'On':
            m = re.fullmatch(r'(?:([HN])\()?(\d+)\)?', re.sub(r'(?:\w*::)+', '', args))
            if not m:
                item = args.split('::')[-1]
                return s.key(s.items[item]) if item in s.items else self.lost('On(%s)' % args[:60])
            n = int(m[2]) + {'H': 100, 'N': 300, None: 0}[m[1]]
            s.used.add('host50 %s%s%s' % (m[1] or '', m[2], ' (off by default)' if n in s.off else ''))
            return n not in s.off
        m = re.fullmatch(r'(?:\w+,\s*)?(k[A-Z]\w*)', args) if what in ('Fw', 'FwBit') else None  # (render/draw.cpp's word of a fast draw)
        if m:
            v = Value(s, 'w & ' + m[1], '', self.depth + 1).v
            self.bit = None if self.bit and v is not UNKNOWN else self.bit
            return v
        if what in ('REXCVAR_GET', 'REXCVAR_QUERY'):
            return s.key(args.split(',')[-1].strip())
        if what in LATCHES:
            e = args[len(upto(args + ';', 0)) + 1:].strip()
            if e[:1] != '[':
                return self.again(e)
            return self.returned(e[e.index('{') + 1:e.rindex('}')], what, self.where)
        if what in ('max', 'min'):
            first = upto(args + ';', 0)
            a, b = self.again(first), self.again(args[len(first) + 1:])
            return UNKNOWN if a is UNKNOWN or b is UNKNOWN else (max if what == 'max' else min)(a, b)
        if what in s.calls:
            return s.calls[what]
        if what == 'LoadPlain':  # (rex/hot_data.h: the variable itself; its body's own local was followed to any variable of that name)
            return self.again(args)
        if what in CASTS or what == 'set':
            v = self.again(args)
            return v if v is UNKNOWN else v > 0 if what == 'set' else bool(v) if what == 'bool' else v
        if '.' in what or args and self.constants:
            return self.lost(what + '()')
        here = s.answers.get((what, self.constants))
        if here is None:
            missing, used = s.missing, s.used
            s.missing, s.used = [], set()
            v = UNKNOWN
            for name in (what + '_slow_', what + '_late_', what):
                got = []
                for at in s.functions.get(name, ()):
                    b = s.all[at + 1:closing(s.all, at) - 1]
                    if 'return' in b:
                        got.append(self.returned(b, what))
                known = [x for x in got if x is not UNKNOWN]
                if known and (not self.constants or len(known) == len(got) and all(x == known[0] for x in known)):
                    v = known[0]  # (of several functions of that name: 'constants' takes only what all of them say)
                    del s.missing[:]
                    break
            here = s.answers[what, self.constants] = (v, s.missing or ['%s(%s)' % (what, args[:30])], s.used)
            s.missing, s.used = missing, used
        if here[0] is UNKNOWN:
            s.missing.extend(here[1])
        s.used |= here[2]
        return here[0]

    def returned(self, b, what, where=''):
        """what a function's body returns: its last return outside its blocks"""
        i, got, early = 0, None, 0
        while i < len(b):
            if b[i] in '({[':
                j = closing(b, i)
                early += b[i] == '{' and bool(re.search(r'\breturn\b', b[i:j]))
                i = j
            elif re.match(r'\breturn\b', b[i:i + 7]) and (not i or not (b[i - 1].isalnum() or b[i - 1] == '_')):
                got = upto(b, i + 6)
                early += bool(re.search(r'\)\s*(?:\[\[\w+\]\]\s*)?$', b[:i]))  # (if (..) return ..;)
                i += 6 + len(got)
            else:
                i += 1
        if got is None or self.constants and early:
            return self.lost(what + ' (it returns in more places)')
        return Value(self.src, got, b + '\x00' + where, self.depth + 1).v

    def name(self, n, space=None):
        s = self.src
        if n in s.known:
            return s.known[n]
        field = n.split('.')[-1]
        if re.fullmatch(r'k[A-Z]\w*', n):
            if n in s.bits:  # (a switch word's bit: tuning.h DrawSwitchWord)
                if self.bit is False:
                    return self.lost(n)
                start, end = s.bits[n]
                w = Value(s, upto(s.all, end), s.around(start), self.depth + 1).v
                self.bit = self.bit if w is UNKNOWN else None
                return w if w is UNKNOWN else int(bool(w))
            values = {upto(s.all, end).strip() for start, end in s.sets.get(n, ())}
            return self.again(values.pop()) if len(values) == 1 else self.lost(n)
        if self.constants:
            if '.' in n:
                return self.lost(n)
            m = n + ' ' in self.where and re.search(r'\b(?:static )?const (?:bool|auto|int|u32|uint32_t|int32_t|int8_t|uint64_t) %s\s*(?:=(?!=)|\{)\s*' % re.escape(n), self.where)
            return self.again(upto(self.where, m.end())) if m else self.lost(n)
        if n.startswith('g_') and '.' in n:
            f = r'\b%s(?:\s*=(?!=)\s*|\.store\()' % re.escape(n)
        elif '.' in n:
            f = r'(?:\b\w+|\))(?:\.|->)%s(?:\s*=(?!=)\s*|\.store\()' % re.escape(field)
        else:
            f = r'\b%s(?:\s*=(?!=)\s*|\{|\.store\()' % re.escape(n)
        if '.' not in n and re.search(r'\b%s\s*[|&^+*-]=' % re.escape(n), self.where):
            return self.lost(n)  # (port 1814: made in several steps, its first value is not what it is at the end)
        for m in re.finditer(f, self.where):
            e = upto(self.where, m.end())
            if not re.search(r'\b%s\b' % re.escape(n), e):
                return self.again(e)
        return self.set_elsewhere(n, '.' in n, space)

    def set_elsewhere(self, n, part, space=None):
        """a field ('part') or a global by the function that sets it from a key, wherever that is"""
        s, field = self.src, n.split('.')[-1]
        if (n, part, space) in s.set_answers:
            v, used = s.set_answers[n, part, space]
            s.used |= used
            return v if v is not UNKNOWN else self.lost(n)
        s.set_answers[n, part, space] = (UNKNOWN, set())  # (from itself: not known)
        used, s.used = s.used, set()
        v = self.set_somewhere(n, part, field, space)
        s.set_answers[n, part, space] = (v, s.used)
        s.used |= used
        return v

    def set_somewhere(self, n, part, field, space=None):
        s = self.src
        known, used = len(s.missing), set(s.used)
        places = s.sets.get(field, ())
        if space and len(places) > 1:
            of = re.compile(r'^namespace [\w:]*\b%s\b' % re.escape(space), re.M)
            places = [p for p in places if of.search(s.text[s.file_of(p[0])[1]])] or places
        for start, end in places:
            if part != (s.all[start - 1] == '.' or s.all[start - 2:start] == '->'):
                continue
            e = upto(s.all, end)
            if re.search(r'\b%s\b' % re.escape(n), e) or not re.search(r'[a-zA-Z]', re.sub(r'\b(true|false|[A-Z]\w*)\b', '', e)):
                continue  # (from itself, or a plain number)
            where = s.around(start)
            if not where:
                continue  # (at file level: its first value)
            try:
                v = Value(s, e, where, self.depth + 1).v
            except (ValueError, IndexError, TypeError, KeyError):
                v = UNKNOWN
            if v is not UNKNOWN and len(s.missing) == known:
                return v
            del s.missing[known:]
            s.used = set(used)
        return self.lost(n)
