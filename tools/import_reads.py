#!/usr/bin/env python3
"""renut-ultimate (2026-12-10, game-code idea 105; docs/game-code-ideas.md): the guest registers each kernel / XAM / CRT
export's host code reads, from its definition in the sources.

A guest call of an import (`__imp__KeTlsGetValue(ctx, base);` in the generated code) runs host code, which
tools/reg_liveness.py counted as reading every argument register (r3-r10, f1-f13), as a call through a pointer does.
The host code reads exactly what its definition takes:
- REX_EXPORT / REX_HOOK / XBOXKRNL_EXPORT / XAM_EXPORT (name, entry): rex::ppc::HostToGuestFunction marshals the entry
  function's parameters, the integer ones from r3 up (the ninth on from the stack at r1 + 0x54: r1 read too) and the
  float / double ones (function.h's is_precise_v: exactly float and double) from f1 up, two separate ordinals
  (GatherFunctionArgumentsFromTypes);
- REX_EXPORT_STUB* / REX_STUB*: nothing (they write r3 at most);
- REX_HOOK_RAW(name) { body }: the registers its body names as ctx.<register>, unless the body hands ctx (or base and
  ctx) on to other code, when it is unknown.
Unknown (None): an export defined more than once in different ways, an entry function whose definition is not found or
whose parameters do not parse, a parameter list naming PPCContext. tools/reg_liveness.py keeps the old reads there.
  python tools/import_reads.py [--root .]   (prints the table)"""
import argparse
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCES = ('sdk/src', 'app/src')
EXPORT = re.compile(r'^\s*(?:REX_EXPORT|REX_HOOK|XBOXKRNL_EXPORT|XAM_EXPORT)\(\s*(__imp__\w+)\s*,\s*([\w:]+)\s*\)', re.M)
STUB = re.compile(r'^\s*(?:REX_EXPORT_STUB|REX_STUB|REX_EXPORT_STUB_RETURN|REX_STUB_RETURN|REX_EXPORT_STUB_RETURN_IF|'
                  r'REX_STUB_LOG|REX_EXPORT_STUB_LOG)\(\s*(__imp__\w+)\s*[,)]', re.M)
RAW = re.compile(r'^\s*REX_HOOK_RAW\(\s*(__imp__\w+)\s*\)\s*\{', re.M)
# Game-code batch 4 (ideas 256, 257): a raw import that does the usual case itself and hands the rest to its entry function, as the
# REX_EXPORT shim would (its parameters' registers); and the context's host words, which are no guest registers.
SHIM = re.compile(r'\b(?:rex::ppc::)?HostToGuestFunction<\s*([\w:]+)\s*>\(\s*(\w+)\s*,\s*\w+\s*\)')
HOST_WORDS = re.compile(r'\b(\w+)\s*(?:\.|->)\s*host_counters\b')
ENTRY_SIGS = {}  # (import_reads: entry_signatures of the sources it reads)
CTX_REG = re.compile(r'\bctx\.(r\d+|f\d+|v\d+|cr\d|ctr|xer|lr|fpscr|msr|reserved)\b')


def source_files(root):
    for top in SOURCES:
        for d, _, files in os.walk(os.path.join(root, top)):
            for f in files:
                if f.endswith(('.cpp', '.h', '.inc', '.hpp', '.cc')):
                    yield os.path.join(d, f)


def matching(text, i, open_c, close_c):
    """The index just after the bracket closing the one at text[i] (None: unbalanced)."""
    depth = 0
    for m in re.compile('[%s%s]' % (re.escape(open_c), re.escape(close_c))).finditer(text, i):  # (port 1045: not every character)
        if m.group() == open_c:
            depth += 1
        else:
            depth -= 1
            if depth == 0:
                return m.end()
    return None


def split_params(params):
    """The parameters of a parameter list's text, split at the commas outside (), <>, [], {}."""
    out, depth, cur = [], 0, ''
    for c in params:
        if c in '(<[{':
            depth += 1
        elif c in ')>]}':
            depth -= 1
        if c == ',' and depth == 0:
            out.append(cur.strip())
            cur = ''
        else:
            cur += c
    if cur.strip():
        out.append(cur.strip())
    if out == ['void']:
        return []
    return out


