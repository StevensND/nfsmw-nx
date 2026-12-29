#!/usr/bin/env python3
"""renut-ultimate (2026-12-13, game-code idea 206): a game's prefetch rules found by trying them on a trace of the game.

A PC census build (RENUT_MISS_CENSUS) writes a trace of every memory access of some seconds of the game (logs/miss_trace.go
asks for one; app/src/cpu/miss_census.h). tools/miss_replay.cpp runs it through the timing model of the Switch's caches with any
rules, a second a set, and this script searches: the pointers behind which the threads wait longest, each with the look-aheads its
addresses allow (the object a fixed distance on, the array's own next lines, 1 to 8 visits ahead; the array's entry further on; what that entry points
to, up to three pointers along; what came after this pointer the last time; the target itself) and with fewer or more lines, for the L1 or the L2. The best of each stays if it saves more than
--least of all cycles; then every rule and every line has to prove itself against the rest, and what does not is dropped.
Last (port 1524) each line, and each two neighbours, are tried 8, 16 and 32 bytes further on and back: objects 1,840 bytes apart begin at four places of a
64-byte line in turn, and an ask for +1560 leaves +1568 on the next line, unasked, in one object of four. No ask more for it.
Rules are tuned on the first traces and judged on the last one, which the search never saw.

  python tools/prefetch_tune.py TRACE.bin [TRACE.bin ...] TEST.bin --sites logs/miss_trace_sites.txt --gen app/generated
      --raw RAW_GENERATED --replay miss_replay.exe --out app/src/cpu/hot/prefetch_ahead.txt [--top 60]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import miss_report as mr  # noqa: E402
import prefetch_ahead  # noqa: E402
import silent_stores  # noqa: E402

HOPS = (1, 2, 3, 4, 6, 8)


class Replay:
    def __init__(self, exe, traces, model, tmp):
        self.exe, self.traces, self.tmp, self.n = exe, traces, tmp, 0
        self.model = model.split()
        self.at = {}

    def ask(self, traces, sets, order):
        """The sets and an order to the replay that has these traces loaded (one is started the first time); its lines."""
        key = tuple(traces)
        if key not in self.at:
            self.at[key] = subprocess.Popen([self.exe] + list(traces) + ['--serve'] + RELATIVE_FILE + self.model, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        p, out = self.at[key], []
        for k, rules in enumerate(sets):
            p.stdin.write('set s%d\n' % k + ''.join('%d %s\n' % (r[0], r[1]) for r in rules + KEEP))
        p.stdin.write(order + '\n')
        p.stdin.flush()
        while True:
            l = p.stdout.readline()
            if not l or l.startswith('failed'):
                sys.exit('prefetch_tune: the replay failed')
            if l.startswith('done'):
                return out
            out.append(l)

    def close(self):
        for p in self.at.values():
            p.stdin.close()
            p.wait()

    def run(self, sets, traces=None):
        """Cycles of each rule set: [(all, {thread: (cycles, waited, waited in prefetches, prefetches)}, lines from the
        memory)]."""
        out = []
        for l in self.ask(traces or self.traces, sets, 'go'):
            w = l.split()
            out.append((int(w[1]), {int(x.split(':')[0]): tuple(int(v) for v in x.split(':')[1:]) for x in w[3:]}, int(w[2].split(':')[1])))
        if len(out) != len(sets):
            sys.exit('prefetch_tune: the replay failed')
        self.n += len(sets)
        return out

    def census(self, rules, sites, path):
        self.ask(self.traces, [rules], 'census|%s|%s' % (os.path.abspath(sites).replace('\\', '/'), path.replace('\\', '/')))


RELATIVE_FILE = []  # the same for the replay: its argument
RELATIVE = set()   # the words that are added to a base (tools/prefetch_ahead.py, relative()), by (file, line)
EARLIER = {}       # what told a waiting site's address beforehand (tools/miss_replay.cpp, "mine"): {site number: [[(rule's site, text)]]}, rules to try together
TOGETHER = {}      # the same by place: {site number: (waits, [(rule's site, text)])}, what one place tells of several waiting sites
SILENT = set()     # the stores that are loads now (tools/silent_stores.py), by (file, line)
KEEP = []          # --keep: rules in every set, never searched or dropped (a game's trail loads, another thread's rules)


def earlier(rp, rules, waits, path, hops=0, places_ok=None):
    """pgr4-nx: for each waiting site the rules that would have asked for its line: at an earlier access whose address, or whose
    word, lies at the same distance from the missing one time after time. Port 1557: or leads there through up to `hops` pointers in
    memory (array, via, path2, path3): ten earlier accesses, each by its likeliest way and by up to six at once: the objects of
    a short array are waited for side by side, so one asked for alone saves nothing, and all of them do."""
    ask = path + '.ask'
    with open(ask, 'w') as f:
        f.writelines('%d\n' % w for w in waits)
    rp.ask(rp.traces, [rules], 'mine|%s|%s|%d' % (ask.replace('\\', '/'), path.replace('\\', '/'), hops))
    found = {}
    for l in open(path):
        w, at, kind, d, share, lead = l.split()
        if places_ok is not None and int(at) not in places_ok:      # no rule can stand there: it takes nobody's place among the ten
            continue
        kind = {'a': 'ahead', 'v': 'lines'}.get(kind, kind.replace(':', ' '))
        found.setdefault(int(w), []).append((int(share) * min(int(lead), 160), int(at), kind, int(d), int(share), int(lead)))
    EARLIER.clear()
    TOGETHER.clear()
    # The waits of several loads of one function lie side by side as an array's do (a draw's textures: one object, five fields), and
    # one of them asked for alone saves nothing either: every place that leads to more than one wait, its likeliest way to each.
    places = {}
    for w, l in found.items():
        for at in {x[1] for x in l}:
            _, _, kind, d, share, _ = max(x for x in l if x[1] == at)
            places.setdefault(at, []).append((waits[w] * share, '%s %d' % (kind, d)))
    for at, l in places.items():
        texts = []
        for m, t in sorted(l, reverse=True):
            if t not in texts:
                texts.append(t)
        if len(texts) > 1:
            TOGETHER[at] = (sum(m for m, _ in l) / 1000, [(at, t) for t in texts[:8]])
    for w, l in found.items():
        l.sort(reverse=True)
        EARLIER[w], near, plain, ways = [], set(), 0, {}
        for _, at, kind, d, share, lead in l:
            if ' ' in kind:        # through pointers
                if at in ways or len(ways) < 10:
                    ways.setdefault(at, []).append('%s %d' % (kind, d))
                continue
            if plain >= 14:
                continue
            if (at, kind, d >> 5) in near:
                continue
            near.add((at, kind, d >> 5))
            plain += 1
            EARLIER[w].append([(at, '%s %d' % (kind, d))])
        for at, texts in ways.items():
            EARLIER[w].append([(at, texts[0])])
            if len(texts) > 1:
                EARLIER[w].append([(at, t) for t in texts[:6]])


def offsets(lines, n, least, most):
    """What to ask for of one target, the first needed first."""
    use = [(o, m / n, lead) for o, m, lead, by, key in lines if key in SILENT or not re.match(r'st|dcbz', by)]
    offs, _ = mr.cover([(o, m) for o, m, _ in use], least, most)
    return sorted(offs, key=lambda o: min([lead for q, m, lead in use if abs(q - o) < 48 and m >= least / 2] or [9999]))


def spell(offs, add, near):
    return ' '.join('%d%s' % (o + add, '' if k < near else 'f') for k, o in enumerate(offs))


def candidates(s, number, site):
    """Every rule text worth a try for the pointers one load fetches: [(site number, text)] lists."""
    step, regular, behind, link, chained, lines, jump, values, parent = s['src']
    n, me, out = max(1, s['n']), number[s['path'], s['line']], []
    shapes = []
    for least, most in ((0.1, 10), (0.2, 6), (0.3, 4), (0.15, 2), (0.15, 1)):
        offs = offsets(lines, n, least, most)
        if offs and offs not in shapes:
            shapes.append(offs)
    for offs in shapes:
        for near in sorted({0, min(2, len(offs)), min(4, len(offs)), len(offs)}):
            if values[1] >= 0.4 * n and 0 < abs(values[0]) < 16384:
                out += [[(me, 'lines ' + spell(offs, k * values[0], near))] for k in HOPS if abs(k * values[0]) < 60000]
            if regular >= 0.3 * n and 0 < abs(step) <= 1024:
                out += [[(me, 'array %d ' % (k * step) + spell(offs, 0, near))] for k in HOPS]
            if (s['path'], s['line']) in RELATIVE and regular >= 0.15 * n and 0 < abs(step) <= 1024:
                out += [[(me, 'rel %d ' % (k * step) + spell(offs, 0, near))] for k in HOPS]
            if chained >= 0.5 * n and link:
                out.append([(me, 'list %d ' % link + spell(offs, 0, near))])
            out.append([(me, 'lines ' + spell(offs, 0, near))])
        for near in sorted({0, len(offs)}):      # no step needed: what the game did after this object the last time
            out += [[(me, 'log %d 12 ' % v + spell(offs, 0, near))] for v in (2, 6)]
        # The pointer lies in what another one points to, and so on up to an array's entry: the fields on the way, each line a
        # visit earlier than it is read.
        up, fields = parent, []
        while up and up[2] >= 0.5 and up[0] in site and up[0] in number and len(fields) < 3 and site[up[0]]['src']:
            fields.insert(0, up[1])
            q = site[up[0]]
            st = q['src'][0]
            if q['src'][1] >= 0.3 * max(1, q['n']) and 0 < abs(st) <= 1024:
                at, kinds = number[up[0]], ('array', 'via', 'path2', 'path3')
                for k in (1, 2):
                    for near in (0, len(offs)):
                        chain = [(at, '%s %d %s' % (kinds[j], (k + len(fields) - j) * st, ' '.join(map(str, fields[:j + 1])))) for j in range(len(fields))]
                        out.append(chain + [(at, '%s %d %s ' % (kinds[len(fields)], k * st, ' '.join(map(str, fields))) + spell(offs, 0, near))])
                break
            up = q['src'][8]
    seen, uniq = set(), []
    for c in out:
        if str(c) not in seen:
            seen.add(str(c))
            uniq.append(c)
    return uniq


def walks(s, number):
    """The rules for a load that waits itself, not through a pointer it fetched: its own address further on."""
    me, far = number[s['path'], s['line']], [64, 128, 192, 256, 384, 512, -64, -128, -256]
    if s['src'] and s['src'][1] >= 0.4 * max(1, s['n']) and abs(s['src'][0]) >= 64:      # from object to object
        far += [k * s['src'][0] for k in HOPS if abs(k * s['src'][0]) < 60000]
    return [[(me, 'ahead %d%s' % (b, f))] for b in far for f in ('', 'f')] + [[(me, 'logat %d 12 0%s' % (v, f))] for v in (2, 6) for f in ('', 'f')]


OWN = {'lines': 1, 'ahead': 1, 'list': 2, 'log': 3, 'logat': 3, 'array': 2, 'rel': 2, 'via': 3, 'path2': 4, 'path3': 5}     # words in front of a rule's offsets


def along(text, by=(-32, -16, -8, 8, 16, 32)):
    """A rule's text with an offset some bytes along, and with two neighbours (at most 128 bytes apart) along together, which one alone may
    not show: [(their places in the text, the text)]."""
    w = text.split()
    at = {j: int(w[j].rstrip('f')) for j in range(OWN[w[0]], len(w))}
    line = sorted(at, key=at.get)
    out = []
    for js in [(j,) for j in at] + [p for p in zip(line, line[1:]) if at[p[1]] - at[p[0]] <= 128]:
        for d in by:
            out.append((js, ' '.join('%d%s' % (at[j] + d, 'f' * w[j].endswith('f')) if j in js else x for j, x in enumerate(w))))
    return out


def shifted(run, rules, best, least):
    """(rules, cycles, how many moved) with offsets some bytes along where that saves more than `least`: all tried alone, then one on top of the other."""
    def put(rules, k, js, text):
        now, new = rules[k][1].split(), text.split()
        for j in js:
            now[j] = new[j]
        return rules[:k] + [(rules[k][0], ' '.join(now), rules[k][2])] + rules[k + 1:]
    tries = [(k, js, t) for k, r in enumerate(rules) for js, t in along(r[1])]
    done, first = set(), best
    for c, (k, js, t) in sorted(zip([g[0] for g in run([put(rules, *t) for t in tries])], tries)) if tries else ():
        if c > first - least:
            break
        if not any((k, j) in done for j in js):
            now = put(rules, k, js, t)
            got = run([now])[0][0]
            if got < best - least:
                rules, best = now, got
                done.update((k, j) for j in js)
    return rules, best, len(done)


def without(text, k):
    """A rule's text without its k-th offset, or None."""
    w = text.split()
    own = OWN[w[0]]
    return ' '.join(w[:own + k] + w[own + k + 1:]) if len(w) - own > 1 and own + k < len(w) else None


