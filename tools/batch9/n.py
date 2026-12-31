"""Port 1291 (tools/codegen_batch9.py): i4101, i4103."""
import re, glob, sys
def rd(p): return open(p, encoding='utf-8', newline='').read()
def wr(p, t): open(p, 'w', encoding='utf-8', newline='').write(t)
def idea(f): IDEAS[f.__name__] = f; return f
import os, collections
_VREG = re.compile(r'\bv(\d+)\b'); _VI = {}
def _vrw(i, more):
    """(volatile vectors read, written) by one guest instruction, as bit masks; more: vectors its C++ reads besides"""
    op, _, a = i.partition(' '); v = [int(x) for x in _VREG.findall(a)]; rd_ = 0
    for x in more: rd_ |= 1 << x if x < 14 else 0
    if not op.startswith(('v', 'lv', 'stv', 'dv', 'mtv', 'mfv')) or not v: return rd_, 0
    if op.startswith(('stv', 'mtv')): r, w = v, 0
    else:
        w = 1 << v[0] if v[0] < 14 else 0
        if op in ('vxor', 'vxor128', 'vandc', 'vandc128') and len(v) == 3 and v[1] == v[2]: r = []
        elif op in ('vrlimi128', 'vpkd3d128', 'vmaddcfp128', 'vnmsubfp128', 'vmaddfp128', 'vsel128'): r = v      # they read their target too
        else: r = v[1:]
    for x in r: rd_ |= 1 << x if x < 14 else 0
    return rd_, w
class VecInfo: pass
def vec_info(root):
    """entry: {function: volatile vectors its text reads before it writes them}; kept: [(function, callee or None for a pointer, vectors read behind that call without a write since)];
    G: {function: (its direct callees and tail jumps, whether it calls or jumps through a pointer)}"""
    if root in _VI: return _VI[root]
    ps = sorted(glob.glob(root + '/app/generated/renut_recomp.*.cpp'))
    V = VecInfo(); V.entry = {}; V.kept = []; V.G = {}; V.keep = {}; V.reach = {}
    HD = re.compile(r'(?:DEFINE_REX_FUNC\((?:sub_)?|static inline void inl_sub_)([0-9A-F]{8})'); T_ = {}; STUB = set()
    BR = re.compile(r'b(\w*)[+-]? .*?0x([0-9a-f]{8})$'); LN = re.compile(r'REX_STACK_(?:LANE|LANE_PLAIN|WORD)\((?:ctx\.)?v(\d+), ')
    for p in ps:
        t = rd(p); STUB |= {m.group(1) for m in re.finditer(r'\n\t// (bl 0x[0-9a-f]{8})\r?\n(?=\t// |loc_)', t)}
        for c in re.split(r'\n(?=DEFINE_REX_FUNC\(|static inline void inl_sub_)', t):
            m = HD.match(c)
            if m and m.group(1) not in T_: e = c.find('\n}'); T_[m.group(1)] = c[:e] if e > 0 else c
    V.seen = len(T_); known = set(T_) | {x[-8:].upper() for x in STUB}
    for f, c in T_.items():
        vec = '\n\t// v' in c or '\n\t// lv' in c or '\n\t// stv' in c or 'ctx.v' in c; B = [[f, []]]; q = None
        if not vec:
            I = re.findall(r'\n\t// (b[^\n\r]*)', c)
            V.G[f] = ({t for t in (m.group(2).upper() for m in map(BR.match, I) if m) if t in T_ and t != f}, any(i.startswith(('bctr', 'blrl')) for i in I)); continue
        for l in c.split('\n')[1:]:
            if l.startswith('\t// '):
                if B[-1][1] and re.match(r'b(?!l |ctrl|lrl)', B[-1][1][-1][0]): B.append(['+', []])      # a block ends at every branch
                q = [l[4:].strip().replace('\t', ' '), [], []]; B[-1][1].append(q)
            elif l.startswith('loc_'): B.append([l[4:12], []])
            elif q:
                if 'REX_STACK_' in l: q[1] += [int(x) for x in LN.findall(l)]
                if 'goto loc_' in l and q[0].startswith('bctr'): q[2] += re.findall(r'goto loc_(\w{8})', l)
        pos = {b: k for k, (b, I) in enumerate(B)}; n = len(B); suc = [set() for _ in B]; T = []; go = set(); ptr = False
        for k, (b, I) in enumerate(B):
            ev = []; end = False
            for i, more, tab in I:
                if i in STUB: continue      # the compiler's register save and restore stubs: no statement in the generated code
                r, w = _vrw(i, more)
                if r or w: ev.append((r, w))
                q = BR.match(i)
                if q and q.group(1) == 'l': ev.append(q.group(2).upper()); go.add(q.group(2).upper())
                elif i.startswith(('bctrl', 'blrl')): ev.append('*'); ptr = True
                elif q:
                    t = q.group(2).upper()
                    if t in pos: suc[k].add(pos[t])
                    else: go.add(t)
                    if q.group(1) == '': end = True
                elif i.startswith('bctr'):
                    if tab: suc[k] |= {pos[x] for x in tab if x in pos}
                    else: ptr = True
                    end = True
                elif i.startswith('blr'): end = True
            if not end and k + 1 < n: suc[k].add(k + 1)
            T.append(ev)
        V.G[f] = ({t for t in go if t in T_ and t != f}, ptr or bool(go - known))
        if not any(not isinstance(x, str) for ev in T for x in ev): continue
        li = [0] * n; aft = 0
        def back(k, rec):
            nonlocal aft
            o = 0
            for q in suc[k]: o |= li[q]
            for x in reversed(T[k]):
                if isinstance(x, str):
                    if rec and o: aft |= o; V.kept.append((f, None if x == '*' or x not in T_ else x, o))
                    o = 0
                else: o = o & ~x[1] | x[0]
            return o
        ch = True
        while ch:
            ch = False
            for k in range(n - 1, -1, -1):
                x = back(k, False)
                if x != li[k]: li[k] = x; ch = True
        for k in range(n): back(k, True)
        if li[0]: V.entry[f] = li[0]
        if aft: V.keep[f] = aft
    # what a caller reads behind a call: the callee's whole tree leaves it alone or answers in it
    V.args = 0
    for o in V.entry.values(): V.args |= o
    V.answers = 0; V.tree = dict(V.keep)
    for f, g, o in V.kept:
        r = callees(V, g)
        if r is None: V.answers |= o      # behind a pointer: anybody may answer in it
        else:
            for x in r: V.tree[x] = V.tree.get(x, 0) | o
    if V.seen < 1000: V.args = V.answers = 0x3FFF      # not the whole program: nothing is known
    _VI[root] = V; return V
