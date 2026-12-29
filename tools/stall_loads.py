#!/usr/bin/env python3
"""renut-ultimate (port 1555, 2026-12-27): the loops that wait for memory on the console and that no prefetch rule reaches, and the rules for them.

The rules of app/src/cpu/hot/prefetch_ahead.txt come from recordings (docs/memory-predictor.md), and a recording knows only the scene it was made in: what the game does
elsewhere has no rule, however long it waits. A console profile (rex_profile.log) has every scene that was played. This reads one and lists the game's functions by the time
they stand at a load that is no spill (the sampled instruction or the one before it: a sample falls on the load that waits or on its first use), those without a rule only
(--all: every one), with the game's own loads behind the dearest places.

From the generated text it then writes the rules, for the loads whose loop says where the next ones will be:

  - the load's own register moves on by a fixed step a turn (64 bytes or more): `ahead`;
  - its pointer comes from an array the loop steps through, straight or through up to two more pointers: `array`, `via`, `path2`;
  - its pointer comes from a list's node: `via` at the load of the next node; or, where the function has walked the same list before and kept nothing (a count nobody reads),
    `array` in that walk, so that the objects are on their way before the second one starts, and `path3` in the second for what these point to.

A pointer that is the function's argument is followed into the function that calls it, if only one loop of the game does. How far ahead: a loop that waits W for every B it works
has to ask W / B turns early, so the samples say it (1 to 8 turns, as tools/prefetch_tune.py tries), and more than four lines on their way go into the L2. No rule: under --least
samples at the load, in a copy the compiler put with the cold code, at a store, where a load of the rule's address has a rule already, where the pointer has more than one origin
or none that steps, and where the loads a place may stand for lie in different loops. A rule changes nothing in the game (tools/prefetch_ahead.py), only its speed: the next profile
says what it gave.

  python tools/stall_loads.py rex_profile.log [...] --bin renut.nro|renut.elf --map renut.map [--gen app/generated] [--rules FILE] [--min 10] [--from-report 2] [--all]
      [--least 10] [--write]

--trail (the last option; port 1850): what waits and is in no such loop, or in none at all, writes the trail instead: with the loops' rules written, everything behind this option goes
to tools/trail_add.py, which takes the same profile and adds the loads (one for those of one line). It needs --raw and --elf, --counts tells the memory from the L2:
  python tools/stall_loads.py rex_profile.log --bin renut.nro --map renut.map --gen GEN --write --trail --raw RAW --elf renut --counts LATER EARLIER --trial

--min: microseconds a frame at loads. --from-report: leave out the windows before this one (the boot, the menus). --write: the rules found go to the end of the rules' file."""
import argparse
import bisect
import collections
import glob
import os
import re
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import guest_count  # noqa: E402  port 1221
import hot_data_carry  # noqa: E402
import prefetch_ahead  # noqa: E402


def load(w):
    """The offset a plain A64 load reads at behind its base register, None for an offset in a register; False: no load, a prefetch, or a load from the stack."""
    if (w & 0x0A000000) != 0x08000000:
        return False
    kind, vector, base = w >> 27 & 7, w >> 26 & 1, w >> 5 & 31
    if base == 31 and kind != 3:
        return False
    if kind == 7:
        size, opc = w >> 30, w >> 22 & 3
        if not (opc & 1 if vector else opc and not (size == 3 and opc == 2)):
            return False
        if w >> 24 & 1:
            return (w >> 10 & 0xFFF) << (4 if vector and opc == 3 else size)
        if w >> 21 & 1:
            return None
        at = 0 if w >> 10 & 3 == 1 else w >> 12 & 0x1FF     # (post-indexed: read first, moved on after)
        return at - 512 if at & 256 else at
    if kind == 5:
        if not w >> 22 & 1:
            return False
        at = w >> 15 & 0x7F
        return (at - 128 if at & 64 else at) << (2 + (w >> 30) if vector else 2 + (w >> 31))
    return 0 if kind == 1 and w >> 22 & 1 and not vector else False


