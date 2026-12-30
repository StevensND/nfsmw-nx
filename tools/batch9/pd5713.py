"""Batch 9, agent PD, ideas 5711 and 5713: a hand-over whose value the context holds already on the ways that run often. Stands right behind i500d."""
import collections
import importlib.util
import inspect
import os
import re

_LIB = {}


def lib(name):
    """batch 9's own modules p.py (the graph of a copy, its members, what a call touches) and p602.py (who can see a context field)"""
    if name not in _LIB:
        spec = importlib.util.spec_from_file_location('batch9_%s_for_pd' % name, os.path.join(os.path.dirname(os.path.abspath(__file__)), name + '.py'))
        m = _LIB[name] = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(m)
        if name == 'p602':      # i602g's solver up to its answer: h, {function: its graph with .O = what can be seen behind each statement}
            src = inspect.getsource(m.unseen_stores)
            a = "    for g in order:\n        for i, t in enumerate(g.T):\n            if t and t[0] == 's'"
            if src.count(a) != 1:
                raise ValueError('p602.unseen_stores has another form')
            exec(src[:src.index(a)].replace('IN, g.O = solve_bwd(g, tr, g.out)', 'IN, g.O = solve_bwd(g, tr, g.out); g.I = IN').replace('def unseen_stores(', 'def seen_after(').replace('return ed', 'return None') + '    return h, {g.name: g for g in order}\n', m.__dict__)
    m = _LIB[name]
    g = globals()
    for k in ('HOT', 'EVERY', 'open', 'glob'):      # (the driver's: it holds the files in memory)
        if k in g:
            setattr(m, k, g[k])
    return m


def chances(P, f):
    """per node of f: [(node behind it, how often a run of the node goes there)], by the text's own hints (p.py's freq)"""
    o = []
    for nd in f.nodes:
        if nd.k == 'C' and len(nd.succ) == 2 and nd.succ[0] is not nd.succ[1]:
            x = P.prob(f, nd, None)
            o.append([(nd.succ[0].i, x), (nd.succ[1].i, 1 - x)])
        else:
            o.append([(q.i, 1.0 / len(nd.succ)) for q in nd.succ])
    return o


INF = float('inf')


class Net:
    """a smallest cut (Dinic's way)"""

    def __init__(n):
        n.to, n.cap, n.adj, n.ix = [], [], [], {}

    def node(n, x):
        k = n.ix.get(x)
        if k is None:
            k = n.ix[x] = len(n.adj)
            n.adj.append([])
        return k

    def edge(n, a, b, c):
        a, b = n.node(a), n.node(b)
        n.adj[a].append(len(n.to))
        n.to.append(b)
        n.cap.append(c)
        n.adj[b].append(len(n.to))
        n.to.append(a)
        n.cap.append(0.0)
        return len(n.to) - 2

    def cut(n, s, t):
        """the nodes on s's side of a smallest cut; None: there is no finite one"""
        s, t = n.node(s), n.node(t)
        while True:
            lev = {s: 0}
            q = collections.deque([s])
            while q:
                x = q.popleft()
                for e in n.adj[x]:
                    if n.cap[e] > 1e-9 and n.to[e] not in lev:
                        lev[n.to[e]] = lev[x] + 1
                        q.append(n.to[e])
            if t not in lev:
                return set(lev)
            it = [0] * len(n.adj)
            while True:
                path, x = [], s
                while x != t:
                    while it[x] < len(n.adj[x]):
                        e = n.adj[x][it[x]]
                        if n.cap[e] > 1e-9 and lev.get(n.to[e]) == lev[x] + 1:
                            break
                        it[x] += 1
                    else:
                        if not path:
                            break
                        x = n.to[path.pop() ^ 1]
                        it[x] += 1
                        continue
                    path.append(e)
                    x = n.to[e]
                if x != t:
                    break
                c = min(n.cap[e] for e in path)
                if c == INF:
                    return None
                for e in path:
                    if n.cap[e] != INF:
                        n.cap[e] -= c
                    if n.cap[e ^ 1] != INF:
                        n.cap[e ^ 1] += c