ALONE = ' --stride-range 1'  # no regular step is followed by the processor itself


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('traces', nargs='+')
    ap.add_argument('--sites', required=True)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--raw', required=True)
    ap.add_argument('--replay', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--model', default='', help='other numbers for the replay, in quotes ("--ways 8 --memory 300"; tools/miss_replay.cpp)')
    ap.add_argument('--top', type=int, default=60, help='how many pointers to try in a round')
    ap.add_argument('--rounds', type=int, default=3)
    ap.add_argument('--all-threads', action='store_true', help='keep the threads that hardly wait')
    ap.add_argument('--silent', default='', help="the game's silent_stores.txt: its stores are loads in the build the rules are for")
    ap.add_argument('--logs', action='store_true', help='try the learned rules (log, logat) too: no gain on the console in Beautiful Katamari, docs/memory-predictor.md')
    ap.add_argument('--start', default='', help='begin with these rules instead of none')
    ap.add_argument('--keep', default='', help='rules in every set that the search neither changes nor drops (trail loads, '
                    "another thread's rules); written at the end of --out as they were")
    ap.add_argument('--earlier', type=int, default=0, help='also ask what told the addresses of the N sites that wait the most, anywhere before them')
    ap.add_argument('--hops', type=int, default=3, help='with --earlier: through up to so many pointers in memory (port 1557); 0: at a fixed distance only')
    ap.add_argument('--least', type=float, default=0.0003, help='the share of all cycles a rule has to save')
    ap.add_argument('--threads', default='', help="look for rules only where these of the recording's threads wait (1,3); the others run beside them: "
                    'alone a thread has the whole L2 and hardly waits. The processor\'s own prefetcher is left out. The search does this itself at the end for the threads it left out')
    a = ap.parse_args(argv)
    KEEP.clear()
    sys.stdout.reconfigure(line_buffering=True)      # into a file too: the search takes an hour, each find shows at once
    learn, test = (a.traces[:-1], a.traces[-1:]) if len(a.traces) > 1 else (a.traces, a.traces)
    number = {}
    for l in open(a.sites, encoding='utf-8'):
        i, _, rest = l.strip().partition(' ')
        f, _, line = rest.rpartition(' ')
        number[f, int(line)] = int(i)
    part, where = a.out + '.part', {}     # the rules so far, for a look or for --start; gone when the search ends

    def save(rules):
        with open(part, 'w', encoding='utf-8', newline='\n') as f:
            f.write('# The search is still running or was stopped (tools/prefetch_tune.py): its rules so far.\n')
            f.writelines('%s %s\n' % (where[x], t) for x, t, _ in rules if x in where)
    with tempfile.TemporaryDirectory() as tmp:
        rules, model = [], a.model
        # the guest addresses to the trace's sites
        path = os.path.join(tmp, 'all.txt')
        with open(path, 'w') as f:
            f.writelines('%d %s %d 1 0 0 0\n' % (i, k[0], k[1]) for k, i in number.items())
        at = {}
        for s in mr.sites(path, a.gen, a.raw):
            if s['pc'] and '?' not in s['pc']:
                at.setdefault(int(s['pc'], 16), (s['path'], s['line']))
        # pgr4-nx: the words a base is added to (an audio graph's offsets, a table's places), and where the sum is used first
        words = prefetch_ahead.relative_file(a.raw, {x: number[k] for x, k in at.items()}, os.path.join(tmp, 'rel.txt'))
        if words:
            RELATIVE.update(at[x] for x in words)
            RELATIVE_FILE[:] = ['--rel', os.path.join(tmp, 'rel.txt')]
            print('%d words that a base is added to' % len(words))
        if a.silent:
            SILENT.update(at[x] for x in silent_stores.load_rules(a.silent) if x in at)
            if SILENT:
                model += ' --loads ' + ','.join(str(number[k]) for k in SILENT)
        if a.start:
            for x, l in prefetch_ahead.at_loads(prefetch_ahead.load_rules(a.start), 'prefetch_tune').items():
                if x in at:
                    rules += [(number[at[x]], ' '.join([k] + [prefetch_ahead.plain(v) for v in num]), number[at[x]]) for k, num in l]
        if a.keep:
            kept = prefetch_ahead.at_loads(prefetch_ahead.load_rules(a.keep), 'prefetch_tune')
            for x, l in kept.items():
                if x in at:
                    KEEP.extend((number[at[x]], ' '.join([k] + [prefetch_ahead.plain(v) for v in num]), None) for k, num in l)
            print('%d rules kept as they are (--keep), %d of their places not in the trace' % (len(KEEP), sum(x not in at for x in kept)))
        # Threads that hardly wait for the memory (an audio mixer) are half of a trace and nothing to win: left out of the search.
        probe = Replay(a.replay, learn, model, tmp)
        share = {t: v[1] / max(1, v[0]) for t, v in probe.run([[]])[0][1].items()}
        idle = [t for t in share if share[t] < 0.08 and not a.threads]
        probe.close()
        # Port 1556: but a mixer's delay lines wait too (Beautiful Katamari's reverb: 5 % of the thread here, more on the console). Threads that wait at all
        # get a search of their own behind this one, with all threads in the replay. The model's processor follows every regular step by itself, however many
        # run side by side; the console's does not follow a mixer's twenty, so these threads are measured and searched without it.
        later = []
        if idle and not a.all_threads and a.rounds > 0:
            probe = Replay(a.replay, learn, model + ALONE, tmp)
            later = [t for t, v in probe.run([[]])[0][1].items() if t in idle and v[1] >= 0.02 * v[0]]
            probe.close()
        if a.threads:
            model += ' --census-threads ' + a.threads + ALONE
        if idle and not a.all_threads:
            print('threads that hardly wait, left out: ' + ', '.join(map(str, idle)))
        rp = Replay(a.replay, learn, model + (' --drop ' + ','.join(map(str, idle)) if idle and not a.all_threads else ''), tmp)
        start, best = (x[0] for x in rp.run([[], rules]))
        why, tried = {}, {}
        print('no rules: %.4g cycles' % start + ('; %d to begin with: %.2f %% of them gone' % (len(rules), 100 * (start - best) / start) if rules else ''))
        if a.rounds <= 0:  # only judge the rules of --start on the last trace
            rp.census(rules, a.sites, os.path.join(tmp, 'census.txt'))
            S = mr.sites(os.path.join(tmp, 'census.txt'), a.gen, a.raw)
        for turn in range(a.rounds):
            path = os.path.join(tmp, 'census.txt')
            rp.census(rules, a.sites, path)
            S = mr.sites(path, a.gen, a.raw)
            # The sites are lines of the files the recorder was built from: in any other tree they are other instructions.
            seen, right = sum(s['n'] for s in S), sum(s['n'] for s in S if re.match(r'l|st|dcb|ic', s['insn'] or ''))
            if right < 0.9 * seen:
                sys.exit('prefetch_tune: only %.0f %% of the recorded accesses are loads or stores in %s: not the generated code the recorder was built from' % (100 * right / max(1, seen), a.gen))
            site = {(s['path'], s['line']): s for s in S}
            where.update((number[k], s['pc']) for k, s in site.items() if k in number and s['pc'])
            before = best
            known = [s for s in S if s['pc'] and '?' not in s['pc'] and s['insn']]
            if a.earlier:
                # A rule's place has to be a plain load with a known address. The load that waits need not have one (port 1557): in the body of a
                # helper or a native there is none, and thirteen such loads held 3.9 % of all waits in Beautiful Katamari.
                plain = {number[s['path'], s['line']]: s for s in known if (s['path'], s['line']) in number and re.match(r'l(?:[bhw]z|ha|wa|d|fs|fd)u?x? ', s['insn'])}
                # (by its trips to the memory, not only by what it stood: a load in another's shadow hardly stands, see TOGETHER)
                trips = {int(l.split()[2]): int(l.split()[3]) for l in open(path, encoding='utf-8', errors='replace') if l.startswith('# trips: ')}
                top = [(max(s['l2'], trips.get(number.get((s['path'], s['line'])), 0)), number.get((s['path'], s['line']))) for s in S if s['insn'] and re.match(r'l', s['insn'])]
                top = sorted(top, key=lambda x: -x[0])[:a.earlier]
                earlier(rp, rules, {w: m for m, w in top if w is not None and m * 160 >= a.least * start / 4}, os.path.join(tmp, 'mine.txt'), a.hops, plain)
            work = [(s['src'][2], 0, k) for k, s in enumerate(known) if s['src'] and re.match(r'lwzu?x? ', s['insn'])]
            if a.earlier:
                known += [s for s in S if s['insn'] and (not s['pc'] or '?' in s['pc']) and EARLIER.get(number.get((s['path'], s['line'])))]
                work += [(s['l2'], 2, k) for k, s in enumerate(known) if EARLIER.get(number.get((s['path'], s['line'])))]
                here = {number.get((s['path'], s['line'])): k for k, s in enumerate(known)}
                work += [(m, 3, here[at]) for at, (m, _) in sorted(TOGETHER.items(), key=lambda x: -x[1][0])[:a.top // 2] if at in plain and at in here]
            work += [(s['l2'], 1, k) for k, s in enumerate(known) if s['pc'] and '?' not in s['pc'] and re.match(r'l(?:[bhw]z|ha|wa|d|fs|fd)u?x? ', s['insn'])]
            most = a.top + sum(w[1] == 3 for w in work)      # (the sets by place come on top)
            for waits, own_walk, k in sorted(work, reverse=True)[:most]:
                s = known[k]
                name = s['func'] or '%s:%d' % (s['file'], s['line'])
                me = number.get((s['path'], s['line']))
                if me is None or waits * 160 < a.least * start:
                    continue
                wait, me = me, {0: me, 1: -me, 2: me + (1 << 24), 3: me + (2 << 24)}[own_walk]
                own = [r for r in rules if r[2] == me]
                rest = [r for r in rules if r[2] != me]
                if own_walk == 2:
                    raw = [[(x, t + f) for x, t in c] for c in EARLIER[wait] if c[0][0] in plain and (not c[0][1].startswith('lines') or plain[c[0][0]]['insn'].startswith('lwz')) for f in ('', 'f')]
                elif own_walk == 3:
                    whole = [(x, t) for x, t in TOGETHER[wait][1] if not t.startswith('lines') or plain[x]['insn'].startswith('lwz')]
                    raw = [[(x, t + f) for x, t in whole[:n]] for n in sorted({2, 3, 5, len(whole)}) if 1 < n <= len(whole) for f in ('', 'f')]
                else:
                    raw = walks(s, number) if own_walk else candidates(s, number, site)
                cand = [[(x, t, me) for x, t in c] for c in raw]
                if not a.logs:
                    cand = [c for c in cand if not c[0][1].startswith('log')]
                got = rp.run([rest + c for c in cand] or [[]])
                if not cand:
                    continue
                k = min(range(len(cand)), key=lambda k: got[k][0])
                if cand[k][0][1].startswith('log'):      # how far ahead, how long a log
                    w = cand[k][0][1].split()
                    more = [[(cand[k][0][0], ' '.join([w[0], str(v), str(b)] + w[3:]), me)] for v in (1, 2, 3, 4, 6, 8, 12) for b in (7, 8, 9, 10, 11, 12, 13)]
                    cand, got = cand + more, got + rp.run([rest + c for c in more])
                    k = min(range(len(cand)), key=lambda k: got[k][0])
                if got[k][0] < best - (a.least if not own else 0) * start:
                    gain = got[k][0] - best
                    rules, best = rest + cand[k], got[k][0]
                    for x, _, _ in cand[k]:
                        why.setdefault(x, '%s %s' % (name, s['insn']))
                    tried[me] = s
                    save(rules)
                    print('  %s %s %-26s %-60s %+.2f %%' % (name, s['pc'], s['insn'], ' + '.join(t for _, t, _ in cand[k])[:60], 100 * gain / start))
            # each rule and each line against all the others
            while rules:
                cut = [rules[:k] + rules[k + 1:] for k in range(len(rules))]
                for k, r in enumerate(rules):
                    for j in range(len(r[1].split())):
                        t = without(r[1], j)
                        if t:
                            cut.append(rules[:k] + [(r[0], t, r[2])] + rules[k + 1:])
                got = rp.run(cut)
                k = min(range(len(cut)), key=lambda k: got[k][0])
                if got[k][0] > best + 0.1 * a.least * start:
                    break
                rules, best = cut[k], got[k][0]
            save(rules)
            print('round %d: %d rules, %.2f %% of the cycles gone (%d sets tried)' % (turn + 1, len(rules), 100 * (start - best) / start, rp.n))
            if before - best < a.least * start:
                break
        if a.rounds > 0:      # once, at the end: ten sets and more for each line
            rules, best, moved = shifted(rp.run, rules, best, a.least * start)      # (less than a rule has to save is chance)
            save(rules)
            print('%d lines some bytes along: %.2f %% of the cycles gone (%d sets tried)' % (moved, 100 * (start - best) / start, rp.n))
        pc = {number[s['path'], s['line']]: s for s in S if (s['path'], s['line']) in number}
        rp.model = model.split()      # the judge sees every thread
        final = rp.run([[]] + [rules] + [rules[:k] + rules[k + 1:] for k in range(len(rules))], test)
        base, full = final[0], final[1]
        entries = prefetch_ahead.entry_lines(a.start, a.keep) if a.start else []      # not in the search; read before --out is written: it may be the same file
        kept_lines = [l for l in open(a.keep, encoding='utf-8') if re.match(r'[0-9A-Fa-f]{8}\s', l)] if a.keep else []      # (--out may be the same file)
        with open(a.out, 'w', encoding='utf-8', newline='\n') as f:
            f.write('# Prefetch rules (tools/prefetch_ahead.py), found by tools/prefetch_tune.py on a trace of this game.\n')
            order = sorted(range(len(rules)), key=lambda k: -final[2 + k][0])
            for k in order:
                x, t, _ = rules[k]
                f.write('%s %s    # %s: without it %+.2f %% of the cycles\n' % (pc[x]['pc'], t, why.get(x, ''), 100 * (final[2 + k][0] - full[0]) / base[0]))
            f.writelines(entries)
            if a.keep:  # as they were given, their comments too
                f.write('# Kept as given (--keep %s):\n' % os.path.basename(a.keep))
                f.writelines(kept_lines)
        print('%s: %d rules; on a trace the search did not see: %.2f %% of the cycles gone' % (a.out, len(rules), 100 * (base[0] - full[0]) / base[0]))
        print('  lines from the memory, which the other threads pay for: %+.0f %%' % (100 * (full[2] - base[2]) / max(1, base[2])))
        for th in sorted(base[1], key=lambda t: -base[1][t][0]):
            b, r = base[1][th], full[1].get(th, (0, 0, 0, 0))
            print('  thread %d: %.4g -> %.4g cycles (%+.1f %%), waiting %.0f -> %.0f %%, in prefetches %.1f %%' % (
                th, b[0], r[0], 100 * (r[0] - b[0]) / b[0], 100 * b[1] / b[0], 100 * r[1] / max(1, r[0]), 100 * r[2] / max(1, r[0])))
        rp.close()
        if os.path.exists(part):
            os.remove(part)
    if later:
        print('now the threads left out that wait a little: ' + ', '.join(map(str, later)))
        again = [x for k in ('sites', 'gen', 'raw', 'replay', 'out', 'silent', 'top', 'least') if getattr(a, k) != '' for x in ('--' + k, str(getattr(a, k)))]
        return main(a.traces + again + ['--model=' + a.model, '--rounds', '1', '--keep', a.out, '--threads', ','.join(map(str, later))])
    return 0


if __name__ == '__main__':
    sys.exit(main())