def windows(lines, first):
    """(seconds, fps, [(thread, CPU per cent, {place in the image: samples})]) of each report from number `first` on that ran at 20 frames a second or more."""
    out, n, now, at = [], -1, None, None
    for l in lines:
        m = re.match(r'==== ([\d.]+) s \|.*?game ([\d.]+) fps', l)
        if m:
            n, at = n + 1, None
            now = (float(m[1]), float(m[2]), []) if n >= first and 20 <= float(m[2]) < 1000 and float(m[1]) > 1 else None
            if now:
                out.append(now)
            continue
        m = now and re.match(r'-- thread \d+ "(.*?)(?: \([^"]*)?": CPU ([\d.]+)%', l)
        if m:
            at = {}
            now[2].append((m[1], float(m[2]), at))
            continue
        if l.startswith('-- '):
            at = None
        m = at is not None and re.match(r'\s+[\d.]+%\s+pc image\+0x([0-9a-f]+) x(\d+)', l)
        if m:
            at[int(m[1], 16)] = at.get(int(m[1], 16), 0) + int(m[2])
    return out


def guest(name):
    """The game's function a symbol is the code of, 0 for the port's own."""
    m = re.search(r'(?:sub|n)_([0-9A-F]{8})', name)
    return int(m[1], 16) if m and 'reset_guard' not in name else 0


class Text:
    """The game's instructions, from the generated files' comments: a function's when it is asked for, and who calls whom."""

    def __init__(self, gen):
        self.at, self.callers, self.done = {}, collections.defaultdict(set), {}
        for path in sorted(glob.glob(os.path.join(gen, '*_recomp.*.cpp'))):
            t = open(path, encoding='utf-8', errors='replace').read()
            for m in re.finditer(r'^DEFINE_REX_FUNC\w*\(sub_([0-9A-F]{8})\) \{\n(.*?)^\}', t, re.M | re.S):
                f = int(m[1], 16)
                self.at[f] = (path, m.start(2), m.end(2))
                for to in set(re.findall(r'^\t// bl? 0x([0-9a-f]{8})', m[2], re.M)):
                    self.callers[int(to, 16)].add(f)

    def __call__(self, f):
        """[(address, instruction, its operands)] of the function at f."""
        if f not in self.done:
            out, k = [], 0
            if f in self.at:
                path, a, b = self.at[f]
                for l in open(path, encoding='utf-8', errors='replace').read()[a:b].split('\n'):
                    if l.startswith('loc_'):
                        k = guest_count.at_label(l, f, k)
                    m = prefetch_ahead.INSN.match(l)
                    if m:
                        out.append((f + 4 * k, m[1], m[2] or ''))
                        k += 1
            self.done[f] = out
        return self.done[f]

    def called(self, f):
        return {int(m[1], 16) for _, op, args in self(f) if op == 'bl' for m in [re.match(r'0x([0-9a-f]{8})$', args)] if m}


LOAD = re.compile(r'l(?:wz|bz|hz|ha|fs|fd|d|wa)$')
CLOBBERED = {'r0'} | {'r%d' % r for r in range(3, 13)}      # what a call may leave changed
HOPS = (1, 2, 3, 4, 6, 8)                                   # tools/prefetch_tune.py's


def through(op, args):
    """(offset, base register) of a load or a store of the plain form, or None."""
    m = prefetch_ahead.THROUGH.match(args)
    return (int(m[1]), m[2]) if m else None


def target(op, args):
    m = re.search(r'0x([0-9a-f]{8})$', args) if op[0] == 'b' and not op.startswith('bl') or op in ('blt', 'ble', 'blt+', 'blt-', 'ble+', 'ble-') else None
    return int(m[1], 16) if m else None


def writes(op, args, reg):
    if op == 'bl' or op.startswith('bctrl') or op == 'blrl':
        return reg in CLOBBERED
    return reg in prefetch_ahead.written(op, args)


