#!/usr/bin/env python3
"""renut-ultimate (2026-12-13, game-code batch 3): logs/miss_census.txt of a RENUT_MISS_CENSUS build (app/src/cpu/miss_census.h)
mapped to guest functions and instructions: which guest loads miss the modelled L2, and what each address is made of.

  python tools/miss_report.py app/out/pc-miss/logs/miss_census.txt [--gen app/generated] [--top 60] [--json out/miss_sites.json]

A site is a line of a generated file; its guest instruction is the comment above it ("// lwz r11,4(r3)"). "stride": misses a
stride prefetcher covers (the line moved by the same distance three times running).
"""
import argparse
import collections
import glob
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import guest_count  # noqa: E402  port 1221

DEF = re.compile(r'^(?:DEFINE_REX_FUNC\w*|REX_WEAK_FUNC|PPC_FUNC_IMPL)\((?:__imp__)?(\w+)\)|^\[\[[^\]]*\]\].*\b(?:inl_)?(sub_[0-9A-F]{8})\(')
LOC = re.compile(r'^loc_([0-9A-F]{8}):')
NOTE = re.compile(r'^\s*// ([a-z][a-z0-9_.]*) (.*)$')


def read(path):
    """{(file, line): [accesses, L1, L2, on a stride, pointer part or None]}; a pointer part's misses: {(offset, (file, line)
    of the access that misses): (misses, lead)}"""
    rows, ids = [], {}
    for l in open(path, encoding='utf-8', errors='replace'):
        if l.startswith('#'):
            continue
        head, _, tail = l.partition(' | ')
        p = head.split()
        key = (' '.join(p[1:-5]), int(p[-5]))
        ids[int(p[0])] = key
        rows.append((key, [int(v) for v in p[-4:]], tail))
    out = {}
    for key, counts, tail in rows:
        src = None
        if tail:
            tail, _, jump = tail.partition(' |')
            jump, _, parent = jump.partition(' ^ ')
            a, _, b = tail.partition(' :')
            v = [int(x) for x in b.split()]
            a = [int(x) for x in a.split()]
            u = [int(x) for x in parent.split()]
            lines = {(v[i], ids.get(v[i + 3], ('?', 0))): (v[i + 1], v[i + 2]) for i in range(0, len(v), 4)}
            src = a[:5] + [lines, [int(x) for x in jump.split()], (a + [0, 0, 0])[5:8],
                         (ids.get(u[0], ('?', 0)), u[1], u[2] / u[3]) if u else None]     # whose target this pointer lies in, where, how often
        out[key] = counts + [src]
    return out


def minus(a, b):
    """The counts of census a without those of the earlier census b of the same run."""
    for k, old in b.items():
        new = a.get(k)
        if new is None:
            continue
        for i in range(4):
            new[i] = max(0, new[i] - old[i])
        if new[4] and old[4]:
            x, y = new[4], old[4]
            for i in (1, 2, 4):     # regular, behind, chained
                x[i] = max(0, x[i] - y[i])
            x[5] = {o: (m - y[5].get(o, (0, 0))[0], lead) for o, (m, lead) in x[5].items() if m > y[5].get(o, (0, 0))[0]}
            x[7] = [x[7][0], max(0, x[7][1] - (y[7][1] if y[7][0] == x[7][0] else 0)), x[7][2]]
            x[6] = [max(0, q - (y[6][i] if i < len(y[6]) else 0)) for i, q in enumerate(x[6])]
    return a