def held_somewhere(P, h):
    """{function: per node, the registers whose value the context holds on SOME way to it}. p.py's own answer (mIN) takes a member that loses a register on one of its ways for one that loses it on all; here a member counts by its ways:
    what it holds at a return whatever came in, and what it hands through on one of its ways. Only a list of places worth a look: what goes is asked of p.py's strict analysis."""
    full = (1 << 260) - 1
    thru, T = {}, {}
    for f in h.order:
        t = []
        for i, e in enumerate(f.eff):
            g, k = f.T[i]
            if e and e.call and e.call[0] == 'm' and e.call[1] in thru:
                c, z = P.refs_of(h, e, f)
                if z is not None:
                    m0, m1 = thru[c.name]
                    for a, x in z:
                        b = h.b(x)
                        if a == 'l_' + x and not h.bs(e.wr) & b:
                            if m0 & b:
                                g |= b
                            if m1 & b:
                                k &= ~b
            t.append((g, k))
        T[f.name] = t
        tr = lambda i, x: (x & ~t[i][1]) | t[i][0]
        x = f.X.i
        thru[f.name] = tuple(P.solve_fwd(f, tr, v, 0, False)[0][x] if f.X.pred else 0 for v in (0, full))
    o = {}
    for f in h.F:
        t = T.get(f.name, f.T)
        o[f.name] = P.solve_fwd(f, lambda i, x: (x & ~t[i][1]) | t[i][0], full if f.refs else 0, 0, False)[0]
    return o


def ways(P, h, calls, hot, X, by, bit, ch, stop, room):
    """the net of the ways from where ctx.X stops holding l_X to the hot stores of X: 'S' = lost, 'T' = a hot store may as well stay; the ways that may be cut {edge: (function, from, to)}. None: not to be told"""
    b = h.b(X)
    net, at = Net(), {}
    seen, st = set(), []
    for w, f, i in hot:
        net.edge((f.name, i), 'T', w)
        st.append((f, i))
        seen.add((f.name, i))
    lent = lambda z: any(a == 'l_' + x and x == X for a, x in z)
    other = lambda z: any((x == X) != (a == 'l_' + X) for a, x in z)

    def on(g, j):
        if (g.name, j) not in seen:
            seen.add((g.name, j))
            st.append((g, j))

    while st:
        g, q = st.pop()
        if len(seen) > 20000:
            return None
        nq = g.nodes[q]
        if nq.k == 'E' or not nq.pred:
            if not calls.get(g.name):
                return None         # (the root's entry: its registers come from the context by a statement of its own)
            for c, i, z in calls[g.name]:
                if z is None or other(z) or not lent(z):
                    return None
                net.edge((c.name, i), (g.name, q), INF)
                on(c, i)
            continue
        for pn in nq.pred:
            j = pn.i
            gen, kill = g.T[j]
            e = g.eff[j]
            m = None
            if gen & b:
                continue
            if e and e.call and e.call[0] == 'm' and e.call[1] in h.by:
                m, z = P.refs_of(h, e, g)
                if z is None or other(z):
                    return None
                if not lent(z):
                    m = None
            c = by[g.name].I[q] if g.name in by else None
            free = c is not None and not c & bit and not stop[g.name][q] and not stop[g.name][j] and nq.k != 'X' and room(pn, nq)
            cap = 1.3 * g.fr[j] * g.en * sum(x for k, x in ch[g.name][j] if k == q) + 0.001 if free else INF    # (dearer than it is: the hints are rough, and a store that moves for next to nothing often moves to the wrong side)
            if m is not None:       # (its ways back: from its return)
                k = net.edge((m.name, m.X.i), (g.name, q), cap)
                on(m, m.X.i)
            elif kill & b:
                k = net.edge('S', (g.name, q), cap)
            else:
                k = net.edge((g.name, j), (g.name, q), cap)
                on(g, j)
            if free:
                at[k] = (g.name, j, q)
    return net, at


KEPT = re.compile(r'\bREX_DECLINED\((f_sub_[0-9A-F]{8}), base, s\);')
PLAIN = re.compile(r'(::Native\(ctx, base, s\)\) \{ )(f_sub_[0-9A-F]{8})\(ctx, base, s\);')


def declined_as_calls(s):
    """3505's stub written as the call it makes, for the reader (p.py knows only that form). None: the copy has both forms, so the way back would not be certain"""
    if 'REX_DECLINED(' not in s:
        return s, False
    if PLAIN.search(s):
        return None, False
    t = KEPT.sub(r'\1(ctx, base, s);', s)
    return (t, True) if 'REX_DECLINED(' not in t and declined_back(t) == s else (None, False)


def declined_back(t):
    return PLAIN.sub(r'\1REX_DECLINED(\2, base, s);', t)