class Loop:
    """The smallest loop of a function round one of its instructions: where its head and its last branch back are."""

    def __init__(self, code, here):
        index, best = {a: i for i, (a, _, _) in enumerate(code)}, None
        ends = {}
        for i, (a, op, args) in enumerate(code):
            t = target(op, args)
            if t is not None and t <= a and t in index:
                ends[index[t]] = i
        for head, end in ends.items():
            if head <= here <= end and (best is None or end - head < best[1] - best[0]):
                best = (head, end)
        self.code, self.there, self.index = code, best is not None, index
        self.head, self.end = best or (0, len(code) - 1)

    def defs(self, reg):
        return [i for i in range(self.head, self.end + 1) if writes(self.code[i][1], self.code[i][2], reg)]

    def before(self, reg, here):
        """The one instruction that gives `reg` the value it has at `here`: the last one in front of it in the loop, with no way round it; None if that is not sure."""
        d = [i for i in self.defs(reg) if i < here]
        if not d:
            return None
        for i in range(self.head, self.end + 1):
            t = target(self.code[i][1], self.code[i][2])
            if t is not None and t in self.index and d[-1] < self.index[t] <= here and not d[-1] < i < here:
                return None
        return d[-1]

    def step(self, reg):
        """Bytes `reg` moves on by each turn, 0 if it does not or not so."""
        d = self.defs(reg)
        m = re.match(r'(r\d+),(r\d+),(-?\d+)$', self.code[d[0]][2]) if len(d) == 1 and self.code[d[0]][1] == 'addi' else None
        return int(m[3]) if m and m[1] == m[2] == reg else 0

    def link(self, reg):
        """(offset in the node, index of its load) if `reg` goes from node to node of a list."""
        d = self.defs(reg)
        if len(d) != 1:
            return None
        op, args = self.code[d[0]][1:]
        if op == 'mr':
            q = self.before(args.split(',')[1], d[0])
            if q is None:
                return None
            d, (op, args) = [q], self.code[q][1:]
        at = through(op, args)
        return (at[0], d[0]) if op == 'lwz' and at and at[1] == reg else None


def origin(code, reg, here):
    """Where `reg`'s value at `here` comes from outside the loops, going back over copies: (index of the instruction that made it, or -1: the function's argument, register)."""
    i = here - 1
    while i >= 0:
        if writes(code[i][1], code[i][2], reg):
            if code[i][1] != 'mr':
                return i, reg
            reg = code[i][2].split(',')[1]
        i -= 1
    return -1, reg


def walked(code, loop, node):
    """The load of an earlier loop that goes over the same list and does nothing else, or None. (link's offset, its index in the code)"""
    link = loop.link(node)
    for i in range(loop.head - 1, -1, -1):
        t = target(code[i][1], code[i][2])
        if t is None or not t <= code[i][0]:
            continue
        w = Loop(code, i)
        if not w.there or w.end != i or w.end >= loop.head or w.end - w.head > 4:
            continue
        body = code[w.head:w.end + 1]
        loads = [k for k in range(w.head, w.end + 1) if LOAD.match(code[k][1])]
        if len(loads) != 1 or any(op.startswith(('st', 'bl', 'bctr')) for _, op, _ in body):
            continue
        at = through(*code[loads[0]][1:])
        reg = at and w.link(at[1]) and at[1]
        if reg and at[0] == link[0] and origin(code, reg, w.head) == origin(code, node, w.head):
            return at[0], loads[0]
    return None


def cover(offs):
    """The fewest offsets whose lines are all lines of `offs`, wherever in a line the object starts (it starts on 16 bytes)."""
    out, offs = [], sorted(set(offs))
    while offs:
        near = [o for o in offs if o - offs[0] <= 64]
        out += [near[0]] + ([near[-1]] if near[-1] >> 4 != near[0] >> 4 else [])
        offs = offs[len(near):]
    return out


def uses(loop, reg, made):
    """The offsets the loop's loads read at behind `reg` as the instruction `made` left it (None: as it is all through the turn)."""
    out = []
    for i in range(loop.head, loop.end + 1):
        at = through(*loop.code[i][1:]) if LOAD.match(loop.code[i][1]) else None
        if at and at[1] == reg and (made is None or i > made and loop.before(reg, i) == made):
            out.append(at[0])
    return out