def param_type(p):
    """A parameter's type without its name and default value."""
    p = p.split('=')[0].strip()
    p = re.sub(r'\[\[[^\]]*\]\]', '', p).strip()
    m = re.match(r'^(.*?[\s*&>])(\w+)$', p)
    return (m.group(1) if m else p).strip()


def is_precise(t):
    t = re.sub(r'\b(const|volatile)\b', '', t).strip()
    return t in ('float', 'double')


def same_texts(scan):
    """Port 1045: import_reads() and hook_reads() scan the same sources, one after the other: the second scan of equal texts is the
    first one's result (which nobody changes)."""
    last = []

    def scan_or_last(texts):
        texts = list(texts)
        if not last or last[0] != texts:
            last[:] = [texts, scan(texts)]
        return last[1]
    return scan_or_last


@same_texts
def entry_signatures(texts):
    """{function name: [parameter lists]} of every definition `name(params) ... {` in the sources."""
    sigs = {}
    head = re.compile(r'\b(\w+)\s*\(')
    for text in texts:
        for m in head.finditer(text):
            name = m.group(1)
            if not (name.endswith('_entry') or name[:1].isupper()):
                continue
            end = matching(text, m.end() - 1, '(', ')')
            if end is None:
                continue
            rest = text[end:end + 80]
            if not re.match(r'^\s*(?:const\s*)?(?:noexcept\s*)?(?:->\s*[\w:<>]+\s*)?\{', rest):
                continue
            sigs.setdefault(name, []).append(text[m.end():end - 1])
    return sigs


def reads_of_params(params):
    """(integer count, float count) of a parameter list, None when it cannot be read."""
    if 'PPCContext' in params or '...' in params:
        return None
    n_int = n_float = 0
    for p in split_params(params):
        if is_precise(param_type(p)):
            n_float += 1
        else:
            n_int += 1
    return n_int, n_float


def param_regs(entry, sigs):
    """The registers rex::ppc::HostToGuestFunction reads for the entry function's parameters (None: not known)."""
    lists = sigs.get(entry.split('<')[0].split('::')[-1], [])  # (a template's instance: its template's parameters)
    counts = {reads_of_params(p) for p in lists}
    if len(counts) != 1 or None in counts:
        return None
    n_int, n_float = counts.pop()
    regs = {'r%d' % (3 + k) for k in range(min(n_int, 8))}
    if n_int > 8:
        regs.add('r1')
    regs |= {'f%d' % (1 + k) for k in range(min(n_float, 13))}
    return frozenset(regs)


def read_texts(root):
    texts = {}
    for path in source_files(root):
        try:
            texts[path] = open(path, encoding='utf-8', errors='ignore').read()
        except OSError:
            pass
    return texts


# Game-code idea 107: the hooks of guest functions (a call written `sub_X(ctx, base)`, which a hook may take).
HOOK_FORM = re.compile(r'\b(\w+)\(\s*(sub_[0-9A-F]{8})\b')
HOOK_FORMS_KNOWN = {'BANJO_RENUT_HOOK', 'BANJO_RENUT_HOOK_RAW', 'BANJO_RENUT_HOOK_SHARED', 'BANJO_RENUT_HOOK_RAW_SHARED',
                    'REX_HOOK_RAW', 'BANJO_RENUT_UNHOOKED_HOOK', 'BANJO_RENUT_UNHOOKED_HOOK_RAW',
                    'BANJO_RENUT_UNHOOKED_HOOK_SHARED', 'BANJO_RENUT_UNHOOKED_HOOK_RAW_SHARED',
                    'BANJO_RENUT_YIELD', 'BANJO_RENUT_YIELD_SHARED'}