def callees(V, g):
    """the functions reached from g by direct calls and jumps, or None where one of them goes through a pointer or is unknown"""
    if g is None: return None
    if g in V.reach: return V.reach[g]
    want = {g}; done = set()
    while want:
        f = want.pop(); done.add(f)
        if f not in V.G or V.G[f][1]: V.reach[g] = None; return None
        want |= V.G[f][0] - done
    V.reach[g] = done; return done
def vec_file(V, s):
    """(vectors nobody reads on entry nor behind a call, vectors nobody reads behind a call) for one copy's file"""
    o = 0
    for f in set(re.findall(r'\bf?_?sub_([0-9A-F]{8})\b', s)) & set(V.tree): o |= V.tree[f]
    return 0x3FFF & ~V.args & ~V.answers & ~o, 0x3FFF & ~V.answers & ~o
_VTO = re.compile(r'\b(?:f_sub_|sub_|n_)([0-9A-F]{8})\)?(?:::Native)?\(ctx\b|(REX_CALL_INDIRECT|__imp__|\w+\(ctx, base\))|\b(return);|(if \(s\.\w+\(\)\) return;)')
_KSK = re.compile(r'(RegSkip kSkip = \{)0x(\w+?)u, 0x(\w+?)u, \{0x(\w+?)ull, 0x(\w+?)ull\}, 0x(\w+?)u, (true|false), (true|false)(\})')
def skip_more(s, regs):
    """the copy's text with the names in regs added to its kSkip: the registers the PC's check of a copy against the original does not compare (dead after the return), and banjo_hot_poison_dead fills with
    garbage, so that a wrong proof shows. Never a register the game's compiler keeps over a call (r1, r2, r13-r31, f14-f31, v14-v31, v64 on, cr2-cr4)"""
    m = _KSK.search(s)
    if not m: return s
    g, f, v0, v1, cr = (int(m.group(k), 16) for k in range(2, 7)); ct, xe = m.group(7), m.group(8)
    for x in regs:
        k = re.fullmatch(r'(cr|r|f|v)(\d+)', x); n = int(k.group(2)) if k else 0; k = k.group(1) if k else x
        if k == 'r' and (n == 0 or 3 <= n <= 12): g |= 1 << n
        elif k == 'f' and n <= 13: f |= 1 << n
        elif k == 'v' and (n <= 13 or 32 <= n <= 63): v0 |= 1 << n
        elif k == 'cr' and n in (0, 1, 5, 6, 7): cr |= 1 << n
        elif k == 'ctr': ct = 'true'
        elif k == 'xer': xe = 'true'
    return s[:m.start()] + '%s0x%08Xu, 0x%08Xu, {0x%016Xull, 0x%016Xull}, 0x%02Xu, %s, %s%s' % (m.group(1), g, f, v0, v1, cr, ct, xe, m.group(9)) + s[m.end():]