def chain(text, f, here, reg, fields=(), last=None, deep=0):
    """How the pointer in `reg` at instruction `here` of the function comes about: (function, the loop, fields on the way, the offsets read at its end, kind, what the kind
    needs), or None. Kinds: walk (step, its register), list (node's register), as the first pointer on the way moves on."""
    code = text(f)
    loop = Loop(code, here)
    if len(fields) > 2 or deep > 2:
        return None
    if loop.there:
        made = loop.before(reg, here)
        if loop.defs(reg) and made is not None and code[made][1] in ('lwz', 'mr'):
            if code[made][1] == 'mr':
                return chain(text, f, made, code[made][2].split(',')[1], fields, last or uses(loop, reg, made), deep)
            at = through(*code[made][1:])
            if at and not (loop.link(reg) and at[1] == reg):
                return chain(text, f, made, at[1], (at[0],) + tuple(fields), last or uses(loop, reg, made), deep)
        # (a register that moves on: read before that in the turn, or the offsets are the next one's)
        if loop.step(reg) and not any(i < here for i in loop.defs(reg)):
            return f, loop, fields, last or uses(loop, reg, None), 'walk', (loop.step(reg), reg, here)
        if loop.link(reg) and not any(i < here for i in loop.defs(reg)):
            return f, loop, fields, last or uses(loop, reg, None), 'list', (reg,)
        return None         # (no pointer the loop moves: the same object every turn, or one of several)
    made, reg = origin(code, reg, here)
    if made >= 0 or not re.match(r'r(?:[3-9]|10)$', reg):
        return None
    # the function's argument: the one loop that calls it
    found = []
    for g in text.callers[f]:
        for i, (_, op, args) in enumerate(text(g)):
            if op in ('bl', 'b') and args == '0x%08x' % f:
                there = Loop(text(g), i)
                if there.there:
                    found.append((g, i))
    if len(found) != 1:
        return None
    here_uses = [through(op, args)[0] for i, (_, op, args) in enumerate(code) if LOAD.match(op) and through(op, args) and origin(code, through(op, args)[1], i) == (-1, reg)]
    return chain(text, found[0][0], found[0][1], reg, fields, last or here_uses, deep + 1)


def turns(waits, works):
    """How many turns ahead: enough of a turn's work to cover its wait."""
    return next((h for h in HOPS if h * max(works, 1e-9) >= waits), HOPS[-1])


def rules_of(found, early):
    """[(address, the rule)] for what chain() found, `early` turns ahead."""
    f, loop, fields, offs, kind, more = found
    code, out, ways = loop.code, [], ('array', 'via', 'path2')
    offs = cover(offs)
    if not offs or len(offs) > 10:
        return []

    def spell(k):
        return ' '.join('%d%s' % (o, 'f' if k * len(offs) > 4 else '') for o in offs)
    if kind == 'walk':
        step, reg, here = more
        if not fields:
            at = through(*code[here][1:])
            if abs(step) < 64 or not at:
                return []
            far = 'f' if early * len(offs) > 4 else ''
            return [(code[here][0], 'ahead ' + ' '.join('%d%s' % (early * step + o - at[0], far) for o in offs))]
        first = [i for i in range(loop.head, loop.end + 1) if code[i][1] == 'lwz' and through(*code[i][1:]) == (fields[0], reg)]
        while early > 1 and early * abs(step) > 1024:
            early = HOPS[HOPS.index(early) - 1]        # (an array's rule looks no further than its page)
        if not first or abs(step) > 1024:
            return []
        for k in range(1, len(fields)):
            out.append((code[first[0]][0], '%s %s %s' % (ways[k - 1], ' '.join(map(str, ((early + len(fields) - k) * step,) + fields[1:k])), fields[k])))
        return out + [(code[first[0]][0], '%s %s %s' % (ways[len(fields) - 1], ' '.join(map(str, (early * step,) + fields[1:])), spell(early)))]
    again = walked(code, loop, more[0])
    link = loop.link(more[0])
    if again and fields:
        # The first walk asks for the objects and reads none: a pointer in one that is only just asked for would be waited for right there (console, C83_S15N: 104 us a frame
        # at such a read, more than it saved behind it). What the objects point to is the second walk's to ask for, two nodes on where the rule reaches that far.
        out.append((code[again[1]][0], 'array %d %s' % (fields[0] - again[0], fields[1] if len(fields) > 1 else spell(1))))
        for k in range(2, len(fields) + 1):
            two = k == 2 and (len(fields) > 2 or early > 1)
            way = ((link[0],) if two else ()) + tuple(fields[:k])
            out.append((code[link[1]][0], 'path%d 0 %s %s' % (len(way), ' '.join(map(str, way)), fields[k] if k < len(fields) else spell(2 if two else 1))))
        return out
    if fields and len(fields) < 3:
        return [(code[link[1]][0], '%s 0 %s %s' % (ways[len(fields)], ' '.join(map(str, fields)), spell(1)))]
    return []


def merged(rules):
    """[(address, rule, the place it is for)] -> [(address, rule, its places)]: the rules of one load with the same way, their offsets joined."""
    own = {'ahead': 0, 'array': 1, 'via': 2, 'path2': 3, 'path3': 4}
    out = collections.OrderedDict()
    for at, r, spot in rules:
        w = r.split()
        key = (at, w[0]) + tuple(w[1:1 + own[w[0]]])
        out.setdefault(key, ([], set()))[0].extend(w[1 + own[w[0]]:])
        out[key][1].add(spot)
    lines = []
    for (at, *front), (offs, spots) in out.items():
        far = any(o.endswith('f') for o in offs)
        got = cover(int(o.rstrip('f')) for o in offs)
        lines.append((at, ' '.join(front + ['%d%s' % (o, 'f' if far else '') for o in got]), spots))
    return lines