def held_where_it_runs(root, name, members):
    """`ctx.X = l_X;` that finds l_X in the context already on some ways, not on all: the store is written on the ways that by the text's own hints run least and that every way from where the value was lost to the hot
    stores goes over (a smallest cut), and only where i602g's solver says that nobody can see ctx.X there before it is written again (a store nobody sees changes nothing). Then the graph is made anew, and every hand-over goes for which i500d's own analysis finds the value held on EVERY way in (a store of
    what is there changes nothing). A copy that does not get fewer stores by the hints stays as it was. No table of the tree (tools/reg_liveness.py): nothing is changed."""
    P, Q = lib('p'), lib('p602')
    P.summaries(root)
    Q.summaries(root)
    LA, EN, UN, why = Q.liveness(root)
    if why:
        print('%s: 0 places (%s)' % (name, why))
        return
    ins = dele = copies = 0
    for p in P.HOT(root):
        r = p[-10:-2]
        if r not in LA:
            continue
        s, stubs = declined_as_calls(P.rd(p))
        if s is None:
            continue
        h = P.Hdr(s)
        if len(h.by) != len(h.F) or 'asm goto' in s or 'rex_told' in s:       # (two forms of one member under one name, a jump table in assembly, an argument p.py does not know: not read)
            continue
        if not any(e and e.st for f in h.F for e in f.eff):
            continue
        P.touch(h)
        P.sync(h)
        P.freqs(h)
        calls = collections.defaultdict(list)
        for f in h.F:
            for i, e in enumerate(f.eff):
                if e and e.call and e.call[0] == 'm' and e.call[1] in h.by:
                    calls[e.call[1]].append((f, i, P.refs_of(h, e, f)[1]))
        some = held_somewhere(P, h) if members else {f.name: f.mIN for f in h.F}
        want = collections.defaultdict(list)
        for f in h.F:
            for i, e in enumerate(f.eff):
                if e and e.st and Q.reg_bit(e.st) and (some[f.name][i] or 0) & h.b(e.st) and not f.sIN[i] & h.b(e.st) and f.fr[i] * f.en > 0:
                    want[e.st].append((f.fr[i] * f.en, f, i))
        if not want:
            continue
        seen = Q.seen_after(s, r, LA[r], collections.Counter(), EN, None, UN)
        if seen is None:
            continue
        hq, by = seen
        ch = {f.name: chances(P, f) for f in h.F}
        stop = {f.name: P.stops(f) for f in h.F}
        ed = P.Ed(s)
        INS = collections.defaultdict(lambda: collections.defaultdict(int))
        k = 0
        for X, hot in sorted(want.items()):
            u = ways(P, h, calls, hot, X, by, hq.b(X), ch, stop, ed.room)
            if u is None:
                continue
            net, at = u
            side = net.cut('S', 'T')
            if side is None:
                continue
            for e, (g, i, q) in at.items():
                if net.to[e ^ 1] in side and net.to[e] not in side:
                    INS[g][i, q] |= h.b(X)
                    k += 1
        if not k or not all(P.has_room(h.by[g], ed, v) for g, v in INS.items()):
            continue
        k = sum(P.place(h, h.by[g], ed, v, lambda v: ' '.join('ctx.%s = l_%s;' % (x, x) for x in h.ns(v))) for g, v in sorted(INS.items()))
        k_in = k
        t = ed.text()
        k = P.Hdr(t)
        P.touch(k)
        P.sync(k)
        P.freqs(k)
        ed = P.Ed(t)
        gone = 0
        for f in k.F:
            for i, e in enumerate(f.eff):
                if e and e.st and f.sIN[i] & k.b(e.st):
                    ed.kill(f.nodes[i])
                    gone += 1
        def runs(x):
            return sum(f.fr[i] * f.en for f in x.F for i, e in enumerate(f.eff) if e and e.st)
        if not gone:
            continue
        t = ed.text()
        k = P.Hdr(t)
        P.freqs(k)
        if runs(k) >= runs(h) * (1 - 1e-6):
            continue
        P.wr(p, declined_back(t) if stubs else t)
        ins += k_in
        dele += gone
        copies += 1
    print('%s: %d stores out, %d in, %d copies' % (name, dele, ins, copies))


def i5711_held_where_it_runs(root):
    """a store of what the context holds already on the ways that run often: held_where_it_runs, places as p.py's analysis of one function has them"""
    held_where_it_runs(root, 'i5711_held_where_it_runs', False)


def i5713_held_where_it_runs_through_members(root):
    """5711 with its places taken over the members' ways too (held_somewhere): a member that loses a register on one of its ways only (an early return in front) loses it there and not on all. In the place of i5711, not beside it."""
    held_where_it_runs(root, 'i5713_held_where_it_runs_through_members', True)
