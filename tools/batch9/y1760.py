"""tools/codegen_batch9.py: i1760 (agent Y, 2026-12-27); HOT comes from the runner."""
import re
def rd(p): return open(p, encoding='utf-8', newline='').read()
def wr(p, t): open(p, 'w', encoding='utf-8', newline='').write(t)
FHEAD = re.compile(r'^(?!\t)(?!//)(?!#)[^\n;=]*\bvoid (f_sub_[0-9A-F]{8})\((.*)\) \{\r?$')
def bodies(lines):
    """(first body line, line of the closing brace, name, parameter text) of every f_ body"""
    out = []; i = 0; n = len(lines)
    while i < n:
        m = FHEAD.match(lines[i])
        if m:
            j = i + 1
            while j < n and not lines[j].startswith('}'): j += 1
            out.append((i + 1, j, m.group(1), m.group(2))); i = j
        i += 1
    return Bodies(out, lines)   # (line_reader: a walk over them says which registers are the context's own)
import os, sys
if (TOOLS_ := os.path.dirname(os.path.dirname(os.path.abspath(__file__)))) not in sys.path: sys.path.append(TOOLS_)
from line_reader import REGT, REG, WFULL, WPART, WVEC, WCMP, WCMP2, INC, strip_cmt, Bodies, own, with_own, rw_line as rw_   # what a line reads and writes (one reader for all rules)
FCALL = re.compile(r'\bf_sub_[0-9A-F]{8}\(ctx, base, s(?:, ([^;{}]*?))?\);')
LABEL = re.compile(r'^(loc_[0-9A-Za-z_]+|LOC\w*):')
GOTO = re.compile(r'\bgoto (\w+);')
RWC = {}
def rw(l):
    """rw_ remembered by the line's text (fresh sets each time)"""
    c = RWC.get(l)
    if c is None: c = RWC[l] = rw_(l)
    return with_own(l, set(c[0]), set(c[1]), set(c[2]))
def idea(f): IDEAS[f.__name__] = f; return f
CHANGED = []   # (file, line numbers changed, before): what my home tool weighs
def each(root, fn, name, cond=None):
    """fn(L, a, b, name, par) -> number of places; L edited in place, one list entry a line (an entry may be made '' or hold several lines)"""
    n = 0; nf = 0
    for p in HOT(root):
        s = rd(p)
        if cond and not re.search(cond, s): continue
        L = s.split('\n'); O = list(L); k = 0
        for a, b, nm, par in bodies(L): k += fn(L, a, b, nm, par)
        if k: wr(p, '\n'.join(L)); n += k; nf += 1; CHANGED.append((p, [i for i in range(len(L)) if L[i] != O[i]], O))
    print('%s: %d places in %d files' % (name, n, nf))
STOPL = re.compile(r'^\tif \(s\.Stopped\(\)\) return;\r?$')
STEP = re.compile(r'^\t((?:l_|ll_)?r\d+)\.s64 = \1\.s64 \+ (-?\d+);(?:  //.*)?\r?$')
PURES = re.compile(r'^\t((?:l_|ll_)?(?:r\d+|xer))\.(u64|s64|ca) = ([^;?]*);(?:  //.*)?\r?$')
LOOPB = re.compile(r'^\tif \((?:__builtin_expect_with_probability\()?!?(?:l_)?cr\d\.\w+(?:, 1, [\d.]+\))?\) goto (\w+);\r?$')
IREG = re.compile(r'(?<![\w.])((?:l_|ll_)?r\d+)\.(u64|s64|u32|s32|u16|s16|u8|s8)\b')
def one_block_loops(L, a, b):
    """(first line, line of the jump back) of loops of one block: label .. if (..) goto label, with no other jump or label between"""
    out = []; pos = {LABEL.match(L[i]).group(1): i for i in range(a, b) if LABEL.match(L[i])}
    for e in range(a, b):
        m = LOOPB.match(L[e])
        if not m or m.group(1) not in pos or pos[m.group(1)] >= e: continue
        h = pos[m.group(1)]
        if any(LABEL.match(L[i]) or GOTO.search(L[i]) or re.search(r'\breturn\b', strip_cmt(L[i])) and not STOPL.match(L[i]) for i in range(h + 1, e)): continue
        out.append((h, e))
    return out