def find_rules(text, found, ruled_at, least):
    """[(address, rule, function that waits, samples, microseconds a frame)] for the places with at least `least` samples, and {function: [(samples, why not)]} for those that get none. Each place by
    itself: a function may wait in two loops."""
    out, why = [], {}
    for f, s in sorted(found.items(), key=lambda q: -q[1][1]):
        spots = [(q[0], q[1], q[2]) for (name, _), q in s[2].items() if q[0] >= least and not re.match(r'(unlikely|exit|startup)\.|.*\.cold', name)]
        near = [f] + sorted(text.called(f)) if spots else []
        near += [g for h in near[1:] for g in sorted(text.called(h)) if g not in near]      # (what the compiler may have put in line)
        waits, rules = sum(q[0] for q in s[2].values()), []
        for i, (n, us, off) in enumerate(sorted(spots, key=lambda q: -q[0])):
            ways, no = [], 'no offset to know the load by'
            for g in near if off else ():
                loads = [(i, at[1]) for i, (_, op, args) in enumerate(text(g)) if LOAD.match(op) for at in [through(op, args)] if at and at[0] == off and at[1] != 'r1']
                if loads:
                    no = 'no loop there says where the next one lies'
                    ways += [c for c in (chain(text, g, i, reg) for i, reg in loads) if c]
                    if g == f:
                        break                   # (its own loads first)
            if len({(c[0], c[1].head) for c in ways}) > 1:
                ways, no = [], 'the loads it may be lie in several loops'
            got = []
            for c in ways:
                other = found.get(c[0]) if c[0] != f else None
                works = s[4] - waits + (other[4] - sum(q[0] for q in other[2].values()) if other else 0)
                got += rules_of(c, turns(waits, works))
                no = 'its step is too short or too long for a rule'
            if got and not any(at not in ruled_at for at, _ in got):
                got, no = [], 'the load that would ask has a rule already'
            rules += [(at, r, (n, us, i)) for at, r in got]
            if not got:
                why.setdefault(f, []).append((n, no if off is None else 'offset %d: %s' % (off, no)))
        out += [(at, r, f, sum(q[0] for q in places), sum(q[1] for q in places)) for at, r, places in merged(rules) if at not in ruled_at]
    return out, why


