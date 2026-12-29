#!/usr/bin/env python3
"""renut-ultimate (2026-12-28, port 1850): trail loads for a place of the game that no recording saw (docs/memory-predictor.md, "Another place").

tools/stall_loads.py (port 1555) finds the loops of such a place and writes their prefetch rules; this takes what is in no loop, and most of it is in none (its
--trail runs both).

A rule list is as good as the places its recordings were made in. Beautiful Katamari's came from its demo levels; in the hub, whose
code no recording had seen, a tenth of the main thread's time stood at loads that waited 30 to 240 cycles a visit and wrote no trail. This
adds such loads to a list that stays as it is otherwise (tools/trail_tune.py makes a new one). Three sources:

  recordings     --place DIR[=GEN] --place DIR[=GEN] ... --replay miss_replay.exe --raw RAW
                 the best one: a folder a busy place of the game, each with its logs/miss_trace_*.bin and miss_trace_sites.txt (GEN: the tree of its recorder,
                 --gen if not given). What still waits in one of them with the list as it is writes the trail. With --rounds N (they take hours and
                 pay only where a load of --start runs all the time in another place) each load stays if all the places together gain by
                 it. The last recording of each place is kept out of the search and says at the end what the list is worth there.

  the console    --samples rex_profile.log ... --elf app/out/switch/renut [--objects DIR] --gen GEN
                 [--counts LATER EARLIER [--elsewhere LATER EARLIER]]
                 where the thread's samples stand (rex_profile = true), instruction by instruction: real waits. The ELF needs the hot
                 copies' line tables: CMake -DBANJO_SWITCH_GAME_LINES=ON (the same code and the same NRO; checked instruction by instruction), or, for
                 a build that is there already, --objects: those units compiled once more with its own flags and -g1.
                 --counts: logs/hot_counts.txt of a PC run at the same place (--banjo_hot_count=true), copied twice, some 100 s apart:
                 how often each block runs a frame. With it a wait has a price a visit, which tells a trip to the memory (100 and
                 more cycles) from one to the L2 (some 20), where a helper on another core has already done what it can.
                 --elsewhere: the same of another place (more than one: the option again). A load that hardly waits there but is visited
                 all the time would pay its write for nothing: it is left out if that is more than it wins here.
  the recorder   --census logs/miss_census.txt --gen GEN of its tree: its loads that wait in the modelled L2, as in trail_tune.py.

  python tools/trail_add.py --rules app/src/cpu/hot/prefetch_ahead.txt --raw RAW --gen GEN --samples ... --elf ... --out NEW.txt

--trial writes them as `trail 1`: the in-run A/B's target 688 has the helper pass over just these in its off half, so one console run says what they are
worth (rex/trail.h, kTrial). Then --settle (with --rules and --out alone) makes plain `trail` rules of them, or takes them out: --settle no.

A pointer chain needs nothing of its own: the trail writes addresses, so every link is one more load that writes its line. The console's
samples know what really waits, but not what an ask costs somewhere else (Beautiful Katamari: 84 loads of the hub's samples were worth 4.4 % of the main thread's time there in the
model, and cost the draw thread 3.5 % in the levels): with recordings at hand give their list to the search too, --rules with --start NEW.txt.
"""
import argparse
import bisect
import collections
import glob
import os
import re
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import miss_report as mr  # noqa: E402
import prefetch_ahead  # noqa: E402
import silent_stores  # noqa: E402
import trail_tune  # noqa: E402

NEAR = 25       # cycles: what a visit still waits when the line comes from the L2
POST = 5        # cycles: the trail's write itself, at every visit
TOOLS = 'C:/devkitPro/devkitA64/bin/aarch64-none-elf-'

# ---- the console's samples