def instructions(raw):
    """{function: [(address, text)]} of the generated tree as the code generator wrote it (one comment an instruction)."""
    out = {}
    for path in glob.glob(os.path.join(raw, '*_recomp.*.cpp')):
        cur, pc, start = None, 0, 0
        for l in open(path, encoding='utf-8', errors='replace'):
            m = DEF.match(l)
            if m:
                f = m.group(1) or m.group(2)
                cur = out.setdefault(f, []) if re.search(r'[0-9A-F]{8}$', f) else None
                pc = start = int(f[-8:], 16) if cur is not None else 0
                continue
            if LOC.match(l):
                pc = start + 4 * guest_count.at_label(l, start, (pc - start) // 4)
                continue
            m = NOTE.match(l)
            if m and cur is not None:
                cur.append((pc, (m.group(1) + ' ' + m.group(2)).strip()))
                pc += 4
    return out


def other_module(path, gen):
    """Port 1043 (Street12-NX F7): is this source of the census another module's of the game (generated/<module>/..., or the main tree's when
    gen is a module's folder)? Its lines are not the lines of gen's file of the same name."""
    folder, here = os.path.basename(os.path.dirname(path.replace('\\', '/'))), os.path.basename(os.path.abspath(gen))
    return bool(folder) and folder != here and (os.path.isdir(os.path.join(gen, folder)) or
                                                folder == os.path.basename(os.path.dirname(os.path.abspath(gen))))


def sites(path, gen, raw, earlier=''):
    by = collections.defaultdict(list)
    for (f, line), v in (minus(read(path), read(earlier)) if earlier else read(path)).items():
        if v[0]:
            src = v[4]
            if src:
                src = src[:5] + [sorted(((o, m, lead, b) for (o, b), (m, lead) in src[5].items()), key=lambda x: -x[1]), src[6], src[7], src[8]]
            by[f].append([line] + v[:4] + [src])
    real = instructions(raw) if raw else {}
    out = []
    for f, rows in by.items():
        if other_module(f, gen):
            continue
        local = os.path.join(gen, os.path.basename(f.replace('\\', '/')))
        if not os.path.isfile(local):
            continue
        lines = open(local, encoding='utf-8', errors='replace').read().split('\n')
        func, at, k = None, [], 0
        for l in lines:
            m, c = DEF.match(l), LOC.match(l)
            if m:
                func, k = m.group(1) or m.group(2), 0
            elif c and func and re.search(r'[0-9A-F]{8}$', func):
                k = guest_count.at_label(l, int(func[-8:], 16), k)  # (not a label of our own passes: port 1221)
            elif NOTE.match(l):
                k += 1
            at.append((func, k))        # k: the guest instructions of the function up to here
        for line, n, l1, l2, stride, src in rows:
            k, note = line - 1, None
            while k >= 0 and k > line - 14:
                m = NOTE.match(lines[k])
                if m:
                    note = m.group(1) + ' ' + m.group(2)
                    break
                k -= 1
            f_, i_ = at[line - 1]
            pc = '%08X' % (int(f_[-8:], 16) + 4 * (i_ - 1)) if f_ and re.search(r'[0-9A-F]{8}$', f_) and i_ else ''
            if pc and note and real.get(f_):      # the passes drop and add lines: the nearest instruction of that text
                near = min((abs(int(pc, 16) - a), a) for a, t in real[f_] if t == note.strip()) if any(t == note.strip() for a, t in real[f_]) else None
                pc = '%08X' % near[1] if near and near[0] <= 256 else pc + '?'
            out.append({'path': f, 'func': f_, 'pc': pc, 'file': os.path.basename(local), 'line': line, 'insn': note, 'n': n, 'l1': l1, 'l2': l2,
                        'stride': stride, 'src': src})
    insn = {}
    for s in out:
        insn[s['path'], s['line']] = s['insn'] or ''
    for s in out:
        if s['src']:
            s['src'][5] = [(o, m, lead, insn.get(b, ''), b) for o, m, lead, b in s['src'][5]]
    return out


def write_rules(path, S, rest):
    """The prefetches worth their place: for a load whose pointers have misses behind them, the lines that miss in at
    least one visit of five, of a target to come: the one a fixed distance on where the objects lie side by side, the entry
    further on in an array of pointers. (Not what the last walk had there, though the census shows it: on the console the
    remembered orders cost more than they saved, in three forms.) How far ahead: about AHEAD accesses'
    time. Where nothing says what comes next, the lines of this target that are needed only beyond the processor's window."""
    out, vias = [], {}
    site = {(s['path'], s['line']): s for s in S}
    arrays = {}
    for s in sorted((s for s in S if s['src'] and s['pc'] and '?' not in s['pc']), key=lambda s: -s['src'][2]):
        step, regular, behind, link, chained, lines, jump, values, parent = s['src']
        n = max(1, s['n'])
        if behind < 0.002 * rest or s['insn'] is None or not re.match(r'lwzx?u?x? ', s['insn']):
            continue
        gap = max(1, values[2])
        # The store buffer hides a missed store; a prefetch for it would only take a miss buffer from the loads. Tried for
        # the stores of an 11-access loop too, 19 entries ahead (2026-12-13, on the console): nothing gained.
        offs, per = cover([(o, m / n) for o, m, _, by, _ in lines if not re.match(r'st|dcbz', by)],
                          most=max(5, min(10, 5 + gap // 90)))      # the more time between visits, the more lines fit
        if not offs:
            continue
        far = max(1, min(8, -(-AHEAD // gap)))        # visits ahead
        # Six line fill buffers, each taken for some 240 cycles: about one line in 16 accesses, four at once. The lines needed
        # first go into the L1, as many as that gives; the others into the L2 (f).
        first = {o: min([lead for q, m, lead, by, _ in lines if abs(q - o) < 48 and m >= 0.1 * n and not re.match(r'st|dcbz', by)] or [9999]) for o in offs}
        near = set(sorted(offs, key=lambda o: first[o])[:max(1, min(4, gap // 16))])
        kind = None
        if values[1] >= 0.6 * n and 0 < abs(values[0]) < 60000 // far:
            kind = 'lines ' + ' '.join('%d%s' % (o + far * values[0], '' if o in near else 'f') for o in offs)
        elif chained >= 0.6 * n and regular >= 0.6 * n and 0 < abs(step) < 60000 // far:      # the list's link, at a fixed distance
            kind = 'lines ' + ' '.join('%d%s' % (o + far * step, '' if o in near else 'f') for o in offs)
        elif regular >= (0.4 if gap >= 100 else 0.6) * n and 0 < abs(step) <= 256:   # a wrong guess costs a long visit little
            kind = 'array %d ' % (far * step) + ' '.join(map(str, offs))
            arrays[s['pc']] = (len(out), step, far, offs)
        elif parent and parent[2] >= 0.7 and parent[0] in site:      # the field of an array's next entry (its line came a visit ago)
            up = site[parent[0]]
            if up['src'] and up['pc'] and '?' not in up['pc'] and up['src'][1] >= 0.4 * max(1, up['n']) and 0 < abs(up['src'][0]) <= 256 and gap >= 100:
                out.append('%s via %d %d %s    # %s %s, +%d of %s: %.1f %% of the misses, %.2f of them a visit' % (
                    up['pc'], up['src'][0], parent[1], ' '.join(map(str, offs)), s['func'], s['insn'], parent[1], up['insn'], 100 * behind / rest, per))
                vias.setdefault(up['pc'], (up, set()))[1].add(parent[1])
                continue
        if not kind:
            # Nothing says what comes next: the lines of this very target. The processor itself overlaps what it needs within
            # its window (about 36 accesses); what it needs later it does not know yet.
            late = [o for o in offs if first[o] >= WINDOW]
            if late:
                near = set(sorted(late, key=lambda o: first[o])[:4])
                kind = 'lines ' + ' '.join('%d%s' % (o, '' if o in near else 'f') for o in late)
        if kind:
            out.append('%s %s' % (s['pc'], kind))
            out[-1] += '    # %s %s: %.1f %% of the misses, %.2f of them a visit, every %d accesses' % (s['func'], s['insn'], 100 * behind / rest, per, gap)
    # The line a via's field lies in has to be there when the via reads it: the array rule asks for it a visit earlier.
    for pc, (up, fields) in vias.items():
        i, step, far, offs = arrays.get(pc, (None, up['src'][0], 1, []))
        new = offs + [f for f in sorted(fields) if not any(abs(f - o) < 16 for o in offs)]
        text = '%s array %d %s' % (pc, max(2, far) * step, ' '.join(map(str, new)))
        if i is None:
            out.append(text + '    # %s %s: for the via on it' % (up['func'], up['insn']))
        else:
            out[i] = text + out[i][out[i].index('    #'):]
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write('# Prefetch rules (tools/prefetch_ahead.py), written by tools/miss_report.py --rules from a cache-miss census of this game.\n')
        f.write('\n'.join(out) + '\n')
    print('%s: %d rules' % (path, len(out)))


def cover(misses, least=0.15, most=7):
    """The byte offsets to ask for: [(offset, misses a visit)] -> (offsets, misses a visit of loads in all). An object lies
    anywhere on a 64-byte line (16-byte steps), so asking for offset o covers o + d in (64 - |d|) of 64 cases: the best one
    first, then what it leaves, down to `least` misses a visit. Offsets a whole line apart cost a prefetch each."""
    left = {}
    for o, m in misses:
        left[o] = left.get(o, 0) + m
    per = sum(left.values())
    out = []
    while left and len(out) < most:
        gain = {o: sum(m * max(0, 64 - abs(o - q)) / 64 for q, m in left.items()) for o in left}
        o = max(gain, key=lambda k: gain[k])
        if gain[o] < least:
            break
        out.append(o)
        left = {q: m * (1 - max(0, 64 - abs(o - q)) / 64) for q, m in left.items()}
    return sorted(out), per


WINDOW = 16     # accesses: needed this long after its pointer, a line is worth asking for even without a look ahead
AHEAD = 120     # accesses: about 300 cycles, what a miss to the Switch's memory takes (200: no better on the console)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('census')
    ap.add_argument('--gen', default=os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'app', 'generated'))
    ap.add_argument('--raw', default='', help="the tree as the code generator wrote it: exact addresses")
    ap.add_argument('--minus', default='', help='an earlier census of the same run: only what came after it')
    ap.add_argument('--rules', default='', help='write the prefetch rules these counts ask for (tools/prefetch_ahead.py)')
    ap.add_argument('--top', type=int, default=60)
    ap.add_argument('--json', default='')
    a = ap.parse_args()
    S = sites(a.census, a.gen, a.raw, a.minus)
    n, l1, l2, st = (sum(s[k] for s in S) for k in ('n', 'l1', 'l2', 'stride'))
    print('%d sites: %.3g accesses (of sites that missed at all), %.3g L1 misses, %.3g L2 misses, %.1f %% of those on a stride'
          % (len(S), n, l1, l2, 100 * st / max(1, l2)))
    S.sort(key=lambda s: -(s['l2'] - s['stride']))
    rest, acc = l2 - st, 0
    for s in S[:a.top]:
        acc += s['l2'] - s['stride']
        print('%5.2f %5.1f  %-13s %-34s %9.3g runs, %5.1f %% miss the L2  (%s:%d)' % (
            100 * (s['l2'] - s['stride']) / rest, 100 * acc / rest, s['func'], s['insn'], s['n'], 100 * s['l2'] / max(1, s['n']), s['file'], s['line']))
    print('\npointers whose targets miss (the load that fetched them; step: its own distance from run to run, how regular):')
    for s in sorted((s for s in S if s['src']), key=lambda s: -s['src'][2])[:a.top]:
        step, regular, behind, link, chained, lines, jump, values, parent = s['src']
        print('%5.2f  %s %-13s %-30s %9.3g runs, step %6d %3.0f %%, link %4d %3.0f %%, apart %6d %3.0f %%, every %d accesses, order again %s;  %s' % (
            100 * behind / rest, s['pc'], s['func'], s['insn'], s['n'], step, 100 * regular / max(1, s['n']), link, 100 * chained / max(1, s['n']),
            values[0], 100 * values[1] / max(1, s['n']), values[2],
            '/'.join('%.0f' % (100 * x / max(1, jump[0])) for x in jump[1:]) + ' %' if jump else '-',
            ' '.join('+%d:%.2f%s(%d)' % (o, m / max(1, s['n']), 's' if re.match(r'st|dcbz', by) else '', lead) for o, m, lead, by, _ in lines[:14])))
    if a.rules:
        write_rules(a.rules, S, rest)
    F = collections.Counter()
    for s in S:
        F[s['func']] += s['l2'] - s['stride']
    print('by function:', ', '.join('%s %.1f %%' % (f, 100 * v / rest) for f, v in F.most_common(25)))
    if a.json:
        json.dump(S, open(a.json, 'w'))
    return 0


if __name__ == '__main__':
    sys.exit(main())