def stalls(reports, code, starts, names):
    """{function: [microseconds a frame, at loads, {place behind the symbol's start: (microseconds, offset)}, {thread: microseconds}, samples]}"""
    frames = sum(s * f for s, f, _ in reports)
    out = {}
    for seconds, _, threads in reports:
        for thread, cpu, at in threads:
            one = cpu * seconds * 1e4 / frames / max(1, sum(at.values()))
            for a, n in at.items():
                i = bisect.bisect_right(starts, a) - 1
                fn = guest(names[i]) if i >= 0 else 0
                if not fn:
                    continue
                s = out.setdefault(fn, [0.0, 0.0, collections.defaultdict(lambda: [0, 0.0, None]), collections.Counter(), 0])
                s[0] += n * one
                s[4] += n
                s[3][thread] += n * one
                for back in (0, 4):
                    off = load(code(a - back))
                    if off is not False:
                        s[1] += n * one
                        q = s[2][names[i], a - back - starts[i]]
                        q[0], q[1], q[2] = q[0] + n, q[1] + n * one, off
                        break
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('profile', nargs='+')
    ap.add_argument('--bin', required=True)
    ap.add_argument('--map', required=True)
    ap.add_argument('--gen')
    ap.add_argument('--rules', default=os.path.join(ROOT, 'app', 'src', 'cpu', 'hot', 'prefetch_ahead.txt'))
    ap.add_argument('--min', type=float, default=10)
    ap.add_argument('--from-report', type=int, default=2)
    ap.add_argument('--all', action='store_true')
    ap.add_argument('--least', type=int, default=10)
    ap.add_argument('--write', action='store_true')
    ap.add_argument('--trail', nargs=argparse.REMAINDER, help='with --write: single loads for the trail; the options behind it are tools/trail_add.py\'s')
    a = ap.parse_args()
    if a.trail is not None and not (a.write and a.gen):
        ap.error('--trail goes with --write and --gen')
    image = open(a.bin, 'rb').read()
    skip = 0x10000 if image[:4] == b'\x7fELF' else 0        # (the image's first byte in the file: devkitA64's PIE has its text at 64 KB)

    def code(at):
        return struct.unpack_from('<I', image, at + skip)[0] if 0 <= at and at + skip + 4 <= len(image) else 0
    fns = sorted(hot_data_carry.functions(a.map))
    starts, names = [f[0] for f in fns], [f[2] for f in fns]
    reports = [w for p in a.profile for w in windows(open(p, encoding='utf-8', errors='replace'), a.from_report)]
    if not reports:
        raise SystemExit('stall_loads: no report of these profiles counts (--from-report?)')
    found = stalls(reports, code, starts, names)
    text = Text(a.gen) if a.gen else None
    known = sorted(text.at if text else {guest(n) for n in names} - {0})        # (all of the game's: one that is in line everywhere has no symbol)
    ruled, ruled_at = collections.Counter(), set()
    for l in open(a.rules, encoding='utf-8') if os.path.isfile(a.rules) else ():
        m = re.match(r'([0-9A-F]{8}) ', l)
        if m:
            ruled_at.add(int(m[1], 16))
            ruled[known[bisect.bisect_right(known, int(m[1], 16)) - 1] if known and known[0] <= int(m[1], 16) else 0] += 1
    show = sorted((f for f, s in found.items() if s[1] >= a.min and (a.all or not ruled[f])), key=lambda f: -found[f][1])
    frames = sum(s * f for s, f, _ in reports)
    print('%d reports, %.0f frames; the game\'s code at loads: %.0f us a frame, %.0f of it in functions without a rule' % (
        len(reports), frames, sum(s[1] for s in found.values()), sum(s[1] for f, s in found.items() if not ruled[f])))
    for f in show:
        s = found[f]
        print('%08X  %5.0f us a frame at loads of %5.0f, %s%s' % (f, s[1], s[0], ', '.join('%s %.0f' % t for t in s[3].most_common(3)), ', rules: %d' % ruled[f] if ruled[f] else ''))
        for (_, at), (n, us, off) in sorted(s[2].items(), key=lambda q: -q[1][1])[:5]:
            if n < 3:
                break
            same = [] if off is None or not text else [q for q in text(f) if LOAD.match(q[1]) and (through(*q[1:]) or (None,))[0] == off]
            print('      %5.1f us (%d samples) at +%x, %s%s' % (us, n, at, 'an offset in a register' if off is None else 'offset %d' % off,
                                                                 ': ' + '; '.join('%08X %s %s' % q for q in same[:4]) if same else ''))
    if not text:
        return 0
    rules, why = find_rules(text, {f: found[f] for f in found if f in set(show) or f in found and not ruled[f]}, ruled_at, a.least)
    lines = ['# tools/stall_loads.py: %s, %.0f frames on the console' % (', '.join(os.path.basename(os.path.dirname(os.path.dirname(os.path.abspath(p)))) or p for p in a.profile), frames)]
    for at, r, f, n, us in rules:
        g = next((g for g in sorted(text.at, reverse=True) if g <= at), 0)
        of = next(('%s %s' % (op, args) for x, op, args in text(g) if x == at), '')
        lines.append('%08X %s    # sub_%08X %s: %d samples, %.0f us a frame at loads of what it asks for%s' % (at, r, g, of, n, us, '' if f == g else ' (sub_%08X)' % f))
    print('\nrules:\n' + '\n'.join(lines if rules else ['none']))
    for f, w in why.items():
        print('no rule for %08X (%.0f us): %s' % (f, found[f][1], '; '.join('%d samples, %s' % q for q in w)))
    if a.write and rules:
        old = open(a.rules, encoding='utf-8', newline='').read() if os.path.isfile(a.rules) else ''
        nl = '\r\n' if '\r\n' in old else '\n'
        open(a.rules, 'w', encoding='utf-8', newline='').write(old + (nl if old and not old.endswith('\n') else '') + nl.join(lines) + nl)
        prefetch_ahead.load_rules(a.rules)
    if a.trail is not None:
        import trail_add
        return trail_add.main(['--rules', a.rules, '--out', a.rules, '--gen', a.gen, '--samples'] + a.profile + a.trail)
    return 0


if __name__ == '__main__':
    sys.exit(main())