def hook_reads(root=ROOT):
    """Game-code idea 107: {guest address: (register names, guest addresses whose own reads count too) or None} for the
    guest functions the sources hook, from every hook form naming the address (an #if variant's too):
    - BANJO_RENUT_HOOK(sub_X, fn): Renut's typed function's parameters (HostToGuestFunction), and X's guest original
      (run when Renut's renderer is off, or in a build without Katamari's Renut hooks);
    - BANJO_RENUT_HOOK_RAW(sub_X) { body }: the body's ctx registers (through its helpers), and X's original;
    - REX_HOOK_RAW(sub_X) { body }: the body's, with BANJO_RENUT_YIELD_SHARED(sub_Y) (Renut's side of a shared address,
      BANJO_RENUT_HOOK[_RAW]_SHARED) and BANJO_RENUT_YIELD(sub_Y) / a call of (__imp__)sub_Y(ctx, ...) (that guest
      original) followed;
    - the UNHOOKED forms and the YIELD macros hook nothing.
    None: another form names the address with it as its first argument (a hook this does not read), a body handing ctx
    on unseen, a typed function whose parameters are not known."""
    texts = read_texts(root)
    sigs = entry_signatures(texts.values())
    ctx_funcs = context_functions(texts.values())
    shared = {}   # address -> Renut's side's reads (the SHARED forms), None when unknown
    hooks = {}    # address -> [(regs or None, guests)]
    unknown = set()
    for text in texts.values():
        for m in HOOK_FORM.finditer(text):
            if m.group(1) not in HOOK_FORMS_KNOWN and (m.group(1).isupper() or m.group(1) in ('REX_FUNC', 'PPC_FUNC')):
                if 'HOOK' in m.group(1) or m.group(1) in ('REX_FUNC', 'PPC_FUNC', 'REX_EXTERN'):
                    unknown.add(int(m.group(2)[4:], 16))

    def body_of(text, m):
        end = matching(text, m.end() - 1, '{', '}')
        return None if end is None else text[m.end():end - 1]

    for text in texts.values():
        for m in re.finditer(r'^\s*(BANJO_RENUT_HOOK_SHARED|BANJO_RENUT_HOOK)\(\s*(sub_[0-9A-F]{8})\s*,\s*([\w:]+(?:<[^()]*>)?)\s*\)',
                             text, re.M):
            a = int(m.group(2)[4:], 16)
            regs = param_regs(m.group(3), sigs)
            if m.group(1) == 'BANJO_RENUT_HOOK_SHARED':
                shared[a] = regs if a not in shared or shared[a] is None or regs is None else shared[a] | regs
            else:
                hooks.setdefault(a, []).append((regs, frozenset({a})))
        for m in re.finditer(r'^\s*(BANJO_RENUT_HOOK_RAW_SHARED|BANJO_RENUT_HOOK_RAW)\(\s*(sub_[0-9A-F]{8})\s*\)\s*\{',
                             text, re.M):
            a = int(m.group(2)[4:], 16)
            body = body_of(text, m)
            guests = set()
            regs = None if body is None else body_reads(body, 'ctx', '&', ctx_funcs, 0, guests)
            if m.group(1) == 'BANJO_RENUT_HOOK_RAW_SHARED':
                regs = None if guests else regs
                shared[a] = regs if a not in shared or shared[a] is None or regs is None else shared[a] | regs
            else:
                hooks.setdefault(a, []).append((regs, frozenset(guests | {a})))
    for text in texts.values():
        for m in re.finditer(r'^\s*REX_HOOK_RAW\(\s*(sub_[0-9A-F]{8})\s*\)\s*\{', text, re.M):
            a = int(m.group(1)[4:], 16)
            body = body_of(text, m)
            if body is None:
                hooks.setdefault(a, []).append((None, frozenset()))
                continue
            regs, guests = set(), set()
            for y in re.finditer(r'\bBANJO_RENUT_YIELD_SHARED\(\s*sub_([0-9A-F]{8})\s*\)', body):
                side = shared.get(int(y.group(1), 16))
                if side is None:
                    regs = None
                    break
                regs |= side
            if regs is not None:
                for y in re.finditer(r'\bBANJO_RENUT_YIELD\(\s*sub_([0-9A-F]{8})\s*\)', body):
                    guests.add(int(y.group(1), 16))
                body = re.sub(r'\bBANJO_RENUT_YIELD(?:_SHARED)?\(\s*sub_[0-9A-F]{8}\s*\)', '', body)
                got = body_reads(body, 'ctx', '&', ctx_funcs, 0, guests)
                regs = None if got is None else frozenset(regs | got)
            hooks.setdefault(a, []).append((regs, frozenset(guests)))
    out = {}
    for a, forms in hooks.items():
        if a in unknown or any(r is None for r, _ in forms):
            out[a] = None
            continue
        regs, guests = frozenset(), frozenset()
        for r, g in forms:
            regs |= r
            guests |= g
        out[a] = (regs, guests)
    return out


