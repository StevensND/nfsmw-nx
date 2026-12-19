#!/usr/bin/env python3
"""Game-code batch 4, idea 259 (renut-ultimate, 2026-12-14; docs/game-code-ideas.md): the runtime's busy variables side by side.

Every variable has a linker section of its own (-fdata-sections, which the build has always had), and the linker lays them out
file by file: a setting read at every draw shares its 64-byte cache line with 60 bytes nobody reads. On Beautiful Katamari's console
profile the render thread's samples lay near 806 different variables on 439 cache lines: 28 KB of a 32 KB first-level cache, and
15 % of that thread's samples were at the loads of them. This tool reads a console profile and the build's link map and writes
app/config/hot_data.txt: the variables the busy code reads and writes, in groups that may share cache lines:

  read       read by any thread, written by no busy function (settings, tables, pointers set once)
  THREAD     read and written by one thread only (that thread's state)

A variable that one thread writes and another uses is in no group: its neighbours would pay for every write (false sharing), so it
stays where the linker puts it, as do those touched by atomic instructions. tools/hot_data_ld.py turns the list into a linker script;
names a build does not have are ignored there, so one list serves every port (the runtime's names are the same), and a port may add
its own by running this on its own profile.

    python tools/hot_data.py --elf renut.stripped.elf --map renut.map --nm renut.nm --log rex_profile.log [--log ..] --out app/config/hot_data.txt
      (--pkl FILE: samples as a pickle of {thread: {pc: count}} instead of logs)
"""
import argparse
import bisect
import collections
import os
import pickle
import re
import subprocess

THREAD = re.compile(r'^-- thread (\d+) "([^"]*)": CPU ([\d.]+)%')
PC = re.compile(r'^\s+[\d.]+%\s+pc image\+0x([0-9a-f]+) x(\d+)')
SECTION = re.compile(r'^ (\.(?:data|bss|rodata)(?:\.\S+)?)(?:\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S.*))?$')
CONT = re.compile(r'^\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S.*)$')
ADRP = re.compile(r'^(x\d+), 0x([0-9a-f]+)$')
ADD = re.compile(r'^(x\d+), (x\d+), #0x([0-9a-f]+)$')
MOV = re.compile(r'^(x\d+), (x\d+)$')
MEM = re.compile(r'\[(x\d+)(?:, #(-?\d+))?\](!)?')
LINE = re.compile(r'^\s*([0-9a-f]+):\t(?:[0-9a-f ]+\t)?(\S+)(?:\t(.*))?$')
WIDTH = {'b': 1, 'h': 2}


def samples(logs):
    out = collections.defaultdict(collections.Counter)
    for path in logs:
        cur = None
        for l in open(path, encoding='utf-8', errors='replace'):
            m = THREAD.match(l)
            if m:
                cur = m.group(2)
                continue
            m = PC.match(l)
            if m and cur:
                out[cur][int(m.group(1), 16)] += int(m.group(2))
    return out


def group_of(thread):
    """The thread's name without its instance: 'XT@82225E10#8DA' -> 'XT@82225E10'."""
    return re.sub(r'(#|\s*\().*$', '', thread).strip() or '?'


def sections(path):
    """The map's variables: sorted [(address, size, section name)]."""
    out, name = [], None
    for l in open(path, encoding='utf-8', errors='replace'):
        m = SECTION.match(l.rstrip('\n'))
        if m:
            name = m.group(1)
            if m.group(2):
                a, n = int(m.group(2), 16), int(m.group(3), 16)
                if a and n:
                    out.append((a, n, name))
                name = None
            continue
        m = CONT.match(l) if name else None
        if m:
            a, n = int(m.group(1), 16), int(m.group(2), 16)
            if a and n:
                out.append((a, n, name))
        name = None
    return sorted(out)


def functions(path):
    out = []
    for l in open(path, encoding='utf-8', errors='replace'):
        q = l.split(None, 3)
        if len(q) == 4 and q[2] in 'tTwW':
            out.append((int(q[0], 16), int(q[1], 16), q[3].strip()))
    return sorted(out)


def disassemble(objdump, elf, want):
    """{start: [(pc, mnemonic, operands)]} for (start, end) pairs, few objdump runs."""
    groups = []
    for a, b in sorted(want):
        if groups and a - groups[-1][1] < 65536:
            groups[-1][1] = max(b, groups[-1][1])
        else:
            groups.append([a, b])
    code = {}
    for a, b in groups:
        o = subprocess.run([objdump, '-d', '--no-show-raw-insn', '--start-address=%d' % a, '--stop-address=%d' % b, elf],
                           capture_output=True, text=True, errors='replace').stdout
        for l in o.split('\n'):
            m = LINE.match(l)
            if m:
                code[int(m.group(1), 16)] = (m.group(2), re.sub(r'\s*(<.*|//.*)$', '', m.group(3) or '').strip())
    return {a: [(p,) + code[p] for p in range(a, b, 4) if p in code] for a, b in want}