def i1760_loop_leaves_copies_to_its_end(root):
    """A register a one-block loop writes on every turn from registers (a copy, a sum, the carry of the count) and never reads: its last value is made once, behind the jump back. An operand the loop steps by a
    constant after the statement is taken back by that constant (64-bit steps undone exactly). The turns before the last one wrote values nobody could see: no read in the loop, no other way out of it."""
    def fn(L, a, b, nm, par):
        k = 0
        for h, e in one_block_loops(L, a, b):
            rng = range(h + 1, e); T = {i: strip_cmt(L[i]) for i in range(h, e + 1)}
            if any(re.match(r'^\t[\{\}]|^#|^\t(?:for|while|do|switch)\b', T[i]) for i in rng): continue
            RW = {i: rw(L[i]) for i in range(h, e + 1)}; steps = {}
            for i in rng:
                m = STEP.match(L[i])
                if m: steps.setdefault(m.group(1), []).append((i, int(m.group(2))))
            tail = []; decl = []
            for i in rng:
                m = PURES.match(L[i])
                if not m or re.search(r'\w\(', re.sub(r'\b(?:uint32_t|uint64_t|int32_t|int64_t)\(|\(\(?u?int\d+_t\)\(?', '', m.group(3))) or 'ctx.' in m.group(3): continue
                x = m.group(1); ex = m.group(3); xs = r'(?<![\w.])%s\b' % re.escape(x)
                if x.endswith('xer') and m.group(2) != 'ca': continue
                if re.search(xs, ex): continue
                bad = False
                for j in range(h, e + 1):
                    if j == i: continue
                    t = T[j]
                    if x.endswith('xer'): t = re.sub(r', %s\)' % re.escape(x), ')', t) if re.search(r'\.compare', t) else t
                    if re.search(xs, t): bad = True; break
                late_reads = False
                if bad and not x.endswith('xer') and x not in {r for j in range(h, i) for r in RW[j][0] | RW[j][2]} and not any(re.search(xs, T[j]) for j in range(h, i)) and not any(x in RW[j][2] for j in range(i + 1, e + 1)) and not re.search(xs, T[e]):
                    bad = False; late_reads = True   # read further down the same turn only: the loop gets a register of its own for it
                if bad: continue
                sub = {}
                for r, f in set(IREG.findall(ex)):
                    W = [j for j in rng if r in RW[j][2]]
                    if not W: continue
                    s = steps.get(r, [])
                    if len(W) != len(s): bad = True; break
                    late = sum(c for j, c in s if j > i)
                    if late: sub[(r, f)] = late
                if bad or not IREG.search(ex): continue
                def back(q):
                    c = sub.get((q.group(1), q.group(2)))
                    if c is None: return q.group(0)
                    ty = {'u': 'uint', 's': 'int'}[q.group(2)[0]] + q.group(2)[1:] + '_t'
                    return '%s(%s.u64 - uint64_t(int64_t(%d)))' % (ty, q.group(1), c)
                tail.append('\t%s.%s = %s;  // (idea 1760: out of the loop)' % (x, m.group(2), IREG.sub(back, ex)))
                if late_reads:
                    y = 'lp%d_%s' % (i, x.replace('.', '_')); decl.append(y)
                    for j in range(i, e): L[j] = re.sub(xs, y, L[j]); T[j] = strip_cmt(L[j])
                else: L[i] = '\t// (idea 1760: made behind the loop) ' + L[i].strip().replace(';', ' ')
            if tail: L[e] = L[e].rstrip('\r') + '\n' + '\n'.join(tail) + ('\r' if L[e].endswith('\r') else ''); k += len(tail)
            if decl: L[a] = '\tPPCRegister ' + ', '.join(d + '{}' for d in decl) + ';\n' + L[a]
        return k
    each(root, fn, 'i1760_loop_leaves_copies_to_its_end', r'\n(?:loc_|LOC)')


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


i1760_loop_leaves_copies_to_its_end = _keep_reset_guard(i1760_loop_leaves_copies_to_its_end)