def import_reads(root=ROOT):
    """{import name: frozenset of register names its host code reads, or None (unknown)}."""
    texts = list(read_texts(root).values())
    sigs = entry_signatures(texts)
    ENTRY_SIGS.clear()
    ENTRY_SIGS.update(sigs)
    ctx_funcs = context_functions(texts)
    found = {}

    def add(name, regs):
        # (defined more than once, under #if variants: what any of them reads; unknown when one is)
        if regs is None or (name in found and found[name] is None):
            found[name] = None
        else:
            found[name] = found.get(name, frozenset()) | regs

    for text in texts:
        for m in EXPORT.finditer(text):
            add(m.group(1), param_regs(m.group(2), sigs))
        for m in STUB.finditer(text):
            add(m.group(1), frozenset())
        for m in RAW.finditer(text):
            end = matching(text, m.end() - 1, '{', '}')
            if end is None:
                add(m.group(1), None)
                continue
            add(m.group(1), body_reads(text[m.end():end - 1], 'ctx', '&', ctx_funcs, 0))
    return found


CTX_FUNC = re.compile(r'\b(\w+)\s*\(\s*(?:\[\[[^\]]*\]\]\s*)?(?:const\s+)?(?:rex::ppc::)?PPCContext\s*([&*])\s*(\w+)')


# (ports 1672 to 1677's FullCall<NtSetEvent_entry>(ctx, base): the entry function is a parameter of the helper's template)
TEMPLATE_HEAD = re.compile(r'\btemplate\s*<([^<>]*)>[^;{}]*$')


@same_texts
def context_functions(texts):
    """{function name: [(context parameter name, '&' or '*', body, all its parameters' texts, its template's parameters' names)]} of
    every definition taking a PPCContext first."""
    out = {}
    for text in texts:
        if 'PPCContext' not in text:  # (port 1045)
            continue
        for m in CTX_FUNC.finditer(text):
            start = text.rfind('(', 0, m.end())
            end = matching(text, start, '(', ')')
            if end is None:
                continue
            rest = re.match(r'^\s*(?:const\s*)?(?:noexcept\s*)?\{', text[end:end + 40])
            if not rest:
                continue
            b0 = end + rest.end() - 1
            b1 = matching(text, b0, '{', '}')
            if b1 is None:
                continue
            head = TEMPLATE_HEAD.search(text, max(text.rfind(';', 0, m.start()), text.rfind('}', 0, m.start()), 0), m.start())
            out.setdefault(m.group(1), []).append((m.group(3), m.group(2), text[b0 + 1:b1 - 1], split_params(text[start + 1:end - 1]),
                                                   tuple(re.split(r'\W+', q.split('=')[0].strip())[-1] for q in head.group(1).split(','))
                                                   if head else ()))
    return out


COMMENT_OR_STRING = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|//[^\n]*|/\*.*?\*/', re.S)


LABEL = re.compile(r'\bcase\b|\bdefault\s*:|[;{})]\s*\w+\s*:(?!:)')