def samples(paths, thread, fps):
    """({pc: samples}, the thread's CPU in ms a frame): the busiest thread whose name begins so, from the ten-second reports of
    rex_profile.log in which the game ran at `fps` or more."""
    out, ms, n = collections.Counter(), 0.0, 0
    for path in paths:
        cpu, per, frames, ok, who = collections.Counter(), collections.defaultdict(collections.Counter), 0.0, False, None
        for l in open(path, encoding='utf-8', errors='replace'):
            if l.startswith('==== '):
                m = re.match(r'==== [\d.]+ s \| mode: normal \| game ([\d.]+) fps', l)
                ok, who = bool(m and fps <= float(m.group(1)) < 1000), None
                frames += float(m.group(1)) if ok else 0
                continue
            m = re.match(r'-- thread (\d+) "([^"]*)": CPU ([\d.]+)%', l)
            if m:
                who = (m.group(2), m.group(1))
                cpu[who] += float(m.group(3)) * ok
            elif l.startswith('-- '):
                who = None
            else:
                m = re.match(r'\s+[\d.]+%\s+pc image\+0x([0-9a-f]+) x(\d+)', l)
                if m and ok and who:
                    per[who][int(m.group(1), 16)] += int(m.group(2))
        mine = [t for t in cpu if t[0].startswith(thread) and per[t]]
        if not mine:
            sys.exit('trail_add: %s has no samples of a thread "%s..." at %g frames a second and more' % (path, thread, fps))
        t = max(mine, key=lambda x: cpu[x])
        k = sum(per[t].values())
        out.update(per[t])
        ms, n = ms + 10.0 * cpu[t] / frames * k, n + k
    return out, ms / n


def tool(name, *args):
    r = subprocess.run([os.environ.get('RENUT_AARCH64', TOOLS) + name] + list(args), capture_output=True, text=True, errors='replace')
    if r.returncode:
        sys.exit('trail_add: %s: %s' % (name, r.stderr.strip()[:300]))
    return r.stdout


def symbols(text):
    """[(address, size, name)] of nm -S, sorted."""
    out = [(int(m.group(1), 16), int(m.group(2), 16), m.group(3)) for m in re.finditer(r'^([0-9a-f]+) ([0-9a-f]+) [tTwW] (\S+)$', text, re.M)]
    return sorted(out)


def listing(text):
    """[(offset, word, instruction, [(file, line), ...] innermost first, has a relocation)] of objdump -d -r -l --inlines."""
    out, at = [], []
    for l in text.split('\n'):
        m = re.match(r'\s*([0-9a-f]+):\t([0-9a-f]{8})\s+(\S.*)$', l)
        if m:
            out.append([int(m.group(1), 16), int(m.group(2), 16), re.sub(r'\s+', ' ', m.group(3).split('//')[0]).strip(), at, False])
            continue
        if re.match(r'\s+[0-9a-f]+: R_AARCH64_', l):
            if out:
                out[-1][4] = True
            continue
        m = re.match(r'(inlined by )?(\S.*?):(\d+)(?: \(.*\))?$', l)
        if m:
            one = [(os.path.basename(m.group(2).replace('\\', '/')), int(m.group(3)))]
            at = at + one if m.group(1) else one
    return out