@idea
def i4103_vectors_nobody_reads_not_handed_over(root):
    """`ctx.v0 = l_v0; ctx.v10 = l_v10; ...` in front of calls and at the returns, 16 bytes each: the compiler of the game passes v1 to v7 as arguments and answers in v1; it keeps nothing else in the
    volatile vectors over a call. Proven for the program at hand from its guest text (every path of every function: a vector read before it is written, from the entry on or from a call on): what no function reads
    on entry is not handed over at a call, whoever is called; what the called function's tree does not read on entry not to that one; what no caller reads behind a call not at a return. Where a function
    does read one behind a call (a helper that leaves it alone), its own copies and all of the helper's tree keep handing it over. (An earlier call's leftover is no argument of a later one: the base's idea 271.)"""
    V = vec_info(root); pat = re.compile(r'(?<=[ \t{;])ctx\.v(\d+) = ([lt])_v\1; ?'); n = nf = 0; C = collections.Counter()
    for p in HOT(root):
        s = rd(p)
        D, DR = vec_file(V, s); L = s.split('\n'); c = 0
        for k, l in enumerate(L):
            if 'ctx.v' not in l or '= l_v' not in l and '= t_v' not in l: continue
            def sub(m):
                b = 1 << int(m.group(1)) if len(m.group(1)) < 3 else 0
                if int(m.group(1)) > 13: return m.group(0)
                if D & b: C['nobody'] += 1; return ''
                if m.group(2) == 't': return m.group(0)
                q = _VTO.search(l, m.end())
                if not q or q.group(4): return m.group(0)
                if q.group(3):
                    if DR & b: C['return'] += 1; return ''
                elif q.group(1) and DR & b:
                    r = callees(V, q.group(1))
                    if r is not None and not any(V.entry.get(x, 0) & b for x in r): C['callee'] += 1; return ''
                return m.group(0)
            t = pat.sub(sub, l)
            if t != l: L[k] = t; c += 1
        t = skip_more('\n'.join(L), ['v%d' % i for i in range(14) if DR >> i & 1])
        if c or t != s: wr(p, t); nf += 1
    print('i4103_vectors_nobody_reads_not_handed_over: %s in %d files; arguments %s, answers %s, %d functions keep some' % (dict(C), nf, rn_(V.args), rn_(V.answers), len(V.tree)))
def rn_(m): return ' '.join('v%d' % i for i in range(14) if m >> i & 1) or '-'
def i4101_natives_leave_read_vectors_only(root):
    """A native of a matrix product leaves the fourteen vector registers of the original in the context: the last product's temporaries, dot products made for them alone and
    seven stp q, q. By the proof of 4103 (the program's whole guest text: no caller reads another vector than an answer in v1 behind a call without having written it) the others
    are neither made nor stored in the form that runs. Writes app/generated/native_vec_read.h, which cpu/hot/banjo_hand_natives.h asks for (kVecRead)."""
    V = vec_info(root); s = rd(root + '/app/src/cpu/hot/banjo_hand_natives.h')
    nats = {m.group(1) for m in re.finditer(r'\nnamespace n_([0-9A-F]{8}) \{(.*?)\n\}  // namespace n_', s.replace('\r', ''), re.S) if re.search(r'PutV\(|MatMul\(|ctx\.v\d', m.group(2))}
    un = 0x3FFF & ~V.answers
    for f, g, o in V.kept:
        if o & un and callees(V, g) & nats: un &= ~o
    wr(root + '/app/generated/native_vec_read.h', '// GENERATED by tools/codegen_batch9.py (port 1291, idea 4101): bit v set = something in the program reads vector register v behind a call\n'
       '// (every path of its guest text); a hand native leaves no other (cpu/hot/banjo_hand_natives.h, kVecRead).\n#pragma once\n#define RENUT_NATIVE_VEC_READ 0x%08Xu\n' % (0xFFFFFFFF & ~un))
    print('i4101_natives_leave_read_vectors_only: 1 places; mask %08X' % (0xFFFFFFFF & ~un))