def statement_end(text, i):
    """The index just after the statement that begins at text[i]: a block, or up to the first ; outside brackets (None: neither, or
    one with a statement of its own behind its head, which this does not read)."""
    m = re.compile(r'\s*').match(text, i)
    i = m.end()
    if text[i:i + 1] == '{':
        return matching(text, i, '{', '}')
    if re.match(r'(?:if|else|for|while|do|switch|case|default|try|return\s*\{)\b', text[i:]):
        return None
    depth = 0
    for k in range(i, len(text)):
        if text[k] in '([{':
            depth += 1
        elif text[k] in ')]}':
            depth -= 1
            if depth < 0:
                return None
        elif text[k] == ';' and depth == 0:
            return k + 1
    return None


BOOL_PARAM = re.compile(r'(?:\[\[[^\]]*\]\]\s*)?(?:const\s+)?bool\s+(\w+)\s*(?:=.*)?$', re.S)


def by_value_everywhere(body, name, ctx_funcs):
    """Is `name` never handed to something that might take it by reference: as an argument it only goes to the functions of ctx_funcs
    that take a bool there."""
    for m in re.finditer(r'(?<=[(,])\s*%s\s*(?=[,)])' % re.escape(name), body):
        depth, place, k = 0, 0, m.start() - 1
        while k >= 0 and not (body[k] in '([{' and depth == 0):
            depth += (body[k] in ')]}') - (body[k] in '([{')
            place += body[k] == ',' and depth == 0
            k -= 1
        call = re.search(r'(\w+)\s*(?:<[\w:,\s]*>\s*)?$', body[:max(k, 0)]) if k >= 0 and body[k] == '(' else None
        if not call:
            return False
        if call.group(1) in ('if', 'while', 'switch'):
            continue
        defs = ctx_funcs.get(call.group(1))
        if not defs or any(place >= len(d[3]) or not BOOL_PARAM.match(d[3][place]) for d in defs):
            return False
    return True


def without_untaken(body, name, value, ctx_funcs):
    """`body` of a function whose bool parameter `name` its caller gives as the constant `value`: the constant in the name's place, and
    without what then never runs: the statement of `if (name && ..)` for false (`if (!name && ..)` for true) and the unchosen side of
    `name ? a : b`. A body that might change the parameter, or a form this does not read, stays as it is (more reads, never fewer)."""
    body = COMMENT_OR_STRING.sub(lambda m: ' ' if m.group()[0] == '/' else m.group(), body)
    n = re.escape(name)
    if re.search(r'&\s*%s\b(?!\s*&)|(?:\+\+|--)\s*%s\b|\b%s\s*(?:\+\+|--|(?:[-+*/%%|&^]|<<|>>)?=(?!=))|[\w>*&]\s+%s\s*[;,=({\[]' % (n, n, n, n),
                 re.sub(r'\b(?:return|case|else)\s+%s\b|&&\s*%s\b' % (n, n), '', body)) or not by_value_everywhere(body, name, ctx_funcs):
        return body  # (assigned, its address taken, declared anew, or perhaps handed on by reference)
    body = re.sub(r'\b%s\b' % n, 'true' if value else 'false', body)  # (handed on, it is the same constant there)
    n = 'true' if value else 'false'
    never = r'!\s*true' if value else 'false'
    head = re.compile(r'\bif\s*\(\s*%s\s*(?=&&|\))' % never)
    at = 0
    while True:
        m = head.search(body, at)
        if not m:
            break
        at = m.end()
        end = matching(body, body.index('(', m.start()), '(', ')')
        if end is None:
            continue
        cond = body[m.end():end - 1]
        depth, plain = 0, True  # (an || at the condition's own level could still make it true)
        for k, c in enumerate(cond):
            depth += c in '([{'
            depth -= c in ')]}'
            plain = plain and not (depth == 0 and (cond.startswith('||', k) or c in '?,'))
        stop = statement_end(body, end) if plain else None
        if stop is None or re.match(r'\s*else\b', body[stop:]) or LABEL.search(body, end, stop):  # (a label: a jump may enter)
            continue
        body = body[:m.start()] + ';' + body[stop:]
        at = m.start()
    side = r'[\w.\->\s]+?'
    return re.sub(r'(?<=[(,=])(\s*)%s\s*\?\s*(%s)\s*:\s*(%s)\s*(?=[),;])' % (n, side, side),
                  lambda m: m.group(1) + (m.group(2) if value else m.group(3)), body)