class Code:
    """The instructions of the build the samples come from, each with its lines: from the ELF's own line tables, or from objects
    compiled the same way with -g1, which count only where every instruction is the ELF's."""

    def __init__(self, elf, objects):
        self.elf, self.syms = elf, symbols(tool('nm', '-S', elf))
        self.tables = bool(re.search(r' \.debug_line\s', tool('objdump', '-h', elf)))
        with open(elf, 'rb') as f:
            head = f.read(64)
            at, size, n = struct.unpack_from('<Q', head, 32)[0], *struct.unpack_from('<HH', head, 54)
            f.seek(at)
            rows = [struct.unpack('<IIQQQQQQ', f.read(size)[:56]) for _ in range(n)]
        self.parts = [(r[3], r[5], r[2]) for r in rows if r[0] == 1]     # PT_LOAD: address, size in the file, place there
        self.at = [s[0] for s in self.syms]
        self.where, self.other = {}, []
        for o in sorted(glob.glob(os.path.join(objects, '*.o')) + glob.glob(os.path.join(objects, '*.obj'))) if objects else []:
            for m in re.finditer(r'^\s*\d+ (\.text\S*)\s+([0-9a-f]{8})\s', tool('objdump', '-h', o), re.M):
                self.where.setdefault(re.sub(r'^\.text\.(?:(?:hot|unlikely|startup|exit)\.)?', '', m.group(1)), []).append((o, m.group(1), int(m.group(2), 16)))

    def function(self, pc):
        i = bisect.bisect_right(self.at, pc) - 1
        return self.syms[i] if i >= 0 and pc < self.syms[i][0] + max(4, self.syms[i][1]) else None

    def words(self, a, size):
        for at, n, place in self.parts:
            if at <= a and a + size <= at + n:
                with open(self.elf, 'rb') as f:
                    f.seek(place + a - at)
                    return struct.unpack('<%dI' % (size // 4), f.read(size // 4 * 4))
        return (0,) * (size // 4 + 1)

    def lines(self, sym):
        """{address: (instruction, lines)} of a function, {} without line tables of just this code."""
        a, size, name = sym
        if self.tables and name not in self.where:
            own = listing(tool('objdump', '-d', '-l', '--inlines', '--start-address=0x%x' % a, '--stop-address=0x%x' % (a + size), self.elf))
            if any(i[3] for i in own):
                return {i[0]: (i[2], i[3]) for i in own}
        words = self.words(a, size)
        for o, section, n in self.where.get(name, []):
            made = listing(tool('objdump', '-d', '-r', '-l', '--inlines', '-j', section, o)) if n >= size else []
            if made and all(rel or words[off // 4] == w for off, w, _, _, rel in made if off < size):
                return {a + off: (t, at) for off, _, t, at, _ in made if off < size}
        self.other.append(name)
        return {}


# ---- from a line of a hot copy to the guest's load

KIND = {'U32': ('lwz', 'lwzx', 'lwzu', 'lwzux', 'lwa', 'lwax', 'lwarx', 'lfs', 'lfsx', 'lfsu'), 'U16': ('lhz', 'lhzx', 'lhzu', 'lha', 'lhax', 'lhau'),
        'U8': ('lbz', 'lbzx', 'lbzu', 'lbzux'), 'U64': ('ld', 'ldx', 'ldu', 'ldarx', 'lfd', 'lfdx', 'lwz')}
KIND['H'] = KIND['U16']
WIDTH = {'ldrb': 'U8', 'ldrsb': 'U8', 'ldrh': 'U16', 'ldrsh': 'U16'}
LOAD = re.compile(r'l\w+ ')   # (a lwarx too, since port 1856)
STACK = 1       # r1: the guest's own frame is no rule's business


def asked(text):
    """[(kind, displacement or None, the registers of its address)] of the loads a generated statement makes."""
    out = []
    for m in re.finditer(r'\bREX_LOAD(_D)?_(U32|U16|U8|U64|H)(?:_R)?\(', text):
        i = j = m.end()
        depth = 1
        while j < len(text) and depth:
            depth += (text[j] == '(') - (text[j] == ')')
            j += 1
        args = text[i:j - 1]
        d = re.search(r', (-?\d+)$', args) if m.group(1) else None
        regs = [int(x) for x in re.findall(r'(?<![A-Za-z0-9])(?:[a-z]+_)?r(\d+)\b', args)]
        out.append((m.group(2), int(d.group(1)) if d else None, regs))
    return out


class Guest:
    def __init__(self, raw, gen):
        self.raw = {int(f[-8:], 16): v for f, v in mr.instructions(raw).items()}
        self.starts = sorted(self.raw)
        self.gen, self.texts = gen, {}
        # (where another way comes in: every target a branch names)
        self.labels = {int(x, 16) for v in self.raw.values() for _, t in v if t[0] == 'b' for x in re.findall(r'0x([0-9a-f]{8})$', t)}

    def text(self, name):
        """The lines of a hot copy (n_X.h) or of the generated code; [] for any other file."""
        if name not in self.texts:
            path = os.path.join(self.gen, 'hot', name) if re.match(r'n_[0-9A-F]{8}\.h$', name) else os.path.join(self.gen, name) if '_recomp.' in name else ''
            self.texts[name] = open(path, encoding='utf-8', errors='replace').read().split('\n') if path and os.path.isfile(path) else []
        return self.texts[name]

    def owner(self, a):
        i = bisect.bisect_right(self.starts, a) - 1
        return self.starts[i] if i >= 0 else None

    def place(self, name, line):
        """(the statement, the guest function it is from, the label above it, its block's number in the copy) of a line."""
        L, label, block = self.text(name), None, None
        if not 0 < line <= len(L):
            return '', None, None, None
        for i in range(line - 1, -1, -1):
            m = mr.LOC.match(L[i].strip())
            if m and label is None and self.starts[0] <= int(m.group(1), 16) < self.starts[-1] + 0x100000:
                label = int(m.group(1), 16)
            m = re.search(r'\bs\.Hit\((\d+)\)', L[i])
            if m and block is None:
                block = int(m.group(1))
            m = re.search(r'\bf_sub_([0-9A-F]{8})\(PPCContext ?&', L[i]) or prefetch_ahead.FUNC.match(L[i])
            if m and not L[i].rstrip().endswith(';'):
                return L[line - 1], int(m.group(1), 16), label, block
        return L[line - 1], None, label, block

    def loads(self, name, line, insn):
        """The guest loads [(address, function, instruction)] that a machine load at this line can be: none if nobody can tell."""
        text, func, label, _ = self.place(name, line)
        if func is None or 'REX_PF_' in text:       # (our own asks are no loads of the game)
            return []
        m = re.search(r'#(-?\d+)\]', insn)
        disp, wide = int(m.group(1)) if m else None, WIDTH.get(insn.split()[0])
        # the statement's own words: behind the label above it, up to the next way out, or else a little further on
        at = label if label is not None and label >= func else func
        here = [x for x in self.raw.get(self.owner(at), []) if x[0] >= at]
        stop = next((k for k, x in enumerate(here) if x[1].split(' ')[0] in ('b', 'blr', 'bctr')), len(here))
        for part in (here[:stop + 1], here[:120]):
            got = []
            for kind, d, regs in asked(text):
                for a, t in part:
                    op, _, args = t.partition(' ')
                    if op not in KIND[kind]:
                        continue
                    q = re.search(r',(-?\d+)\(r(\d+)\)$', args)
                    if q:
                        if int(q.group(1)) != (d or 0) or int(q.group(2)) not in regs or int(q.group(2)) == STACK:
                            continue
                    elif d is not None or not set(int(x) for x in re.findall(r',r(\d+)', args)) & set(regs):
                        continue
                    got.append((a, t))
            if got:
                return self.first(got)
        # moved by the compiler: the function's only loads (two at most) with the machine's own displacement
        if disp is None or disp < 8:
            return []
        kinds = KIND[wide] if wide else KIND['U32'] + KIND['U64']
        got = [(a, t) for a, t in self.raw.get(self.owner(func), []) if t.split(' ')[0] in kinds and re.search(r',%d\(r(?!1\))\d+\)$' % disp, t)]
        return [(a, self.owner(a), t) for a, t in got] if 0 < len(got) <= 2 else []

    def beside(self, a, others):
        """Has the line of the load at `a` been written down just before: does a load in `others` (addresses) read within 64 bytes of it
        through the same register, in the same straight stretch, with that register not written in between?"""
        code = self.raw.get(self.owner(a), [])
        k = next((k for k, x in enumerate(code) if x[0] == a), None)
        m = re.search(r',(-?\d+)\((r\d+)\)$', code[k][1]) if k is not None else None
        if not m:
            return False
        for j in range(k - 1, -1, -1):
            op, _, args = code[j][1].partition(' ')
            if code[j + 1][0] in self.labels or op[0] == 'b' or m.group(2) in prefetch_ahead.written(op, args):
                return False
            q = re.search(r',(-?\d+)\((r\d+)\)$', args)
            if code[j][0] in others and q and q.group(2) == m.group(2) and abs(int(q.group(1)) - int(m.group(1))) < 64:
                return True
        return False

    def first(self, got):
        """Of loads that read the same words the first one, of others all; a line that names more than two says nothing."""
        out, seen = [], set()
        for a, t in sorted(set(got)):
            if t.partition(',')[2] not in seen:
                seen.add(t.partition(',')[2])
                out.append((a, self.owner(a), t))
        return out if len(out) <= 2 else []


def counts(later, earlier):
    """{(copy, block): entries a frame} between two copies of logs/hot_counts.txt; a frame: what most functions are entered as often as."""
    def read(path):
        return {(w[0][-8:], int(w[1])): int(w[2]) for w in (l.split() for l in open(path, encoding='utf-8') if not l.startswith('#')) if len(w) == 3}
    a, b = read(earlier), read(later)
    d = {k: v - a.get(k, 0) for k, v in b.items() if v > a.get(k, 0)}
    calls = collections.Counter(v for (_, block), v in d.items() if block == 0 and v > 100)
    if not calls:
        sys.exit('trail_add: %s has nothing that %s has not' % (later, earlier))
    frames = calls.most_common(1)[0][0]
    return {k: v / frames for k, v in d.items()}


def from_samples(a, guest, rules):
    """{address: (function, instruction, why, its blocks in the copies)} of the loads without a rule where the thread stands."""
    pcs, ms = samples(a.samples, a.thread, a.fps)
    code, visits = Code(a.elf, a.objects), counts(*a.counts) if a.counts else None
    there = [counts(*c) for c in a.elsewhere] if visits else []
    total = sum(pcs.values())
    cycles = ms * a.mhz * 1000 / total       # a frame's cycles that one sample stands for
    by = collections.defaultdict(dict)
    for pc, n in pcs.items():
        s = code.function(pc)
        if s:
            by[s][pc] = n
    wait, told, dark, known = collections.Counter(), collections.defaultdict(set), 0, 0
    for s in sorted(by, key=lambda x: -sum(by[x].values())):
        if sum(by[s].values()) < a.least * total:
            continue
        lines = code.lines(s)
        for pc, n in by[s].items():
            insn, at = lines.get(pc, ('', []))
            if not insn.startswith('ld') or re.search(r'\[(?:sp|x27)\b', insn):
                continue
            own = next((x for x in at if guest.text(x[0])), None)
            got = guest.loads(own[0], own[1], insn) if own else []
            if not got:
                dark += n
            for g in got:
                wait[g] += n / len(got)
                told[g].add((own[0][2:10], guest.place(*own)[3]))
    trails = {x for x, l in rules.items() if any(kind == 'trail' for kind, _ in l)}
    out, all_, most, dear, blind = {}, 0, 0.0, 0, 0
    for g, n in wait.most_common():
        often = sum(visits.get(k, 0) for k in told[g]) if visits else 0
        each = n * cycles / often if often else 0
        if n < a.least * total or (often and (each < a.cycles or each <= NEAR + POST)):
            continue
        if g[0] in rules:
            known += n
            continue
        all_ += n
        if visits and not often:        # (another thread may be there all day: its price is not known)
            blind += 1
            continue
        wins = n * cycles - often * (NEAR + POST)
        if visits and wins < POST * sum(c.get(k, 0) for c in there for k in told[g]):
            dear += 1
            continue
        most += wins
        out['%08X' % g[0]] = ('sub_%08X' % g[1], g[2], '%.0f cycles a visit, %.0f visits a frame' % (each, often) if often else '%.0f cycles a frame' % (n * cycles), told[g])
    for x in sorted(out):
        if guest.beside(int(x, 16), trails | {int(y, 16) for y in out if y < x}):
            del out[x]
    print('%d samples, %.3f ms a frame: %.1f %% at loads that wait and have no rule (%s), %.1f %% at such with one; %.1f %% at loads that no line of the game\'s names%s' % (
        total, ms, 100 * all_ / total, 'at most %.1f %% to win' % (100 * most / cycles / total) if visits else 'no counts: L2 or memory, nobody can say',
        100 * known / total, 100 * dark / total, '; without line tables: ' + ', '.join(code.other[:5]) if code.other else ''))
    if visits:
        print('the new loads: %.0f visits a frame, a word of the trail each%s' % (
            sum(visits.get(k, 0) for v in out.values() for k in v[3]), ''.join('; elsewhere %.0f' % sum(c.get(k, 0) for v in out.values() for k in v[3]) for c in there)
            + ('; %d more would cost elsewhere what they win here' % dear if dear else '') + ('; %d left out that nobody counted' % blind if blind else '')))
    return out


def from_census(a, rules):
    S = [s for s in mr.sites(a.census, a.gen, a.raw) if s['insn'] and LOAD.match(s['insn']) and s['pc'] and '?' not in s['pc']]
    all_, native, out = sum(s['l2'] for s in S), trail_tune.replaced(), {}
    for s in S:
        if s['l2'] >= max(20, all_ * 1e-4) and s['l2'] >= a.ratio * s['n'] and s['func'].replace('sub_', '') not in native and int(s['pc'], 16) not in rules:
            out[s['pc']] = (s['func'], s['insn'], 'the recorder: %d of %d visits wait' % (s['l2'], s['n']), ())
    return out


class Place:
    """One place's recordings: its loads' addresses by its own site numbers, and the replay."""

    def __init__(self, folder, gen, a, tmp):
        self.name, number = os.path.basename(os.path.normpath(folder)), {}
        self.traces = sorted(glob.glob(os.path.join(folder, '*.bin')))
        self.sites = os.path.join(folder, 'miss_trace_sites.txt')
        if len(self.traces) < 2 or not os.path.isfile(self.sites):
            sys.exit('trail_add: %s: two recordings or more (*.bin) and their miss_trace_sites.txt' % folder)
        for l in open(self.sites, encoding='utf-8'):
            m = re.match(r'(\d+) (.*) (\d+)$', l.rstrip('\n'))       # (the game may have written half of the last line)
            if m:
                number[m.group(2), int(m.group(3))] = int(m.group(1))
        self.out, self.at, self.what = os.path.join(tmp, 'census_%s.txt' % self.name), {}, {}
        with open(self.out, 'w') as f:
            f.writelines('%d %s %d 1 0 0 0\n' % (i, k[0], k[1]) for k, i in number.items())
        for s in mr.sites(self.out, gen, a.raw):
            n = number.get((s['path'], s['line']))
            if n is not None and s['pc'] and '?' not in s['pc'] and s['insn']:
                self.at.setdefault(int(s['pc'], 16), []).append(n)
                self.what[n] = (int(s['pc'], 16), s['func'], s['insn'])
        rel, silent = os.path.join(tmp, 'rel_%s.txt' % self.name), silent_stores.load_rules(a.silent) if a.silent else ()
        words = prefetch_ahead.relative_file(a.raw, {x: v[0] for x, v in self.at.items()}, rel)
        checked = [str(n) for x in silent for n in self.at.get(x, ())]
        self.exe, self.model = a.replay, a.model.split() + (['--loads', ','.join(checked)] if checked else []) + (['--rel', rel] if words else [])

    def by_site(self, rules):
        """rules: 'ADDRESS (a number) kind numbers', as this place's sites; what the place never ran is left out."""
        out = []
        for l in rules:
            x, _, rest = l.partition(' ')
            out += ['%d %s' % (n, rest) for n in self.at.get(int(x), ())]
        return out

    def open(self, traces):
        self.replay = trail_tune.Replay(self.exe, [os.path.abspath(t) for t in traces], self.model)

    def run(self, sets):
        return self.replay.run([self.by_site(s) for s in sets])

    def waits(self, rules):
        """{address: (waits, visits, function, instruction)} of the loads that wait with these rules"""
        self.replay.ask([self.by_site(rules)], 'census|%s|%s' % (os.path.abspath(self.sites).replace('\\', '/'), self.out.replace('\\', '/')))
        out, all_ = {}, 0
        for w, n, site in trail_tune.census(self.out):
            all_ += w
            x, func, insn = self.what.get(site, (0, '', '-'))
            if LOAD.match(insn) and not re.search(r'\(r%d\)$' % STACK, insn):
                b = out.get(x, (0, 0))
                out[x] = (b[0] + w, b[1] + n, func, insn)
        return out, all_


class Together:
    """The places as one replay, for trail_tune.settle: a set's cost is the mean of its costs in the places, each against the list as it was."""

    def __init__(self, places, rules):
        self.places, self.base = places, [trail_tune.cost(p.run([rules])[0]) for p in places]

    def run(self, sets):
        got = [[trail_tune.cost(x) / b for x in p.run(sets)] for p, b in zip(self.places, self.base)]
        return [(1e9 * sum(x) / len(x), 0, {}) for x in zip(*got)]


def from_places(a, rules):
    old = ['%d %s' % (x, ' '.join([k] + [prefetch_ahead.plain(v) for v in num if k != 'trail'])) for x, l in rules.items() for k, num in l if k != 'run']
    guest, native, trails = Guest(a.raw, a.gen), trail_tune.replaced(), {x for x, l in rules.items() if any(k == 'trail' for k, _ in l)}
    begin = {x for x, l in prefetch_ahead.load_rules(a.start).items() if x not in rules and any(k == 'trail' for k, _ in l)} if a.start else set()
    with tempfile.TemporaryDirectory() as tmp:
        places = [Place(*(d.rpartition('=')[::2] if '=' in d else (d, a.gen)), a, tmp) for d in a.place]
        cand, more, what = set(begin), set(), {}
        for p in places:
            p.open(p.traces[:-1])
            got, all_ = p.waits(old)
            some = {x: v for x, v in got.items() if x not in rules and v[2].replace('sub_', '') not in native}
            for x, (w, n, func, insn) in some.items():
                if w >= all_ * a.least_waits and w >= a.ratio * n:
                    cand.add(x)
                elif w >= all_ * a.least_waits and w >= a.ratio / 5 * n:
                    more.add(x)
                what.setdefault(x, []).append((func, insn, '%s: %.0f %% of its visits wait' % (p.name, 100 * w / max(1, n))))
            print('%s: %d loads wait and have no rule: %.0f %% of all it waits for' % (p.name, len(some), 100 * sum(v[0] for v in some.values()) / max(1, all_)))
        known = {x: v for p in places for v in p.what.values() for x in v[:1]}
        cand = {x for x in cand if x in known}
        keep = set()
        for x in sorted(cand):
            if not guest.beside(x, trails | keep):
                keep.add(x)
        both = Together(places, old)
        chosen = trail_tune.settle(both, old, sorted(keep), sorted(more - keep)[:400], a.rounds)
        for p in places:
            p.replay.close()
            p.open(p.traces[-1:])
            before, after = p.run([old, old + ['%d trail' % x for x in chosen]])
            p.replay.close()
            print('%s, on a recording the search did not see: %+.2f %% of all threads, %+.1f %% lines from the memory; %s' % (
                p.name, 100 * (after[0] / before[0] - 1), 100 * (after[1] / max(1, before[1]) - 1),
                ', '.join('thread %d %+.2f %% (waiting %.1f -> %.1f %%)' % (t, 100 * (after[2][t][0] / v[0] - 1), 100 * v[1] / v[0], 100 * after[2][t][1] / after[2][t][0])
                          for t, v in sorted(before[2].items(), key=lambda i: -i[1][0])[:3])))
    out = {}
    for x in chosen:
        func, insn = known[x][1:]
        out['%08X' % x] = (func, insn, '; '.join(w[2] for w in what.get(x, [])) or 'from ' + os.path.basename(a.start), ())
    return out


def write(path, text):
    with open(path + '.new', 'w', encoding='utf-8', newline='') as f:
        f.write(text)
    os.replace(path + '.new', path)


def main(args=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--rules', required=True, help='the list as it is; every line of it stays')
    ap.add_argument('--raw', default='', help='the generated code as the code generator wrote it')
    ap.add_argument('--gen', default='', help='app/generated of the tree the samples (or the census) come from')
    ap.add_argument('--out', required=True)
    ap.add_argument('--samples', nargs='+', default=[])
    ap.add_argument('--elf', default='')
    ap.add_argument('--objects', default='')
    ap.add_argument('--counts', nargs=2, metavar=('LATER', 'EARLIER'))
    ap.add_argument('--elsewhere', nargs=2, action='append', default=[], metavar=('LATER', 'EARLIER'))
    ap.add_argument('--census', default='')
    ap.add_argument('--place', action='append', default=[], metavar='DIR[=GEN]', help="a place's recordings; once for each place")
    ap.add_argument('--replay', default='', help='with --place: tools/miss_replay.cpp, compiled')
    ap.add_argument('--model', default='', help='with --place: more options for the replay (docs/memory-predictor.md)')
    ap.add_argument('--start', default='', help='with --place: a list whose trail loads the search looks at too')
    ap.add_argument('--silent', default='', help="with --place: the game's silent_stores.txt")
    ap.add_argument('--rounds', type=int, default=0, help='with --place: how often the search goes over the loads, one at a time')
    ap.add_argument('--least-waits', type=float, default=2e-4, help="with --place: a load with a smaller share of the place's waits is left out")
    ap.add_argument('--thread', default='Main', help='what the name of the thread begins with')
    ap.add_argument('--fps', type=float, default=50, help='only reports at so many frames a second and more')
    ap.add_argument('--mhz', type=float, default=1020)
    ap.add_argument('--cycles', type=float, default=30, help='a visit that waits this long is worth asking for')
    ap.add_argument('--least', type=float, default=2e-4, help='a load with a smaller share of the samples is left out')
    ap.add_argument('--ratio', type=float, default=0.1, help='with --census and --place: so many of its visits wait')
    ap.add_argument('--trial', action='store_true', help='the new ones as `trail 1`')
    ap.add_argument('--settle', nargs='?', const='yes', choices=['yes', 'no'], help='only: the loads on trial stay (yes) or go (no)')
    a = ap.parse_args(args)
    text = open(a.rules, encoding='utf-8', newline='').read()
    if a.settle:
        tried = re.compile(r'^([0-9A-Fa-f]{8} trail) 1(?=\s)' if a.settle == 'yes' else r'^[0-9A-Fa-f]{8} trail 1\s[^\n]*\n', re.M)
        new, n = tried.subn(r'\1' if a.settle == 'yes' else '', text)
        write(a.out, new)
        print('%s: %d loads on trial %s' % (a.out, n, 'stay' if a.settle == 'yes' else 'taken out'))
        return 0
    if not a.raw or not a.gen or bool(a.samples) != bool(a.elf) or not (a.samples or a.census or a.place) or a.place and (a.samples or a.census or not a.replay):
        ap.error('--raw and --gen, and --samples with --elf, or --census, or both; or --place with --replay')
    if a.elsewhere and not a.counts:
        ap.error('--elsewhere is held against --counts')
    rules = prefetch_ahead.load_rules(a.rules)
    new = from_census(a, rules) if a.census else from_places(a, rules) if a.place else {}
    if a.samples:
        new.update(from_samples(a, Guest(a.raw, a.gen), rules))
    end = '\r\n' if '\r\n' in text else '\n'
    write(a.out, (text if text.endswith('\n') or not text else text + end) + ''.join(
        '%s trail%s    # %s %s: %s%s' % (x, ' 1' if a.trial else '', g, i, why, end) for x, (g, i, why, _) in sorted(new.items())))
    print('%s: %d loads more write the trail' % (a.out, len(new)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