def accesses(insns):
    """(index, address, 'r' | 'w' | 'a' (atomic) | 'p' (address taken)) of a function's uses of globals, by a walk in order."""
    reg, out = {}, []
    for i, (_, mn, ops) in enumerate(insns):
        if mn == 'adrp':
            m = ADRP.match(ops)
            if m:
                reg[m.group(1)] = (int(m.group(2), 16), False)
            continue
        if mn == 'add':
            m = ADD.match(ops)
            if m and m.group(2) in reg:
                reg[m.group(1)] = (reg[m.group(2)][0] + int(m.group(3), 16), True)
                continue
        if mn == 'mov':
            m = MOV.match(ops)
            if m and m.group(2) in reg:
                reg[m.group(1)] = reg[m.group(2)]
                continue
        if mn in ('bl', 'blr'):
            for k in [k for k in reg if int(k[1:]) < 19]:
                if k in ('x0', 'x1', 'x2', 'x3', 'x4', 'x5') and reg[k][1]:
                    out.append((i, reg[k][0], 'p'))
                reg.pop(k)
            continue
        m = MEM.search(ops)
        if m and m.group(1) in reg:
            a = reg[m.group(1)][0] + int(m.group(2) or 0)
            if re.match(r'(ldax?r|stlx?r|ldar|stxr|ldxr|stlr)', mn):
                out.append((i, a, 'a'))
            elif mn.startswith('st'):
                out.append((i, a, 'w'))
            elif mn.startswith('ld'):
                out.append((i, a, 'r'))
        d = re.match(r'([wx])(\d+)', ops)
        if d and not mn.startswith(('st', 'cmp', 'cmn', 'tst', 'prf', 'b.', 'cb', 'tb', 'ccm', 'fc')):
            reg.pop('x' + d.group(2), None)
            if mn == 'ldp':
                e = re.match(r'[wx]\d+, [wx](\d+)', ops)
                if e:
                    reg.pop('x' + e.group(1), None)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--elf', required=True)
    ap.add_argument('--map', required=True)
    ap.add_argument('--nm', required=True)
    ap.add_argument('--log', action='append', default=[])
    ap.add_argument('--pkl')
    ap.add_argument('--out')
    ap.add_argument('--largest', type=int, default=256, help='a variable above this many bytes stays where it is')
    ap.add_argument('--near', type=int, default=12, help='instructions around a sample that count as run')
    ap.add_argument('--least', type=int, default=1, help='samples near a variable to take it')
    ap.add_argument('--objdump', default=os.environ.get('OBJDUMP', 'C:/devkitPro/devkitA64/bin/aarch64-none-elf-objdump.exe'))
    a = ap.parse_args()
    S = pickle.load(open(a.pkl, 'rb')) if a.pkl else samples(a.log)
    V, F = sections(a.map), functions(a.nm)
    vs, fs = [v[0] for v in V], [f[0] for f in F]
    pcs = collections.defaultdict(collections.Counter)           # group -> pc -> samples
    for t, c in S.items():
        pcs[group_of(t)].update(c)
    used = set()
    for c in pcs.values():
        for p in c:
            k = bisect.bisect_right(fs, p) - 1
            if k >= 0 and p < F[k][0] + max(F[k][1], 4):
                used.add(k)
    code = disassemble(a.objdump, a.elf, [(F[k][0], F[k][0] + F[k][1]) for k in used])
    heat = collections.defaultdict(collections.Counter)          # variable -> group -> samples near its uses
    how = collections.defaultdict(lambda: collections.defaultdict(set))
    for k in used:
        insns = code[F[k][0]]
        use = accesses(insns)
        if not use:
            continue
        runs = {g: [c.get(x[0], 0) for x in insns] for g, c in pcs.items()}
        runs = {g: w for g, w in runs.items() if any(w)}
        for i, addr, kind in use:
            v = bisect.bisect_right(vs, addr) - 1
            if v < 0 or addr >= V[v][0] + V[v][1]:
                continue
            for g, w in runs.items():
                n = sum(w[max(0, i - a.near):i + a.near + 1])
                if n:
                    heat[v][g] += n
                if n or kind in 'wa':              # (a write anywhere in a function this thread runs counts)
                    how[v][g].add(kind)
    groups, left = collections.defaultdict(list), collections.Counter()
    for v, h in heat.items():
        addr, size, name = V[v]
        n = sum(h.values())
        if n < a.least:
            continue
        kinds = set().union(*how[v].values())
        if name.startswith('.rodata'):
            left['constants'] += 1
            continue
        if size > a.largest:
            left['larger than %d' % a.largest] += 1
            continue
        if name in ('.data', '.bss'):              # a file's variables in one section (assembly, -fno-data-sections)
            left['without a section of its own'] += 1
            continue
        if 'a' in kinds and len(how[v]) > 1:
            left['atomic, several threads'] += 1
            continue
        if 'w' in kinds or 'a' in kinds or 'p' in kinds:
            if len(how[v]) > 1:
                left['written, several threads'] += 1
                continue
            groups[next(iter(how[v]))].append((n, size, name))
        else:
            groups['read'].append((n, size, name))
    lines = {V[v][0] // 64 for v in heat}
    print('hot_data: %d variables near samples on %d cache lines; left out: %s' % (
        len(heat), len(lines), ', '.join('%s %d' % x for x in left.most_common())))
    text = ['# The runtime\'s busy variables by who uses them (tools/hot_data.py, game-code idea 259): the linker script puts each group',
            '# together (tools/hot_data_ld.py). Names a build does not have are ignored.']
    for g in sorted(groups, key=lambda g: (g != 'read', g)):
        rows = sorted(set(groups[g]), key=lambda r: (-r[0], r[2]))
        now = {V[v][0] // 64 for v in heat if V[v][2] in {r[2] for r in rows}}
        total = sum(r[1] for r in rows)
        print('  %-18s %4d variables, %6d bytes: %4d cache lines now, about %d together' % (g, len(rows), total, len(now), total // 64 + 1))
        text.append('[%s]' % g)
        seen = set()
        for n, size, name in rows:
            if name not in seen:
                seen.add(name)
                text.append('%s %d %d' % (name, size, n))
    if a.out:
        with open(a.out, 'w', encoding='utf-8', newline='\n') as f:
            f.write('\n'.join(text) + '\n')


if __name__ == '__main__':
    main()