def body_reads(body, ctx, kind, ctx_funcs, depth, guests=None):
    """The registers a body names through its context parameter (a reference, kind '&', or a pointer, '*'), following
    the functions it hands the context to (their definitions taking a PPCContext first); None when it hands the context
    on any other way, to a function not found, or too deep. guests (a set, game-code idea 107): a call of a guest
    function, (__imp__)sub_X(ctx, ...), adds X there instead of making the body unknown."""
    if depth > 8:  # (it was 4: port 1462's spin-lock exports go six deep. A chain that goes round ends here, unknown)
        return None
    access = r'\.' if kind == '&' else r'->'
    reg = re.compile(r'\b%s\s*%s\s*(r\d+|f\d+|v\d+|cr\d|ctr|xer|lr|fpscr|msr|reserved)\b' % (re.escape(ctx), access))
    regs = set(reg.findall(body))
    rest = reg.sub('', body)
    for s in SHIM.finditer(rest):
        if s.group(2) == ctx:
            got = param_regs(s.group(1), ENTRY_SIGS)
            if got is None:
                return None
            regs |= got
    rest = SHIM.sub(lambda s: '' if s.group(2) == ctx else s.group(0), rest)
    rest = HOST_WORDS.sub(lambda s: '' if s.group(1) == ctx else s.group(0), rest)
    # (a template's instance too: port 1467's PrintAll<StringFormatData, u8>(ctx, ..))
    calls = re.compile(r'\b(\w+)\s*(?:<(\s*[\w:]+(?:\s*(?:,|!=|==)\s*[\w:]+)*\s*)>\s*)?\(\s*[&*]?\s*%s\s*[,)]' % re.escape(ctx))
    for c in calls.finditer(rest):
        g = re.match(r'^(?:__imp__)?sub_([0-9A-F]{8})$', c.group(1))
        if g and guests is not None:
            guests.add(int(g.group(1), 16))
            continue
        defs = ctx_funcs.get(c.group(1))
        if not defs:
            return None
        end = matching(rest, rest.index('(', c.start()), '(', ')')
        args = split_params(rest[rest.index('(', c.start()) + 1:end - 1]) if end else []
        given = [q.strip() for q in c.group(2).split(',')] if c.group(2) else []
        for name, sub_kind, sub, params, names in defs:
            for q, a in zip(names, given):  # (a template's own parameter in its body: what this instance is given)
                if q and re.fullmatch(r'[\w:]+', a) and q not in (name, ctx):
                    sub = re.sub(r'\b%s\b' % re.escape(q), a, sub)
            for p, a in zip(params, args):  # (a constant given for a flag: what it switches off reads nothing here)
                flag = BOOL_PARAM.match(p) if a in ('true', 'false') else None
                if flag:
                    sub = without_untaken(sub, flag.group(1), a == 'true', ctx_funcs)
            got = body_reads(sub, name, sub_kind, ctx_funcs, depth + 1, guests)
            if got is None:
                return None
            regs |= got
    rest = calls.sub('', rest)
    # (the context's address compared or tested: no register read)
    c = re.escape(ctx)
    rest = re.sub(r'(?:==|!=)\s*%s\b|\b%s\s*(?:==|!=|&&|\|\|)|!\s*%s\b' % (c, c, c), '', rest)
    if re.search(r'\b%s\b' % re.escape(ctx), rest):
        return None  # (the context used some other way)
    return frozenset(regs)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--root', default=ROOT)
    a = ap.parse_args()
    found = import_reads(a.root)
    known = {k: v for k, v in found.items() if v is not None}
    print('import_reads: %d imports, %d with known reads, %d unknown' % (len(found), len(known), len(found) - len(known)))
    for k in sorted(found):
        v = found[k]
        print('%-48s %s' % (k, 'unknown' if v is None else ' '.join(sorted(v)) or '-'))


if __name__ == '__main__':
    main()
